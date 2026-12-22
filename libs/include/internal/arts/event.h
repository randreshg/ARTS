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
#ifndef ARTS_EVENT_H
#define ARTS_EVENT_H
#ifdef __cplusplus
extern "C" {
#endif
#include "arts/runtime_types.h"
#include "arts/utils/gated_mpsc.h"
#include "arts/utils/lockfree_lifo.h" /* arts_lf_link_t */
#include <assert.h>                   /* static_assert */
#include <stddef.h>                   /* offsetof */

/* What a channel node is; the simple arm's nodes carry ARTS_CHANNEL_NONE. */
enum arts_channel_op {
  ARTS_CHANNEL_NONE,
  ARTS_CHANNEL_SATISFY,
  ARTS_CHANNEL_DEPEND,
  ARTS_CHANNEL_TRY
};

/** Dep node — one per registered dependent or, on a channel, one per
 *  operation that is queued or waits (`target` a satisfy's data GUID).
 *  Allocated via arts_malloc / freed via arts_free. */
struct arts_event_dep_s {
  arts_lf_link_t link; /* MUST be first (link = node addr) */
  union {
    struct {
      /* What `target` is, read only on a dependent's node. */
      arts_guid_kind_t kind;
      uint8_t op; /* enum arts_channel_op */
    };
    /* On a thread's list of deliveries to events, where `target` is an event:
     * the data it is satisfied with. */
    arts_guid_t data;
  };
  arts_guid_t target;         /* destination GUID */
  uint32_t slot;              /* destination slot */
  arts_db_access_mode_t mode; /* dep mode (preserved across signal) */
};
static_assert(offsetof(struct arts_event_dep_s, link) == 0,
              "link must be first for arts_lf_link_t round-tripping");

/* A delivery to an EDT that a fire in progress offered (the node's `data` is
 * what the EDT's slot is satisfied with): makes it and frees the node.  Any
 * thread that took the node from the offer may call it. */
void arts_event_fanout_deliver(arts_lf_link_t *n);
/* Frees the nodes an offer still holds; only where no thread can take one. */
void arts_event_fanout_discard(arts_gated_mpsc_t *offer);

/* OoO replay handlers (g_ooo_table) — operate on the acquired event. */
void arts_handler_event_satisfy_slot(void *item, void *args);
void arts_handler_event_add_dependence(void *item, void *args);
void arts_handler_event_try_dependence(void *item, void *args);
void arts_handler_event_destroy(void *item, void *args);
/* OOO_EVENT_CREATE body: installs the event the args carry into the empty
 * slot of its GUID (`item`), or parks the create behind an object that took
 * the slot first. */
void arts_handler_event_create(void *item, void *args);

/* arts_event_create, keeping the creator's counted handle on the event it
 * made: for a home on this rank a handle on the cb the install takes (self_cb),
 * held from before the create enters the engine, so it stays valid whether
 * the create installs at once, parks, or is retired by the install's drain;
 * the caller releases it.  NULL for a home on another rank.  *guid receives
 * the event's GUID. */
arts_shared_ptr_t arts_event_create_held(const arts_event_hint_t *hint,
                                         arts_guid_t *guid);

/* arts_event_satisfy_slot and a dependent's registration on an event (the
 * body of arts_event_add_dependence_to_edt and _to_event) acting through `h`,
 * a counted handle the caller holds on the event (the source) and keeps
 * across the call: it runs inline while `h` is live and takes the GUID path
 * otherwise, NULL included.  A non-NULL `h` names an event homed on this
 * rank.  The satisfy is held back on the GPU wrapper's slot first, as the
 * GUID entry holds it back.  `kind` states what `destination` is,
 * ARTS_GUID_EDT or ARTS_GUID_EVENT, and travels with the registration to the
 * event's home, which never reads it from the GUID; the public entries check
 * both GUIDs' kinds before they call this, which checks neither.  An event
 * destination takes no mode (DB_MODE_NULL). */
void arts_event_satisfy_slot_on(arts_shared_ptr_t h, arts_guid_t event_guid,
                                arts_guid_t data_guid, uint32_t slot);
/* A satisfy as an operation of the running EDT whose queue is `q` (not
 * NULL; an EDT that never cut calls arts_event_satisfy_slot_on itself): at
 * the call, as arts_event_satisfy_slot_on, when the queue admits it, else at
 * its turn, routed as that entry routes one, with no GPU hold.  `h` (NULL for
 * none) is borrowed and stays valid until the satisfy has run: a reference
 * the EDT holds until it is freed is one. */
void arts_event_satisfy_slot_queued(struct arts_edt_queue_s *q,
                                    arts_shared_ptr_t h, arts_guid_t event_guid,
                                    arts_guid_t data_guid, uint32_t slot);
void arts_event_add_dependence_on(arts_shared_ptr_t h, arts_guid_t source,
                                  arts_guid_t destination,
                                  arts_guid_kind_t kind, uint32_t slot,
                                  arts_db_access_mode_t mode);

/* Cross-rank wire TX/RX for event ops. */
void arts_send_event_add_dependence(arts_guid_t source, arts_guid_t destination,
                                    arts_guid_kind_t kind, uint32_t slot,
                                    unsigned int rank,
                                    arts_db_access_mode_t mode);
void arts_send_event_try_dependence(arts_guid_t channel, arts_guid_t edt,
                                    uint32_t slot, unsigned int rank,
                                    arts_db_access_mode_t mode);
void arts_send_event_satisfy_slot(arts_guid_t event_guid, arts_guid_t data_guid,
                                  uint32_t slot);
/* A received event create enters the OoO engine here (a local create enters
 * through `event_install`'s adopt payload instead): `packet` is the blob
 * packet naming the GUID and `event` the event image. */
struct arts_msg_object_blob_packet_s;
void arts_event_create_enter(const struct arts_msg_object_blob_packet_s *packet,
                             const void *event);
/* Cross-rank arts_event_destroy forwarder: serializes the GUID into
 * MSG_EVENT_DESTROY.  The home-rank RX handler is arts_handler_event_destroy
 * (declared above as an OoO body): the dispatcher decodes the GUID and
 * routes through arts_ooo_dispatch_or_defer_guid(OOO_EVENT_DESTROY), so a
 * DESTROY that races ahead of the event's CREATE defers and replays on the
 * create handler's drain.  The body retires the event through its own cb
 * (`arts_ooo_retire`), so a duplicate destroy finds its event already
 * retired. */
void arts_send_event_destroy(arts_guid_t guid);

#ifdef ARTS_DEBUG_TEARDOWN
/* The teardown walk's view of the channel events: how many installed
 * channels rest in a state no run leaves, each printed as a QUIESCENCE-DEBUG
 * line; run once every other runtime thread has stopped. */
unsigned int arts_event_debug_channel_check(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EVENT_H */
