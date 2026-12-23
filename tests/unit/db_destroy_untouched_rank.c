/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_destroy_untouched_rank — a destroy issued on a rank that holds no copy
 * of the block reaches the block's home and tears it down.
 *
 * The main task creates a block homed on its own rank, writes it and
 * releases it; a task on the last rank, which receives the GUID only as a
 * parameter and never acquires it, destroys it.  The home then polls its
 * route table until the block is no longer installed; a block still
 * installed 20 s after the home's first poll fails the run.  Where the build
 * counts destroy rounds (ARTS_DEBUG_LANDING_BALANCE) the home also waits for
 * its one round to have started, then to have ended, and checks at the end
 * that exactly one started: the issuer is outside the block's roster, so no
 * notice or answer is made on its behalf.  Where the build counts the
 * descriptors a rank ended (ARTS_DEBUG_DB_QUARANTINE) the home also waits
 * until it ended exactly one since the main task began, the block's home
 * descriptor, the only one it holds: a count left on a home whose roster is
 * empty keeps it.  Every arm's
 * `arts_db_destroy_arrived` is reached by that destroy, so each arm's home
 * teardown runs for a block no other rank ever touched.
 *
 * Needs two ranks.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "../test_failure_status.h"

#define SETTLE_MS 20000L
#define BYTES 64u

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  return arts_edt_create(fn, paramc, paramv, 0, NULL, &h);
}

/* runs on the home. paramv: g, the home's clock at its first poll (0 before
 * it), the home's descriptors ended when the main task began */
static void poller(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[3] = {paramv[0], paramv[1] ? paramv[1] : (uint64_t)now_ms(),
                    paramv[2]};
  arts_shared_ptr_t h = arts_route_table_lookup_db((arts_guid_t)paramv[0]);
  bool live = arts_shared_get(h) != NULL;
  arts_shared_release(&h);
#ifdef ARTS_DEBUG_LANDING_BALANCE
  /* started before outstanding: a zero outstanding read after started
   * reached its expected value is the round's end, not a zero from before
   * its start. */
  uint64_t started = arts_db_destroy_rounds_started();
  if (started > 1u) {
    arts_printf("FAIL: db_destroy_untouched_rank %lu rounds started on the "
                "home, expected 1\n",
                (unsigned long)started);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (started < 1u || arts_db_destroy_rounds_outstanding() != 0) {
    live = true;
  } else if (!live && arts_db_destroy_rounds_started() != 1u) {
    arts_printf("FAIL: db_destroy_untouched_rank the home started a second "
                "round\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
#endif
#ifdef ARTS_DEBUG_DB_QUARANTINE
  /* The home's descriptor ends at its last count's drop, which can trail its
   * uninstall and its round's end. */
  uint64_t ended = arts_db_descriptors_ended() - paramv[2];
  if (ended > 1u) {
    arts_printf("FAIL: db_destroy_untouched_rank the home ended %lu "
                "descriptors, expected 1\n",
                (unsigned long)ended);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (ended == 0u) {
    live = true;
  }
#endif
  if (!live) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: db_destroy_untouched_rank destroyed from rank %u\n",
                  arts_get_total_ranks() - 1u);
    }
    arts_shutdown();
    return;
  }
  if (now_ms() - (long)pv[1] > SETTLE_MS) {
    arts_printf("FAIL: db_destroy_untouched_rank block %lu still installed, "
                "its destroy round still open or its descriptor not ended on "
                "its home\n",
                (unsigned long)paramv[0]);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  (void)edt_on(poller, arts_get_current_rank(), 3, pv);
}

/* runs on the last rank. paramv: g, home, the home's descriptors ended when
 * the main task began */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
  uint64_t pv[3] = {paramv[0], 0u, paramv[2]};
  (void)edt_on(poller, (unsigned int)paramv[1], 3, pv);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() < 2u) {
    arts_printf("FAIL: db_destroy_untouched_rank needs two ranks\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t ended = 0u;
#ifdef ARTS_DEBUG_DB_QUARANTINE
  ended = arts_db_descriptors_ended();
#endif
  unsigned int home = arts_get_current_rank();
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = home;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  if (g == NULL_GUID || p == NULL) {
    arts_printf("FAIL: db_destroy_untouched_rank create refused\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  memset(p, 1, BYTES);
  arts_db_release(g);
  uint64_t pv[3] = {(uint64_t)g, home, ended};
  (void)edt_on(destroyer, arts_get_total_ranks() - 1u, 3, pv);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
