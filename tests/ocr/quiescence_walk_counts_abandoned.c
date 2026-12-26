/******************************************************************************
** Copyright 2019 Battelle Memorial Institute
** Licensed under the Apache License, Version 2.0
******************************************************************************/
/// @file quiescence_walk_counts_abandoned.c
/// @brief The EDTs a shutdown leaves runnable in a deque, or in the queue of
///        the worker they named, reach the teardown's quiescence walk.
///
/// The run has one worker.  Its main_edt makes EDTS_LEFT EDTs with no
/// dependence, which go to that worker's deque, and calls arts_shutdown: no
/// thread is left to run or steal them, so the deque holds exactly that many at
/// the teardown.  With the argument `named`, three in four of them name that
/// worker, so its queue holds these and its deque the rest.  The walk reports
/// the shutdown non-quiescent and names the count; the test's registration
/// matches it.

#include <stdint.h>
#include <string.h>

#include "arts.h"

#include "../test_failure_status.h"

#define EDTS_LEFT 64u

static const char *g_arg = "";

static void left_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: an EDT left at the shutdown ran\n");
  arts_test_fail();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const arts_edt_hint_t to_worker = {.rank = ARTS_HINT_CURRENT_RANK,
                                     .flags = ARTS_EDT_FLAG_WORKER,
                                     .worker = arts_get_current_worker()};
  const unsigned int named =
      strcmp(g_arg, "named") == 0 ? 3u * EDTS_LEFT / 4u : 0u;
  for (unsigned int i = 0; i < EDTS_LEFT; i++) {
    (void)arts_edt_create(left_edt, 0, NULL, 0, NULL,
                          i < named ? &to_worker : NULL);
  }
  arts_shutdown();
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_arg = argv[1];
  }
  return arts_rt(argc, argv);
}
