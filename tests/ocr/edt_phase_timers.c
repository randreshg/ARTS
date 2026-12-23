/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_phase_timers — two phases of a rank's workers between marks, for the
 * registration's record check of TIME_EDT_READY, TIME_EDT_SORT and
 * TIME_WORKER_IDLE against the time between the marks.
 *
 * One chain, each step made runnable by the completion of the one before, so
 * that nothing is made runnable from inside a body after the chain starts.
 * Its steps run on rank 0 except where the last rank is named, and the last
 * rank's two steps exist only when it is another rank:
 *   warm    on the last rank, spins for 200 ms: every worker has found
 *           nothing to run by its end; on another rank than 0 it then calls
 *           arts_counter_mark(1)
 *   mark    arts_counter_mark(1)
 *   spin    spins for 200 ms
 *   mark    arts_counter_mark(2)
 *   mark    on the last rank, spins for 200 ms, then arts_counter_mark(2)
 *   fire    an EDT whose completion fires a latch with 32 EDT dependents of
 *           513 slots each (512 blocks they all read, and the latch), which
 *           that worker and the idle ones make runnable
 *   mark    arts_counter_mark(3), once the 32 have run; ends the run
 *
 * Between marks 1 and 2 one worker runs a body and every other worker of the
 * rank has nothing to run; the worker that made mark 1 is idle only once it
 * has finished after that body and looked for work.  Between another rank's
 * two marks, which span rank 0's spin and its own, one of its workers runs a
 * body and the others have nothing to run.  The other rank takes part by an
 * EDT of the chain, so its own workers are up before anything is asked of
 * them, however late the rank started.  Between
 * rank 0's marks 2 and 3
 * the 32 are made runnable outside any body: by the worker that fired, by idle
 * workers that take a delivery of the fire (for which that time is no longer
 * idle) and, on several ranks, possibly by a progress thread.  In both phases a
 * worker's time is in a body, or idle, or neither, never two at once, and on
 * one rank, where only workers walk, the walks from mark 2 to mark 3 that make
 * EDTs runnable are in neither: the sums the check holds to the workers' time
 * between two marks, from the first instant of the earlier entry to the second
 * of the later.
 */

#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define SLOTS 512u
#define FAN 32u
#define SPIN_NS 200000000ull

/* paramv: nanoseconds to spin, the mark to make after it or 0 */
static void step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t until = arts_get_time_stamp() + paramv[0];
  while (arts_get_time_stamp() < until) {
  }
  if (paramv[1] != 0u) {
    arts_counter_mark((uint32_t)paramv[1]);
  }
}

/* slots: the blocks, then the latch */
static void dependent(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  for (uint32_t s = 0; s + 1u < depc; s++) {
    const unsigned char *p = (const unsigned char *)depv[s].ptr;
    if (p == NULL || p[0] != (unsigned char)s) {
      arts_printf("FAIL: edt_phase_timers: slot %u does not hold its block\n",
                  s);
      arts_test_fail();
    }
  }
}

static void end_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_counter_mark(3u);
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_phase_timers\n");
  }
  arts_shutdown();
}

static arts_guid_t latch(int32_t count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  return arts_event_create(&h);
}

/* An EDT on `rank` behind `after` (NULL_GUID: none), whose completion
 * satisfies `done`. */
static void chain(unsigned int rank, arts_edt_t fn, uint64_t p0, uint64_t p1,
                  arts_guid_t after, arts_guid_t done) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = done;
  uint64_t pv[2] = {p0, p1};
  arts_guid_t e = arts_edt_create(fn, 2, pv, 1, NULL, &h);
  arts_add_dependence(after, e, 0, DB_MODE_SCALAR);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t home0 = {.rank = 0u};
  static arts_guid_t blocks[SLOTS];
  for (uint32_t s = 0; s < SLOTS; s++) {
    void *p = NULL;
    blocks[s] = arts_db_create(&p, 64u, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
    memset(p, (int)s, 64u);
    arts_db_release(blocks[s]);
  }
  /* Last step first: every EDT exists before the first can run. */
  arts_guid_t warm = latch(1), m1 = latch(1), spun = latch(1), m2 = latch(1);
  arts_guid_t go = latch(1), all = latch((int32_t)FAN);
  chain(0u, end_step, 0u, 0u, all, NULL_GUID);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.completion_event = all;
  for (uint32_t d = 0; d < FAN; d++) {
    arts_guid_t e = arts_edt_create(dependent, 0, NULL, SLOTS + 1u, NULL, &h);
    for (uint32_t s = 0; s < SLOTS; s++) {
      arts_add_dependence(blocks[s], e, s, DB_MODE_RO);
    }
    arts_add_dependence(go, e, SLOTS, DB_MODE_SCALAR);
  }
  const unsigned int far = arts_get_total_ranks() - 1u;
  arts_guid_t seen = m2;
  if (far != 0u) {
    seen = latch(1);
    chain(0u, step, 0u, 0u, seen, go);
    chain(far, step, SPIN_NS, 2u, m2, seen);
  } else {
    chain(0u, step, 0u, 0u, m2, go);
  }
  chain(0u, step, 0u, 2u, spun, m2);
  chain(0u, step, SPIN_NS, 0u, m1, spun);
  chain(0u, step, 0u, 1u, warm, m1);
  chain(far, step, SPIN_NS, far != 0u ? 1u : 0u, NULL_GUID, warm);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
