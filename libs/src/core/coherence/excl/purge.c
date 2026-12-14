/* SPDX-License-Identifier: Apache-2.0
 *
 * EXCL protocol, retention PURGE.
 *
 * The home holds the canonical payload, so it both arbitrates and serves: a
 * write grant leaves the home carrying the bytes, and a reader phase is fanned
 * out from the home's own buffer.  For that to be sound the bytes must be back
 * before anyone else can be granted, which is why a release carries the payload
 * to the home and hands the grant back in the SAME message — the grant cannot
 * outlive the write-through, and returning it costs nothing once the payload has
 * to travel anyway.  A rank's next write therefore re-requests from the home and
 * receives the payload again.
 *
 * That is the whole difference from RETAIN, where the payload stays
 * with the last writer and a release with nothing pending sends nothing at all.
 *
 * Compiled only for ARTS_VALIDITY=EXCL + ARTS_RETENTION=PURGE;
 * the retention variant is a link-time file choice, so this TU contains no
 * retention preprocessor guards.
 */

/* excl/types.h must precede all other coherence headers: it defines
 * arts_db_cache_s, arts_db_s, arts_db_excl_waiter_s, and the
 * arts_home_grantreq_queue_s for the EXCL build (coherence.h and handlers.h
 * declare functions that take these types by pointer). */
#include "arts/coherence/excl/types.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/coherence/directory.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/cxl/store.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/identity.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"

/* ===== Pure state-transition arbiters ==================================
 * excl_compute_next and cache_compute_next are pure functions (no external
 * calls, no global state).  They live in arbiters.c so the unit test
 * (tests/unit/excl_compute_next.c) can #include just the arbiters without
 * pulling in the full handler bodies. */
#include "arbiters.c"
#include "arts/counter/Preamble.h"

/* ===== Grant dispatcher (shared by request + release handlers) ========= */

/* Whether lock_state admits readers: some are counted and no writer holds the
 * block (no writer counted, or the counted writers all wait behind the read
 * phase). */
static bool lock_read_phase_open(uint64_t s) {
  return EXCL_STATE_R(s) > 0u &&
         (EXCL_STATE_W(s) == 0u || EXCL_STATE_BIT(s) == EXCL_PHASE_BIT_RO);
}

/* The grant's body on the requester's descriptor, which the request's axis
 * count keeps; the frame that commits the grant drops that count. */
static void excl_grant_on(struct arts_db_s *db,
                          const struct arts_msg_excl_grant_packet_s *p);

/* Grant every reader queued on ro_waiters, from the home's store (CXL) or
 * from buf_h.  A node is queued only after its reader's count has committed,
 * so a drained reader is always counted.  The drain takes the whole stack,
 * including readers that a later write phase holds back, and the frame running
 * it may have been preempted since the transition that sent it here.  So a
 * batch is granted only against a load taken after its drain: the nodes'
 * counts were committed before their pushes, which the drain reads, so the
 * load is at least as new as every count, and an open read phase stays open
 * until these readers release.  Any other phase means the nodes wait for the
 * flip that ends it.  They are pushed back and the word is read once more,
 * because that flip may have drained between this drain and the push-back.
 * The push-back and the flip's drain are acq_rel RMWs of the one stack head:
 * if the drain is the later one it takes the nodes; if not, the last
 * push-back reads it and synchronizes with it, and the load sees the flip. */
static void lock_home_serve_ro(struct arts_db_s *db,
                               struct arts_db_cache_s *cache,
                               arts_shared_ptr_t buf_h, uint64_t data_size) {
#ifdef ARTS_USE_CXL
  struct arts_rdzv_landing_s pub = {arts_db_cxl_slot_addr(cache), 0, 0};
  (void)buf_h;
#else
  (void)cache;
#endif
  for (;;) {
    arts_sched_fuzz_point();
    arts_lf_link_t *node = arts_lf_stack_drain(&db->ro_waiters);
    if (node == NULL) {
      return;
    }
    uint64_t fresh =
        atomic_load_explicit(&db->lock_state, memory_order_acquire);
    if (lock_read_phase_open(fresh)) {
      while (node != NULL) {
        arts_lf_link_t *nx =
            atomic_load_explicit(&node->next, memory_order_relaxed);
        struct arts_lock_ro_node_s *rn =
            ARTS_CONTAINER_OF(node, struct arts_lock_ro_node_s, link);
#ifdef ARTS_USE_CXL
        arts_send_db_excl_grant(db, rn->rank, DB_MODE_RO, &rn->rdzv, &pub,
                                /*src_h=*/NULL, data_size, rn->token);
#else
        /* Each fan-out PUT pins the source with its own strong ref. */
        arts_send_db_excl_grant(
            db, rn->rank, DB_MODE_RO, &rn->rdzv, NULL,
            (arts_shared_get(buf_h) != NULL) ? arts_shared_copy(buf_h) : NULL,
            data_size, rn->token);
#endif
        arts_free(rn);
        node = nx;
      }
      return;
    }
    arts_sched_fuzz_point();
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      arts_lf_stack_push(&db->ro_waiters, node);
      node = nx;
    }
    fresh = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    if (!lock_read_phase_open(fresh)) {
      return;
    }
  }
}

/* Acquire the home buffer's data for a grant payload and fan-out grants.
 * After pop (rw) / drain (ro), for each target rank: self → direct handler
 * call (local hit, wire 0) / remote → MSG_DB_EXCL_GRANT. */
static void lock_home_grant(struct arts_db_s *db, struct arts_db_cache_s *cache,
                            uint32_t grant) {
  if (grant == LOCK_GRANT_NONE) {
    return;
  }
  if (grant == LOCK_GRANT_DESTROY) {
    /* This release was the last one owed to a home a destroy already marked.
     * Nothing is left to grant — tear the home down instead. */
    arts_excl_home_teardown(db, cache->db_guid);
    return;
  }
#ifdef ARTS_USE_CXL
  /* The grant carries the block's store, never its bytes: the home holds no
   * canonical copy on this arm, and every grantee reads the store itself.
   * The landing's address field names it — the only thing that travels — and
   * txid 0 says nothing is in flight. */
  struct arts_rdzv_landing_s pub = {arts_db_cxl_slot_addr(cache), 0, 0};
  uint64_t data_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  if (grant == LOCK_GRANT_ONE_RW) {
    unsigned int rank;
    struct arts_rdzv_landing_s rdzv;
    uint64_t token;
    if (arts_home_grantreq_queue_pop(&db->rw_waiters, &rank, &rdzv, NULL,
                                     &token)) {
      arts_send_db_excl_grant(db, rank, DB_MODE_RW, &rdzv, &pub,
                              /*src_h=*/NULL, data_size, token);
    }
  } else { /* LOCK_GRANT_ALL_RO */
    lock_home_serve_ro(db, cache, /*buf_h=*/NULL, data_size);
  }
#else
  /* A first use of a block whose create took no hold: the grant about to
   * leave carries the block's bytes, and under this retention the home
   * is the one rank entitled to say what they are — so materialize them here
   * when the block has no storage yet.  A no-op for every other block. */
  (void)arts_db_buf_ensure(
      cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
  arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  /* The size is descriptor state — known even before any payload exists;
   * the grant carries it so a first touch, whose landing the name's bound
   * sized, learns it. */
  uint64_t data_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  if (grant == LOCK_GRANT_ONE_RW) {
    unsigned int rank;
    struct arts_rdzv_landing_s rdzv;
    uint64_t token;
    if (arts_home_grantreq_queue_pop(&db->rw_waiters, &rank, &rdzv, NULL,
                                     &token)) {
      /* RW grant: advertise home's stable buffer as THIS grant's publish
       * landing (grants and RW releases pair 1:1); the releaser PUTs its
       * dirty bytes straight into it.  In-place is safe at home for the same
       * reason the install always was: the global RW lock excludes every
       * reader while the publish is in flight. */
      struct arts_rdzv_landing_s pub = ARTS_RDZV_NO_LANDING;
      if (buf != NULL && rank != arts_global_rank_id &&
          arts_net_rdzv_local(buf->data, data_size, &pub.addr, &pub.key)) {
        pub.txid = arts_net_rdzv_txid_next();
      }
      arts_send_db_excl_grant(db, rank, DB_MODE_RW, &rdzv, &pub, buf_h,
                              data_size, token);
      buf_h = NULL; /* consumed by the grant sender */
    }
  } else { /* LOCK_GRANT_ALL_RO */
    lock_home_serve_ro(db, cache, buf_h, data_size);
  }
  if (buf_h != NULL) {
    arts_db_buf_release(&buf_h);
  }
#endif /* ARTS_USE_CXL */
}

/* ===== arts_send_db_excl_grant ========================================= */

void arts_send_db_excl_grant(struct arts_db_s *db, unsigned int requester_rank,
                             arts_db_access_mode_t mode,
                             const struct arts_rdzv_landing_s *req_rdzv,
                             const struct arts_rdzv_landing_s *pub,
                             arts_shared_ptr_t src_h, uint64_t data_size,
                             uint64_t token) {
  arts_guid_t db_guid = db->cache.db_guid;
  struct arts_db_buffer_s *src =
      (struct arts_db_buffer_s *)arts_shared_get(src_h);
  struct arts_msg_excl_grant_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_GRANT);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.mode = (uint32_t)mode;
  p.pad = 0;
  /* Always the DB's size; payload presence is rdzv_txid / trailing bytes. */
  p.data_size = data_size;
  p.rdzv_txid = 0;
  if (pub != NULL) {
    p.pub.addr = pub->addr;
    p.pub.key = pub->key;
    p.pub.txid = pub->txid;
  } else {
    p.pub = (struct arts_msg_rdzv_landing_s){0, 0, 0};
  }
  p.token = token;
  if (requester_rank == arts_global_rank_id) {
    /* Self-send (home == requester): the granted buffer already sits in this
     * rank's own cache (home and requester name the same single stable buffer),
     * so there is nothing to serialize or install — copying the whole DB out to
     * a packet and back into the same buffer would be pure waste.  Emit a
     * data-less self-grant: the body skips the in-place install and runs the
     * grant commit (cache-state transition + waiter drain) against the live
     * buffer.  It is an answer like the wire's, on the descriptor the token
     * names, and drops its request's count last; its caller runs under a
     * count of its own (a request body's, a release's or a pairing's). */
    if (src != NULL) {
      arts_db_buf_release(&src_h);
    }
    arts_handler_db_excl_grant(&p, sizeof(p));
    return;
  }
#ifdef ARTS_USE_CXL
  /* Every grant on this arm is data-less: it names the block's store and the
   * grantee reads it, so there is no source buffer to pin and no landing to
   * write into. */
  if (src != NULL) {
    arts_db_buf_release(&src_h);
  }
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
#else
  if (src == NULL || req_rdzv == NULL || req_rdzv->txid == 0) {
    /* Data-less grant: another rank's request for a zero-size block, which
     * advertised no landing and whose home holds no buffer. */
    if (src != NULL) {
      arts_db_buf_release(&src_h);
    }
    arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
    return;
  }
  /* One-sided grant: PUT straight from the home buffer into the requester's
   * stable-buffer landing (EXCL's fixed-address install), pairing packet and
   * write completion by txid.  The strong ref transfers to the PUT's local
   * completion, so a concurrent destroy cannot free the bytes mid-read. */
  uint64_t ds = data_size;
  p.data_size = ds;
  p.rdzv_txid = req_rdzv->txid;
  arts_net_put_payload((int)requester_rank, req_rdzv->addr, req_rdzv->key,
                       req_rdzv->txid, src->data, ds,
                       arts_db_buf_ref_release_cb, (void *)src_h);
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
#endif /* ARTS_USE_CXL */
}

/* ===== arts_handler_db_excl_request ==================================== */

void arts_handler_db_excl_request(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_cache_s *cache = &db->cache;
  struct arts_db_excl_request_args_s *a =
      (struct arts_db_excl_request_args_s *)args_v;
  unsigned int requester = a->requester;
  arts_db_access_mode_t mode = (arts_db_access_mode_t)a->mode;

#ifndef ARTS_USE_CXL
  if (a->rdzv.txid == 0 && requester != arts_global_rank_id &&
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) > 0 &&
      arts_global_rank_count > 1) {
    /* Another rank sizes its landing from the block's name: only a zero-size
     * block's request comes without one. */
    ARTS_ERROR("excl: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)db->cache.db_guid, requester,
               (unsigned long long)atomic_load_explicit(&cache->db_size,
                                                        memory_order_relaxed));
  }
#else
  /* On the arm whose grants carry no payload a request advertises no landing
   * and is granted all the same: the size travels in the grant, which the
   * grantee records before it reads. */
#endif

  arts_rank_bitset_note(&db->cached_ranks,
                        requester); /* destroy fan-out roster */

  uint32_t grant;
  uint64_t cur, next;
  if (mode == DB_MODE_RW) {
    /* Queued before the count: a transition that counts this writer also
     * finds its node, and a pop that meets the push half done waits for it.
     * A writer popped before its own count lands takes the turn of the
     * counted writer queued behind it, whose count stands in for it until
     * its late transition counts it. */
    arts_home_grantreq_queue_push(&db->rw_waiters, requester, &a->rdzv,
                                  ARTS_GRANT_VERSION_NONE, a->token);
    arts_sched_fuzz_point();
    do {
      cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
      next = excl_compute_next(cur, EXCL_OP_RW_ACQ, &grant);
    } while (!atomic_compare_exchange_weak_explicit(&db->lock_state, &cur,
                                                    next, memory_order_acq_rel,
                                                    memory_order_acquire));
    if (grant != LOCK_GRANT_ONE_RW && next != cur) {
      INCREMENT_NUM_EXCL_QUEUE_WAIT_BY(1);
    }
    lock_home_grant(db, cache, grant);
    return;
  }

  /* A reader is queued only after its count has committed.  Every read grant
   * is a drain of the whole stack, so a node queued first could be granted,
   * served and released before its count lands: the release would take r down
   * for a reader never counted, opening a write phase under a counted reader
   * or wrapping r.  Counted first, the opposite gap is a flip that saw this
   * count and drained before the push; the re-check below closes it. */
  struct arts_lock_ro_node_s *n =
      (struct arts_lock_ro_node_s *)arts_malloc(sizeof(*n));
  n->rank = requester;
  n->rdzv = a->rdzv;
  n->token = a->token;
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    next = excl_compute_next(cur, EXCL_OP_RO_ACQ, &grant);
  } while (!atomic_compare_exchange_weak_explicit(&db->lock_state, &cur, next,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire));
  if (next == cur) {
    /* Refused by a torn-down home: answered GONE, and judged at its
     * requester.  Inside the contract the request was covered by its rank's
     * write permission, whose readers released before the destroy, and was
     * still on its way here when the teardown ran.  To this rank's own
     * request the answer runs inline (arts_send_db_gone). */
    arts_free(n);
    arts_send_db_gone(requester, db->cache.db_guid, a->token, 0u);
    return;
  }
  if (grant != LOCK_GRANT_ALL_RO) {
    INCREMENT_NUM_EXCL_QUEUE_WAIT_BY(1);
  }
  arts_sched_fuzz_point();
  arts_lf_stack_push(&db->ro_waiters, &n->link);
  if (grant == LOCK_GRANT_ALL_RO) {
    lock_home_grant(db, cache, grant);
    return;
  }
  /* Held behind a write phase.  The push and the flip's drain are acq_rel
   * RMWs of the one stack head: either that drain takes this node, or the
   * push reads the drain and synchronizes with it, and this load sees the
   * read phase the flip opened (this reader's own count keeps it open). */
  arts_sched_fuzz_point();
  if (lock_read_phase_open(
          atomic_load_explicit(&db->lock_state, memory_order_acquire))) {
    lock_home_grant(db, cache, LOCK_GRANT_ALL_RO);
  }
}

/* ===== arts_handler_db_excl_release ==================================== */

/* The release's commit: the lock_state transition and the next grant.
 * Factored out so the rendezvous continuation (dirty bytes landed) runs the
 * identical commit. */
static void lock_release_commit(struct arts_db_s *db,
                                struct arts_db_cache_s *cache,
                                arts_db_access_mode_t mode) {
  bool write = mode == DB_MODE_RW;
  uint32_t grant;
  uint64_t cur, next;
  arts_sched_fuzz_point();
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    /* A write release returns a turn this home granted, so it never finds
     * the writer count at zero. */
    assert(!write || EXCL_STATE_W(cur) != 0u);
    /* A read release returns a grant to a reader whose count committed before
     * its node could be drained, so it never finds the reader count at
     * zero. */
    assert(write || EXCL_STATE_R(cur) != 0u);
    next = write ? excl_compute_next(cur, EXCL_OP_RW_REL, &grant)
                 : excl_compute_next(cur, EXCL_OP_RO_REL, &grant);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  lock_home_grant(db, cache, grant);
}

#ifndef ARTS_USE_CXL
/* Rendezvous continuation for a committed remote RW release: the dirty bytes
 * have fully landed IN PLACE in home's stable buffer ("imm seen => buffer
 * valid"; the global RW lock excluded every reader while they flew), so there
 * is nothing to install — run the transition and the next grant; no releaser
 * is blocked on this. */
struct lock_release_landed_ctx_s {
  arts_shared_ptr_t db_h; /* the home descriptor the release ran on */
};

static void lock_release_landed_cb(void *arg) {
  struct lock_release_landed_ctx_s *ctx =
      (struct lock_release_landed_ctx_s *)arg;
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(ctx->db_h);
  lock_release_commit(db, &db->cache, DB_MODE_RW);
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* The teardown found the bytes never landed: drop the pin, the context's
 * own; the release is not committed. */
static void lock_release_landed_discard(void *arg) {
  struct lock_release_landed_ctx_s *ctx =
      (struct lock_release_landed_ctx_s *)arg;
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* PUBLISH_CTS, to the releaser whose release carried no landing: the home's
 * stable buffer, advertised in place, and the releaser's token echoed.  Never
 * a self-send: the home's own releases commit in place. */
static void lock_send_publish_cts(unsigned int releaser_rank,
                                  arts_guid_t db_guid,
                                  const struct arts_rdzv_landing_s *landing,
                                  uint64_t token) {
  struct arts_msg_publish_cts_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_CTS);
  p.db_guid = db_guid;
  p.landing.addr = landing->addr;
  p.landing.key = landing->key;
  p.landing.txid = landing->txid;
  p.token = token;
  arts_transport_send_async((int)releaser_rank, (char *)&p, sizeof(p));
}
#endif /* ARTS_USE_CXL */

void arts_handler_db_excl_release(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_cache_s *cache = &db->cache;
  struct arts_db_excl_release_args_s *a =
      (struct arts_db_excl_release_args_s *)args_v;
  arts_db_access_mode_t mode = (arts_db_access_mode_t)a->mode;

#ifdef ARTS_USE_CXL
  /* A release returns a right and nothing else: the turn's bytes reached the
   * block's store before the message left the releaser, so there is nothing
   * here to announce, to pair with a write completion, or to install. */
  if (a->data_size != 0u) {
    ARTS_ERROR("cxl: a release from rank %u carries a payload; on this arm a "
               "release carries the right it returns and nothing else",
               a->releaser);
  }
#else
  if (mode == DB_MODE_RW && a->data_size > 0 && a->rdzv_txid == 0) {
    /* Announce: the releaser holds dirty bytes but its RW hold carried no
     * grant-provided publish landing (a creator-seeded hold never received
     * a grant).  Advertise home's stable buffer (fresh txid) and let the
     * releaser PUT + commit; nothing transitions yet.  In-place is safe by
     * the same exclusion argument as the grant-advertised landing: the
     * releaser holds the global RW lock, so no reader anywhere touches the
     * buffer while the publish flies. */
    struct arts_rdzv_landing_s landing = ARTS_RDZV_NO_LANDING;
    arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *buf =
        (struct arts_db_buffer_s *)arts_shared_get(buf_h);
    if (buf == NULL) {
      /* No home buffer to land in (never installed): materialize the stable
       * buffer first — the PUT fully overwrites it. */
      arts_db_buf_write_inplace(cache, NULL, a->data_size);
      buf_h = arts_db_buf_acquire(cache);
      buf = (struct arts_db_buffer_s *)arts_shared_get(buf_h);
    }
    if (buf == NULL ||
        !arts_net_rdzv_local(buf->data, a->data_size, &landing.addr,
                             &landing.key)) {
      ARTS_ERROR("lock: home stable buffer is not fabric-registered — "
                 "one-sided publish requires the registered pool");
    }
    landing.txid = arts_net_rdzv_txid_next();
    arts_db_buf_release(&buf_h);
    lock_send_publish_cts(a->releaser, a->db_guid, &landing, a->token);
    return;
  }
  if (mode == DB_MODE_RW && a->data_size > 0 && a->rdzv_txid != 0) {
    /* Remote dirty release: the publish PUT straight into home's stable
     * buffer (the landing advertised in this grant, or in the PUBLISH_CTS that
     * answered the announce).  Pair the release packet with the write
     * completion; the transition and the next grant run only once the bytes
     * are fully placed. */
    struct lock_release_landed_ctx_s *ctx =
        (struct lock_release_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db_h = arts_shared_copy(db->self_cb);
    arts_net_rdzv_expect(a->rdzv_txid, a->data_size, lock_release_landed_cb,
                         lock_release_landed_discard, ctx);
    return;
  }
  /* Anything else carries no bytes: the home's own write release commits
   * without a message, so a payload reaches the home only one-sided. */
#endif /* ARTS_USE_CXL */

  lock_release_commit(db, cache, mode);
}

/* A destroy does not tear the home down on arrival.  The program orders it
 * after every hold's release, but a release is fire-and-forget, and nothing
 * orders the delivery of the release and the destroy: the home may still
 * hold the lock for a holder whose release is in flight, carrying a counter
 * decrement and, outside the CXL store, a one-sided PUT into the home's
 * buffer.  Tearing down first would free that buffer under the PUT, and the
 * release would find no block, which ends the run.  So the destroy MARKS the
 * state word and whichever of it and the last release reaches the zero edge
 * performs the teardown; marking and reading the counts commit in one CAS, so
 * neither can conclude the other will do it.
 *
 * The mark delays the slot's return, and with it the destroy round and the
 * return of the block's name: until the teardown no other block can carry
 * the name, so nothing but the block's own trailing releases meets the
 * mark. */
void arts_db_destroy_arrived(struct arts_db_s *db) {
  uint32_t grant;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    next = excl_compute_next(cur, EXCL_OP_TEARDOWN, &grant);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  if (grant == LOCK_GRANT_DESTROY) {
    arts_excl_home_teardown(db, db->cache.db_guid);
  }
}

/* ===== arts_db_acquire_is_serialized ===================================
 * EXCL: both RW and RO are blocking locks — both are GUID-serialized so
 * the engine acquires them in a global order (deadlock-free lock ordering). */
bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode) {
  return mode == DB_MODE_RW || mode == DB_MODE_RO;
}

/* ===== arts_db_cache_init ==============================================
 * Initialize the per-rank cache for the EXCL protocol.  For EXCL, the home-rank
 * lock_state and the per-cache cache_state single word are the coherence state;
 * arts_db_cache_common_init handles the shared fields (db_guid, db_size,
 * home-directory init).
 *
 * Creator hold: arts_db_create defaults to an RW acquire (OCR contract; only
 * ARTS_DB_PROP_NO_ACQUIRE skips it), so the creator EDT must hold the lock RW
 * exactly like any granted writer — otherwise its matching arts_db_release (or
 * the EDT-epilogue auto-release) would run against a hold that was never taken.
 * For the creator/home kinds we therefore SEED the cache held in RW
 * (rw_state=GRANT, rw_count=1); the home lock_state is seeded w=1 in
 * arts_db_home_init.  The release path drives both back to 0 — the standard
 * acquire/release pair, no protocol-specific create bookkeeping.  (A create
 * that takes no hold has both words reset to idle while its home's descriptor
 * is built, on the home's own create and at the arrival of another rank's
 * create alike, mirroring the single-owner arms.) */
void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank) {
  uint64_t seed = 0ULL; /* rw_state=ro_state=IDLE, both counts 0 */
  if (kind == ARTS_DB_INIT_CREATOR_HOME ||
      kind == ARTS_DB_INIT_CREATOR_REMOTE) {
    /* Creator holds RW: GRANT + one writer. */
    seed = CACHE_MAKE(CACHE_ST_GRANT, CACHE_ST_IDLE, 1u, 0u);
  }
  atomic_store_explicit(&c->cache_state, seed, memory_order_relaxed);
  arts_lf_stack_init(&c->ro_pending);
  arts_lf_stack_init(&c->rw_pending);
#ifndef ARTS_USE_CXL
  atomic_store_explicit(&c->announce_source, (arts_shared_ptr_t)NULL,
                        memory_order_relaxed);
  atomic_store_explicit(&c->home_pub_rdzv.addr, 0u, memory_order_relaxed);
  atomic_store_explicit(&c->home_pub_rdzv.key, 0u, memory_order_relaxed);
  atomic_store_explicit(&c->home_pub_rdzv.txid, 0u, memory_order_relaxed);
#endif
  arts_db_cache_common_init(c, db_guid, db_size, kind, creator_rank);
}

/* ===== arts_db_cache_destructor =========================================
 * free parked nodes only, no wake: a waiter still parked is an acquire the
 * destroy contract excludes.
 *
 * Destructor runs at refcount 0 as the SOLE owner of the object; no concurrent
 * actor remains, so it is the single safe drainer of the parked-waiter stacks.
 * Destroy itself is just the route-slot detach (CAS value→NULL + drop the
 * install ref). */
void arts_db_cache_destructor(struct arts_db_cache_s *cache) {
  if (cache == NULL) {
    return;
  }
#ifndef ARTS_USE_CXL
  /* A registered continuation holds a count on this descriptor, and the
   * teardown sweep empties the slot before the install's count goes. */
  assert(atomic_load_explicit(&cache->announce_source, memory_order_relaxed) ==
             NULL &&
         "a descriptor ends with no landing-less release registered");
#endif
  arts_db_cache_common_destroy_pre(cache); /* buffer-NULL FIRST */
  /* Drain + free the parked-waiter stacks (empty in the normal case — a legit
   * destroy has no outstanding acquirers). */
  for (arts_lf_stack_t *q = &cache->ro_pending;; q = &cache->rw_pending) {
    arts_lf_link_t *node = arts_lf_stack_drain(q);
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      struct arts_db_excl_waiter_s *w =
          ARTS_CONTAINER_OF(node, struct arts_db_excl_waiter_s, link);
      arts_free(w);
      node = nx;
    }
    if (q == &cache->rw_pending) {
      break;
    }
  }
  arts_db_cache_common_destroy_post(cache); /* snapshot free → home teardown */
}

/* Retract nothing: on this arm a create that takes no hold rewrites the whole
 * cache word to idle already, so no copy claim survives it. */
void arts_db_create_retract_creator_copy(struct arts_db_s *db) { (void)db; }

/* ===== arts_db_create_install_home_buffer ================================
 * EXCL home init: the home leaves a create holding the block's storage.
 *
 * Where the home is the canonical backing store, that storage is its own
 * buffer, its bytes unspecified until a holder writes them: the first GRANT
 * carries whatever it holds to the requester, and the requester's first RW
 * release sends the updated contents back via EXCL_RELEASE publish.
 *
 * Where the block's bytes live in a store of their own, this is the home's
 * handle on that store — a working copy the home's own turns fetch into and
 * purge out of, or the store itself where no copy is kept.  Nothing is
 * invented there: a create's bytes are the creator's, and the handle is made
 * against the store the caller must already have recorded. */
void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size) {
  if (db_size > 0) {
    arts_db_buf_write_inplace(cache, /*data=*/NULL, db_size);
  }
}

/* ===== arts_send_db_excl_request ========================================
 * Send MSG_DB_EXCL_REQUEST to the home rank.  Self-send (home == this rank)
 * runs the request body on the requester's descriptor, which is the home's
 * (arts_db_on_self).  Remote send goes via the transport. */
#ifndef ARTS_USE_CXL
/* Materialize this rank's stable buffer (EXCL's fixed-address backing store)
 * and advertise it as the grant landing: the grant PUT installs IN PLACE,
 * preserving the address across the DB's whole lifetime.  A request may
 * leave while this rank holds the other axis's grant, with holders in the
 * buffer; its grant's bytes still land only while the rank holds no grant
 * and so has no holder: the home issues a write grant once every read grant
 * came back, and a read grant once no write turn is out, the requester's
 * own included, and a grant comes back only after its last holder released.
 * A fresh txid is drawn per request (each request is served by at most one
 * grant).  False only when no payload can move here; a sized block whose
 * buffer cannot be advertised is fatal, since the home refuses a landing-less
 * request for a block with bytes. */
static bool lock_stable_landing(struct arts_db_cache_s *cache,
                                struct arts_rdzv_landing_s *out) {
  *out = ARTS_RDZV_NO_LANDING;
  uint64_t fetch_size = arts_db_first_fetch_size(cache);
  if (fetch_size == 0 || arts_global_rank_count <= 1) {
    return false;
  }
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf == NULL) {
    /* First touch: materialize the one stable buffer (bytes unspecified —
     * the grant PUT fully overwrites it before any drained waiter reads, and
     * a grant with no PUT is one for a block nobody has written).
     * fetch_size may be the GUID bound — an ALLOCATION size only; the DB's
     * size is declared exclusively by the wire (prepare never records it). */
    arts_db_buf_prepare_inplace(cache, fetch_size);
    h = arts_db_buf_acquire(cache);
    buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  }
  if (buf == NULL ||
      !arts_net_rdzv_local(buf->data, fetch_size, &out->addr, &out->key)) {
    ARTS_ERROR("lock: stable buffer is unplaced or not fabric-registered — "
               "one-sided grant requires the registered pool");
  }
  out->txid = arts_net_rdzv_txid_next();
  arts_db_buf_release(&h);
  return true;
}
#endif /* ARTS_USE_CXL */

void arts_send_db_excl_request(struct arts_db_cache_s *cache,
                               arts_db_access_mode_t mode) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  uint64_t token = arts_db_token(arts_db_of_cache(cache));
  if (home_rank == arts_global_rank_id) {
    /* Self-send: the requester's cache is the home's descriptor, which an
     * acquire on the home rank reaches only once installed, and on which the
     * request body runs inline.  The home is the canonical store, so its own
     * grant is data-less and no landing is advertised.  The body can answer
     * the request inline (its grant), dropping the request's count, and run
     * on after it: it runs under a count of its own.  A descriptor no longer
     * live was retired, outside the contract: a write request ends the run,
     * and a read request is answered GONE to this rank's own request, as on
     * the wire. */
    struct arts_db_excl_request_args_s args = {
        .requester = arts_global_rank_id,
        .db_guid = db_guid,
        .mode = (uint32_t)mode,
        .rdzv = ARTS_RDZV_NO_LANDING,
        .token = token,
    };
    if (mode == DB_MODE_RW) {
      arts_db_on_self(arts_db_of_cache(cache), "MSG_DB_EXCL_REQUEST",
                      arts_handler_db_excl_request, &args);
    } else {
      arts_db_read_on_self(arts_db_of_cache(cache), "MSG_DB_EXCL_REQUEST",
                           arts_handler_db_excl_request, &args, token, 0u);
    }
    return;
  }
  /* Zeroed outside every conditional: no arm may reach the send with stack
   * garbage where a landing would be. */
  struct arts_rdzv_landing_s rdzv = ARTS_RDZV_NO_LANDING;
#ifndef ARTS_USE_CXL
  (void)lock_stable_landing(cache, &rdzv);
#endif
  struct arts_msg_excl_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_REQUEST);
  p.db_guid = db_guid;
  p.mode = (uint32_t)mode;
  p.pad = 0u;
  p.rdzv.addr = rdzv.addr;
  p.rdzv.key = rdzv.key;
  p.rdzv.txid = rdzv.txid;
  p.token = token;
  if (mode != DB_MODE_RO ||
      !arts_net_send_held_read((int)home_rank, (char *)&p, sizeof(p))) {
    arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  }
}

/* Serve exactly `expected` waiters from `q` — the parked population the
 * caller's CAS, the one that starts serving the axis (a grant's commit; a
 * write grant's for both axes), counted, which is exact: arrivals under a
 * held grant self-serve (never push), and a waiter parks only on its own
 * axis's request, so everything that CAS counted parked on the axis is
 * parked (or about to be).
 * Its committer is the SOLE drainer; each whole-stack atomic-exchange batch
 * is consumed once (exactly-once serve).  A counted waiter may not have
 * pushed yet:
 * between the CAS that counted it and its push it only allocates and fills
 * its small node (no lock, no wait), and the drain waits for that by
 * re-draining.
 * Serving = resolve + cursor-advance + account, in that order; it does NOT
 * touch the count (the count was carried by the waiter's acquire CAS —
 * "counted ⟹ will park"). */
static void lock_drain_pending(arts_lf_stack_t *q, uint32_t expected) {
  uint32_t served = 0;
  while (served < expected) {
    if (arts_lf_stack_empty(q)) {
      continue; /* a counted waiter's push is still on its way */
    }
    arts_lf_link_t *node = arts_lf_stack_drain(q);
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      struct arts_db_excl_waiter_s *w =
          ARTS_CONTAINER_OF(node, struct arts_db_excl_waiter_s, link);
      /* Resolve the slot on the installed buffer, let the serialized walk
       * past this slot, and account (which may hand the payload to depv and
       * schedule the EDT when acquire_remaining reaches 0). */
      ARTS_DEP_WAITER_CHECK(w->edt, w->edt_guid, w->slot);
      arts_db_resolve_slot_cached(w->edt, w->slot);
      arts_free(w);
      served++;
      node = nx;
    }
  }
  if (served != expected) {
    ARTS_ERROR("lock: a drain served %u waiters where its transition counted "
               "%u",
               served, expected);
  }
}

#ifdef ARTS_USE_CXL
/* ===== The two funnels =================================================
 *
 * The block's bytes live in its store, not on the wire.  The transfer through
 * the store happens at a rank's two ownership edges and nowhere else: a grant
 * names the store and the grantee FETCHES it where the grant is applied,
 * before the CAS that admits anyone, and the last release of a write turn
 * PURGES the working copy back into the store before the right is returned.
 * Each transfer is the flush and the copy, run synchronously on whatever
 * thread reaches the edge; nothing is deferred, and nothing is acknowledged
 * beyond the protocol's own release.  Acquires and releases between the two
 * edges touch the working copy alone.  Both funnels are the same on either
 * residency; what "bring" and "write back" mean is the two bodies at the end
 * of this block. */

/* The arm's own observables. */
_Atomic(uint64_t) arts_cxl_fetches;
_Atomic(uint64_t) arts_cxl_purges;

/* The residency seam: declared once here, defined exactly once per residency,
 * and called only from the two shared funnels below — which have already
 * validated the store, taken the buffer ref and read the size. */
static void cxl_fetch_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf);
static void cxl_purge_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf);
#if !defined(ARTS_CXL_STAGED) && !defined(ARTS_CXL_DIRECT)
#error "a CXL build names a residency"
#endif

/* A SIZED block must know its store address.  A create records the
 * store before the block can be asked for and every grant names it, so a zero
 * here is a create that skipped its allocation or a grant that carried none —
 * the same defect, with the same answer, on either residency.  It lives in the
 * shared part for that reason: the slot rule is what it checks, not a funnel.
 * A block whose declared size is 0 is exempt: it has no bytes, so it has no
 * store and a grant for it carries address 0 legitimately. */
static void cxl_slot_required(const struct arts_db_cache_s *cache,
                              const char *edge) {
  if (arts_db_cxl_slot_addr(cache) == 0 &&
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) != 0) {
    ARTS_ERROR("cxl: guid %lu has no slot at its %s edge",
               (unsigned long)cache->db_guid, edge);
  }
}

/* Bring the block's canonical bytes under this rank's grant.  Runs before the
 * grant's admitting CAS, while the granted axis still rests at REQ, so every
 * acquire of it is parked and nothing reads or writes the working copy being
 * filled.  The buffer ref and the granted request's count are held across it,
 * and the slot outlives every turn: nothing reclaims it within a run.
 * The request's count keeps the descriptor's destructor away, so a working copy
 * is missing here only when the ensure could not allocate one — and a grant
 * whose cohort cannot be served is a hang, never a soft drop. */
static void cxl_fetch_working_copy(struct arts_db_cache_s *cache) {
  uint64_t n = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  cxl_slot_required(cache, "grant");
  if (n == 0) {
    return; /* a zero-size block has no bytes and no store */
  }
  (void)arts_db_buf_ensure(cache, n);
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf == NULL) {
    ARTS_ERROR("cxl: guid %lu has no working copy of %llu bytes to fetch its "
               "grant into",
               (unsigned long)cache->db_guid, (unsigned long long)n);
  }
  cxl_fetch_body(cache, buf);
  arts_db_buf_release(&h);
  atomic_fetch_add_explicit(&arts_cxl_fetches, 1u, memory_order_relaxed);
}

/* Return this rank's turn's bytes to the block's slot.
 * Synchronous on the releasing worker: the zero edge and the cache word's
 * return to IDLE commit in one CAS before this runs, so a local acquire
 * arriving meanwhile parks or requests and cannot self-serve out of a working
 * copy that is being drained — a protection that holds only while the copy
 * completes before the release is committed or sent.
 *
 * PRECONDITION, enforced rather than assumed: the caller holds the turn whose
 * zero edge this is, and the store is the one this block's creator allocated.
 * One block has one store because its creator mints it once. */
static void cxl_purge_working_copy(struct arts_db_cache_s *cache) {
  uint64_t n = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  cxl_slot_required(cache, "release");
  if (n == 0) {
    return;
  }
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf == NULL) {
    /* A holder never gets here, a destroy notwithstanding: only the
     * descriptor's destructor empties a published cache's slot, and the
     * holder's pin defers it.  Nothing is written. */
    arts_db_buf_release(&h);
    return;
  }
  cxl_purge_body(cache, buf);
  arts_db_buf_release(&h);
  atomic_fetch_add_explicit(&arts_cxl_purges, 1u, memory_order_relaxed);
}

#ifdef ARTS_CXL_STAGED
/* Staged residency: the working copy is DRAM, so the bytes are reloaded out of
 * the block's store and copied in.  The consumer flush precedes the read: this
 * rank's private lines may be clean stale copies of the store. */
static void cxl_fetch_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf) {
  uint64_t n = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  const void *slot = (const void *)(uintptr_t)arts_db_cxl_slot_addr(cache);
  arts_cxl_flush_consumer(slot, (size_t)n);
  memcpy(buf->data, slot, (size_t)n);
}

/* Staged residency: the turn's bytes are copied out of the DRAM working copy
 * and the producer flush follows the write. */
static void cxl_purge_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf) {
  uint64_t n = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  void *slot = (void *)(uintptr_t)arts_db_cxl_slot_addr(cache);
  memcpy(slot, buf->data, (size_t)n);
  arts_cxl_flush_producer(slot, (size_t)n);
}
#endif /* ARTS_CXL_STAGED */

#ifdef ARTS_CXL_DIRECT
/* The working bytes ARE the block's store here: the fetch's arts_db_buf_ensure
 * adopted the slot, so this descriptor names it and there is nothing to copy.
 * A fetch is the consumer flush that makes this rank's private lines the
 * store's. */
static void cxl_fetch_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf) {
  arts_cxl_flush_consumer(
      buf->data,
      (size_t)atomic_load_explicit(&cache->db_size, memory_order_relaxed));
}

/* A purge is the producer flush that publishes this turn's writes to the
 * store.  It runs before the release is committed or sent, which is what makes
 * it precede every onward admission. */
static void cxl_purge_body(struct arts_db_cache_s *cache,
                           struct arts_db_buffer_s *buf) {
  arts_cxl_flush_producer(
      buf->data,
      (size_t)atomic_load_explicit(&cache->db_size, memory_order_relaxed));
}
#endif /* ARTS_CXL_DIRECT */
#endif /* ARTS_USE_CXL */

/* ===== arts_handler_db_acquire =========================================
 * The coherent acquire of one dep — protocol-agnostic signature; the driver's
 * acquire_one_dep calls it.
 *
 * item is this rank's pre-pinned db_s of the block; args is {edt, db_guid,
 * slot}; mode is read from depv[slot].mode.
 *
 * Single-atom acquire: ONE CAS carries {count++, decision} together (see
 * cache_compute_next in arbiters.c for why the atomicity is load-bearing).
 * The action decides where this acquire is served:
 *   SELF_SERVE  a grant is held (the write grant serves readers too) — serve
 *               the dep directly.  It never touches the pend stacks, which
 *               keeps the parked population equal to the counts a later
 *               grant CAS reads, and allocates no node.
 *   SEND_*      this acquire opened its axis's request: park the waiter
 *               FIRST, then send — by the time any grant for the request can
 *               exist, the opener's node is already drainable.
 *   PARK        its axis's request is out: park on it.  The transition that
 *               serves it (the request's grant) serves exactly the population
 *               it counted, so a node whose push trails that CAS is awaited,
 *               never lost. */
void arts_handler_db_acquire(void *item, void *args) {
  struct arts_db_s *db = (struct arts_db_s *)item;
  struct arts_db_acquire_args_s *a = (struct arts_db_acquire_args_s *)args;
  struct arts_edt_s *edt = a->edt;
  unsigned int slot = a->slot;
  struct arts_db_cache_s *cache = &db->cache;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  arts_db_access_mode_t mode = depv[slot].mode;

#ifndef ARTS_USE_CXL
  if (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id) {
    /* First use of a block whose create took no hold: its storage was left
     * for whoever uses it first, and under this retention only the home
     * may hold the canonical copy — so if the block has none, this acquiring
     * thread allocates it, on its own node.  A no-op for every other block:
     * the home's buffer exists from create and a requester materializes its
     * own before it asks. */
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
  }
#else
  /* The home materializes nothing here: it is an ordinary participant, and a
   * working copy is placed by the grant's fetch that fills it — this arm's
   * single materialization point. */
#endif /* ARTS_USE_CXL */

  bool write = mode == DB_MODE_RW;
  arts_lf_stack_t *q = write ? &cache->rw_pending : &cache->ro_pending;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = write ? cache_compute_next(cur, CACHE_OP_ACQ_RW, &act)
                 : cache_compute_next(cur, CACHE_OP_ACQ_RO, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu has more %s acquires counted on one rank "
                 "than its cache word can hold (word=%llx)",
                 (unsigned long)cache->db_guid, write ? "write" : "read",
                 (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));

  if (act == CACHE_ACT_SELF_SERVE) {
    /* Served exactly as a drained waiter is, from the turn this rank holds. */
    uint8_t census = arts_db_census_serving(false);
    arts_db_resolve_slot_cached(edt, slot);
    arts_db_census_served(census);
    return;
  }

  /* SEND_* / PARK: park the waiter.  Push BEFORE any send so the node is
   * drainable before a grant for this round can arrive.  This waiter is
   * counted already, so a drainer may be waiting for the push: only the
   * node's small allocation and fill lie before it.  From the push on the
   * node is the drainer's, which may already have served the slot: neither
   * the node nor the slot is touched again here. */
  assert(act == CACHE_ACT_PARK || act == CACHE_ACT_SEND_RW ||
         act == CACHE_ACT_SEND_RO);
  struct arts_db_excl_waiter_s *w =
      (struct arts_db_excl_waiter_s *)arts_malloc(sizeof(*w));
  w->edt = edt;
  ARTS_DEP_WAITER_SET(w, edt);
  w->slot = slot;
  arts_sched_fuzz_point();
  arts_lf_stack_push(q, &w->link);

  /* The node is the drainer's now, yet the slot's pin, borrowed here, still
   * holds `cache` across the request's count and the send below, a self-sent
   * request body included: every EXCL dependence is serialized, so this runs
   * in the EDT's walk, which owes the EDT an account until it returns, and
   * no resolution of the slot can schedule the EDT (whose release drops the
   * pin) before then.  A non-serialized EXCL dependence would break it. */
  if (act == CACHE_ACT_SEND_RW || act == CACHE_ACT_SEND_RO) {
    arts_db_axis_take(db);
  }
  if (act == CACHE_ACT_SEND_RW) {
    arts_send_db_excl_request(cache, DB_MODE_RW);
  } else if (act == CACHE_ACT_SEND_RO) {
    arts_send_db_excl_request(cache, DB_MODE_RO);
  }
}

/* ===== arts_handler_db_excl_grant =======================================
 * An answer — grant arrived at the requester rank.  payload is the wire
 * packet alone; size is its byte count.
 *
 *   (1) The descriptor is the one the token names, which the request's count
 *       keeps.  On a retired one a write grant commits nothing, and the count
 *       goes once any bytes in flight have landed; a read grant commits
 *       whatever the tag shows and decides in its CAS, which reads owed
 *       (unreachable: the destroy's notice follows this grant's return).
 *   (2) A payload sent one-sided must land BEFORE the CAS so drained waiters
 *       observe it: the commit waits for the write completion.
 *   (3) CAS the single word: RW grant Q→GRANT (action DRAIN_RW); RO grant
 *       Q→GRANT with readers counted (DRAIN_RO) or Q→IDLE with none
 *       (REL_RO), decided in that one CAS.
 *   (4) Run the action after the CAS commits (mirrors the home grant path:
 *       compute decides, the pop/drain/send runs after).
 *
 * A grant's committer is the SOLE drainer of the pend stacks it serves: a
 * write grant serves the writers its CAS counted and the readers it counted
 * parked on the read request, holders now under the turn; a read grant the
 * readers its CAS counted, or, with none, returns at once.  Those are
 * exactly the parked population (arrivals under a held grant self-serve and
 * never park), and lock_drain_pending consumes exactly that many nodes —
 * serving is exactly-once with no other drain path that could run against a
 * later round. */

static void lock_send_release_ro(struct arts_db_cache_s *cache);

/* What a committed grant transition owes, in order, and the request's count
 * last: the CAS closed the granted axis.  `cur` and `next` are the CAS's
 * words.  A write grant serves its writers, then the readers parked on the
 * read request, which its CAS made holders under the turn (the request stays
 * out, covered): the turn's zero edge waits for every one of them. */
static void lock_grant_apply(struct arts_db_s *db, arts_guid_t db_guid,
                             arts_db_access_mode_t mode, uint64_t cur,
                             uint64_t next, uint32_t act) {
  struct arts_db_cache_s *cache = &db->cache;
  switch (act) {
  case CACHE_ACT_DRAIN_RW:
    lock_drain_pending(&cache->rw_pending, CACHE_RW_CNT(cur));
    /* Readers are counted with the write grant not held only while the read
     * request is out, so a count here is the readers parked on it. */
    if (CACHE_RO_CNT(cur) != 0u) {
      INCREMENT_NUM_DB_READ_COVERED_BY(1);
      lock_drain_pending(&cache->ro_pending, CACHE_RO_CNT(cur));
    }
    break;
  case CACHE_ACT_DRAIN_RO:
    lock_drain_pending(&cache->ro_pending, CACHE_RO_CNT(next));
    break;
  case CACHE_ACT_REL_RO:
    /* The read grant found no reader: its CAS closed the request, and the
     * grant goes back at once. */
    lock_send_release_ro(cache);
    break;
  case CACHE_ACT_LATE:
    if (mode == DB_MODE_RO && CACHE_OWED(cur) != 0u) {
      ARTS_ERROR("lock: guid %lu got a read grant after its destroy's notice "
                 "(word=%llx)",
                 (unsigned long)db_guid, (unsigned long long)cur);
    }
    ARTS_ERROR("lock: guid %lu got a %s grant it has no request out for "
               "(word=%llx)",
               (unsigned long)db_guid, mode == DB_MODE_RW ? "write" : "read",
               (unsigned long long)cur);
    break;
  default:
    break;
  }
  arts_db_axis_drop(db, 1u);
}

#ifdef ARTS_USE_CXL
/* Apply a grant: fetch, then the one CAS that admits the cohort.  The fetch
 * must precede that CAS — once the axis reads GRANT an arriving acquire
 * self-serves out of the working copy — and it is taken only for a grant the
 * CAS will admit under, decided on the word the CAS then compares.  A word
 * that moved meanwhile is re-decided, and a fetch already taken stands.  That
 * holds because the granted axis stays at REQ until this CAS, so nothing
 * admits a holder of the copy in between.  A read grant that finds no reader
 * fetches nothing: its CAS closes the request, so a reader that arrives after
 * it opens a request of its own instead of reading a working copy no fetch
 * filled. */
static void lock_grant_commit(struct arts_db_s *db, arts_guid_t db_guid,
                              arts_db_access_mode_t mode) {
  struct arts_db_cache_s *cache = &db->cache;
  bool write = mode == DB_MODE_RW;
  bool fetched = false;
  uint32_t act;
  uint64_t cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  uint64_t next;
  for (;;) {
    next = write ? cache_compute_next(cur, CACHE_OP_GRANT_RW, &act)
                 : cache_compute_next(cur, CACHE_OP_GRANT_RO, &act);
    if (!fetched && (act == CACHE_ACT_DRAIN_RW || act == CACHE_ACT_DRAIN_RO)) {
      cxl_fetch_working_copy(cache);
      fetched = true;
      cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      continue;
    }
    if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
      break;
    }
  }
  lock_grant_apply(db, db_guid, mode, cur, next, act);
}
#else
/* Steps (3)+(4) of the grant: the cache_state transition + what it owes.
 * Factored out so the rendezvous continuation (grant bytes landed) runs the
 * identical commit. */
static void lock_grant_commit(struct arts_db_s *db, arts_guid_t db_guid,
                              arts_db_access_mode_t mode,
                              const struct arts_rdzv_landing_s *pub) {
  struct arts_db_cache_s *cache = &db->cache;

  /* Stash home's publish landing for this grant's eventual RW release —
   * BEFORE the CAS that lets local writers run (the single RW releaser
   * consumes it). */
  if (mode == DB_MODE_RW && pub != NULL) {
    atomic_store_explicit(&cache->home_pub_rdzv.addr, pub->addr,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_pub_rdzv.key, pub->key,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_pub_rdzv.txid, pub->txid,
                          memory_order_release);
  }

  bool write = mode == DB_MODE_RW;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = write ? cache_compute_next(cur, CACHE_OP_GRANT_RW, &act)
                 : cache_compute_next(cur, CACHE_OP_GRANT_RO, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  lock_grant_apply(db, db_guid, mode, cur, next, act);
}
#endif /* ARTS_USE_CXL */

#ifndef ARTS_USE_CXL
/* Rendezvous continuation: the grant bytes have fully landed IN PLACE in this
 * rank's stable buffer (EXCL's fixed-address install; this rank holds no
 * grant while one is in flight to it — see lock_stable_landing).  Nothing to
 * install; run the commit.  The context borrows the request's count: the
 * axis stays open until the commit this callback runs. */
struct lock_grant_landed_ctx_s {
  struct arts_db_s *db; /* the token's descriptor */
  arts_guid_t db_guid;
  arts_db_access_mode_t mode;
  struct arts_rdzv_landing_s pub;
  /* The descriptor was retired when the pairing was registered: the
   * request's count is this context's, since no sweep reaches it. */
  bool owned;
};

static void lock_grant_landed_cb(void *arg) {
  struct lock_grant_landed_ctx_s *ctx = (struct lock_grant_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->db;
  if (ctx->mode == DB_MODE_RW && arts_db_token_retired(db, ctx->db_guid)) {
    /* A write grant retired before or while the pairing was outstanding: the
     * bytes have landed in the stable buffer, nothing is admitted, and the
     * count goes only now, after them.  A read grant decides in its
     * commit's CAS. */
    arts_free(ctx);
    arts_db_axis_drop(db, 1u);
    return;
  }
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  lock_grant_commit(db, ctx->db_guid, ctx->mode, &ctx->pub);
  arts_db_census_served(census);
  arts_free(ctx);
}

/* The teardown found the bytes never landed, and none can land now (reclaim
 * runs after the endpoint closed); the landing is the stable buffer and `pub`
 * names the home's.  The context drops the request's count only when it owns
 * it. */
static void lock_grant_landed_discard(void *arg) {
  struct lock_grant_landed_ctx_s *ctx = (struct lock_grant_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->owned ? ctx->db : NULL;
  arts_free(ctx);
  if (db != NULL) {
    arts_db_axis_drop(db, 1u);
  }
}
#endif /* ARTS_USE_CXL */

#ifdef ARTS_USE_CXL
void arts_handler_db_excl_grant(void *payload, size_t size) {
  struct arts_msg_excl_grant_packet_s *p =
      (struct arts_msg_excl_grant_packet_s *)payload;
  if (size != sizeof(*p) || p->rdzv_txid != 0) {
    ARTS_ERROR("cxl: a grant from rank %u carries a payload; on this arm a "
               "grant carries the block's slot and nothing else",
               p->header.rank);
  }
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  if (p->mode == DB_MODE_RW && arts_db_token_retired(db, p->db_guid)) {
    /* A write grant retired mid-flight: no landing exists on this arm, so
     * only the count goes.  A read grant decides in its commit's CAS. */
    arts_db_axis_drop(db, 1u);
    return;
  }
  excl_grant_on(db, p);
}

static void excl_grant_on(struct arts_db_s *db,
                          const struct arts_msg_excl_grant_packet_s *p) {
  arts_db_access_mode_t mode = (arts_db_access_mode_t)p->mode;
  struct arts_db_cache_s *cache = &db->cache;
  /* Hinted first touch: the size may still be unlearned here, and the fetch
   * needs it. */
  arts_db_cache_learn_size(cache, p->data_size);
  /* The grant names the block's slot in the landing's address field, and
   * nothing else: the landing's key and txid are unread here.
   * A rank that created the block, or learned it from an earlier grant,
   * already knows the slot and records nothing.  A zero address is legal for
   * a zero-size block, which has none. */
  (void)arts_db_cxl_slot_record(cache, p->pub.addr);
  uint8_t census = arts_db_census_serving_from(p->header.rank);
  lock_grant_commit(db, p->db_guid, mode);
  arts_db_census_served(census);
}
#else
void arts_handler_db_excl_grant(void *payload, size_t size) {
  struct arts_msg_excl_grant_packet_s *p =
      (struct arts_msg_excl_grant_packet_s *)payload;
  /* No bytes trail a grant: a remote grant's payload travels one-sided. */
  assert(size == sizeof(*p));
  (void)size;
  excl_grant_on(arts_db_from_token(p->token, p->db_guid), p);
}

/* On a retired descriptor a write grant commits nothing; a read grant's
 * commit decides in its CAS. */
static void excl_grant_on(struct arts_db_s *db,
                          const struct arts_msg_excl_grant_packet_s *p) {
  arts_db_access_mode_t mode = (arts_db_access_mode_t)p->mode;
  struct arts_db_cache_s *cache = &db->cache;
  bool retired = arts_db_token_retired(db, p->db_guid);
  bool commits = mode == DB_MODE_RO || !retired;

  if (commits) {
    /* Hinted first touch: the size may still be unlearned here. */
    arts_db_cache_learn_size(cache, p->data_size);
  }

  struct arts_rdzv_landing_s pub = {p->pub.addr, p->pub.key, p->pub.txid};

  if (p->rdzv_txid != 0) {
    /* The grant payload travels one-sided into our stable buffer; pair this
     * packet with the write completion (either order), then commit.  The
     * bytes land in this descriptor's own buffer, so even a retired one keeps
     * its count until they have. */
    struct lock_grant_landed_ctx_s *ctx =
        (struct lock_grant_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db = db;
    ctx->db_guid = p->db_guid;
    ctx->mode = mode;
    ctx->pub = pub;
    ctx->owned = retired;
    arts_net_rdzv_expect(p->rdzv_txid, p->data_size, lock_grant_landed_cb,
                         lock_grant_landed_discard, ctx);
    return;
  }
  if (!commits) {
    arts_db_axis_drop(db, 1u); /* nothing in flight */
    return;
  }

  /* Same-rank or data-less grant: nothing to land; commit. */
  uint8_t census = arts_db_census_serving_from(p->header.rank);
  lock_grant_commit(db, p->db_guid, mode, &pub);
  arts_db_census_served(census);
}
#endif /* ARTS_USE_CXL */

/* ===== The destroy's notice and GONE ====================================
 * A read request may still be out when its block's destroy reaches this
 * rank: covered by this rank's write permission, whose readers released
 * before the destroy, it may still be on its way to the home when the
 * teardown runs.  The notice then defers its answer to the request's closer,
 * and the request, reaching the torn-down word or no block, is answered
 * GONE.  The teardown's count of the destroy answers deferred to a read
 * request and not yet sent: */
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
#define LOCK_NOTICE_OWED_COUNT(n) arts_db_notice_answers_owed_add(n)
#else
#define LOCK_NOTICE_OWED_COUNT(n) ((void)0)
#endif

bool arts_db_notice_defer(struct arts_db_s *db, uint64_t home_token) {
  struct arts_db_cache_s *cache = &db->cache;
  db->notice_home_token = home_token;
  arts_sched_fuzz_point(); /* widen the retire<->decision window */
  /* With no read request out the step decides on its acquire load and writes
   * nothing.  That load cannot read the word as idle while a request is out:
   * the only step from idle to a request out is a reader's opening CAS
   * (arts_handler_db_acquire), which a notice inside the destroy contract is
   * ordered after, and no closer opens a request. */
  uint32_t act;
  uint64_t cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  uint64_t next;
  for (;;) {
    next = cache_compute_next(cur, CACHE_OP_NOTICE, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu was told of its destroy twice (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
    if (next == cur ||
        atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
      break;
    }
  }
  if (act != CACHE_ACT_DEFER) {
    return false;
  }
  LOCK_NOTICE_OWED_COUNT(1);
  INCREMENT_NUM_DB_NOTICE_DEFERRED_BY(1);
  return true;
}

/* GONE, an answer: this rank's read request found the block torn down at its
 * home, or no block.  It reads no tag: one CAS closes the request and decides
 * from its pre-image.  Readers parked on the request (counted with no write
 * grant held) end the run naming the block, and an answer the destroy owes
 * goes, with the token the notice stored before its CAS, which this CAS
 * reads from.  No landing is ended: the request's is this rank's stable
 * buffer, or none in the CXL store.  Runs under the read request's count,
 * which it drops at its end. */
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  struct arts_db_cache_s *cache = &db->cache;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = cache_compute_next(cur, CACHE_OP_GONE, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu got GONE with no read request out "
                 "(word=%llx)",
                 (unsigned long)p->db_guid, (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (CACHE_RO_CNT(cur) != 0u && CACHE_RW_ST(cur) != CACHE_ST_GRANT) {
    arts_db_gone_parked(p->db_guid);
  }
  if (act == CACHE_ACT_RETIRED) {
    LOCK_NOTICE_OWED_COUNT(-1);
    arts_send_db_notice_owed(db, db->notice_home_token);
  }
  arts_db_axis_drop(db, 1u);
}

/* ===== arts_send_db_excl_release ========================================
 * Send EXCL_RELEASE to the home.  An RW release's bytes travel by PUT ahead
 * of this packet, which carries their size and the landing's txid; token is
 * nonzero only on the landing-less announce, where it is the releaser's
 * descriptor and the home echoes it in the PUBLISH_CTS.  Nothing acknowledges
 * a release.  RO carries none of these.  Never a self-send. */
void arts_send_db_excl_release(unsigned int home_rank, arts_guid_t db_guid,
                               arts_db_access_mode_t mode, uint64_t token,
                               uint64_t data_size, uint64_t rdzv_txid) {
  uint64_t ds = (mode == DB_MODE_RW) ? data_size : 0u;
  /* The home's own releases commit in place on the descriptor they hold
   * (lock_send_release_rw / _ro); only another rank's leave as a message. */
  assert(home_rank != arts_global_rank_id);

  /* Remote send: control-only — a dirty RW release PUT its bytes into the
   * grant's home landing before this packet; rdzv_txid echoes it for
   * pairing. */
  struct arts_msg_excl_release_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_RELEASE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.mode = (uint32_t)mode;
  p.pad = 0;
  p.token = token;
  p.data_size = ds;
  p.rdzv_txid = rdzv_txid;
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

/* ===== release-edge senders ============================================
 * Called AFTER the release CAS has already moved the state word to IDLE for
 * this phase (so for a self-send, the inline grant handler that follows will
 * CAS the next phase onto an already-IDLE word — no overwrite).
 *
 * Neither edge waits for an acknowledgement.  Under exclusion the home IS the
 * order: it commits and grants only after it has paired the release packet
 * with the payload's write completion, and a request that arrives first simply
 * stays pending because there is no grant to give.  What the payload leg does
 * need is a pin on the source bytes while the one-sided PUT drains them, and
 * that is the PUT's own local-completion callback, not a remote round trip.
 *
 * RW → PUT the dirty bytes into the landing the grant advertised, then send a
 *      control-only release; the buffer ref rides the PUT.
 * RO → data-less notify.
 *
 * A hold that never received a grant (the turn a create on this rank seeded)
 * has the landing its create's credit answer taught, or, before that answer,
 * none, and then there is nowhere to PUT until the home names one: its
 * release announces and returns, and the PUT and the commit run on the CTS's
 * handler (arts_handler_db_excl_cts) as the continuation the release
 * registered on its descriptor. */
static void lock_send_release_rw(struct arts_db_cache_s *cache) {
  unsigned int home = (unsigned int)arts_guid_get_rank(cache->db_guid);
#ifdef ARTS_USE_CXL
  /* The turn's bytes go back to the block's store BEFORE the home hears
   * anything: the home's next act is to grant somebody, and that somebody
   * reads the store.  The home's own turn takes the same two copies every
   * other rank's does, which is why the purge precedes the home-local branch
   * below — a write-back edge that holds only when the home happens to be the
   * writer is not one worth having. */
  cxl_purge_working_copy(cache);
  if (home == arts_global_rank_id) {
    lock_release_commit(arts_db_of_cache(cache), cache, DB_MODE_RW);
    return;
  }
  INCREMENT_NUM_PURGE_RETURN_BY(1);
  arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RW, /*token=*/0u,
                            /*data_size=*/0u, /*rdzv_txid=*/0u);
  return;
#else
  if (home == arts_global_rank_id) {
    /* Home-local RW release: this rank IS home, so the releaser already holds
     * home's authoritative buffer (its in-place writes have landed) and the
     * caller keeps the descriptor pinned across this call.  There is nothing to
     * ship and no ACK to await — apply the home lock_state commit + onward
     * grant directly on the pinned cache. */
    lock_release_commit(arts_db_of_cache(cache), cache, DB_MODE_RW);
    return;
  }
  INCREMENT_NUM_PURGE_RETURN_BY(1);
  arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  const void *data = (buf != NULL) ? buf->data : NULL;
  uint64_t ds = (buf != NULL) ? atomic_load_explicit(&cache->db_size,
                                                     memory_order_relaxed)
                              : 0u;
  /* Consume this grant's home publish landing (1:1 grant:release). */
  struct arts_rdzv_landing_s pub = ARTS_RDZV_NO_LANDING;
  pub.txid = atomic_exchange_explicit(&cache->home_pub_rdzv.txid, 0u,
                                      memory_order_acquire);
  if (pub.txid != 0) {
    pub.addr =
        atomic_load_explicit(&cache->home_pub_rdzv.addr, memory_order_relaxed);
    pub.key =
        atomic_load_explicit(&cache->home_pub_rdzv.key, memory_order_relaxed);
  }
  if (ds > 0u && pub.txid == 0) {
    /* Dirty release from a hold that never received a grant (the
     * creator-seeded RW grant) before its create's credit answer: no landing
     * in the home's copy yet.  The release registers its continuation on the
     * descriptor -- the count, then buf_h, which the continuation's PUT is
     * posted from -- announces and returns.  Nothing of the releasing EDT
     * waits: the home counts this turn until the commit the continuation
     * sends, so every later grant of the block is ordered after it. */
    struct arts_db_s *db = arts_db_of_cache(cache);
    assert(atomic_load_explicit(&cache->announce_source,
                                memory_order_relaxed) == NULL &&
           "one landing-less release registered at a time");
    arts_db_axis_take(db);
    atomic_store_explicit(&cache->announce_source, buf_h, memory_order_release);
    arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RW,
                              arts_db_token(db), ds, /*rdzv_txid=*/0u);
    return; /* buf_h is the continuation's */
  }
  if (ds > 0u && pub.txid != 0) {
    /* Remote dirty release: PUT the dirty bytes straight into home's stable
     * buffer (the landing advertised in the grant) — the global RW lock
     * excludes every reader while they fly — then send the control-only
     * release packet; home pairs {packet, write completion} before it commits
     * and grants onward.  The releaser does not wait: ordering is the home's
     * lock, not an acknowledgement, and a request that arrives before the
     * release simply stays pending because there is no grant to give.  buf_h
     * transfers into the PUT's local completion, which is what pins the source
     * bytes until the fabric drains them. */
    arts_net_put_payload((int)home, pub.addr, pub.key, pub.txid, data, ds,
                         arts_db_buf_ref_release_cb, (void *)buf_h);
    arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RW, /*token=*/0u,
                              ds, pub.txid);
    return; /* buf_h transferred to the PUT */
  }
  /* Data-less release: nothing is in flight from this buffer, so the send
   * carries the whole release and the local ref drops here. */
  arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RW, /*token=*/0u,
                            /*data_size=*/0u, /*rdzv_txid=*/0u);
  arts_db_buf_release(&buf_h);
#endif /* ARTS_USE_CXL */
}

#ifndef ARTS_USE_CXL
/* ===== arts_handler_db_excl_cts =========================================
 * The continuation a landing-less write release registered, run on the
 * descriptor its token names: the PUT of the bytes into the landing the CTS
 * names, under the buffer reference the release left in the slot, which
 * passes into the PUT's local completion; then the commit; then the count the
 * release took, last.  The home tears the block down only after that commit,
 * so the slot is taken before any notice of the block can reach this rank,
 * and the count keeps the descriptor for a notice that retires it once the
 * commit has left. */
void arts_handler_db_excl_cts(const struct arts_msg_publish_cts_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  struct arts_db_cache_s *cache = &db->cache;
  arts_shared_ptr_t buf_h = atomic_exchange_explicit(
      &cache->announce_source, (arts_shared_ptr_t)NULL, memory_order_acquire);
  if (buf_h == NULL) {
    ARTS_ERROR("excl: guid %lu: a PUBLISH_CTS from rank %u answers no "
               "landing-less release of this rank",
               (unsigned long)cache->db_guid, p->header.rank);
  }
  /* The home answers an announce only with a landing. */
  assert(p->landing.txid != 0);
  const struct arts_db_buffer_s *buf =
      (const struct arts_db_buffer_s *)arts_shared_get(buf_h);
  uint64_t ds = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  unsigned int home = (unsigned int)arts_guid_get_rank(cache->db_guid);
  arts_net_put_payload((int)home, p->landing.addr, p->landing.key,
                       p->landing.txid, buf->data, ds,
                       arts_db_buf_ref_release_cb, (void *)buf_h);
  arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RW, /*token=*/0u, ds,
                            p->landing.txid);
  arts_sched_fuzz_point();
  arts_db_axis_drop(db, 1u);
}
#endif /* ARTS_USE_CXL */

static void lock_send_release_ro(struct arts_db_cache_s *cache) {
  unsigned int home = (unsigned int)arts_guid_get_rank(cache->db_guid);
  if (home == arts_global_rank_id) {
    /* Home-local RO release: commit the home lock_state transition + onward
     * grant directly on the pinned cache, as the RW path does. */
    lock_release_commit(arts_db_of_cache(cache), cache, DB_MODE_RO);
    return;
  }
  INCREMENT_NUM_PURGE_RETURN_BY(1);
  arts_send_db_excl_release(home, cache->db_guid, DB_MODE_RO, /*token=*/0u,
                            /*data_size=*/0u, /*rdzv_txid=*/0u);
}

/* ===== arts_db_release_rw / arts_db_release_ro =========================
 * Single-word release: CAS the count down (+ the 0-edge state transition,
 * atomic together) via cache_compute_next, then run the release action it
 * returns.  CACHE_ACT_REL_RW → publish (the last holder of an RW grant, incl.
 * the last reader under it); CACHE_ACT_REL_RO → notify (last RO holder).
 *
 * A count of 0 means this rank holds nothing to release — skip rather than
 * underflow.
 */
/* A create's hold is this arm's ordinary write hold, taken when the block was
 * made; the bytes under it are the cache's own, so the release needs no
 * pointer to them. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  arts_db_release_rw(cache, NULL);
}

/* Nothing to publish: a reader on another rank is admitted only once no rank
 * holds the write turn, so it reads the hold's bytes whenever they were
 * written, and a reader on this rank reads the buffer the writer writes. */
void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)cache;
  (void)payload;
}

void arts_db_publish_created(struct arts_db_cache_s *cache) { (void)cache; }

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)payload;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (CACHE_RW_CNT(cur) == 0u) {
      return; /* nothing held */
    }
    next = cache_compute_next(cur, CACHE_OP_REL_RW, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == CACHE_ACT_REL_RW) {
    lock_send_release_rw(cache);
  }
}

void arts_db_release_ro(struct arts_db_cache_s *cache) {
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (CACHE_RO_CNT(cur) == 0u) {
      return; /* nothing held */
    }
    next = cache_compute_next(cur, CACHE_OP_REL_RO, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == CACHE_ACT_REL_RW) {
    lock_send_release_rw(cache); /* last reader under an RW grant → publish */
  } else if (act == CACHE_ACT_REL_RO) {
    lock_send_release_ro(cache);
  }
}

/* The caller's write hold is counted in wc under rws == GRANT, so the reader
 * joins the open turn (SELF_SERVE): the turn then ends only when rc falls to
 * zero too, and no grant can land in this rank's stable buffer meanwhile.
 * Any other answer means the caller holds no write turn here. */
void arts_db_join_read(struct arts_db_cache_s *cache) {
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = cache_compute_next(cur, CACHE_OP_ACQ_RO, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu has more read acquires counted on one rank "
                 "than its cache word can hold (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
    if (act != CACHE_ACT_SELF_SERVE) {
      ARTS_ERROR("lock: guid %lu: a downgrade found no write turn of its own "
                 "on this rank (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
}
