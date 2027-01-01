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
#ifndef ARTS_OOO_H
#define ARTS_OOO_H
#ifdef __cplusplus
extern "C" {
#endif

#include "arts/defs.h"
#include "arts/gas/route_table.h" /* struct arts_route_item_s (ooo_list slot) */
#include "arts/runtime_types.h"   /* arts_db_access_mode_t / arts_guid_kind_t */
#include "arts/utils/lockfree_lifo.h" /* arts_lf_link_t (payload link) */

/* ===========================================================================
 * Out-of-order (OoO) deferred-op engine, for EDTs, events and, at a data
 * block's home, the block's messages.
 *
 * The OoO engine owns no data structure of its own: it operates on the
 * arts_route_item_s.ooo_list Treiber stack declared in route_table.h.  A slot
 * accumulates deferred operations that arrived before their target object was
 * installed; the create handler drains them once the object is published.  The
 * engine depends one-way on the route-table slot API (it reaches a slot's
 * ooo_list via arts_route_table_reserve_or_lookup), so it lives in its own
 * module while the GUID directory it replays against stays in route_table.
 *
 * A data block's messages enter the engine at the block's home alone
 * (arts_db_resolve): a create homed on another rank returns its name before
 * the home installed the block, so a message can reach the home first.  Its
 * kinds have no create kind (the create's arrival installs through
 * arts_route_table_install_reserved), and one case of their own: from the
 * home's retire to its destroy round's end the block stays the value of its
 * slot under its window tag (arts_route_window_tag), and a data-block payload
 * that meets it there is a read request or hop of one, answered GONE
 * (arts_db_read_gone), or parks until the round's end sends it on by its
 * name.  Every other rank keeps no data-block payload: a message that finds
 * no block there ends the run (db.h, arts_db_miss).
 * ===========================================================================*/

/* OoO replay kind — dispatch tag for the handlers the engine gates on a slot's
 * occupancy.  Two polarities share the table:
 *   - a create kind (OOO_*_CREATE) runs while the slot is EMPTY: its body
 *     installs the object and drains the slot.  While the slot is occupied the
 *     create is parked, and the occupant's destroy dispatches it — the next
 *     generation of the GUID;
 *   - every other kind runs while the slot is OCCUPIED, against the occupant,
 *     and is parked until an install while it is empty.
 * State-less handlers have NO kind here: the wire dispatcher's MSG_* mapping
 * reaches them, and for a self-send the sender calls the body directly.
 *
 * Naming invariant: OOO_<NAME> == the handler arts_handler_<name> with the
 * arts_handler_ prefix stripped and upper-cased (kind ↔ handler 1:1), e.g.
 * arts_handler_event_add_dependence → OOO_EVENT_ADD_DEPENDENCE, but for
 * OOO_DB_ACQUIRE, whose handler is arts_db_acquire_refire:
 * arts_handler_db_acquire is the arm's acquire, which the re-fire reaches
 * through the acquire walk.  The enum is the same in every build. */
enum arts_ooo_kind {
  /* ===== Creates — the inverted polarity ===== */
  OOO_EDT_CREATE,   /* → arts_handler_edt_create */
  OOO_EVENT_CREATE, /* → arts_handler_event_create */
  /* ===== Operations on the occupant ===== */
  OOO_EVENT_SATISFY_SLOT,   /* → arts_handler_event_satisfy_slot */
  OOO_EDT_SATISFY_SLOT,     /* → arts_handler_edt_satisfy_slot */
  OOO_EVENT_ADD_DEPENDENCE, /* → arts_handler_event_add_dependence */
  OOO_EVENT_TRY_DEPENDENCE, /* → arts_handler_event_try_dependence */
  /* Lifecycle destroy replay kinds (before-create wire reorder): a DESTROY that
   * reaches home ahead of the object's CREATE defers here and replays once the
   * create handler installs+drains. */
  OOO_EDT_DESTROY,   /* → arts_handler_edt_destroy */
  OOO_EVENT_DESTROY, /* → arts_handler_event_destroy */
  /* ===== A data block's, at its home ===== */
  OOO_DB_PACKET,  /* → arts_handler_db_packet: a wire message's copy that
                     resolves at the home and is not a read */
  OOO_DB_READ,    /* → arts_handler_db_read: a read request's or hop's copy,
                     answered GONE in the destroyed home's window */
  OOO_DB_ACQUIRE, /* → arts_db_acquire_refire: a home-rank acquire's slot */
  OOO_DB_DESTROY, /* → arts_handler_db_destroy: a home-rank destroy that held
                     nothing (struct arts_db_destroy_args_s) */
  /* → arts_handler_db_move_land: the landing of a block an offered EDT writes
   * (coherence/move.h); args: the address of its record */
  OOO_DB_MOVE_LAND,

  OOO_KIND_COUNT /* sentinel — g_ooo_table size */
};
typedef enum arts_ooo_kind ooo_kind_t;

/* Unified OoO payload.  The link is the FIRST member so a node address equals
 * its link address (Treiber stack contract).  A variable-size args blob trails
 * the header (heap-allocated as sizeof(payload) + args_size); each kind casts
 * the blob back to its own args struct. */
struct arts_ooo_payload_s {
  arts_lf_link_t link; /* MUST be first */
  ooo_kind_t kind;
  uint32_t args_size;
  /* The GUID this payload was deferred for.  A slot is returned to the table
   * on destroy, so the slot a thread resolved before that destroy may belong
   * to a different GUID by the time it pushes — the slot alone is no longer
   * proof of identity, and a dispatch against the wrong object would be
   * silent corruption rather than a miss.  Checked in dispatch: on a mismatch
   * the payload, of any kind, follows its GUID to whichever slot names it now,
   * because a GUID comes back when it is created again. */
  arts_guid_t guid;
  /* args blob follows here */
};

static inline void *arts_ooo_payload_args(struct arts_ooo_payload_s *p) {
  return (void *)(p + 1);
}

/* ===== per-kind args =====================================================
 * The deferring entry copies one of these into the payload blob; the
 * g_ooo_table[kind] handler casts the blob back and replays the operation
 * against the now-installed target (re-issuing the entry, so the install
 * race / fire-and-linger logic stays in one place). */

/* A create kind's args take one of two shapes, told apart by the leading
 * `size` word, which both shapes place first:
 *   - size != ARTS_OOO_CREATE_ADOPT: struct arts_ooo_args_create_blob_s — the
 *     object blob packet (struct arts_msg_object_blob_packet_s, header
 *     included, the serialized object trailing it) follows, `size` bytes of
 *     it.  This is the shape of a create received off the wire; the body
 *     copies the object out, so the bytes need no alignment.
 *   - size == ARTS_OOO_CREATE_ADOPT: struct arts_ooo_args_create_local_s — a
 *     create issued on the rank whose slot the object will occupy, which
 *     already holds the built object: the body installs that object itself,
 *     without a copy.  The payload owns the object until the install; a lost
 *     install re-parks the same object, and a payload freed without dispatch
 *     (teardown) frees it with the deleter of the object's type.  An event's
 *     descriptor is named by its control block (an arts_shared_ptr_t made
 *     before the install, which the object's self_cb aliases) instead,
 *     because its creator can keep a reference to it while the create is
 *     parked; the payload owns the reference the slot takes over at the
 *     install, and a payload freed without dispatch drops it.
 * One kind per object keeps the kind ↔ body naming 1:1; every create body
 * handles each shape its object has.  A data block has no create kind: a
 * create on its home's own rank installs on the fresh path of a name its home
 * issued, and the arrival of a create homed elsewhere installs through
 * arts_route_table_install_reserved, into the slot that messages of the block
 * may hold, whose parked messages run on the installed block. */
#define ARTS_OOO_CREATE_ADOPT 0u

struct arts_ooo_args_create_blob_s {
  uint32_t size; /* != ARTS_OOO_CREATE_ADOPT */
  /* the object blob packet follows */
};

struct arts_ooo_args_create_local_s {
  uint32_t size; /* == ARTS_OOO_CREATE_ADOPT */
  arts_guid_t guid;
  /* The built EDT, or the control block (arts_shared_ptr_t) of a built
   * event; installed as is. */
  void *descriptor;
};

/* EDT satisfy args (OOO_EDT_SATISFY_SLOT) — a GUID/value reference only,
 * fixed size. */
struct arts_ooo_args_edt_satisfy_s {
  arts_guid_t
      edt_guid; /* re-signal target (may differ from the deferred-on
                   slot, e.g. GPU LC invalidation defers on the wrapper) */
  arts_guid_t data_guid;
  uint32_t slot;
  arts_db_access_mode_t mode;
};

struct arts_ooo_args_event_satisfy_s {
  arts_guid_t event_guid;
  arts_guid_t data_guid;
  uint32_t slot;
};

struct arts_ooo_args_event_add_dep_s {
  arts_guid_t source;
  arts_guid_t destination;
  uint32_t slot;
  arts_db_access_mode_t mode;
  arts_guid_kind_t kind; /* what `destination` is: an EDT or an event */
};

struct arts_ooo_args_event_try_dep_s {
  arts_guid_t channel;
  arts_guid_t edt;
  uint32_t slot;
  arts_db_access_mode_t mode;
};

/* A home-rank acquire parked for its block (OOO_DB_ACQUIRE): the EDT, its
 * slot, whether the slot is on the EDT's serialized walk and, under
 * ARTS_DEBUG_WAKE_GUID, the EDT's GUID, which the re-fire checks before it
 * reads the EDT. */
struct arts_ooo_args_db_acquire_s {
  struct arts_edt_s *edt;
  uint32_t slot;
  bool serialized;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
};

/* Event / EDT destroy replay (before-create reorder): the guid is enough to
 * re-issue the destroy once the object installs. */
struct arts_ooo_args_event_destroy_s {
  arts_guid_t guid;
};
struct arts_ooo_args_edt_destroy_s {
  arts_guid_t guid;
};

/* g_ooo_table handler, both polarities.  A non-create handler operates on an
 * already-acquired item with the decoded args and performs NO route-table
 * lookup / NULL-check / acquire / push — its caller holds a reference on
 * `item` for the duration of the call (the engine's pin, or the handle a
 * caller dispatches on).  A create body gets as `item` the GUID's slot (an
 * arts_route_item_t *), which the engine saw empty: the body installs its
 * object there with arts_route_table_install_handle_into, holding a reference
 * of its own across the install, and re-enters the engine by GUID when the
 * install loses (another install filled the slot, or a retire in flight took
 * it between the engine's key check and its value load). */
typedef void (*arts_ooo_handler_fn_t)(void *item, void *args);

/* Universal entry — wire RX dispatcher, API drivers, and the drain walks
 * enter here, for every kind; the exceptions are the live non-create payloads
 * an install's arts_ooo_drain_on runs on its handle, and arts_ooo_dispatch_on
 * on a live handle, which run their bodies without it.
 *
 *   payload == NULL : fresh entry (wire RX / API).  On park a payload is
 *                     allocated (args copied) and pushed.
 *   payload != NULL : drain re-entry.  On park the SAME payload is re-pushed
 *                     (no alloc/free); on dispatch it is consumed.
 *
 * A non-create kind runs against the occupant and parks while the slot is
 * empty; a create kind runs its body (item == the slot) while the slot is
 * empty and parks while it is occupied.  The slot value is (re)loaded on every
 * call, so a destroy or an install earlier in the same drain walk is observed.
 */
void arts_ooo_dispatch_or_defer(struct arts_route_item_s *slot,
                                struct arts_ooo_payload_s *payload,
                                ooo_kind_t kind, arts_guid_t guid,
                                const void *args, uint32_t args_size);

/* A non-create `kind` for `guid` on a handle the caller holds: when `h` is
 * live for `guid` (arts_route_table_live) its body runs inline on the object,
 * under the caller's reference; otherwise (NULL included) the operation takes
 * arts_ooo_dispatch_or_defer_guid.  `h` is borrowed, never released here;
 * `args` carry GUIDs only.  The GPU LC force-defer is the caller's duty, as
 * it is the API entries' ahead of the GUID path: while the running EDT has
 * device invalidations outstanding (arts_current_edt->invalidate_count > 0),
 * an OOO_EDT_SATISFY_SLOT or OOO_EVENT_SATISFY_SLOT is held back on the
 * wrapper's slot (arts_ooo_push_guid) instead of coming here; a Debug build
 * asserts it. */
void arts_ooo_dispatch_on(arts_shared_ptr_t h, ooo_kind_t kind,
                          arts_guid_t guid, const void *args,
                          uint32_t args_size);

/* Retire the object `cb` controls under `key` (the dispatched-item form,
 * arts_route_table_set_destroyed_item): always that object, never whatever
 * the slot holds, reaching its slot through the cb's home.  The caller holds
 * a reference on `cb` — an object's self_cb, borrowed under the count the
 * caller already holds on the object.  Precondition: `cb` is installed — the
 * body was dispatched on it, arts_route_table_live accepted it, or the
 * caller's count came from the installed object (an EDT's run for
 * arts_edt_delete, the EXCL home-local release edge that opens a teardown).
 * Retiring a cb that was never installed waits out the route table's bound,
 * then aborts.  The armed cb of a create that is still parked is never
 * retired through it; a holder that cannot tell goes through
 * arts_ooo_dispatch_on, where a cb that is not live takes the GUID path.
 * Returns true if this call detached the object; false once another retire
 * did, or for a NULL `cb`. */
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb);

/* Convenience fresh entry: reserve/lookup the slot for `guid`, then
 * dispatch_or_defer with payload == NULL. */
void arts_ooo_dispatch_or_defer_guid(arts_guid_t guid, ooo_kind_t kind,
                                     const void *args, uint32_t args_size);

/* Unconditional defer (force-push) keyed on `guid` — used by the GPU
 * GPU-LC-invalidation path which must hold a signal until the wrapper EDT's
 * outstanding invalidations drain, regardless of the destination's install
 * state. */
void arts_ooo_push_guid(arts_guid_t guid, ooo_kind_t kind, const void *args,
                        uint32_t args_size);

/* An install's last step: replay the payloads parked on `slot` against the
 * object just installed there under `installed`, the installer's handle,
 * which it holds across the call.  Detaches one snapshot of the slot's OoO
 * chain (reverse_drain → FIFO): each non-create payload of the installed GUID
 * runs on `installed` while it is live (as arts_ooo_dispatch_on, reusing the
 * node); a create payload, a payload of another GUID, and one met after a
 * replay retired the object take dispatch_or_defer.  Like the engine's own
 * dispatch it applies no GPU LC force-defer: a replay is not a new satisfy,
 * and an install can run inside a GPU wrapper's body.  The detach is an
 * unconditional exchange, which an install's pairing with a parker needs. */
void arts_ooo_drain_on(struct arts_route_item_s *slot,
                       arts_shared_ptr_t installed);

/* The drain for a caller that holds no installed handle (a parker's rescue,
 * a GUID-keyed drain): one snapshot of the slot's OoO chain, each payload run
 * through dispatch_or_defer.  Lock-free: concurrent drains detach disjoint
 * snapshots; the detach is an unconditional exchange. */
void arts_ooo_drain(struct arts_route_item_s *slot);

/* Convenience: look up the slot for `guid` and drain it, for a caller that
 * holds only the GUID: the GPU wrapper EDT's wrap-up replays the satisfies
 * arts_ooo_push_guid held back. */
void arts_ooo_drain_guid(arts_guid_t guid);

/* Free every payload still queued on a slot's chain without dispatching —
 * route-table teardown only (a retire returns the slot and re-drives its
 * chain; it never frees one). */
void arts_ooo_free_all(struct arts_route_item_s *slot);

/* Re-resolve every parked node against its own GUID and defer it again.  A
 * teardown calls this after returning the slot, so a node that raced the
 * return is moved to the slot its GUID now maps to instead of being stranded.
 * Its detach is an unconditional exchange, as arts_ooo_drain's is. */
void arts_ooo_redrive_all(struct arts_route_item_s *slot);

#ifdef ARTS_DEBUG_INJECTION
/* The payloads of kind `kind` parked on `guid`'s slot, and for OOO_DB_PACKET
 * and OOO_DB_READ only those of message type `msg_type` (MSG_COUNT: any).  A
 * walk of the chain while no drain can take it, which holds for a data
 * block's name at its home while its create has not arrived: a parker drains
 * only on an install or a key that moved. */
unsigned int arts_ooo_debug_parked(arts_guid_t guid, ooo_kind_t kind,
                                   unsigned int msg_type);
#endif

#ifdef __cplusplus
}
#endif

#endif
