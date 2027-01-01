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
#include "arts/runtime_state.h"
#include "arts/utils/malloc.h"

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arts/counter/Preamble.h"
#include "arts/counter/counter.h"
#include "arts/db.h"
#include "arts/defs.h"
#include "arts/edt.h"
#include "arts/edt_context.h" /* arts_set/unset_thread_local_edt_info */
#include "arts/edt_queue.h"   /* the end's operations and END claim */
#include "arts/edt_steal.h"
#include "arts/event.h" /* arts_event_fanout_deliver */
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/idle_cause.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/system/topology.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/transport/socket.h"
#include "arts/utils/array_list.h"
#include "arts/utils/deque.h"
#include "arts/utils/random.h"

#ifdef ARTS_USE_GPU
#include "arts/gpu/gpu_internal.h"
#include "arts/gpu/gpu_stream.h"
#endif

ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#ifdef ARTS_USE_GPU
scheduler_t arts_scheduler_loop[] = {
    (scheduler_t)arts_default_scheduler_loop,
    (scheduler_t)arts_network_before_steal_scheduler_loop,
    (scheduler_t)arts_network_first_scheduler_loop,
    (scheduler_t)arts_gpu_scheduler_loop,
    (scheduler_t)arts_gpu_scheduler_backoff_loop,
    (scheduler_t)arts_gpu_scheduler_demand_loop};
#else
scheduler_t arts_scheduler_loop[] = {
    (scheduler_t)arts_default_scheduler_loop,
    (scheduler_t)arts_network_before_steal_scheduler_loop,
    (scheduler_t)arts_network_first_scheduler_loop};
#endif
const unsigned int arts_scheduler_loop_count =
    sizeof(arts_scheduler_loop) / sizeof(arts_scheduler_loop[0]);

/* A runnable EDT to the queue of the worker it named.  Out of line, so that
 * one that named none carries only the test. */
static ARTS_ATTRIBUTE(__noinline__) void sched_queue_named(
    struct arts_edt_s *edt) {
  const unsigned int worker = edt->worker - 1u;
  assert(worker < arts_node_info.worker_thread_count);
  ARTS_INFO("EDT[Guid:%lu] pushed to worker %u's queue", edt->guid, worker);
  arts_net_held_edt_runnable();
  arts_mpsc_push(&arts_node_info.worker_queue[worker].q, &edt->worker_link);
}

/* The same onto this thread's deque where ranks give EDTs to each other: out of
 * line, so that the push of a run that does not stays small enough to be in
 * line for every EDT. */
static ARTS_ATTRIBUTE(__noinline__) void sched_push_noted(
    struct arts_deque_s *q, struct arts_edt_s *edt) {
  /* After the push the EDT may have run. */
  const uint8_t move = edt->move;
  const uint32_t id = edt->id;
  if (ARTS_UNLIKELY((move & ARTS_EDT_MOVE_GIVEN) != 0u)) {
    arts_steal_ready(edt);
  }
  arts_deque_push_front_noted(q, edt, arts_steal_note(edt));
  arts_steal_queued(move, 0u, id);
}

/* Queue a fully DB-acquired EDT where a worker takes it: on the queue of the
 * worker it named, else on the calling thread's own work-stealing deque.
 * Reached when the acquire phase ends: every acquisition resolved at this
 * rank, or none was needed — either synchronously (initial
 * arts_handle_ready_edt on a worker) or asynchronously (a coherence wake / OoO
 * drain resumes the walk on the progress thread that dispatches the waking
 * message).  A deque has one owner, the only thread that pushes onto it, so an
 * EDT that named no worker is brought here only by a thread that owns a deque:
 * every thread that dispatches a message owns one.  A worker's queue takes a
 * push from any thread. */
void arts_schedule_ready_edt(struct arts_edt_s *edt) {
  /* A given EDT brought what it holds and was counted where it acquired it. */
  INCREMENT_NUM_EDT_ACQUIRE_BY((edt->move & ARTS_EDT_MOVE_GIVEN) == 0u ? 1u
                                                                       : 0u);
  arts_steal_gift_queued(edt);
#if ARTS_IDLE_CAUSED
  edt->idle_cause = arts_idle_cause;
#endif
#ifdef ARTS_USE_GPU
  if (arts_node_info.gpu && !arts_thread_info.my_gpu_deque &&
      edt->edt_type == ARTS_EDT_GPU) {
    /* CUDA callback thread, GPU EDT: deferred via new_edts. */
    arts_store_new_edts(edt);
  } else if (edt->edt_type == ARTS_EDT_GPU) {
    struct arts_deque_s *q = arts_thread_info.my_gpu_deque;
    assert(q != NULL && "only the owner of a GPU deque pushes onto it");
    ARTS_INFO("EDT[Guid:%lu] pushed to GPU deque", edt->guid);
    const uint8_t move = edt->move;
    const uint32_t worker = edt->worker;
    arts_deque_push_front(q, edt, 0);
    arts_steal_queued(move, worker, 0u);
  } else
#else
  /* Only a GPU build has a creation that makes one of the GPU type. */
  assert(edt->edt_type == ARTS_EDT_CPU);
#endif
      if (ARTS_UNLIKELY(edt->worker != 0u)) {
    const uint8_t move = edt->move;
    const uint32_t worker = edt->worker;
    const uint32_t id = edt->id;
    sched_queue_named(edt);
    arts_steal_queued(move, worker, id);
  } else {
    struct arts_deque_s *q = arts_thread_info.my_deque;
    assert(q != NULL && "only the owner of a deque pushes onto it");
    ARTS_INFO("EDT[Guid:%lu] pushed to worker deque", edt->guid);
    arts_net_held_edt_runnable();
    if (ARTS_LIKELY(arts_thread_info.steal_row == NULL)) {
      arts_deque_push_front(q, edt, 0);
    } else {
      sched_push_noted(q, edt);
    }
  }
}

#if ENABLE_TIME_EDT_READY
/* A ready walk can run beneath another's on one thread, for an EDT the outer
 * one's acquisitions made ready: the outermost walk times both. */
static ARTS_THREAD_LOCAL bool tl_ready_timed;
#endif

#if ENABLE_TIME_WORKER_IDLE || ARTS_IDLE_CAUSED
/* Whether this worker's idle time is running: from a pass of its scheduler
 * that found nothing until it next has an EDT to run or a delivery to
 * make. */
static ARTS_THREAD_LOCAL bool tl_idle;

#if ENABLE_TIME_WORKER_IDLE
/* The timer of the span: the worker's own row. */
#define IDLE_TIMER (&arts_thread_local_counters[TIME_WORKER_IDLE])
#else
/* No row is captured to time the span on, so it is timed here. */
static ARTS_THREAD_LOCAL arts_counter_t tl_idle_timer;
#define IDLE_TIMER (&tl_idle_timer)
#endif

void arts_sched_idle_begin(void) {
  if (!tl_idle) {
    tl_idle = true;
    arts_counter_timer_start(IDLE_TIMER);
  }
}

#if ARTS_IDLE_CAUSED
/* What the timer's stop just added is the span: a part takes that value, and
 * no clock of its own. */
static void idle_split(uint64_t span, uint8_t cause) {
  (void)span;
  switch (cause) {
  case ARTS_IDLE_SIGNAL_LOCAL:
    INCREMENT_TIME_WORKER_IDLE_SIGNAL_LOCAL_BY(span);
    break;
  case ARTS_IDLE_SIGNAL_REMOTE:
    INCREMENT_TIME_WORKER_IDLE_SIGNAL_REMOTE_BY(span);
    break;
  case ARTS_IDLE_ACQUIRE_LOCAL:
    INCREMENT_TIME_WORKER_IDLE_ACQUIRE_LOCAL_BY(span);
    break;
  case ARTS_IDLE_ACQUIRE_REMOTE:
    INCREMENT_TIME_WORKER_IDLE_ACQUIRE_REMOTE_BY(span);
    break;
  default:
    break;
  }
}
#endif

void arts_sched_idle_end(uint8_t cause) {
  if (tl_idle) {
    tl_idle = false;
#if ARTS_IDLE_CAUSED
    const uint64_t before =
        atomic_load_explicit(&IDLE_TIMER->count, memory_order_relaxed);
    arts_counter_timer_end(IDLE_TIMER);
    idle_split(atomic_load_explicit(&IDLE_TIMER->count, memory_order_relaxed) -
                   before,
               cause);
#else
    (void)cause;
    arts_counter_timer_end(IDLE_TIMER);
#endif
  }
}
#endif

/*
 * arts_handle_ready_edt — Transition an EDT from "all deps signaled" to DB
 * acquisition.  Called when depc_needed reaches 0 (the satisfy phase
 * completes), or by the create body of an EDT whose creation left no
 * dependence open.  Enters arts_db_acquire_all, which seeds the cursor
 * (rw_cursor = 0), sets the readiness counter acquire_remaining to its bias
 * plus the acquisitions, fires all non-serialized (RO) deps at once
 * and walks the serialized (RW) deps by GUID-ordered cursor.  The EDT is
 * scheduled (via arts_schedule_ready_edt) when acquire_remaining reaches 0 —
 * i.e. when every DB dep's data has resolved at this rank — or at once when it
 * acquires nothing.
 */
void arts_handle_ready_edt(struct arts_edt_s *edt) {
  ARTS_INFO("EDT[Guid:%lu] ready — entering sequential DB acquire (depc=%u)",
            edt->guid, edt->depc);
#if ENABLE_TIME_EDT_READY
  const bool timed = !tl_ready_timed;
  if (timed) {
    tl_ready_timed = true;
    TIME_EDT_READY_START();
  }
#endif
  /* Take the runnable-phase ref: from here the EDT travels by raw pointer
   * through DB acquire (including asynchronous coherence park/resume on other
   * threads), the work-stealing deque, and execution — none of which can
   * recover a control block to ref-count.  Copying the install-time self alias
   * pins the EDT cb alive across that whole span, so a concurrent destroy
   * (which only CAS-detaches the route slot, dropping the install ref) cannot
   * free an EDT that is still queued or running.  Released exactly once: at run
   * completion (arts_run_edt / the GPU completion path), or where the EDT
   * leaves this rank unrun (arts_edt_give_up).  Route-independent:
   * the copy succeeds even if destroy already detached the slot, because the
   * caller still holds a ref (the OoO dispatch pin, or the creating thread).
   * arts_shared_copy(NULL) is a safe no-op for any unarmed path. */
  arts_shared_copy(edt->self_cb);
  arts_db_acquire_all(edt);
#if ENABLE_TIME_EDT_READY
  if (timed) {
    TIME_EDT_READY_STOP();
    tl_ready_timed = false;
  }
#endif
}

/* The EDT's own retire at its turn, under the runnable-phase reference: the
 * run path's until its END claim, the queue's from then until FINAL.  Run by
 * the producer itself, holding the baton before its END claim, it is under
 * the run path's. */
static void edt_retire_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct arts_edt_s *edt;
  memcpy(&edt, args, sizeof(edt));
  arts_edt_delete(edt);
}

/* The retire of an EDT that has a queue: at the call when the queue admits
 * it, else at its turn.  Out of line, so that an EDT that never cut carries
 * none of it. */
static ARTS_ATTRIBUTE(__noinline__) void edt_retire_queued(
    struct arts_edt_s *edt) {
  if (arts_edt_queue_at_call(edt->q, ARTS_EDT_QUEUE_OWN_RETIRE, edt->guid)) {
    arts_edt_delete(edt);
  } else {
    arts_edt_queue_append(edt->q, edt->guid, edt_retire_run, &edt, sizeof(edt));
  }
}

void arts_run_edt(struct arts_edt_s *edt) {
  /* Before the body's arguments are loaded: what makes a call here has nothing
   * to keep across it but the EDT. */
#if ARTS_IDLE_CAUSED
  arts_sched_idle_end(edt->idle_cause);
#else
  arts_sched_idle_end(ARTS_IDLE_NONE);
#endif
  arts_steal_busy(edt);
  arts_steal_gift_begun(edt);

  uint32_t depc = edt->depc;
  arts_edt_dep_t *depv =
      (arts_edt_dep_t *)(((uint64_t *)(edt + 1)) + edt->paramc);

  arts_edt_t func = edt->func_ptr;
  uint32_t paramc = edt->paramc;
  const uint64_t *paramv = (uint64_t *)(edt + 1);

  ARTS_INFO("Running EDT[Guid:%lu, Deps: %u, Params: %u, DepvPtr: %p]",
            edt->guid, depc, paramc, depv);
  arts_prep_dbs(edt, false);

  arts_set_thread_local_edt_info(edt);

  TIME_EDT_EXEC_START();
#if ARTS_LOG_LEVEL >= 2
  struct timespec start_time;
  struct timespec end_time;
  (void)clock_gettime(CLOCK_MONOTONIC, &start_time);
#endif
  func(paramc, paramv, depc, depv);
  arts_net_held_edt_returned();
#if ARTS_LOG_LEVEL >= 2
  (void)clock_gettime(CLOCK_MONOTONIC, &end_time);
#endif
  TIME_EDT_EXEC_STOP();

  INCREMENT_NUM_EDT_FINISH_BY(1);

  /* The end is the EDT's last operations, issued in this order: the releases
   * (each a data operation on its block), the retire, the completion satisfy
   * and the group DECR (each after every earlier operation of the EDT).
   *
   * Release DBs before signaling completion.  No message order between a
   * release and the completion signal is relied on: each arm's release
   * completes only once a later acquirer is bound to see the writes — an arm
   * that publishes at release waits for the home's acknowledgement (under
   * INV, sent once the home's round ended), and INV under OWNER waits for its
   * own rank's round, if it ran one; where the bytes stay here (OWNER, a
   * retained right) the home sends that acquirer here; under exclusion the
   * home grants nobody else until it has paired the release with its payload;
   * and where the payload rests in CXL memory the release is sent only after
   * the bytes are back in the store. */
  arts_release_dbs(edt, false);
  arts_release_created_dbs();

  /* Retire the GUID before any completion signal leaves: whoever observes the
   * completion (completion event, group) may create the GUID's next
   * generation and satisfy it at once, and those messages must find this
   * generation gone rather than run against it.  The runnable-phase ref taken
   * in arts_handle_ready_edt keeps the EDT alive past the detach, and its
   * last drop, here or at the queue's FINAL put-down, runs the deleter. */
  arts_shared_ptr_t sref = edt->self_cb;
  if (edt->q != NULL) {
    edt_retire_queued(edt);
  } else {
    arts_edt_delete(edt);
  }

  /* Completion event: satisfied only now, after every release above, so a
   * consumer it wakes cannot acquire one of this EDT's data blocks before
   * the writes are published (a satisfy sent from the EDT body would
   * precede the version bump and a remote reader could be served its stale
   * cached copy).  The payload is whatever the body registered via
   * arts_edt_set_result (NULL_GUID if it registered none). */
  if (edt->completion_event != NULL_GUID) {
    arts_event_satisfy_slot(edt->completion_event, edt->result,
                            ARTS_EVENT_LATCH_DECR_SLOT);
  }

  arts_unset_thread_local_edt_info(true);
  arts_steal_body_ended(edt);

#if ARTS_LOG_LEVEL >= 2
  ARTS_INFO("EDT[Guid:%lu] finished (exec_ns=%lu)", edt->guid,
            (unsigned long)(((end_time.tv_sec - start_time.tv_sec) *
                             1000000000ULL) +
                            (end_time.tv_nsec - start_time.tv_nsec)));
#endif
  /* An EDT that never cut drops its runnable-phase reference here; otherwise
   * the END claim hands it to the queue, and this frame touches the EDT no
   * more. */
  if (edt->q == NULL || arts_edt_queue_end(edt->q)) {
    arts_shared_release(&sref);
  }
}

/* The oldest EDT that named the calling worker, or NULL.  A worker takes these
 * before anything else: only it can run them, while its deque is open to every
 * thief.  So a steady stream of them holds the deque's EDTs back only while no
 * other worker is free to steal: on a rank of one worker, or where every worker
 * has such a stream.  First is of what the worker finds queued: a push
 * between its two steps hides its own EDT, those behind it and the one just
 * ahead, queued whole before, from a pass made at that moment. */
static inline struct arts_edt_s *sched_take_named(void) {
  arts_lf_link_t *n = arts_mpsc_pop(&arts_thread_info.my_worker_queue->q);
  if (ARTS_UNLIKELY(n != NULL)) {
    return (struct arts_edt_s *)((char *)n -
                                 offsetof(struct arts_edt_s, worker_link));
  }
  return NULL;
}

/* The calling worker's next EDT of its own: one that named it, else the newest
 * of its deque. */
static inline struct arts_edt_s *sched_take_own(void) {
  struct arts_edt_s *edt = sched_take_named();
  if (edt == NULL) {
    edt = (struct arts_edt_s *)arts_deque_pop_front(arts_thread_info.my_deque);
  }
  return edt;
}

inline struct arts_edt_s *arts_runtime_steal_from_network() {
  struct arts_edt_s *edt = NULL;
  if (arts_global_rank_count > 1) {
    unsigned int index = arts_thread_info.thread_id;
    for (unsigned int i = 0; i < arts_node_info.progress_thread_count; i++) {
      index = (index + 1) % arts_node_info.progress_thread_count;
      if ((edt = (struct arts_edt_s *)arts_deque_pop_back(
               arts_node_info.progress_deque[index])) != NULL) {
        INCREMENT_NUM_STEAL_SUCCESS_BY(1);
        break;
      }
    }
  }
  return edt;
}

/* One delivery of another thread's fire in progress, performed here.  Whether
 * one was performed. */
static bool sched_help_fanout(void) {
  if (atomic_load_explicit(&arts_node_info.fanout_active,
                           memory_order_relaxed) == 0u) {
    return false;
  }
  const unsigned int me = arts_thread_info.thread_id;
  const unsigned int tc = arts_node_info.total_thread_count;
  const unsigned int start = (unsigned int)arts_thread_safe_random() % tc;
  for (unsigned int k = 0; k < tc; k++) {
    const unsigned int v = (start + k) % tc;
    if (v == me) {
      continue;
    }
    arts_lf_link_t *n = arts_gated_mpsc_take(&arts_node_info.offer[v]);
    if (n != NULL) {
      /* A worker's fires are its own acts; a progress thread's come from what
       * it dispatches.  The threads' ids begin with the workers'. */
      const uint8_t fired = v < arts_node_info.worker_thread_count
                                ? ARTS_IDLE_SIGNAL_LOCAL
                                : ARTS_IDLE_SIGNAL_REMOTE;
      arts_sched_idle_end(fired);
      arts_steal_busy_no_body();
      INCREMENT_NUM_EDT_FANOUT_HELPED_BY(1);
      const uint8_t cause = arts_idle_cause_enter(fired);
      arts_event_fanout_deliver(n);
      arts_idle_cause_leave(cause);
      return true;
    }
  }
  return false;
}

/* An EDT from another thread's deque; failing that, a delivery of a fire in
 * progress made here, and then the EDT that delivery left this worker to run,
 * if it left one. */
inline struct arts_edt_s *arts_runtime_steal_from_worker() {
  struct arts_edt_s *edt = NULL;
  if (arts_node_info.total_thread_count > 1) {
    long unsigned int steal_loc;
    do {
      /* Through the shared helper, not a raw jrand48: its result is signed, and
       * widening a negative draw into an unsigned victim index skews which
       * deque gets robbed. */
      steal_loc =
          arts_thread_safe_random() % arts_node_info.total_thread_count;
    } while (steal_loc == arts_thread_info.thread_id);
    edt = (struct arts_edt_s *)arts_deque_pop_back(
        arts_node_info.deque[steal_loc]);
    if (edt) {
      INCREMENT_NUM_STEAL_SUCCESS_BY(1);
    } else if (sched_help_fanout()) {
      edt = sched_take_own();
    }
  }
  return edt;
}

bool arts_network_first_scheduler_loop() {
  struct arts_edt_s *edt_found;
  if (!(edt_found = sched_take_named())) {
    if (!(edt_found = arts_runtime_steal_from_network())) {
      if (!(edt_found = (struct arts_edt_s *)arts_deque_pop_front(
                arts_thread_info.my_deque))) {
        edt_found = arts_runtime_steal_from_worker();
      }
    }
  }
  if (edt_found) {
    arts_run_edt(edt_found);
    return true;
  }
  return false;
}

bool arts_network_before_steal_scheduler_loop() {
  struct arts_edt_s *edt_found;
  if (!(edt_found = sched_take_own())) {
    if (!(edt_found = arts_runtime_steal_from_network())) {
      edt_found = arts_runtime_steal_from_worker();
    }
  }

  if (edt_found) {
    arts_run_edt(edt_found);
    return true;
  }
  return false;
}

bool arts_default_scheduler_loop() {
  struct arts_edt_s *edt_found = NULL;
  if (!(edt_found = sched_take_own())) {
    if (!edt_found) {
      if (!(edt_found = arts_runtime_steal_from_worker())) {
        edt_found = arts_runtime_steal_from_network();
      }
    }
  }

  if (edt_found) {
    arts_run_edt(edt_found);
    return true;
  }
  arts_runtime_idle_pause();
  return false;
}
