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
#ifndef ARTS_RUNTIME_H
#define ARTS_RUNTIME_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

#include "arts.h"
#include "arts/counter/Preamble.h"
#include "arts/idle_cause.h"

/* Forward declarations of the types referenced (by pointer) in the runtime
 * function signatures below.  The concrete struct layouts live in
 * arts/runtime_state.h; the runtime prototypes only ever take/return pointers
 * to these, so forward declarations suffice and avoid a circular include
 * (arts/runtime_state.h includes this header for back-compat). */
struct arts_config_s;
struct thread_mask_s;
struct arts_edt_s;

void arts_runtime_node_init(struct arts_config_s *config);
/* A runtime thread's end once it has left its loop: it frees what only it
 * reaches, stores STOPPED into its stop slot (release) and never runs
 * again.  Every access it makes to shared runtime state precedes its stop
 * store. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_runtime_thread_park(void);
#ifdef ARTS_DEBUG_TEARDOWN
/* The orderly teardown after the rank's counter record, on the thread that
 * owns the rank's end: when that thread took it at a safe point, the node
 * became ready and every other runtime thread stops within two seconds, safe,
 * it deletes the deques, runs the quiescence walk (the EDTs that called the
 * end and the blocks they hold exempt), closes the endpoint and only then
 * frees; otherwise it prints why it skipped and frees nothing.  node_ready is
 * the readiness the owner's marker and post were decided by, so one end
 * decides it once. */
void arts_runtime_teardown_oracle(bool node_ready);
#endif
void arts_handle_ready_edt(struct arts_edt_s *edt);
void arts_run_edt(struct arts_edt_s *edt);
/* A worker's idle time: begun by the worker whose scheduler pass found
 * nothing, ended by it when it has an EDT to run or a delivery to make, with
 * what that EDT or delivery waited for last (arts/idle_cause.h).  Each is
 * idempotent on its thread. */
#if ENABLE_TIME_WORKER_IDLE || ARTS_IDLE_CAUSED
void arts_sched_idle_begin(void);
void arts_sched_idle_end(uint8_t cause);
#else
static inline void arts_sched_idle_begin(void) {}
static inline void arts_sched_idle_end(uint8_t cause) { (void)cause; }
#endif
/* Queue a fully DB-acquired EDT: on the queue of the worker it named, from any
 * thread; else on the calling thread's own work-stealing deque, which the
 * caller must own.  Reached when the acquire phase ends: every acquisition
 * resolved at this rank, or none was needed.  The one place an EDT is handed
 * to the workers: the cause the thread acts under becomes the EDT's here,
 * before any queue can publish it. */
void arts_schedule_ready_edt(struct arts_edt_s *edt);
void arts_thread_zero_node_start(int argc, char **argv, arts_edt_t entry);
void arts_runtime_private_init(struct thread_mask_s *thread,
                               struct arts_config_s *config);
int arts_runtime_loop();
bool arts_default_scheduler_loop();

struct arts_edt_s *arts_runtime_steal_from_worker();
struct arts_edt_s *arts_runtime_steal_from_network();

bool arts_network_first_scheduler_loop();
bool arts_network_before_steal_scheduler_loop();
bool arts_gpu_scheduler_backoff_loop();
bool arts_gpu_scheduler_demand_loop();

/* Scheduler-loop dispatch table, indexed by the `scheduler` config key:
 * default, network_before_steal and network_first at 0..2 in every build, and
 * a GPU build's three loops appended at 3..5.  Defined alongside the loop
 * bodies, with its entry count; config load refuses an index at or past that
 * count. */
typedef bool (*scheduler_t)(void);
extern scheduler_t arts_scheduler_loop[];
extern const unsigned int arts_scheduler_loop_count;

#ifdef __cplusplus
}
#endif

#endif
