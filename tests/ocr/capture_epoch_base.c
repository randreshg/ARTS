/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* capture_epoch_base — a run whose every rank has started before it can end,
 * for the record check of the capture epochs; the program judges nothing
 * itself.
 *
 * Usage: capture_epoch_base <ms>
 *
 * main starts a chain of EDTs, one on each rank from 1 to the last; the last
 * link creates the ender on rank 0, which sleeps <ms> and ends the run.  An
 * EDT runs on a rank only once the rank's startup has released its workers,
 * which is after the rank sent its time-sync request, so every rank has a
 * request out and <ms> for its answer and its first captures before the end.
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "arts.h"

static void ender(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  struct timespec left = {.tv_sec = (time_t)(paramv[0] / 1000u),
                          .tv_nsec = (long)(paramv[0] % 1000u) * 1000000L};
  while (clock_nanosleep(CLOCK_MONOTONIC, 0, &left, &left) == EINTR) {
  }
  arts_shutdown();
}

/* [ms, the rank this hop runs on] */
static void hop(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int next = (unsigned int)paramv[1] + 1u;
  if (next < arts_get_total_ranks()) {
    uint64_t p[2] = {paramv[0], next};
    (void)arts_edt_create(
        hop, 2, p, 0, NULL,
        &(arts_edt_hint_t){.rank = next, .worker = ARTS_HINT_ANY_WORKER});
  } else {
    (void)arts_edt_create(
        ender, 1, paramv, 0, NULL,
        &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  char **argv = (char **)paramv[1];
  uint64_t p[2] = {paramv[0] >= 2 ? strtoull(argv[1], NULL, 10) : 0u, 0u};
  hop(2, p, 0, NULL);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
