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
#include "arts/edt_context.h"

#include "arts.h"
#include "arts/event.h" /* arts_event_satisfy_slot_on, _queued */
#include "arts/system/print.h"
#include "arts/utils/shared.h"
#include "arts/utils/vector.h"

ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;
static ARTS_THREAD_LOCAL_IE arts_vector_t created_db_list = {0};

arts_guid_t arts_current_group(void) {
  return arts_current_edt ? arts_current_edt->group : NULL_GUID;
}

void arts_track_created_db(arts_shared_ptr_t h) {
  if (created_db_list.element_size == 0) {
    arts_vector_init(&created_db_list, sizeof(struct arts_created_db_s), 8);
  }
  struct arts_created_db_s entry = {.db = h, .read = NULL, .read_only = false};
  arts_vector_push(&created_db_list, &entry);
}

/* Frees a created-DB list's storage, dropping the refs of every entry still
 * in it.  Only a list whose holds were already released, or abandoned with
 * their task, reaches here with entries. */
static void created_db_list_free(arts_vector_t *list) {
  uint64_t n = arts_vector_count(list);
  for (uint64_t i = 0; i < n; i++) {
    struct arts_created_db_s *entry =
        (struct arts_created_db_s *)arts_vector_at(list, i);
    arts_shared_release(&entry->read);
    arts_shared_release(&entry->db);
  }
  arts_vector_free(list);
}

arts_vector_t *arts_get_created_db_list(void) { return &created_db_list; }

void arts_set_thread_local_edt_info(struct arts_edt_s *edt) {
  /* The created-DB list must already be EMPTY here: the epilogue
   * (arts_release_created_dbs) drains it after every EDT.  There is
   * deliberately no clear: clearing would silently DROP any hold a broken run
   * path failed to release, and the entries would otherwise be released
   * against the next EDT's epilogue — a stranger's task.  An entry surviving
   * to this point is that bug, made loud. */
#ifndef NDEBUG
  if (arts_vector_count(&created_db_list) != 0) {
    ARTS_ERROR("created_db_list carries %lu entries into a new EDT — a hold "
               "leaked across tasks",
               (unsigned long)arts_vector_count(&created_db_list));
  }
#endif
  arts_current_edt = edt;
}

void arts_cleanup_edt_tls() { created_db_list_free(&created_db_list); }

void arts_unset_thread_local_edt_info(bool decr_group) {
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
