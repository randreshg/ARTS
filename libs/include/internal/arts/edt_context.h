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
#ifndef ARTS_EDT_CONTEXT_H
#define ARTS_EDT_CONTEXT_H
#ifdef __cplusplus
extern "C" {
#endif

#include "arts.h"               /* ARTS_EVENT_LATCH_DECR_SLOT */
#include "arts/defs.h"          /* ARTS_THREAD_LOCAL */
#include "arts/event.h"         /* arts_event_satisfy_slot_on, _queued */
#include "arts/runtime_types.h" /* arts_guid_t, struct arts_edt_s */
#include "arts/utils/vector.h"  /* arts_vector_t (created-DB list) */

/*
 * Per-worker EDT-execution context.
 *
 * Each worker thread maintains, while it runs an EDT, a small set of
 * thread-local pieces of state: which EDT is currently running and the list
 * of DBs the running EDT has created.  An EDT runs to completion on its
 * worker with no other EDT running inside it, so the worker holds one such
 * set at a time.
 *
 * The running-EDT pointer has external linkage so foreign TUs that consult
 * the current EDT directly (memory/coherence, event satisfy fast-path,
 * system info) can read it without a route-table lookup.
 */
extern ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;

/* The queue of the EDT this thread runs (arts/edt_queue.h): NULL when it runs
 * none or its EDT never cut.  The producer's own plain read of a field only it
 * writes. */
static inline struct arts_edt_queue_s *arts_current_edt_queue(void) {
  struct arts_edt_s *self = arts_current_edt;
  return self != NULL ? self->q : NULL;
}

/* Run-start / run-end context management (called from the EDT run path). */
void arts_set_thread_local_edt_info(struct arts_edt_s *edt);
/* `decr_group`: emit the EDT's own group DECR here; false when the
 * caller emits it later, after the EDT's GUID is retired.  Inline by
 * definition, since every EDT's end runs it. */
static ARTS_ALWAYS_INLINE void
arts_unset_thread_local_edt_info(bool decr_group) {
  /* group tracking: emit DECR on completion of the current EDT.
   * - Joined/inherited group: balances the INCR emitted at create time.
   * - Cross-node proxy group: counter==0 fires the latch, propagating
   *   DECR to the parent's group via the dep registered at allocation.
   * The DECR is a synchronizing operation of the EDT, its last: at the call
   * when its queue admits it, else at its turn after every earlier one.  It
   * runs through the EDT's group reference (by GUID when it holds none),
   * borrowed under the EDT's runnable-phase reference, which the run path or
   * the queue keeps until the DECR has run; the EDT's free releases it.  A
   * DECR that fires the group, and the auto-destroy retire that follows, run
   * on an event the reference keeps.  `arts_current_edt` is still valid here
   * (cleared below). */
  struct arts_edt_s *self = arts_current_edt;
  if (decr_group && self && self->group != NULL_GUID) {
    if (self->q != NULL) {
      arts_event_satisfy_slot_queued(self->q, self->group_ref, self->group,
                                     NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    } else {
      arts_event_satisfy_slot_on(self->group_ref, self->group, NULL_GUID,
                                 ARTS_EVENT_LATCH_DECR_SLOT);
    }
  }
  arts_current_edt = NULL;
}
void arts_cleanup_edt_tls(void);

/* Created-DB tracking on the current worker (auto-acquire / release path).
 * Each entry is one creator hold: the descriptor handle of a block this
 * worker created (one strong ref), through which the creator's release goes.
 * A creator's operations on its own block name the descriptor it made,
 * because the route slot may hold another generation of the GUID until that
 * descriptor installs.  After arts_db_downgrade_release the hold is a read
 * hold: `read_only` is set and `read` is the buffer reference that keeps the
 * creator's bytes (NULL for a block with no bytes); both are written and read
 * only by the running EDT's thread. */
struct arts_created_db_s {
  arts_shared_ptr_t db;
  arts_shared_ptr_t read;
  bool read_only;
};

void arts_track_created_db(arts_shared_ptr_t h);
arts_vector_t *arts_get_created_db_list(void);

/* arts_current_group is declared once in the public header (arts.h);
 * callers include that.  Not re-declared here (redundant declaration). */

#ifdef __cplusplus
}
#endif

#endif
