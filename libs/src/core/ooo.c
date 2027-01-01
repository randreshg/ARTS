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

#include "arts/ooo.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h> /* memcpy (OoO payload alloc) */

#include "arts.h"
#include "arts/coherence/handlers.h" /* arts_handler_db_destroy */
#include "arts/coherence/move.h"     /* arts_handler_db_move_land */
#include "arts/db.h" /* the data-block kinds' handlers, arts_db_read_gone */
#include "arts/edt.h" /* arts_handler_edt_create / satisfy_slot / destroy */
#include "arts/edt_context.h" /* arts_current_edt (the force-defer check) */
#include "arts/event.h" /* arts_handler_event_satisfy_slot / add_dependence /
                           try_dependence */
#include "arts/gas/route_table.h"
#include "arts/system/print.h" /* ARTS_WARN / ARTS_INFO */
#include "arts/system/schedfuzz.h"
#include "arts/transport/protocol.h" /* a parked packet's header */
#include "arts/utils/lockfree_lifo.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"
#include "arts/counter/Preamble.h"

/* ===========================================================================
 * OoO engine — unified dispatch_or_defer.
 *
 * One Treiber stack (ooo_list) per route_table slot accumulates deferred
 * operations that arrived before their target object was installed.  Every
 * deferred operation is one arts_ooo_payload_s node (link first, kind tag,
 * trailing args blob).
 *
 * Two polarities, one engine:
 *   - Create body (OOO_*_CREATE) runs while the slot is empty, handed that
 *     slot: it installs the object into it, which drains the slot on the
 *     installer's handle.  While the slot is occupied the create parks; the
 *     occupant's destroy re-drives it and it installs as the GUID's next
 *     generation.  Several parked creates of one GUID are the undefined
 *     concurrent-create shape: each destroy admits one of them and the rest
 *     re-park, in no promised order.
 *   - Non-create handler receives an already-acquired, valid item
 *     from dispatch_or_defer (or from drain_on, or from a holder through
 *     dispatch_on) and operates on it — no lookup/acquire/push in the
 *     handler body.  The g_ooo_table[kind] entries are these handler bodies,
 *     defined in each subsystem TU.
 *
 * Concurrency of the non-create polarity (lock-free, per-call acquire):
 *   - A producer's dispatch_or_defer reloads slot.value every call.  HIT
 *     (value != NULL) → run the handler with a ref pinned across the call.
 *     MISS (value == NULL) → push the payload; then re-check value and key
 *     and, if an installer raced in or the slot was returned, drain (so the
 *     node is not stranded).  A payload whose slot no longer names its GUID
 *     follows the GUID to the slot that names it now; it is never dropped.
 *   - A producer only ever pushes while value == NULL, or, a data-block
 *     payload other than a read, while the value is the block's destroyed
 *     home in its window, whose round's end re-drives the chain.  Once value
 *     is installed, every producer HITs and dispatches inline (never pushes),
 *     so no push races a create handler's drain.  Pre-install pushes are
 *     caught by the install's drain snapshot; a push that loses that race
 *     triggers its own drain via the post-push re-check.  No drain lock is
 *     needed.
 *   - drain takes ONE reverse_drain snapshot and walks it once.  A node that
 *     MISSes mid-walk (a destroy earlier in the same walk NULLed the slot)
 *     re-pushes onto a fresh chain to await the next install (labeled-GUID
 *     reuse) — it is not re-walked in this pass, so no spin.
 * ===========================================================================*/

/* ===== g_ooo_table — kind → replay handler ================================
 * Each handler replays the operation against the now-installed target: the
 * operation's pure (item, args) body (arts_handler_edt_satisfy_slot,
 * arts_handler_event_satisfy_slot, ...), which runs on the
 * acquired object, or a driver entry whose own lookup HITs during a drain
 * (drain runs post-install) and takes its inline hit path.  An
 * install can run inside a drain: that of a create the walk dispatches, or of
 * one a replayed destroy's retire re-drives.  Its own drain holds what the
 * walk parked again and what other threads parked since, never the rest of
 * the chain being walked, so the nesting does not follow the chain's length.
 * `item` (the acquired object) is passed through for the pure bodies, and the
 * slot for the create bodies. */

/* EDT satisfy + destroy handlers live in edt.c
 * (arts_handler_edt_satisfy_slot, arts_handler_edt_destroy) — pure cores
 * that write the acquired EDT's dep slot / detach the slot on destroy. */

/* Event satisfy / add-dependence / try-dependence / destroy handlers live in
 * event.c (arts_handler_event_satisfy_slot, arts_handler_event_add_dependence,
 * arts_handler_event_try_dependence, arts_handler_event_destroy) — pure cores
 * that operate on the acquired event. */

/* Event/EDT destroy replay bodies are the wire handlers themselves
 * (arts_handler_event_destroy / arts_handler_edt_destroy) — pure (item, args)
 * bodies defined in event.c / edt.c.  The item is installed (drain runs
 * post-install) and held by its caller; the body retires it through its
 * self_cb (arts_ooo_retire). */

/* A data block's kinds run on the block the engine pinned and resolve
 * nothing by name: a parked packet's body (arts_db_packet_body, through
 * arts_handler_db_packet and arts_handler_db_read), a home-rank acquire's
 * re-fire (arts_db_acquire_refire), a home-rank destroy's body
 * (arts_handler_db_destroy) and an offered block's landing
 * (arts_handler_db_move_land). */

/* Mirrors the ooo_kind enum, each kind ↔ its handler 1:1. */
static const arts_ooo_handler_fn_t g_ooo_table[OOO_KIND_COUNT] = {
    [OOO_EDT_CREATE] = arts_handler_edt_create,
    [OOO_EVENT_CREATE] = arts_handler_event_create,
    [OOO_EVENT_SATISFY_SLOT] = arts_handler_event_satisfy_slot,
    [OOO_EDT_SATISFY_SLOT] = arts_handler_edt_satisfy_slot,
    [OOO_EVENT_ADD_DEPENDENCE] = arts_handler_event_add_dependence,
    [OOO_EVENT_TRY_DEPENDENCE] = arts_handler_event_try_dependence,
    [OOO_EDT_DESTROY] = arts_handler_edt_destroy,
    [OOO_EVENT_DESTROY] = arts_handler_event_destroy,
    [OOO_DB_PACKET] = arts_handler_db_packet,
    [OOO_DB_READ] = arts_handler_db_read,
    [OOO_DB_ACQUIRE] = arts_db_acquire_refire,
    [OOO_DB_DESTROY] = arts_handler_db_destroy,
    [OOO_DB_MOVE_LAND] = arts_handler_db_move_land,
};

/* ===== payload alloc ====================================================== */

static struct arts_ooo_payload_s *
arts_ooo_payload_alloc(ooo_kind_t kind, arts_guid_t guid, const void *args,
                       uint32_t args_size) {
  struct arts_ooo_payload_s *p = (struct arts_ooo_payload_s *)arts_malloc(
      sizeof(struct arts_ooo_payload_s) + args_size);
  p->kind = kind;
  p->guid = guid;
  p->args_size = args_size;
  if (args_size > 0 && args != NULL) {
    memcpy(arts_ooo_payload_args(p), args, args_size);
  }
  return p;
}

/* ===== dispatch_or_defer ================================================== */

bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  return arts_route_table_set_destroyed_item(key, cb);
}

/* Runs between a park's push and its rescue re-read: a scheduling-fuzz point
 * in the runtime, and where a whitebox test that compiles this file drives a
 * concurrent install or teardown into exactly that window. */
#ifndef OOO_AFTER_PARK
#define OOO_AFTER_PARK(slot) ((void)(slot), arts_sched_fuzz_point())
#endif

static bool ooo_kind_is_create(ooo_kind_t k) {
  return k == OOO_EDT_CREATE || k == OOO_EVENT_CREATE;
}

static bool ooo_kind_is_db(ooo_kind_t k) {
  return k == OOO_DB_PACKET || k == OOO_DB_READ || k == OOO_DB_ACQUIRE ||
         k == OOO_DB_DESTROY || k == OOO_DB_MOVE_LAND;
}

/* `h`, pinned from a slot that named `guid` when its key was checked, is the
 * home of the data block `guid` names, retired and in its window.  The tag
 * alone decides: the slot may have changed hands since the key check, and
 * whatever object `h` holds, only that home's retire stores this tag. */
static bool ooo_db_window(arts_shared_ptr_t h, arts_guid_t guid) {
  return arts_shared_tag(h) == arts_route_window_tag(guid);
}

/* The create polarity: run the body while the slot is empty, handing it the
 * slot, and park while it is occupied.  A parked create is dispatched by the
 * drain that follows the occupant's destroy (the teardown's re-drive), finds
 * the slot empty, and installs.  The body's install decides emptiness and the
 * key again in one atom, so it loses when another install filled the slot or
 * when a retire took the slot between the key check and the value load below;
 * the body then re-enters here by GUID, and parks behind the winner or runs
 * again on the slot its GUID names now. */
static void ooo_dispatch_create(struct arts_route_item_s *slot,
                                struct arts_ooo_payload_s *payload,
                                ooo_kind_t kind, arts_guid_t guid,
                                const void *args, uint32_t args_size) {
  for (;;) {
    /* A returned slot answers for another GUID now (or none); the create
     * follows its own GUID to the slot that names it. */
    if (atomic_load_explicit(&slot->key, memory_order_acquire) != guid) {
      arts_route_table_reserve_or_lookup(guid, &slot);
      continue;
    }
    arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
    if (h == NULL) {
      g_ooo_table[kind](slot, (void *)args);
      if (payload != NULL) {
        arts_free(payload); /* drain context: the popped node is consumed */
      }
      return;
    }
    /* A value published under another key means the slot changed hands
     * between the key check and the load; resolve again.  This cannot repeat
     * on one slot: every install of the global table checks the slot's key in
     * the same atom as its CAS, so an object is only installed into a slot
     * that named its key at the install, and a slot keyed `guid` never keeps
     * a stranger's value.  This loop terminates only because of that. */
    bool ours = arts_shared_tag(h) == (uint64_t)guid;
    arts_shared_release(&h);
    if (ours) {
      INCREMENT_NUM_ROUTE_PIN_BY(1);
      break;
    }
  }

  /* Occupied — park behind the occupant. */
  if (payload == NULL) {
    payload = arts_ooo_payload_alloc(kind, guid, args, args_size);
  }
  INCREMENT_NUM_OO_ENQUEUE_BY(1);
  arts_lf_stack_push(&slot->ooo_list, &payload->link);
  OOO_AFTER_PARK(slot);

  /* TOCTOU rescue, the non-create one inverted: same-word pairing on
   * ooo_list with arts_route_table_set_destroyed_if, which clears the value
   * and returns the key before its re-drive's exchange.  The push and that
   * exchange are acq_rel RMWs of one head, so either the re-drive carries
   * our node, or our push reads from it or a later RMW and the re-read below
   * sees the retire's writes or later ones.  We drain unless the slot is
   * occupied by this GUID again, whose retire re-drives in turn.  Draining —
   * never re-entering with a copy — keeps the node single-owner: whichever
   * side detaches it from the chain dispatches it, and the other finds it
   * gone. */
  arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
  bool occupied = (h != NULL) && arts_shared_tag(h) == (uint64_t)guid;
  if (h != NULL) {
    arts_shared_release(&h);
  }
  if (!occupied ||
      atomic_load_explicit(&slot->key, memory_order_acquire) != guid) {
    arts_ooo_drain(slot);
  }
}

void arts_ooo_dispatch_or_defer(struct arts_route_item_s *slot,
                                struct arts_ooo_payload_s *payload,
                                ooo_kind_t kind, arts_guid_t guid,
                                const void *args, uint32_t args_size) {
  if (ooo_kind_is_create(kind)) {
    ooo_dispatch_create(slot, payload, kind, guid, args, args_size);
    return;
  }
  arts_shared_ptr_t h;
  for (;;) {
    /* Identity check before anything else: destroy returns the slot, so this
     * slot may belong to a different GUID (or none) by now.  Dispatching then
     * would run the handler against the wrong object, and parking would put
     * the payload on a stranger's list.  A GUID comes back when it is created
     * again, so the payload follows its GUID to the slot that names it now. */
    if (atomic_load_explicit(&slot->key, memory_order_acquire) != guid) {
      arts_route_table_reserve_or_lookup(guid, &slot);
      continue;
    }
    /* Per-call acquire: (re)load the slot value every entry so a destroy that
     * NULLed it earlier in the same drain walk is observed here. */
    h = arts_shared_slot_load(&slot->value);
    /* Verify the VALUE, not the slot.  The check above only proves the slot
     * was ours BEFORE the load; a reclaim between the two would hand us the
     * next owner's object, and dispatching this payload against it would run
     * a handler over storage of a different kind.  Re-reading the slot's key
     * is not a proof — the word is not monotone, so it can match again around
     * a stranger's value.  The pinned cb's tag is: it names the key the object
     * was published under, and the ref from the load keeps that cb from being
     * recycled underneath the comparison.  A mismatch means the slot changed
     * hands, so the payload resolves its GUID again, but for a data block's
     * destroyed home in its window: a read is answered GONE from its copy and
     * consumed, and any other data-block payload parks there, for the round's
     * end to send on. */
    if (h != NULL && arts_shared_tag(h) != (uint64_t)guid) {
      if (ooo_kind_is_db(kind) && ooo_db_window(h, guid)) {
        arts_shared_release(&h);
        if (kind == OOO_DB_READ) {
          arts_db_read_gone((const struct arts_msg_header_s *)args);
          if (payload != NULL) {
            arts_free(payload); /* drain context: the popped node is consumed */
          }
          return;
        }
        break;
      }
      arts_shared_release(&h);
      arts_route_table_reserve_or_lookup(guid, &slot);
      continue;
    }
    /* A data block's payload runs only on a live block: one installed and
     * its install's home store not yet seen parks, for that install's drain,
     * which follows the store. */
    if (h != NULL && ooo_kind_is_db(kind) && arts_shared_home(h) == NULL) {
      arts_shared_release(&h);
    }
    break;
  }
  if (h) {
    INCREMENT_NUM_ROUTE_PIN_BY(1);
    void *item = arts_shared_get(h);
    /* Ref pinned across the whole handler call — a concurrent destroy's
     * exchange-to-NULL drops only the install ref; `h` keeps the object alive
     * until we release below. */
    g_ooo_table[kind](item, (void *)args);
    arts_shared_release(&h);
    if (payload != NULL) {
      arts_free(payload); /* drain context: the popped node is consumed */
    }
    return;
  }

  /* Miss — defer. */
  if (payload == NULL) {
    payload =
        arts_ooo_payload_alloc(kind, guid, args, args_size); /* fresh entry */
  }
  /* else: drain re-entry — reuse the same payload (no alloc/free).
   *
   * The ooo_list is consumed ONLY by whole-chain reverse_drain (a single
   * atomic_exchange of the head); there is deliberately NO single-node pop.
   * That is what makes re-pushing a node back onto the same stack ABA-safe
   * under allocator address reuse — a push only links to "whatever is on top
   * now" and never caches a head->next for a CAS.  Do NOT add a single-node
   * pop on this stack. */
  INCREMENT_NUM_OO_ENQUEUE_BY(1);
  arts_lf_stack_push(&slot->ooo_list, &payload->link);
  OOO_AFTER_PARK(slot);

  /* TOCTOU rescue, against an install and against a teardown: same-word
   * pairing on ooo_list with every install of the global table (its CAS,
   * then its drain) and arts_route_table_set_destroyed_if (the value cleared
   * and the key returned, then its re-drive).  The push and their exchange
   * are acq_rel RMWs of one head, so either the drain or the re-drive
   * carries our node, or our push reads from it or a later RMW and the
   * re-read below sees those writes or later ones.  We drain unless the slot
   * is this GUID's and empty again, whose install drains in turn, or, for a
   * data block's node, holds the block installed and not yet live (the
   * install's home store precedes its drain's exchange, so a push that the
   * exchange missed sees the store), or holds this block's destroyed home and
   * our node is no read: the round's end re-drives it, and a drain now would
   * only park it again.  Draining — never re-entering with a copy — keeps
   * the node single-owner: whichever side detaches it dispatches it (to the
   * installed object, or on to the slot its GUID names now), and the other
   * finds it gone. */
  h = arts_shared_slot_load(&slot->value);
  bool drain = false;
  if (h) {
    if (!ooo_kind_is_db(kind)) {
      drain = true;
    } else if (arts_shared_tag(h) == (uint64_t)guid) {
      drain = arts_shared_home(h) != NULL;
    } else {
      drain = kind == OOO_DB_READ || !ooo_db_window(h, guid);
    }
    arts_shared_release(&h);
  }
  if (drain || atomic_load_explicit(&slot->key, memory_order_acquire) != guid) {
    arts_ooo_drain(slot);
  }
}

void arts_ooo_dispatch_or_defer_guid(arts_guid_t guid, ooo_kind_t kind,
                                     const void *args, uint32_t args_size) {
  arts_route_item_t *slot;
  arts_route_table_reserve_or_lookup(guid, &slot);
  arts_ooo_dispatch_or_defer(slot, NULL, kind, guid, args, args_size);
}

/* A non-create operation on a held handle.  Live, the body runs inline under
 * the caller's reference: the object's install happened before (the acquire
 * load of the home) and no retire had changed its tag when it was read, so it
 * is the object a resolution would return, or one a retire is taking at that
 * instant, which every body copes with.  Not live, it takes the engine by
 * GUID: through `slot` with `payload` (a drain's node, re-parked or consumed
 * there) when given, else by a resolution of the GUID. */
static void ooo_run_on(arts_shared_ptr_t h, struct arts_route_item_s *slot,
                       struct arts_ooo_payload_s *payload, ooo_kind_t kind,
                       arts_guid_t guid, const void *args, uint32_t args_size) {
  assert(!ooo_kind_is_create(kind));
  if (arts_route_table_live(h, guid)) {
    g_ooo_table[kind](arts_shared_get(h), (void *)args);
    if (payload != NULL) {
      arts_free(payload); /* drain context: the popped node is consumed */
    }
    return;
  }
  if (slot == NULL) {
    arts_route_table_reserve_or_lookup(guid, &slot);
  }
  arts_ooo_dispatch_or_defer(slot, payload, kind, guid, args, args_size);
}

void arts_ooo_dispatch_on(arts_shared_ptr_t h, ooo_kind_t kind,
                          arts_guid_t guid, const void *args,
                          uint32_t args_size) {
  /* The satisfies the API entries hold back on the wrapper's slot while the
   * running EDT's device invalidations drain are the caller's to hold back
   * the same way before calling here. */
  assert(arts_current_edt == NULL || arts_current_edt->invalidate_count == 0 ||
         (kind != OOO_EDT_SATISFY_SLOT && kind != OOO_EVENT_SATISFY_SLOT));
  ooo_run_on(h, NULL, NULL, kind, guid, args, args_size);
}

void arts_ooo_push_guid(arts_guid_t guid, ooo_kind_t kind, const void *args,
                        uint32_t args_size) {
  arts_route_item_t *slot;
  arts_route_table_reserve_or_lookup(guid, &slot);
  struct arts_ooo_payload_s *payload =
      arts_ooo_payload_alloc(kind, guid, args, args_size);
  INCREMENT_NUM_OO_ENQUEUE_BY(1);
  arts_lf_stack_push(&slot->ooo_list, &payload->link);
}

/* ===== drain ============================================================== */

void arts_ooo_drain(struct arts_route_item_s *slot) {
  /* One snapshot, walked once.  Re-pushed misses land on a fresh chain and
   * await the next install's drain.  The exchange is unconditional, never
   * skipped on an emptiness probe: an installer's pairing with a parker
   * rests on it. */
  arts_lf_link_t *head = arts_lf_stack_reverse_drain(&slot->ooo_list);
  while (head != NULL) {
    /* Save next first: dispatch_or_defer may re-push this node (re-setting its
     * link->next) on a miss. */
    arts_lf_link_t *next =
        atomic_load_explicit(&head->next, memory_order_relaxed);
    struct arts_ooo_payload_s *payload = (struct arts_ooo_payload_s *)head;
    arts_ooo_dispatch_or_defer(slot, payload, payload->kind, payload->guid,
                               arts_ooo_payload_args(payload),
                               payload->args_size);
    head = next;
  }
}

void arts_ooo_drain_on(struct arts_route_item_s *slot,
                       arts_shared_ptr_t installed) {
  /* One snapshot, walked once, its exchange unconditional, as in
   * arts_ooo_drain.  The installer holds `installed` across this call, so a
   * replay that retires the object leaves its memory valid for the rest of
   * the walk, whose later nodes find it no longer live. */
  arts_lf_link_t *head = arts_lf_stack_reverse_drain(&slot->ooo_list);
  while (head != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&head->next, memory_order_relaxed);
    struct arts_ooo_payload_s *payload = (struct arts_ooo_payload_s *)head;
    if (ooo_kind_is_create(payload->kind)) {
      arts_ooo_dispatch_or_defer(slot, payload, payload->kind, payload->guid,
                                 arts_ooo_payload_args(payload),
                                 payload->args_size);
    } else {
      ooo_run_on(installed, slot, payload, payload->kind, payload->guid,
                 arts_ooo_payload_args(payload), payload->args_size);
    }
    head = next;
  }
}

void arts_ooo_drain_guid(arts_guid_t guid) {
  arts_route_item_t *slot;
  arts_route_table_reserve_or_lookup(guid, &slot);
  arts_ooo_drain(slot);
}

/* Take the whole chain off a slot that is no longer bound to the GUIDs on it,
 * and send each node back through resolution so it lands wherever its own GUID
 * lives now.  Used by a teardown after it returns the slot: a node parked an
 * instant too late must not be stranded on a slot another identity is about to
 * claim.  A node whose GUID is simply gone re-defers on a fresh reservation and
 * is reaped at shutdown, the same as any request for an object that never
 * arrives.  Its exchange is unconditional, as the drain's is: the retire's
 * pairing with a parker rests on it. */
void arts_ooo_redrive_all(struct arts_route_item_s *slot) {
  arts_lf_link_t *head = arts_lf_stack_reverse_drain(&slot->ooo_list);
  while (head != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&head->next, memory_order_relaxed);
    struct arts_ooo_payload_s *payload = (struct arts_ooo_payload_s *)head;
    arts_route_item_t *target;
    arts_route_table_reserve_or_lookup(payload->guid, &target);
    arts_ooo_dispatch_or_defer(target, payload, payload->kind, payload->guid,
                               arts_ooo_payload_args(payload),
                               payload->args_size);
    head = next;
  }
}

#ifdef ARTS_DEBUG_INJECTION
unsigned int arts_ooo_debug_parked(arts_guid_t guid, ooo_kind_t kind,
                                   unsigned int msg_type) {
  arts_route_item_t *slot = arts_route_table_debug_slot(guid);
  if (slot == NULL) {
    return 0u;
  }
  unsigned int n = 0;
  /* Acquire: each push's release publishes its node. */
  for (arts_lf_link_t *l =
           atomic_load_explicit(&slot->ooo_list.head, memory_order_acquire);
       l != NULL; l = atomic_load_explicit(&l->next, memory_order_acquire)) {
    struct arts_ooo_payload_s *p = (struct arts_ooo_payload_s *)l;
    if (p->guid != guid || p->kind != kind) {
      continue;
    }
    if ((kind == OOO_DB_PACKET || kind == OOO_DB_READ) &&
        msg_type != MSG_COUNT &&
        ((const struct arts_msg_header_s *)arts_ooo_payload_args(p))
                ->message_type != msg_type) {
      continue;
    }
    n++;
  }
  return n;
}
#endif

void arts_ooo_free_all(struct arts_route_item_s *slot) {
  arts_lf_link_t *head = arts_lf_stack_reverse_drain(&slot->ooo_list);
  while (head != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&head->next, memory_order_relaxed);
    struct arts_ooo_payload_s *payload = (struct arts_ooo_payload_s *)head;
    /* A parked create in the adopt shape owns the object it never
     * installed: an EDT as the object, an event through the reference its
     * control block holds for the install. */
    if (ooo_kind_is_create(payload->kind) &&
        payload->args_size == sizeof(struct arts_ooo_args_create_local_s)) {
      const struct arts_ooo_args_create_local_s *a =
          (const struct arts_ooo_args_create_local_s *)arts_ooo_payload_args(
              payload);
      if (a->size == ARTS_OOO_CREATE_ADOPT) {
        if (payload->kind == OOO_EDT_CREATE) {
          arts_route_table_delete_unpublished(ARTS_GUID_EDT, a->descriptor);
        } else {
          arts_shared_ptr_t cb = (arts_shared_ptr_t)a->descriptor;
          arts_shared_release(&cb);
        }
      }
    }
    arts_free(payload);
    head = next;
  }
}
