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

/*
 * arts_event_s — single struct, is_channel-discriminated union.
 *
 *   - simple (non-CHANNEL): one packed state word + Treiber dep stack.  All
 *     single-fire OCR flavors (ONCE / IDEM / STICKY / COUNTED) and LATCH(N)
 *     use this branch.  Fire trigger: a DECR carries the latch to exactly 0
 *     while unfired — the claim and its award are one CAS on the state word
 *     (event_arbiter.c), and firing is once per event.  A fired event serves
 *     late binders from the stored data until it is reclaimed: by explicit
 *     arts_event_destroy, by auto_destroy at the fire, or by a declared
 *     consumer count reaching zero.  Over-satisfy past the fire is silently
 *     absorbed while the event lingers; once it is reclaimed, a late satisfy
 *     is a destroy-contract violation (ordering incomplete) and is lossy.
 *
 *   - channel (CHANNEL only): one count `state` + one mpsc arrival queue
 *     `ops` + a waiting side.  Every operation (a satisfy, a dependence, a
 *     try) pushes its node on `ops` and adds one to the count; the add that
 *     reads 0 takes the role, whose holder decides the queued nodes in
 *     arrival order against the waiting side, unmatched satisfies or
 *     unmatched dependences, and keeps the role while its subtraction leaves
 *     the count non-zero (event_channel.c).  No auto-destroy.
 */

#include "arts/event.h"

#include "event_arbiter.c" /* event_compute_next — the simple-arm decider */

static ARTS_ALWAYS_INLINE void event_simple_step(struct arts_event_s *e,
                                                 arts_guid_t guid, int op,
                                                 arts_guid_t data_guid);

#include "arts.h"
#include "arts/db.h" /* arts_db_mode_satisfies */
#include "arts/edt.h"
#include "arts/edt_context.h" /* arts_current_edt */
#include "arts/edt_queue.h"   /* each operation's admission */
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"   /* arts_runtime_idle_pause */
#include "arts/transport/net.h"    /* outbound send helpers */
#include "arts/transport/protocol.h"  /* wire packet structs */
#include "arts/utils/lockfree_lifo.h" /* arts_lf_stack_init / drain */
#include "arts/utils/malloc.h"
#include "arts/utils/mpsc.h"   /* arts_mpsc_t */
#include "arts/utils/shared.h" /* arts_shared_ptr_t, get/release */

#include <assert.h>
#include <string.h>
#include <time.h>

/* --- Hint snapshot helpers ----------------------------------------------- */

static inline arts_event_hint_t hint_or_defaults(const arts_event_hint_t *h) {
  return h ? *h : ARTS_EVENT_HINT_DEFAULTS;
}

/* --- Per-flavor node free helpers ---------------------------------------- */

/* Free a single mpsc node; every node is its own arts_malloc allocation.
 * CHANNEL queue payload is intrusive: the node is arts_event_dep_s for every
 * operation, its `op` saying which. */
static inline void event_node_free(arts_lf_link_t *node) { arts_free(node); }

/* Free a NULL-terminated chain of nodes; returns how many it freed. */
static uint64_t event_free_chain(arts_lf_link_t *chain) {
  uint64_t n = 0;
  while (chain) {
    arts_lf_link_t *next =
        atomic_load_explicit(&chain->next, memory_order_relaxed);
    event_node_free(chain);
    chain = next;
    n++;
  }
  return n;
}

/* The deliveries to events this thread has made and not yet run, oldest
 * first.  Satisfying an event can fire it, and its fire delivers to the
 * events linked to it, for as many links as the program made: the outermost
 * delivery to an event runs them all from one loop, so the stack never grows
 * with a chain, and returns once every one of them has run.  First in, first
 * out, so that what one thread delivers to one channel arrives there in the
 * order it was delivered.  A satisfy and a registration take a list of their
 * own (event_operation_begin) and return with their deliveries to events
 * made, since they can run inside a delivery: readying an EDT can close a
 * record another EDT waits behind and run that EDT's queued operations.
 * Their deliveries to EDTs are not this list's (event_fanout_shared). */
struct event_deliveries_s {
  struct arts_event_dep_s *head;
  struct arts_event_dep_s *tail;
  bool running;
};
static ARTS_THREAD_LOCAL struct event_deliveries_s tl_deliveries;

static struct event_deliveries_s event_operation_begin(void) {
  struct event_deliveries_s outer = tl_deliveries;
  tl_deliveries = (struct event_deliveries_s){0};
  return outer;
}

static void event_operation_end(struct event_deliveries_s outer) {
  assert(tl_deliveries.head == NULL && !tl_deliveries.running);
  tl_deliveries = outer;
}

static void event_satisfy(arts_shared_ptr_t h, arts_guid_t event_guid,
                          arts_guid_t data_guid, uint32_t slot);

/* Have the event `d` names satisfied with `data`; takes the node. */
static void event_deliver_to_event(struct arts_event_dep_s *d,
                                   arts_guid_t data) {
  d->data = data;
  atomic_store_explicit(&d->link.next, NULL, memory_order_relaxed);
  if (tl_deliveries.head == NULL) {
    tl_deliveries.head = d;
  } else {
    atomic_store_explicit(&tl_deliveries.tail->link.next, &d->link,
                          memory_order_relaxed);
  }
  tl_deliveries.tail = d;
  if (tl_deliveries.running) {
    return;
  }
  tl_deliveries.running = true;
  while ((d = tl_deliveries.head) != NULL) {
    tl_deliveries.head = (struct arts_event_dep_s *)atomic_load_explicit(
        &d->link.next, memory_order_relaxed);
    if (d->target != NULL_GUID) {
      event_satisfy(NULL, d->target, d->data, d->slot);
    }
    event_node_free(&d->link);
  }
  tl_deliveries.running = false;
}

/* Deliver `data` to the dependent `d` names, by the kind its registration
 * gave it, never by `target`; takes the node.  For CHANNEL the data is the
 * matched satisfy's; for non-CHANNEL it is e->simple.data.  A delivery is the
 * effect of an operation that already took its turn, never an operation of
 * the EDT the calling thread runs, so that EDT's queue never holds it. */
static void event_signal_one(struct arts_event_dep_s *d, arts_guid_t data) {
  if (d->kind == ARTS_GUID_EDT) {
    arts_edt_satisfy_slot_deliver(d->target, d->slot, data, d->mode);
    event_node_free(&d->link);
  } else {
    assert(d->kind == ARTS_GUID_EVENT);
    event_deliver_to_event(d, data);
  }
}

/* The channel gate's hooks.  Its fuzz sites are scheduling-fuzz points, inert
 * outside an injection tree; the link site lies inside the push's window,
 * which an injection tree widens on purpose. */
#define EVENT_CHANNEL_FUZZ(site) ((void)(site), arts_sched_fuzz_point())

/* A try that finds no satisfaction waiting: its slot gets NULL_GUID in
 * DB_MODE_SCALAR (a try node's kind is always ARTS_GUID_EDT). */
static void event_answer_none(struct arts_event_dep_s *d) {
  arts_edt_satisfy_slot_deliver(d->target, d->slot, NULL_GUID, DB_MODE_SCALAR);
}

#include "event_channel.c" /* channel_produce — the channel arm's gate */

/* --- cb deleter (route_table deleter-by-kind for ARTS_GUID_EVENT) --------- */

/* External linkage so route_table.c references it directly.  Runs once the
 * cb's strong refcount hits 0 (last holder released). */
void arts_event_deleter(void *p) {
  struct arts_event_s *e = (struct arts_event_s *)p;
  /* Free any leftover nodes.
   * strong == 0 by precondition: no producer can push after this point
   * (every producer must hold a lookup ref while pushing). */
  if (e->is_channel) {
    assert(channel_quiescent(e));
    /* `ops` is empty at rest; the waiting side is freed undelivered. */
    event_free_chain(arts_mpsc_drain_remaining(&e->channel.ops));
    event_free_chain(e->channel.waiting_head);
  } else {
    event_free_chain(arts_lf_stack_drain(&e->simple.deps_stack));
  }
  arts_free(e);
}

#ifdef ARTS_DEBUG_TEARDOWN
unsigned int arts_event_debug_channel_check(void) {
  unsigned int found = 0;
#if ARTS_LOG_LEVEL >= 3
  /* Runs once every other runtime thread has stopped: the stopper's acquire
   * of each thread's stop orders every write before it, so each load is
   * relaxed. */
  const unsigned int nt = (unsigned int)arts_guid_table_count;
  for (unsigned int t = 0; t < nt; t++) {
    arts_route_table_iterator_t iter;
    arts_route_table_iterator_reset(&iter, arts_node_info.route_table[t]);
    for (arts_route_item_t *item = arts_route_table_iterate(&iter);
         item != NULL; item = arts_route_table_iterate(&iter)) {
      arts_guid_t key = atomic_load_explicit(&item->key, memory_order_relaxed);
      if (arts_guid_get_kind(key) != ARTS_GUID_EVENT) {
        continue;
      }
      arts_shared_ptr_t h = arts_shared_slot_load(&item->value);
      struct arts_event_s *e =
          h != NULL ? (struct arts_event_s *)arts_shared_get(h) : NULL;
      if (e != NULL && e->is_channel && !channel_quiescent(e)) {
        uint64_t counted =
            atomic_load_explicit(&e->channel.state, memory_order_relaxed);
        bool empty =
            e->channel.ops.tail == &e->channel.ops.stub &&
            atomic_load_explicit(&e->channel.ops.head, memory_order_relaxed) ==
                &e->channel.ops.stub;
        ARTS_DEBUG("QUIESCENCE-DEBUG: guid %lu channel rests with %llu "
                   "operation(s) counted, %s arrival queue, and a waiting "
                   "side that may be of two kinds or hold a try",
                   (unsigned long)key, (unsigned long long)counted,
                   empty ? "an empty" : "a non-empty");
        found++;
      }
      arts_shared_release(&h);
    }
  }
#endif
  return found;
}
#endif

/* Publish the event cb deleter into the route_table's per-kind table at startup
 * (decoupled registration — see arts_route_table_register_deleter). */
__attribute__((constructor)) static void arts_event_register_cb_deleter(void) {
  arts_route_table_register_deleter(ARTS_GUID_EVENT, arts_event_deleter);
}

/* External forwarder — see event.h for rationale. */
static void event_free_typed(struct arts_event_s *e) { arts_event_deleter(e); }

/* --- Internal allocation / install --------------------------------------- */

/* Initialize a zeroed event from its hint.  The route_table cb installed with
 * it owns its lifetime (deleter-by-kind); self_cb, its alias to that cb, is
 * armed by the create that makes the cb. */
static void event_init(struct arts_event_s *e, const arts_event_hint_t *h) {
  e->is_channel = h->channel ? 1 : 0;

  if (e->is_channel) {
    atomic_init(&e->channel.state, 0u);
    arts_mpsc_init(&e->channel.ops);
    e->channel.waiting_head = e->channel.waiting_tail = NULL;
  } else {
    /* auto_destroy promises every consumer bound before the fire; counted
     * promises exactly nb_deps of them will.  They are contradictory, so a
     * caller asking for both is stating a contradiction. */
    bool ad = h->auto_destroy;
    bool ct = (h->nb_deps > 0);
    if (ad && ct) {
      ARTS_ERROR("event hint sets both auto_destroy and a consumer count");
    }
    /* A count the field cannot hold must fail here, not encode truncated: a
     * multiple of the field's range would be born counted-with-zero and
     * reclaimed at its first fire, before any consumer binds. */
    if (h->nb_deps > EV_NBDEPS_MAX) {
      ARTS_ERROR("event hint declares %u consumers; the count field holds at "
                 "most %u",
                 h->nb_deps, (uint32_t)EV_NBDEPS_MAX);
    }
    atomic_init(&e->simple.state,
                EV_MAKE(0u, EV_FIRE_IDLE, ct ? h->nb_deps : 0u, h->latch));
    e->simple.counted = ct ? 1u : 0u;
    e->simple.auto_destroy = ad ? 1u : 0u;
    e->simple.discard_data = h->discard_data ? 1u : 0u;
    e->simple.data = NULL_GUID;
    arts_lf_stack_init(&e->simple.deps_stack);
  }
}

/* The engine's create args for an event: the args header, the blob packet,
 * the event image, contiguous. */
#define EVENT_CREATE_ARGS_SIZE                                                 \
  (sizeof(struct arts_ooo_args_create_blob_s) +                                \
   sizeof(struct arts_msg_object_blob_packet_s) + sizeof(struct arts_event_s))

void arts_event_create_enter(const struct arts_msg_object_blob_packet_s *packet,
                             const void *event) {
  _Alignas(uint64_t) unsigned char args[EVENT_CREATE_ARGS_SIZE];
  struct arts_ooo_args_create_blob_s a = {
      .size = (uint32_t)(sizeof(*packet) + sizeof(struct arts_event_s))};
  memcpy(args, &a, sizeof(a));
  memcpy(args + sizeof(a), packet, sizeof(*packet));
  memcpy(args + sizeof(a) + sizeof(*packet), event,
         sizeof(struct arts_event_s));
  arts_ooo_dispatch_or_defer_guid(packet->guid, OOO_EVENT_CREATE, args,
                                  (uint32_t)sizeof(args));
}

/* Builds the event.  For a home on this rank it wraps the event in the
 * control block the install will take, arms self_cb, and hands the engine
 * that cb; with `hold` it returns the creator's own counted handle, taken
 * before the engine can install and retire the event.  For a remote home it
 * ships the image.  NULL otherwise. */
static arts_shared_ptr_t
event_install(arts_guid_t *guid, const arts_event_hint_t *h_in, bool hold) {
  arts_event_hint_t h = hint_or_defaults(h_in);
  unsigned int rank = h.rank;
  if (rank == ARTS_HINT_CURRENT_RANK) {
    rank = arts_global_rank_id;
  }
  bool minted = *guid == NULL_GUID;
  if (minted) {
    *guid = arts_guid_create_for_rank(rank, ARTS_GUID_EVENT);
  }
  struct arts_event_s *event =
      arts_calloc_aligned(1, sizeof(struct arts_event_s), ARTS_CACHE_LINE_SIZE);
  event_init(event, &h);

  if (rank == arts_global_rank_id) {
    /* The engine installs this very object; its cb is the create's until
     * then. */
    arts_shared_ptr_t cb =
        arts_route_table_make_handle(event, *guid, ARTS_GUID_EVENT);
    event->self_cb = cb;
    arts_shared_ptr_t held = hold ? arts_shared_copy(cb) : NULL;
    struct arts_ooo_args_create_local_s a = {
        .size = ARTS_OOO_CREATE_ADOPT, .guid = *guid, .descriptor = (void *)cb};
    if (minted) {
      /* Minted above and named to no one yet. */
      arts_route_item_t *slot;
      arts_route_table_reserve_fresh(*guid, &slot);
      arts_ooo_dispatch_or_defer(slot, NULL, OOO_EVENT_CREATE, *guid, &a,
                                 sizeof(a));
    } else {
      arts_ooo_dispatch_or_defer_guid(*guid, OOO_EVENT_CREATE, &a, sizeof(a));
    }
    return held;
  }
  /* The GUID is minted for the home rank before the ship, so the caller has
   * its handle at once; the home installs the object when the blob lands. */
  arts_send_object_blob(rank, *guid, event, sizeof(*event), MSG_EVENT_CREATE,
                        arts_event_deleter);
  return NULL;
}

/* The create both entry points share; `hold` asks for the creator's
 * handle. */
static arts_shared_ptr_t event_create(const arts_event_hint_t *hint,
                                      arts_guid_t *guid, bool hold) {
  arts_event_hint_t h = hint_or_defaults(hint);
  arts_guid_t g = h.guid;
  if (g != NULL_GUID && arts_guid_get_kind(g) != ARTS_GUID_EVENT) {
    ARTS_ERROR("arts_event_create: GUID %lu cannot name an event: its kind is "
               "%u, and an event is created under an event GUID or NULL_GUID",
               (unsigned long)g, (unsigned int)arts_guid_get_kind(g));
  }
  /* Counted before the event can be seen, so a record taken at an end it
   * causes includes the create. */
  INCREMENT_NUM_EVENT_CREATE_BY(1);
  if (g != NULL_GUID) {
    h.rank = arts_guid_get_rank(g);
  }
  arts_shared_ptr_t held = event_install(&g, &h, hold);
  *guid = g;
  return held;
}

arts_shared_ptr_t arts_event_create_held(const arts_event_hint_t *hint,
                                         arts_guid_t *guid) {
  return event_create(hint, guid, true);
}

arts_guid_t arts_event_create(const arts_event_hint_t *hint) {
  arts_guid_t g = NULL_GUID;
  (void)event_create(hint, &g, false);
  return g;
}

/* ── Event destroy ──────────────────────────────────────────────────── */

/* The OoO body of OOO_EVENT_DESTROY (g_ooo_table).  The event is installed and
 * held by its caller; the destroy retires that event — the generation the
 * dispatch chose — through its own cb, and the deleter runs once outstanding
 * refs drain.  A duplicate or late replay finds its event already retired and
 * does nothing. */
void arts_handler_event_destroy(void *item_v, void *args_v) {
  struct arts_ooo_args_event_destroy_s *a =
      (struct arts_ooo_args_event_destroy_s *)args_v;
  struct arts_event_s *event = (struct arts_event_s *)item_v;
  if (arts_ooo_retire(a->guid, event->self_cb)) {
    INCREMENT_NUM_EVENT_DESTROY_BY(1);
  }
}

/* The destroy's routing.  Its own code takes everything from its argument;
 * what it calls (the out-of-order engine) runs on the thread that runs the
 * frame, at the call or at its turn, and uses that thread's own state. */
static void event_destroy_route(arts_guid_t guid) {
  unsigned int rank = arts_guid_get_rank(guid);
  if (rank != arts_global_rank_id) {
    arts_send_event_destroy(guid);
    return;
  }
  struct arts_ooo_args_event_destroy_s a = {.guid = guid};
  arts_ooo_dispatch_or_defer_guid(guid, OOO_EVENT_DESTROY, &a, sizeof(a));
}

static void event_destroy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  arts_guid_t guid;
  memcpy(&guid, args, sizeof(guid));
  event_destroy_route(guid);
}

static ARTS_ATTRIBUTE(__noinline__) void event_destroy_queued(
    struct arts_edt_queue_s *q, arts_guid_t guid) {
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_RETIRE_OP, guid, event_destroy_run,
                       &guid, sizeof(guid));
}

/* arts_event_destroy — API: destroy an event by GUID.
 *   NULL_GUID    → nothing: it names no event, and nothing is routed by it;
 *   home != self → MSG_EVENT_DESTROY wire (handler runs on the home rank);
 *   home == self → dispatch_or_defer (run the destroy body, or defer on the
 *                  slot until the event installs — symmetric with the RX path
 *                  and the satisfy path's local-home branch).
 * A retire operation of the running EDT: it waits behind that EDT's live
 * operations on the same event. */
void arts_event_destroy(arts_guid_t guid) {
  if (guid == NULL_GUID) {
    return;
  }
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    event_destroy_queued(q, guid);
  } else {
    event_destroy_route(guid);
  }
}

/* Allocate (one arts_malloc per node) and populate an mpsc node. */
static struct arts_event_dep_s *event_node_alloc(arts_guid_kind_t kind,
                                                 uint8_t op, arts_guid_t target,
                                                 uint32_t slot,
                                                 arts_db_access_mode_t mode) {
  struct arts_event_dep_s *node =
      (struct arts_event_dep_s *)arts_malloc(sizeof(struct arts_event_dep_s));
  node->kind = kind;
  node->op = op;
  node->target = target;
  node->slot = slot;
  node->mode = mode;
  return node;
}

/* ── Non-CHANNEL drain ───────────────────────────────────────────────── */

void arts_event_fanout_deliver(arts_lf_link_t *n) {
  struct arts_event_dep_s *d = (struct arts_event_dep_s *)n;
  arts_edt_satisfy_slot_deliver(d->target, d->slot, d->data, d->mode);
  event_node_free(&d->link);
}

void arts_event_fanout_discard(arts_gated_mpsc_t *offer) {
  arts_lf_link_t *n = arts_mpsc_drain_remaining(&offer->q);
  while (n != NULL) {
    arts_lf_link_t *next = atomic_load_explicit(&n->next, memory_order_relaxed);
    event_node_free(n);
    n = next;
  }
}

/* Whether the calling thread may share a batch's deliveries to EDTs: it has
 * an offer, and no EDT it runs holds its deliveries back. */
static bool event_fanout_shares(void) {
  return arts_thread_info.my_offer != NULL &&
         (arts_current_edt == NULL || arts_current_edt->invalidate_count == 0);
}

/* Set while this thread empties its offer: a fire inside one of that loop's
 * deliveries only offers. */
static ARTS_THREAD_LOCAL bool tl_fanout_running;

/* Deliver a detached batch whose EDT dependents are offered to idle workers
 * while this thread delivers them too; a delivery to an event stays on this
 * thread, in order.  What the caller has when this returns: from the
 * outermost call on a thread, every node on its offer taken, by this thread
 * or another, the taker's delivery possibly not yet made; from a call inside
 * one of that loop's deliveries, its nodes only offered, which the loop has
 * taken before it returns in turn, so the stack does not grow with a
 * fan-out's width.  No order is kept among deliveries to EDTs: each satisfies
 * a slot of its own and reads only its node, and nothing a program can
 * observe orders one with another. */
static void event_fanout_shared(arts_lf_link_t *fifo, arts_guid_t data) {
  arts_gated_mpsc_t *offer = arts_thread_info.my_offer;
  atomic_fetch_add_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
  while (fifo) {
    arts_lf_link_t *next =
        atomic_load_explicit(&fifo->next, memory_order_relaxed);
    struct arts_event_dep_s *dep = (struct arts_event_dep_s *)fifo;
    if (dep->kind == ARTS_GUID_EDT) {
      dep->data = data; /* the node is a delivery to an EDT from here on */
      arts_gated_mpsc_push(offer, &dep->link);
    } else {
      event_signal_one(dep, data);
    }
    fifo = next;
  }
  if (!tl_fanout_running) {
    tl_fanout_running = true;
    while (arts_gated_mpsc_has(offer)) {
      arts_lf_link_t *n = arts_gated_mpsc_take(offer);
      if (n != NULL) {
        arts_event_fanout_deliver(n);
      } else {
        arts_runtime_idle_pause();
      }
    }
    tl_fanout_running = false;
  }
  atomic_fetch_sub_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
}

/*
 * drain_simple_chain — idempotent, multi-caller drain of simple.deps_stack
 * once the payload is published (fire_st == FIRED).  Invoked by:
 *   (a) the FIRING claimer, as the action of its PUBLISH commit.
 *   (b) any addDep thread that pushed onto the stack and then observed
 *       FIRED (race rescue: addDep's push lands *after* the publisher's
 *       reverse_drain finished).
 *
 * Concurrent callers self-serialise inside arts_lf_stack_reverse_drain's
 * acq_rel exchange of the head with NULL — only one caller per chain,
 * others see NULL and exit.  The outer loop catches pushes that landed
 * during a caller's iteration.  The drain itself never destroys: every
 * reclaim edge is committed by the state word's own transitions, never by a
 * drainer.
 */
static void drain_simple_chain(struct arts_event_s *e, arts_guid_t event_guid) {
  (void)event_guid; /* unused: the drain only serves, never reclaims */
  arts_guid_t data = e->simple.data;
  for (;;) {
    /* The acq_rel exchange of deps_stack pairs with a binder's acq_rel push
     * (arts_handler_event_add_dependence): a push it misses is later on the
     * head and its binder's re-check sees this event published. */
    arts_lf_link_t *fifo = arts_lf_stack_reverse_drain(&e->simple.deps_stack);
    if (!fifo) {
      return; /* drain complete */
    }
    unsigned int edts = 0;
    for (arts_lf_link_t *n = fifo; n != NULL && edts < 2u;
         n = atomic_load_explicit(&n->next, memory_order_relaxed)) {
      edts += ((struct arts_event_dep_s *)n)->kind == ARTS_GUID_EDT ? 1u : 0u;
    }
    if (edts >= 2u && event_fanout_shares()) {
      event_fanout_shared(fifo, data);
      continue;
    }
    while (fifo) {
      arts_lf_link_t *next =
          atomic_load_explicit(&fifo->next, memory_order_relaxed);
      struct arts_event_dep_s *dep = (struct arts_event_dep_s *)fifo;
      event_signal_one(dep, data);
      fifo = next;
    }
  }
}

/* ── arts_event_satisfy_slot ───────────────────────────────────────── */

/* Home-routed handler (OOO_EVENT_SATISFY_SLOT): item is the installed event,
 * held by its dispatch (dispatch_or_defer, or a holder's dispatch_on).  Pure
 * core — no lookup / acquire / release. */
void arts_handler_event_satisfy_slot(void *item, void *vargs) {
  struct arts_event_s *event = (struct arts_event_s *)item;
  struct arts_ooo_args_event_satisfy_s *a =
      (struct arts_ooo_args_event_satisfy_s *)vargs;
  arts_guid_t event_guid = a->event_guid;
  arts_guid_t data_guid = a->data_guid;
  uint32_t slot = a->slot;

  if (event->is_channel) {
    if (slot != ARTS_EVENT_LATCH_DECR_SLOT) {
      ARTS_ERROR("CHANNEL: only DECR (slot 0) satisfy supported");
    }
    struct arts_event_dep_s *node = event_node_alloc(
        ARTS_GUID_RESERVED, ARTS_CHANNEL_SATISFY, data_guid, 0, DB_MODE_NULL);
    channel_produce(event, node);
    return;
  }

  /* Non-CHANNEL path: ONCE / IDEM / STICKY / COUNTED / LATCH. */
  if (slot == ARTS_EVENT_LATCH_INCR_SLOT) {
    event_simple_step(event, event_guid, EV_OP_SAT_INCR, data_guid);
  } else if (slot == ARTS_EVENT_LATCH_DECR_SLOT) {
    event_simple_step(event, event_guid, EV_OP_SAT_DECR, data_guid);
  } else {
    ARTS_ERROR("Event latch invalid slot %u", slot);
  }
}

/* Has the payload been published?  FIRING means a satisfier claimed the fire
 * but has not written simple.data yet, so a binder that treats it as fired
 * would deliver a GUID that is not there.  Only FIRED is readable. */
static inline bool event_simple_published(struct arts_event_s *e) {
  return EV_FIRE(atomic_load_explicit(&e->simple.state,
                                      memory_order_acquire)) == EV_FIRE_FIRED;
}

/* One transition of the word, committed; returns what it awards. */
static ARTS_ALWAYS_INLINE uint32_t event_simple_commit(struct arts_event_s *e,
                                                       int op) {
  uint64_t cur, next;
  uint32_t act;
  do {
    cur = atomic_load_explicit(&e->simple.state, memory_order_acquire);
    next = event_compute_next(cur, op, e->simple.counted != 0u,
                              e->simple.auto_destroy != 0u, &act);
  } while (!atomic_compare_exchange_weak_explicit(&e->simple.state, &cur, next,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire));
  return act;
}

/* Commit one transition and run what it awards.
 *
 * The decider is pure and the CAS is the only commit, so a losing thread
 * recomputes from the state it lost to rather than waiting on anything.  The
 * executor's contract is the part that cannot be read off the decider: the base
 * action runs FIRST and the destroy modifier LAST.  Destroying first drops the
 * install ref, and if that was the last one the deleter walks deps_stack
 * straight into the node free — every parked consumer lost without a signal.
 *
 * FIRE is two-phase for the same reason the word is packed: claiming the fire
 * and publishing the payload are not one atom.  The winner of IDLE->FIRING
 * writes simple.data and only then commits FIRING->FIRED, whose own action is
 * the drain.  A binder that arrives between the two parks, and the publisher's
 * drain collects it. */
static ARTS_ALWAYS_INLINE void event_simple_step(struct arts_event_s *e,
                                                 arts_guid_t guid, int op,
                                                 arts_guid_t data_guid) {
  uint32_t act = event_simple_commit(e, op);
  if ((act & EV_ACT_BASE_MASK) == EV_ACT_FIRE) {
    /* We claimed FIRING.  Publish the payload, then commit the second phase;
     * its DRAIN action serves everyone parked, including anyone who parked
     * while we were between the two.  The claim itself awards no destroy:
     * the drain and any destroy that follows are the second phase's. */
    e->simple.data = e->simple.discard_data ? NULL_GUID : data_guid;
    act = event_simple_commit(e, EV_OP_PUBLISH);
  }
  if ((act & EV_ACT_BASE_MASK) == EV_ACT_DRAIN) {
    drain_simple_chain(e, guid);
  }
  if (act & EV_ACT_DESTROY) {
    if (arts_ooo_retire(guid, e->self_cb)) {
      INCREMENT_NUM_EVENT_DESTROY_BY(1);
    }
  }
}

/* The satisfy's routing.  Its own code takes everything from its arguments;
 * what it calls (the out-of-order engine, a fire that readies an EDT) runs on
 * the thread that runs the frame, at the call or at its turn, and uses that
 * thread's own state. */
static void event_satisfy_route(arts_shared_ptr_t h, arts_guid_t event_guid,
                                arts_guid_t data_guid, uint32_t slot) {
  if (arts_guid_get_rank(event_guid) != arts_global_rank_id) {
    assert(h == NULL);
    arts_send_event_satisfy_slot(event_guid, data_guid, slot);
  } else {
    struct arts_ooo_args_event_satisfy_s a = {
        .event_guid = event_guid, .data_guid = data_guid, .slot = slot};
    arts_ooo_dispatch_on(h, OOO_EVENT_SATISFY_SLOT, event_guid, &a, sizeof(a));
  }
}

/* arts_event_satisfy_slot — entity-specific API: satisfy an event's slot.
 *   home == self → arts_ooo_dispatch_on: inline on a live handle the caller
 *                  holds, otherwise the GUID path (acquire →
 *                  arts_handler_event_satisfy_slot, or defer until the event
 *                  installs);
 *   home != self → MSG_EVENT_SATISFY_SLOT wire;
 *   GPU LC invalidation drain → force-defer on the GPU wrapper's slot. */
static void event_satisfy(arts_shared_ptr_t h, arts_guid_t event_guid,
                          arts_guid_t data_guid, uint32_t slot) {
  if (arts_current_edt && arts_current_edt->invalidate_count > 0) {
    struct arts_ooo_args_event_satisfy_s a = {
        .event_guid = event_guid, .data_guid = data_guid, .slot = slot};
    arts_ooo_push_guid(arts_current_edt->guid, OOO_EVENT_SATISFY_SLOT, &a,
                       sizeof(a));
  } else {
    event_satisfy_route(h, event_guid, data_guid, slot);
  }
}

void arts_event_satisfy_slot_on(arts_shared_ptr_t h, arts_guid_t event_guid,
                                arts_guid_t data_guid, uint32_t slot) {
  struct event_deliveries_s outer = event_operation_begin();
  event_satisfy(h, event_guid, data_guid, slot);
  event_operation_end(outer);
}

/* A satisfy at its turn: the handle the issuing EDT keeps until it has run,
 * and the satisfy's arguments. */
struct event_satisfy_op_s {
  arts_shared_ptr_t h;
  arts_guid_t event_guid;
  arts_guid_t data_guid;
  uint32_t slot;
};
static_assert(sizeof(struct event_satisfy_op_s) <= ARTS_EDT_QUEUE_ARGS,
              "a satisfy fits a queued operation");

static void event_satisfy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct event_satisfy_op_s op;
  memcpy(&op, args, sizeof(op));
  struct event_deliveries_s outer = event_operation_begin();
  event_satisfy_route(op.h, op.event_guid, op.data_guid, op.slot);
  event_operation_end(outer);
}

ARTS_ATTRIBUTE(__noinline__)
void arts_event_satisfy_slot_queued(struct arts_edt_queue_s *q,
                                    arts_shared_ptr_t h, arts_guid_t event_guid,
                                    arts_guid_t data_guid, uint32_t slot) {
  if (arts_edt_queue_at_call(q, ARTS_EDT_QUEUE_SYNC_OP, event_guid)) {
    arts_event_satisfy_slot_on(h, event_guid, data_guid, slot);
    return;
  }
  struct event_satisfy_op_s op = {
      .h = h, .event_guid = event_guid, .data_guid = data_guid, .slot = slot};
  arts_edt_queue_append(q, event_guid, event_satisfy_run, &op, sizeof(op));
}

/* NULL_GUID as the event names none: nothing is satisfied, and nothing is
 * routed by it.  Any other event is satisfied as a synchronizing operation of
 * the running EDT. */
void arts_event_satisfy_slot(arts_guid_t event_guid, arts_guid_t data_guid,
                             uint32_t slot) {
  if (event_guid == NULL_GUID) {
    return;
  }
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    arts_event_satisfy_slot_queued(q, NULL, event_guid, data_guid, slot);
  } else {
    arts_event_satisfy_slot_on(NULL, event_guid, data_guid, slot);
  }
}

/* OCR-aligned convenience wrapper: satisfy slot 0 (LATCH_DECR), NULL_GUID as
 * the event included. */
void arts_event_satisfy(arts_guid_t event_guid, arts_guid_t data_guid) {
  arts_event_satisfy_slot(event_guid, data_guid, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* ── A dependent's registration on an event ────────────────────────── */

/* Home-routed handler (OOO_EVENT_ADD_DEPENDENCE): item is the installed source
 * event, held by its dispatch.  Pure core — register the dependent on
 * the event (CHANNEL queue / fire-and-linger immediate deliver / Treiber
 * waiter).  No lookup / acquire / release.  What the dependent is comes with
 * the args, from the registration's caller. */
void arts_handler_event_add_dependence(void *item, void *vargs) {
  struct arts_event_s *event = (struct arts_event_s *)item;
  struct arts_ooo_args_event_add_dep_s *a =
      (struct arts_ooo_args_event_add_dep_s *)vargs;
  arts_guid_t source = a->source;
  arts_guid_t destination = a->destination;
  uint32_t slot = a->slot;
  arts_db_access_mode_t access_mode = a->mode;
  arts_guid_kind_t dest_kind = a->kind;

  if (event->is_channel) {
    struct arts_event_dep_s *node = event_node_alloc(
        dest_kind, ARTS_CHANNEL_DEPEND, destination, slot, access_mode);
    channel_produce(event, node);
    return;
  }

  /* A counted event commits the registration through the decider so the
   * declared consumer count actually moves: it is what tells a counted event
   * that the last binder has arrived, and the destroy edge is emitted from
   * that same transition.  The action it awards decides deliver-vs-park, and
   * the destroy modifier is applied AFTER whichever of those runs — never
   * instead of it, or the last consumer of a COUNTED(1) event is dropped and
   * its slot never satisfied.  For a non-counted event the decider leaves the
   * word as it is (no count moves, and PUBLISH sets destroyed in the atom that
   * makes an auto-destroy event FIRED), so an acquire load decides: one that
   * reads FIRED takes `data`, and a stale one only parks, which the re-check
   * after the push closes. */
  uint32_t act;
  if (!event->simple.counted) {
    uint64_t cur =
        atomic_load_explicit(&event->simple.state, memory_order_acquire);
    assert(!(EV_FIRE(cur) == EV_FIRE_FIRED && event->simple.auto_destroy &&
             !EV_DESTROYED(cur)));
    act = EV_FIRE(cur) == EV_FIRE_FIRED ? EV_ACT_DELIVER : EV_ACT_PARK;
    arts_sched_fuzz_point(); /* widen the load<->push window */
  } else {
    uint64_t cur, next;
    do {
      cur = atomic_load_explicit(&event->simple.state, memory_order_acquire);
      next = event_compute_next(cur, EV_OP_ADD_DEP, true,
                                event->simple.auto_destroy != 0u, &act);
    } while (!atomic_compare_exchange_weak_explicit(&event->simple.state, &cur,
                                                    next, memory_order_acq_rel,
                                                    memory_order_acquire));
  }

  if ((act & EV_ACT_BASE_MASK) == EV_ACT_DELIVER) {
    if (dest_kind == ARTS_GUID_EDT) {
      arts_edt_satisfy_slot_deliver(destination, slot, event->simple.data,
                                    access_mode);
    } else {
      event_signal_one(event_node_alloc(dest_kind, ARTS_CHANNEL_NONE,
                                        destination, slot, access_mode),
                       event->simple.data);
    }
  } else {
    /* Not yet published: park on the Treiber stack.  The event may reach
     * FIRED between our decision and our push; re-check and drain so our dep
     * is not stranded.  addDep never advances fire_st — only the FIRING
     * claimer, who wrote simple.data, may publish. */
    struct arts_event_dep_s *dep = event_node_alloc(
        dest_kind, ARTS_CHANNEL_NONE, destination, slot, access_mode);
    /* Push then re-check, against the publisher's PUBLISH CAS then drain
     * (event_simple_step, drain_simple_chain): both sides RMW deps_stack
     * with acq_rel, so whichever is later on the stack's head sees the other
     * — the drain takes this node, or the re-check below reads FIRED. */
    arts_lf_stack_push(&event->simple.deps_stack, &dep->link);
    if (event_simple_published(event)) {
      drain_simple_chain(event, source);
    }
  }
  /* Destroy modifier LAST, whichever base action ran.  The decider only emits
   * it with DELIVER today, but the executor's contract — base action first,
   * destroy after — must not lean on that: a destroy executed instead of a
   * park drops the very consumer counted events exist to serve. */
  if (act & EV_ACT_DESTROY) {
    if (arts_ooo_retire(source, event->self_cb)) {
      INCREMENT_NUM_EVENT_DESTROY_BY(1);
    }
  }
}

/* Register `destination`, an object of `kind`, as a dependent of the event
 * `source`.  home==self → arts_ooo_dispatch_on: inline on a live handle the
 * caller holds, otherwise the GUID path (acquire → handler, or defer until the
 * event installs); home!=self → MSG_EVENT_ADD_DEPENDENCE wire. */
void arts_event_add_dependence_on(arts_shared_ptr_t h, arts_guid_t source,
                                  arts_guid_t destination,
                                  arts_guid_kind_t kind, uint32_t slot,
                                  arts_db_access_mode_t mode) {
  assert(kind == ARTS_GUID_EDT || kind == ARTS_GUID_EVENT);
  assert(kind == ARTS_GUID_EVENT || arts_db_mode_satisfies(mode));
  unsigned int rank = arts_guid_get_rank(source);
  if (rank != arts_global_rank_id) {
    assert(h == NULL);
    arts_send_event_add_dependence(source, destination, kind, slot, rank, mode);
    return;
  }
  struct arts_ooo_args_event_add_dep_s a = {.source = source,
                                            .destination = destination,
                                            .slot = slot,
                                            .mode = mode,
                                            .kind = kind};
  struct event_deliveries_s outer = event_operation_begin();
  arts_ooo_dispatch_on(h, OOO_EVENT_ADD_DEPENDENCE, source, &a, sizeof(a));
  event_operation_end(outer);
}

/* A registration at its turn. */
struct event_dependence_op_s {
  arts_guid_t source;
  arts_guid_t destination;
  uint32_t slot;
  arts_db_access_mode_t mode;
  arts_guid_kind_t kind;
};
static_assert(sizeof(struct event_dependence_op_s) <= ARTS_EDT_QUEUE_ARGS,
              "a registration fits a queued operation");

static void event_dependence_run(struct arts_edt_queue_entry_s *turn,
                                 void *args) {
  (void)turn;
  struct event_dependence_op_s op;
  memcpy(&op, args, sizeof(op));
  arts_event_add_dependence_on(NULL, op.source, op.destination, op.kind,
                               op.slot, op.mode);
}

static ARTS_ATTRIBUTE(__noinline__) void event_dependence_queued(
    struct arts_edt_queue_s *q, arts_guid_t source, arts_guid_t destination,
    arts_guid_kind_t kind, uint32_t slot, arts_db_access_mode_t mode) {
  struct event_dependence_op_s op = {.source = source,
                                     .destination = destination,
                                     .slot = slot,
                                     .mode = mode,
                                     .kind = kind};
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_SYNC_OP, source, event_dependence_run,
                       &op, sizeof(op));
}

/* A dependent's registration on the event `source`, as a synchronizing
 * operation of the running EDT on that event; the caller checked both kinds. */
static void event_dependence_issue(arts_guid_t source, arts_guid_t destination,
                                   arts_guid_kind_t kind, uint32_t slot,
                                   arts_db_access_mode_t mode) {
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    event_dependence_queued(q, source, destination, kind, slot, mode);
  } else {
    arts_event_add_dependence_on(NULL, source, destination, kind, slot, mode);
  }
}

/* A typed entry's source: only the calling rank can tell the program that it
 * named no event, so the entry ends the run there, before anything is sent. */
static void event_dependence_source_check(arts_guid_t event,
                                          arts_guid_t dependent,
                                          uint32_t slot) {
  if (arts_guid_get_kind(event) != ARTS_GUID_EVENT) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the source is not an "
               "event",
               (unsigned long)event, (unsigned long)dependent, slot);
  }
}

/* A typed entry's destination: an EDT, checked on the calling rank, which is
 * the only rank that can tell the program. */
static void event_dependence_edt_check(arts_guid_t event, arts_guid_t edt,
                                       uint32_t slot) {
  if (arts_guid_get_kind(edt) != ARTS_GUID_EDT) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the destination is not "
               "an EDT",
               (unsigned long)event, (unsigned long)edt, slot);
  }
}

/* `entry` was to register an EDT's slot on `event` in a mode no program gives:
 * the mode the event's data would be delivered in. */
static ARTS_ATTRIBUTE(__noinline__)
    ARTS_ATTRIBUTE(__cold__) _Noreturn void event_dependence_refuse_mode(
        const char *entry, arts_guid_t event, arts_guid_t edt, uint32_t slot,
        arts_db_access_mode_t mode) {
  if (mode == DB_MODE_NULL) {
    ARTS_ERROR("%s: Event[Guid:%lu] to EDT[Guid:%lu] slot %u: DB_MODE_NULL (0) "
               "is no mode of a satisfaction; the mode is the one the event's "
               "data is delivered in, DB_MODE_RO (1) or DB_MODE_RW (2) for a "
               "data block, DB_MODE_SCALAR (3) for a value or a notification",
               entry, (unsigned long)event, (unsigned long)edt, slot);
  }
  ARTS_ERROR("%s: Event[Guid:%lu] to EDT[Guid:%lu] slot %u: %u is no mode of "
             "the interface; the mode is the one the event's data is delivered "
             "in, DB_MODE_RO (1) or DB_MODE_RW (2) for a data block, "
             "DB_MODE_SCALAR (3) for a value or a notification",
             entry, (unsigned long)event, (unsigned long)edt, slot,
             (unsigned int)mode);
}

static inline void event_dependence_mode_check(const char *entry,
                                               arts_guid_t event,
                                               arts_guid_t edt, uint32_t slot,
                                               arts_db_access_mode_t mode) {
  if (ARTS_UNLIKELY(!arts_db_mode_satisfies(mode))) {
    event_dependence_refuse_mode(entry, event, edt, slot, mode);
  }
}

void arts_event_add_dependence_to_edt(arts_guid_t event, arts_guid_t edt,
                                      uint32_t slot,
                                      arts_db_access_mode_t mode) {
  event_dependence_source_check(event, edt, slot);
  event_dependence_edt_check(event, edt, slot);
  event_dependence_mode_check("arts_event_add_dependence_to_edt", event, edt,
                              slot, mode);
  event_dependence_issue(event, edt, ARTS_GUID_EDT, slot, mode);
}

void arts_event_add_dependence_to_event(arts_guid_t event,
                                        arts_guid_t dest_event, uint32_t slot) {
  event_dependence_source_check(event, dest_event, slot);
  if (arts_guid_get_kind(dest_event) != ARTS_GUID_EVENT) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the destination is not "
               "an event",
               (unsigned long)event, (unsigned long)dest_event, slot);
  }
  event_dependence_issue(event, dest_event, ARTS_GUID_EVENT, slot,
                         DB_MODE_NULL);
}

/* The try's routing.  Its own code takes everything from its arguments; what
 * it calls (the out-of-order engine, a channel's answer that readies an EDT)
 * runs on the thread that runs the frame, at the call or at its turn, and uses
 * that thread's own state. */
static void event_try_route(arts_guid_t channel, arts_guid_t edt, uint32_t slot,
                            arts_db_access_mode_t mode) {
  assert(arts_db_mode_satisfies(mode));
  unsigned int rank = arts_guid_get_rank(channel);
  if (rank != arts_global_rank_id) {
    arts_send_event_try_dependence(channel, edt, slot, rank, mode);
    return;
  }
  struct arts_ooo_args_event_try_dep_s a = {
      .channel = channel, .edt = edt, .slot = slot, .mode = mode};
  arts_ooo_dispatch_or_defer_guid(channel, OOO_EVENT_TRY_DEPENDENCE, &a,
                                  sizeof(a));
}

static void event_try_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct arts_ooo_args_event_try_dep_s a;
  memcpy(&a, args, sizeof(a));
  event_try_route(a.channel, a.edt, a.slot, a.mode);
}

static ARTS_ATTRIBUTE(__noinline__) void event_try_queued(
    struct arts_edt_queue_s *q, arts_guid_t channel, arts_guid_t edt,
    uint32_t slot, arts_db_access_mode_t mode) {
  struct arts_ooo_args_event_try_dep_s a = {
      .channel = channel, .edt = edt, .slot = slot, .mode = mode};
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_SYNC_OP, channel, event_try_run, &a,
                       sizeof(a));
}

/* A synchronizing operation of the running EDT on the channel. */
void arts_event_try_dependence_to_edt(arts_guid_t channel, arts_guid_t edt,
                                      uint32_t slot,
                                      arts_db_access_mode_t mode) {
  event_dependence_source_check(channel, edt, slot);
  event_dependence_edt_check(channel, edt, slot);
  event_dependence_mode_check("arts_event_try_dependence_to_edt", channel, edt,
                              slot, mode);
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    event_try_queued(q, channel, edt, slot, mode);
  } else {
    event_try_route(channel, edt, slot, mode);
  }
}

void arts_handler_event_try_dependence(void *item, void *vargs) {
  struct arts_event_s *event = (struct arts_event_s *)item;
  const struct arts_ooo_args_event_try_dep_s *a =
      (const struct arts_ooo_args_event_try_dep_s *)vargs;
  if (!event->is_channel) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the event is not a "
               "channel",
               (unsigned long)a->channel, (unsigned long)a->edt, a->slot);
  }
  channel_produce(event, event_node_alloc(ARTS_GUID_EDT, ARTS_CHANNEL_TRY,
                                          a->edt, a->slot, a->mode));
}

/* ── arts_add_dependence ──────────────────────────────────────────── */

/* The refusal of a mode for an EDT's slot, in the terms of what the source
 * is. */
static ARTS_ATTRIBUTE(__noinline__)
    ARTS_ATTRIBUTE(__cold__) _Noreturn void add_dependence_refuse_mode(
        arts_guid_t source, arts_guid_t edt, uint32_t slot,
        arts_db_access_mode_t mode) {
  if (arts_guid_get_kind(source) == ARTS_GUID_EVENT) {
    event_dependence_refuse_mode("arts_add_dependence", source, edt, slot,
                                 mode);
  }
  arts_edt_refuse_mode("arts_add_dependence", edt, slot, source, mode);
}

void arts_add_dependence(arts_guid_t source, arts_guid_t destination,
                         uint32_t slot, arts_db_access_mode_t access_mode) {
  ARTS_INFO("Add Dependence from %lu to %lu at %u mode=%u", source, destination,
            slot, access_mode);

  arts_guid_kind_t dest_kind = arts_guid_get_kind(destination);
  if (dest_kind != ARTS_GUID_EDT && dest_kind != ARTS_GUID_EVENT) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the destination is "
               "neither an EDT nor an event",
               (unsigned long)source, (unsigned long)destination, slot);
  }
  if (dest_kind == ARTS_GUID_EDT &&
      ARTS_UNLIKELY(!arts_db_mode_satisfies(access_mode))) {
    add_dependence_refuse_mode(source, destination, slot, access_mode);
  }
  /* The lowest bit is set in every event's and EDT's GUID and clear in every
   * block's start: a block is taken here by its start, and a word inside a
   * block at an odd offset reads as an event's GUID.  A source with the bit
   * clear is no event: it satisfies the destination at once with the value as
   * it stands (NULL_GUID, a block's start or any other value), the mode saying
   * what the value is; the satisfy's entry is the operation the running EDT
   * issues. */
  if (!ARTS_GUID_IS_FLAT(source)) {
    if (dest_kind == ARTS_GUID_EDT) {
      arts_edt_satisfy_slot_issue(destination, slot, source, access_mode);
    } else {
      arts_event_satisfy_slot(destination, source, slot);
    }
    return;
  }
  if (arts_guid_get_kind(source) != ARTS_GUID_EVENT) {
    ARTS_ERROR("dependence from %lu to %lu (slot %u): the source is an odd "
               "word that names no event",
               (unsigned long)source, (unsigned long)destination, slot);
  }

  /* Both kinds are checked above, so this is the typed registration for the
   * destination's kind; an event destination takes no mode.  The mode rides
   * on the satisfy at fire time (stored in the waiter node), so nothing is
   * sent to the destination up front. */
  event_dependence_issue(source, destination, dest_kind, slot,
                         dest_kind == ARTS_GUID_EDT ? access_mode
                                                    : DB_MODE_NULL);
}

void arts_send_event_add_dependence(arts_guid_t source, arts_guid_t destination,
                                    arts_guid_kind_t kind, uint32_t slot,
                                    unsigned int rank,
                                    arts_db_access_mode_t mode) {
  ARTS_DEBUG("Remote Add dependence sent %d", rank);
  struct arts_msg_add_dependence_packet_s packet;
  packet.source = source;
  packet.destination = destination;
  packet.slot = slot;
  packet.mode = mode;
  packet.kind = kind;
  arts_fill_packet_header(&packet.header, sizeof(packet),
                          MSG_EVENT_ADD_DEPENDENCE);
  arts_transport_send_async((int)rank, (char *)&packet, sizeof(packet));
}

void arts_send_event_try_dependence(arts_guid_t channel, arts_guid_t edt,
                                    uint32_t slot, unsigned int rank,
                                    arts_db_access_mode_t mode) {
  struct arts_msg_event_try_dependence_packet_s packet;
  packet.channel = channel;
  packet.edt = edt;
  packet.slot = slot;
  packet.mode = mode;
  arts_fill_packet_header(&packet.header, sizeof(packet),
                          MSG_EVENT_TRY_DEPENDENCE);
  arts_transport_send_async((int)rank, (char *)&packet, sizeof(packet));
}

/* g_ooo_table[OOO_EVENT_CREATE]: the engine runs it while the GUID's slot is
 * empty, and `item_v` is that slot.  A local create hands over the control
 * block of the event it built (self_cb armed), which is installed as is.  A
 * received blob is copied into a fresh object whose atomic members are
 * initialized here rather than inherited: its queue and stack words hold the
 * building rank's addresses, so they start empty, while the state word takes
 * the image's value and the flags travel as built; the body wraps it in its
 * cb.  The body holds a count of its own across the install, whose drain
 * runs on the cb and may already retire the event; no creator's count can
 * stand in for it, since a parked create's body runs later, on whichever
 * thread drains it.  A lost install means the slot left the empty state the
 * engine saw (another create filled it, or a retire in flight took it
 * between the engine's key check and its value load), so this one re-enters
 * the engine by GUID — with the same cb when it was handed over. */
void arts_handler_event_create(void *item_v, void *args_v) {
  arts_route_item_t *slot = (arts_route_item_t *)item_v;
  const struct arts_ooo_args_create_blob_s *a =
      (const struct arts_ooo_args_create_blob_s *)args_v;
  if (a->size == ARTS_OOO_CREATE_ADOPT) {
    const struct arts_ooo_args_create_local_s *l =
        (const struct arts_ooo_args_create_local_s *)args_v;
    arts_shared_ptr_t cb = (arts_shared_ptr_t)l->descriptor;
    arts_sched_fuzz_point(); /* widen the empty-seen<->install window */
    arts_shared_ptr_t mine = arts_shared_copy(cb);
    bool installed = arts_route_table_install_handle_into(slot, cb, l->guid);
    arts_shared_release(&mine);
    if (!installed) {
      arts_ooo_dispatch_or_defer_guid(l->guid, OOO_EVENT_CREATE, args_v,
                                      (uint32_t)sizeof(*l));
    }
    return;
  }
  const unsigned char *packet = (const unsigned char *)(a + 1);
  arts_guid_t guid;
  memcpy(&guid, packet + offsetof(struct arts_msg_object_blob_packet_s, guid),
         sizeof(guid));
  size_t size = a->size - sizeof(struct arts_msg_object_blob_packet_s);

  const unsigned char *image =
      packet + sizeof(struct arts_msg_object_blob_packet_s);
  struct arts_event_s *e =
      (struct arts_event_s *)arts_malloc_aligned(size, ARTS_CACHE_LINE_SIZE);
  memcpy(e, image, size);
  /* An address of the building rank starts empty here. */
  e->self_cb = NULL;
  if (e->is_channel) {
    atomic_init(&e->channel.state, 0u);
    arts_mpsc_init(&e->channel.ops);
    e->channel.waiting_head = e->channel.waiting_tail = NULL;
  } else {
    uint64_t state;
    memcpy(&state, image + offsetof(struct arts_event_s, simple.state),
           sizeof(state));
    atomic_init(&e->simple.state, state);
    arts_lf_stack_init(&e->simple.deps_stack);
  }

  arts_sched_fuzz_point(); /* widen the empty-seen<->install window */
  arts_shared_ptr_t cb = arts_route_table_make_handle(e, guid, ARTS_GUID_EVENT);
  e->self_cb = cb;
  arts_shared_ptr_t mine = arts_shared_copy(cb);
  bool installed = arts_route_table_install_handle_into(slot, cb, guid);
  /* The install's drain may already have retired the event: released
   * without another read of it. */
  arts_shared_release(&mine);
  if (installed) {
    return;
  }
  e->self_cb = NULL;
  arts_shared_abandon(&cb);
  event_free_typed(e);
  arts_ooo_dispatch_or_defer_guid(guid, OOO_EVENT_CREATE, args_v,
                                  (uint32_t)(sizeof(*a) + a->size));
}

void arts_send_event_destroy(arts_guid_t guid) {
  unsigned int rank = arts_guid_get_rank(guid);
  struct arts_msg_guid_only_packet_s packet;
  packet.guid = guid;
  arts_fill_packet_header(&packet.header, sizeof(packet), MSG_EVENT_DESTROY);
  arts_transport_send_async((int)rank, (char *)&packet, sizeof(packet));
}

void arts_send_event_satisfy_slot(arts_guid_t event_guid, arts_guid_t data_guid,
                                  uint32_t slot) {
  struct arts_msg_event_satisfy_slot_packet_s packet;
  packet.event = event_guid;
  packet.db = data_guid;
  packet.slot = slot;
  arts_fill_packet_header(&packet.header, sizeof(packet),
                          MSG_EVENT_SATISFY_SLOT);
  arts_transport_send_async((int)arts_guid_get_rank(event_guid),
                            (char *)&packet, sizeof(packet));
}
