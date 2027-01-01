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
#ifndef ARTS_SYSTEM_CONFIG_H
#define ARTS_SYSTEM_CONFIG_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ARTS_USE_CXL
/** CXL DB allocation strategy. */
typedef enum {
  ARTS_CXL_DB_ALLOC_STATIC, /**< Always allocate on a fixed device (default). */
  ARTS_CXL_DB_ALLOC_ROUND_ROBIN /**< Distribute allocations across devices. */
} arts_cxl_db_alloc_strategy_t;
#endif /* ARTS_USE_CXL */

/* Window a local run's port block is drawn from: above the registered-service
   crowd, below the customary Linux ephemeral floor (32768), where a port is
   more often found held by an outgoing connection as its source port. */
#define ARTS_PORT_WINDOW_LO 20000U
#define ARTS_PORT_WINDOW_HI 32000U
/* How the spawner tells the ranks it starts the base of the block the run
   settled on.  Not a config key: it is an internal handoff, and a local run
   rejects any attempt to name a port by hand. */
#define ARTS_RESOLVED_PORT_ENV "ARTS_RESOLVED_PORT"
/* How the spawner tells a rank of a local run which of its descriptors is the
   socket the spawner bound to that rank's port and left open across the rank's
   start. */
#define ARTS_LISTEN_FD_ENV "ARTS_LISTEN_FD"

struct arts_config_table_s {
  unsigned int rank;
  char *ip_address;
  unsigned int port; /* the one port this row's rank listens on */
};

struct arts_config_variable_s {
  unsigned int size;
  struct arts_config_variable_s *next;
  char variable[255];
  char value[];
};

struct arts_config_count_run_s {
  unsigned int count;
  unsigned int repeat;
};

/* A thread count key: one count for every rank, or a list of counts in rank
 * order, held as its runs.  Unset, every rank's count is 0. */
struct arts_config_counts_s {
  char *text; /* the value as written */
  struct arts_config_count_run_s *runs;
  unsigned int n_runs;
  bool list; /* a list names each of the run's ranks */
};

struct arts_config_s {
  unsigned int my_rank;
  char *master_node;
  char *net_interface;
  char *launcher;
  /* The port every row's is derived from (0 while unset): named by the
     config for a remote launcher, where every rank listens on it; chosen by
     the runtime for a local one, where rank i listens on port + i. */
  unsigned int port;
  char *provider; /* libfabric provider name (fi_getinfo hints prov_name);
                     NULL/empty = auto-select.  Overrides the ambient
                     FI_PROVIDER env var when set. */
  char *fabric_domain; /* libfabric domain name (fi_getinfo hints
                          domain_attr->name, e.g. an HCA like "mlx5_0");
                          NULL/empty = provider's first domain. */
  unsigned int regpool_slab_mb; /* registered-memory slab pool size, MB */
  struct arts_config_counts_s worker_counts;
  struct arts_config_counts_s progress_counts;
  /* This rank's own, set by arts_rank_threads_init.  Until then thread_count
     is the number the launcher gave this rank (0: none) and the other two are
     0. */
  unsigned int worker_thread_count;
  unsigned int progress_thread_count;
  unsigned int thread_count;
  unsigned int nodes;
  unsigned int master_rank;
  unsigned int route_table_size;
  unsigned int nohint_edt_spread_depth;
  /* EDT stealing between ranks; the factor lies in 1..64, the patience in
   * 0..64. */
  bool edt_steal;
  unsigned int edt_steal_wait_factor;
  unsigned int edt_steal_patience;
  unsigned int route_table_entries;
  unsigned int deque_size;
  char *counter_folder;
  unsigned int counter_capture_interval;
  unsigned int scheduler;
  bool core_dump;
  bool pin_threads;
  bool shared_pu_pool; /* true when all nodes share PUs (local multi-node) */
  /* The PUs before this rank's own in the placement's order: under
     shared_pu_pool the threads of the ranks below it, known once the ranks have
     told each other their counts (arts_rank_threads_init); else 0. */
  unsigned int pu_offset;
  uint64_t stack_size;
  unsigned int table_length;
  unsigned int gpu;
  unsigned int gpu_locality;
  unsigned int gpu_fit;
  unsigned int gpu_lc_sync;
  unsigned int gpu_max_edts;
  uint64_t gpu_max_memory;
  bool gpu_p2p;
  bool gpu_buff_on;
  unsigned int gpu_route_table_size;
  unsigned int gpu_route_table_entries;
  bool free_db_after_gpu_run;
  bool run_gpu_gc_pre_edt;
  bool run_gpu_gc_idle;
  bool delete_zeros_gpu_gc;
  struct arts_config_table_s *table;
#ifdef ARTS_USE_CXL
  arts_cxl_db_alloc_strategy_t
      cxl_db_allocation_strategy;        /**< DB allocation strategy (static or
                                            round_robin). */
  unsigned int cxl_db_allocation_device; /**< Device index for static allocation
                                            (default: 0). */
#endif                                   /* ARTS_USE_CXL */
};

void arts_config_load(struct arts_config_s *config);
void arts_config_destroy(struct arts_config_s *config);

/* The workers and progress threads `rank` of this run runs, by the loaded
 * configuration: its item of each key, under a launcher that gives a rank a
 * thread count the workers being what the progress threads leave of it.  A
 * rank left without a worker ends the process. */
void arts_config_rank_counts(const struct arts_config_s *config,
                             unsigned int rank, unsigned int *workers,
                             unsigned int *progress);

/* Every key a configuration can set, `count` of them; an environment variable
 * of the same name overrides each. */
const char *const *arts_config_key_names(size_t *count);

#ifdef __cplusplus
}
#endif

#endif
