/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_blocks — a ready EDT is asked for with the blocks it holds, and
 * goes with them, whitebox.
 *
 * Usage: edt_steal_blocks <mode> <home>, every rank with one worker; the
 * blocks' home is that rank: 0 is asked, 1 asks.
 *
 * A body on rank 0's one worker makes blocks of 1 MiB and the EDTs that acquire
 * them, waits until they are queued and nothing but they holds the blocks, has
 * rank 1 ask, and ends once the answer is given.  Behind n EDTs that are to go
 * in one gift n more wait, since half of what waits stays; they may not go.  An
 * EDT that goes runs on rank 1, one that stays on rank 0, once each; it finds
 * what was written before it, and a reader on rank 0 finds what it wrote.  The
 * counters say what went: the images and each buffer's bytes once, but for a
 * written block that the asker's memory has as its home.
 *
 *   none        no block
 *   reads       two read blocks
 *   reads_two   two such EDTs, of blocks of their own, in one gift
 *   reads_one   two EDTs that read one block
 *   mixed       one that holds nothing, one that reads and, where a written
 *               block goes, one that writes, in one gift
 *   refused     the asker has no memory: the EDT is back in a deque and in
 *               its kind's count, the ask gets none, and the next one gets
 *               the EDT
 *   alone       one written block, one read; where the cell lets no written
 *               block go, the EDT stays and the ask gets none
 *   writes_two  two written blocks
 *   two_slots   one block in a read slot and in a written one
 *   held        two EDTs of the rank write one block: both stay
 *   values      two slots with a value each, and the move of an EDT with blocks
 *               is dear: it holds none, and goes
 *   dear        the move of an EDT with blocks takes longer than its stay, that
 *               of one without does not: it is not taken
 */

#include "arts.h"

#define STEAL_TEST "edt_steal_blocks"
#include "arts/coherence/move.h"
#include "arts/edt.h"
#include "arts/edt_steal.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"
#include "edt_steal_steps.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Without the steps' hooks this program registers nowhere. */
#ifdef ARTS_DEBUG_INJECTION

#define BYTES ((uint64_t)1 << 20)
#define WORDS (BYTES / sizeof(uint64_t))

/* Whether a written block goes: the build says so (EDT_STEAL_WRITES_GO), and
 * every mode with one fails where it is wrong. */
#ifdef EDT_STEAL_WRITES_GO
#define WRITE_GOES true
#else
#define WRITE_GOES false
#endif

/* The first word of a block's pattern: as made, and as an EDT writes it. */
#define MADE ((uint64_t)1 << 32)
#define WRITTEN ((uint64_t)2 << 32)
#define KIND 5u

enum mode {
  NONE,
  READS,
  READS_TWO,
  READS_ONE,
  MIXED,
  REFUSED,
  ALONE,
  WRITES_TWO,
  TWO_SLOTS,
  HELD,
  VALUES,
  DEAR,
  MODES
};
static const char *const mode_name[MODES] = {
    "none",  "reads",      "reads_two", "reads_one", "mixed",  "refused",
    "alone", "writes_two", "two_slots", "held",      "values", "dear"};
static enum mode g_m = MODES;
static unsigned int g_home;

#define MOVERS_MAX 3u
static unsigned int movers(void) {
  switch (g_m) {
  case READS_TWO:
  case READS_ONE:
  case HELD:
    return 2u;
  case MIXED:
    return WRITE_GOES ? 3u : 2u;
  default:
    return 1u;
  }
}
/* On ranks 0 and 1: the runtime lets no EDT take what this one holds. */
static bool g_stays;
static bool goes(void) { return g_m != DEAR && g_m != HELD && !g_stays; }

/* On rank 0. */
static arts_guid_t g_edt[MOVERS_MAX];
/* Of each, what the test makes of it. */
struct made {
  arts_edt_dep_t dep[2];
  uint32_t slots;
};
static struct made g_made_edt[MOVERS_MAX];
static uint64_t g_at;
/* What the gift takes along. */
static uint64_t g_leaves;

static void expect_block(const char *what, const void *ptr, uint64_t base) {
  const uint64_t *w = (const uint64_t *)ptr;
  for (uint64_t i = 0; i < WORDS; i++) {
    if (w == NULL || w[i] != base + i) {
      fail(what, w == NULL ? 0u : w[i], base + i);
      return;
    }
  }
}

static void write_block(void *ptr, uint64_t base) {
  uint64_t *w = (uint64_t *)ptr;
  for (uint64_t i = 0; w != NULL && i < WORDS; i++) {
    w[i] = base + i;
  }
}

static arts_guid_t make_block(void) {
  void *ptr = NULL;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = g_home;
  const arts_guid_t block =
      arts_db_create(&ptr, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  write_block(ptr, MADE);
  arts_db_release(block);
  return block;
}

static void slot(struct made *e, arts_guid_t block,
                 arts_db_access_mode_t mode) {
  arts_edt_dep_t *d = &e->dep[e->slots++];
  d->guid = block;
  d->mode = mode;
}

static void make(void) {
  memset(g_made_edt, 0, sizeof(g_made_edt));
  struct made *e = g_made_edt;
  switch (g_m) {
  case READS_TWO:
    slot(&e[1], make_block(), DB_MODE_RO);
    slot(&e[1], make_block(), DB_MODE_RO);
    /* fall through */
  case READS:
  case REFUSED:
    slot(&e[0], make_block(), DB_MODE_RO);
    slot(&e[0], make_block(), DB_MODE_RO);
    break;
  case READS_ONE: {
    const arts_guid_t block = make_block();
    slot(&e[0], block, DB_MODE_RO);
    slot(&e[1], block, DB_MODE_RO);
    break;
  }
  case MIXED:
    slot(&e[1], make_block(), DB_MODE_RO);
    if (WRITE_GOES) {
      slot(&e[2], make_block(), DB_MODE_RW);
    }
    break;
  case ALONE:
    slot(&e[0], make_block(), DB_MODE_RW);
    slot(&e[0], make_block(), DB_MODE_RO);
    break;
  case WRITES_TWO:
    slot(&e[0], make_block(), DB_MODE_RW);
    slot(&e[0], make_block(), DB_MODE_RW);
    break;
  case TWO_SLOTS: {
    const arts_guid_t block = make_block();
    slot(&e[0], block, DB_MODE_RO);
    slot(&e[0], block, DB_MODE_RW);
    break;
  }
  case HELD: {
    const arts_guid_t block = make_block();
    slot(&e[0], block, DB_MODE_RW);
    slot(&e[1], block, DB_MODE_RW);
    break;
  }
  case DEAR:
    slot(&e[0], make_block(), DB_MODE_RO);
    break;
  case VALUES:
    slot(&e[0], (arts_guid_t)7u, DB_MODE_SCALAR);
    slot(&e[0], (arts_guid_t)8u, DB_MODE_SCALAR);
    break;
  default:
    break;
  }
}

/* A write goes home as it ends, so a block whose home asks is there. */
#if defined(ARTS_READ_SOURCE_OWNER)
#define HOME_HAS_BYTES false
#else
#define HOME_HAS_BYTES true
#endif
/* Whether each acquisition off the home has a buffer of its own. */
#if defined(ARTS_VALIDITY_FLUSH)
#define OWN_COPIES true
#else
#define OWN_COPIES false
#endif

/* Of EDT `k`, which `before` others of the gift went before. */
static uint64_t leaves_of(unsigned int k, unsigned int before) {
  const struct made *e = &g_made_edt[k];
  uint64_t bytes = sizeof(struct arts_edt_s) + sizeof(uint64_t) +
                   (e->slots * sizeof(arts_edt_dep_t));
  for (uint32_t s = 0; s < e->slots; s++) {
    const bool value = e->dep[s].mode == DB_MODE_SCALAR;
    const bool written = e->dep[s].mode == DB_MODE_RW;
    const bool same_as_next =
        s + 1u < e->slots && e->dep[s].guid == e->dep[s + 1u].guid;
    const bool there = written && HOME_HAS_BYTES && g_home == 1u;
    const bool shared =
        g_m == READS_ONE && before != 0u && !(OWN_COPIES && g_home != 0u);
    bytes += value || same_as_next || there || shared ? 0u : BYTES;
  }
  return bytes;
}

/* ---- the EDTs ---- */

/* The EDT that may move.  paramv: its number */
static void mover(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  /* The rank's one worker runs the two that write one block in turn. */
  static bool second;
  const uint64_t base = g_m == HELD && second ? WRITTEN : MADE;
  second = true;
  for (uint32_t s = 0; s < depc; s++) {
    if (g_m != VALUES) {
      expect_block("a block as the EDT finds it", depv[s].ptr, base);
    }
  }
  for (uint32_t s = 0; s < depc; s++) {
    if (depv[s].mode == DB_MODE_RW) {
      write_block(depv[s].ptr, WRITTEN);
    }
  }
  report_run(paramv[0]);
}

static void filler(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  expect("the rank of an EDT that nobody took", arts_get_current_rank(), 0u);
}

/* On rank 1. */
static void stays_there(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  g_stays = true;
}

/* Nothing but the EDT, which waits in a deque, holds its blocks.  Whether an
 * EDT may take a block it writes is the cell's own answer: no while the block
 * has another holder, and in some cells always.  `alone` goes by it where the
 * build does not say that a written block goes. */
static void at_rest(arts_guid_t edt) {
  arts_shared_ptr_t h = arts_route_table_lookup_edt(edt);
  if (h == NULL) {
    fail("a queued EDT is not on its rank", 0u, 1u);
    return;
  }
  const uint64_t begin = arts_get_time_stamp();
  while (!arts_move_may_go((const struct arts_edt_s *)arts_shared_get(h),
                           ARTS_NET_MSG_MAX)) {
    if (g_m == ALONE && !WRITE_GOES &&
        arts_get_time_stamp() - begin > 1000u * MS) {
      g_stays = true;
      (void)pinned(1u, stays_there, 0, NULL, 0, 0u, NULL_GUID);
      break;
    }
    if (gives_up(begin)) {
      fail("a queued EDT may not go", 1u, 0u);
      break;
    }
  }
  arts_shared_release(&h);
}

/* ---- the asker's memory ---- */

static _Atomic(uint64_t) g_refusals;
static bool refuse_once(arts_guid_t db, uint64_t size) {
  (void)db;
  (void)size;
  if (load(&g_refusals) != 0u) {
    return false;
  }
  store(&g_refusals, 1u);
  return true;
}

/* dear: what the asker says of an EDT with blocks is more than any stay. */
static bool dear_ask(const struct arts_msg_header_s *packet) {
  if (packet->message_type == MSG_EDT_STEAL_ASK) {
    /* The hook sees the packet before it is acted on, in the buffer it came
     * in. */
    ((struct arts_msg_edt_steal_ask_packet_s *)(uintptr_t)packet)->move_ns[1] =
        FORCED_STAY_NS + 1u;
  }
  return false;
}

/* ---- the first body ---- */

/* The EDT that is taken next, by its number.  One that stays and whose deque
 * came first was put back at once. */
static unsigned int taken_next(unsigned int n) {
  while (arts_test_status() == 0 && g_at < load(&g_steps)) {
    const arts_guid_t e = g_step[g_at].edt;
    for (unsigned int i = 0; i < n; i++) {
      if (e == g_edt[i]) {
        return i;
      }
    }
    step_put_back(&g_at, e);
  }
  return 0u;
}

/* Each EDT joins; `went` gets them in this order.  Those that waited for
 * another rank's bytes were queued by the progress thread, in a deque of its
 * own. */
static void all_join(unsigned int n, arts_guid_t *went) {
  for (unsigned int i = 0; i < n; i++) {
    const unsigned int k = taken_next(n);
    went[i] = g_edt[k];
    g_leaves += leaves_of(k, i);
    joins(&g_at, went[i], arts_steal_forced.mean_ns);
  }
}

/* The two that write one block: each is put back once.  In one deque the first
 * hides the other one; the first may also lie in the deque of the progress
 * thread that queued it, and then either is judged first. */
static void both_stay(void) {
  bool back[2] = {false, false};
  do {
    const unsigned int i = g_step[g_at].edt == g_edt[1] ? 1u : 0u;
    if (back[i]) {
      fail("times an EDT that stays was taken", 2u, 1u);
      return;
    }
    back[i] = true;
    step_put_back(&g_at, g_edt[i]);
  } while (arts_test_status() == 0 && g_at < load(&g_steps) &&
           g_step[g_at].edt != NULL_GUID);
}

/* paramv: the reader that ends the test */
static void first(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int n = movers();
  make();
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.id = KIND;
  uint32_t judged = 1u;
  for (unsigned int i = 0; i < n; i++) {
    struct made *e = &g_made_edt[i];
    const uint64_t p[1] = {i};
    g_edt[i] = arts_edt_create(mover, 1, p, e->slots, e->dep, &h);
    /* The EDTs of one deque are taken in the order they were made. */
    queued_reaches(i + 1u);
    if (g_m != HELD) {
      at_rest(g_edt[i]);
    }
  }
  for (unsigned int i = 0; i < n; i++) {
    for (uint32_t s = 0; s < g_made_edt[i].slots; s++) {
      if (g_made_edt[i].dep[s].mode == DB_MODE_RW) {
        arts_edt_satisfy_slot((arts_guid_t)paramv[0], judged++,
                              g_made_edt[i].dep[s].guid, DB_MODE_RO);
      }
    }
  }
  while (judged < 3u) {
    arts_edt_satisfy_slot((arts_guid_t)paramv[0], judged++, NULL_GUID,
                          DB_MODE_SCALAR);
  }
  /* Of more slots than an EDT that goes has. */
  const unsigned int more = goes() && n > 1u ? n : 0u;
  arts_edt_dep_t d[ARTS_EDT_GIFT_SLOTS_MAX + 1u];
  memset(d, 0, sizeof(d));
  for (unsigned int s = 0; s <= ARTS_EDT_GIFT_SLOTS_MAX; s++) {
    d[s].mode = DB_MODE_SCALAR;
  }
  h.id = 0u;
  for (unsigned int i = 0; i < more; i++) {
    (void)arts_edt_create(filler, 0, NULL, ARTS_EDT_GIFT_SLOTS_MAX + 1u, d, &h);
  }
  queued_reaches(n + more);
  kind_reaches(KIND, n);

  tell(1u, 0u, n);
  uint64_t from = answered(0u, n);
  arts_guid_t went[MOVERS_MAX];
  takes_ask(&g_at);
  if (!goes()) {
    if (g_m == HELD) {
      both_stay();
    }
    none_sent(&g_at,
              g_m == DEAR ? ARTS_STEAL_NONE_SHORT : ARTS_STEAL_NONE_HELD);
    expect("EDTs queued after the NONE", queued(), n);
    return;
  }
  all_join(n, went);
  if (g_m == REFUSED) {
    g_leaves = 0u;
    none_sent(&g_at, ARTS_STEAL_NONE_HELD);
    expect("EDTs queued after the refusal", queued(), 1u);
    expect("EDTs of the kind queued after the refusal", kind_queued(KIND), 1u);
    tell(1u, 0u, 1u);
    (void)answered(from, 1u);
    takes_ask(&g_at);
    all_join(1u, went);
  }
  given(&g_at, went, n);
  expect("EDTs queued after the gift", queued(), more);
  expect("EDTs of the kind queued after the gift", kind_queued(KIND), 0u);
}

/* ---- the end ---- */

/* On rank 0, after every EDT of the test; from slot 1 on the written blocks. */
static void judged_here(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  for (unsigned int i = 0; i < movers(); i++) {
    ran_once_on(i, goes() ? 1u : 0u);
  }
  steps_end("the rank asked", g_at);
  counts_are_the_steps();
  COUNT_IS(BYTES_EDT_STEAL_GIVEN, goes() ? g_leaves : 0u);
  for (uint32_t s = 1; s < depc; s++) {
    if (depv[s].mode == DB_MODE_RO) {
      expect_block("a block after its writer", depv[s].ptr, WRITTEN);
    }
  }
}

static void judged_there(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  answers_in();
  if (g_m == REFUSED) {
    asked_and_got(&g_at, 1u, 0u);
  }
  asked_and_got(&g_at, movers(), goes() ? movers() : 0u);
  if (g_m == NONE || g_m == VALUES || g_m == READS) {
    /* Under which kind this rank files the move. */
    unsigned int filed[2] = {0u, 0u};
    for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
      for (unsigned int i = 0; i < 2u * ARTS_STEAL_LAST; i++) {
        filed[i / ARTS_STEAL_LAST] +=
            load(&arts_node_info.steal_rows[t].ready[i]) != 0u ? 1u : 0u;
      }
    }
    expect("moves filed as without blocks", filed[0], g_m == READS ? 0u : 1u);
    expect("moves filed as with blocks", filed[1], g_m == READS ? 1u : 0u);
  }
  steps_end("the asker", g_at);
  counts_are_the_steps();
  COUNT_IS(BYTES_EDT_STEAL_GIVEN, 0u);
}

static void ends(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: " STEAL_TEST " %s %u, the EDTs %s\n", g_mode, g_home,
                goes() ? "go" : "stay");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (g_m == MODES || arts_get_workers_per_rank() != 1u ||
      g_home >= arts_get_total_ranks()) {
    fail("usage, or the workers of a rank", arts_get_workers_per_rank(), 1u);
    arts_shutdown();
    return;
  }
  const arts_guid_t group = after(1u);
  const arts_guid_t judged = after(2u);
  arts_add_dependence(judged, pinned(0u, ends, 0, NULL, 1, 0u, NULL_GUID), 0,
                      DB_MODE_SCALAR);
  const arts_guid_t here = pinned(0u, judged_here, 0, NULL, 3, 0u, judged);
  arts_add_dependence(group, here, 0, DB_MODE_SCALAR);
  arts_add_dependence(group, pinned(1u, judged_there, 0, NULL, 1, 0u, judged),
                      0, DB_MODE_SCALAR);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.worker = 0u;
  h.group = group;
  const uint64_t p[1] = {(uint64_t)here};
  (void)arts_edt_create(first, 1, p, 0, NULL, &h);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc == 3) {
    g_mode = argv[1];
    unsigned int m = 0;
    while (m < MODES && strcmp(g_mode, mode_name[m]) != 0) {
      m++;
    }
    g_m = (enum mode)m;
    g_home = (unsigned int)strtoul(argv[2], NULL, 10);
  }
  force_and_record();
  arts_dispatch_aside_hook = g_m == DEAR || g_m == VALUES ? dear_ask : NULL;
  if (g_m == REFUSED) {
    arts_move_refuse_hook = refuse_once;
  }
  return arts_rt(argc, argv);
}

#endif /* ARTS_DEBUG_INJECTION */
