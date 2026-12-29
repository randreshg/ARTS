/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* counter_open_timer — a timer still running when a rank writes its record is
 * in the record up to that moment.  The registration's record check holds
 * TIME_EDT_EXEC to a lower bound; the program judges nothing itself.
 *
 * Usage: counter_open_timer <runners>
 *
 * With <runners> = 0, main spins END_NS in its body and ends the run from it:
 * its body never returns, so its timer is running when rank 0 writes.
 *
 * With <runners> = 1, main creates the runner on the last rank and returns.
 * The runner creates the ender on rank 0 and then spins RUNNER_NS; the ender
 * spins END_NS and ends the run.  The ender's timer is running when rank 0
 * writes, END_NS or more after it started.  The runner's timer started before
 * the ender existed, so when its rank writes, after the ender's whole spin, it
 * has run END_NS or more whether its body has returned or not: the bound on
 * the runner's rank needs no assumption on when a message arrives or a worker
 * steals.
 */

#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "arts.h"

#define END_NS 150000000ull
#define RUNNER_NS 600000000ull

static uint64_t now_ns(void) {
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void spin(uint64_t ns) {
  const uint64_t until = now_ns() + ns;
  while (now_ns() < until) {
  }
}

static void ender(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  spin(END_NS);
  arts_shutdown();
}

static void runner(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)arts_edt_create(
      ender, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  spin(RUNNER_NS);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  char **argv = (char **)paramv[1];
  const unsigned long runners =
      paramc >= 2 && paramv[0] >= 2 ? strtoul(argv[1], NULL, 10) : 0ul;
  if (runners != 0) {
    (void)arts_edt_create(
        runner, 0, NULL, 0, NULL,
        &(arts_edt_hint_t){.rank = arts_get_total_ranks() - 1u,
                           .worker = ARTS_HINT_ANY_WORKER});
    return;
  }
  spin(END_NS);
  arts_shutdown();
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
