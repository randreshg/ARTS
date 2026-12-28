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
#ifndef ARTS_TRANSPORT_SHM_H
#define ARTS_TRANSPORT_SHM_H

/* libfabric's shared-memory provider: what the processes of a run agree on
 * before any fabric is up.  A rank's endpoint is a region of shared memory,
 * a file in /dev/shm that carries the endpoint's name and is removed only by a
 * rank that closes its endpoint, so the process that starts the ranks removes
 * them all by name. */

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

/* The addresses the provider's vector holds, a rank's own among them. */
#define ARTS_SHM_MAX_RANKS 256u

#define ARTS_SHM_NAME_MAX 64u

/* The bytes of a rank's region at the provider's default queue sizes, which
 * the environment can change (FI_SHM_TX_SIZE, FI_SHM_RX_SIZE).  The provider
 * starts only with that much free in /dev/shm for every CPU online. */
#define ARTS_SHM_REGION_BYTES 13452704ull

/* Whether a run whose configuration names `provider` (NULL or empty: none,
 * and FI_PROVIDER decides) is asked to use the shared-memory provider.  A list
 * that merely holds it asks for no more than one of its elements. */
static inline bool arts_shm_requested(const char *provider) {
  if (provider == NULL || provider[0] == '\0') {
    provider = getenv("FI_PROVIDER");
  }
  return provider != NULL && strcmp(provider, "shm") == 0;
}

/* This process's PID namespace, a part of the names of a run's regions. */
static inline unsigned long long arts_shm_name_space(void) {
  struct stat ns;
  return stat("/proc/self/ns/pid", &ns) == 0 ? (unsigned long long)ns.st_ino
                                             : 0u;
}

/* The name of a rank's region.  `spawner`, the process that starts the run's
 * ranks, and its PID namespace, which may share /dev/shm with others, name the
 * run: no two live runs of a host have both.  One length for every rank of a
 * run, since the provider packs its address table by the names' own lengths. */
static inline void arts_shm_region_name(char name[ARTS_SHM_NAME_MAX],
                                        unsigned long long name_space,
                                        pid_t spawner, unsigned int rank) {
  (void)snprintf(name, ARTS_SHM_NAME_MAX, "arts.%llx.%d.%03u", name_space,
                 (int)spawner, rank);
}

/* Removes the region of every rank `spawner` started; the ones already gone
 * are no error.  Only while no rank of the run lives. */
static inline void arts_shm_remove_regions(pid_t spawner, unsigned int ranks) {
  const unsigned long long name_space = arts_shm_name_space();
  for (unsigned int rank = 0; rank < ranks; rank++) {
    char name[ARTS_SHM_NAME_MAX];
    arts_shm_region_name(name, name_space, spawner, rank);
    (void)shm_unlink(name);
  }
}

#ifdef __cplusplus
}
#endif

#endif
