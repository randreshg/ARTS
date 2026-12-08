/* SPDX-License-Identifier: Apache-2.0
 *
 * The PURGE retention's half of the migrating grant — the home hub.
 *
 * A holder gives the write right back the moment its last local writer
 * finishes, unasked.  The home therefore sends a holder nothing, ever: it
 * queues demand locally and hands the right out again from its own idle
 * state.  There is no revocation round, no notice to the current holder, and
 * no second decrementer of the holder's word — every transition of it is
 * committed by a single CAS on the rank that owns it.
 *
 * Nor does the holder owe the home anything but the hand-back.  The home's
 * directory is its own word: possession set means the right is here,
 * possession clear means one other rank has it, and that rank's hand-back is
 * the only event that can set it again.  A hand-back is sent
 * only after the holder installed and ran its writers, so it already says
 * everything an acknowledgement of the install could, and nothing has to
 * be told which rank holds the right.
 *
 * That leaves the home with two things to arbitrate and one place to do it.
 * The two are the request FIFO and a single-slot return latch; the one place
 * is THE TAIL below, entered under the serving baton from three points — a
 * return arrived, a request arriving at a home that holds the right, and the
 * home's own last writer finishing with a request queued.  The tail serves AT
 * MOST ONE grant to another rank before it tries to put the baton down: the
 * grant clears possession, so a second serve finds nothing to give until the
 * hand-back has been accepted, and the latch exists only for a hand-back that
 * arrives while another thread holds the baton.
 *
 * Everything hands off by an RMW or by ending in that tail.  Nothing here
 * publishes a fact and assumes a consumer: every claimant publishes before it
 * claims the baton, and the holder puts the baton down only from the claim
 * count it last looked behind (directory.h), so a queued request, a parked
 * return and the word's own possession edge are each somebody's obligation,
 * discharged exactly once.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/counter/Preamble.h"
#if ARTS_PUB_CUT
#include "arts/edt_queue.h" /* a hand-back's record in its EDT's queue */
#endif

#ifdef ARTS_DEBUG_INJECTION
/* Defined once per cell by its retention's half, which every unit that runs
 * the grant plane links (coherence.h). */
void (*arts_db_grant_step_hook)(arts_guid_t db, unsigned int step,
                                uint64_t value) = NULL;
#endif

/* ===== The return wire =================================================== */

#if ARTS_PUB_CUT
/* Holder → home: "I am done; the right is yours again."  Data-less by
 * construction — the write-through publish that preceded this release already
 * put the bytes at the home, and a release with no buffer wrote none.  The
 * releasing EDT's later synchronizing operations and its later operations on
 * the block wait behind a record until the home has applied it (see the
 * tail's `accept`), whose answer takes the record's unit.  The record is
 * `cut`, a release's publish record whose acknowledged phase this return
 * follows, re-charged here with this call's own unit and the answer's; or,
 * when `cut` is NULL, one this frame opens in the calling EDT's queue, for a
 * release that published nothing.  Returns true when the answer is still
 * owed: the record is no longer the caller's.  Only a rank other than the
 * home hands the right back, so this always crosses the wire. */
static bool send_grant_return(struct arts_db_cache_s *cache,
                              struct arts_cut_s *cut) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  INCREMENT_NUM_GRANT_PURGE_RETURN_BY(1);
  INCREMENT_NUM_PURGE_RETURN_BY(1);
  struct arts_msg_grant_return_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_RETURN);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  bool chained = cut != NULL;
  if (chained) {
    /* The record's previous phase took due to zero: this call's unit and
     * the answer's, before the send that lets the answer exist. */
    arts_cut_charge(cut, 2u);
  } else {
    cut = arts_edt_queue_open_frame_cut(db_guid, ARTS_CUT_GRANT_RETURN);
    arts_cut_charge(cut, 1u); /* the answer's, before the send */
  }
  p.cut = (uint64_t)(uintptr_t)cut;
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  if (!arts_cut_frame_drop(cut)) {
    return true;
  }
  /* The answer came first.  A record of its own holds nothing, so its end
   * is the close alone; a chained one's caller ends it. */
  if (!chained) {
    arts_edt_queue_continue(cut, NULL);
  }
  return false;
}
#else
/* Holder → home: "I am done; the right is yours again."  Data-less by
 * construction — the write-through publish that preceded this release already
 * put the bytes at the home, and a release with no buffer wrote none.  The
 * sender blocks until the home has applied it (see the tail's `accept`).  Only
 * a rank other than the home hands the right back, so this always crosses the
 * wire. */
static void send_grant_return(struct arts_db_cache_s *cache) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  INCREMENT_NUM_GRANT_PURGE_RETURN_BY(1);
  INCREMENT_NUM_PURGE_RETURN_BY(1);
  struct arts_msg_grant_return_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_RETURN);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  /* In this frame: the acknowledgement takes its one unit, and the wait
   * returns only after that unit. */
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_GRANT_RETURN, false);
  arts_cut_charge(&cut, 1u);
  p.cut = (uint64_t)(uintptr_t)&cut;
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  if (!arts_cut_frame_drop(&cut)) {
    arts_db_await_ack(&cut);
  }
  arts_cut_close(&cut);
}
#endif /* ARTS_PUB_CUT */

/* ===== THE TAIL ========================================================== */

enum grant_tail_entry_e {
  GRANT_TAIL_SERVE,    /* the baton was just won with the home possessing */
  GRANT_TAIL_ACCEPT,   /* a return was latched and consumed by this caller */
  GRANT_TAIL_PUT_DOWN, /* the baton was won with nothing of its own to apply */
};

/* Whether the write right is at the home.  Once the descriptor is visible
 * the home's possession is cleared only by a serve and set only by an
 * accepted hand-back, both under the baton, so a baton holder reads it
 * stable; anyone else reads a snapshot and re-checks behind a fence. */
static bool grant_home_holds(struct arts_db_cache_s *cache) {
  return ARTS_GRANT_OWN_OF(
      atomic_load_explicit(&cache->writer_count, memory_order_acquire));
}

/* Entered only with the baton won: two holders would put two consumers on a
 * single-consumer FIFO.  `seen` is the claim count this holder has looked
 * behind; every way out puts the baton down by a CAS from it (directory.h),
 * so a claim made after a look always makes the holder look again. */
static void grant_tail(struct arts_db_s *db, enum grant_tail_entry_e entry,
                       unsigned int returner) {
  struct arts_db_cache_s *cache = &db->cache;
  const unsigned int home = arts_global_rank_id;
  uint64_t seen = 1u; /* the winning claim wrote 1 */
  unsigned int latched = returner;
  /* The home's own write requests this tail served: each serve's drain
   * closed one, and the tail drops their counts on its way out. */
  unsigned int served_self = 0u;

  if (entry == GRANT_TAIL_ACCEPT) {
    goto accept;
  }
  if (entry == GRANT_TAIL_PUT_DOWN) {
    goto put_down;
  }

serve: {
  unsigned int front;
  struct arts_rdzv_landing_s front_rdzv;
  /* The front's RANK is read before any claim: a self front must never see
   * possession transiently cleared, because every concurrent home-local
   * acquirer would read that window as "no grant" and open its own request.
   * The peek is stable — popping is the baton holder's alone.  A front whose
   * producer has not linked it yet is not waited for: a producer that read
   * possession set claims after its link, so the put-down below fails and
   * the tail looks again, or its claim finds the baton free and it serves
   * itself; one that read possession clear claims nothing, and the accept
   * that sets possession again looks behind it. */
  if (arts_home_grantreq_queue_peek_linked(&db->pending_rw, &front, &front_rdzv,
                                           NULL, NULL) &&
      grant_home_holds(cache)) {
    if (front == home) {
      /* Nothing travels and nothing installs: the home already holds both the
       * right and the bytes, so the round completes here, synchronously. */
      unsigned int self_rank;
      struct arts_rdzv_landing_s self_rdzv;
      uint64_t self_token = 0u;
      (void)arts_home_grantreq_queue_pop_linked(&db->pending_rw, &self_rank,
                                                &self_rdzv, NULL, &self_token);
      assert(self_token == arts_db_token(db) &&
             "the home's own request names the home's descriptor");
      (void)self_token;
      if (self_rdzv.cookie != 0) {
        arts_db_buf_landing_return(
            (struct arts_db_buffer_s *)(uintptr_t)self_rdzv.cookie);
      }
      /* The drain takes the waiters, then releases the coalescing flag.  A
       * home writer that parks after the take is merged into the chain by
       * the drain's re-arm, or, winning the flag itself, re-tests the word,
       * finds the possession and serves itself. */
      uint8_t census = arts_db_census_serving(false);
      arts_db_drain_pending_rw_after_grant(cache);
      arts_db_census_served(census);
      served_self++;
      /* Look again rather than put the baton down: whatever queued behind
       * the self front is served now, or left to the drained writers' idle
       * edge by the give-up below. */
      goto serve;
    }
    /* Remote front: claim the right away from the home in ONE CAS.  It is
     * what separates "the home can grant" from "home writers are live", where
     * it fails and the home's own release inherits the duty. */
    unsigned int idle = ARTS_GRANT_SEED_IDLE;
    if (atomic_compare_exchange_strong_explicit(&cache->writer_count, &idle, 0u,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
      unsigned int target;
      struct arts_rdzv_landing_s target_rdzv;
      uint64_t target_has = ARTS_GRANT_VERSION_NONE;
      uint64_t target_token = 0u;
      (void)arts_home_grantreq_queue_pop_linked(
          &db->pending_rw, &target, &target_rdzv, &target_has, &target_token);
      /* Judge the requester's copy against the canonical axis, and read that
       * axis AFTER the claim above.  The claim is what holds it still: the
       * home may only serve while it possesses the right, which the previous
       * holder gave back — and it gave it back only once its own publish had
       * landed and been stamped.  So no publish can be in flight here, and an
       * equality found now cannot go stale under the send.  Reading before
       * the claim would compare against an axis a landing publish could still
       * advance, and promise a freshness the bytes no longer have.
       *
       * A requester that reported nothing is never suppressed: it has no copy
       * to keep, so "equal" would be equal to nothing. */
      bool data_less = (target_has != ARTS_GRANT_VERSION_NONE &&
                        target_has == arts_db_grant_serve_version(db));
      /* The home serves the grant itself and asks for no CONFIRM, so no
       * home token rides. */
      arts_db_send_grant_response(cache, target, &target_rdzv, data_less,
                                  target_token, 0u);
      /* The home now holds nothing and is owed nothing but the hand-back, so
       * the baton goes down at once: a request arriving meanwhile finds no
       * possession and waits on the FIFO for that hand-back's acceptance, and
       * a hand-back that lands while this thread still holds the baton is
       * parked, and its claim makes the put-down fail. */
      arts_sched_fuzz_point(); /* widen the grant<->put-down window */
      goto put_down;
    }
    /* Home writers are live.  Put the baton down and stop — holding on here
     * spins until they finish and, on a progress thread, spins against the
     * very round a writer's release is waiting on.  The last of them serves
     * the front at its idle edge (grant_commit_count_edge). */
    if (!atomic_compare_exchange_strong_explicit(&db->grant_baton, &seen, 0u,
                                                 memory_order_acq_rel,
                                                 memory_order_acquire)) {
      INCREMENT_NUM_GRANT_BATON_RECLAIM_BY(1);
      goto reexamine;
    }
    /* seq_cst fence: store->load pair with grant_commit_count_edge (idle
     * edge, fence, a look at this FIFO): either that look finds the front
     * left queued here, or this load reads the idle edge and re-claims. */
    atomic_thread_fence(memory_order_seq_cst);
    arts_sched_fuzz_point(); /* widen the put-down<->re-read window */
    if (atomic_load_explicit(&cache->writer_count, memory_order_acquire) ==
            ARTS_GRANT_SEED_IDLE &&
        atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) ==
            0u) {
      INCREMENT_NUM_GRANT_BATON_RECLAIM_BY(1);
      seen = 1u;
      goto serve;
    }
    goto done;
  }
}

put_down:
  arts_sched_fuzz_point(); /* widen the look<->put-down window */
  /* Same-word pairing with every claim (arts_db_grant_request_arrived,
   * arts_db_grant_return_arrived, grant_commit_count_edge): a claim made
   * since `seen` makes this CAS fail, and its acquire failure order takes
   * that claimant's publication for the re-examination. */
  if (atomic_compare_exchange_strong_explicit(&db->grant_baton, &seen, 0u,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    goto done;
  }
  INCREMENT_NUM_GRANT_BATON_RECLAIM_BY(1);

reexamine: {
  unsigned int parked =
      atomic_load_explicit(&db->pending_return_from, memory_order_acquire);
  if (parked != ARTS_GRANT_NO_RETURNER) {
    /* Only a baton holder consumes the latch — a return's own arrival only
     * after its claim found the baton free — so it cannot change under this
     * one. */
    unsigned int want = parked;
    if (!atomic_compare_exchange_strong_explicit(
            &db->pending_return_from, &want, ARTS_GRANT_NO_RETURNER,
            memory_order_acq_rel, memory_order_acquire)) {
      ARTS_ERROR("grant: guid %lu: a parked hand-back changed under the "
                 "serving baton",
                 (unsigned long)cache->db_guid);
    }
    latched = parked;
    goto accept;
  }
  goto serve;
}

accept: {
  /* The latch's one consumer owns the returner's reply: it was written before
   * the latch CAS published the slot and is read after the consuming CAS, and
   * no later hand-back can overwrite it before the serve below issues the next
   * grant. */
  struct arts_db_grant_return_reply_s reply = {
      .cut = db->pending_return_cut,
      .token = db->pending_return_token,
      .version = db->pending_return_version,
      .ack = db->pending_return_ack != 0u,
      .credit = db->pending_return_credit != 0u,
  };
  /* The ex-holder keeps the bytes it wrote, so its copy must be on the sharer
   * roster BEFORE any next owner can be served — a serve that overtook this
   * would leave that copy outside the round that retires it. */
  arts_db_grant_note_ex_holder(db, latched);
  /* Take possession back.  The write right is issued from here one rank at a
   * time, so the home provably holds nothing at this point and the CAS
   * commits.  The one state that could have made it fail — two ranks each
   * seeded as holder of one block, each handing back what it believed it
   * held — is a create pattern the programming model no longer admits, so
   * this stays a strict precondition rather than a branch kept alive for a
   * case that cannot arise. */
  unsigned int prev = 0u;
  bool accepted = atomic_compare_exchange_strong_explicit(
      &cache->writer_count, &prev, ARTS_GRANT_SEED_IDLE, memory_order_acq_rel,
      memory_order_relaxed);
  assert(accepted &&
         "a returned write right lands on a home that holds nothing");
  (void)accepted;
  INCREMENT_NUM_GRANT_PURGE_ACCEPT_BY(1);
  /* seq_cst fence: store->load pair with arts_db_grant_request_arrived
   * (push, fence, possession load): either every look ordered after this
   * fence -- the serve below, a later holder's, an idle edge's -- finds that
   * request, or that load reads the possession set here and the requester
   * claims. */
  atomic_thread_fence(memory_order_seq_cst);
  ARTS_DB_GRANT_STEP(cache->db_guid, ACCEPTED, 0u);
  /* A release that hands the right back ends (its frame wakes, or its record
   * in the releasing EDT's queue, which the task's completion waits behind,
   * closes) only once the home has APPLIED it — possession is back — so every
   * message of that grant is retired before the releasing task can complete,
   * and nothing the program orders after the task (the block's destroy) can
   * meet one of them.  Sent here, by the latch's single consumer, so exactly
   * one reply leaves per hand-back whichever actor applied it. */
  if (reply.ack) {
    arts_send_db_publish_ack(latched, db, reply.cut, reply.version,
                             reply.credit, reply.token);
  }
  arts_sched_fuzz_point(); /* widen the accept<->serve window */
  goto serve;
}

done:
  /* The home's own requests the serves above closed: their counts go here,
   * the tail's last access. */
  arts_db_axis_drop(db, served_self);
}

/* ===== Home handler: a return arrived ==================================== */

/* The home's side of a hand-back, however it travelled, on the home db_s
 * that the dispatcher's resolution of a GRANT_RETURN, or the publish it rode,
 * holds across this call.  A return is never rejected — it is accepted now,
 * or parked for the thread that holds the baton, whose put-down meets this
 * arrival's claim — so the slot is published before the claim and consumed
 * by CAS: exactly one baton holder takes any given return. */
void arts_db_grant_return_arrived(
    struct arts_db_s *db, unsigned int returner,
    const struct arts_db_grant_return_reply_s *reply) {
  /* The latch is a home field, past the size of a cache-only stub.  The
   * returner held the block, whose home installed it before any rank learned
   * its name, so the descriptor here is the home's. */
  assert(db->home_initialized &&
         "a return reaches the block's home, which owns the directory");

  /* Into an EMPTY slot, never over an occupant.  Grants are serialized, so at
   * most one hand-back can be outstanding and the slot is always free here;
   * writing unconditionally would silently drop the occupant — and with it
   * the roster registration its acceptance owes.  Loud, because after the
   * create contract narrowed there is no legitimate way to reach it.
   *
   * The reply rides the latch: plain stores here, ordered before the slot's
   * publication by the latch CAS's release, and read by whichever actor's
   * consuming CAS takes the slot — that CAS reads the value this one wrote,
   * so it synchronizes with it. */
  db->pending_return_cut = reply->cut;
  db->pending_return_token = reply->token;
  db->pending_return_version = reply->version;
  db->pending_return_ack = reply->ack ? 1u : 0u;
  db->pending_return_credit = reply->credit ? 1u : 0u;
  unsigned int slot_empty = ARTS_GRANT_NO_RETURNER;
  bool latched = atomic_compare_exchange_strong_explicit(
      &db->pending_return_from, &slot_empty, returner, memory_order_release,
      memory_order_relaxed);
  assert(latched && "one write right yields one outstanding hand-back");
  (void)latched;
  arts_sched_fuzz_point(); /* widen the latch<->claim window */
  /* Same-word pairing with every put-down of the baton (grant_tail): this
   * claim follows the latch CAS, so a holder whose put-down meets it finds
   * the hand-back parked. */
  if (atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) !=
      0u) {
    /* Parked: the holder's put-down fails on this claim and it re-examines
     * the latch.  Losing the baton race is not a failure — it is the
     * hand-off. */
    INCREMENT_NUM_GRANT_PURGE_LATCHED_BY(1);
    return;
  }
  /* The consume names the returner's rank, so it can also take a LATER
   * hand-back of the same rank: a holder took this one before the claim
   * above, granted the rank again, and the rank handed back into the empty
   * latch.  That hand-back is then accepted here, once — its reply rode its
   * own latch CAS — and its own arrival finds the latch empty. */
  unsigned int want = returner;
  if (atomic_compare_exchange_strong_explicit(
          &db->pending_return_from, &want, ARTS_GRANT_NO_RETURNER,
          memory_order_acq_rel, memory_order_acquire)) {
    grant_tail(db, GRANT_TAIL_ACCEPT, returner);
    return;
  }
  /* A holder took it before this claim: put the baton down. */
  grant_tail(db, GRANT_TAIL_PUT_DOWN, ARTS_GRANT_NO_RETURNER);
}

/* The standalone vehicle's arrival.  A hand-back that rode a publish reaches
 * arts_db_grant_return_arrived from that publish's landing instead; there is
 * one acceptance, and the vehicle is not part of it.  cut 0 is a return
 * nobody waits on, so it is owed no reply. */
void arts_handler_db_grant_return(void *item_v, void *args_v) {
  struct arts_db_grant_return_args_s *a =
      (struct arts_db_grant_return_args_s *)args_v;
  struct arts_db_grant_return_reply_s reply = {.cut = a->cut,
                                               .token = 0u,
                                               .version = 0u,
                                               .ack = (a->cut != 0u),
                                               .credit = false};
  arts_db_grant_return_arrived((struct arts_db_s *)item_v, a->returner, &reply);
}

/* ===== Retention seams ============================================== */

void arts_db_grant_request_arrived(struct arts_db_cache_s *cache,
                                   struct arts_db_s *db,
                                   unsigned int requester) {
  (void)requester;
  /* seq_cst fence: store->load pair with grant_tail's accept (possession
   * set, fence, the serve's look at this FIFO): either that look finds this
   * request, or the load below reads the possession the accept set and the
   * claim hands the request to the baton.  A home that reads its possession
   * clear is one whose pending hand-back's acceptance will find the request;
   * there is no notice to the holder — it hands the right back on its own. */
  atomic_thread_fence(memory_order_seq_cst);
  if (!grant_home_holds(cache)) {
    return;
  }
  /* Same-word pairing with every put-down of the baton (grant_tail): this
   * claim follows the caller's push. */
  if (atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) ==
      0u) {
    grant_tail(db, GRANT_TAIL_SERVE, ARTS_GRANT_NO_RETURNER);
  }
}

bool arts_db_grant_release_skip(struct arts_db_cache_s *cache) {
  /* Possession is not a hold here, so the guard tests the count field alone:
   * the home's idle state carries possession with no writer under it, and
   * decrementing that word would borrow the possession bit. */
  return ARTS_GRANT_COUNT_OF(atomic_load_explicit(&cache->writer_count,
                                                  memory_order_acquire)) == 0u;
}

#if ARTS_PUB_CUT
/* The two count-dropping edges share one committer: one CAS carries the
 * decrement and whatever possession change it implies, so no window exists in
 * which the count has fallen but the right has not yet moved.  `cut` is the
 * record of the release whose edge this is when the record's acknowledged
 * phase runs it, NULL when the release's frame does: the hand-back the edge
 * owes chains onto that record, or opens one of its own (send_grant_return).
 * Returns true when that hand-back's answer is still owed on `cut`. */
static bool grant_commit_count_edge(struct arts_db_cache_s *cache,
                                    struct arts_cut_s *cut) {
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  bool purgeable = !is_home && arts_global_rank_count > 1;
  unsigned int act = ARTS_GRANT_ACT_NONE;
  for (;;) {
    unsigned int cur =
        atomic_load_explicit(&cache->writer_count, memory_order_acquire);
    unsigned int next = arts_grant_purge_release_next(cur, purgeable, &act);
    if (act == ARTS_GRANT_ACT_ILLEGAL) {
      assert(false && "a count-dropping edge found possession with no hold");
      return false;
    }
    if (next == cur) {
      return false; /* nothing to commit */
    }
    if (atomic_compare_exchange_strong_explicit(&cache->writer_count, &cur,
                                                next, memory_order_acq_rel,
                                                memory_order_relaxed)) {
      break;
    }
  }
  if (act == ARTS_GRANT_ACT_RETURN) {
    return send_grant_return(cache, cut);
  }
  if (act == ARTS_GRANT_ACT_TAIL) {
    struct arts_db_s *db = arts_db_of_cache(cache);
    /* seq_cst fence: store->load pair with grant_tail's give-up exit (baton
     * put down, fence, possession load): either the probe below finds the
     * request that exit left queued, or that load reads this idle edge and
     * re-claims.  The claim below follows this idle edge (same-word pairing
     * with every put-down).  An empty FIFO leaves the baton untouched: no
     * hand-back can be outstanding while the home's own writers hold the
     * right. */
    atomic_thread_fence(memory_order_seq_cst);
    arts_sched_fuzz_point(); /* widen the fence<->probe window */
    if (arts_home_grantreq_queue_pending(&db->pending_rw) &&
        atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) ==
            0u) {
      grant_tail(db, GRANT_TAIL_SERVE, ARTS_GRANT_NO_RETURNER);
    }
  }
  return false;
}

void arts_db_grant_release_commit(struct arts_db_cache_s *cache) {
  (void)grant_commit_count_edge(cache, NULL);
}
#else
/* The two count-dropping edges share one committer: one CAS carries the
 * decrement and whatever possession change it implies, so no window exists in
 * which the count has fallen but the right has not yet moved. */
static void grant_commit_count_edge(struct arts_db_cache_s *cache) {
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  bool purgeable = !is_home && arts_global_rank_count > 1;
  unsigned int act = ARTS_GRANT_ACT_NONE;
  for (;;) {
    unsigned int cur =
        atomic_load_explicit(&cache->writer_count, memory_order_acquire);
    unsigned int next = arts_grant_purge_release_next(cur, purgeable, &act);
    if (act == ARTS_GRANT_ACT_ILLEGAL) {
      assert(false && "a count-dropping edge found possession with no hold");
      return;
    }
    if (next == cur) {
      return; /* nothing to commit */
    }
    if (atomic_compare_exchange_strong_explicit(&cache->writer_count, &cur,
                                                next, memory_order_acq_rel,
                                                memory_order_relaxed)) {
      break;
    }
  }
  if (act == ARTS_GRANT_ACT_RETURN) {
    send_grant_return(cache);
    return;
  }
  if (act == ARTS_GRANT_ACT_TAIL) {
    struct arts_db_s *db = arts_db_of_cache(cache);
    /* seq_cst fence: store->load pair with grant_tail's give-up exit (baton
     * put down, fence, possession load): either the probe below finds the
     * request that exit left queued, or that load reads this idle edge and
     * re-claims.  The claim below follows this idle edge (same-word pairing
     * with every put-down).  An empty FIFO leaves the baton untouched: no
     * hand-back can be outstanding while the home's own writers hold the
     * right. */
    atomic_thread_fence(memory_order_seq_cst);
    arts_sched_fuzz_point(); /* widen the fence<->probe window */
    if (arts_home_grantreq_queue_pending(&db->pending_rw) &&
        atomic_fetch_add_explicit(&db->grant_baton, 1u, memory_order_acq_rel) ==
            0u) {
      grant_tail(db, GRANT_TAIL_SERVE, ARTS_GRANT_NO_RETURNER);
    }
  }
}

void arts_db_grant_release_commit(struct arts_db_cache_s *cache) {
  grant_commit_count_edge(cache);
}
#endif /* ARTS_PUB_CUT */

/* ===== The hand-back as a rider on this release's own publish =========== */

bool arts_db_grant_release_claim(struct arts_db_cache_s *cache,
                                 bool will_publish) {
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  if (!will_publish || is_home || arts_global_rank_count <= 1) {
    /* Nothing to ride, or nothing to hand back.  The home is excluded on
     * purpose and not only because it has no one to hand the right to: its
     * idle edge SERVES, and serving before the publish has stamped the
     * canonical axis would hand the next owner a version this release has
     * already moved past; a claim here would also clear the home's own
     * possession, which only an accepted hand-back sets again. */
    return false;
  }
  /* ONE attempt, on the exact word that says "this rank holds it and I am its
   * only writer".  A retry loop would be wrong rather than merely slow: any
   * other word means a concurrent writer, whose own release must take the
   * count-dropping edge, and committing an ordinary decrement here would then
   * be followed by a second one after the publish. */
  unsigned int holding = ARTS_GRANT_SEED_HOLDING;
  if (!atomic_compare_exchange_strong_explicit(&cache->writer_count, &holding,
                                               0u, memory_order_acq_rel,
                                               memory_order_relaxed)) {
    return false;
  }
  /* Idle until the hand-back is accepted: the local fast path refuses a word
   * with no possession, and a new grant is only ever issued while the home
   * possesses the right, which only this hand-back restores. */
  assert(ARTS_GRANT_COUNT_OF(atomic_load_explicit(
             &cache->writer_count, memory_order_acquire)) == 0u &&
         "a won claim rests on a word with no holds");
  return true;
}

#if ARTS_PUB_CUT
/* The continuation of a release record's acknowledged phase: an ACK at or
 * above its version has been handled and, for a claimer, its own flight's,
 * which the home sends once it applied what that flight carried. */
bool arts_db_grant_release_acked(struct arts_db_cache_s *cache,
                                 struct arts_cut_s *cut) {
  switch (cut->hand_back) {
  case ARTS_CUT_HAND_BACK_CARRIED:
    /* The release's own flight took the hand-back with it, and the home has
     * answered. */
    return false;
  case ARTS_CUT_HAND_BACK_OWED:
    /* The release joined a flight: every leg of the tenure has landed and
     * none is to come, so the hand-back leaves on its own. */
    assert(ARTS_GRANT_COUNT_OF(atomic_load_explicit(
               &cache->writer_count, memory_order_acquire)) == 0u &&
           "a hand-back is discharged from a word with no holds");
    return send_grant_return(cache, cut);
  default:
    /* The release did not win the claim: its count-dropping edge. */
    return grant_commit_count_edge(cache, cut);
  }
}
#else
void arts_db_grant_release_settle(struct arts_db_cache_s *cache, bool carried) {
  if (carried) {
    /* The release's own flight took the hand-back with it, and the home has
     * answered. */
    return;
  }
  /* The release joined a flight: an ACK at or above its version has come
   * back, so every leg of the tenure has landed and none is to come. */
  assert(ARTS_GRANT_COUNT_OF(atomic_load_explicit(
             &cache->writer_count, memory_order_acquire)) == 0u &&
         "a hand-back is discharged from a word with no holds");
  send_grant_return(cache);
}
#endif /* ARTS_PUB_CUT */

/* A payload leg lands only while its rank holds the write right: the serve
 * clears the home's possession before its grant leaves, and a rank sends no
 * leg after its hand-back until it is granted again.  The home names no
 * holder, so a leg sent after its hand-back shows here only while the right
 * is back at the home. */
void arts_db_grant_leg_landed(struct arts_db_s *db) {
  assert(!ARTS_GRANT_OWN_OF(atomic_load_explicit(&db->cache.writer_count,
                                                 memory_order_acquire)) &&
         "a payload leg lands only while its rank holds the write right");
  (void)db;
}

/* Wake a drained waiter WITHOUT adding a hold for it: its hold was installed
 * before the walk began, together with everyone else's. */
static void commit_wake_cb(const struct arts_db_rw_waiter_s *w, void *vctx) {
  (void)vctx;
  ARTS_DEP_WAITER_CHECK(w->edt, w->edt_guid, w->slot);
  arts_db_resolve_slot_cached(w->edt, w->slot);
}

unsigned int arts_db_grant_commit_drain(struct arts_db_cache_s *cache) {
  /* Take the whole chain, with the waiters its re-arm merged, and COUNT it
   * before waking any of it, then convert the commit's single hold into one
   * hold per waiter in a single step.  The count has to precede the waking: a
   * waiter woken while the walk is still going could release, reach the edge
   * and hand the right back, and the next waiter's hold would then land on a
   * word that possesses nothing — a count under no owner, and a write turn on
   * a block this rank no longer holds.
   *
   * Nothing else can take the count to zero in between: every other change
   * is a hold's +1 before its -1, and the commit's hold stays until it
   * becomes the first waiter's.  The point of
   * doing it this way is what the LAST of them then sees — a word carrying
   * exactly its own hold, which is the one state whose release can claim the
   * whole right and hand it back on its own publish instead of paying for a
   * message of its own. */
  arts_lf_link_t *chain = arts_db_grant_take_waiters(cache);
  unsigned int n = arts_pending_rw_chain_count(chain);
  if (n > 1u) {
    atomic_fetch_add_explicit(&cache->writer_count, n - 1u,
                              memory_order_acq_rel);
  }
  arts_pending_rw_chain_wake(chain, commit_wake_cb, NULL);
  return n;
}

void arts_db_grant_commit_finish(struct arts_db_cache_s *cache,
                                 unsigned int drained) {
  /* Every grant finds at least one waiter: a request is opened only for a
   * waiter no earlier grant took, and while it is out nothing but its grant's
   * take removes one.
   * The commit's hold became those waiters' holds; the last of them to
   * release closes the edge, and its hand-back rides that release's own
   * publish.  Nothing else is owed the home for this grant: the hand-back is
   * the only message it sends there. */
  if (drained == 0u) {
    ARTS_ERROR("grant: guid %lu got a write grant that found no waiter",
               (unsigned long)cache->db_guid);
  }
}

void arts_db_grant_install(struct arts_db_cache_s *cache) {
  /* Possession plus the drain guard, in one transition from "holds nothing".
   * An add cannot state that precondition, and possession carried by an add
   * would leave the bit's meaning depending on what the word happened to
   * hold.  Grants are baton-serialized and the serve clears possession before
   * it ships, so the precondition is met by construction. */
  unsigned int prev = 0u;
  if (!atomic_compare_exchange_strong_explicit(
          &cache->writer_count, &prev, ARTS_GRANT_SEED_HOLDING,
          memory_order_acq_rel, memory_order_relaxed)) {
    ARTS_ERROR("grant: guid %lu installed a write grant on a rank that holds "
               "one (word=%x)",
               (unsigned long)cache->db_guid, prev);
  }
}
