/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* create_credit_races -- the credit answer to a create (the home's landing
 * for the creator's first write-back), which nothing waits for, races the
 * creator's write-backs and its destroy: it lands in the creator's credit
 * word only when that word is empty, a write-back that runs before it takes
 * the path without a credit, and the count the creator took for it keeps the
 * creator's descriptor until it arrives, retired or not.
 *
 * Run with ARTS_DB_CREATE_RETURN_HOLD=1 on two ranks, on a cell whose home
 * answers a create with a credit (VAL and INV under the HOME read source,
 * CDAG·FLUSH, EXCL·PURGE in rank memory): rank 0, the home, holds every
 * credit answer it would send.  Rank 1 creates a 64-byte block homed on
 * rank 0 taking the creator's hold: the create returns with its descriptor
 * installed, owing the answer, its credit word empty; it writes P0 and
 * releases, a write-back that finds no credit.  Modes (the first argument):
 *   first    Once the creator's EDT completed, an EDT on rank 0 waits until
 *            the home holds the one answer, rank 1 reads its credit word, and
 *            the home opens its hold.  Once the answer was handled at rank 1
 *            (its descriptor owes it no more), the word holds what it held
 *            before when that was a credit, or the answer's credit when it
 *            was empty.  A writer on rank 1 then reads P0 and writes P1.
 *   refill   A writer on rank 1 after the creator's EDT completed holds the
 *            block for writing with a credit in the word (a write-back's
 *            acknowledgement refilled it, or under EXCL·PURGE its grant
 *            stored the home's landing there): it reads the word, has the
 *            home open its hold once the home holds the one answer, waits in
 *            its body until the answer was handled at rank 1, and finds the
 *            word unchanged; then it reads P0 and writes P1.
 *   destroy  The creator's EDT destroys the block after its release.  Once
 *            the destroy's round ended at the home with the answer still
 *            held, rank 1 has retired its descriptor and ended none (the
 *            answer's count keeps it); the home opens its hold, and once the
 *            answer was handled rank 1 has ended exactly one descriptor
 *            (ARTS_DEBUG_DB_QUARANTINE's count).
 *   land     VAL and INV under the HOME read source, two progress threads a
 *            rank: the answer lands in the empty word and the creator's
 *            write-back's acknowledgement then replaces it with its refill,
 *            leaving the answer's credit unused.  The publish flight's step
 *            hook holds the progress thread that runs the acknowledgement at
 *            its entry, before its refill; an EDT on rank 1 that sees it held
 *            has the home open its hold, the other progress thread hands the
 *            answer over, and the hook lets the acknowledgement go once the
 *            word holds the answer's credit.  Once the creator's EDT
 *            completed, the word holds the refill, neither empty nor the
 *            answer's.  FLUSH's write-back has no such step, and EXCL·PURGE
 *            meets the same order in first: there the answer lands in the
 *            empty word and the writer's grant replaces it, which the writer
 *            checks.
 * In first, refill and land a reader on rank 0 ordered after the writer reads
 * P1, and an EDT on rank 0 then destroys the block.  Every mode ends once the
 * home's rounds ended.  Every wait is an EDT that re-creates itself, but for
 * the refill writer's, which holds its block while it waits, and the land
 * hook's; each fails the run at its bound.  Every EDT but main_edt and the
 * one that ends the run is in one group (what a member creates joins it), and
 * the run ends from an EDT that waits for the group, after the home's
 * verdict: so the end follows the completion of every EDT but main_edt, the
 * last instance of every poll included.
 *
 * The descriptor's flag that an answer is owed publishes nothing: a cleared
 * flag says the answer was handled, not that its compare-and-swap of the word
 * is visible.  So an empty word is polled until the answer's credit shows,
 * and a word that held a credit, which nothing writes again in a correct run,
 * is judged once the flag is clear.  The judgement of a replaced credit read
 * after a clear flag (the overwrite this test refuses) therefore sees the
 * replacement only where the host makes an earlier release store visible
 * before a later relaxed exchange.
 *
 * Arguments: <mode> [bound ms] (20000).  Needs the injection hooks, the
 * landing count and the descriptor quarantine.
 */

#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"

#if !defined(ARTS_DEBUG_INJECTION) || !defined(ARTS_DEBUG_LANDING_BALANCE) ||  \
    !defined(ARTS_DEBUG_DB_QUARANTINE)
#error                                                                         \
    "create_credit_races needs the injection hooks, the landing count and the descriptor quarantine"
#endif
#if !ARTS_DB_CREATE_ANSWERS
#error "create_credit_races runs only where a create is answered with a credit"
#endif

/* The cells whose publish flight reports its acknowledgement's entry. */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_READ_SOURCE_HOME)
#define LAND_CELL 1
#else
#define LAND_CELL 0
#endif

#define HOME 0u
#define CREATOR 1u
#define BYTES 64u
#define TAG_P0 0xA5u
#define TAG_P1 0x5Au

enum mode_e { MODE_FIRST, MODE_REFILL, MODE_DESTROY, MODE_LAND };

static enum mode_e g_mode;
static long g_bound_ms = 20000L;
/* Rank 1: its descriptors ended before the create; rank 0: its destroy
 * rounds begun before it. */
static _Atomic(uint64_t) g_base_ended;
static _Atomic(uint64_t) g_base_rounds;
/* Rank 0: the final check's verdict, set before its completion, which the
 * end follows. */
static _Atomic(unsigned int) g_judged;

static const char *mode_name(void) {
  return g_mode == MODE_FIRST    ? "first"
         : g_mode == MODE_REFILL ? "refill"
         : g_mode == MODE_LAND   ? "land"
                                 : "destroy";
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* An EDT in `group` (NULL_GUID: the creator's current group). */
static arts_guid_t edt_in(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event, arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  return edt_in(fn, rank, paramc, paramv, depc, completion_event, NULL_GUID);
}

static arts_guid_t event_on(unsigned int rank) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  h.rank = rank;
  return arts_event_create(&h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

static void fill(void *p, uint8_t tag) {
  uint8_t *b = (uint8_t *)p;
  for (unsigned int i = 0; i < BYTES; i++) {
    b[i] = (uint8_t)(tag + i * 7u);
  }
}

static bool holds(const void *p, uint8_t tag) {
  const uint8_t *b = (const uint8_t *)p;
  for (unsigned int i = 0; i < BYTES; i++) {
    if (b[i] != (uint8_t)(tag + i * 7u)) {
      return false;
    }
  }
  return true;
}

/* The creator's descriptor of g on this rank, pinned in *h; NULL when none is
 * installed. */
static struct arts_db_s *creator_db(arts_guid_t g, arts_shared_ptr_t *h) {
  *h = arts_route_table_lookup_db(g);
  return (struct arts_db_s *)arts_shared_get(*h);
}

/* The creator's credit word: the txid of the landing its next write-back
 * PUTs into, 0 when it holds none. */
static uint64_t credit_word(struct arts_db_s *db) {
#if defined(ARTS_VALIDITY_FLUSH)
  return atomic_load_explicit(&db->cache.flush_txid, memory_order_acquire);
#elif defined(ARTS_VALIDITY_EXCL)
  return atomic_load_explicit(&db->cache.home_pub_rdzv.txid,
                              memory_order_acquire);
#else
  return atomic_load_explicit(&db->cache.home_pub_txid, memory_order_acquire);
#endif
}

static uint8_t owes(struct arts_db_s *db) {
  return atomic_load_explicit(&db->cache.credit_owed, memory_order_relaxed);
}

/* The answer's rule: it lands only in an empty word.  `before` is the word
 * read while the answer was held, `after` once it was handled. */
static bool answer_rule(uint64_t before, uint64_t after, const char *where) {
  arts_printf("create_credit_races %s: %s the credit word held %s while the "
              "answer was held, %s once it was handled\n",
              mode_name(), where, before != 0u ? "a credit" : "none",
              after == before ? "the same" : "the answer's");
  if ((before != 0u && after != before) || (before == 0u && after == 0u)) {
    arts_printf("FAIL: create_credit_races %s: %s the credit word held %lu "
                "while the answer was held and %lu once it was handled: %s\n",
                mode_name(), where, (unsigned long)before, (unsigned long)after,
                before != 0u ? "the answer replaced a credit already there"
                             : "the answer left the empty word empty");
    fail_and_end();
    return false;
  }
  return true;
}

/* --- the end ---------------------------------------------------------- */

/* Rank 0, re-creating itself until the home's rounds began, one, and ended.
 * paramv: the clock at the first poll. */
static void final_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started() -
                     atomic_load_explicit(&g_base_rounds, memory_order_relaxed);
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started != 1u || open != 0) {
    if (started > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races %s: %lu destroy rounds began "
                  "and %lld are outstanding, expected the one ended\n",
                  mode_name(), (unsigned long)started, (long long)open);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(final_check, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
}

/* Rank 0, once every EDT of the test completed: the verdict and the end. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf("FAIL: create_credit_races %s: every EDT completed before the "
                "home's verdict\n",
                mode_name());
    arts_test_fail();
  } else if (arts_test_status() == 0) {
    arts_printf("PASS: create_credit_races %s: the held credit answer met "
                "the creator's %s and the run went on\n",
                mode_name(),
                g_mode == MODE_DESTROY ? "destroy" : "write-backs");
  }
  arts_shutdown();
}

/* Rank 0: after the reader. paramv: the block. */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
  uint64_t pv[1] = {0u};
  (void)edt_on(final_check, HOME, 1, pv, 0, NULL_GUID);
}

/* Rank 0, after the writer of P1.  depv: the block (RO), the writer's
 * completion. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  if (depv[0].ptr == NULL || !holds(depv[0].ptr, TAG_P1)) {
    arts_printf("FAIL: create_credit_races %s: the reader after the writer "
                "did not read its bytes\n",
                mode_name());
    fail_and_end();
    return;
  }
  uint64_t pv[1] = {(uint64_t)depv[0].guid};
  (void)edt_on(destroyer, HOME, 1, pv, 0, NULL_GUID);
}

/* Rank 1.  depv: the block (RW), [the creator's completion].  paramv: the
 * answer's credit when it landed in the empty word, else 0. */
static void writer_p1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)depc;
  if (depv[0].ptr == NULL || !holds(depv[0].ptr, TAG_P0)) {
    arts_printf("FAIL: create_credit_races %s: the writer did not read the "
                "creator's bytes\n",
                mode_name());
    fail_and_end();
    return;
  }
#if defined(ARTS_VALIDITY_EXCL)
  /* The grant that admitted this writer stored the home's landing before it
   * admitted any writer, over the answer's credit. */
  if (paramc > 0u && paramv[0] != 0u) {
    arts_shared_ptr_t h;
    struct arts_db_s *db = creator_db(depv[0].guid, &h);
    uint64_t word = db != NULL ? credit_word(db) : 0u;
    arts_shared_release(&h);
    if (word == 0u || word == paramv[0]) {
      arts_printf("FAIL: create_credit_races %s: the writer's grant left the "
                  "credit word at %lu, the answer's credit %lu\n",
                  mode_name(), (unsigned long)word, (unsigned long)paramv[0]);
      fail_and_end();
      return;
    }
  }
#else
  (void)paramc;
  (void)paramv;
#endif
  fill(depv[0].ptr, TAG_P1);
}

/* Rank 1: the writer of P1, then the reader on rank 0 after it.  landed: the
 * answer's credit when it landed in the empty word, else 0. */
static void write_then_read(arts_guid_t g, uint64_t landed) {
  arts_guid_t wdone = event_on(HOME);
  uint64_t wpv[1] = {landed};
  arts_guid_t w = edt_on(writer_p1, CREATOR, 1, wpv, 1, wdone);
  arts_add_dependence(g, w, 0, DB_MODE_RW);
  arts_guid_t r = edt_on(reader, HOME, 0, NULL, 2, NULL_GUID);
  arts_add_dependence(g, r, 0, DB_MODE_RO);
  arts_add_dependence(wdone, r, 1, DB_MODE_SCALAR);
}

/* --- first ------------------------------------------------------------ */

/* Rank 1, re-creating itself after the open until the answer was handled:
 * an empty word until it holds the answer's credit, a full one until the
 * flag is clear.  paramv: the block, the word before, the clock at the first
 * poll. */
static void first_after(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db(g, &h);
  if (db == NULL) {
    arts_printf("FAIL: create_credit_races first: the creator's descriptor "
                "left before the block's destroy\n");
    fail_and_end();
    return;
  }
  uint64_t before = paramv[1];
  uint8_t owed = owes(db);
  uint64_t after = credit_word(db);
  arts_shared_release(&h);
  if (before == 0u ? after == 0u : owed != 0u) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races first: window not reached: %s "
                  "after the open\n",
                  before == 0u ? "the answer left the empty word empty"
                               : "the creator still owes the answer");
      fail_and_end();
      return;
    }
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(first_after, CREATOR, 3, pv, 0, NULL_GUID);
    return;
  }
  if (!answer_rule(before, after, "after the creator's write-back")) {
    return;
  }
  write_then_read(g, before == 0u ? after : 0u);
}

/* Rank 0: the open, with the one answer still held.  paramv: the block, the
 * word before. */
static void first_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_net_db_create_return_hold_open();
  uint64_t pv[3] = {paramv[0], paramv[1], 0u};
  (void)edt_on(first_after, CREATOR, 3, pv, 0, NULL_GUID);
}

/* Rank 1: the word while the answer is held.  paramv: the block. */
static void first_before(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db(g, &h);
  if (db == NULL || owes(db) != 1u) {
    arts_printf("FAIL: create_credit_races first: with the answer held the "
                "creator's descriptor %s\n",
                db == NULL ? "is not installed" : "owes no answer");
    arts_shared_release(&h);
    fail_and_end();
    return;
  }
  uint64_t before = credit_word(db);
  arts_shared_release(&h);
  uint64_t pv[2] = {(uint64_t)g, before};
  (void)edt_on(first_open, HOME, 2, pv, 0, NULL_GUID);
}

/* --- refill ----------------------------------------------------------- */

/* Rank 0, re-creating itself until the home holds the one answer, then the
 * open.  paramv: the clock at the first poll. */
static void refill_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t held = arts_net_db_create_returns_held();
  if (held != 1u) {
    if (held > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races refill: window not reached: the "
                  "home holds %lu credit answers, expected the one\n",
                  (unsigned long)held);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(refill_open, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  arts_net_db_create_return_hold_open();
}

/* Rank 1, holding the block for writing.  depv: the block (RW), the
 * creator's completion.  paramv: the event the home's opener waits on. */
static void refill_writer(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = depv[0].guid;
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db(g, &h);
  if (db == NULL || owes(db) != 1u || credit_word(db) == 0u) {
    arts_printf("FAIL: create_credit_races refill: window not reached: the "
                "writer holding the block found %s\n",
                db == NULL       ? "no descriptor installed"
                : owes(db) != 1u ? "the answer already handled"
                                 : "no credit in the word");
    arts_shared_release(&h);
    fail_and_end();
    return;
  }
  uint64_t before = credit_word(db);
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
  /* The word holds a credit, which nothing writes again in a correct run:
   * judged once the flag is clear. */
  long since = now_ms();
  while (owes(db) != 0u) {
    if (now_ms() - since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races refill: window not reached: the "
                  "creator still owes the answer after the open\n");
      arts_shared_release(&h);
      fail_and_end();
      return;
    }
    sched_yield();
  }
  uint64_t after = credit_word(db);
  arts_shared_release(&h);
  if (!answer_rule(before, after, "inside a write turn,")) {
    return;
  }
  writer_p1(0, NULL, 1, depv);
}

/* --- land ------------------------------------------------------------- */

#if LAND_CELL
/* Rank 1: the creator's descriptor and name, published before its release;
 * the hook's record. */
static _Atomic(struct arts_db_s *) g_land_db;
static _Atomic(uint64_t) g_land_guid;
static _Atomic(unsigned int) g_land_taken;
static _Atomic(unsigned int) g_land_held;
static _Atomic(uint64_t) g_land_answer;
static _Atomic(unsigned int) g_land_late;

/* The publish flight's step hook: the first acknowledgement of the creator's
 * block is held at its entry, before its refill, until the word holds the
 * answer's credit (an acquire load that reads the answer's release
 * compare-and-swap) or the bound passes.  It reads and records, and never
 * calls the runtime. */
static void on_publish_step(arts_guid_t db, unsigned int step, uint64_t version,
                            bool last) {
  (void)version;
  (void)last;
  uint64_t watched = atomic_load_explicit(&g_land_guid, memory_order_acquire);
  if (step != ARTS_DB_PUBLISH_STEP_ACK || watched == 0u ||
      (uint64_t)db != watched) {
    return;
  }
  unsigned int none = 0u;
  if (!atomic_compare_exchange_strong_explicit(&g_land_taken, &none, 1u,
                                               memory_order_relaxed,
                                               memory_order_relaxed)) {
    return;
  }
  struct arts_db_s *d = atomic_load_explicit(&g_land_db, memory_order_acquire);
  atomic_store_explicit(&g_land_held, 1u, memory_order_release);
  long since = now_ms();
  uint64_t word;
  while ((word = atomic_load_explicit(&d->cache.home_pub_txid,
                                      memory_order_acquire)) == 0u) {
    if (now_ms() - since > g_bound_ms) {
      atomic_store_explicit(&g_land_late, 1u, memory_order_release);
      return;
    }
    sched_yield();
  }
  atomic_store_explicit(&g_land_answer, word, memory_order_release);
}

/* Rank 1, once the creator's EDT completed.  depv: the block's name as a
 * satisfied value, the creator's completion. */
static void land_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  arts_guid_t g = depv[0].guid;
  if (atomic_load_explicit(&g_land_late, memory_order_acquire) != 0u) {
    arts_printf("FAIL: create_credit_races land: window not reached: the "
                "word held no answer's credit while the acknowledgement was "
                "held\n");
    fail_and_end();
    return;
  }
  uint64_t answer = atomic_load_explicit(&g_land_answer, memory_order_acquire);
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db(g, &h);
  uint64_t after = db != NULL ? credit_word(db) : 0u;
  arts_shared_release(&h);
  arts_printf("create_credit_races land: the answer's credit landed in the "
              "empty word%s, and the acknowledgement's refill %s it\n",
              answer != 0u ? "" : " (not seen)",
              after != 0u && after != answer ? "replaced" : "did not replace");
  if (answer == 0u || after == 0u || after == answer) {
    arts_printf("FAIL: create_credit_races land: the answer's credit %lu, the "
                "word %lu after the acknowledgement: its refill did not "
                "replace the answer's credit\n",
                (unsigned long)answer, (unsigned long)after);
    fail_and_end();
    return;
  }
  write_then_read(g, 0u);
}

/* Rank 0, re-creating itself until the home holds the one answer, then the
 * open.  depv (first poll): the watch's event.  paramv: the clock at the
 * first poll. */
static void land_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t held = arts_net_db_create_returns_held();
  if (held != 1u) {
    if (held > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races land: window not reached: the "
                  "home holds %lu credit answers, expected the one\n",
                  (unsigned long)held);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(land_open, HOME, 1, pv, 0, NULL_GUID);
    return;
  }
  arts_net_db_create_return_hold_open();
}

/* Rank 1, re-creating itself until the hook holds the acknowledgement.
 * paramv: the event the home's opener waits on, the clock at the first
 * poll. */
static void land_watch(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  if (atomic_load_explicit(&g_land_held, memory_order_acquire) == 0u) {
    if (now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races land: window not reached: no "
                  "acknowledgement of the creator's write-back was held\n");
      fail_and_end();
      return;
    }
    uint64_t pv[2] = {paramv[0], since};
    (void)edt_on(land_watch, CREATOR, 2, pv, 0, NULL_GUID);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}
#endif

/* --- destroy ---------------------------------------------------------- */

/* Rank 1, re-creating itself after the open until the retired descriptor
 * ended.  paramv: the clock at the first poll. */
static void destroy_ended(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t ended = arts_db_descriptors_ended() -
                   atomic_load_explicit(&g_base_ended, memory_order_relaxed);
  if (ended != 1u) {
    if (ended > 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: create_credit_races destroy: rank 1 ended %lu "
                  "descriptors after the open, expected its one\n",
                  (unsigned long)ended);
      fail_and_end();
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(destroy_ended, CREATOR, 1, pv, 0, NULL_GUID);
    return;
  }
  uint64_t pv[1] = {0u};
  (void)edt_on(final_check, HOME, 1, pv, 0, NULL_GUID);
}

static void destroy_open(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_net_db_create_return_hold_open();
  uint64_t pv[1] = {0u};
  (void)edt_on(destroy_ended, CREATOR, 1, pv, 0, NULL_GUID);
}

/* Rank 1, with the round ended and the answer held.  paramv: the block. */
static void destroy_alive(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db((arts_guid_t)paramv[0], &h);
  arts_shared_release(&h);
  uint64_t ended = arts_db_descriptors_ended() -
                   atomic_load_explicit(&g_base_ended, memory_order_relaxed);
  if (db != NULL || ended != 0u) {
    arts_printf("FAIL: create_credit_races destroy: with the round ended and "
                "the answer held, rank 1's descriptor is %s and rank 1 ended "
                "%lu descriptors, expected it retired and none ended\n",
                db != NULL ? "still installed" : "retired",
                (unsigned long)ended);
    fail_and_end();
    return;
  }
  (void)edt_on(destroy_open, HOME, 0, NULL, 0, NULL_GUID);
}

/* --- the creator and the home's first wait ------------------------------ */

/* Rank 0, re-creating itself after the creator's EDT completed until the home
 * holds the one answer and, in the destroy mode, the round began and ended.
 * depv (first poll): the block's name as a satisfied value, the creator's
 * completion.  paramv: the block, the clock at the first poll. */
static void home_wait(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  arts_guid_t g = depc > 0u ? depv[0].guid : (arts_guid_t)paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t held = arts_net_db_create_returns_held();
  uint64_t started = arts_db_destroy_rounds_started() -
                     atomic_load_explicit(&g_base_rounds, memory_order_relaxed);
  int64_t open = arts_db_destroy_rounds_outstanding();
  bool reached = held == 1u;
  if (g_mode == MODE_DESTROY) {
    reached = reached && started == 1u && open == 0;
  }
  if (held > 1u || started > 1u ||
      (!reached && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: create_credit_races %s: %s: the home holds %lu credit "
                "answers and began %lu destroy rounds (%lld outstanding)\n",
                mode_name(), reached ? "too many" : "window not reached",
                (unsigned long)held, (unsigned long)started, (long long)open);
    fail_and_end();
    return;
  }
  if (!reached) {
    uint64_t pv[2] = {(uint64_t)g, since};
    (void)edt_on(home_wait, HOME, 2, pv, 0, NULL_GUID);
    return;
  }
  uint64_t pv[1] = {(uint64_t)g};
  (void)edt_on(g_mode == MODE_DESTROY ? destroy_alive : first_before, CREATOR,
               1, pv, 0, NULL_GUID);
}

/* Rank 1.  paramv: the event that carries the name. */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_base_ended, arts_db_descriptors_ended(),
                        memory_order_relaxed);
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  arts_shared_ptr_t h;
  struct arts_db_s *db = creator_db(g, &h);
  bool ok = g != NULL_GUID && p != NULL && db != NULL && owes(db) == 1u &&
            credit_word(db) == 0u;
  arts_shared_release(&h);
  if (!ok) {
    arts_printf("FAIL: create_credit_races %s: the create returned %lu with "
                "storage %p and %s, expected its descriptor installed, owing "
                "the held answer, with no credit\n",
                mode_name(), (unsigned long)g, p,
                db == NULL ? "no descriptor" : "a credit or none owed");
    fail_and_end();
    return;
  }
#if LAND_CELL
  if (g_mode == MODE_LAND) {
    /* The descriptor stays installed until the block's destroy, which
     * follows the hook's last read. */
    atomic_store_explicit(&g_land_db, db, memory_order_relaxed);
    atomic_store_explicit(&g_land_guid, (uint64_t)g, memory_order_release);
  }
#endif
  fill(p, TAG_P0);
  arts_db_release(g);
  if (g_mode == MODE_DESTROY) {
    arts_db_destroy(g);
  }
  arts_event_satisfy((arts_guid_t)paramv[0], g);
}

static void start(arts_guid_t group);

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != HOME) {
    arts_printf("FAIL: create_credit_races needs two ranks, main on rank 0\n");
    fail_and_end();
    return;
  }
  atomic_store_explicit(&g_base_rounds, arts_db_destroy_rounds_started(),
                        memory_order_relaxed);
  /* The test's group: every EDT below and every EDT they create. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  start(group);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* Rank 0, from main: the mode's first EDTs, each in `group`. */
static void start(arts_guid_t group) {
  arts_guid_t named = event_on(HOME);
  arts_guid_t done = event_on(HOME);
  uint64_t cpv[1] = {(uint64_t)named};
  if (g_mode == MODE_REFILL) {
    /* The creator's completion and its name reach the writer, which holds
     * the block while the home opens its hold. */
    arts_guid_t cdone = event_on(CREATOR);
    arts_guid_t go = event_on(HOME);
    uint64_t opv[1] = {0u};
    arts_guid_t op = edt_in(refill_open, HOME, 1, opv, 1, NULL_GUID, group);
    arts_add_dependence(go, op, 0, DB_MODE_SCALAR);
    (void)edt_in(creator, CREATOR, 1, cpv, 0, cdone, group);
    uint64_t wpv[1] = {(uint64_t)go};
    arts_guid_t w = edt_in(refill_writer, CREATOR, 1, wpv, 2, done, group);
    arts_add_dependence(named, w, 0, DB_MODE_RW);
    arts_add_dependence(cdone, w, 1, DB_MODE_SCALAR);
    arts_guid_t r = edt_in(reader, HOME, 0, NULL, 2, NULL_GUID, group);
    arts_add_dependence(named, r, 0, DB_MODE_RO);
    arts_add_dependence(done, r, 1, DB_MODE_SCALAR);
    return;
  }
#if LAND_CELL
  if (g_mode == MODE_LAND) {
    arts_guid_t go = event_on(HOME);
    uint64_t opv[1] = {0u};
    arts_guid_t op = edt_in(land_open, HOME, 1, opv, 1, NULL_GUID, group);
    arts_add_dependence(go, op, 0, DB_MODE_SCALAR);
    uint64_t wpv[2] = {(uint64_t)go, 0u};
    (void)edt_in(land_watch, CREATOR, 2, wpv, 0, NULL_GUID, group);
    arts_guid_t c = edt_in(land_check, CREATOR, 0, NULL, 2, NULL_GUID, group);
    arts_add_dependence(named, c, 0, DB_MODE_SCALAR);
    arts_add_dependence(done, c, 1, DB_MODE_SCALAR);
    (void)edt_in(creator, CREATOR, 1, cpv, 0, done, group);
    return;
  }
#endif
  uint64_t hpv[2] = {0u, 0u};
  arts_guid_t hw = edt_in(home_wait, HOME, 2, hpv, 2, NULL_GUID, group);
  arts_add_dependence(named, hw, 0, DB_MODE_SCALAR);
  arts_add_dependence(done, hw, 1, DB_MODE_SCALAR);
  (void)edt_in(creator, CREATOR, 1, cpv, 0, done, group);
}

int main(int argc, char **argv) {
  const char *m = argc > 1 ? argv[1] : "";
  if (strcmp(m, "first") == 0) {
    g_mode = MODE_FIRST;
  } else if (strcmp(m, "refill") == 0) {
    g_mode = MODE_REFILL;
  } else if (strcmp(m, "destroy") == 0) {
    g_mode = MODE_DESTROY;
  } else if (strcmp(m, "land") == 0 && LAND_CELL) {
    g_mode = MODE_LAND;
  } else {
    arts_printf("FAIL: create_credit_races: mode first, refill, destroy or "
                "(VAL and INV under HOME) land\n");
    return 1;
  }
  if (argc > 2) {
    g_bound_ms = strtol(argv[2], NULL, 10);
  }
#if LAND_CELL
  arts_db_publish_step_hook = on_publish_step;
#endif
  return arts_rt(argc, argv);
}
