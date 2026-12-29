/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* status_asks_workers — a program's exit status may ask for the run's workers.
 *
 * arts_app_exit_status is read when a rank's end begins and again as the
 * process ends, after the runtime gave back what it had, and a rank whose
 * startup fails has an end too.  Each reading asks both functions and writes
 * what they say.  Once an EDT of the rank has asked, every later answer is the
 * same; before the ranks have told each other their counts it is 0.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "arts.h"

/* What an EDT of this rank was told; 0 before.  The end may read it on any
 * thread. */
static _Atomic(unsigned int) g_told;

int arts_app_exit_status(void) {
  const unsigned int total = arts_get_total_workers();
  const unsigned int last = arts_get_first_worker(arts_get_total_ranks());
  const unsigned int told = atomic_load_explicit(&g_told, memory_order_relaxed);
  const int wrong = last != total || arts_get_first_worker(0) != 0u ||
                    (told != 0u && total != told);
  char line[96];
  const int n = snprintf(line, sizeof(line),
                         "%sSTATUS_ASKS: %u workers (last %u, told %u)\n",
                         wrong ? "FAIL " : "", total, last, told);
  if (n > 0) {
    (void)!write(STDOUT_FILENO, line, (size_t)n);
  }
  return wrong;
}

static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_shutdown();
}

/* On every rank: [the end's latch]. */
static void ask(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_told, arts_get_total_workers(),
                        memory_order_relaxed);
  arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH((int32_t)ranks);
  h.rank = 0u;
  const uint64_t latch = (uint64_t)arts_event_create(&h);
  const arts_guid_t end = arts_edt_create(
      end_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)latch, end, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < ranks; r++) {
    (void)arts_edt_create(
        ask, 1, &latch, 0, NULL,
        &(arts_edt_hint_t){.rank = r, .worker = ARTS_HINT_ANY_WORKER});
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
