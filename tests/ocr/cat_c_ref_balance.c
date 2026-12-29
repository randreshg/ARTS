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

/// @file cat_c_ref_balance.c
/// @brief Cat-C self-send / dispatcher ref get/release balance.
///
/// Every Cat-C coherence handler that resolves its block (CACHE_DESTROY /
/// SNAPSHOT_REDIRECT / GRANT_INVALIDATE, and each arm's own) pins the
/// home/owner db_s with a ref-counted resolution + `arts_shared_get` and MUST
/// `arts_shared_release` on EVERY path that returns: the HIT, and the two
/// legal misses (the destroy notice's, answered, and the recall's, dropped).
/// Any other miss ends the run, so the churn below meets none.  An answer
/// (SNAPSHOT_RESPONSE / PUBLISH_ACK / GRANT_CONFIRM / GRANT_CONFIRM_ACK) looks
/// nothing up: it acts on the
/// descriptor its token names, under the count its open request or round
/// holds, and drops that count when its request or round ends, a retired
/// descriptor included.  A path that skips either release leaks a ref: the
/// route-table cb (and hence the DB) is never destroyed.  Conversely a
/// handler keeps its ref or count across its body so a concurrent destroy
/// cannot free the db_s mid-handler (no UAF).
///
/// Black-box driver: a high-churn create→acquire(RO+RW across ranks)→destroy
/// loop on a fresh DB GUID every generation.  It drives the lookups' HIT paths
/// (the CACHE_DESTROY fan-out, SNAPSHOT_REDIRECT) and the answers
/// (SNAPSHOT_RESPONSE on an RO acquire, PUBLISH_ACK and the PUBLISH_CTS wake
/// on an RW release, GRANT_CONFIRM[_ACK] on an ownership transfer) where the
/// protocol uses them.  Each generation's DB is explicitly destroyed; if any
/// path leaked a ref or a count, the cb would never reach refcount 0 and the
/// group would never fire → ctest TIMEOUT FAIL.  The HIT-path UAF would
/// surface as an ASan use-after-free / SIGSEGV.
///
/// Config-agnostic: every protocol has its own Cat-C set; the loop drives
/// whichever ones the build compiles.  The write turns of one generation are
/// unordered, which the CDAG model does not admit.

#include "arts.h"

#include <stdint.h>
#include <stdio.h>

#include "../test_failure_status.h"

#define ITERS 200u

static void rw_writer_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  unsigned int *d = (unsigned int *)depv[0].ptr;
  if (d != NULL) {
    d[0] = d[0] + 1u;
  }
}

static void ro_reader_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv; /* tolerant — the point is that it runs (woken), not the value. */
}

static void generation_edt(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]);

/* paramv: the generation, and the previous generation's block (NULL_GUID
 * for none), destroyed once its group fired. */
static void generation(const uint64_t *paramv) {
  unsigned int nranks = arts_get_total_ranks();
  uint64_t it = paramv[0];
  if ((arts_guid_t)paramv[1] != NULL_GUID) {
    /* A leaked Cat-C ref would keep the cb from reaching refcount 0. */
    arts_db_destroy((arts_guid_t)paramv[1]);
  }
  if (it == ITERS) {
    arts_printf("PASS: cat_c_ref_balance %u iters x %u ranks\n", ITERS, nranks);
    arts_shutdown();
    return;
  }

  void *ptr = NULL;
  arts_guid_t db =
      arts_db_create(&ptr, sizeof(unsigned int), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  ((unsigned int *)ptr)[0] = 0u;
  arts_db_release(db);

  /* Drive RW (publish/ownership/ACK Cat-C) then RO (snapshot/redirect
   * Cat-C) across every rank so each foreign rank's cache pins + must
   * release. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  for (unsigned int r = 0; r < nranks; r++) {
    arts_guid_t w = arts_edt_create(
        rw_writer_edt, 0, NULL, 1, NULL,
        &(arts_edt_hint_t){
            .rank = r, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, w, 0, DB_MODE_RW);

    arts_guid_t ro = arts_edt_create(
        ro_reader_edt, 0, NULL, 1, NULL,
        &(arts_edt_hint_t){
            .rank = r, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, ro, 0, DB_MODE_RO);
  }
  uint64_t next[2] = {it + 1u, (uint64_t)db};
  arts_guid_t n = arts_edt_create(
      generation_edt, 2, next, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void generation_edt(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  generation(paramv);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_printf("=== cat_c_ref_balance ===\n");
  generation((const uint64_t[2]){0u, NULL_GUID});
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
