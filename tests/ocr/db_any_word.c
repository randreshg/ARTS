/* SPDX-License-Identifier: Apache-2.0
 *
 * Any word of a data block names it at every entry that takes one.  A block's
 * word is [home + 1 | size class | position], and the word start + k names the
 * block's byte k; an entry reduces the word to its start, and an acquired slot
 * keeps the word it was given while its pointer is the block's byte the word
 * names.  Every case below creates its own block of LEN bytes whose byte i
 * holds pat_f(i), and every access to it is ordered by happens-before (a
 * stage's successor starts from its completion event, which fires after its
 * holds are released), so the program is a CDAG program and runs on every arm.
 * The cases run one after another from rank 0, once for each home in
 * {rank 0, rank 1} and each pair (r, q) of an executing and a verifying rank,
 * rank 0 alone on one rank.  A case whose stages do not create its block
 * starts with a stage on rank 0 that makes it and hands it on as its result:
 * no continuation writes a block, so every operation of the run follows the
 * completion of each EDT that wrote one, and the end leaves nothing undone.
 *
 * argv[1] picks the shapes:
 *   words    interior words in dependence slots:
 *              ro      five RO slots of one block by five words, on the home's
 *                      rank and on another: each slot's guid is the word given,
 *                      its mode the mode given, its pointer the block's byte
 *                      the word names (the bytes there are the block's), the
 *                      slots' pointers differ as their words do, and the
 *                      public queries (arts_db_start, arts_db_offset,
 *                      arts_db_home, arts_db_size_bound) agree with the word;
 *              rw      an RW slot by an interior word whose pointer is written
 *                      through, then every byte of the block read through the
 *                      start by an RO reader on another rank;
 *              two     two slots of one block by two words in two modes (the
 *                      RO slot's word lower and higher than the RW slot's, in
 *                      either slot order, four layouts): one acquisition, both
 *                      pointers the bytes their words name (they differ as
 *                      the words do), one release ending both slots' hold,
 *                      and the write read back by start on another rank;
 *              carry   an event's data, an EDT's result, a satisfy and a
 *                      dependence on a value, each an interior word of the
 *                      block in a DB_MODE_SCALAR slot: delivered as given, with
 *                      no pointer;
 *              holder  arts_db_destroy by an interior word from an EDT whose
 *                      slot holds the block by another word;
 *            and, at the end of each case, arts_db_destroy by an interior word
 *            from a rank that holds nothing.
 *   hold     arts_db_release and arts_db_destroy by an interior word, on a
 *            hold that is a dependence slot (a slot of the block by another
 *            word) and on the creating EDT's own hold: the slot reads as the
 *            call leaves it (release: NULL_GUID, no pointer, DB_MODE_NULL),
 *            the writes made so far are what an EDT created after the call on
 *            another rank reads, and the EDT, which waits for that EDT, keeps
 *            running: a call that found no hold leaves the write turn with the
 *            EDT, so a writer on another rank never runs and the EDT's wait
 *            ends in FAIL;
 *   downgrade  arts_db_downgrade_release by an interior word on the same two
 *            kinds of hold: the slot keeps its word and pointer in DB_MODE_RO
 *            and a reader on another rank reads the writes (an arm that admits
 *            a reader on another rank while a rank reads a block it wrote);
 *   publish  arts_db_publish by an interior word on the same two kinds of
 *            hold: the slot is as it was, the writes are what a reader on
 *            another rank reads (an arm that admits one while the writer holds
 *            the block);
 *   near     downgrade and publish with the reader on the caller's own rank,
 *            for the arms where a reader on another rank waits for the write
 *            hold's end (publish) or for the rank to hold nothing (downgrade
 *            where the turn's bytes go back at its end): the slot checks of
 *            both calls.
 *
 * A destroy that does not name the block ends the run at the home that misses
 * it, and one that did nothing leaves the block's descriptors for the
 * teardown's quiescence check.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define NAME "db_any_word"
#define LEN 1000u
#define WIN 8u
#define WAIT_MS 15000L
#define NPV 8u
#define MAX_CASES 64u

#define FAIL(...)                                                              \
  do {                                                                         \
    printf("FAIL: " NAME " " __VA_ARGS__);                                     \
    printf("\n");                                                              \
    arts_test_fail();                                                          \
  } while (0)

enum shape { SH_WORDS, SH_HOLD, SH_DOWNGRADE, SH_PUBLISH, SH_NEAR };
enum kind {
  K_RO,
  K_RW,
  K_TWO,
  K_CARRY,
  K_HOLDER,
  K_DEP_REL,
  K_DEP_DG,
  K_DEP_PUB,
  K_DEP_DEST,
  K_CRE_REL,
  K_CRE_DG,
  K_CRE_PUB,
  K_CRE_DEST
};

typedef struct {
  unsigned kind;
  unsigned home;
  unsigned r;
  unsigned q;
  unsigned var;
} case_t;

/* Rank 0 only: the case list and its cursor are read by the continuations,
 * which all run there, and written before the first one is created. */
static case_t g_cs[MAX_CASES];
static unsigned g_ncs;
static unsigned g_shape;

/* Raised by the closing EDT of each far reader, on its waiter's rank, and read
 * by the waiter: release by the one, acquire by the other. */
static _Atomic(uint32_t) g_flag;

static uint8_t pat_f(uint64_t i) {
  return (uint8_t)(i * 131u + 17u + (i >> 8) * 29u);
}
static uint8_t pat_h(uint64_t i) { return (uint8_t)(pat_f(i) ^ 0xc3u); }
static uint8_t expect_byte(uint64_t i, uint64_t wlo, uint64_t whi) {
  return (i >= wlo && i < whi) ? pat_h(i) : pat_f(i);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* The block's every byte as the window [wlo, whi) and the creation pattern
 * give. */
static int block_ok(const uint8_t *base, uint64_t wlo, uint64_t whi,
                    const char *who) {
  if (base == NULL) {
    FAIL("%s: no pointer", who);
    return 0;
  }
  for (uint64_t i = 0; i < LEN; i++) {
    if (base[i] != expect_byte(i, wlo, whi)) {
      FAIL("%s: byte %llu of the block is 0x%02x, expected 0x%02x", who,
           (unsigned long long)i, base[i], expect_byte(i, wlo, whi));
      return 0;
    }
  }
  return 1;
}

/* A slot that acquired the block by start + off: the word and the mode as
 * given, the queries, and the bytes at the pointer (the whole block for the
 * start itself). */
static int view_ok(const arts_edt_dep_t *d, arts_guid_t start, uint64_t off,
                   arts_db_access_mode_t mode, uint64_t wlo, uint64_t whi,
                   const char *who) {
  if (d->guid != start + (arts_guid_t)off || d->mode != mode) {
    FAIL("%s: slot holds word %lld mode %d, expected word %lld mode %d", who,
         (long long)d->guid, (int)d->mode,
         (long long)(start + (arts_guid_t)off), (int)mode);
    return 0;
  }
  if (arts_db_start(d->guid) != start || arts_db_offset(d->guid) != off ||
      arts_db_home(d->guid) != arts_db_home(start) ||
      arts_db_size_bound(d->guid) < LEN) {
    FAIL("%s: the queries of word %lld read start %lld offset %llu", who,
         (long long)d->guid, (long long)arts_db_start(d->guid),
         (unsigned long long)arts_db_offset(d->guid));
    return 0;
  }
  if (d->ptr == NULL) {
    FAIL("%s: slot of word %lld has no pointer", who, (long long)d->guid);
    return 0;
  }
  const uint8_t *p = (const uint8_t *)d->ptr;
  if (off == 0u) {
    return block_ok(p, wlo, whi, who);
  }
  for (uint64_t j = 0; j < WIN && off + j < LEN; j++) {
    if (p[j] != expect_byte(off + j, wlo, whi)) {
      FAIL("%s: the pointer of word start+%llu reads 0x%02x at byte %llu, "
           "expected 0x%02x",
           who, (unsigned long long)off, p[j], (unsigned long long)(off + j),
           expect_byte(off + j, wlo, whi));
      return 0;
    }
  }
  return 1;
}

static int rel_ok(const arts_edt_dep_t *a, uint64_t offa,
                  const arts_edt_dep_t *b, uint64_t offb, const char *who) {
  if (a->ptr == NULL || b->ptr == NULL ||
      (const uint8_t *)b->ptr - (const uint8_t *)a->ptr !=
          (ptrdiff_t)offb - (ptrdiff_t)offa) {
    FAIL("%s: the pointers of the words at offsets %llu and %llu are not %lld "
         "bytes apart",
         who, (unsigned long long)offa, (unsigned long long)offb,
         (long long)offb - (long long)offa);
    return 0;
  }
  return 1;
}

static void write_window(uint8_t *p, uint64_t off) {
  for (uint64_t j = 0; j < WIN; j++) {
    p[j] = pat_h(off + j);
  }
}

static void next_case(uint64_t idx);

/* paramv: the case, the step just ended, the block's start.  depv[0]: the
 * ended stage's result (the block's start, for the stages that create it). */
static void k_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);

/* Creates `f` on `rank` with `depc` slots; its completion event starts the
 * continuation of the case at the next step. */
static arts_guid_t stage(arts_edt_t f, unsigned rank, const uint64_t *pv,
                         uint32_t depc, uint64_t idx, uint64_t step,
                         arts_guid_t g) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.auto_destroy = true;
  arts_guid_t e = arts_event_create(&eh);
  uint64_t kp[3] = {idx, step, (uint64_t)g};
  arts_guid_t k = arts_edt_create(k_edt, 3, kp, 1, NULL,
                                  &(arts_edt_hint_t){.rank = 0, .worker = 0});
  arts_add_dependence(e, k, 0, DB_MODE_SCALAR);
  return arts_edt_create(f, NPV, pv, depc, NULL,
                         &(arts_edt_hint_t){.rank = rank,
                                            .completion_event = e,
                                            .worker = ARTS_HINT_ANY_WORKER});
}

static arts_guid_t make_block(unsigned home) {
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = home;
  void *vp = NULL;
  arts_guid_t g = arts_db_create(&vp, LEN, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  if (g == NULL_GUID || vp == NULL || arts_db_start(g) != g ||
      arts_db_offset(g) != 0u || arts_db_home(g) != home ||
      arts_db_size_bound(g) < LEN) {
    FAIL("the create homed on rank %u returned word %lld pointer %p", home,
         (long long)g, vp);
    return NULL_GUID;
  }
  for (uint64_t i = 0; i < LEN; i++) {
    ((uint8_t *)vp)[i] = pat_f(i);
  }
  return g;
}

/* ---- stages ------------------------------------------------------------ */

/* pv[5]: the home.  No slot: the block is this EDT's own create, its hold
 * released at the EDT's end, before the completion hands the block on. */
static void maker_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = make_block((unsigned)pv[5]);
  if (g != NULL_GUID) {
    arts_edt_set_result(g);
  }
}

static const uint64_t ro_off[5] = {64u, 1u, LEN - 1u, 0u, 63u};

/* pv[1]: the block.  depv: five RO slots. */
static void ro_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  for (unsigned i = 0; i < 5u; i++) {
    if (!view_ok(&depv[i], g, ro_off[i], DB_MODE_RO, 0, 0, "ro")) {
      return;
    }
    if (!rel_ok(&depv[0], ro_off[0], &depv[i], ro_off[i], "ro")) {
      return;
    }
  }
}

#define RW_OFF 133u

/* pv[1]: the block.  depv[0]: RW by start + RW_OFF. */
static void rw_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (view_ok(&depv[0], (arts_guid_t)pv[1], RW_OFF, DB_MODE_RW, 0, 0, "rw")) {
    write_window((uint8_t *)depv[0].ptr, RW_OFF);
  }
}

/* pv[1]: the block, pv[6], pv[7]: the written window.  depv: RO by the start,
 * by a word inside the window and by the last byte's word. */
static void reader_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  uint64_t wlo = pv[6], whi = pv[7];
  (void)(view_ok(&depv[0], g, 0, DB_MODE_RO, wlo, whi, "reader") &&
         view_ok(&depv[1], g, wlo + 3u, DB_MODE_RO, wlo, whi, "reader") &&
         view_ok(&depv[2], g, LEN - 1u, DB_MODE_RO, wlo, whi, "reader") &&
         rel_ok(&depv[0], 0, &depv[1], wlo + 3u, "reader") &&
         rel_ok(&depv[0], 0, &depv[2], LEN - 1u, "reader"));
}

#define LO_OFF 13u
#define HI_OFF 700u

/* The two slots of case variant `var`: slot 0 and slot 1's mode and offset. */
static void two_layout(unsigned var, arts_db_access_mode_t mode[2],
                       uint64_t off[2]) {
  static const arts_db_access_mode_t m[4][2] = {{DB_MODE_RO, DB_MODE_RW},
                                                {DB_MODE_RW, DB_MODE_RO},
                                                {DB_MODE_RO, DB_MODE_RW},
                                                {DB_MODE_RW, DB_MODE_RO}};
  static const uint64_t o[4][2] = {
      {LO_OFF, HI_OFF}, {HI_OFF, LO_OFF}, {HI_OFF, LO_OFF}, {LO_OFF, HI_OFF}};
  for (unsigned i = 0; i < 2u; i++) {
    mode[i] = m[var][i];
    off[i] = o[var][i];
  }
}

/* The offset the RW slot's window starts at. */
static uint64_t two_rw_off(unsigned var) {
  arts_db_access_mode_t m[2];
  uint64_t o[2];
  two_layout(var, m, o);
  return m[0] == DB_MODE_RW ? o[0] : o[1];
}

/* pv[1]: the block, pv[4]: the variant.  depv: the two slots. */
static void two_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  arts_db_access_mode_t m[2];
  uint64_t o[2];
  two_layout((unsigned)pv[4], m, o);
  unsigned rw = m[0] == DB_MODE_RW ? 0u : 1u;
  unsigned ro = 1u - rw;
  if (!view_ok(&depv[0], g, o[0], m[0], 0, 0, "two") ||
      !view_ok(&depv[1], g, o[1], m[1], 0, 0, "two") ||
      !rel_ok(&depv[0], o[0], &depv[1], o[1], "two")) {
    return;
  }
  write_window((uint8_t *)depv[rw].ptr, o[rw]);
  /* One acquisition: the byte the RW pointer wrote is the byte the RO pointer
   * reads at the words' distance. */
  const uint8_t *seen =
      (const uint8_t *)depv[ro].ptr + ((ptrdiff_t)o[rw] - (ptrdiff_t)o[ro]);
  for (uint64_t j = 0; j < WIN; j++) {
    if (seen[j] != pat_h(o[rw] + j)) {
      FAIL("two: the write through word start+%llu is not read through word "
           "start+%llu",
           (unsigned long long)o[rw], (unsigned long long)o[ro]);
      return;
    }
  }
  (void)view_ok(&depv[ro], g, o[ro], DB_MODE_RO, o[rw], o[rw] + WIN, "two");
  (void)view_ok(&depv[rw], g, o[rw], DB_MODE_RW, o[rw], o[rw] + WIN, "two");
}

/* pv[1]: the block.  depv: the event's data, the completion's result, a
 * satisfy and a dependence on a value, all DB_MODE_SCALAR. */
static void carry_y_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  static const char *const via[4] = {"event data", "edt result", "satisfy",
                                     "dependence"};
  const arts_guid_t want[4] = {g + 3, g + 6, g + 37, g + 64};
  for (unsigned i = 0; i < 4u; i++) {
    if (depv[i].guid != want[i] || depv[i].mode != DB_MODE_SCALAR ||
        depv[i].ptr != NULL) {
      FAIL("%s of word %lld arrived as word %lld mode %d pointer %p", via[i],
           (long long)want[i], (long long)depv[i].guid, (int)depv[i].mode,
           depv[i].ptr);
    }
  }
}

static void carry_z_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_set_result((arts_guid_t)pv[1] + 6);
}

#define HOLDER_SLOT_OFF 222u
#define HOLDER_DESTROY_OFF 701u

/* pv[1]: the block.  depv[0]: RW by start + HOLDER_SLOT_OFF. */
static void holder_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  if (view_ok(&depv[0], g, HOLDER_SLOT_OFF, DB_MODE_RW, 0, 0, "holder")) {
    write_window((uint8_t *)depv[0].ptr, HOLDER_SLOT_OFF);
  }
  arts_db_destroy(g + HOLDER_DESTROY_OFF);
}

/* ---- the far reader of a hold and its waiter -------------------------- */

#define HOLD_OFF 40u
#define CALL_OFF 517u
#define FAR_RW_OFF 801u

/* pv[0]: the kind (RW reader for a release, RO for the others), pv[1]: the
 * block.  depv[0]: the slot. */
static void far_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)pv[1];
  int rw = pv[0] == K_DEP_REL || pv[0] == K_CRE_REL;
  uint64_t off = rw ? FAR_RW_OFF : 0u;
  if (view_ok(&depv[0], g, off, rw ? DB_MODE_RW : DB_MODE_RO, HOLD_OFF,
              HOLD_OFF + WIN, "far reader")) {
    (void)block_ok((const uint8_t *)depv[0].ptr - off, HOLD_OFF, HOLD_OFF + WIN,
                   "far reader");
  }
}

static void flag_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)pv;
  (void)depc;
  (void)depv;
  atomic_fetch_add_explicit(&g_flag, 1u, memory_order_release);
}

/* Starts the far reader of a hold on rank q, after the call, and waits for it
 * to complete.  The wait is legal: nothing the reader needs may depend on a
 * hold the call ended or gave up. */
static void spawn_far_and_wait(unsigned kind, arts_guid_t g, unsigned q,
                               uint32_t before) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.auto_destroy = true;
  arts_guid_t e = arts_event_create(&eh);
  /* The flag is this rank's, waited for by this body: another worker of the
   * rank sets it. */
  arts_guid_t fl = arts_edt_create(
      flag_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                         .worker = (arts_get_current_worker() + 1u) %
                                   arts_get_workers_per_rank()});
  arts_add_dependence(e, fl, 0, DB_MODE_SCALAR);
  uint64_t pv[NPV] = {kind, (uint64_t)g, 0, 0, 0, 0, 0, 0};
  int rw = kind == K_DEP_REL || kind == K_CRE_REL;
  arts_guid_t t = arts_edt_create(
      far_edt, NPV, pv, 1, NULL,
      &(arts_edt_hint_t){
          .rank = q, .completion_event = e, .worker = ARTS_HINT_ANY_WORKER});
  arts_edt_satisfy_slot(t, 0, rw ? g + FAR_RW_OFF : g,
                        rw ? DB_MODE_RW : DB_MODE_RO);
  long start = now_ms();
  while (atomic_load_explicit(&g_flag, memory_order_acquire) == before) {
    if (now_ms() - start > WAIT_MS) {
      FAIL("kind %u: the reader on rank %u never completed after the call by "
           "an interior word",
           kind, q);
      return;
    }
  }
}

/* The call by an interior word of the case's kind, on a hold the caller has
 * written through [HOLD_OFF, HOLD_OFF + WIN). */
static void call_by_word(unsigned kind, arts_guid_t g) {
  switch (kind) {
  case K_DEP_REL:
  case K_CRE_REL:
    arts_db_release(g + CALL_OFF);
    break;
  case K_DEP_DG:
  case K_CRE_DG:
    arts_db_downgrade_release(g + CALL_OFF);
    break;
  case K_DEP_PUB:
  case K_CRE_PUB:
    arts_db_publish(g + CALL_OFF);
    break;
  default:
    arts_db_destroy(g + CALL_OFF);
    break;
  }
}

/* pv[0]: the kind, pv[1]: the block, pv[3]: the far rank.  depv[0]: RW by
 * start + HOLD_OFF. */
static void dep_hold_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned kind = (unsigned)pv[0];
  arts_guid_t g = (arts_guid_t)pv[1];
  if (!view_ok(&depv[0], g, HOLD_OFF, DB_MODE_RW, 0, 0, "hold")) {
    return;
  }
  write_window((uint8_t *)depv[0].ptr, HOLD_OFF);
  arts_edt_dep_t held = depv[0];
  uint32_t before = atomic_load_explicit(&g_flag, memory_order_acquire);
  call_by_word(kind, g);
  if (kind == K_DEP_DEST) {
    return;
  }
  if (kind == K_DEP_REL) {
    if (depv[0].guid != NULL_GUID || depv[0].ptr != NULL ||
        depv[0].mode != DB_MODE_NULL) {
      FAIL("release by word start+%u left the slot as word %lld pointer %p "
           "mode %d",
           CALL_OFF, (long long)depv[0].guid, depv[0].ptr, (int)depv[0].mode);
      return;
    }
  } else {
    arts_db_access_mode_t want = kind == K_DEP_DG ? DB_MODE_RO : DB_MODE_RW;
    if (depv[0].guid != held.guid || depv[0].ptr != held.ptr ||
        depv[0].mode != want) {
      FAIL("%s by word start+%u left the slot as word %lld pointer %p mode "
           "%d, expected word %lld pointer %p mode %d",
           kind == K_DEP_DG ? "downgrade" : "publish", CALL_OFF,
           (long long)depv[0].guid, depv[0].ptr, (int)depv[0].mode,
           (long long)held.guid, held.ptr, (int)want);
      return;
    }
  }
  spawn_far_and_wait(kind, g, (unsigned)pv[3], before);
}

/* pv[0]: the kind, pv[3]: the far rank, pv[5]: the home.  No slot: the block
 * is the EDT's own create's hold. */
static void cre_hold_edt(uint32_t paramc, const uint64_t *pv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned kind = (unsigned)pv[0];
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = (unsigned)pv[5];
  void *vp = NULL;
  arts_guid_t g = arts_db_create(&vp, LEN, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  if (g == NULL_GUID || vp == NULL || arts_db_start(g) != g ||
      arts_db_home(g) != pv[5]) {
    FAIL("the create homed on rank %llu returned word %lld pointer %p",
         (unsigned long long)pv[5], (long long)g, vp);
    return;
  }
  uint8_t *p = (uint8_t *)vp;
  for (uint64_t i = 0; i < LEN; i++) {
    p[i] = pat_f(i);
  }
  write_window(p + HOLD_OFF, HOLD_OFF);
  arts_edt_set_result(g);
  uint32_t before = atomic_load_explicit(&g_flag, memory_order_acquire);
  call_by_word(kind, g);
  if (kind == K_CRE_DEST) {
    return;
  }
  if (kind != K_CRE_REL &&
      !block_ok((const uint8_t *)vp, HOLD_OFF, HOLD_OFF + WIN, "creator")) {
    return;
  }
  spawn_far_and_wait(kind, g, (unsigned)pv[3], before);
}

/* ---- the cases --------------------------------------------------------- */

static int is_created(unsigned kind) { return kind >= K_CRE_REL; }

static void finish(void) {
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " %s %u cases\n",
           g_shape == SH_WORDS       ? "words"
           : g_shape == SH_HOLD      ? "hold"
           : g_shape == SH_DOWNGRADE ? "downgrade"
           : g_shape == SH_PUBLISH   ? "publish"
                                     : "near",
           g_ncs);
  }
  arts_shutdown();
}

/* Starts step `step` of case `idx` on the block g. */
static void launch(uint64_t idx, uint64_t step, arts_guid_t g) {
  const case_t *c = &g_cs[idx];
  uint64_t pv[NPV] = {c->kind, (uint64_t)g, c->r, c->q, c->var, c->home, 0, 0};
  switch (c->kind) {
  case K_RO:
    if (step < 2u) {
      unsigned rank = step == 0u ? c->r : c->q;
      arts_guid_t t = stage(ro_edt, rank, pv, 5, idx, step + 1u, g);
      for (unsigned i = 0; i < 5u; i++) {
        arts_edt_satisfy_slot(t, i, g + (arts_guid_t)ro_off[i], DB_MODE_RO);
      }
      return;
    }
    break;
  case K_RW:
    if (step == 0u) {
      arts_guid_t t = stage(rw_edt, c->r, pv, 1, idx, 1, g);
      arts_edt_satisfy_slot(t, 0, g + RW_OFF, DB_MODE_RW);
      return;
    } else if (step == 1u) {
      pv[6] = RW_OFF;
      pv[7] = RW_OFF + WIN;
      arts_guid_t t = stage(reader_edt, c->q, pv, 3, idx, 2, g);
      arts_edt_satisfy_slot(t, 0, g, DB_MODE_RO);
      arts_edt_satisfy_slot(t, 1, g + RW_OFF + 3, DB_MODE_RO);
      arts_edt_satisfy_slot(t, 2, g + (LEN - 1u), DB_MODE_RO);
      return;
    }
    break;
  case K_TWO:
    if (step == 0u) {
      arts_db_access_mode_t m[2];
      uint64_t o[2];
      two_layout(c->var, m, o);
      arts_guid_t t = stage(two_edt, c->r, pv, 2, idx, 1, g);
      for (unsigned i = 0; i < 2u; i++) {
        arts_edt_satisfy_slot(t, i, g + (arts_guid_t)o[i], m[i]);
      }
      return;
    } else if (step == 1u) {
      uint64_t wlo = two_rw_off(c->var);
      pv[6] = wlo;
      pv[7] = wlo + WIN;
      arts_guid_t t = stage(reader_edt, c->q, pv, 3, idx, 2, g);
      arts_edt_satisfy_slot(t, 0, g, DB_MODE_RO);
      arts_edt_satisfy_slot(t, 1, g + (arts_guid_t)(wlo + 3u), DB_MODE_RO);
      arts_edt_satisfy_slot(t, 2, g + (LEN - 1u), DB_MODE_RO);
      return;
    }
    break;
  case K_CARRY:
    if (step == 0u) {
      arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
      eh.auto_destroy = true;
      arts_guid_t e = arts_event_create(&eh);
      arts_event_hint_t zh = ARTS_EVENT_HINT_LATCH(1);
      zh.auto_destroy = true;
      arts_guid_t ez = arts_event_create(&zh);
      arts_guid_t y = stage(carry_y_edt, c->r, pv, 4, idx, 1, g);
      arts_add_dependence(e, y, 0, DB_MODE_SCALAR);
      arts_add_dependence(ez, y, 1, DB_MODE_SCALAR);
      arts_edt_satisfy_slot(y, 2, g + 37, DB_MODE_SCALAR);
      arts_add_dependence(g + 64, y, 3, DB_MODE_SCALAR);
      arts_edt_create(carry_z_edt, NPV, pv, 0, NULL,
                      &(arts_edt_hint_t){.rank = c->q,
                                         .completion_event = ez,
                                         .worker = ARTS_HINT_ANY_WORKER});
      arts_event_satisfy(e, g + 3);
      return;
    }
    break;
  case K_HOLDER:
    if (step == 0u) {
      arts_guid_t t = stage(holder_edt, c->r, pv, 1, idx, 1, g);
      arts_edt_satisfy_slot(t, 0, g + HOLDER_SLOT_OFF, DB_MODE_RW);
      return;
    }
    next_case(idx + 1u);
    return;
  case K_DEP_REL:
  case K_DEP_DG:
  case K_DEP_PUB:
  case K_DEP_DEST:
    if (step == 0u) {
      arts_guid_t t = stage(dep_hold_edt, c->r, pv, 1, idx, 1, g);
      arts_edt_satisfy_slot(t, 0, g + HOLD_OFF, DB_MODE_RW);
      return;
    }
    if (c->kind == K_DEP_DEST) {
      next_case(idx + 1u);
      return;
    }
    break;
  default:
    if (step == 0u) {
      (void)stage(cre_hold_edt, c->r, pv, 0, idx, 1, NULL_GUID);
      return;
    }
    if (c->kind == K_CRE_DEST) {
      next_case(idx + 1u);
      return;
    }
    break;
  }
  /* The end of the case: a destroy by an interior word from a rank that holds
   * nothing. */
  if (g != NULL_GUID) {
    arts_db_destroy(g + 9);
  }
  next_case(idx + 1u);
}

static void begin_case(uint64_t idx) {
  const case_t *c = &g_cs[idx];
  if (is_created(c->kind)) {
    launch(idx, 0, NULL_GUID);
    return;
  }
  uint64_t pv[NPV] = {c->kind, 0, c->r, c->q, c->var, c->home, 0, 0};
  (void)stage(maker_edt, 0u, pv, 0, idx, 0u, NULL_GUID);
}

static void next_case(uint64_t idx) {
  if (arts_test_status() != 0) {
    arts_shutdown();
  } else if (idx >= g_ncs) {
    finish();
  } else {
    begin_case(idx);
  }
}

static void k_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t idx = paramv[0], step = paramv[1];
  arts_guid_t g = (arts_guid_t)paramv[2];
  if (is_created(g_cs[idx].kind) ? step == 1u : step == 0u) {
    g = depv[0].guid;
  }
  if (!is_created(g_cs[idx].kind) && g == NULL_GUID) {
    arts_shutdown();
    return;
  }
  launch(idx, step, g);
}

static void add_case(unsigned kind, unsigned home, unsigned r, unsigned q,
                     unsigned var) {
  if (g_ncs < MAX_CASES) {
    g_cs[g_ncs++] = (case_t){kind, home, r, q, var};
  }
}

static void build_cases(unsigned shape, unsigned n) {
  unsigned other = n > 1u ? 1u : 0u;
  unsigned homes[2] = {0u, other};
  unsigned nh = n > 1u ? 2u : 1u;
  unsigned pr[2][2] = {{0u, other}, {other, 0u}};
  unsigned np = n > 1u ? 2u : 1u;
  for (unsigned hi = 0; hi < nh; hi++) {
    unsigned h = homes[hi];
    if (shape == SH_WORDS) {
      add_case(K_RO, h, 0, other, 0);
    }
    for (unsigned pi = 0; pi < np; pi++) {
      unsigned r = pr[pi][0], q = pr[pi][1];
      if (shape == SH_WORDS) {
        add_case(K_RW, h, r, q, 0);
        for (unsigned v = 0; v < 4u; v++) {
          add_case(K_TWO, h, r, q, v);
        }
        add_case(K_CARRY, h, r, q, 0);
        add_case(K_HOLDER, h, r, q, 0);
      } else if (shape == SH_HOLD) {
        add_case(K_DEP_REL, h, r, q, 0);
        add_case(K_DEP_DEST, h, r, q, 0);
        add_case(K_CRE_REL, h, r, q, 0);
        add_case(K_CRE_DEST, h, r, q, 0);
      } else if (shape == SH_DOWNGRADE) {
        add_case(K_DEP_DG, h, r, q, 0);
        add_case(K_CRE_DG, h, r, q, 0);
      } else if (shape == SH_PUBLISH) {
        add_case(K_DEP_PUB, h, r, q, 0);
        add_case(K_CRE_PUB, h, r, q, 0);
      } else {
        add_case(K_DEP_DG, h, r, r, 0);
        add_case(K_CRE_DG, h, r, r, 0);
        add_case(K_DEP_PUB, h, r, r, 0);
        add_case(K_CRE_PUB, h, r, r, 0);
      }
    }
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  const char *arg = argc > 1 ? argv[1] : "";
  if (strcmp(arg, "words") == 0) {
    g_shape = SH_WORDS;
  } else if (strcmp(arg, "hold") == 0) {
    g_shape = SH_HOLD;
  } else if (strcmp(arg, "downgrade") == 0) {
    g_shape = SH_DOWNGRADE;
  } else if (strcmp(arg, "publish") == 0) {
    g_shape = SH_PUBLISH;
  } else if (strcmp(arg, "near") == 0) {
    g_shape = SH_NEAR;
  } else {
    FAIL("give words|hold|downgrade|publish|near");
    arts_shutdown();
    return;
  }
  build_cases(g_shape, arts_get_total_ranks());
  next_case(0);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
