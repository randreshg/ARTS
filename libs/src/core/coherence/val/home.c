/* SPDX-License-Identifier: Apache-2.0
 *
 * HOME read-source translation unit: defines the HOME-specific
 * arts_handler_db_* / arts_db_* bodies directly (CMake links exactly this TU
 * for a VAL·HOME build) plus the HOME-only wire handlers/senders.
 * Compiled only for ARTS_VALIDITY=VAL with
 * ARTS_READ_SOURCE=HOME (selected in libs/src/core/CMakeLists.txt).
 * Contains NO protocol/read-source preprocessor logic.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/coherence/directory.h"
#include "arts/counter/Preamble.h"
#include "arts/db.h"
#include "arts/edt.h"             /* arts_edt_dep_t (acquire body) */
#include "arts/gas/guid.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"       /* ARTS_ERROR */
#include "arts/system/threads.h"     /* arts_global_rank_id */
#include "arts/transport/net.h"   /* arts_transport_send_async */
#include "arts/transport/protocol.h" /* arts_fill_packet_header, MSG_* */
#include "arts/utils/malloc.h" /* pairing ctx */

/* ===== 8-case acquire dispatch (HOME) ================================
 * Whole arts_handler_db_acquire body for the HOME build.  Diverges from OWNER
 * only on the RO-has-local-data predicate (HOME: is_home||is_owner — home
 * always holds current data via the acknowledged PUBLISH).  The remote-RO,
 * RW-local-fast, and remote-RW paths are the shared helpers
 * (coherence/coherence.c / coherence/grant.c). */
void arts_handler_db_acquire(void *item, void *args) {
  struct arts_db_s *db = (struct arts_db_s *)item;
  struct arts_db_acquire_args_s *a = (struct arts_db_acquire_args_s *)args;
  struct arts_edt_s *edt = a->edt;
  unsigned int slot = a->slot;
  struct arts_db_cache_s *cache = &db->cache;
  arts_edt_dep_t *dep = &((arts_edt_dep_t *)arts_get_depv(edt))[slot];
  arts_db_access_mode_t mode = dep->mode;
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  /* writer_count is non-negative (install guard; under RETAIN also the
   * post-install rw_holder flip), so > 0 means owner and <= 0 means
   * not-owner; the (int) cast is defensive.
   * An owned read here is safe to serve RO from the local buffer. */
  bool is_owner = ((int)atomic_load_explicit(&cache->writer_count,
                                             memory_order_acquire) > 0);
  uint64_t db_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);

  if (is_home) {
    /* First use of a block whose create took no hold: its storage was left
     * for whoever uses it first, and on this arm only the home may hold the
     * canonical copy — so if the block has none, this acquiring thread
     * allocates it, on its own node.  A no-op for every other block: an
     * acquiring create installed the home's buffer, and a zero-size block
     * has none. */
    (void)arts_db_buf_ensure(cache, db_size);
  }

  if (mode == DB_MODE_RO) {
    if (is_home ||
        is_owner) { /* HOME RO predicate (home holds current data) */
      /* The rank's buffer as it is, published or not: a read unordered with
       * a publication reads whatever bytes it holds.  A zero-size block has
       * none, and its defined value is NULL. */
      arts_shared_ptr_t h = arts_db_buf_acquire(cache);
      struct arts_db_buffer_s *b =
          (struct arts_db_buffer_s *)arts_shared_get(h);
      INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(1);
      /* h, when a buffer is installed, is the EDT's hold. */
      arts_db_acquire_local_hit(edt, slot, b != NULL ? b->data : NULL);
      arts_db_acquire_resolved(edt, slot);
      return;
    }
    arts_db_acquire_remote_ro(cache, edt, slot); /* parks (SNAPSHOT) */
    return;
  }
  /* RW */
  if (is_owner && arts_db_acquire_rw_local_fast(cache, edt, slot)) {
    arts_db_acquire_resolved(edt, slot); /* data here, writer_count bumped */
    return;
  }
  arts_db_acquire_remote_rw(cache, edt, slot); /* parks (GRANT_REQUEST) */
}

bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode) {
  /* A write acquire can wait for another rank's writers to release, so
   * acquire-all issues it in the one global GUID order.  A read acquire
   * stays off that walk: a window's request and its answer are messages in
   * flight, and a reader parked for the next window waits for the open
   * window's answer and the request that answer sends; and the home answers
   * without waiting for any EDT that can itself be waiting for an acquire. */
  return mode == DB_MODE_RW;
}

/* ===== release_rw (HOME arm) ========================================
 * The HOME read source keeps home's RO copy fresh with an acknowledged
 * PUBLISH in every non-home write half, a release's or a publish's (home
 * owners already hold the canonical buffer).  Ownership moves on the grant
 * plane: under RETAIN a separate owner→owner ship
 * (arts_db_send_grant_response), fired on the 0-edge when a transfer target
 * is pending, as in the OWNER arm; under PURGE the right goes back to the
 * home, on the publish's commit leg when it can.  The drain-now / confirm-ack
 * divergence lives only in the GRANT_RESPONSE / CONFIRM handlers, not here. */
#if ARTS_PUB_CUT
/* The write half: the bump and, off the home, the publish, a record in the
 * calling EDT's queue whose continuation, for a release (`releasing`), is the
 * release's count-dropping edge: it runs once the home acknowledged the
 * bytes, so the write right never moves ahead of them.  The retention here
 * hands the right on only when revoked, so a release takes no hand-back
 * claim.  Returns whether it published: a release's edge then belongs to the
 * record, and otherwise to the caller. */
static ARTS_ALWAYS_INLINE bool release_write_half(struct arts_db_cache_s *cache,
                                                  void *payload,
                                                  bool releasing) {
#ifndef NDEBUG
  if (payload != NULL) {
    arts_shared_ptr_t chk = arts_db_buf_acquire(cache);
    bool installed = arts_shared_get(chk) == arts_db_buf_from_data(payload);
    arts_db_buf_release(&chk);
    if (!installed) {
      ARTS_ERROR("db: DB[Guid:%lu] write turn's buffer is not the installed "
                 "one",
                 (unsigned long)cache->db_guid);
    }
  }
#endif
  /* The buffer for the version bump: while this rank holds a write turn the
   * installed buffer is the one the turn's payload names, and the EDT's ref
   * keeps it alive across the release (release_one_dep drops it after).  Only
   * a creator's hold (or a block with no bytes) passes no payload and loads
   * the slot, scoped to this half. */
  arts_shared_ptr_t buf_h = NULL;
  struct arts_db_buffer_s *buf = arts_db_buf_from_data(payload);
  if (buf == NULL) {
    buf_h = arts_db_buf_acquire(cache);
    buf = (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  }
  uint64_t new_version = 0;
  if (buf != NULL) {
    new_version =
        atomic_fetch_add_explicit(&buf->version, 1u, memory_order_acq_rel) + 1u;
  }
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  /* A non-home owner's bytes go to the home's canonical copy; a home owner
   * writes that copy in place. */
  bool will_publish = (!is_home && buf != NULL);
  if (will_publish) {
    /* The flight pins its own source ref; this caller's ref only covers the
     * version bump above. */
    arts_db_publish_cut(cache, new_version, releasing);
  }
  arts_db_buf_release(&buf_h);
  return will_publish;
}

/* A create's hold is this arm's ordinary write hold, taken when the block was
 * made; the bytes under it are the cache's own, so the release needs no
 * pointer to them. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  arts_db_release_rw(cache, NULL);
}

void arts_db_publish_created(struct arts_db_cache_s *cache) {
  arts_db_publish_rw(cache, NULL);
}

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  /* Defensive: no local hold to drop means our acquire never bumped ownership;
   * decrementing would underflow. */
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  /* The count-dropping edge, and the ship a revoked grant owes at it, after
   * the bytes reached the home: the publish's record runs it, or, with no
   * publish, this frame. */
  if (!release_write_half(cache, payload, true)) {
    arts_db_grant_release_commit(cache);
  }
}

void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  (void)release_write_half(cache, payload, false);
}
#else
/* The write half: the bump and the publish.  Only a release (`releasing`)
 * takes the hand-back claim; it returns whether the claim was won, and
 * `*carried` whether this half's own flight carried the hand-back.  A
 * publish takes no claim. */
static ARTS_ALWAYS_INLINE bool release_write_half(struct arts_db_cache_s *cache,
                                                  void *payload, bool releasing,
                                                  bool *carried) {
#ifndef NDEBUG
  if (payload != NULL) {
    arts_shared_ptr_t chk = arts_db_buf_acquire(cache);
    bool installed = arts_shared_get(chk) == arts_db_buf_from_data(payload);
    arts_db_buf_release(&chk);
    if (!installed) {
      ARTS_ERROR("db: DB[Guid:%lu] write turn's buffer is not the installed "
                 "one",
                 (unsigned long)cache->db_guid);
    }
  }
#endif
  /* The buffer for the version bump: while this rank holds a write turn the
   * installed buffer is the one the turn's payload names, and the EDT's ref
   * keeps it alive across the release (release_one_dep drops it after).  Only
   * a creator's hold (or a block with no bytes) passes no payload and loads
   * the slot, scoped to this half. */
  arts_shared_ptr_t buf_h = NULL;
  struct arts_db_buffer_s *buf = arts_db_buf_from_data(payload);
  if (buf == NULL) {
    buf_h = arts_db_buf_acquire(cache);
    buf = (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  }
  uint64_t new_version = 0;
  if (buf != NULL) {
    new_version =
        atomic_fetch_add_explicit(&buf->version, 1u, memory_order_acq_rel) + 1u;
  }
  bool is_home = (arts_guid_get_rank(cache->db_guid) == arts_global_rank_id);
  /* HOME keeps home's RO copy fresh: pure synchronous publish in every write
   * half (a non-home owner; home owners already hold the canonical buffer).
   * Under RETAIN the publish moves no ownership (that is the separate
   * owner→owner ship); under PURGE its commit leg may carry the hand-back.
   * Derived ONCE:
   * the hand-back follows this decision, and deriving it twice is how the two
   * drift apart. */
  bool will_publish = (!is_home && buf != NULL);
  /* Where the write right goes back unasked it can travel with these bytes
   * instead of behind them, which is the whole saving — so the claim is taken
   * BEFORE the publish, and a won claim replaces the count-dropping edge.  A
   * won claim implies will_publish. */
  bool claimed = releasing && arts_db_grant_release_claim(cache, will_publish);
  *carried = false;
  if (will_publish) {
    /* The flight pins its own source ref; this caller's ref only covers the
     * version bump above. */
    *carried = arts_db_publish_sync(cache, new_version, claimed);
  }
  /* HOME: release a slot load after the publish (which reads buf->data). */
  arts_db_buf_release(&buf_h);
  return claimed;
}

/* A create's hold is this arm's ordinary write hold, taken when the block was
 * made; the bytes under it are the cache's own, so the release needs no
 * pointer to them. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  arts_db_release_rw(cache, NULL);
}

void arts_db_publish_created(struct arts_db_cache_s *cache) {
  arts_db_publish_rw(cache, NULL);
}

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  /* Defensive: no local hold to drop means our acquire never bumped ownership;
   * decrementing would underflow.  Which word states carry no hold is the
   * retention's — possession alone is one of them under PURGE and not
   * under RETAIN. */
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  bool carried = false;
  bool claimed = release_write_half(cache, payload, true, &carried);

  /* The count-dropping edge, and what this rank owes at it, belong to the
   * retention — a revoked grant ships onward to the target the round
   * named, a voluntarily returned one goes back to the home.  Sequenced after
   * the publish above either way: the bytes must be at the home before the
   * write right can move.  A claim taken above already dropped the count, and
   * owes the hand-back unless its own flight carried it. */
  if (claimed) {
    arts_db_grant_release_settle(cache, carried);
  } else {
    arts_db_grant_release_commit(cache);
  }
}

void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  if (arts_db_grant_release_skip(cache)) {
    return;
  }
  bool carried = false;
  (void)release_write_half(cache, payload, false, &carried);
}
#endif /* ARTS_PUB_CUT */

/* ===== cache_s lifecycle (HOME) ======================================
 * Construct: the HOME read source's own fields (the pending_rw Treiber stack,
 * the transfer target, no dedup ledger), then arts_db_cache_common_init.
 * Destruct order: buffer-NULL (pre) → pending_rw destroy → snapshot drain +
 * home teardown (post). */
void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank) {
  arts_pending_rw_queue_init(&c->pending_rw);
#ifndef ARTS_RETENTION_PURGE
  /* Target of the grant's next ship, published by each round's INVALIDATE
   * before it withdraws the sentinel.  Starts at the sentinel: no transfer
   * pending. */
  c->incoming_new_owner = ARTS_NO_PENDING_OWNER;
  c->incoming_new_owner_rdzv = ARTS_RDZV_NO_LANDING;
  c->incoming_new_owner_have = ARTS_GRANT_VERSION_NONE;
  c->incoming_new_owner_token = 0u;
  c->incoming_new_owner_home_token = 0u;
#endif
  /* HOME has no owner-side dedup map (home serves RO via SNAPSHOT_REQUEST): the
   * owner→owner transfer always ships an empty map.  NULL so the shared ship
   * helper's map-build gate takes its empty-map branch. */
  c->cached_version = NULL;
  arts_db_cache_common_init(c, db_guid, db_size, kind, creator_rank);
}

void arts_db_cache_destructor(struct arts_db_cache_s *cache) {
  if (cache == NULL) {
    return;
  }
  arts_db_cache_common_destroy_pre(cache); /* buffer-NULL FIRST */
  arts_pending_rw_queue_destroy(&cache->pending_rw);
  arts_db_cache_common_destroy_post(cache); /* snapshot drain → home teardown */
}

/* ===== home-directory lifecycle (inlined in arts_db_s) ============= */

void arts_db_home_init(struct arts_db_s *db, unsigned int rw_holder,
                       unsigned int nranks) {
  /* A revoking home names the holder it will revoke; a home whose grants
   * come back unasked names none — its own possession is its directory. */
#ifndef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->rw_holder, rw_holder, memory_order_relaxed);
#endif
  arts_home_grantreq_queue_init(&db->pending_rw);
  atomic_store_explicit(&db->grant_baton, 0u, memory_order_relaxed);
  db->cached_version = arts_rank_u64_map_create(nranks);
  arts_rank_bitset_init(&db->cached_ranks, nranks);
  /* A creator on another rank holds a cache of the block from the moment it
   * made it, so the destroy must reach that rank too: its cache would
   * otherwise outlive the block, keeping its storage and the rank's route
   * slot for the GUID. */
  if (rw_holder != arts_global_rank_id && rw_holder < nranks) {
    arts_rank_bitset_set(&db->cached_ranks, rw_holder);
  }
#ifndef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->pending_install_owner, 0u, memory_order_relaxed);
#endif
#ifdef ARTS_RETENTION_PURGE
  atomic_store_explicit(&db->pending_return_from, ARTS_GRANT_NO_RETURNER,
                        memory_order_relaxed);
#endif
}

void arts_db_home_teardown(struct arts_db_s *db) {
  if (db == NULL) {
    return;
  }
  arts_home_grantreq_queue_destroy(&db->pending_rw);
  arts_rank_u64_map_destroy(db->cached_version);
  arts_rank_bitset_destroy(&db->cached_ranks);
  /* No free: home fields are inlined in the arts_db_s. */
}

/* ===== SNAPSHOT_REQUEST reply (home.cached_version atomic-monotonic) ===== */

/* SNAPSHOT_REQUEST reply path: decide no-data / one-sided-data from the home
 * watermark, then advance the watermark only when payload actually moves.
 * Consumes master_h (the pinned canonical buffer). */
static void update_cached_version_max(struct arts_db_cache_s *cache,
                                      unsigned int requester, uint64_t master_v,
                                      arts_shared_ptr_t master_h,
                                      const struct arts_rdzv_landing_s *rdzv,
                                      uint64_t token) {
  struct arts_db_s *db = arts_db_of_cache(cache);
  /* Monotonic dedup — if the requester already holds this version
   * (cur >= master_v), no payload moves: reply no-data, echoing the unused
   * landing so the requester returns it.  The ledger is credited by serves
   * AND by the requester's own publishs, so a self-produced copy dedups too.
   */
  uint64_t db_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  uint64_t cur = arts_rank_u64_map_get(db->cached_version, requester);
  if (cur >= master_v) {
    INCREMENT_NUM_SNAPSHOT_HEADER_ONLY_BY(1);
    arts_db_buf_release(&master_h);
    arts_send_db_snapshot_response(requester, token, cache->db_guid, master_v,
                                   /*kind=*/0, db_size, rdzv, NULL);
    return;
  }
  arts_rank_u64_map_advance(db->cached_version, requester, master_v);
  /* master_h transfers into the sender (PUT source-lifetime pin). */
  arts_send_db_snapshot_response(requester, token, cache->db_guid, master_v,
                                 /*kind=*/1, db_size, rdzv, master_h);
}

/* ===== Per-protocol wire-handler bodies =============================== */

/* The home's SNAPSHOT_REQUEST body, on the home db_s the dispatcher resolved
 * or a self-send's count holds, held across this call (cache is its FIRST
 * member), so there is no lookup or NULL-check here.  HOME serves from home's
 * canonical buffer with cached_version dedup. */
void arts_handler_db_snapshot_request(void *item_v, void *args_v) {
  struct arts_db_cache_s *cache = &((struct arts_db_s *)item_v)->cache;
  struct arts_db_snapshot_request_args_s *a =
      (struct arts_db_snapshot_request_args_s *)args_v;
  unsigned int requester = a->requester;
  /* A reader holds a cache of the block from here on, so the destroy must
   * reach it (a size-0 block's reply credits no version to the ledger). */
  if (requester != arts_global_rank_id) {
    arts_rank_bitset_note(&arts_db_of_cache(cache)->cached_ranks, requester);
  }

  /* A remote first use of a block whose create took no hold: the home is the
   * canonical holder on this arm and the reply must carry the block's first
   * image, so it is materialized here — on a progress thread, hence on
   * whatever node that thread sits on rather than the requester's. */
  uint64_t db_size =
      atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  /* The home's own reads are served locally, and another rank sizes its
   * landing from the block's name: only a zero-size block's request comes
   * without one. */
  if (db_size > 0 && a->rdzv.txid == 0) {
    ARTS_ERROR("val: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)cache->db_guid, requester,
               (unsigned long long)db_size);
  }
  (void)arts_db_buf_ensure(cache, db_size);

  arts_shared_ptr_t master_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *master =
      (struct arts_db_buffer_s *)arts_shared_get(master_h);
  if (master == NULL) {
    /* A zero-size block: the ensure leaves every sized block a buffer, and
     * NULL is this one's defined value.  NOT a destroy condition: a destroyed
     * block's slot is withdrawn, so this body never runs for one. */
    arts_send_db_snapshot_response(requester, a->token, cache->db_guid,
                                   /*version=*/0, /*kind=*/0, db_size,
                                   &a->rdzv, NULL);
    return;
  }
  /* Served from the buffer as it is, published or not.  Before the creator's
   * first publication it is at version 0, which every ledger entry covers, so
   * the answer moves no payload and the requester adopts its own landing at
   * 1; the creator's buffer starts at 1, so that publication stamps 2.
   * Acquire pairs with the publish commit's release-store version stamp: a
   * serve must never stamp a version whose bytes it cannot yet see. */
  uint64_t master_v =
      atomic_load_explicit(&master->version, memory_order_acquire);
  /* master_h transfers into the reply path (consumed there). */
  update_cached_version_max(cache, requester, master_v, master_h, &a->rdzv,
                            a->token);
}

/* The home's PUBLISH body, on the home db_s the dispatcher resolved or a
 * self-send's count holds, held across this call (cache is its FIRST member).
 * A PUBLISH carries no payload: the bytes travel one-sided into the stable
 * buffer.  Its releaser holds the block, whose home installed it before any
 * rank learned its name, so it finds the block installed.
 *
 * ACK-exactly-once: the body answers each leg once — the announce with its
 * PUBLISH_CTS, every other leg with its PUBLISH_ACK.  It stamps the version
 * of the bytes already in place and acks; ownership moves on the grant plane
 * (under PURGE a commit may carry the hand-back, accepted once the stamp is
 * in place). */
/* Rendezvous continuation for a committed publish: the dirty bytes have
 * fully landed IN PLACE in the stable home buffer; publication is the version
 * stamp alone (release-store, sequenced after the {commit packet, write
 * completion} pairing — "landing valid" precedes the stamp).  The pairing
 * holds the home descriptor the publish ran on, so the ACK always fires: the
 * release awaits it, by its frame's sleep or by its record in its EDT's
 * queue, which keeps the block's destroy behind it. */
struct pub_landed_ctx_s {
  arts_shared_ptr_t db_h;
  uint64_t version;
  unsigned int releaser;
  uint64_t cut;
  uint64_t token; /* the releaser's flight's */
  bool returns_grant;
};

static void pub_landed_cb(void *arg) {
  struct pub_landed_ctx_s *ctx = (struct pub_landed_ctx_s *)arg;
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(ctx->db_h);
  arts_db_grant_leg_landed(db);
  arts_db_buf_bump_inplace(&db->cache, ctx->version);
  /* The releaser holds the version it just published — credit the ledger
   * so its own next acquire dedups to no-data. */
  arts_rank_u64_map_advance(db->cached_version, ctx->releaser, ctx->version);
  if (ctx->returns_grant) {
    /* The releaser handed the write right back with these bytes.  Accepting
     * here and not a moment earlier is what makes the two one event: the
     * stamp above is already in place, so a block handed straight on carries
     * a version this release has not moved past.  The publish's
     * acknowledgement leaves with the hand-back's answer, once the home has
     * applied it. */
    struct arts_db_grant_return_reply_s reply = {.cut = ctx->cut,
                                                 .token = ctx->token,
                                                 .version = ctx->version,
                                                 .ack = true,
                                                 .credit = true};
    arts_db_grant_return_arrived(db, ctx->releaser, &reply);
  } else {
    arts_send_db_publish_ack(ctx->releaser, db, ctx->cut, ctx->version,
                             /*credit=*/true, ctx->token);
  }
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* The teardown found the payload never landed: drop the pin, the context's
 * own; nothing is stamped or acknowledged. */
static void pub_landed_discard(void *arg) {
  struct pub_landed_ctx_s *ctx = (struct pub_landed_ctx_s *)arg;
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

void arts_handler_db_publish(void *item_v, void *args_v) {
  struct arts_db_cache_s *cache = &((struct arts_db_s *)item_v)->cache;
  struct arts_db_publish_args_s *a = (struct arts_db_publish_args_s *)args_v;

  if (a->data_size == 0) {
    /* Data-less ordering round (a zero-size block): install nothing, ACK.  A
     * hand-back travels with payload legs only. */
    assert(a->returns_grant == 0u &&
           "a data-less publish never carries a hand-back");
    arts_send_db_publish_ack(a->releaser, arts_db_of_cache(cache), a->cut,
                             a->version, /*credit=*/true, a->token);
    return;
  }
  if (a->rdzv_txid == 0) {
    /* Announce: the releaser holds a->data_size dirty bytes and no home
     * address yet.  Advertise the STABLE buffer as the landing (the PUT lands
     * in place; a concurrent snapshot serve may ship a torn old/new word mix,
     * which the memory model already permits for unordered readers) and mint
     * the pairing txid.  Nothing is allocated; nothing installs at commit. */
    uint64_t db_size =
        atomic_load_explicit(&cache->db_size, memory_order_relaxed);
    if (a->data_size > db_size) {
      ARTS_ERROR("coherence: publish announce of %llu bytes exceeds the "
                 "DB's %llu-byte stable buffer",
                 (unsigned long long)a->data_size, (unsigned long long)db_size);
    }
    struct arts_rdzv_landing_s landing = ARTS_RDZV_NO_LANDING;
    arts_shared_ptr_t mh = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *master =
        (struct arts_db_buffer_s *)arts_shared_get(mh);
    if (master == NULL || !arts_net_rdzv_local(master->data, db_size,
                                               &landing.addr, &landing.key)) {
      /* Unreachable: the releaser obtained its write right from this home,
       * and serving that request is one of the points that materializes the
       * home's buffer. */
      ARTS_ERROR("coherence: publish announce found no stable home buffer");
    }
    landing.txid = arts_net_rdzv_txid_next();
    arts_db_buf_release(&mh);
    arts_send_db_publish_cts(a->releaser, a->db_guid, &landing, a->cut);
    return;
  }
  /* Commit: the dirty bytes were PUT in place into the stable buffer.  Pair
   * with the write completion — either arrival order — then stamp the
   * version and ACK the release that awaits it. */
  struct pub_landed_ctx_s *ctx =
      (struct pub_landed_ctx_s *)arts_malloc(sizeof(*ctx));
  ctx->db_h = arts_shared_copy(arts_db_of_cache(cache)->self_cb);
  ctx->version = a->version;
  ctx->releaser = a->releaser;
  ctx->cut = a->cut;
  ctx->token = a->token;
  ctx->returns_grant = (a->returns_grant != 0u);
  arts_net_rdzv_expect(a->rdzv_txid, a->data_size, pub_landed_cb,
                       pub_landed_discard, ctx);
}

void arts_db_destroy_arrived(struct arts_db_s *db) {
  arts_db_home_destroy_now(db);
}

/* The teardown, run by the destroy: the slot return, then, when that return
 * detached the block, the destroy round (coherence.h) over the roster
 * (cached_ranks), so its CACHE_DESTROYs leave once however many destroys
 * arrive.  The roster is read after the detach, under the count the destroy
 * runs under, and each rank is charged before its notice leaves.  A waiter left parked at the destroy (outside the destroy
 * contract) is never woken, and the cb deleter frees the cache once every
 * count drains.  The queued ownership requesters are NOT drained for the
 * roster: the FIFO has exactly one consumer — the rank holding the transfer
 * baton — and the roster is complete without them.  No release is waited
 * for: every release that sends the home anything (a publish, a hand-back)
 * keeps its EDT's destroy of the block, and the events that order another
 * EDT's destroy after it, behind the home's ACK — by its frame's sleep or by
 * its record in the EDT's queue — so under the destroy contract none arrives
 * after the destroy.  Where the home
 * revokes, a transfer's CONFIRM can: nothing gates on it, so the new owner's
 * writers may run, release, and be followed by the destroy before it lands.
 * It reaches the retired descriptor through its home token, which the baton
 * tenure's count keeps, and only ends the tenure. */
void arts_db_home_destroy_now(struct arts_db_s *db) {
  if (!arts_db_destroy_begin(db)) {
    return;
  }
  arts_guid_t guid = db->cache.db_guid;
  struct arts_rank_bitset_cursor_s c =
      arts_rank_bitset_cursor(&db->cached_ranks);
  unsigned int rank;
  while (arts_rank_bitset_next(&c, &rank)) {
    if (rank != arts_global_rank_id) {
      uint64_t token = arts_db_destroy_charge(db);
      arts_send_db_cache_destroy(rank, guid, token);
    }
  }
  arts_db_destroy_finish(db);
}

/* Retract nothing: this arm's readers hold no durable copy claim — every
 * acquire re-validates against a version, so a creator that was given no
 * storage simply has nothing to assert. */
void arts_db_create_retract_creator_copy(struct arts_db_s *db) { (void)db; }


void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size) {
  /* The stable home buffer exists from create so its address can travel as
   * a durable publish credit, at version 0: no write is published in it.
   * Publishes land in it in place, the creator's first at version 2 (its own
   * buffer starts at 1), above every answer served from it before. */
  if (db_size > 0) {
    (void)arts_db_buf_install(cache, /*new_version=*/0, /*data_payload=*/NULL,
                              db_size);
  }
}

/* The home's installed buffer IS the canonical copy under this read source,
 * and every publish stamps it in place, so its version is the axis a serve is
 * judged against. */
uint64_t arts_db_grant_serve_version(struct arts_db_s *db) {
  arts_shared_ptr_t h = arts_db_buf_acquire(&db->cache);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  uint64_t v = (b != NULL)
                   ? atomic_load_explicit(&b->version, memory_order_acquire)
                   : ARTS_GRANT_VERSION_NONE;
  arts_db_buf_release(&h);
  return v;
}

/* Readers re-check a version at every acquire, so an ex-holder's retained
 * buffer can never be mistaken for current: nothing to register. */
void arts_db_grant_note_ex_holder(struct arts_db_s *db, unsigned int rank) {
  (void)db;
  (void)rank;
}
