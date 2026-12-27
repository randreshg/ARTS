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
#include <stdint.h>

#include "arts.h"
#include "arts/edt_context.h" /* arts_current_edt (per-worker running EDT) */
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/system/topology.h"
#include "arts/utils/stdatomic_compat.h"

arts_guid_t arts_edt_get_current_guid(void) {
  if (arts_current_edt) {
    return arts_current_edt->guid;
  }
  return NULL_GUID;
}

unsigned int arts_get_current_rank(void) { return arts_global_rank_id; }

unsigned int arts_get_total_ranks(void) { return arts_global_rank_count; }

unsigned int arts_get_workers_per_rank(void) {
  return arts_node_info.worker_thread_count;
}

/* NULL before the ranks have told each other their counts. */
static const unsigned int *first_worker(void) {
  return atomic_load_explicit(&arts_node_info.first_worker,
                              memory_order_acquire);
}

unsigned int arts_get_first_worker(unsigned int rank) {
  const unsigned int *first = first_worker();
  if (first == NULL) {
    return 0;
  }
  if (rank > arts_global_rank_count) {
    ARTS_ERROR("arts_get_first_worker: rank %u is above the run's %u rank(s)",
               rank, arts_global_rank_count);
  }
  return first[rank];
}

unsigned int arts_get_total_workers(void) {
  const unsigned int *first = first_worker();
  return first == NULL ? 0 : first[arts_global_rank_count];
}

unsigned int arts_get_current_worker(void) {
  return arts_thread_info.group_pos;
}

unsigned int arts_get_current_numa_domain(void) {
  return arts_thread_info.numa_domain_id;
}

unsigned int arts_get_total_numa_domains(void) {
  return arts_numa_domain_count;
}

unsigned int arts_get_gpus_per_rank(void) { return arts_node_info.gpu; }
