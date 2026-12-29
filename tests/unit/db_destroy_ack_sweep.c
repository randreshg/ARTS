/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_destroy_ack_sweep — a destroy round a run's end cuts keeps its home and
 * its buffer reachable, and the teardown's retired-home sweep, where there is
 * one, ends it.
 *
 * One rank.  An EDT creates a block with a nonempty buffer, releases it and,
 * through the descriptor it looks up, runs the home's round as the arms'
 * destroy does: the begin wins, the round owing the frame's unit, the retire
 * detaches the home, one synthetic peer is charged (no packet is sent, so no
 * answer ever comes) and the frame finishes.  The round is left owing the
 * peer's unit, and every pin the fixture took is dropped.  A DB-free EDT then
 * checks, before the end, that the home is still listed on the registering
 * thread's list, that its round is the one outstanding and that no
 * descriptor has ended, and takes the real end.
 *
 * With the teardown the oracle's retired-home sweep closes the round and the
 * descriptor ends with its buffer; the test's registration judges that line
 * and the leak check, which reports a buffer nothing released.  Without the
 * teardown nothing runs after the end, and the registry roots the descriptor
 * and its buffer for the leak check.
 *
 * Needs the descriptor quarantine and the landing count.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "../test_failure_status.h"

#define BYTES 256u

static uint64_t g_ended_before;

static void fail(const char *what) {
  arts_printf("FAIL: db_destroy_ack_sweep %s\n", what);
  arts_test_fail();
}

/* DB-free; paramv: the block, the thread that registered its home */
static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
#if defined(ARTS_RETIRED_HOME_REGISTRY) && defined(ARTS_DEBUG_LANDING_BALANCE) && \
    defined(ARTS_DEBUG_DB_QUARANTINE)
  struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(
      (unsigned int)paramv[1], (arts_guid_t)paramv[0]);
  if (p.named != 1u || p.cleared != 0u) {
    fail("the open round's home is not on the registering thread's list");
  }
  if (arts_db_destroy_rounds_outstanding() != 1) {
    fail("the open round is not the one outstanding");
  }
  if (arts_db_destroy_rounds_started() != 1u) {
    fail("the rank did not start exactly one round");
  }
  if (arts_db_descriptors_ended() != g_ended_before) {
    fail("the descriptor ended before the end");
  }
  arts_shared_ptr_t h = arts_route_table_lookup_db((arts_guid_t)paramv[0]);
  bool installed = arts_shared_get(h) != NULL;
  arts_shared_release(&h);
  if (installed) {
    fail("the destroyed block is still installed");
  }
#else
  (void)paramv;
  fail("built without the registry, the landing count or the quarantine");
#endif
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_destroy_ack_sweep the round is open and its home "
                "listed before the end\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  if (g == NULL_GUID || p == NULL) {
    fail("create refused");
    arts_shutdown();
    return;
  }
  memset(p, 0x5A, BYTES);
  arts_db_release(g);

#ifdef ARTS_DEBUG_DB_QUARANTINE
  g_ended_before = arts_db_descriptors_ended();
#endif
  arts_shared_ptr_t h = arts_route_table_lookup_db(g);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  if (db == NULL) {
    fail("the block's descriptor is not installed");
    arts_shared_release(&h);
    arts_shutdown();
    return;
  }
  if (!arts_db_destroy_begin(db, 1u) || !arts_db_destroy_retire(db)) {
    fail("the begin or the retire of the only frame lost");
  }
  uint64_t token = arts_db_destroy_charge(db);
  (void)token;
  arts_db_destroy_finish(db);
  arts_shared_release(&h);

  uint64_t pv[2] = {(uint64_t)g, (uint64_t)arts_thread_info.thread_id};
  (void)arts_edt_create(end_edt, 2, pv, 0, NULL,
                        &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                           .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
