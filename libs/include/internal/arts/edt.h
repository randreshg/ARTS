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
#ifndef ARTS_EDT_H
#define ARTS_EDT_H
#ifdef __cplusplus
extern "C" {
#endif

#include "arts/runtime_types.h"

struct arts_msg_object_blob_packet_s;

bool arts_edt_create_core(struct arts_edt_s *edt, arts_guid_kind_t guid_kind,
                          arts_guid_t *guid, unsigned int rank,
                          size_t edt_space, arts_edt_t func_ptr,
                          uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, const arts_edt_dep_t *depv,
                          const arts_edt_hint_t *hint);
void arts_edt_delete(struct arts_edt_s *edt);
#ifdef ARTS_DEBUG_TEARDOWN
/* Whether `h` holds an EDT every dependence of which was satisfied, so that
 * it was admitted to acquire and run.  An installed one that is still found
 * once every other runtime thread has stopped never finished: the shutdown
 * abandoned it, with whatever it acquired. */
bool arts_edt_admitted(arts_shared_ptr_t h);
#endif

/* arts_edt_satisfy_slot is the OCR-standard API — declared once in the public
 * header (arts.h); internal TUs that call it include that.  Not re-declared
 * here to avoid a redundant declaration.  It is an operation of the EDT the
 * calling thread runs, and asks that EDT's queue whether it runs at the call.
 * arts_edt_satisfy_slot_deliver is the same satisfy issued on behalf of no
 * EDT — an event's fire or a channel's answer reaching a dependent — and so
 * runs at the call, whatever the running EDT's queue holds.
 * arts_edt_satisfy_slot_issue is the public entry without its look at the mode:
 * for a caller that has made it, and for the runtime's own satisfies, whose
 * mode may be an internal one.  No mode is DB_MODE_NULL. */
void arts_edt_satisfy_slot_issue(arts_guid_t edt_guid, uint32_t slot,
                                 arts_guid_t data_guid,
                                 arts_db_access_mode_t mode);
void arts_edt_satisfy_slot_deliver(arts_guid_t edt_guid, uint32_t slot,
                                   arts_guid_t data_guid,
                                   arts_db_access_mode_t mode);
/* Ends the run: `entry` was to satisfy an EDT's slot with `word` in `mode`,
 * which is none a program gives (arts_db_mode_satisfies).  Called on the
 * calling rank, the only one that can tell the program, before anything is
 * queued or sent. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_edt_refuse_mode(const char *entry, arts_guid_t edt, uint32_t slot,
                          arts_guid_t word, arts_db_access_mode_t mode);

/* OoO replay handlers (g_ooo_table) — operate on the acquired EDT. */
void arts_handler_edt_satisfy_slot(void *item, void *args);
void arts_handler_edt_destroy(void *item, void *args);

/* Cross-rank wire TX/RX for EDT create + slot satisfy.
 * arts_send_object_blob ships a serialized object (EDT or event) to a rank as
 * one two-sided message; the event-create path shares it, so it is declared
 * here for that caller. */
void arts_send_object_blob(unsigned int rank, arts_guid_t guid, void *ptr,
                           unsigned int mem_size, unsigned message_type,
                           void (*free_method)(void *));
/* OOO_EDT_CREATE body; arts_edt_create_enter composes its args from a
 * received blob packet and EDT image and enters the engine on the EDT's
 * GUID. */
void arts_handler_edt_create(void *item, void *args);
#ifdef ARTS_DEBUG_INJECTION
/* Called by the create body right after it installs an EDT and replays the
 * messages parked for it, and before the body readies an EDT whose creation
 * left no satisfaction owed (the only readiness the body performs); an EDT
 * that was owed one may already be ready, running or retired by then, and the
 * create's pin keeps its memory valid.  NULL unless a test sets it, before the
 * runtime starts, to act on an installed EDT from another thread in that
 * window. */
extern void (*arts_edt_installed_hook)(struct arts_edt_s *edt);
#endif
void arts_edt_create_enter(const struct arts_msg_object_blob_packet_s *packet,
                           const void *edt, uint32_t edt_size);

/* An acquired EDT that leaves its rank before it began, with what it holds
 * (arts/coherence/move.h): the giver composes its image and gives the EDT up,
 * in this order, once its slots keep no count here; the taker installs the
 * image.  A given EDT keeps its GUID, whose home stays the rank it was created
 * for.  A satisfy or a destroy of an EDT that has all its dependences is the
 * program's error; once the EDT was given it would wait under the GUID at that
 * home. */

/* The most dependence slots of an EDT that is given. */
#define ARTS_EDT_GIFT_SLOTS_MAX 256u
/* The image of an EDT taken from a deque, arts_edt_total_size(edt) bytes at
 * `out` (8-aligned): no address of this rank is left in it, and its move byte
 * is the one the EDT has from its install on.  The EDT itself is not written.
 */
void arts_edt_image_compose(const struct arts_edt_s *edt, void *out);
/* The EDT leaves this rank unrun: its GUID is retired here and the
 * runnable-phase reference dropped, after which the caller touches it no more.
 * Its completion event and its group's count are left to the taker's copy. */
void arts_edt_give_up(struct arts_edt_s *edt);
/* The EDT of an image, installed on this rank and not runnable.  Nothing of it
 * is acquired: its acquire record is prepared, with every slot that names a
 * block unresolved, and its acquire count is one of the caller's, one for each
 * such slot and `extra`, each owed one arts_db_acquire_account.  The
 * runnable-phase reference is taken, so the EDT stays valid until the last of
 * them.  Any thread that owns a deque. */
struct arts_edt_s *arts_edt_arrive(const void *image, uint32_t size,
                                   uint32_t extra);
/* Cross-rank EDT destroy forwarder: forward to the EDT's home rank.  The
 * home-rank RX handler is arts_handler_edt_destroy (declared above as an OoO
 * body): the dispatcher decodes the GUID and routes through
 * arts_ooo_dispatch_or_defer_guid(OOO_EDT_DESTROY), so a DESTROY that races
 * ahead of the EDT's CREATE defers and replays on the create handler's drain.
 */
void arts_send_edt_destroy(unsigned int home_rank, arts_guid_t guid);
void arts_send_edt_satisfy_slot(arts_guid_t edt, arts_guid_t db, uint32_t slot,
                                arts_db_access_mode_t mode);

/* Per-worker EDT-execution context (arts_current_edt, created-DB tracking)
 * is declared in arts/edt_context.h. */

void *arts_get_depv(void *edt_ptr);

#ifdef __cplusplus
}
#endif

#endif
