/* SPDX-License-Identifier: Apache-2.0
 *
 * One rank's write turn on a block, ended in each shape a turn's last write
 * release can take, with the home's own writer queued behind the turn.
 *
 * The block is homed on rank 0.  Each round, on rank 1, a first writer E0
 * acquires the block and, inside its hold, readies its partners, which join
 * the held turn, and opens the gate of W, the home's own writer on rank 0, so
 * that W's write request waits at the home behind the turn.  The turn's
 * writers meet (a rank-local count with a bounded wait), each writes a word of
 * its own, and the turn ends in the round's shape:
 *   pubrel   E0 publishes and writes again, then releases; E1 releases
 *   relrel   E0 releases; E1 releases
 *   relrel3  E0 releases; E1 and E2 release
 *   pubdown  E0 publishes and writes again, then downgrades; E1 releases
 *   edtend   E0 publishes and writes again, then its EDT ends; E1 releases
 *   chain    E0 releases; X, whose gate E0 opens inside its hold, writes
 *            after it, in E0's turn or in the rank's next one, and opens W's
 *            gate inside its own hold
 * E0 ends its write hold only once its partners' releases have returned, so
 * it is the rank's last writer.  W checks that it finds every word of the
 * round, records that, writes words of its own, keeps its turn for a while
 * and reads its words back.  A checker on rank 0, ordered after every EDT of
 * the round, reads the final words and starts the next round.
 *
 * It fails (exit status) on a meeting that does not form, on W finding part
 * of the round (its request waited behind the whole turn), on a word of W's
 * that changes under its own turn, and on a wrong final word.
 *
 * Arguments: the shapes to cycle through, comma-separated (default: all of
 * them), and the number of rounds (default 60).
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NAME "db_write_turn_shapes"
#define WORDS 8u
#define ROUNDS 60u
#define MEET_MS 30000L
#define W_HOLD_MS 2L

enum { S_PUBREL, S_RELREL, S_RELREL3, S_PUBDOWN, S_EDTEND, S_CHAIN, S_COUNT };
static const char *const shape_name[S_COUNT] = {"pubrel",  "relrel", "relrel3",
                                                "pubdown", "edtend", "chain"};

/* The block's words: one per writer (E0 has a second, written after its
 * publish), W's record of what it found, and W's own. */
enum { WD_E0, WD_E1, WD_E2, WD_E0B, WD_X, WD_REC, WD_W };

/* paramv of every EDT of a round. */
enum {
  P_ROUND,
  P_ROUNDS,
  P_SHAPES, /* the shapes to cycle through, four bits each */
  P_NSHAPES,
  P_LATCH, /* satisfied by each EDT of the round but the checker */
  P_GATE_W,
  P_GATE_X,
  P_INDEX, /* a partner's: 1 or 2 */
  P_COUNT
};

/* A program that runs these rounds under a schedule of its own sets these
 * before the runtime starts; here they stay NULL.  turn_begins is called on
 * rank 1 by E0 inside its hold, before anything else of the round;
 * before_last_release by E0 once its partners' releases have returned,
 * before its own last write release (in an edtend round, before its EDT
 * ends); turn_ends by the rank's last writer once its last explicit write
 * release has returned; open_gate, when set, opens X's gate in E0's place. */
static void (*g_turn_begins)(uint64_t round, unsigned int shape,
                             arts_guid_t db);
static void (*g_before_last_release)(uint64_t round, unsigned int shape);
static void (*g_turn_ends)(uint64_t round, unsigned int shape);
static void (*g_open_gate)(arts_guid_t gate);

/* Rank 1's count of the round's writers that met, and of the partners whose
 * releases returned.  E0 zeroes both before it readies its partners; the
 * round before ended, on rank 0, after every EDT of it.  The release of a
 * partner's increment, read by E0's acquire, orders that partner's write
 * release before E0's own. */
static _Atomic(uint64_t) g_met;
static _Atomic(uint64_t) g_done;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static uint64_t tag(unsigned int word, uint64_t r) {
  return 0x7F00000000000000ull | ((uint64_t)(word + 1u) << 40) | r;
}

static unsigned int shape_of(const uint64_t *paramv, uint64_t r) {
  uint64_t i = (r - 1u) % paramv[P_NSHAPES];
  return (unsigned int)((paramv[P_SHAPES] >> (4u * i)) & 15u);
}

static unsigned int partners_of(unsigned int s) {
  return s == S_RELREL3 ? 2u : s == S_CHAIN ? 0u : 1u;
}

static int publishes(unsigned int s) {
  return s == S_PUBREL || s == S_PUBDOWN || s == S_EDTEND;
}

/* The words rank 1 writes in a round of shape s. */
static unsigned int words_of(unsigned int s) {
  unsigned int m = 1u << WD_E0;
  if (s == S_CHAIN) {
    return m | (1u << WD_X);
  }
  m |= 1u << WD_E1;
  if (s == S_RELREL3) {
    m |= 1u << WD_E2;
  }
  if (publishes(s)) {
    m |= 1u << WD_E0B;
  }
  return m;
}

static void fail_round(uint64_t r, unsigned int s, const char *what) {
  printf("FAIL: " NAME " round %llu (%s): %s\n", (unsigned long long)r,
         shape_name[s], what);
  arts_test_fail();
}

static int wait_count(_Atomic(uint64_t) *c, uint64_t want) {
  long start = now_ms();
  while (atomic_load_explicit(c, memory_order_acquire) < want) {
    if (now_ms() - start > MEET_MS) {
      return 0;
    }
  }
  return 1;
}

static void meet(uint64_t r, unsigned int s, const char *who) {
  (void)atomic_fetch_add_explicit(&g_met, 1u, memory_order_relaxed);
  if (!wait_count(&g_met, 1u + partners_of(s))) {
    printf("FAIL: " NAME " round %llu (%s): %s never shared rank 1's write "
           "turn with its partners\n",
           (unsigned long long)r, shape_name[s], who);
    arts_test_fail();
  }
}

static void open_event(arts_guid_t e) {
  arts_event_satisfy_slot(e, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void start_round(uint64_t r, const uint64_t *base, arts_guid_t db);

/* depv[0]: the block, RW, on rank 1.  paramv[P_INDEX]: 1 for E1, 2 for E2. */
static void partner_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  unsigned int s = shape_of(paramv, r);
  unsigned int word = paramv[P_INDEX] == 1u ? WD_E1 : WD_E2;
  uint64_t *b = (uint64_t *)depv[0].ptr;
  if (b == NULL) {
    fail_round(r, s, "a partner has no pointer");
    return;
  }
  b[word] = tag(word, r);
  meet(r, s, word == WD_E1 ? "E1" : "E2");
  arts_db_release(depv[0].guid);
  (void)atomic_fetch_add_explicit(&g_done, 1u, memory_order_release);
}

/* depv[0]: the block, RW, on rank 1. */
static void e0_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  unsigned int s = shape_of(paramv, r);
  arts_guid_t db = depv[0].guid;
  uint64_t *b = (uint64_t *)depv[0].ptr;
  if (g_turn_begins != NULL) {
    g_turn_begins(r, s, db);
  }
  if (b == NULL) {
    fail_round(r, s, "E0 has no pointer");
    return;
  }
  b[WD_E0] = tag(WD_E0, r);
  if (s == S_CHAIN) {
    if (g_open_gate != NULL) {
      g_open_gate((arts_guid_t)paramv[P_GATE_X]);
    } else {
      open_event((arts_guid_t)paramv[P_GATE_X]);
    }
    arts_db_release(db);
    return;
  }
  atomic_store_explicit(&g_met, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_done, 0u, memory_order_relaxed);
  uint64_t p[P_COUNT];
  memcpy(p, paramv, sizeof(p));
  for (unsigned int k = 1u; k <= partners_of(s); k++) {
    p[P_INDEX] = k;
    arts_guid_t e = arts_edt_create(
        partner_edt, P_COUNT, p, 1, NULL,
        &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                           .completion_event = (arts_guid_t)p[P_LATCH],
                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, e, 0, DB_MODE_RW);
  }
  open_event((arts_guid_t)paramv[P_GATE_W]);
  meet(r, s, "E0");
  if (publishes(s)) {
    arts_db_publish(db);
    b[WD_E0B] = tag(WD_E0B, r);
  }
  if (!wait_count(&g_done, partners_of(s))) {
    fail_round(r, s, "E0 never saw its partners' releases return");
  }
  if (g_before_last_release != NULL) {
    g_before_last_release(r, s);
  }
  if (s == S_EDTEND) {
    return;
  }
  if (s == S_PUBDOWN) {
    arts_db_downgrade_release(db);
    if (b[WD_E0] != tag(WD_E0, r) || b[WD_E0B] != tag(WD_E0B, r)) {
      fail_round(r, s, "E0's words changed under its read hold");
    }
  } else {
    arts_db_release(db);
  }
  if (g_turn_ends != NULL) {
    g_turn_ends(r, s);
  }
}

/* depv[0]: the block, RW, on rank 1; depv[1]: the gate E0 opens. */
static void x_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  unsigned int s = shape_of(paramv, r);
  uint64_t *b = (uint64_t *)depv[0].ptr;
  if (b == NULL) {
    fail_round(r, s, "X has no pointer");
    open_event((arts_guid_t)paramv[P_GATE_W]);
    return;
  }
  if (b[WD_E0] != tag(WD_E0, r)) {
    fail_round(r, s, "X's turn did not find E0's word");
  }
  b[WD_X] = tag(WD_X, r);
  open_event((arts_guid_t)paramv[P_GATE_W]);
  arts_db_release(depv[0].guid);
  if (g_turn_ends != NULL) {
    g_turn_ends(r, s);
  }
}

/* depv[0]: the block, RW, on rank 0 (its home); depv[1]: the gate rank 1
 * opens inside its turn. */
static void w_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  unsigned int s = shape_of(paramv, r);
  uint64_t *b = (uint64_t *)depv[0].ptr;
  if (b == NULL) {
    fail_round(r, s, "W has no pointer");
    return;
  }
  unsigned int want = words_of(s);
  unsigned int found = 0u;
  for (unsigned int i = 0; i < WORDS; i++) {
    if ((want & (1u << i)) != 0u && b[i] == tag(i, r)) {
      found |= 1u << i;
    }
  }
  if (found != want) {
    printf("FAIL: " NAME " round %llu (%s): W found words %x of rank 1's "
           "round, which wrote %x\n",
           (unsigned long long)r, shape_name[s], found, want);
    arts_test_fail();
  }
  b[WD_REC] = (r << 8) | (found == want ? 1u : 0u);
  unsigned int mine = want | (1u << WD_W);
  for (unsigned int i = 0; i < WORDS; i++) {
    if ((mine & (1u << i)) != 0u) {
      b[i] = tag(WD_W, r);
    }
  }
  long start = now_ms();
  while (now_ms() - start < W_HOLD_MS) {
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    if ((mine & (1u << i)) != 0u && b[i] != tag(WD_W, r)) {
      printf("FAIL: " NAME " round %llu (%s): word %u changed under W's write "
             "turn to 0x%llx\n",
             (unsigned long long)r, shape_name[s], i, (unsigned long long)b[i]);
      arts_test_fail();
    }
  }
}

/* depv[0]: the block, RO; depv[1]: the round's latch. */
static void checker_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t r = paramv[P_ROUND];
  unsigned int s = shape_of(paramv, r);
  arts_guid_t db = depv[0].guid;
  const uint64_t *b = (const uint64_t *)depv[0].ptr;
  if (b == NULL) {
    fail_round(r, s, "the checker has no pointer");
  } else {
    unsigned int mine = words_of(s) | (1u << WD_W);
    if (b[WD_REC] != ((r << 8) | 1u)) {
      printf("FAIL: " NAME " round %llu (%s): W's record is 0x%llx\n",
             (unsigned long long)r, shape_name[s],
             (unsigned long long)b[WD_REC]);
      arts_test_fail();
    }
    for (unsigned int i = 0; i < WORDS; i++) {
      if ((mine & (1u << i)) != 0u && b[i] != tag(WD_W, r)) {
        printf("FAIL: " NAME " round %llu (%s): final word %u is 0x%llx\n",
               (unsigned long long)r, shape_name[s], i,
               (unsigned long long)b[i]);
        arts_test_fail();
      }
    }
  }
  if (r < paramv[P_ROUNDS]) {
    start_round(r + 1u, paramv, db);
    return;
  }
  arts_db_destroy(db);
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " %llu rounds\n",
           (unsigned long long)paramv[P_ROUNDS]);
  }
  arts_shutdown();
}

static void start_round(uint64_t r, const uint64_t *base, arts_guid_t db) {
  unsigned int s = shape_of(base, r);
  /* E0, its partners, W and, in a chain, X. */
  int32_t edts = (int32_t)(2u + partners_of(s) + (s == S_CHAIN ? 1u : 0u));
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(edts);
  lh.auto_destroy = true;
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.rank = 0u;
  gh.auto_destroy = true;
  uint64_t p[P_COUNT];
  memcpy(p, base, sizeof(p));
  p[P_ROUND] = r;
  p[P_LATCH] = (uint64_t)arts_event_create(&lh);
  p[P_GATE_W] = (uint64_t)arts_event_create(&gh);
  p[P_GATE_X] = s == S_CHAIN ? (uint64_t)arts_event_create(&gh) : 0u;
  p[P_INDEX] = 0u;
  arts_guid_t latch = (arts_guid_t)p[P_LATCH];
  arts_guid_t c = arts_edt_create(
      checker_edt, P_COUNT, p, 2, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, c, 0, DB_MODE_RO);
  arts_add_dependence(latch, c, 1, DB_MODE_SCALAR);
  arts_guid_t w =
      arts_edt_create(w_edt, P_COUNT, p, 2, NULL,
                      &(arts_edt_hint_t){.rank = 0u,
                                         .completion_event = latch,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, w, 0, DB_MODE_RW);
  arts_add_dependence((arts_guid_t)p[P_GATE_W], w, 1, DB_MODE_SCALAR);
  if (s == S_CHAIN) {
    arts_guid_t x =
        arts_edt_create(x_edt, P_COUNT, p, 2, NULL,
                        &(arts_edt_hint_t){.rank = 1u,
                                           .completion_event = latch,
                                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, x, 0, DB_MODE_RW);
    arts_add_dependence((arts_guid_t)p[P_GATE_X], x, 1, DB_MODE_SCALAR);
  }
  arts_guid_t e0 =
      arts_edt_create(e0_edt, P_COUNT, p, 1, NULL,
                      &(arts_edt_hint_t){.rank = 1u,
                                         .completion_event = latch,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, e0, 0, DB_MODE_RW);
}

/* The shapes named by a comma-separated list, four bits each; 0 when a name
 * is unknown or there are more than sixteen. */
static uint64_t parse_shapes(const char *list, uint64_t *n) {
  uint64_t packed = 0u;
  *n = 0u;
  const char *at = list;
  while (*at != '\0') {
    size_t len = strcspn(at, ",");
    unsigned int s = S_COUNT;
    for (unsigned int k = 0; k < S_COUNT; k++) {
      if (strlen(shape_name[k]) == len &&
          strncmp(at, shape_name[k], len) == 0) {
        s = k;
      }
    }
    if (s == S_COUNT || *n == 16u) {
      *n = 0u;
      return 0u;
    }
    packed |= (uint64_t)s << (4u * *n);
    (*n)++;
    at += len;
    if (*at == ',') {
      at++;
    }
  }
  return packed;
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  uint64_t p[P_COUNT] = {0};
  p[P_ROUNDS] = ROUNDS;
  p[P_NSHAPES] = S_COUNT;
  for (unsigned int k = 0; k < S_COUNT; k++) {
    p[P_SHAPES] |= (uint64_t)k << (4u * k);
  }
  if (argc > 1) {
    p[P_SHAPES] = parse_shapes(argv[1], &p[P_NSHAPES]);
  }
  if (argc > 2) {
    p[P_ROUNDS] = strtoull(argv[2], NULL, 10);
  }
  if (argc > 3 || p[P_NSHAPES] == 0u || p[P_ROUNDS] == 0u ||
      arts_get_total_ranks() < 2u) {
    printf("FAIL: " NAME " needs two ranks; arguments: [shape,...] "
           "[rounds]\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  void *ptr = NULL;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = 0u;
  arts_guid_t db = arts_db_create(&ptr, WORDS * sizeof(uint64_t), ARTS_DB,
                                  ARTS_DB_PROP_NONE, &h);
  uint64_t *b = (uint64_t *)ptr;
  if (b == NULL) {
    printf("FAIL: " NAME " the create returned no pointer\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    b[i] = 0u;
  }
  arts_db_release(db);
  start_round(1u, p, db);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
