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

/// @file route_table_remote_guid.c
/// @brief Tests route table operations with blocks homed on every non-zero
///        rank, each created there, all wired into one rank-0 EDT.  Scales
///        to any rank count — each rank owns a distinct block and a distinct
///        dependence slot, so no slot is double-signaled.  Requires multi-node
///        (node_count > 1).

#include "arts.h"

#include <stdio.h>

/// Per-rank payload: rank n writes BASE_VALUE + n so the reader can verify
/// each remote-created DB routed back its own (correct) buffer.
#define BASE_VALUE 999u

void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  (void)paramc;
  (void)paramv;
  arts_shutdown();
}

/// depv[i] = the DB created on rank i+1; hard-gates each payload.
void acquire_test(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  for (uint32_t i = 0; i < depc; i++) {
    unsigned int *num = (unsigned int *)depv[i].ptr;
    unsigned int expected = BASE_VALUE + (i + 1);
    if (num == NULL || *num != expected) {
      (void)fprintf(stderr,
                    "FAIL: slot %u: ptr=%p value=%u expected=%u (remote-guid "
                    "DB from rank %u routed wrong data)\n",
                    i, (void *)num, num ? *num : 0u, expected, i + 1);
      arts_abort(1);
    }
    arts_printf("%u %u i: %u %u\n", arts_get_current_rank(),
                arts_get_current_worker(), i, *num);
  }
}

/// node_setup paramv: [0]=node_id, [1]=edt_guid.  Runs on rank node_id
/// (>= 1): creates THAT rank's DB, writes it and releases it, and only then
/// wires it to its own slot (node_id - 1) of the rank-0 EDT.
void node_setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int node_id = (unsigned int)paramv[0];
  arts_guid_t local_edt_guid = (arts_guid_t)paramv[1];
  void *raw = NULL;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  arts_guid_t local_db_guid = arts_db_create(&raw, sizeof(unsigned int),
                                             ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  unsigned int *ptr = (unsigned int *)raw;
  *ptr = BASE_VALUE + node_id;
  arts_db_release(local_db_guid);
  arts_add_dependence(local_db_guid, local_edt_guid, node_id - 1, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int nranks = arts_get_total_ranks();
  arts_guid_t local_edt_guid = arts_guid_reserve(ARTS_GUID_EDT, 0);

  /* Shutdown waits for the reader and every producer to finish, their
   * releases included. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t done = arts_event_create(&gh);
  arts_guid_t shut = arts_edt_create(shutdown_edt, 0, NULL, 1, NULL, NULL);
  arts_add_dependence(done, shut, 0, DB_MODE_SCALAR);
  arts_edt_create(acquire_test, 0, NULL, nranks - 1, NULL,
                  &(arts_edt_hint_t){.guid = local_edt_guid,
                                     .group = done,
                                     .worker = ARTS_HINT_ANY_WORKER});

  /* One block per non-zero rank, homed on and created by that rank; each
   * rank signals exactly its own slot. */
  for (unsigned int n = 1; n < nranks; n++) {
    uint64_t args[2];
    args[0] = (uint64_t)n;
    args[1] = (uint64_t)local_edt_guid;
    arts_edt_create(node_setup, 2, args, 0, NULL,
                    &(arts_edt_hint_t){.rank = n,
                                       .group = done,
                                       .worker = ARTS_HINT_ANY_WORKER});
  }
  arts_event_satisfy_slot(done, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
