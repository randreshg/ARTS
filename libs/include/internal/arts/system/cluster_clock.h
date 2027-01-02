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
#ifndef ARTS_SYSTEM_CLUSTER_CLOCK_H
#define ARTS_SYSTEM_CLUSTER_CLOCK_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include "arts/utils/stdatomic_compat.h"

/* How far this rank's monotonic clock is ahead of rank 0's, in nanoseconds: 0
 * until the startup has measured it (arts_mesh_measure_clock), which stores it
 * once.  A value of its own that publishes nothing, so relaxed: a thread the
 * program started before the runtime may read it at any time. */
extern _Atomic(int64_t) arts_cluster_clock_ahead_ns;

/* An arts_get_time_stamp() of this rank, on rank 0's clock. */
static inline uint64_t arts_cluster_clock_of(uint64_t stamp) {
  return stamp - (uint64_t)atomic_load_explicit(&arts_cluster_clock_ahead_ns,
                                                memory_order_relaxed);
}

#ifdef __cplusplus
}
#endif
#endif /* ARTS_SYSTEM_CLUSTER_CLOCK_H */
