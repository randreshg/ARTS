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
#include "arts/db_sync.h" /* ARTS_DB_SYNC_UNANNOUNCED */
#include "arts/system/print.h"

ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;

arts_guid_t arts_current_group(void) {
  return arts_current_edt ? arts_current_edt->group : NULL_GUID;
}

void arts_set_thread_local_edt_info(struct arts_edt_s *edt) {
  /* The created list must already be EMPTY here: the epilogue
   * (arts_release_created_dbs) drains it after every EDT.  There is
   * deliberately no clear: clearing would silently DROP any hold a broken run
   * path failed to release, and the entries would otherwise be released
   * against the next EDT's epilogue — a stranger's task.  An entry surviving
   * to this point is that bug, made loud. */
#ifndef NDEBUG
  if (arts_vector_count(arts_get_created_db_list()) != 0) {
    ARTS_ERROR("the created list carries %lu entries into a new EDT — a hold "
               "leaked across tasks",
               (unsigned long)arts_vector_count(arts_get_created_db_list()));
  }
#endif
  arts_current_edt = edt;
#ifdef ARTS_DB_SYNC_MARKS
  /* A moved EDT's queue was opened by the thread that took the EDT in. */
  if (edt->q != NULL) {
    arts_db_sync_unannounced |= ARTS_DB_SYNC_UNANNOUNCED;
  }
#endif
}

void arts_cleanup_edt_tls() { arts_created_cleanup(); }
