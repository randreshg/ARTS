/* SPDX-License-Identifier: Apache-2.0
 *
 * The migrating sentinel grant — the ownership plane shared by every arm whose
 * write right MOVES between owners rather than being arbitrated per acquire.
 *
 * The grant lives on writer_count.  Under RETAIN it is a per-rank sentinel: an
 * ownership install adds +1, and nothing withdraws it except an INVALIDATE.
 * A grant therefore OUTLIVES the writer that opened it (sticky), and
 * consecutive local writers cost no wire traffic at all.  The home is a pure
 * directory: it queues requesters (pending_rw, Vyukov MPSC), admits one
 * transfer round at a time (grant_baton), and under RETAIN
 * names the holder a revocation targets (rw_holder).  Under RETAIN the
 * payload itself never routes through the home on a transfer — the
 * INVALIDATE carries the next owner, and whichever actor drives writer_count
 * to exactly 0 (the INVALIDATE handler, or the last release) ships owner ->
 * owner directly.  Under PURGE the grant is a possession bit beside the
 * count: the holder hands it back to the home at its own idle edge, and the
 * home grants it onward from there (coherence/grant_purge.c).
 *
 * Nothing here is protocol-specific: what a release does BESIDES decrementing
 * the count (publish the payload to home, run an invalidation round, both, or
 * neither) belongs to the arm, not to the grant.  VAL and INV link this TU;
 * EXCL and FLUSH do not.  EXCL serializes through a single home-side
 * lock_state word instead of a migrating grant, and FLUSH has no write right
 * to move: its programs keep a block's write acquisitions exclusive.
 *
 * Read-source-divergent steps are delegated to seams the read source
 * defines (coherence/grant_home.c, coherence/grant_owner.c): the
 * GRANT_INVALIDATE, GRANT_RESPONSE and CONFIRM handlers, where HOME drains
 * immediately and OWNER gates on CONFIRM_ACK (INVALIDATE and CONFIRM exist only
 * under RETAIN).
 * Four read-source guards remain here.  Under OWNER the ship credits the
 * ex-owner in the dedup ledger (which only VAL·OWNER keeps) and moves no bytes
 * to a new owner that already holds this version; under HOME the home
 * materializes its buffer when a request reaches it, and asks for the
 * permission alone when it requests the grant itself.  The INVALIDATE
 * self-send is a direct call under both read sources.
 *
 * Retention-divergent steps — who initiates the grant's return, and
 * therefore what a queued request, a round close and a count-dropping edge
 * mean — are delegated to a second seam set (coherence/grant_retain.c,
 * coherence/grant_purge.c) declared in coherence.h.
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "arts/coherence/buffer.h" /* arts_db_buf_acquire (invalidate xfer) */
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/coherence/directory.h" /* arts_home_grantreq_queue_push */
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h" /* ARTS_ERROR */
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"     /* arts_global_rank_id */
#include "arts/transport/net.h"   /* arts_transport_send_async */
#include "arts/transport/protocol.h" /* arts_fill_packet_header, MSG_* */
#include "arts/utils/malloc.h" /* arts_malloc / arts_free (transfer ship) */
#include "arts/counter/Preamble.h"

/* The one write-turn test of every grant-bearing cell, shared by the fast
 * path and by the write axis's winner, which re-tests with it before it asks.
 * The CAS below is the WHOLE test, not a commit behind one.  writer_count
 * carries both facts a write turn needs — a positive count IS "this rank
 * holds the grant", and ARTS_GRANT_UNCONFIRMED makes an install whose
 * directory flip the home has not yet published read back negative — so a
 * hold is taken only if, AT THE INSTANT THE CAS COMMITS, the word is a
 * positive count.  Testing the two facts as separate loads cannot achieve
 * this: a grant lost and re-granted (unconfirmed) between them is
 * indistinguishable from one never lost, and the hold lands on an install
 * that may not run.  Here that interleaving changes the word, the CAS fails,
 * and the loop re-reads.  The predicate is a property of the VALUE, not of
 * its identity, so the value's reuse (ABA) is harmless.
 *
 * `(int)wc <= 0` therefore rejects two distinct states: 0 (no grant — never
 * held, or invalidated) and negative (held but unconfirmed, where a write
 * would be observable while the directory still names the previous holder:
 * under VAL a reader would be redirected to that rank's retained copy, now
 * stale; under INV the first writer must also follow the merge of the
 * grant's trailer and the home's redirect of the reads it held, inv/owner.c's
 * RW branch).  Returns whether the CAS took a hold (+1, the caller's from then
 * on); on false *refused is the word it refused. */
static bool arts_db_grant_take_hold(struct arts_db_cache_s *cache,
                                    unsigned int *refused) {
  while (1) {
    unsigned int wc =
        atomic_load_explicit(&cache->writer_count, memory_order_acquire);
    if ((int)wc <= 0) {
      *refused = wc;
      return false;
    }
    if (atomic_compare_exchange_strong_explicit(&cache->writer_count, &wc,
                                                wc + 1u, memory_order_acq_rel,
                                                memory_order_relaxed)) {
      return true;
    }
  }
}

/* A waiter woken here is being handed the write turn, so it must find
 * storage of the DB's declared size; the one buffer-less case is a zero-size
 * block, whose defined value is the NULL pointer this wake stamps
 * (still accounting the dep, still advancing the walk). */
static void rw_wake_cb(const struct arts_db_rw_waiter_s *w, void *vctx) {
  (void)vctx;
  ARTS_DEP_WAITER_CHECK(w->edt, w->edt_guid, w->slot);
  arts_db_resolve_slot_cached(w->edt, w->slot);
}

/* ===== Case 2/6: RW local fast path ================================
 * Shared by every grant-bearing arm's arts_handler_db_acquire body
 * (coherence/val/, coherence/inv/).  Takes a hold by the write-turn test
 * above; on success resolves the slot (acquire_local) and returns true;
 * returns false when this rank may not take a write turn, so the caller falls
 * through to arts_db_acquire_remote_rw, which parks: a grant's drain wakes a
 * waiter pushed before its take or merges one its re-arm finds, and a waiter
 * whose own claim wins the write axis re-tests the word with the same test,
 * so a request is opened only on a word that is not positive. */
bool arts_db_acquire_rw_local_fast(struct arts_db_cache_s *cache,
                                   struct arts_edt_s *edt, unsigned int slot) {
  unsigned int wc = 0u;
  if (!arts_db_grant_take_hold(cache, &wc)) {
    arts_db_census_note_held(wc != 0u);
    return false; /* no grant, or one not yet confirmed — go remote-RW. */
  }
  /* writer_count bumped; release_rw decrements the matching bump.
   * acquire_local may only come back NULL for a zero-size block:
   * holding the grant on a SIZED block means holding its buffer,
   * and a buffer installed but never published is present at version 0,
   * not absent.  The one exception is a block whose create took no hold:
   * its storage waits for a first user, and the CAS just proved this
   * rank is entitled to be it. */
  (void)arts_db_buf_ensure(
      cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
  /* A write turn taken on a grant this rank already held: the round trip
   * the sticky grant removed. */
  INCREMENT_NUM_GRANT_LOCAL_REUSE_BY(1);
  arts_db_acquire_local_hit(edt, slot, arts_db_acquire_local(cache));
  arts_db_census_local_hit(edt, slot);
  return true;
}

/* ===== Case 4/8: remote-RW path ==================================== */

arts_db_acquire_result_t
arts_db_acquire_remote_rw(struct arts_db_cache_s *cache, struct arts_edt_s *edt,
                          unsigned int slot) {
  /* No destroy precheck: a destroy retires the block's route slot, taking the
   * slot's value to NULL, before anything frees the block, so an acquire
   * issued after the retire misses in the route table and never reaches this
   * cache.  Destroying a DB an EDT still has a pending acquire on is undefined
   * per OCR; a waiter left parked at that point is never woken, and its
   * slot's descriptor pin keeps the descriptor, and so the waiter, until the
   * process ends. */
  /* Park the waiter on the cache's pending-RW Treiber stack.  Whoever takes
   * the stack wakes every waiter on it, newest first; order is immaterial,
   * since every waiter is woken. */
  struct arts_db_rw_waiter_s *w =
      (struct arts_db_rw_waiter_s *)arts_malloc(sizeof(*w));
  w->edt = edt;
  ARTS_DEP_WAITER_SET(w, edt);
  w->slot = slot;
  ARTS_DB_CENSUS_SET_HELD(w, arts_db_census_take_held());
  ARTS_DB_GRANT_STEP(cache->db_guid, REFUSED, 0u);
  arts_pending_rw_queue_push(&cache->pending_rw, w);
  arts_sched_fuzz_point(); /* widen the push<->coalescing-flag-CAS window */
  /* seq_cst fence: store->load pair with arts_db_grant_rearm (and this
   * function's own give-back below), whose clear or give-back of the write
   * axis is followed by a fence and a look at the stack.  Of the two fences
   * in S, the later one's side sees the other's store: either this CAS reads
   * the clear or the give-back, or that look sees this push. */
  atomic_thread_fence(memory_order_seq_cst);

  /* Only the write axis's winner decides for the stack.  Winning the axis
   * proves every earlier take already ran (a grant's drain takes before it
   * clears, a re-arm's merge and an earlier winner's serve before they give
   * the axis back, and this claim acquires that clear or give-back), so an
   * empty stack means one of them served this waiter and nothing is owed.
   * On a non-empty one the winner re-tests writer_count by the fast path's
   * own test, with no census note: a positive word is a grant this rank
   * holds, and the CAS that found it positive is the winner's hold, so the
   * winner serves the waiters itself and asks nothing; only a word that is
   * not positive opens a request.  Either way the axis then goes back down,
   * and the stack is looked at once more behind a seq_cst fence: a waiter
   * that pushed meanwhile and lost its CAS to this transient axis is then
   * either seen here or wins the axis itself.  One request per grant, so
   * this counts grants that had to move rather than waiters. */
  if (arts_db_rw_req_claim(cache)) {
    for (;;) {
      arts_sched_fuzz_point(); /* widen the flag-win<->pending-check window */
      if (arts_pending_rw_queue_pending(&cache->pending_rw)) {
        arts_sched_fuzz_point(); /* widen the pending-check<->re-test window */
        unsigned int refused = 0u;
        if (!arts_db_grant_take_hold(cache, &refused)) {
          ARTS_DB_GRANT_STEP(cache->db_guid, UNSERVED, 0u);
          arts_sched_fuzz_point(); /* widen the re-test<->commit window */
          arts_db_rw_req_commit(cache);
          /* While this rank held the axis open none of its requests was out,
           * and this one has not left, so no install has reached the rank
           * since the re-test: a rank that holds the write grant sends no
           * write request.  The PURGE home is the exception: a hand-back's
           * acceptance sets its possession whenever it lands, and its tail
           * serves this request from its queue's front. */
#ifdef ARTS_RETENTION_PURGE
          assert((arts_guid_get_rank(cache->db_guid) == arts_global_rank_id ||
                  (int)atomic_load_explicit(&cache->writer_count,
                                            memory_order_acquire) <= 0) &&
                 "a rank that holds the write grant sends no write request");
#else
          assert((int)atomic_load_explicit(&cache->writer_count,
                                           memory_order_acquire) <= 0 &&
                 "a rank that holds the write grant sends no write request");
#endif
          INCREMENT_NUM_GRANT_MIGRATE_BY(1);
          /* The write axis's count; the take rests on the install and the
           * destroy contract (coherence.h, "Orders"). */
          arts_db_axis_take(arts_db_of_cache(cache));
          ARTS_DB_GRANT_STEP(cache->db_guid, ASKED, 0u);
          arts_send_db_grant_request(cache);
          break;
        }
        (void)arts_db_buf_ensure(
            cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
        arts_sched_fuzz_point(); /* widen the re-test<->take window */
        /* While this frame holds the axis open no grant's drain can take the
         * stack, so it still holds the waiters the look saw. */
        arts_lf_link_t *chain = arts_pending_rw_queue_take(&cache->pending_rw);
        unsigned int m = arts_pending_rw_chain_count(chain);
        assert(m >= 1u && "the write axis's winner takes the waiters its look "
                          "saw");
        /* One hold per waiter, all on the word before any waiter is woken:
         * the re-test's hold becomes the first waiter's, so this frame drops
         * no hold and runs no zero edge. */
        if (m > 1u) {
          atomic_fetch_add_explicit(&cache->writer_count, m - 1u,
                                    memory_order_acq_rel);
        }
        uint8_t census = arts_db_census_serving(false);
        arts_pending_rw_chain_wake(chain, rw_wake_cb, NULL);
        arts_db_census_served(census);
        INCREMENT_NUM_GRANT_LOCAL_REUSE_BY(m);
        ARTS_DB_GRANT_STEP(cache->db_guid, SERVED, m);
      }
      arts_sched_fuzz_point(); /* widen the pending-check<->give-back window */
      arts_db_rw_req_giveback(cache);
      /* seq_cst fence: the give-back's side of the pair whose other side is
       * a pusher's fence above. */
      atomic_thread_fence(memory_order_seq_cst);
      if (!arts_pending_rw_queue_pending(&cache->pending_rw) ||
          !arts_db_rw_req_claim(cache)) {
        break;
      }
    }
  }
  return ARTS_DB_ACQUIRE_PARK;
}

/* VAL and INV define arts_handler_db_acquire once per read source: the
 * handlers differ in the predicate that lets a read be served from this rank
 * and share the write side, arts_db_acquire_rw_local_fast and
 * arts_db_acquire_remote_rw above.
 */

/* ===== GRANT drain (called where a write grant commits on this rank) ===== */

/* Two chains this thread took out of the stack, each by its own exchange, so
 * their links are this thread's: one chain, `front` first. */
static arts_lf_link_t *grant_chain_join(arts_lf_link_t *front,
                                        arts_lf_link_t *back) {
  if (front == NULL) {
    return back;
  }
  arts_lf_link_t *tail = front;
  for (arts_lf_link_t *n;
       (n = atomic_load_explicit(&tail->next, memory_order_relaxed)) != NULL;
       tail = n) {
  }
  atomic_store_explicit(&tail->next, back, memory_order_relaxed);
  return front;
}

/* The coalescing flag's consumer half, after the grant's take and clear.
 * The chain is TAKEN before the flag is cleared, and the clear is a release
 * the next claim acquires, so a producer that wins the flag afterwards finds
 * every waiter this grant serves already gone; what it finds was pushed after
 * the take, and its own re-test serves that or asks for it.  A waiter that
 * pushed after the take while the flag was still up lost its CAS, so the
 * clear is followed by a seq_cst fence and one more look at the stack, and a
 * re-arm that wins the flag takes what it finds into the grant's chain: it
 * never asks, since the caller's own hold (the install's guard, the commit's
 * hold or the home's possession) keeps this rank's word positive across the
 * whole drain.  The flag goes back down and the look repeats behind the fence
 * until it finds the stack empty or loses the claim.  Returns the merged
 * chain. */
static arts_lf_link_t *arts_db_grant_rearm(struct arts_db_cache_s *cache,
                                           arts_lf_link_t *chain) {
  for (;;) {
    /* seq_cst fence: the grant's clear, or this loop's give-back, put the
     * write axis back to IDLE before this look at the stack; a pusher's push
     * precedes its own fence and claim (arts_db_acquire_remote_rw).  Of the
     * two fences in S the later one's side sees the other's store, so a
     * waiter the take missed is either seen here or wins the axis itself. */
    atomic_thread_fence(memory_order_seq_cst);
    arts_sched_fuzz_point(); /* widen the clear<->re-check window */
    if (!arts_pending_rw_queue_pending(&cache->pending_rw)) {
      return chain;
    }
    arts_sched_fuzz_point(); /* widen the look<->claim window */
    if (!arts_db_rw_req_claim(cache)) {
      return chain;
    }
    assert((int)atomic_load_explicit(&cache->writer_count,
                                     memory_order_acquire) > 0 &&
           "a re-arm wins the write axis under its drain's own hold");
    chain = grant_chain_join(arts_pending_rw_queue_take(&cache->pending_rw),
                             chain);
    arts_db_rw_req_giveback(cache);
  }
}

arts_lf_link_t *arts_db_grant_take_waiters(struct arts_db_cache_s *cache) {
  arts_lf_link_t *chain = arts_pending_rw_queue_take(&cache->pending_rw);
  arts_db_rw_req_clear(cache);
  chain = arts_db_grant_rearm(cache, chain);
  ARTS_DB_GRANT_STEP(cache->db_guid, TAKEN,
                     arts_pending_rw_chain_count(chain));
  return chain;
}

/* Each waiter of the merged chain takes one hold, all of them in one RMW
 * before any is woken: no waiter is runnable before its hold exists, and the
 * caller keeps a hold of its own across the walk (a commit's, the install
 * guard, or the home's possession), so no concurrent decrement reaches the
 * zero edge meanwhile. */
void arts_db_drain_pending_rw_after_grant(struct arts_db_cache_s *cache) {
  arts_lf_link_t *chain = arts_db_grant_take_waiters(cache);
  unsigned int n = arts_pending_rw_chain_count(chain);
  if (n != 0u) {
    atomic_fetch_add_explicit(&cache->writer_count, n, memory_order_acq_rel);
    arts_sched_fuzz_point(); /* widen the add<->first-wake window */
    arts_pending_rw_chain_wake(chain, rw_wake_cb, NULL);
  }
}

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER) &&          \
    defined(ARTS_DEBUG_INJECTION)
void (*arts_db_inv_list_step_hook)(arts_guid_t db, unsigned int step) = NULL;
#endif

/* ===== Shared owner→owner transfer ship (HOME + OWNER) =============
 * Ship the current buffer to new_owner, another rank, in a GRANT_RESPONSE.
 * Its trailer: VAL·OWNER serializes its owner-side dedup map; HOME and
 * INV·HOME keep none (cached_version == NULL) and emit an empty map
 * (count=0), the receiver requiring exactly 8 + 16 * count bytes after the
 * header and refusing anything else; INV·OWNER sends its list of the ranks
 * it served, each word taken by an exchange that writes 0, with its own rank
 * added, one rank word per word of the list.
 *
 * The target is an argument, not a field read: where it comes from is the
 * retention's, not the ship's.  A revocation round publishes it on the
 * holder's cache ahead of the withdrawal (arts_db_grant_ship_pending below);
 * a home serving its own queue names the requester it just popped. */
void arts_db_send_grant_response(struct arts_db_cache_s *cache,
                                 unsigned int new_owner,
                                 const struct arts_rdzv_landing_s *new_rdzv,
                                 bool data_less, uint64_t token,
                                 uint64_t home_token) {
  struct arts_rdzv_landing_s rdzv = *new_rdzv;
  arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  uint64_t version =
      (buf != NULL) ? atomic_load_explicit(&buf->version, memory_order_acquire)
                    : 0;
  uint64_t db_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);

#ifdef ARTS_READ_SOURCE_OWNER
  /* Self-credit before the map migrates: this (ex-)owner keeps its buffer
   * after the ship, and its self-produced version was never "sent" by anyone —
   * without this entry the inherited ledger would re-ship a payload the
   * ex-owner already holds on its next read.  The slot CAS is safe against the
   * redirect handler. */
  if (buf != NULL && cache->cached_version != NULL) {
    arts_rank_u64_map_advance(cache->cached_version, arts_global_rank_id,
                              version);
  }
#endif

  /* No rank is granted the right it holds: a rank that holds the write grant
   * sends no write request, so a RETAIN home never names the holder it
   * revokes as the next owner, and a PURGE home serves its own request from
   * its queue's front with nothing to ship. */
  assert(new_owner != arts_global_rank_id &&
         "a rank never grants itself the write right");

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  /* The list rides INLINE in the response packet.  Every word is taken by an
   * acq_rel exchange, none skipped on a zero load: the ship's zero edge came
   * before, so of a holder's serve that sets a bit (its fetch_or, then its
   * load of writer_count) and this exchange, the later reads the other, and
   * either the trailer names the reader or the serve's load reads the count
   * no older than that edge and bounces the read.  This rank's own bit is
   * added: its copy is a sharer's from here on, and the next owner's first
   * round retires it. */
  unsigned int nwords = cache->served.nwords;
  size_t map_size = (size_t)nwords * sizeof(struct arts_msg_rank_word_s);
  struct arts_msg_rank_word_s *map_buf =
      (struct arts_msg_rank_word_s *)arts_malloc(map_size);
  for (unsigned int i = 0; i < nwords; i++) {
    map_buf[i].bits = atomic_exchange_explicit(&cache->served.words[i], 0u,
                                               memory_order_acq_rel);
  }
  map_buf[arts_global_rank_id / 64u].bits |=
      (uint64_t)1 << (arts_global_rank_id % 64u);
  ARTS_DB_INV_LIST_STEP(cache->db_guid, SHIPPED);
#else
  /* Serialize the owner-side dedup map — small, and it rides INLINE in the
   * response packet (the control plane); only the buffer payload moves
   * one-sided.  An empty count-header is emitted when there is no map: the
   * receiver requires exactly the count header and its entries after the
   * packet header and refuses anything else. */
  size_t map_max =
      (sizeof(uint32_t) * 2) + ((size_t)arts_global_rank_count *
                                sizeof(struct arts_msg_rank_version_pair_s));
  void *map_buf = arts_malloc(map_max);
  size_t map_size;
  if (buf != NULL && cache->cached_version != NULL) {
    map_size = arts_rank_u64_map_serialize(cache->cached_version, map_buf);
  } else {
    uint32_t *mp = (uint32_t *)map_buf;
    mp[0] = 0u;
    mp[1] = 0u;
    map_size = sizeof(uint32_t) * 2;
  }
#endif

  /* data_size carries the DB's size ALWAYS (descriptor state — known even
   * when no buffer exists yet): a first-touch requester sized its landing
   * from the name's bound, and a data-less grant is its only chance to learn
   * the exact size before its release publishes one.  Payload presence is
   * signaled by rdzv_txid alone, never by data_size. */
  uint64_t payload_size = (buf != NULL) ? db_size : 0;
  struct arts_msg_grant_response_packet_s hdr;
  arts_fill_packet_header(&hdr.header, sizeof(hdr) + map_size,
                          MSG_DB_GRANT_RESPONSE);
  hdr.header.rank = arts_global_rank_id;
  hdr.db_guid = cache->db_guid;
  hdr.version = version;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  hdr.trailer_count = nwords;
#else
  hdr.trailer_count = (map_size >= sizeof(uint32_t) * 2)
                          ? ((const uint32_t *)map_buf)[0]
                          : 0u;
#endif
  hdr.pad = 0;
  hdr.token = token;
  hdr.home_token = home_token;

  if (data_less) {
    /* The new owner already holds these exact bytes, so only the permission
     * needs to move.  Decided here, at the send, because the point is the
     * bytes on the wire: a receiver-side skip would still have paid for
     * them.  The advertised landing is echoed back unused, and the receiver
     * returns it and keeps its copy. */
    INCREMENT_NUM_GRANT_REGRANT_DEDUP_BY(1);
  }
  if (!data_less && buf != NULL && payload_size > 0 && rdzv.txid != 0) {
    /* One-sided ship: PUT straight from the live buffer into the new owner's
     * landing — zero copy at the source.  The strong buffer ref transfers to
     * the PUT's local completion, keeping the bytes valid until the fabric no
     * longer reads them (a revoking home additionally keeps this cache's
     * buffer slot untouched until the new owner CONFIRMs, but the ref makes
     * the lifetime explicit rather than assumed). */
    hdr.data_size = db_size;
    hdr.rdzv_txid = rdzv.txid;
    hdr.rdzv_cookie = rdzv.cookie;
    arts_net_put_payload((int)new_owner, rdzv.addr, rdzv.key, rdzv.txid,
                         buf->data, payload_size, arts_db_buf_ref_release_cb,
                         (void *)buf_h);
    buf_h = NULL; /* transferred to the PUT completion */
  } else {
    /* Nothing to ship: this ex-owner holds no buffer, or the block is
     * zero-sized.  Echo the advertised landing (if any) back — for a sized
     * block it is the new owner's only storage, and the receiving handler
     * adopts it rather than returning it to the pool; data_size tells that
     * handler the exact size either way. */
    hdr.data_size = db_size;
    hdr.rdzv_txid = 0;
    hdr.rdzv_cookie = rdzv.cookie;
    if (buf != NULL) {
      arts_db_buf_release(&buf_h);
    }
  }
  arts_transport_send_payload_async_free((int)new_owner, (char *)&hdr,
                                         sizeof(hdr), (char *)map_buf,
                                         /*offset=*/0, (uint64_t)map_size,
                                         arts_free);
}

/* Ship to the target a revocation round published on this cache, re-arming
 * the field to the sentinel BEFORE the send: the field's next publish is a
 * later round's INVALIDATE to this rank, which the send can cause, and
 * clearing it up front leaves that fresh publish intact.  The field is the
 * channel only where the home revokes a holder (RETAIN); PURGE, whose grants
 * move through the home, never writes it. */
#ifndef ARTS_RETENTION_PURGE
void arts_db_grant_ship_pending(struct arts_db_cache_s *cache) {
  unsigned int new_owner = cache->incoming_new_owner;
  struct arts_rdzv_landing_s rdzv = cache->incoming_new_owner_rdzv;
  uint64_t have = cache->incoming_new_owner_have;
  uint64_t token = cache->incoming_new_owner_token;
  uint64_t home_token = cache->incoming_new_owner_home_token;
  cache->incoming_new_owner = ARTS_NO_PENDING_OWNER;
  cache->incoming_new_owner_rdzv = ARTS_RDZV_NO_LANDING;
  cache->incoming_new_owner_have = ARTS_GRANT_VERSION_NONE;
  cache->incoming_new_owner_token = 0u;
  cache->incoming_new_owner_home_token = 0u;
  bool data_less = false;
#ifdef ARTS_READ_SOURCE_OWNER
  /* The new owner's copy is current when it carries this buffer's version:
   * under OWNER the owner's buffer version is the one axis every copy
   * is stamped on, each release advances it before any copy is retired or
   * re-served, and nothing advances it on the 0-edge this ship runs on.  A
   * requester that reported no version holds nothing worth keeping.  Under
   * HOME the copies are stamped on the home's own axis, which this
   * buffer does not carry, so the comparison is not made there. */
  if (have != ARTS_GRANT_VERSION_NONE) {
    arts_shared_ptr_t h = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
    data_less = (b != NULL && atomic_load_explicit(
                                  &b->version, memory_order_acquire) == have);
    arts_db_buf_release(&h);
  }
#else
  (void)have;
#endif
  arts_db_send_grant_response(cache, new_owner, &rdzv, data_less, token,
                              home_token);
}
#endif /* !ARTS_RETENTION_PURGE */

/* ===== Home-side ownership handlers (VAL, INV) =======================
 * GRANT_REQUEST exists only in the arms that link this TU.  The
 * home-directory machinery these handlers touch (pending_rw and grant_baton,
 * and under RETAIN rw_holder) is shared by both read sources; where they
 * diverge is delegated to the seams in coherence/grant_home.c /
 * grant_owner.c and coherence/grant_retain.c / grant_purge.c. */

/* The home's GRANT_REQUEST body, on the home db_s the dispatcher resolved or
 * a self-send's count holds, held across this call, so there is no lookup or
 * NULL-check here.  cache is the FIRST member of arts_db_s (offset 0), so the
 * object handed in IS the cache. */
void arts_handler_db_grant_request(void *item_v, void *args_v) {
  struct arts_db_cache_s *cache = &((struct arts_db_s *)item_v)->cache;
  struct arts_db_grant_request_args_s *a =
      (struct arts_db_grant_request_args_s *)args_v;
  unsigned int requester = a->requester;

  struct arts_db_s *db = arts_db_of_cache(cache);
  /* A requester of the write right holds a cache of the block from here on,
   * so the destroy must reach it: its cache would otherwise outlive the
   * block, keeping its storage and its rank's route slot for the GUID. */
  if (requester != arts_global_rank_id) {
    arts_rank_bitset_note(&db->cached_ranks, requester);
  }
  uint64_t db_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);
#ifdef ARTS_READ_SOURCE_HOME
  /* Under HOME the home holds this block's canonical bytes for its whole
   * lifetime, and from here on it owes them to someone: the grant it is
   * about to hand out carries them, and the holder's release publishes back
   * into them.  A block whose create took no hold has not been given storage
   * yet, and this request is its first use — so materialize it here, where
   * the home is provably entitled to the block's first image. */
  (void)arts_db_buf_ensure(cache, db_size);
#endif
  if (a->rdzv.txid == 0 && requester != arts_global_rank_id && db_size > 0 &&
      arts_global_rank_count > 1) {
    /* Another rank sizes its landing from the block's name: only a zero-size
     * block's request comes without one.  The home's own landing-less
     * request wants the permission alone and queues like any other. */
    ARTS_ERROR("grant: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)cache->db_guid, requester,
               (unsigned long long)db_size);
  }
  arts_home_grantreq_queue_push(&db->pending_rw, requester, &a->rdzv,
                                a->have_version, a->token);
  arts_sched_fuzz_point(); /* widen the push<->claim window */

  /* The requester is queued; what the home does about it is the retention's
   * answer (coherence/grant_retain.c / grant_purge.c).  Its claim of the
   * baton, if it makes one, follows the push. */
  arts_db_grant_request_arrived(cache, db, requester);
}

/* ===== Ownership wire senders (VAL, INV) ===============================
 * GRANT_REQUEST / GRANT_INVALIDATE exist only in the arms that link this TU.
 * The grant itself travels in a GRANT_RESPONSE
 * (arts_db_send_grant_response): owner→owner when the home revokes it
 * (RETAIN), home→requester once the holder has handed it back (PURGE).
 * Self-sends dispatch the matching handler inline.
 */

void arts_send_db_grant_request(struct arts_db_cache_s *cache) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  /* Advertise a fresh transfer landing sized by the exact size when known,
   * else by the GUID's szhint bound.  The rendezvous plane exists only when a
   * peer could PUT (multi-rank run): a single-rank run has no fabric, and the
   * registered pool carries no MRs to advertise.  A single-rank run sends no
   * write request at all (its one rank homes every block and holds the write
   * right from the block's create on), so the rank count below is the
   * plane's own condition, never a case this call meets. */
  struct arts_rdzv_landing_s rdzv = ARTS_RDZV_NO_LANDING;
  /* Under OWNER the landing is advertised unconditionally, even though a
   * transfer of a DB nobody has published yet carries no bytes: whether the
   * current owner HAS bytes is remote state, so the only way to know before
   * asking is to ask — a round trip added to every acquire to save one pooled
   * buffer on the rare pre-publication path.  A transfer that ships no data
   * echoes the advertisement back, and the requester keeps it as this block's
   * storage (it is entitled to a pointer of the declared size whether or not
   * anyone has written the block) or returns it to the pool when it already
   * holds a buffer. */
#ifdef ARTS_READ_SOURCE_HOME
  /* Under HOME the home already holds the newest bytes (every release
   * published them), so its own request needs the PERMISSION only: no
   * landing, and the ex-owner's transfer takes the data-less arm.  The
   * stable home buffer is never re-installed through the grant plane. */
  bool wants_payload = (home_rank != arts_global_rank_id);
#else
  bool wants_payload = true;
#endif
  uint64_t fetch_size = arts_db_first_fetch_size(cache);
  if (wants_payload && fetch_size > 0 && arts_global_rank_count > 1) {
    arts_db_buf_held(arts_db_buf_landing_alloc(fetch_size, &rdzv),
                     cache->db_guid);
  } else if (!wants_payload) {
    INCREMENT_NUM_GRANT_HOME_DATALESS_BY(1);
  }
  /* What this rank already holds.  An unpublished buffer reports the same
   * "nothing worth keeping" as no buffer at all: its contents were never
   * anyone's, so a server must send the bytes either way. */
  uint64_t have_version = ARTS_GRANT_VERSION_NONE;
  {
    arts_shared_ptr_t hv = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *hb = (struct arts_db_buffer_s *)arts_shared_get(hv);
    if (hb != NULL) {
      have_version = atomic_load_explicit(&hb->version, memory_order_acquire);
    }
    arts_db_buf_release(&hv);
  }
  struct arts_msg_grant_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_REQUEST);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.have_version = have_version;
  p.rdzv.addr = rdzv.addr;
  p.rdzv.key = rdzv.key;
  p.rdzv.txid = rdzv.txid;
  p.rdzv.cookie = rdzv.cookie;
  p.token = arts_db_token(arts_db_of_cache(cache));
  if (home_rank == arts_global_rank_id) {
    /* Self-send: the requester's cache is the home's descriptor, on which the
     * request body runs, under a count of its own (coherence.h,
     * "Self-sends"). */
    struct arts_db_grant_request_args_s args = {
        .requester = p.header.rank,
        .db_guid = db_guid,
        .rdzv = rdzv,
        .have_version = have_version,
        .token = p.token,
    };
    arts_db_on_self(arts_db_of_cache(cache), "MSG_DB_GRANT_REQUEST",
                    arts_handler_db_grant_request, &args);
    return;
  }
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

#ifndef ARTS_RETENTION_PURGE
void arts_send_db_grant_invalidate(
    struct arts_db_s *db, unsigned int owner_rank, unsigned int new_owner_rank,
    const struct arts_rdzv_landing_s *new_owner_rdzv, uint64_t new_owner_have,
    uint64_t new_owner_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  struct arts_rdzv_landing_s rdzv =
      (new_owner_rdzv != NULL) ? *new_owner_rdzv : ARTS_RDZV_NO_LANDING;
  struct arts_msg_grant_invalidate_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_INVALIDATE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.new_owner_rank = new_owner_rank;
  memset(p.pad, 0, sizeof(p.pad));
  p.new_owner_rdzv.addr = rdzv.addr;
  p.new_owner_rdzv.key = rdzv.key;
  p.new_owner_rdzv.txid = rdzv.txid;
  p.new_owner_rdzv.cookie = rdzv.cookie;
  p.new_owner_have = new_owner_have;
  p.new_owner_token = new_owner_token;
  p.home_token = arts_db_token(db);
  if (owner_rank == arts_global_rank_id) {
    /* Self-send: under both read sources the INVALIDATE handler runs
     * inline, on the home's descriptor, which is the holder's cache.
     *
     * The home publishes the invalidate target (rw_holder) after that rank's
     * cache install (the post-install CONFIRM owner-swap) or, for the
     * creator, at the create's arrival, which follows the creator's install;
     * an INVALIDATE serves a request that names the block, and the name
     * reaches no requester before the create returned it to the creator,
     * which installs first, so an INVALIDATE always targets an
     * already-installed cache.
     *
     * Inline self-dispatch is safe in the new_owner==home self-CONFIRM chain:
     * GRANT_RESPONSE installs a sentinel(+1)+guard(+1) on writer_count, then
     * self-sends CONFIRM, whose drain loop self-sends THIS INVALIDATE inline.
     * Because the guard +1 is still present at that point, this inline -1
     * cannot drive writer_count to the 0-edge (writer_count >= 2 before it) —
     * the commutative signed counter's unique 0-crossing remains the RESPONSE
     * handler's guard-removal -1, which then ships exactly one owner→owner
     * transfer. */
    struct arts_db_grant_invalidate_args_s args = {
        .db_guid = db_guid,
        .new_owner_rank = new_owner_rank,
        .new_owner_rdzv = rdzv,
        .new_owner_have = new_owner_have,
        .new_owner_token = new_owner_token,
        .home_token = p.home_token,
    };
    /* The body borrows the caller's count (coherence.h, "Self-sends"): it
     * drops no count, and its last access of the descriptor is the send of
     * the ship its zero edge may make, to another rank.  Before that send no
     * answer of this round exists, so the tenure and whatever count the
     * caller runs under last at least that long; after it the new owner's
     * CONFIRM may end the tenure on another thread, and no frame of this call
     * chain touches the descriptor again (the one caller that does, a HOME
     * commit's inline CONFIRM, runs this body while the install's guard keeps
     * it off the zero edge). */
    arts_db_self_live(db, "MSG_DB_GRANT_INVALIDATE");
    arts_handler_db_grant_invalidate(db, &args);
    return;
  }
  arts_transport_send_async((int)owner_rank, (char *)&p, sizeof(p));
}

/* CONFIRM (new owner C → home A), both read sources.  The home flips
 * rw_holder and advances the next round; under OWNER its handler also replies
 * CONFIRM_ACK, echoing C's token, under HOME it does not.  The handler reads
 * the new owner from pending_install_owner. */
void arts_send_db_grant_confirm(struct arts_db_s *db, uint64_t home_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  struct arts_msg_grant_confirm_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_CONFIRM);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.token = arts_db_token(db);
  p.home_token = home_token;
  if (home_rank == arts_global_rank_id) {
    /* The answer, as on the wire, on the home descriptor the token names,
     * under the tenure's count (coherence.h, "Self-sends").  Under OWNER
     * the CONFIRM_ACK it sends inline drops the write request's count the
     * caller runs under, so the caller touches nothing after this send. */
    arts_handler_db_grant_confirm(&p);
    return;
  }
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}
#endif /* !ARTS_RETENTION_PURGE */
