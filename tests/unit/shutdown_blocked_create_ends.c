/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_create_issue — every create path of a data block, from EDTs on every
 * rank, names the block at its home, leaves the home's roster as the create's
 * hold dictates, and leaves a block every protocol serves and destroys.
 *
 * A scenario is a creating rank c, a home h in {c, c+1, c+2} (mod the rank
 * count; c+2 only where there are three ranks or more), a mode (the creator's
 * hold, or ARTS_DB_PROP_NO_ACQUIRE) and a size (0, 64, 65536 bytes).  Its
 * creator EDT runs on c and creates the block homed on h; with the hold it
 * writes pattern P0 and releases.  Where the home's answer carries a credit
 * ({VAL,INV}·HOME and FLUSH), the creator's own descriptor of a non-empty
 * block homed elsewhere holds a non-zero credit txid when the create returns,
 * read before the release.  The creator then makes, in order:
 *   - a reader on h holding the block RO, before any other rank touches it:
 *     it checks P0 (with the hold) and reads the home's roster, which must
 *     name an acquiring creator other than h and no NO_ACQUIRE creator;
 *   - a writer on w (RW; with the hold it checks P0 first), which writes P1,
 *     w being another rank than h for a NO_ACQUIRE block, whose first writer
 *     it is;
 *   - readers on c and on h, which read P1;
 *   - a destroyer on c, after both readers.
 * A zero-size block's pointer is NULL on every rank.  Every creator gives its
 * block's name to one collector EDT as the value of a DB_MODE_NULL slot, and
 * the names must be pairwise distinct.  After all destroys every rank's route
 * table holds none of the blocks; where the build counts the descriptors a
 * rank ended (ARTS_DEBUG_DB_QUARANTINE) a rank ended exactly one per block it
 * held a descriptor of (the ranks c, h and w), and where it counts destroy
 * rounds (ARTS_DEBUG_LANDING_BALANCE) a rank started one round per block it
 * homes and has none outstanding.  A DB-free EDT then ends the run.
 *
 * Every wait is bounded at 20 s and fails the run at its bound.
 */

#include <stdbool.h>

/* shutdown_blocked_create_ends — a create homed on another rank, asleep for the
 * home's answer when the run ends, leaves every rank ending.
 *
 * Rank 1's creator EDT creates a block homed on rank 0 and its worker sleeps
 * until the home's answer posts it.  The home's request body calls
 * arts_db_create_answer_hook after it installed the block and before its answer
 * leaves; the hook sets a flag and holds the progress thread that dispatched
 * the request there.  A shutdown EDT on rank 0 waits for the flag and ends the
 * run, so the answer is never sent and rank 1's worker is still asleep in its
 * create when its rank ends.
 *
 * A thread held at the hook owns a counted reference to the installed home
 * descriptor and the pending node carrying its copy of the request; it holds no
 * lock and no completion-queue token, because dispatch runs after the token is
 * released.  The home's other progress thread therefore still reaps, so the
 * end's traffic reaches every rank.  The held thread and the sleeping worker
 * are threads that never stop: nothing on the way out waits for either, so each
 * rank's teardown oracle finds a thread still running within its stop bound and
 * skips, and the rank ends with status 0.  A create that returned before its
 * answer could exist, or an end that waits for the held thread, fails the test.
 *
 * The hook only stores a flag and waits on nothing the held thread's dispatch
 * would deliver.
 */

#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/db.h"

#if !defined(ARTS_DEBUG_INJECTION)
#error "shutdown_blocked_create_ends needs the injection hooks"
#endif

#define RANK_HOME 0u
#define RANK_CREATOR 1u
#define HOOK_HOLD_MS 60000L
#define FLAG_WAIT_MS 20000L

/* Set once by the hook on the home (release); read by the shutdown EDT
 * (acquire). */
static _Atomic(bool) g_held;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void answer_hook(arts_guid_t db_guid) {
  (void)db_guid;
  atomic_store_explicit(&g_held, true, memory_order_release);
  long start = now_ms();
  while (now_ms() - start <= HOOK_HOLD_MS) {
    sched_yield();
  }
  arts_printf("FAIL: shutdown_blocked_create_ends rank %u held the create's "
              "answer %ld ms and the run did not end\n",
              arts_get_current_rank(), HOOK_HOLD_MS);
  arts_test_fail();
}

/* runs on the creator's rank */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = RANK_HOME;
  (void)arts_db_create(&p, 64u, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  arts_printf("FAIL: shutdown_blocked_create_ends the create returned before "
              "its answer could arrive\n");
  arts_test_fail();
}

/* runs on the home */
static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  long start = now_ms();
  while (!atomic_load_explicit(&g_held, memory_order_acquire)) {
    if (now_ms() - start > FLAG_WAIT_MS) {
      arts_printf("FAIL: shutdown_blocked_create_ends the home's request body "
                  "never reached the hook\n");
      arts_test_fail();
      arts_shutdown();
      return;
    }
    sched_yield();
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: shutdown_blocked_create_ends reached shutdown\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != RANK_HOME) {
    arts_printf("FAIL: shutdown_blocked_create_ends needs two ranks, main on "
                "rank %u\n",
                RANK_HOME);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = RANK_CREATOR;
  (void)arts_edt_create(creator_edt, 0, NULL, 0, &h);
  h.rank = RANK_HOME;
  (void)arts_edt_create(shutdown_edt, 0, NULL, 0, &h);
}

int main(int argc, char **argv) {
  arts_db_create_answer_hook = answer_hook;
  return arts_rt(argc, argv);
}
