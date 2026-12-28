/* SPDX-License-Identifier: Apache-2.0 */
#include "arts/system/rank_threads.h"

#include <limits.h>
#include <stddef.h>

#include "arts/runtime_state.h"
#include "arts/system/identity.h"
#include "arts/system/print.h"
#include "arts/system/rotation.h"
#include "arts/transport/socket.h" /* the exchange over the mesh */
#include "arts/utils/malloc.h"
#include "arts/utils/stdatomic_compat.h"

void arts_rank_threads_check_sum(unsigned int ranks, uint64_t threads,
                                 unsigned int cpus) {
  if (threads > cpus) {
    ARTS_ERROR("launcher=local: the worker and progress threads of the run's "
               "%u ranks, %llu together, exceed the %u CPUs this process may "
               "run on: lower worker_threads, progress_threads or node_count",
               ranks, (unsigned long long)threads, cpus);
  }
}

void arts_rank_threads_init(struct arts_config_s *config, unsigned int cpus) {
  const unsigned int n = arts_global_rank_count;
  const unsigned int me = arts_global_rank_id;
  unsigned int workers_here = 0;
  unsigned int progress_here = 0;
  arts_config_rank_counts(config, me, &workers_here, &progress_here);
  config->worker_thread_count = workers_here;
  config->progress_thread_count = progress_here;
  config->thread_count = workers_here + progress_here;
  /* What no other rank's count can cure ends this rank before it tells its
   * own, so a mistyped count reaches no peer. */
  if (config->thread_count > cpus) {
    ARTS_ERROR("Rank %u: PU range [0..%u) exceeds available PUs (%u): lower "
               "worker_threads or progress_threads",
               me, config->thread_count, cpus);
  }
  struct arts_rank_threads_s *rank =
      (struct arts_rank_threads_s *)arts_calloc(n, sizeof(*rank));
  rank[me].workers = config->worker_thread_count;
  rank[me].threads = config->thread_count;
  if (n > 1u) {
    arts_mesh_exchange_threads(rank);
  }

  /* Never freed: the program may ask for a count as long as it runs, and its
   * exit status is read once more after the teardown. */
  unsigned int *first =
      (unsigned int *)arts_malloc(((size_t)n + 1u) * sizeof(*first));
  uint64_t workers = 0;
  uint64_t threads = 0;
  for (unsigned int r = 0; r < n; r++) {
    first[r] = (unsigned int)workers;
    if (r == me && config->shared_pu_pool) {
      config->pu_offset = (unsigned int)threads;
    }
    workers += rank[r].workers;
    threads += rank[r].threads;
  }
  first[n] = (unsigned int)workers;
  arts_free(rank);
  if (threads > UINT_MAX) {
    ARTS_ERROR("the run's %u ranks have %llu threads together, more than an "
               "unsigned int counts",
               n, (unsigned long long)threads);
  }
  atomic_store_explicit(&arts_node_info.first_worker, first,
                        memory_order_release);

  /* Every rank of a run that shares its CPUs holds the same counts, so every
   * one comes to this verdict. */
  if (config->shared_pu_pool) {
    arts_rank_threads_check_sum(n, threads, cpus);
  }
  arts_node_info.edt_round_len =
      arts_rotation_round(first, n, &arts_node_info.edt_round);
}
