/* SPDX-License-Identifier: Apache-2.0
 *
 * RETAIN's half of the migrating grant.
 *
 * An unasked holder keeps the grant forever.  Every hand-over is therefore
 * demand-driven and home-initiated: a queued request opens a revocation round,
 * the round's INVALIDATE names the next owner, the holder ships owner->owner,
 * and at the home's CONFIRM the baton holder either revokes again for the
 * next queued requester or puts the baton down.  Nothing a holder does at
 * its own idle edge is visible to the home — its release only decrements, and
 * ships only where a round has already named a target.
 *
 * Both read sources link this TU.  A round starts, advances and ends in one
 * function: under OWNER the CONFIRM first tries to name the next target
 * on its CONFIRM_ACK, and comes here only when it found none.
 *
 * The right can also leave a holder with an EDT that moves, unasked, and the
 * home learns it later.  So one order is out for a block at a time, and it
 * ends in one of three ways: as a ship; as a TURN_OVER, where it names the
 * holder itself; or, where the right had left, back at the home, which keeps
 * it until it is told of a newer holder than the one the order was sent to.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/counter/Preamble.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"

#ifdef ARTS_DEBUG_INJECTION
/* Defined once per cell by its retention's half, which every unit that runs
 * the grant plane links (coherence.h). */
void (*arts_db_grant_step_hook)(arts_guid_t db, unsigned int step,
                                uint64_t value) = NULL;
#endif

/* ===== Home: a request arrived ========================================= */

void arts_db_grant_request_arrived(struct arts_db_cache_s *cache,
                                   struct arts_db_s *db,
                                   unsigned int requester) {
  (void)requester;
  /* Same-word pairing with the holder's put-down (arts_db_grant_advance):
   * this claim follows the caller's push, so a holder whose put-down meets it
   * looks at the FIFO again, and a claim that reads 0 serves itself. */
  if (atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) ==
      0u) {
    /* The tenure's count, under the request handler's own: the CONFIRMs of
     * the tenure's transfers reach the home through its token, and the
     * put-down that ends the tenure drops it. */
    arts_db_axis_take(db);
    arts_db_grant_advance(cache, db, false, 1u);
  }
}

/* ===== Home: the baton holder serves or puts the baton down ============= */

/* The baton holder's look: true, `o` is the next order (its number still to
 * come); false, the baton is down and the tenure over, so the caller touches
 * nothing more. */
static bool home_next(struct arts_db_s *db, bool looked, uint64_t seen,
                      struct arts_db_grant_invalidate_args_s *o) {
  o->db_guid = db->cache.db_guid;
  o->new_owner_have = ARTS_GRANT_VERSION_NONE;
  o->new_owner_token = 0u;
  o->home_token = arts_db_token(db);
  bool got =
      !looked && arts_home_grantreq_queue_pop_linked(
                     &db->pending_rw, &o->new_owner_rank, &o->new_owner_rdzv,
                     &o->new_owner_have, &o->new_owner_token);
  while (!got) {
    arts_sched_fuzz_point(); /* widen the look<->put-down window */
    /* Same-word pairing with every claim (arts_db_grant_request_arrived):
     * a claim made since `seen` makes this CAS fail, and its acquire failure
     * order takes that claimant's push for the next look. */
    if (atomic_compare_exchange_strong_explicit(&db->grant_baton, &seen, 0u,
                                                memory_order_acq_rel,
                                                memory_order_acquire)) {
      arts_db_axis_drop(db, 1u); /* the tenure ends; nothing after it */
      return false;
    }
    INCREMENT_NUM_GRANT_BATON_RECLAIM_BY(1);
    got = arts_home_grantreq_queue_pop_linked(
        &db->pending_rw, &o->new_owner_rank, &o->new_owner_rdzv,
        &o->new_owner_have, &o->new_owner_token);
  }
  atomic_store_explicit(&db->pending_install_owner, o->new_owner_rank,
                        memory_order_relaxed);
  return true;
}

/* The order goes to the rank rw_holder names: a new owner, which the home
 * names at its CONFIRM, after its install, or the creator, which it names at
 * the create's arrival, after the creator's install.  It serves a request
 * that names the block, and the name reaches no requester before the create
 * returned it to the creator, which installs first; so the holder's cache is
 * installed when the order arrives, and it is never deferred.
 *
 * The holder can be the requester itself, where a right that reached a rank
 * with an EDT meets the request that rank had sent before: the order then
 * ends there as a turn over.  And the right can have left the rank named
 * here: the order then comes back.
 *
 * True: the holder is this rank, and the caller carries `o` out. */
static bool home_send(struct arts_db_s *db,
                      struct arts_db_grant_invalidate_args_s *o) {
  unsigned int name =
      atomic_load_explicit(&db->rw_holder, memory_order_acquire);
  o->number = arts_db_holder_number(name);
  return !arts_send_db_grant_invalidate(db, name, o->new_owner_rank,
                                        &o->new_owner_rdzv, o->new_owner_have,
                                        o->new_owner_token);
}

static void home_carry(struct arts_db_s *db,
                       struct arts_db_grant_invalidate_args_s *o);

void arts_db_grant_advance(struct arts_db_cache_s *cache, struct arts_db_s *db,
                           bool looked, uint64_t seen) {
  (void)cache;
  struct arts_db_grant_invalidate_args_s o;
  if (home_next(db, looked, seen, &o) && home_send(db, &o)) {
    home_carry(db, &o);
  }
}

/* ===== Home: the holder's name and the kept order ======================= */

bool arts_db_holder_advance(struct arts_db_s *db, unsigned int rank,
                            unsigned int number) {
  /* The test and the write are one step: a plain store after the test would
   * put an older name over a newer one that came between. */
  unsigned int cur = atomic_load_explicit(&db->rw_holder, memory_order_acquire);
  do {
    if (!arts_tenure_newer(number, arts_db_holder_number(cur))) {
      return false;
    }
    arts_sched_fuzz_point(); /* widen the test<->write window */
  } while (!atomic_compare_exchange_strong_explicit(
      &db->rw_holder, &cur, arts_db_holder_word(rank, number),
      memory_order_acq_rel, memory_order_acquire));
  return true;
}

bool arts_db_holder_confirm(struct arts_db_s *db, unsigned int rank,
                            unsigned int number) {
  /* The tenure that shipped the right was named before it could: by its own
   * CONFIRM, which the baton waits for, or by MOVED, whose answer opens its
   * word.  So the name still has the number before this one, or later moves
   * have written over it: any number of them but whole turns of the number,
   * which no message that carries one can tell. */
  const unsigned int before = (number - 1u) & ARTS_DB_HOLDER_NUMBER_MASK;
  unsigned int cur = atomic_load_explicit(&db->rw_holder, memory_order_acquire);
  while (arts_db_holder_number(cur) == before) {
    arts_sched_fuzz_point(); /* widen the test<->write window */
    if (atomic_compare_exchange_strong_explicit(
            &db->rw_holder, &cur, arts_db_holder_word(rank, number),
            memory_order_acq_rel, memory_order_acquire)) {
      return true;
    }
  }
  return false;
}

/* Takes what is in the slot: true, `o` is that order. */
static bool home_take_kept(struct arts_db_s *db,
                           struct arts_db_grant_invalidate_args_s *o) {
  /* Same-word pairing with the store of a returned order (home_keep): an
   * exchange whatever the slot holds, its release after MOVED's name, so an
   * order this one misses is stored after it by a frame that then reads that
   * name. */
  struct arts_db_kept_order_s *k = atomic_exchange_explicit(
      &db->kept_order, (struct arts_db_kept_order_s *)NULL,
      memory_order_acq_rel);
  if (k == NULL) {
    return false;
  }
  *o = (struct arts_db_grant_invalidate_args_s){
      .db_guid = db->cache.db_guid,
      .new_owner_rank = k->new_owner,
      .new_owner_rdzv = k->rdzv,
      .new_owner_have = k->have,
      .new_owner_token = k->token,
      .home_token = arts_db_token(db),
      .number = k->number,
  };
  arts_free(k);
  return true;
}

/* Keeps an order that came back.  True: the name has moved, and `o` is what
 * this frame took from the slot to send on, this order or a later one.  False:
 * another frame takes it, or the tenure is over; touch nothing more. */
static bool home_keep(struct arts_db_s *db,
                      struct arts_db_grant_invalidate_args_s *o) {
  if (arts_db_token_retired(db, o->db_guid)) {
    /* Outside the destroy contract: the order's writers are never served. */
    arts_db_grant_end_tenure(db);
    return false;
  }
  /* The order ends the tenure where another frame sends it on. */
  arts_db_axis_take(db);
  unsigned int number = o->number;
  struct arts_db_kept_order_s *k =
      (struct arts_db_kept_order_s *)arts_malloc(sizeof(*k));
  k->new_owner = o->new_owner_rank;
  k->number = number;
  k->rdzv = o->new_owner_rdzv;
  k->have = o->new_owner_have;
  k->token = o->new_owner_token;
  struct arts_db_kept_order_s *was =
      atomic_exchange_explicit(&db->kept_order, k, memory_order_acq_rel);
  assert(was == NULL && "a block has one order out");
  (void)was;
  ARTS_DB_GRANT_STEP(db->cache.db_guid, KEPT, number);
  arts_sched_fuzz_point(); /* widen the store<->name window */
  /* Same-word pairing with home_take_kept: either that exchange takes the
   * order, or this load reads the name written before it. */
  bool moved = arts_db_holder_number(atomic_load_explicit(
                   &db->rw_holder, memory_order_acquire)) != number &&
               home_take_kept(db, o);
  arts_db_axis_drop(db, 1u);
  return moved;
}

void arts_db_kept_order_drain(struct arts_db_s *db) {
  struct arts_db_grant_invalidate_args_s o;
  if (home_take_kept(db, &o) && home_send(db, &o)) {
    home_carry(db, &o);
  }
}

static void order_back_packet(struct arts_db_s *db,
                              const struct arts_db_grant_invalidate_args_s *a,
                              struct arts_msg_order_back_packet_s *p) {
  arts_fill_packet_header(&p->header, sizeof(*p), MSG_DB_ORDER_BACK);
  p->header.rank = arts_global_rank_id;
  p->db_guid = db->cache.db_guid;
  p->new_owner = a->new_owner_rank;
  p->number = a->number;
  p->rdzv.addr = a->new_owner_rdzv.addr;
  p->rdzv.key = a->new_owner_rdzv.key;
  p->rdzv.txid = a->new_owner_rdzv.txid;
  p->rdzv.cookie = a->new_owner_rdzv.cookie;
  p->have = a->new_owner_have;
  p->token = a->new_owner_token;
  p->home_token = a->home_token;
}

static void turn_over_packet(struct arts_db_s *db, uint64_t home_token,
                             struct arts_msg_turn_over_packet_s *p) {
  arts_fill_packet_header(&p->header, sizeof(*p), MSG_DB_TURN_OVER);
  p->header.rank = arts_global_rank_id;
  p->db_guid = db->cache.db_guid;
  p->home_token = home_token;
}

void arts_handler_db_order_back(const struct arts_msg_order_back_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->home_token, p->db_guid);
  struct arts_db_grant_invalidate_args_s o = {
      .db_guid = p->db_guid,
      .new_owner_rank = p->new_owner,
      .new_owner_rdzv = {.addr = p->rdzv.addr,
                         .key = p->rdzv.key,
                         .txid = p->rdzv.txid,
                         .cookie = p->rdzv.cookie},
      .new_owner_have = p->have,
      .new_owner_token = p->token,
      .home_token = p->home_token,
      .number = p->number,
  };
  if (home_keep(db, &o) && home_send(db, &o)) {
    home_carry(db, &o);
  }
}

/* The holder's own request is answered: the round is over, and the baton's
 * holder goes on.  Nothing gates on this message, so it can trail the block's
 * teardown: the woken writers may run, release, and be followed by the
 * destroy before it lands. */
void arts_handler_db_turn_over(const struct arts_msg_turn_over_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->home_token, p->db_guid);
  if (arts_db_token_retired(db, p->db_guid)) {
    arts_db_grant_end_tenure(db);
    return;
  }
  /* The claim count is read before the look (evaluated before the call); the
   * tenure's count may go inside, so nothing follows. */
  arts_db_grant_advance(
      &db->cache, db, false,
      atomic_load_explicit(&db->grant_baton, memory_order_acquire));
}

void arts_send_db_turn_over(struct arts_db_s *db, uint64_t home_token) {
  unsigned int home_rank = arts_guid_get_rank(db->cache.db_guid);
  struct arts_msg_turn_over_packet_s p;
  turn_over_packet(db, home_token, &p);
  if (home_rank == arts_global_rank_id) {
    if (!arts_dispatch_put_aside(&p.header)) {
      arts_handler_db_turn_over(&p);
    }
    return;
  }
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

/* The last message of a round (the CONFIRM, the TURN_OVER or an order that came
 * back) whose home was torn down meanwhile: where nothing gates on it, the
 * holder's writers may run, release, and be followed by the destroy before it
 * lands.  The tenure ends here with nothing popped, since a teardown serves
 * nothing (outside the destroy contract a request can still be queued; it
 * goes with the descriptor).  The exchange is the put-down's RMW, so a claim
 * that came in meanwhile reads either the held count, whose request is then
 * the teardown's, or 0, and holds a tenure of its own. */
void arts_db_grant_end_tenure(struct arts_db_s *db) {
  (void)atomic_exchange_explicit(&db->grant_baton, 0u, memory_order_acq_rel);
  arts_db_axis_drop(db, 1u);
}

/* A grant is never handed back unasked here, so there is nothing to claim or
 * to carry: every release takes the ordinary count-dropping edge, and a
 * home-bound publish carries payload alone. */
bool arts_db_grant_release_claim(struct arts_db_cache_s *cache,
                                 bool will_publish) {
  (void)cache;
  (void)will_publish;
  return false;
}

#ifdef ARTS_READ_SOURCE_HOME
/* A queued release record's acknowledged phase: the ordinary count-dropping
 * edge, with the ship its zero edge owes; nothing is ever handed back, so the
 * record has no further phase. */
bool arts_db_grant_release_acked(struct arts_db_cache_s *cache,
                                 struct arts_cut_s *cut) {
  (void)cut;
  arts_db_grant_release_commit(cache);
  return false;
}
#endif

/* A payload leg moves no right here, so its landing has nothing of the grant
 * to check. */
void arts_db_grant_leg_landed(struct arts_db_s *db) { (void)db; }

/* The shared publish paths ask the home to accept a hand-back that rode a
 * release.  No release here carries one, so the flag they unwrap is never
 * set and this is the arm's answer to a question it never gets asked. */
void arts_db_grant_return_arrived(
    struct arts_db_s *db, unsigned int returner,
    const struct arts_db_grant_return_reply_s *reply) {
  (void)db;
  (void)returner;
  (void)reply;
}

/* ===== Holder: the word's possession-setting and count-dropping edges ==== */

void arts_db_grant_install(struct arts_db_cache_s *cache) {
  /* The right + the drain guard, single op.  Release: the installed buffer
   * and the learned size go with the right. */
  atomic_fetch_add_explicit(&cache->writer_count, ARTS_GRANT_SEED_HOLDING,
                            memory_order_acq_rel);
}

/* ===== Holder: the home's order ========================================= */

/* How an order ends on the rank it was sent to. */
enum order_end_e {
  ORDER_TAKEN,   /* noted, or shipped: its end is a CONFIRM */
  ORDER_REFUSED, /* no right here, nothing noted: it goes back to the home */
  ORDER_TURNED,  /* the holder's own: its writers are awake, its request's count
                    is still to drop, and the round is over */
};

static enum order_end_e
order_carry_out(struct arts_db_s *db,
                const struct arts_db_grant_invalidate_args_s *a) {
  struct arts_db_cache_s *cache = &db->cache;
  const bool mine = a->new_owner_rank == arts_global_rank_id;
  bool noted = false;
  unsigned int cur =
      atomic_load_explicit(&cache->writer_count, memory_order_acquire);
  for (;;) {
    /* This rank's own request, and writers may join the word: a hold for this
     * frame, and nothing is noted.  An order for this rank on a closed word is
     * noted like any other, and met by whoever opens it (arts_db_grant_reopen)
     * or goes with the EDT that closed it. */
    const bool joins =
        mine && ARTS_GRANT_OWN_OF(cur) && (cur & ARTS_GRANT_CLOSED) == 0u;
    if (!joins && !noted && (!mine || ARTS_GRANT_OWN_OF(cur))) {
      /* The next owner is stored BEFORE the right goes off the word: whichever
       * step leaves the word 0 (the one below, or a concurrent last release)
       * acquires that store and ships to it.  One order is out for a block, so
       * these plain fields have no other writer. */
      cache->incoming_new_owner_rdzv = a->new_owner_rdzv;
      cache->incoming_new_owner_have = a->new_owner_have;
      cache->incoming_new_owner_token = a->new_owner_token;
      cache->incoming_new_owner_home_token = a->home_token;
      cache->incoming_new_owner = a->new_owner_rank;
      noted = true;
      ARTS_DB_GRANT_STEP(cache->db_guid, NOTED, a->number);
      arts_sched_fuzz_point(); /* widen the note<->word window */
      cur = atomic_load_explicit(&cache->writer_count, memory_order_acquire);
      continue;
    }
    if (!ARTS_GRANT_OWN_OF(cur)) {
      /* The right left before the order came.  The note goes BEFORE the order:
       * once the home has it back, a later order can reach this rank, with a
       * right that came here again. */
      assert(ARTS_GRANT_COUNT_OF(cur) == 0u && "a holder has one order");
#ifndef NDEBUG
      /* The home named this rank for the tenure the order names, so that tenure
       * began here, and with one order out only a move ends it.  Its mark, or a
       * later tenure's number, was written before the step that `cur` read, or
       * a later one.  Later is told by serial comparison: right while the order
       * trails by fewer than 2^14 tenures. */
      const unsigned int tenure =
          atomic_load_explicit(&cache->tenure, memory_order_relaxed);
      const unsigned int here = tenure & ARTS_DB_HOLDER_NUMBER_MASK;
      assert((here == a->number ? (tenure & ARTS_DB_TENURE_LEFT) != 0u
                                : arts_tenure_newer(here, a->number)) &&
             "an order is refused only where its right left with an EDT");
#endif
      if (noted) {
        arts_db_grant_order_clear(cache);
      }
      return ORDER_REFUSED;
    }
    if (joins && noted) {
      /* Opened since the note. */
      arts_db_grant_order_clear(cache);
      noted = false;
    }
    assert((!joins || (cur & ARTS_GRANT_UNCONFIRMED) == 0u) &&
           "a rank's own request is answered on a confirmed right");
    unsigned int next = joins ? cur + 1u : cur - ARTS_GRANT_OWN;
    arts_sched_fuzz_point(); /* widen the decision<->step window */
    if (!atomic_compare_exchange_strong_explicit(&cache->writer_count, &cur,
                                                 next, memory_order_acq_rel,
                                                 memory_order_acquire)) {
      continue;
    }
    if (joins) {
      arts_db_grant_wake_own(cache, &a->new_owner_rdzv);
      return ORDER_TURNED;
    }
    if (next == 0u) {
      /* No writer, and no guard of an install: this step is the zero edge.
       * An unconfirmed word is never 0, and the guard's removal at the
       * CONFIRM_ACK then owns the edge. */
      arts_db_grant_ship_pending(cache);
    }
    return ORDER_TAKEN;
  }
}

/* The home's order to itself, and every step that follows from it on this rank.
 * One returned order can lead to the next, and one turn over to the next, as
 * often as the right moves or this rank asks: so each step hands the next one
 * back here, and none calls it. */
static void home_carry(struct arts_db_s *db,
                       struct arts_db_grant_invalidate_args_s *o) {
  do {
    switch (order_carry_out(db, o)) {
    case ORDER_TAKEN:
      return;
    case ORDER_REFUSED: {
      struct arts_msg_order_back_packet_s p;
      order_back_packet(db, o, &p);
      if (arts_dispatch_put_aside(&p.header) || !home_keep(db, o)) {
        return;
      }
      break;
    }
    case ORDER_TURNED: {
      struct arts_msg_turn_over_packet_s p;
      turn_over_packet(db, o->home_token, &p);
      bool aside = arts_dispatch_put_aside(&p.header);
      /* The request's count; the tenure's keeps the descriptor. */
      arts_db_axis_drop(db, 1u);
      if (aside) {
        return;
      }
      if (arts_db_token_retired(db, o->db_guid)) {
        arts_db_grant_end_tenure(db);
        return;
      }
      if (!home_next(
              db, false,
              atomic_load_explicit(&db->grant_baton, memory_order_acquire),
              o)) {
        return;
      }
      break;
    }
    }
  } while (home_send(db, o));
}

void arts_db_grant_order(struct arts_db_s *db,
                         const struct arts_db_grant_invalidate_args_s *a) {
  unsigned int home_rank = arts_guid_get_rank(db->cache.db_guid);
  if (home_rank == arts_global_rank_id) {
    struct arts_db_grant_invalidate_args_s o = *a;
    home_carry(db, &o);
    return;
  }
  switch (order_carry_out(db, a)) {
  case ORDER_TAKEN:
    return;
  case ORDER_REFUSED: {
    struct arts_msg_order_back_packet_s p;
    order_back_packet(db, a, &p);
    arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
    return;
  }
  case ORDER_TURNED:
    arts_send_db_turn_over(db, a->home_token);
    arts_db_axis_drop(db, 1u); /* the request's count: the last access */
    return;
  }
}

/* The order as a message of its own.  item_v is the holder's db_s, held by the
 * wire dispatcher's resolution or, on a self-send, by the count its caller runs
 * under (arts_db_self_live).  The home names a rank only after that rank's
 * install, or, for the creator, at the create's arrival, which follows the
 * creator's install, so the descriptor is there; a cache destroyed outside the
 * contract ends the run on either path.  Under OWNER it can overtake the
 * CONFIRM_ACK of the holder's own grant. */
void arts_handler_db_grant_invalidate(void *item_v, void *args_v) {
  arts_db_grant_order((struct arts_db_s *)item_v,
                      (const struct arts_db_grant_invalidate_args_s *)args_v);
}

void arts_db_grant_release_commit(struct arts_db_cache_s *cache) {
  /* The word is exactly 0 after the last release once an INVALIDATE took the
   * right off it, and while the right may stay it never is. */
  unsigned int was =
      atomic_fetch_sub_explicit(&cache->writer_count, 1u, memory_order_acq_rel);
  assert(ARTS_GRANT_COUNT_OF(was) != 0u && (was & ARTS_GRANT_CLOSED) == 0u &&
         "a drop takes a counted hold off an open word");
  if (was == 1u && cache->incoming_new_owner != ARTS_NO_PENDING_OWNER) {
    /* An INVALIDATE published a transfer target while writers were live; this
     * (last) releaser is the unique actor that ships the owner→owner transfer.
     * Identical for home and non-home owners. */
    arts_db_grant_ship_pending(cache);
  }
}

unsigned int arts_db_grant_commit_drain(struct arts_db_cache_s *cache) {
  /* The commit's own hold stays on the word for the whole walk here: a
   * revocation can arrive at any moment and take the right off it, and the hold
   * is what stops that step reaching the edge while waiters are still being
   * counted in.  Every waiter's hold is added before any of them is woken. */
  arts_db_drain_pending_rw_after_grant(cache);
  return 0u;
}

void arts_db_grant_commit_finish(struct arts_db_cache_s *cache,
                                 unsigned int drained) {
  (void)drained;
  /* Drop the commit's hold.  If a next-round INVALIDATE already withdrew the
   * right and no local writer remains, we are the unique actor that ships
   * the next transfer. */
  unsigned int was =
      atomic_fetch_sub_explicit(&cache->writer_count, 1u, memory_order_acq_rel);
  assert(ARTS_GRANT_COUNT_OF(was) != 0u && (was & ARTS_GRANT_CLOSED) == 0u &&
         "a drop takes a counted hold off an open word");
  if (was == 1u && cache->incoming_new_owner != ARTS_NO_PENDING_OWNER) {
    arts_db_grant_ship_pending(cache);
  }
}
