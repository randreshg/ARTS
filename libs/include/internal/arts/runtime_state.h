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
#ifndef ARTS_RUNTIME_STATE_H
#define ARTS_RUNTIME_STATE_H
#ifdef __cplusplus
extern "C" {
#endif
#include "arts/counter/counter.h"
#include "arts/defs.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_types.h"
#include "arts/system/topology.h"
#include "arts/utils/array_list.h"
#include "arts/utils/gated_mpsc.h"
#include "arts/utils/mpsc.h"
#include "arts/utils/stdatomic_compat.h"
#include "arts/utils/vector.h"
#ifdef ARTS_USE_CXL
#include "arts/cxl/arena.h"
#include <pthread.h>
#endif

/* The runnable EDTs that named one worker, in the order they became runnable,
 * linked by arts_edt_s.worker_link.  Any thread pushes: the one that makes the
 * EDT runnable.  That worker alone pops, so the EDTs are out of every thief's
 * reach.  The push's release of the link and the pop's acquire of it carry
 * what was written into the EDT before it was queued.  A pop that meets a push
 * not linked yet takes nothing; the worker pops again at its next scheduler
 * pass, which may come after a whole body. */
typedef struct {
  arts_mpsc_t q;
} ARTS_ALIGNED(64) arts_worker_queue_t;

struct arts_runtime_shared_s {
  bool (*scheduler)();
  struct arts_deque_s **deque;
  /* [worker] -> its queue; worker_thread_count of them, numbered as
   * arts_get_current_worker numbers a rank's workers. */
  arts_worker_queue_t *worker_queue;
  /* [thread_id], the workers first -> what that thread writes about itself for
   * EDT stealing (arts/edt_steal.h); NULL where the run moves no EDT between
   * ranks.  Written before any runtime thread exists. */
  struct arts_steal_row_s *steal_rows;
  /* [thread_id] -> the deliveries to EDTs of the fires that thread has in
   * progress (struct arts_event_dep_s nodes); empty outside a fire. */
  arts_gated_mpsc_t *offer;
  struct arts_deque_s **progress_deque;
  struct arts_deque_s **gpu_deque;
#ifdef ARTS_USE_CXL
  arts_cxl_arena_table_t *cxl_arenas;
  pthread_mutex_t cxl_arena_lock;
  unsigned int cxl_db_dev_count; /**< Number of CXL DB arenas (devices). */
  /* Arena index of the next round-robin allocation: only its own value. */
  _Atomic(unsigned int) cxl_db_rr_idx;
  unsigned int cxl_db_static_device; /**< Device index for static allocation. */
#endif
  /* This rank's route tables, arts_guid_table_count of them: built by
   * arts_route_table_node_init before any runtime thread exists (thread
   * creation publishes them) and, in a tree with the teardown, freed after its
   * stop.  A key's table is the pure function of its key that
   * arts_get_route_table computes. */
  struct arts_route_table_s **route_table;
  struct arts_route_table_s **gpu_route_table;
  /* local_spin[i] points at thread i's `alive`, stored by thread i before its
   * ready_to_push arrival; read only after node_ready is acquired (by the
   * teardown's stopper), which orders the store before the read and thread
   * i's own true before the stopper's false. */
  _Atomic(bool) **local_spin;
  /* [thread_id] -> that thread's stop slot, the one arts_thread_stop_slot
   * names on the thread. */
  struct arts_thread_stop_s *thread_stop;
  unsigned int worker_thread_count;
  unsigned int progress_thread_count;
  unsigned int total_thread_count;
  /* [rank] -> the workers on the ranks below it, and one more entry, the run's
   * workers: the same on every rank.  NULL until arts_rank_threads_init stores
   * it (release), once, and valid from then to the process's end.  A reader
   * acquires it: the program's exit status may ask on the thread that ends a
   * rank whose startup is still under way. */
  _Atomic(unsigned int *) first_worker;
  /* One round of the rotation edt_rr_route walks, edt_round_len ranks, each as
   * often as its share of the run's workers (arts_rotation_round).  Written
   * before any runtime thread exists; read-only afterwards. */
  uint16_t *edt_round;
  unsigned int edt_round_len;
  /* Barriers counted down from the thread count (arts_runtime_barrier):
   * each arrival's decrement releases what its thread wrote before it, and
   * the acquire load that reads zero takes every arrival's. */
  _Atomic(unsigned int) ready_to_push;
  _Atomic(unsigned int) ready_to_parallel_start;
  _Atomic(unsigned int) ready_to_inspect;
  /* End-to-end wall-clock marker (rank 0 only), independent of the counter
   * subsystem: the start stamp is taken when the main application EDT is
   * about to become runnable, and the end is the rank's shutdown point; their
   * difference is printed as "[E2E] <ns>" at the end when e2e_marker_enabled.
   * The flag is set from $ARTS_E2E_MARKER before any other thread exists, and
   * the start stamp is published by node_ready. */
  uint64_t e2e_start_stamp;
  int e2e_marker_enabled;
  /* Rank 0's arts_get_time_stamp() where it drew the run's id, the same on
   * every rank: the instant the run's capture epochs count from.  Written
   * before any runtime thread exists and published by node_ready. */
  uint64_t run_begin_ns;
  unsigned int gpu;
  unsigned int gpu_locality;
  unsigned int gpu_fit;
  unsigned int gpu_lc_sync;
  unsigned int gpu_max_edts;
  unsigned int gpu_p2p;
  unsigned int gpu_route_table_size;
  unsigned int gpu_route_table_entries;
  /* The level down to which the no-hint EDT placement spreads: a creation with
   * no placement preference takes the rotation while its creator's depth is
   * below it.  Written at node init, before any runtime thread exists;
   * read-only afterwards. */
  unsigned int nohint_edt_spread_depth;
  /* Whether ready EDTs may move between ranks: the key edt_steal, on more than
   * one rank.  Written at node init, before any runtime thread exists;
   * read-only afterwards. */
  bool edt_steal;
  uint64_t gpu_max_memory;
  bool free_db_after_gpu_run;
  bool run_gpu_gc_idle;
  bool run_gpu_gc_pre_edt;
  bool delete_zeros_gpu_gc;
  bool gpu_buff_on;
  uint64_t **keys;
  /* [thread_id] -> that thread's counters, stored before the thread's first
   * barrier arrival, which node_ready orders before the record's reads; the
   * capture thread starts after the last startup barrier, and a runtime
   * thread never exits, so every row stays alive. */
  arts_counter_t **live_counters;
  /* [thread_id * NUM_COUNTER_TYPES + counter] -> the readers' word of that
   * thread's counter (arts_counter_value): written by readers alone. */
  _Atomic(uint64_t) *counter_seen;
  arts_array_list_t ***capture_arrays; // [thread_id][counter_index] - capture
                                       // history (PERIODIC)
  uint64_t counter_capture_interval;
  /* The fires in progress that offered deliveries (one inside a delivery
   * counts again): relaxed, only its own value, a hint for whether an idle
   * worker need look.  Every such fire writes it, so it has a cache line of
   * its own, off the members every thread reads at every turn. */
  _Atomic(unsigned int) fanout_active ARTS_ALIGNED(64);
  /* Rotation over the ranks for an EDT created with no placement preference
   * (NULL hint or ARTS_HINT_ANY_RANK) while its creator's depth is below
   * nohint_edt_spread_depth, on a run of several ranks: modulo edt_round_len,
   * the entry of edt_round that places the next one.  Moved by those creations
   * alone.  Only its own value: it wraps at 2^32, which may fall inside a
   * round.  Every such creation writes it, so it too has a line of its own. */
  _Atomic(unsigned int) edt_rr_route ARTS_ALIGNED(64);
  /* The next home, modulo the ranks, for arts_db_create with a NULL hint (no
   * node preference), where the build spreads those over the ranks. */
  _Atomic(unsigned int) db_rr_route ARTS_ALIGNED(64);
} ARTS_ALIGNED(64);

struct arts_runtime_private_s {
  struct arts_deque_s *my_deque;
  /* A worker's own queue; NULL on a progress thread, which runs no EDT. */
  arts_worker_queue_t *my_worker_queue;
  arts_gated_mpsc_t *my_offer;
  struct arts_deque_s *my_gpu_deque;
  /* This thread's row in arts_node_info.steal_rows; NULL where there are
   * none. */
  struct arts_steal_row_s *steal_row;
  unsigned int pu_id;
  unsigned int thread_id;
  unsigned int group_pos;
  unsigned int numa_domain_id;
  /* Cleared (release) by a stopper on another thread; the thread's loops
   * read it with acquire, so a stopped thread sees what preceded the stop.
   * The owner's own store is relaxed: only it reads it, and its ready_to_push
   * arrival, which node_ready carries to the stopper, orders it before any
   * stop. */
  _Atomic(bool) alive;
  enum arts_thread_role role;
  /* This thread's pseudo-random stream: a private counter, and a key that
     makes the stream itself different from every other thread's rather than
     the same sequence started at a different point. */
  uint64_t rng_counter;
  uint64_t rng_key;
};

extern struct arts_runtime_shared_s arts_node_info;
extern ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

/* A runtime thread's stop slot.  Its owner stores a stopped value (release)
 * once it has left its loop for good, after every access it makes to shared
 * runtime state, and never stores again; a stopper acquires it, so a stopped
 * thread's last accesses happen before what the stopper does next.  RUNNING
 * is the zero the node init stores. */
enum {
  ARTS_THREAD_RUNNING = 0,
  ARTS_THREAD_STOPPED,
  /* Stopped where shared state may be half-way through an update. */
  ARTS_THREAD_STOPPED_UNSAFE
};
struct arts_thread_stop_s {
  _Atomic(unsigned int) state;
  /* Written by a thread that entered the rank's end after another thread took
   * it, before its stopped release: the EDT it was running and its
   * created-DB list, both left as they were. */
  struct arts_edt_s *caller_edt;
  const arts_vector_t *caller_dbs;
} ARTS_ALIGNED(64);
/* This thread's slot in arts_node_info.thread_stop; NULL on a thread the
 * runtime did not create. */
extern ARTS_THREAD_LOCAL_IE struct arts_thread_stop_s *arts_thread_stop_slot;

#ifdef __cplusplus
}
#endif

/* Back-compat: the runtime function prototypes (and the scheduler_t typedef /
 * arts_scheduler_loop extern) used to live here.  They now live in
 * arts/runtime.h.  Include it at the end so every existing runtime_state.h
 * includer still transitively sees them without source churn.  This header must
 * be included AFTER the struct layouts above so the include direction stays
 * one-way (runtime_state.h -> runtime.h); runtime.h itself only
 * forward-declares the struct types it references, never including this header
 * back. */
#include "arts/runtime.h"

#endif
