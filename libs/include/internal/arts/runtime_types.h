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
#ifndef ARTS_RUNTIME_TYPES_H
#define ARTS_RUNTIME_TYPES_H
#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file rt.h
 * @brief Internal structures for the ARTS runtime.
 *
 * This header defines internal types used by the runtime implementation:
 * EDT and DataBlock descriptors, event structures, and termination-detection
 * state.  Public types (arts_guid_t, arts_guid_kind_t, etc.) live in arts.h.
 *
 * @note This is an internal header.  User code should include @c arts.h.
 */

#include "arts.h"

#include "arts/defs.h"
/* DB-coherence layout types (arts_db_s / arts_db_cache_s / buffer / home)
 * live in the coherence module's own header; pulled in here so every
 * includer of runtime_types.h sees the DB types. */
#include "arts/coherence/types.h"
#include "arts/idle_cause.h"
#include "arts/utils/lockfree_lifo.h" /* arts_lf_stack_t (event simple deps) */
#include "arts/utils/mpsc.h"          /* arts_mpsc_t (event channel) */
#include "arts/utils/shared.h"        /* arts_shared_ptr_t (EDT runnable ref) */
#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

/* ========================================================================= */
/** @defgroup internal_structs Internal Runtime Structures
 *  These structures are exposed for layout visibility but are managed
 *  entirely by the runtime.  User code should not manipulate them directly.
 *  @{ */

struct arts_edt_queue_s; /* arts/edt_queue.h */

/** The bits of an EDT's @c move byte. */
enum {
  ARTS_EDT_MOVE_PINNED = 0x1,   /**< Never leaves its rank. */
  ARTS_EDT_MOVE_GIVEN = 0x2,    /**< Was given away once; moves no more. */
  ARTS_EDT_MOVE_MAIN = 0x4,     /**< main_edt: its body counts in no sum. */
  ARTS_EDT_MOVE_FROM_AWAY = 0x8 /**< Created for a rank other than its
                                     creator's. */
};

/** Internal EDT descriptor. */
struct arts_edt_s {
  arts_edt_t func_ptr; /**< User function to execute. */
  uint32_t paramc;     /**< Number of static parameters. */
  uint32_t depc;       /**< Number of dependency slots. */
  /* The EDT's own GUID.  Unlike DB/Event (reached by a route_table lookup
   * whose key already IS the GUID, or by a held reference), an EDT is
   * dispatched by raw pointer through the lock-free work-stealing deques — at
   * dispatch there is no key and no handler args, so the GUID must travel
   * inside the struct.  This is a load-bearing identity carrier, NOT a
   * redundant self-GUID: do not remove. */
  arts_guid_t guid;
  arts_guid_t group;                 /**< LATCH event for group tracking.
                                          NULL_GUID = no group.  Final
                                          before the EDT is installed: a
                                          destroy on another thread reads it
                                          from then on. */
  /** A counted reference to the event group names, homed on this rank,
   * or NULL (no group, a group its create could not resolve, or an image
   * received from another rank before its create body sets it).  Written only
   * before the EDT is installed, which orders it before every read; released
   * only by arts_edt_free, after the EDT's last count drops, whose acq_rel
   * decrement orders every read before it.  Every other access reads it under
   * a count on the EDT its frame already holds: the body, for the INCRs of the
   * members it creates; the completion and a destroy in place of one, for the
   * DECR.  So even a destroy racing the completion never frees the reference
   * under a frame still using it. */
  arts_shared_ptr_t group_ref;
  arts_guid_t completion_event;      /**< Per-EDT result channel.
                                          NULL_GUID = none.  The run path
                                          satisfies this event with result
                                          after the EDT's data-block releases.
                                          Never inherited (unlike group). */
  arts_guid_t result;                /**< Result GUID the body registered via
                                          arts_edt_set_result (NULL_GUID if
                                          none); payload of completion_event. */
  arts_edt_types_t edt_type;         /**< EDT subtype (DEFAULT=CPU, GPU). */
  /** Dependences not yet satisfied; set by the creation to the count it left
   * open, before the EDT is installed, and carried so in the image a remote
   * creation ships.  Every satisfier writes its slot, then decrements
   * acq_rel: the release publishes the slot, the decrement that reaches 0
   * acquires all of them before the acquire phase (the create body's writes,
   * the slots the creation satisfied among them, precede the install that
   * publishes the EDT to every satisfier).  An EDT whose creation left none
   * open is readied by its create body and never decrements it.  Other reads
   * carry only the value. */
  _Atomic(unsigned int) depc_needed;
  uint32_t rw_cursor;  /**< Index into rw_sorted up to which the EDT's
                            serialized deps have been *secured*: resolved
                            locally, or woken by the grant or reply that
                            resolves them once the slot's bytes are published
                            to the EDT. */
  /** This EDT's level in the creation tree: 0 for an EDT created while none
   *  runs on the creating thread; otherwise its creator's when the creation
   *  set the hint's same_depth, and its creator's plus one, stopping at
   *  UINT32_MAX - 1, when it did not.  Written by the creating thread before
   *  the install publishes the EDT, or carried in the image a remote creation
   *  ships; read only by the thread that runs the EDT's body, at its own
   *  creations, and copied with the image. */
  uint32_t depth;
  uint32_t *rw_sorted; /**< The serialized walk: the slots that own an
                            acquisition the protocol serializes
                            (arts_db_acquire_is_serialized: RW on the arms that
                            make a write wait, RO only on an arm that says so),
                            by their blocks' starts, then ARTS_DEP_WALK_END;
                            empty where the EDT has no such slot, and empty
                            or NULL where the protocol serializes nothing;
                            NULL until the acquire phase begins.
                            Decided ONCE, when the phase begins and before
                            anything fires (arts_dep_sort_and_classify), a pure
                            function of depv, which is fixed once the EDT is
                            ready; consumed by rw_fire_from_cursor /
                            arts_db_rw_secure / arts_db_acquire_resolved.  It
                            shares the acquire record's allocation (dep_acq)
                            and goes with it. */
  /** The acquire phase's per-slot record (struct arts_dep_acq_s, one per
   * dependence slot), allocated zero-filled when the phase begins and freed
   * with the EDT; NULL before. */
  struct arts_dep_acq_s *dep_acq;
  /** Dependences whose data is not yet resolved at this rank, plus one per
   * frame still touching the acquire state (the walk's bias, a resume
   * entry).  Set once, by a relaxed store of 1 + n (the walk's bias and the
   * n acquisitions) when the acquire phase begins, before anything can reach
   * the EDT; an EDT with nothing to acquire never touches it.  Every frame
   * decrements acq_rel after its slot work (the record, buffer refs, pins,
   * the cursor): the decrement that reaches 0 acquires all of it, hands the
   * resolved slots to depv and schedules the EDT.  Increments are taken while
   * the count is above zero. */
  _Atomic(unsigned int) acquire_remaining;
  unsigned int invalidate_count; /**< Outstanding cache invalidations of a GPU
                                      wrapper EDT: set while it is private,
                                      cleared after its host function, which
                                      the stream orders after every read. */
  /* The EDT's queue (arts/edt_queue.h): NULL until its first cut, then the
   * block that holds its operations parked behind its open cuts, freed with
   * the EDT.  Written by the frame that installs an EDT that moved here, before
   * the EDT is queued, whose last account and push order it before the body;
   * otherwise only by the thread that runs the EDT's body and then
   * its end, which reads it to ask each operation's admission; read also by
   * arts_edt_free, on the thread that drops the EDT's last count.  The write
   * is made before the END claim, whose put-down drops the runnable-phase
   * reference, and every count's decrement is acq_rel, so it is ordered before
   * that read.  An image received from another rank starts with NULL. */
  struct arts_edt_queue_s *q;
  /* Non-owning alias to this EDT's own route-table control block, armed
   * before the install publishes the EDT, so before it can become runnable;
   * cleared on a lost install, and NULL in an EDT built from a received
   * image until its create body arms it.  Ordered by the install that
   * publishes the EDT.  An EDT is dispatched by raw pointer through the
   * lock-free deques and is held by raw pointer across asynchronous
   * coherence park/resume, so nothing on those paths can recover a control
   * block to ref-count.  This alias lets the runnable-phase code take an
   * owning ref (arts_shared_copy at the ready transition, released at run
   * completion) that keeps the EDT alive even after a concurrent destroy has
   * CAS-detached the route slot, and lets a holder retire the installed EDT
   * through it (arts_ooo_retire).  It holds NO strong count itself (that
   * would be a self-cycle that never frees): the deleter runs before the cb
   * is freed, so the pointer is valid while any count is held, and copies
   * are only ever taken under another count. */
  arts_shared_ptr_t self_cb;
  /* From here on the members fill the prefix's padding: 8 bytes, 2, 1, the
   * one that only some counter sets have, and 4. */
  union {
    /* The EDT's place in its worker's queue (arts_worker_queue_t) while it is
     * runnable and named a worker; unused in any other EDT and at any other
     * time.  An EDT becomes runnable once, so it is linked at most once.  The
     * queue's own order: written by the thread that makes the EDT runnable and
     * by the next push, taken by the named worker, after whose pop no thread
     * touches it. */
    arts_lf_link_t worker_link;
    /* Of a given EDT (ARTS_EDT_MOVE_GIVEN), which names no worker: when this
     * rank asked for it, in ticks of ARTS_STEAL_TICK_NS.  Written by the frame
     * that installs the EDT, before its last account; read by the thread that
     * makes it runnable. */
    uint32_t asked;
  };
  /* The worker that runs the body, plus one; 0: any.  Written by the creating
   * thread before the install publishes the EDT, or carried in the image a
   * remote creation ships; constant from then on, and read by the thread that
   * makes the EDT runnable. */
  uint16_t worker;
  /* ARTS_EDT_MOVE_* bits, all clear where the run moves no EDT between ranks
   * (arts_node_info.edt_steal).  Set by the creation, FROM_AWAY by the home
   * when the image arrives; a given EDT's image carries GIVEN and no FROM_AWAY.
   * Constant from the install on. */
  uint8_t move;
#if ARTS_IDLE_CAUSED
  /* What the EDT waited for last (arts/idle_cause.h): written once, by the
   * thread that makes it runnable, before the push that publishes it to the
   * workers, and read by the one that takes it. */
  uint8_t idle_cause;
#endif
  /* The kind the creation's hint gave, 0 for none.  Written by the creating
   * thread before the install publishes the EDT, or carried in the image a
   * remote creation ships. */
  uint32_t id;
} ARTS_ALIGNED_MAX;

/* A worker's number is below this, so `worker`, the number plus one, holds
 * it. */
#define ARTS_EDT_WORKER_LIMIT UINT16_MAX
static_assert(ARTS_EDT_WORKER_LIMIT <=
                  (1ull << (8 * sizeof(((struct arts_edt_s *)0)->worker))) - 1,
              "an EDT's worker holds every worker number plus one");

/* Total allocation size of an EDT = struct + trailing [paramv | depv].
 * Computed from paramc/depc; no separate object header stores it. */
static inline uint64_t arts_edt_total_size(const struct arts_edt_s *edt) {
  return sizeof(struct arts_edt_s) +
         ((uint64_t)edt->paramc * sizeof(uint64_t)) +
         ((uint64_t)edt->depc * sizeof(arts_edt_dep_t));
}

/** Forward-declared dep node (definition in arts/event.h). */
struct arts_event_dep_s;

/** Internal event descriptor — single generic type, hint-driven behavior.
 *  The `is_channel` discriminator selects which union arm is active.
 *
 *  Non-CHANNEL semantics (`is_channel == 0`):
 *    - The latch decrements per LATCH_DECR satisfy and increments per
 *      LATCH_INCR satisfy; the event fires when a decrement brings it to
 *      exactly 0, never at creation and never on an increment.
 *    - Fire is a state transition (moves `state` to FIRED, publishes `data`,
 *      drains `deps_stack`): the event lingers to serve late binders until it
 *      is reclaimed, by `arts_event_destroy`, at the fire when `auto_destroy`,
 *      or when a `counted` `nb_deps` reaches zero.  Over-satisfy past the fire
 *      is silently absorbed.
 *
 *  CHANNEL semantics (`is_channel == 1`):
 *    - One arrival queue holds every satisfy, dependence and try in arrival
 *      order.
 *    - One count of the queued operations is also the role: whoever holds
 *      it while it is non-zero decides the queue's nodes, in order.
 *    - The waiting side (unmatched satisfies or unmatched dependences) is
 *      the role holder's alone.
 *    - No auto-destroy; only explicit `arts_event_destroy`. */
struct arts_event_s {
  uint8_t is_channel; /* discriminator: 0=simple, 1=channel */
  /* Non-owning alias to the control block this event is installed with,
   * armed right after the cb is made and before the install publishes the
   * event, cleared on a lost install that abandons that cb, and NULL in an
   * event built from a received image until its create body arms it.
   * Ordered by the install that publishes the event.  It holds no count:
   * the deleter runs before the cb is freed, so it is valid while any count
   * on the event is held, and a frame holding one upgrades with
   * arts_shared_copy or, once the event is installed, retires it through it
   * (arts_ooo_retire). */
  arts_shared_ptr_t self_cb;

  union {
    struct {
      /* The whole destroy predicate in ONE word — see event_arbiter.c.  Kept
       * apart, its axes are a Dekker pair: each participant writes one and
       * reads the other, and without a StoreLoad fence on both sides they miss
       * each other and the event is never reclaimed.  Packed, one CAS moves an
       * axis and observes the rest, and the decision is bound to the atom that
       * causes it. */
      /* [destroyed:1|fire_st:2|nb_deps:29|latch:32].  Committed only by a CAS
       * (acq_rel, from an acquire load) through event_compute_next; a
       * non-counted event's ADD_DEP, which the decider never lets change the
       * word, decides from an acquire load instead.  The FIRING->FIRED CAS
       * releases `data`, which the IDLE->FIRING winner writes in between; an
       * acquire load that reads FIRED takes it. */
      _Atomic(uint64_t) state;
      /* Immutable after creation, so they race with nothing and enter the
       * decider as arguments rather than living in the word. */
      uint8_t counted;      /* nb_deps is a declared consumer count */
      uint8_t auto_destroy; /* destroy on fire, consumers ignored */
      uint8_t discard_data; /* publish no payload */
      arts_guid_t data;           /* last satisfy data; late binders read */
      arts_lf_stack_t deps_stack; /* Treiber stack of pending consumers */
    } simple;
    struct {
      /* The pushes on `ops` that were counted and that no holder has
       * subtracted yet.  A count is not tied to its own node: a holder's view
       * of n entitles it to the n oldest nodes on `ops`.  While the event is
       * live only acq_rel RMWs touch the word: a producer's fetch_add takes
       * the role when it reads 0; the holder's fetch_sub of the pops it
       * decided keeps the role iff its result is non-zero.  So the role is
       * held exactly while the count is non-zero, and this RMW chain orders
       * `ops`' consumer-owned tail and the waiting side before the next
       * holder's pops; a node's push reaches whichever holder pops it by the
       * link's release and the pop's acquire.  The deleter's Debug check and
       * the teardown walk read it relaxed, after every handler. */
      _Atomic(uint64_t) state;
      arts_mpsc_t ops; /* satisfies, dependences and tries, in arrival order */
      /* The waiting side, oldest first: all satisfies or all dependences,
       * never a try.  Plain, touched only by the role holder and ordered by
       * `state`; the deleter and the teardown walk read it after every
       * handler. */
      arts_lf_link_t *waiting_head;
      arts_lf_link_t *waiting_tail;
    } channel;
  };
} ARTS_ALIGNED_MAX;

/** @} */ /* end internal_structs */

/* ========================================================================= */
#ifdef __cplusplus
}
#endif

#endif /* ARTS_RUNTIME_TYPES_H */
