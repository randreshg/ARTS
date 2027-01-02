/* SPDX-License-Identifier: Apache-2.0
 *
 * INV protocol, OWNER read source.
 *
 * OWNER means the canonical payload stays with whoever wrote it last and moves
 * only on demand, so the home holds no bytes at all.  That single fact is this
 * file: an RO acquire never reads a local home buffer, a read request at the
 * home is redirected to the current grant holder, which serves the requester
 * directly, and the invalidation round runs at that holder, over the list of
 * the ranks it served (served), which travels with the grant.  A release
 * sends the home nothing: its write half joins its own rank's round, unless
 * it finds that no copy is left to retire.
 *
 * Everything else — the reader plane, the round's run and finish, the cache
 * lifecycle, the senders — is in engine.c; the home request FIFO and
 * directory lifecycle are in directory.c.  Write ownership is the shared
 * migrating grant (coherence/grant.c).
 *
 * A read never waits for an EDT.  A holder that shipped the grant bounces a
 * redirect back to the home, which redirects it again at once when the
 * holder word moved on since that redirect, and otherwise holds it until the
 * CONFIRM of the shipment already under way, then redirects it to the new
 * holder: what a read waits for is messages in flight and their handlers.
 */
#include "arts/coherence/inv/types.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_queue.h"
#include "arts/runtime_state.h"
#include "arts/system/identity.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
#include "arts/counter/Preamble.h"

/* ===== pure arbiters (private copy — see arbiters.c) ==================== */
#include "arbiters.c"

/* ===== acquire ==========================================================
 * The two planes are answered independently: a write waits for the write
 * right, which other ranks' writers release, and a read waits for messages
 * in flight and their handlers alone.
 *
 *   RO — no rank can serve a read from a home buffer here (there is none), so
 *        a rank with neither a covering copy nor the write grant fetches: it
 *        joins or opens the single in-flight fetch, and the home redirects
 *        that fetch to the current holder.
 *   RW — the migrating grant, verbatim from the shared plane.
 */

bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode) {
  /* A write acquire can wait for another rank's writers to release, so
   * acquire-all issues it in the one global GUID order.  A read acquire
   * stays off that walk: it waits for messages in flight and their handlers
   * alone.  A holder serves it on any non-zero writer count and returns it
   * to the home only after its own zero edge or after an EDT took the block
   * along, and the home holds a returned read only for the CONFIRM of a
   * shipment that has begun, or for the MOVED that follows a GIVE and its bytes
   * alone — never for an EDT's acquire, start or release. */
  return mode == DB_MODE_RW;
}

void arts_handler_db_acquire(void *item, void *args) {
  struct arts_db_s *db = (struct arts_db_s *)item;
  struct arts_db_acquire_args_s *a = (struct arts_db_acquire_args_s *)args;
  struct arts_edt_s *edt = a->edt;
  unsigned int slot = a->slot;
  struct arts_db_cache_s *cache = &db->cache;
  arts_edt_dep_t *dep = &((arts_edt_dep_t *)arts_get_depv(edt))[slot];
  arts_db_access_mode_t mode = dep->mode;

  if (mode != DB_MODE_RO) {
    /* RW: the shared grant.  A positive writer_count says that this rank
     * holds it, and an install whose directory flip the home has not yet
     * published may NOT run: no writer of this rank runs before the
     * CONFIRM_ACK, which the home sends after its flip and after the redirect
     * of the reads it held for this transfer, and which follows this rank's
     * merge of the grant's trailer.  So the first writer runs once the home
     * sends readers here, and its release's round reads a list that names every
     * copy an earlier holder served; a holder that shipped bounces another
     * rank's read.
     *
     * Both facts live in the one word — ARTS_GRANT_UNCONFIRMED makes such an
     * install read back negative — so the fast path's CAS is the entire test
     * and needs no pre-read here.  That is what closes the window: two
     * separate loads cannot be taken atomically with each other nor with the
     * CAS, so a grant lost and re-granted between them reads exactly like one
     * never lost.  A rank that may not run parks instead, and the CONFIRM_ACK
     * drains whatever accumulated behind it. */
    if (arts_db_acquire_rw_local_fast(cache, edt, slot)) {
      arts_db_acquire_resolved(edt, slot);
      return;
    }
    arts_db_acquire_remote_rw(cache, edt, slot); /* parks */
    return;
  }

decide:;
  /* Covering-copy fast path: pure loads, no CAS, no node.  A rank whose
   * writer_count is non-zero holds the write grant, its install confirmed or
   * not, and covers reads: its bytes are the newest, since the previous
   * holder shipped them at its own zero edge and no writer of this rank runs
   * before the confirmation, and a copy an earlier holder served is named by
   * this rank's list once the grant's trailer merged, so this rank's first
   * round retires it. */
  uint64_t peek =
      atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  /* One observation governs both the decision to answer locally and the
   * materialization below: a second load of the same word could see the
   * grant withdrawn in between and skip the storage the first one entitled,
   * handing the EDT no pointer for a sized block. */
  unsigned int wc =
      atomic_load_explicit(&cache->writer_count, memory_order_acquire);
  bool own = wc != 0u;
  if (INV_CACHE_RO(peek) == INV_RO_VALID || own) {
    /* First use of a block whose create took no hold: its storage was left
     * for whoever uses it first, and holding the block's OWNERSHIP is what
     * entitles this rank to be it — so allocate here, on the acquiring
     * thread's node.  Not on the valid-copy half of the test above: a valid
     * copy already implies storage (the delivery that made it valid brought
     * the bytes), so a valid copy without a buffer would mean the claim
     * itself is false, and inventing a first image under it would answer
     * reads from a block this rank never held. */
    if (own) {
      (void)arts_db_buf_ensure(
          cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    }
    /* A durable copy answers with no message and no CAS; one that a round
     * retired since the loads above is fetched like any other. */
    if (arts_db_inv_read_here(cache, edt, slot)) {
      return;
    }
  }

  /* Park-or-open: the decision CAS links our node as the chain head in the
   * same atom (node fields written before every attempt). */
  uint32_t idx = arts_db_reader_alloc(&cache->reader_pool);
  struct arts_db_reader_node_s *node =
      arts_db_reader_node(&cache->reader_pool, idx);
  node->edt = edt;
  ARTS_DEP_WAITER_SET(node, edt);
  node->slot = slot;
  ARTS_DB_CENSUS_SET_HELD(node, false);

  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    atomic_store_explicit(&node->next, INV_CACHE_HEAD_RO(cur),
                          memory_order_relaxed);
    next = inv_cache_compute_next(cur, INV_CACHE_OP_ACQ_RO, idx, &act);
    if (next == cur) {
      break; /* copy turned valid mid-retry: no word write */
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));

  switch (act) {
  case INV_CACHE_ACT_SELF_SERVE:
    /* The copy turned valid while we were deciding: decide again. */
    arts_db_reader_free(&cache->reader_pool, idx);
    goto decide;
  case INV_CACHE_ACT_SEND_RO:
    /* The fetch's count; the take rests on the install and the destroy
     * contract (coherence.h, "Orders"). */
    arts_db_axis_take(db);
    arts_send_db_inv_request(cache, DB_MODE_RO);
    break;
  default: /* PARK: the fetch's reply serves us, or a cover first */
    break;
  }
}

/* Whether a write half, its version bumped, leaves no older copy on any rank
 * and nothing its EDT issued earlier open, asked under the EDT's write hold,
 * which keeps the grant and its list on this rank.  The order is part of it:
 * the list, every word, then the round.
 *   The list: same-word pairing with a serve's fetch_or (inv_holder_serve):
 *     each word is decided by an RMW, so a serve after it reads it and sends
 *     the bumped bytes or newer, and one before it left its bit here or to a
 *     round.  The RMW writes back the 0 it read: a bit taken outside a round
 *     would leave its copy standing with the list and the round both clear.
 *     One that finds a bit is a failed CAS, a read that decides nothing.
 *   The round: a word is 0 also when a round took its bits.  The RMW then
 *     reads that round's exchange (inv_round_run), which its claim precedes,
 *     so this load reads the claim or later, and 0 is its end: every copy it
 *     took is retired.  A round whose exchange follows the RMW takes only
 *     readers of the bumped bytes, and either value will do. */
static bool inv_nothing_to_retire(struct arts_db_cache_s *cache) {
  if (!arts_edt_queue_frame_alone()) {
    return false;
  }
  struct arts_rank_bitset_s *bs = &cache->served;
  for (unsigned int wi = 0; wi < bs->nwords; wi++) {
    uint64_t none = 0u;
    if (!atomic_compare_exchange_strong_explicit(&bs->words[wi], &none, 0u,
                                                 memory_order_acq_rel,
                                                 memory_order_relaxed)) {
      return false;
    }
  }
  arts_sched_fuzz_point(); /* widen the list<->round window */
  return atomic_load_explicit(&cache->round.round_queue,
                              memory_order_acquire) == 0u;
}

/* ===== release_rw (OWNER read source) =====================================
 * Bump the version, run the round, then the count-dropping edge, which on the
 * 0-edge ships the grant onward with this rank's list.  Only the rank that
 * holds the write grant writes, so the round is its own: on a run of several
 * ranks a write half that finds nothing to retire (inv_nothing_to_retire) is
 * complete, and any other's entry joins this rank's round with a record in the
 * calling EDT's queue (arts_db_inv_round_write_half), and the call returns;
 * the EDT's later synchronizing operations and its later operations on the
 * block take effect only once the round that covers the entry retired every
 * copy this rank's list named.  A release's record runs the count-dropping
 * edge as its continuation, so any ownership transfer is ordered behind its
 * round; a round with no copy to retire finishes on the thread that ran it,
 * whose own record then reads its last unit at its frame's drop.  A run of
 * one rank has no other copy and no transfer, and nothing there reads the
 * version, so its write half does nothing.  A publish is everything before
 * the edge.  The write half returns whether it opened a record: a
 * release's edge then belongs to the record, and otherwise to the caller.
 */
static ARTS_ALWAYS_INLINE bool release_write_half(struct arts_db_cache_s *cache,
                                                  bool releasing) {
  if (arts_global_rank_count == 1) {
    return false;
  }
  arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  if (buf != NULL) {
    (void)atomic_fetch_add_explicit(&buf->version, 1u, memory_order_acq_rel);
    arts_db_buf_release(&buf_h);
  }
  if (inv_nothing_to_retire(cache)) {
    return false;
  }
  arts_db_inv_round_write_half(cache, releasing);
  return true;
}

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)payload;
  /* Defensive: no local hold to drop means our acquire never bumped the grant;
   * decrementing would underflow. */
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  if (!release_write_half(cache, true)) {
    arts_db_grant_release_commit(cache);
  }
}

void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)payload;
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  (void)release_write_half(cache, false);
}

/* The cover (coherence.h): one CAS takes the readers parked on this rank's
 * fetch, which acquires their nodes, and they are served from the copy the
 * permission installed; the fetch stays out until its reply or GONE.  With
 * nobody parked the acquire load decides and nothing is written: a reader
 * whose test of the right preceded the install and whose park follows this
 * load is served by its fetch's reply, which waits for no EDT, or by a later
 * install's cover. */
void arts_db_grant_cover(struct arts_db_cache_s *cache) {
  uint32_t act;
  uint64_t cur =
      atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  uint64_t next;
  do {
    next = inv_cache_compute_next(cur, INV_CACHE_OP_COVER, 0u, &act);
    if (act != INV_CACHE_ACT_COVER) {
      return;
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  INCREMENT_NUM_DB_READ_COVERED_BY(1);
  arts_db_reader_serve_chain(&cache->reader_pool, INV_CACHE_HEAD_RO(cur));
}

/* ===== the reader list's rows ===========================================
 * The home redirects a read to the rank its holder word names, with the
 * word's number; that holder serves it while it holds the grant, recording
 * the reader in its list first, and bounces it back once it shipped; the
 * home redirects a bounce of an earlier tenure at once and holds one of the
 * current tenure on `bounced` until that tenure's CONFIRM.  What the home
 * would send itself it runs inline, on the descriptor the caller holds. */

static void inv_home_bounced(struct arts_db_s *db, unsigned int bouncer,
                             unsigned int number, unsigned int requester,
                             const struct arts_rdzv_landing_s *rdzv,
                             uint64_t token);

/* At the holder, for a read the home redirected with holder number `number`:
 * the holder's own read is answered from its bytes.  Another rank's read is
 * recorded in the list, then served on a non-zero writer count, and bounced
 * once that count reached its zero edge.  The fetch_or of the reader's bit is
 * an acq_rel RMW of the word the ship exchanges, so either the ship's
 * exchange takes the bit into the trailer, or the fetch_or reads that
 * exchange and the load below, after it, reads the count no older than its
 * zero edge: 0, and the read bounces, or a later tenure's count of this rank,
 * which serves it, its bit surviving for that tenure's rounds.  A count that
 * reached its zero edge behind the load leaves the bytes here until a round of
 * the next holder, which names the reader too and waits for its answer. */
static void inv_holder_serve(struct arts_db_s *db, unsigned int requester,
                             const struct arts_rdzv_landing_s *rdzv,
                             uint64_t token, unsigned int number) {
  struct arts_db_cache_s *cache = &db->cache;
  if (requester == arts_global_rank_id) {
    (void)arts_send_db_inv_deliver(requester, db, rdzv, token);
    return;
  }
  ARTS_DB_INV_LIST_STEP(cache->db_guid, REDIRECT_IN);
  (void)arts_rank_bitset_set(&cache->served, requester);
  ARTS_DB_INV_LIST_STEP(cache->db_guid, REDIRECT);
  if (atomic_load_explicit(&cache->writer_count, memory_order_acquire) != 0u) {
    /* A holder serves from its bytes; the first use of a block whose create
     * took no hold makes them here, as the holder's own read would. */
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    ARTS_DB_INV_LIST_STEP(cache->db_guid, SERVE);
    if (arts_send_db_inv_deliver(requester, db, rdzv, token)) {
      return;
    }
    /* The right left since the load, and a later holder's round retired this
     * rank's copy: the home names that holder by now, so the read it gets back
     * goes on at once. */
  }
  ARTS_DB_INV_LIST_STEP(cache->db_guid, BOUNCED);
  if (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id) {
    inv_home_bounced(db, arts_global_rank_id, number, requester, rdzv, token);
    return;
  }
  arts_send_db_inv_request_for(cache->db_guid, requester, rdzv, token, number);
}

/* At the home: a read sent on to the holder the word `holder_word` names. */
static void inv_home_redirect(struct arts_db_s *db, unsigned int holder_word,
                              unsigned int requester,
                              const struct arts_rdzv_landing_s *rdzv,
                              uint64_t token) {
  unsigned int holder = arts_db_holder_rank(holder_word);
  unsigned int number = arts_db_holder_number(holder_word);
  if (holder == arts_global_rank_id) {
    inv_holder_serve(db, requester, rdzv, token, number);
    return;
  }
  arts_send_db_inv_redirect(holder, db->cache.db_guid, requester, rdzv, token,
                            number);
}

/* At the home: every held read, redirected to the holder `holder_word` names.
 * One unconditional exchange of the head takes them (no emptiness probe in
 * front: the exchange is the RMW the push pairs with). */
static void inv_home_drain(struct arts_db_s *db, unsigned int holder_word) {
  arts_lf_link_t *n = arts_lf_stack_drain(&db->bounced);
  while (n != NULL) {
    struct arts_db_inv_bounced_s *b = (struct arts_db_inv_bounced_s *)n;
    n = atomic_load_explicit(&n->next, memory_order_relaxed);
    struct arts_rdzv_landing_s rdzv = b->rdzv;
    unsigned int requester = b->requester;
    uint64_t token = b->token;
    arts_free(b);
    ARTS_DB_INV_LIST_STEP(db->cache.db_guid, DRAINED);
    inv_home_redirect(db, holder_word, requester, &rdzv, token);
  }
}

/* At the home, a read that `bouncer` returned, echoing the number of the
 * redirect it answered.  A word other than (bouncer, number) is a tenure that
 * ended since: the read goes on at once.  Otherwise the CONFIRM of the
 * bouncer's shipment, already under way, is still to come: the read is
 * pushed on `bounced`, and the word loaded again.  The push and the CONFIRM's
 * drain are acq_rel RMWs of the head, the flip's CAS comes before that
 * drain and the re-load after the push, so either the drain takes the read,
 * or the push reads the drain and the re-load reads the flip, and this frame
 * drains the list itself. */
static void inv_home_bounced(struct arts_db_s *db, unsigned int bouncer,
                             unsigned int number, unsigned int requester,
                             const struct arts_rdzv_landing_s *rdzv,
                             uint64_t token) {
  unsigned int word =
      atomic_load_explicit(&db->rw_holder, memory_order_acquire);
  if (word != arts_db_holder_word(bouncer, number)) {
    ARTS_DB_INV_LIST_STEP(db->cache.db_guid, STALE);
    inv_home_redirect(db, word, requester, rdzv, token);
    return;
  }
  struct arts_db_inv_bounced_s *b =
      (struct arts_db_inv_bounced_s *)arts_malloc(sizeof(*b));
  b->requester = requester;
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
  b->held_at = word;
#endif
  b->rdzv = *rdzv;
  b->token = token;
  arts_lf_stack_push(&db->bounced, &b->link);
  ARTS_DB_INV_LIST_STEP(db->cache.db_guid, HELD);
  unsigned int now =
      atomic_load_explicit(&db->rw_holder, memory_order_acquire);
  if (now != word) {
    inv_home_drain(db, now);
  }
}

/* ===== read request at the home =========================================
 * The home holds no bytes, so it cannot answer from its own: it notes the
 * requester for the destroy and points it at the rank the holder word names,
 * the requester itself included (that rank answers its own read from the copy
 * it holds), or, for a bounce, redirects it again or holds it.  A request or
 * a bounce that finds no block was answered GONE by its resolve.
 */
void arts_handler_db_inv_request(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_inv_request_args_s *a =
      (struct arts_db_inv_request_args_s *)args_v;
  struct arts_db_cache_s *cache = &db->cache;
  arts_rank_bitset_note(&db->cached_ranks, a->requester);
  if (a->rdzv.txid == 0 &&
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) != 0 &&
      a->requester != arts_global_rank_id) {
    /* Another rank sizes its landing from the block's name, so only a
     * zero-size block's request comes without one. */
    ARTS_ERROR("inv: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)cache->db_guid, a->requester,
               (unsigned long long)atomic_load_explicit(&cache->db_size,
                                                        memory_order_relaxed));
  }
  if (a->mode != DB_MODE_RO) {
    /* There is no write branch: RW acquires go through the shared grant's
     * GRANT_REQUEST.  This handler serves readers only. */
    return;
  }
  if (a->bounce) {
    inv_home_bounced(db, a->bouncer, a->number, a->requester, &a->rdzv,
                     a->token);
    return;
  }
  inv_home_redirect(db,
                    atomic_load_explicit(&db->rw_holder, memory_order_acquire),
                    a->requester, &a->rdzv, a->token);
}

/* ===== redirect (home -> current holder) ================================
 * The holder serves the named requester from its own buffer while it holds
 * the write grant, and once it shipped the grant bounces the request back to
 * the home rather than queueing it here: the home redirects it again, at
 * once or at the CONFIRM of that shipment.
 */
void arts_handler_db_inv_redirect(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_inv_redirect_args_s *a =
      (struct arts_db_inv_redirect_args_s *)args_v;
  inv_holder_serve(db, a->requester, &a->rdzv, a->token, a->number);
}

/* The CONFIRM's drain (handlers.h): the reads held for this tenure go to the
 * new holder, with its number.  The load reads this frame's own step on
 * rw_holder or a newer holder's.  The new owner's list already names `rank`,
 * through the trailer it merged at its install. */
void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int rank) {
  (void)rank;
  inv_home_drain(db,
                 atomic_load_explicit(&db->rw_holder, memory_order_relaxed));
}

/* ===== OWNER-only senders =============================================== */

/* home → the current grant holder: serve this reader.  The packet names the
 * subject because the holder answers it directly, so the wire sender and the
 * requester are different ranks. */
void arts_send_db_inv_redirect(unsigned int holder_rank, arts_guid_t db_guid,
                               unsigned int requester,
                               const struct arts_rdzv_landing_s *rdzv,
                               uint64_t token, unsigned int number) {
  struct arts_msg_inv_redirect_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_REDIRECT);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.requester = requester;
  p.number = number;
  p.rdzv.addr = rdzv->addr;
  p.rdzv.key = rdzv->key;
  p.rdzv.txid = rdzv->txid;
  p.rdzv.cookie = rdzv->cookie;
  p.token = token;
  /* The home serves a reader itself when it holds the grant. */
  assert(holder_rank != arts_global_rank_id);
  arts_transport_send_async((int)holder_rank, (char *)&p, sizeof(p));
}

/* The bounce: a holder that shipped the write grant re-sends the read
 * request to the home on the reader's behalf, echoing the number of the
 * redirect it answers. */
void arts_send_db_inv_request_for(arts_guid_t db_guid, unsigned int requester,
                                  const struct arts_rdzv_landing_s *rdzv,
                                  uint64_t token, unsigned int number) {
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  struct arts_msg_inv_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_REQUEST);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.mode = (uint16_t)DB_MODE_RO;
  p.flags = (uint16_t)(ARTS_INV_REQ_BOUNCE |
                       ((number & ARTS_DB_HOLDER_NUMBER_MASK)
                        << ARTS_INV_REQ_NUMBER_SHIFT));
  p.requester = requester;
  p.rdzv.addr = rdzv->addr;
  p.rdzv.key = rdzv->key;
  p.rdzv.txid = rdzv->txid;
  p.rdzv.cookie = rdzv->cookie;
  p.token = token;
  /* The home's own bounce runs inline. */
  assert(home_rank != arts_global_rank_id);
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}
