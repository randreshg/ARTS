/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* signal_timer_nested — an EDT's satisfy that runs another satisfy on its
 * thread.  Run where TIME_EDT_SIGNAL is captured: the run ends by itself when
 * every satisfy has been made, and a timer started twice ends it with an
 * error.
 *
 * Usage: signal_timer_nested <rounds>            (two ranks or more)
 *
 * A round, all of it created by main on rank 0:
 *   R  (rank 1) reads block B and satisfies W's second slot, so rank 1 holds
 *      a copy of B before W runs;
 *   W  (rank 0) writes B and releases it, which awaits the answer of rank 1
 *      for the copy; then satisfies event E, whose dependent is the EDT D,
 *      and, after a delay that differs from round to round, satisfies the EDT
 *      X.  Both satisfies wait their turn behind the release.
 * The answer arrives on another thread while W's thread issues the satisfy of
 * X.  When the issue finds the release answered and no thread advancing W's
 * queue yet, W's thread advances it from inside that satisfy: it runs the
 * satisfy of E, whose fire satisfies D on the same thread.
 * D and X count a latch down; its fire runs the EDT that ends the run, after
 * a spin of END_NS: the registration's record check holds TIME_EDT_SIGNAL
 * below that spin, which a timer some thread never stopped would exceed, and
 * above zero, which a timer never started would not reach.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "arts.h"

#define END_NS 2000000000ull

static uint64_t now_ns(void) {
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void count_down(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

/* [W] */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, NULL_GUID, DB_MODE_SCALAR);
}

/* [E, X, delay in ns] */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  ((char *)depv[0].ptr)[0] = 1;
  arts_db_release(depv[0].guid);
  arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID, 0);
  const uint64_t until = now_ns() + paramv[2];
  while (now_ns() < until) {
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[1], 0, NULL_GUID, DB_MODE_SCALAR);
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t until = now_ns() + END_NS;
  while (now_ns() < until) {
  }
  printf("PASS signal_timer_nested\n");
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  char **argv = (char **)paramv[1];
  const uint64_t rounds = paramv[0] >= 2 ? strtoull(argv[1], NULL, 10) : 1u;
  if (arts_get_total_ranks() < 2u || rounds == 0u) {
    printf("FAIL signal_timer_nested: needs two ranks and a round\n");
    arts_abort(1);
  }
  const arts_edt_hint_t here = {.rank = 0, .worker = ARTS_HINT_ANY_WORKER};
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH((int64_t)(2u * rounds));
  uint64_t latch = (uint64_t)arts_event_create(&lh);
  arts_guid_t end = arts_edt_create(finale, 0, NULL, 1, NULL, &here);
  arts_add_dependence((arts_guid_t)latch, end, 0, DB_MODE_SCALAR);

  for (uint64_t i = 0; i < rounds; i++) {
    arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
    dh.rank = 0;
    void *bytes = NULL;
    arts_guid_t b =
        arts_db_create(&bytes, 64, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
    arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
    arts_guid_t e = arts_event_create(&eh);
    arts_guid_t d = arts_edt_create(count_down, 1, &latch, 1, NULL, &here);
    arts_add_dependence(e, d, 0, DB_MODE_SCALAR);
    arts_guid_t x = arts_edt_create(count_down, 1, &latch, 1, NULL, &here);
    uint64_t wp[3] = {(uint64_t)e, (uint64_t)x, (i % 64u) * 4000u};
    arts_guid_t w = arts_edt_create(writer, 3, wp, 2, NULL, &here);
    uint64_t rp[1] = {(uint64_t)w};
    arts_guid_t r = arts_edt_create(
        reader, 1, rp, 1, NULL,
        &(arts_edt_hint_t){.rank = 1, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(b, r, 0, DB_MODE_RO);
    arts_add_dependence(b, w, 0, DB_MODE_RW);
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
