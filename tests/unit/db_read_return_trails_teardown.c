/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_read_return_trails_teardown — under EXCL·RETAIN the return of a read
 * request its rank answered itself, as the owner, can reach the home after
 * the block's destroy: the destroy marks the home's word with that read still
 * counted, the round waits for it, and the return, acting on the home
 * through the home's token, takes the marked word to zero counts, retires the
 * home and lets the round end.
 *
 * Ranks H (0), the block's home, and O (1).  The main task creates B on H,
 * fills it and releases it, so H is B's owner.  WH {B: RW} on H makes WO
 * {B: RW} ready on O and waits until H's lock word counts O's write request
 * (w = 1); it then makes RO {B: RO} ready on O and waits until the word
 * counts O's read request (r = 1), which the home holds through the write
 * phase; then it returns.  Its release migrates B to O: O's DELIVER serves WO
 * and RO, the reader parked on O's read request a holder under the owner bit,
 * and O's EXCL_CONFIRM opens the read phase with O as the owner, so the home
 * forwards O's own read request to O.  O answers it itself, resuming nobody,
 * and the runtime's injection hook, called after the answer's close and
 * before the request's return leaves, records that it was entered and holds
 * the progress thread running the answer until a flag is set.  A watcher on
 * O waits until the hook was entered.
 *
 * Once WO, RO and the watcher completed, the destroyer on H samples H's count
 * of descriptors ended and destroys B.  The destroy begins its round, marks
 * the home's word with r = 1 and tells O; O's other progress thread retires
 * its cache and, its read axis closed, answers at once with no read grant
 * cancelled.  The settle task on H, through a transient pin of the marked
 * home, waits until its round owes one unit, the retire's: it then requires
 * the round begun and open, the word marked with O's read still counted and
 * the count of descriptors ended unchanged, the home kept by that count.  It
 * releases the pin, sets the flag through a task on O, and the return leaves;
 * the settle task requires the round ended and the count up by exactly one,
 * the home retired by the return.
 *
 * Every wait is bounded at 20 s and fails the run at its bound.  Needs two
 * ranks, and two progress threads on O: the hook holds one, and the other
 * dispatches the notice and the task that sets the flag.
 */

#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/excl/types.h"
#include "arts/coherence/handlers.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"
#include "../test_failure_status.h"

#if !defined(ARTS_VALIDITY_EXCL) || !defined(ARTS_RETENTION_RETAIN) ||       \
    !defined(ARTS_DEBUG_INJECTION) || !defined(ARTS_DEBUG_LANDING_BALANCE) || \
    !defined(ARTS_DEBUG_DB_QUARANTINE)
#error "db_read_return_trails_teardown needs the EXCL·RETAIN cell, the \
injection hooks, the landing count and the descriptor quarantine"
#endif

#define RANK_H 0u
#define RANK_O 1u
#define BYTES 64u
#define WAIT_MS 20000L

/* Set once on O by let_go (release); read by the hook (acquire). */
static _Atomic(bool) g_let_go;
/* Set once on O by the hook (release); read by the watcher (acquire). */
static _Atomic(bool) g_hook_entered;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

/* The owner's answer to its own read request, after its close and before the
 * request's return leaves. */
static void own_return_hook(arts_guid_t db_guid) {
  (void)db_guid;
  atomic_store_explicit(&g_hook_entered, true, memory_order_release);
  long start = now_ms();
  while (!atomic_load_explicit(&g_let_go, memory_order_acquire)) {
    if (now_ms() - start > WAIT_MS) {
      arts_printf("FAIL: db_read_return_trails_teardown rank %u held the "
                  "return of its own read request %ld ms and nothing let it "
                  "go\n",
                  arts_get_current_rank(), WAIT_MS);
      arts_test_fail();
      arts_shutdown();
    }
    sched_yield();
  }
}

/* Returns once the field of B's home word on this rank reads `want`; ends the
 * run at the bound. */
static void await_home_word(arts_guid_t b, bool w_field, uint32_t want) {
  const char *name = w_field ? "LOCK_W" : "LOCK_R";
  arts_shared_ptr_t h = arts_route_table_lookup_db(b);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  if (db == NULL) {
    arts_shared_release(&h);
    arts_printf("FAIL: db_read_return_trails_teardown setup: no home "
                "descriptor of B\n");
    arts_test_fail();
    arts_shutdown();
  }
  long start = now_ms();
  for (;;) {
    uint64_t s = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    if ((w_field ? LOCK_W(s) : LOCK_R(s)) == want) {
      break;
    }
    if (now_ms() - start > WAIT_MS) {
      arts_shared_release(&h);
      arts_printf("FAIL: db_read_return_trails_teardown setup: %s never "
                  "reached %u (word=%llx)\n",
                  name, want, (unsigned long long)s);
      arts_test_fail();
      arts_shutdown();
    }
    sched_yield();
  }
  arts_shared_release(&h);
}

static void check_storage(const arts_edt_dep_t *dep, const char *who) {
  if (dep->ptr == NULL) {
    arts_printf("FAIL: db_read_return_trails_teardown %s got no storage\n",
                who);
    arts_test_fail();
  }
}

/* runs on O. depv: B (RW) */
static void wo(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  check_storage(&depv[0], "WO");
}

/* runs on O. depv: B (RO) */
static void ro(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  check_storage(&depv[0], "RO");
}

/* runs on O: waits until the own answer's hook holds its return */
static void watcher(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  long start = now_ms();
  while (!atomic_load_explicit(&g_hook_entered, memory_order_acquire)) {
    if (now_ms() - start > WAIT_MS) {
      arts_printf("FAIL: db_read_return_trails_teardown rank %u never "
                  "answered its own read request within %ld ms\n",
                  arts_get_current_rank(), WAIT_MS);
      arts_test_fail();
      arts_shutdown();
      return;
    }
    sched_yield();
  }
}

/* runs on O, made by the settle task once the round owes only the retire's
 * unit */
static void let_go(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_let_go, true, memory_order_release);
}

enum { S_BLOCK = 0, S_ENDED, S_SINCE, S_LET_GO, S_COUNT };

/* runs on H. paramv: B, H's descriptors ended before the destroy, the clock
 * at this phase's first poll (0 before it), whether the flag was set */
static void settle(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[S_COUNT];
  memcpy(pv, paramv, sizeof(pv));
  if (pv[S_SINCE] == 0u) {
    pv[S_SINCE] = (uint64_t)now_ms();
  }
  bool late = now_ms() - (long)pv[S_SINCE] > WAIT_MS;
  if (pv[S_LET_GO] == 0u) {
    /* The marked home stays installed while a count is left on its word:
     * pinned here, transiently, it shows the units its round still owes. */
    arts_shared_ptr_t h = arts_route_table_lookup_db((arts_guid_t)pv[S_BLOCK]);
    struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
    if (db == NULL) {
      arts_printf("FAIL: db_read_return_trails_teardown the home of B went "
                  "with its read request's return still owed\n");
      arts_test_fail();
      arts_shutdown();
      return;
    }
    uint32_t due =
        atomic_load_explicit(&db->destroy_round.due, memory_order_acquire);
    bool begun = (due & ARTS_DB_ROUND_BEGUN) != 0u;
    uint32_t units = due & ARTS_DB_ROUND_UNITS;
    uint64_t word = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    uint64_t started = arts_db_destroy_rounds_started();
    int64_t open = arts_db_destroy_rounds_outstanding();
    uint64_t ended = arts_db_descriptors_ended() - pv[S_ENDED];
    arts_shared_release(&h);
    if (units > 1u && !late) {
      (void)edt_on(settle, RANK_H, S_COUNT, pv, 0, NULL_GUID);
      return;
    }
    if (!begun || units != 1u || started != 1u || open != 1 || ended != 0u ||
        word != LOCK_MAKE(EXCL_PHASE_MARKED, RANK_O, 0u, 1u)) {
      arts_printf("FAIL: db_read_return_trails_teardown before the read "
                  "request's return left, the home's round reads begun %u "
                  "and owes %u unit(s) (expected begun and 1, the "
                  "retire's), %lu round(s) started and %lld outstanding "
                  "(expected 1 and 1), %lu descriptor(s) ended (expected 0), "
                  "word %llx (expected marked, r = 1)\n",
                  begun, units, (unsigned long)started, (long long)open,
                  (unsigned long)ended, (unsigned long long)word);
      arts_test_fail();
      arts_shutdown();
      return;
    }
    pv[S_SINCE] = 0u;
    pv[S_LET_GO] = 1u;
    (void)edt_on(let_go, RANK_O, 0, NULL, 0, NULL_GUID);
    (void)edt_on(settle, RANK_H, S_COUNT, pv, 0, NULL_GUID);
    return;
  }
  uint64_t ended = arts_db_descriptors_ended() - pv[S_ENDED];
  if (ended > 1u) {
    arts_printf("FAIL: db_read_return_trails_teardown the home ended %lu "
                "descriptors after the destroy, expected 1\n",
                (unsigned long)ended);
    arts_test_fail();
    arts_shutdown();
  }
  if (ended == 1u && arts_db_destroy_rounds_outstanding() == 0) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: db_read_return_trails_teardown the return after the "
                  "destroy retired the marked home and ended its round\n");
    }
    arts_shutdown();
    return;
  }
  if (late) {
    arts_printf("FAIL: db_read_return_trails_teardown the home's descriptor "
                "or its round did not end after the read request's return was "
                "let go\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  (void)edt_on(settle, RANK_H, S_COUNT, pv, 0, NULL_GUID);
}

/* runs on H once WO, RO and the watcher completed. paramv: B */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[S_COUNT] = {paramv[0], arts_db_descriptors_ended(), 0u, 0u};
  arts_db_destroy((arts_guid_t)paramv[0]);
  (void)edt_on(settle, RANK_H, S_COUNT, pv, 0, NULL_GUID);
}

/* runs on H. depv: B (RW). paramv: the latch of WO's, RO's and the
 * watcher's completions */
static void wh(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
               arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t b = depv[0].guid;
  arts_guid_t latch = (arts_guid_t)paramv[0];
  arts_guid_t w = edt_on(wo, RANK_O, 0, NULL, 1, latch);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
  await_home_word(b, true, 1u);
  arts_guid_t r = edt_on(ro, RANK_O, 0, NULL, 1, latch);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
  await_home_word(b, false, 1u);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != RANK_H) {
    arts_printf("FAIL: db_read_return_trails_teardown needs two ranks, main "
                "on rank %u\n",
                RANK_H);
    arts_test_fail();
    arts_shutdown();
  }
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = RANK_H;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  if (b == NULL_GUID || p == NULL || arts_guid_get_rank(b) != RANK_H) {
    arts_printf("FAIL: db_read_return_trails_teardown no block homed on rank "
                "%u\n",
                RANK_H);
    arts_test_fail();
    arts_shutdown();
  }
  memset(p, 0x5a, BYTES);
  arts_db_release(b);
  arts_guid_t latch = latch_on(RANK_H, 3);
  (void)edt_on(watcher, RANK_O, 0, NULL, 0, latch);
  uint64_t dpv[1] = {(uint64_t)b};
  arts_guid_t d = edt_on(destroyer, RANK_H, 1, dpv, 1, NULL_GUID);
  arts_add_dependence(latch, d, 0, DB_MODE_SCALAR);
  uint64_t wpv[1] = {(uint64_t)latch};
  arts_guid_t w = edt_on(wh, RANK_H, 1, wpv, 1, NULL_GUID);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
}

int main(int argc, char **argv) {
  arts_excl_own_read_return_hook = own_return_hook;
  return arts_rt(argc, argv);
}
