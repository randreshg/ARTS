/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/

/// @file coherence_payload_large.c
/// @brief Large-payload cross-rank coherence transfer correctness.
///
/// Every distributed coherence transfer that carries DB data — an ownership
/// grant, an RO snapshot, a write-through publish — must deliver the whole
/// payload bit-for-bit.  This test drives DBs up a size ladder, 256 KiB to
/// 8 MiB, far above the sizeof(int) DBs elsewhere in the suite, and checks
/// every element of every payload, so bytes that land at the wrong offset or
/// only partly land surface as a mismatch.
///
/// Flow (RW writer -> RO readers, two phases so the pattern is durably
/// established before any reader):
///   Phase 1 — N_DBS DBs (one per rung of the size ladder) are created
///     round-robin across ranks; a home-rank RW init writer stamps
///     DB[j] = PATTERN(j) for every element.  All init writers run inside one
///     group.
///   Phase 2 — gated on that group (so every init writer has RELEASED
///     its RW grant first), WORKERS_PER_DB RO readers per DB, each pinned to a
///     rank != the DB home, acquire RO (which pulls the whole payload
///     cross-rank as one snapshot) and verify every element equals PATTERN(j)
///     (arts_abort on any mismatch).  RO (not concurrent RW) keeps the flow
///     well-defined under every protocol while still moving the whole payload
///     across ranks.
///   * A second group gates a shutdown EDT that prints PASS once every
///     reader has completed.
///
/// The phase barrier matters: without it a remotely-homed DB's init writer must
/// first migrate to its home rank, letting workers on other ranks race ahead
/// and acquire the still-unwritten DB — a coherence-ordering artifact unrelated
/// to the transfer this test targets.  A transfer bug instead surfaces as wrong
/// bytes (element mismatch -> FAIL) or a reader that never completes (ctest
/// TIMEOUT); when every hop verifies the run prints PASS.  Fails on < 2
/// ranks.

#include "arts.h"
#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>

/* Size ladder — one DB per rung: two at 256 KiB, one at 2 MiB, one at
 * 8 MiB. */
#define N_DBS 4
#define WORKERS_PER_DB 3
static const uint32_t db_bytes[N_DBS] = {256u * 1024u, 256u * 1024u,
                                         2u * 1024u * 1024u,
                                         8u * 1024u * 1024u};

static inline int pattern(uint32_t j) {
  return (int)((uint32_t)j * 2654435761u + 0x9e3779b9u);
}

static void init_writer_edt(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)depc;
  if (paramc < 1) {
    arts_printf("FAIL: init_writer missing size param\n");
    arts_abort(1);
  }
  uint32_t n_ints = (uint32_t)paramv[0];
  int *data = (int *)depv[0].ptr;
  if (data == NULL) {
    arts_printf("FAIL: init_writer got NULL ptr\n");
    arts_abort(1);
  }
  for (uint32_t j = 0; j < n_ints; j++) {
    data[j] = pattern(j);
  }
}

static void verify_worker_edt(uint32_t paramc, const uint64_t *paramv,
                              uint32_t depc, arts_edt_dep_t depv[]) {
  (void)depc;
  if (paramc < 2) {
    arts_printf("FAIL: worker missing paramv\n");
    arts_abort(1);
  }
  uint32_t n_ints = (uint32_t)paramv[1];
  /* RO read-only view: the whole DB was shipped cross-rank as one snapshot. */
  const int *data = (const int *)depv[0].ptr;
  if (data == NULL) {
    arts_printf("FAIL: worker got NULL ptr\n");
    arts_abort(1);
  }
  /* Verify the WHOLE payload arrived intact — a partial or misplaced transfer
   * corrupts interior bytes a spot-check would never see. */
  for (uint32_t j = 0; j < n_ints; j++) {
    if (data[j] != pattern(j)) {
      arts_printf("FAIL: payload corruption at element %u: got %d expected %d "
                  "(worker id %llu)\n",
                  j, data[j], pattern(j), (unsigned long long)paramv[0]);
      arts_abort(1);
    }
  }
}

static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("PASS: %d DBs (256 KiB .. 8 MiB) verified by %d cross-rank RO "
              "readers each\n",
              N_DBS, WORKERS_PER_DB);
  arts_shutdown();
}

/* Phase 2: gated on the init group (so every init writer has released
 * its RW grant and the pattern is durably at each DB's owner), fan out the
 * cross-rank RO verify readers.  The N_DBS DB GUIDs arrive via paramv. */
static void phase2_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  unsigned int nnodes = arts_get_total_ranks();

  arts_guid_t shut = arts_edt_create(
      shutdown_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t work_group = arts_event_create(&gh);
  arts_add_dependence(work_group, shut, 0, DB_MODE_SCALAR);

  for (uint32_t d = 0; d < paramc; d++) {
    arts_guid_t db = (arts_guid_t)paramv[d];
    unsigned int home = d % nnodes;
    /* Each reader is pinned to a rank other than the DB's home, so its RO
     * acquire pulls the whole payload across the wire as one snapshot.  RO is
     * used (not RW): the readers only observe, so the flow is well-defined under
     * every protocol, and it still moves the whole payload across ranks. */
    for (int w = 0; w < WORKERS_PER_DB; w++) {
      unsigned int worker_rank =
          (home + 1u + (unsigned int)w % (nnodes - 1u)) % nnodes;
      uint64_t wparams[2] = {(uint64_t)d * WORKERS_PER_DB + (uint64_t)w,
                             db_bytes[d] / sizeof(int)};
      arts_guid_t wk =
          arts_edt_create(verify_worker_edt, 2, wparams, 1, NULL,
                          &(arts_edt_hint_t){.rank = worker_rank,
                                             .group = work_group,
                                             .worker = ARTS_HINT_ANY_WORKER});
      arts_add_dependence(db, wk, 0, DB_MODE_RO);
    }
  }
  arts_event_satisfy_slot(work_group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  unsigned int nnodes = arts_get_total_ranks();
  if (nnodes < 2) {
    arts_printf("FAIL: coherence_payload_large needs 2+ ranks (has %u)\n",
                nnodes);
    arts_test_fail();
    arts_shutdown();
    return;
  }

  arts_printf("=== coherence_payload_large (%d DBs, 256 KiB .. 8 MiB, "
              "%d workers/DB, %u ranks) ===\n",
              N_DBS, WORKERS_PER_DB, nnodes);

  /* Phase 1: create the DBs, then a phase-2 EDT carrying their GUIDs that is
   * gated on the init group, then the home-rank init writers.  The
   * barrier guarantees every init writer has stamped-and-released its DB before
   * a single verify worker acquires it — so a failure can only be payload
   * corruption, never the init-vs-worker acquire race a remotely-homed DB would
   * otherwise hit. */
  arts_guid_t dbs[N_DBS];
  for (int d = 0; d < N_DBS; d++) {
    void *raw = NULL;
    unsigned int home = (unsigned int)(d % (int)nnodes);
    dbs[d] = arts_db_create(&raw, db_bytes[d], ARTS_DB, ARTS_DB_PROP_NONE,
                            &(arts_db_hint_t){.rank = home});
    /* Release the creator's initial RW grant so the DB's home copy is published
     * before any acquire — a defensive publish that is harmless under every
     * OCR-coherence protocol. */
    arts_db_release(dbs[d]);
  }

  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t init_group = arts_event_create(&gh);
  arts_guid_t phase2 = arts_edt_create(
      phase2_edt, N_DBS, (uint64_t *)dbs, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(init_group, phase2, 0, DB_MODE_SCALAR);

  for (int d = 0; d < N_DBS; d++) {
    unsigned int home = (unsigned int)(d % (int)nnodes);
    uint64_t n_ints = db_bytes[d] / sizeof(int);
    arts_guid_t init = arts_edt_create(
        init_writer_edt, 1, &n_ints, 1, NULL,
        &(arts_edt_hint_t){
            .rank = home, .group = init_group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(dbs[d], init, 0, DB_MODE_RW);
  }
  arts_event_satisfy_slot(init_group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
