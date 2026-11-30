/******************************************************************************
** Copyright 2019 Battelle Memorial Institute
** Licensed under the Apache License, Version 2.0
******************************************************************************/
/// @file main_rank_overflow_abort.c
/// @brief arts_rt aborts (exit 1) when the configured rank count exceeds the
///        GUID layout limit (ARTS_GUID_RANK_COUNT_MAX == 4094).
///
/// arts_rt guards config.table_length among its checks of the run as a whole,
/// BEFORE any transport setup or process launch:
///   if (table_length > ARTS_GUID_RANK_COUNT_MAX) ARTS_ERROR(...);
/// ARTS_ERROR ends the process with status 1.  The check comes first
/// so an over-limit node count aborts before the spawner would ever fork that
/// many processes.
///
/// ARTS reads each config variable from the environment when present
/// (arts_config_find_variable does getenv(name)), so this test sets
/// node_count=4095 in its own main() before calling arts_rt: the first count
/// the guard refuses, so a guard that admits one count too many fails the
/// test.  The guard runs before transport setup and before the spawner of a
/// local run starts any rank, so it guarantees that no process is launched.  A
/// regressed guard is bounded by the tripwire at the top of main(): main()
/// marks the environment before arts_rt, and every rank the spawner starts
/// inherits the mark and exits at once reporting RANK_OVERFLOW_NO_ABORT; a
/// local run's CPU check also refuses such a count, without the guard's
/// message.  The startup budget is cut to one second, so a rank that starts
/// anyway stops waiting for its peers at once and a guard that admits the
/// count fails the test within seconds.  The test is judged on exit status 1
/// and the guard's message.
///
/// Single-node; no validity, retention, read source or payload
/// store changes the guard (it sits above the coherence layer).  Asserts the
/// guard works (clean abort, exit 1).

#include "arts.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SPAWNED_MARK "MAIN_RANK_OVERFLOW_ABORT_SPAWNED"

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* Never reached: the rank-count overflow guard aborts during arts_rt bring-up
   * before main_edt is ever scheduled. */
  arts_printf("UNEXPECTED: main_edt ran despite rank overflow\n");
  arts_shutdown();
}

int main(int argc, char **argv) {
  /* A launched rank exists only if the guard admitted the count. */
  if (getenv(SPAWNED_MARK) != NULL) {
    printf("RANK_OVERFLOW_NO_ABORT: a rank was launched\n");
    fflush(stdout);
    _exit(1);
  }
  setenv(SPAWNED_MARK, "1", 1);
  /* Only a regressed guard reaches the transport, which then waits this long
   * for ranks the tripwire has already ended. */
  setenv("ARTS_STARTUP_TIMEOUT_S", "10", 1);

  /* Force an over-limit configured rank count via the env override path.  The
   * GUID rank field holds the rank plus one in 12 bits, so 4094 ranks are the
   * most a run has; 4095 is one past it. */
  setenv("node_count", "4095", 1);

  return arts_rt(argc, argv);
}
