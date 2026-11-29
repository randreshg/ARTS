/* SPDX-License-Identifier: Apache-2.0
 *
 * Coherence protocol wire-message handlers (receive side) + home-side
 * dedup / ownership-transfer helpers.
 *
 * The matching arts_send_db_* SENDERS (packet fill + send) live in
 * senders.c.
 *
 * Lookup discipline.  Two handler categories, both lookup-then-operate but
 * differing on the MISS action, and the answers, which look nothing up:
 *   - Cat-B (deferrable bodies, each an OOO_* kind in ooo.h, run at the home
 *     — e.g. GRANT_REQUEST / SNAPSHOT_REQUEST / PUBLISH / DESTROY): the wire
 *     dispatcher routes through the OoO engine, which acquires this rank's db_s
 *     (ref-pinned) and hands a pure (item, args) body the live cache on a
 *     HIT, or DEFERS the args and replays them once DB_CREATE installs.
 *   - Cat-C (non-deferrable, no OOO_* kind — e.g. CACHE_DESTROY /
 *     SNAPSHOT_REDIRECT / GRANT_INVALIDATE / CREATE_RETURN / FLUSH_COMMIT):
 *     the wire dispatcher does the ref-pinned lookup-acquire; on a HIT it
 *     calls the pure (item, args) body, and on a MISS it applies that
 *     handler's exact miss-action (a silent drop, or the reply its round
 *     still needs, such as an ACK — see each body).
 * Either way an (item, args) body operates on the already-acquired,
 * ref-pinned cache (the FIRST member of the db_s the caller hands it) and
 * does not look it up to operate on it.  A message handed over as the whole
 * packet (the EXCL·RETAIN FORWARD and RECALL) has a wire entry that looks
 * its block up once and a body on the object (a FORWARD that serves this
 * rank its own read request is an answer, below).
 *   - Answers to this rank's own requests (VAL, INV; EXCL: EXCL_GRANT,
 *     EXCL_DELIVER, and under RETAIN the EXCL_FORWARD that
 *     serves the owner its own read request): the entry takes the
 *     requester's descriptor from the token the answer echoes, under the
 *     count the open request holds, and either runs the body on it or, when
 *     its tag shows it retired, commits nothing, ends the landing and drops
 *     that count (coherence.h; on EXCL, whose landing is the descriptor's
 *     own stable buffer, once any bytes in flight have landed).  The answers
 *     to a round the home started (an INV round's acks, a transfer's
 *     CONFIRM, the EXCL_CONFIRM that ends a migration) take the home's
 *     descriptor from the home token the same way, under the round's count.
 *     So does EXCL·RETAIN's RORET, a read grant's return, under that grant's
 *     unit in r: the install's count until the home's retire, the teardown
 *     frame's until its torn CAS, and the count for the debts after it.  A
 *     destroy notice's answer reports the read grants the notice cancelled
 *     (EXCL·RETAIN), whose step on r it takes before the round's.
 *     FLUSH's answers resolve nothing: a fetch response reaches the block
 *     through the parked EDT it names, and an ACK or a CTS wakes the
 *     releaser, which holds its pin.
 *
 * Self-sends.  On this rank a block has one descriptor, which the sending
 * caller holds, so a sender whose target is this rank acts on it rather than
 * resolving the GUID again: a Cat-B kind through arts_ooo_dispatch_on (the
 * body inline while the descriptor is live, the engine by GUID otherwise; no
 * coherence kind is one of the satisfies the GPU LC holds back, so none needs
 * that check first), a Cat-C body on what arts_route_table_borrow_or_lookup
 * returns (the descriptor while it is live, else a lookup, whose miss is the
 * body's miss action, as on the wire), or under a copy of its own
 * (arts_route_table_copy_live) where the body can drop the count its caller
 * runs under.
 *
 * Memory ordering: handlers run concurrently on every progress thread, and a
 * self-send's handler runs inline on the sending thread, a worker included,
 * so no thread is any field's sole writer by role.  A field a handler shares
 * with a worker or with another handler is accessed atomically (an
 * `_Atomic(T)` word through atomic_*_explicit with the order its declaration
 * names), or is written plainly before a release read-modify-write
 * on a count or state word that its reader acquires first
 * (incoming_new_owner is stored before the writer_count decrement whose zero
 * edge reads it).
 */

#include "arts/coherence/handlers.h"

#include <assert.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "arts.h" /* ARTS_DB_PROP_NO_ACQUIRE */
#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h" /* arts_net_rdzv_expect */
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

/* ===== Home-side handlers ========================================== */

/* arts_handler_db_grant_request lives in coherence/grant.c (VAL, INV). */

/* arts_handler_db_snapshot_request (SNAPSHOT_REQUEST) is protocol-specific —
 * HOME serves from home's canonical buffer (dedup), OWNER records the
 * sharer + REDIRECTs to the owner — so its whole body lives in
 * each arm's own read-source TU. */

/* arts_handler_db_publish is protocol-specific — VAL·HOME stamps the version
 * of the bytes PUT in place into the stable buffer and ACKs (ownership moves on
 * the grant plane: under RETAIN the owner-to-owner ship, under PURGE a commit
 * may carry the hand-back, accepted once the stamp is in place), INV runs the
 * release's invalidation round under either read source — so its whole body
 * lives in the arm's own TU.  VAL·OWNER publishes nothing to the home at a
 * release, and EXCL and FLUSH have release messages of their own
 * (EXCL_RELEASE, RETAIN's owner-to-owner EXCL_DELIVER, FLUSH_COMMIT); none
 * of them sends MSG_DB_PUBLISH, so none defines this body. */

/* The OOO_DB_DESTROY body: a block's destroy at its home, on the descriptor
 * the engine or a holder dispatched it on, either way under a count that
 * frame holds.  The storage kind decides.  A GPU kind lives on its creating
 * rank alone and keeps no home protocol: it is retired here, its storage
 * going once the last reference drops.  A coherent block goes to its arm
 * (arts_db_destroy_arrived), which retires the descriptor through its self_cb
 * once nothing it counts is owed (at once, or under EXCL·PURGE at the last
 * counted release) and, when that retire detached it, starts the destroy
 * round over its own exact roster (the creator, the readers, every write
 * requester): the descriptor stays until the round's last unit and every
 * other count are gone.  Any waiter left parked at destroy time (UB
 * per OCR) is never woken, and its slot's descriptor pin keeps the
 * descriptor, and so the waiter, until the process ends.  The caller is not
 * held for the round. */
void arts_handler_db_destroy(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  const struct arts_ooo_args_db_destroy_s *a =
      (const struct arts_ooo_args_db_destroy_s *)args_v;
  if (db->db_type != ARTS_DB) {
    (void)arts_ooo_retire(a->db_guid, db->self_cb);
    return;
  }
  arts_db_destroy_arrived(db);
}

/* NO_ACQUIRE home normalization.  The creator neither acquires nor releases,
 * so the home is the sole idle owner.  Every home create path seeds a
 * create-time RW hold (cache_init CREATOR_HOME / arts_db_home_init) that, for
 * NO_ACQUIRE, no EDT will ever release.  That seed must be undone so the first
 * real acquirer is granted rather than blocked behind a hold nothing releases.
 * Mirrors the local-create path: under a single-writer lock the unreleased hold
 * deadlocks every future writer; the grant-bearing arms collapse the seed to
 * the idle owner.  It runs on the home's descriptor before that descriptor is
 * published, so nothing else can reach it yet. */
static inline void db_create_no_acquire_idle(struct arts_db_s *db,
                                             bool no_acquire) {
  if (!no_acquire) {
    return;
  }
  /* The creator was given no storage, so whatever the create-time seed
   * claimed about this rank holding a reader copy is false and must go with
   * the write hold. */
  arts_db_create_retract_creator_copy(db);
#if defined(ARTS_VALIDITY_FLUSH)
  /* An arm that keeps no permission state has no seed to collapse: the
   * retraction above is the whole normalization. */
#elif defined(ARTS_VALIDITY_EXCL)
#if defined(ARTS_RETENTION_RETAIN)
  /* RETAIN: data lives with the owner, not the home.  With no creator hold there
   * is no owner unless we make one — so the home rank (this rank; the create
   * handler runs only on the GUID home, see the assert in
   * arts_handler_db_create) becomes the IDLE data owner with owner-bit set but
   * rw_st=IDLE, wc=0.  Its buffer does not exist yet: a create that acquires
   * nothing has no first user to place it for, so the first user allocates it
   * (arts_db_buf_ensure) — and the first writer's REQUEST then migrates it
   * from here, exactly like a sticky owner that has finished its writers.
   * lock_state is the idle directory naming this rank as owner. */
  atomic_store_explicit(&db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  atomic_store_explicit(&db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_IDLE, arts_global_rank_id, 0u, 0u),
                        memory_order_relaxed);
#else  /* ARTS_RETENTION_PURGE */
  /* PURGE: the home holds the canonical buffer and grants from it; the creator
   * is a non-owner.  Idle both words (the first EXCL_REQUEST is granted, not
   * blocked behind the unreleased creator hold). */
  atomic_store_explicit(&db->cache.cache_state, 0ULL, memory_order_relaxed);
  atomic_store_explicit(&db->lock_state, 0ULL, memory_order_relaxed);
#endif /* ARTS_RETENTION_* */
#else
  /* Grant-bearing arms: with no creator hold this rank is the idle owner —
   * possession, and no hold under it.  The directory already names it: the
   * CREATOR_HOME init made it the holder where the home revokes, and this
   * possession is the whole directory where grants come back unasked.  No
   * request can be queued yet, so there is nothing to serve. */
  atomic_init(&db->cache.writer_count, ARTS_GRANT_SEED_IDLE);
#endif
}

/* The OOO_DB_CREATE body.  The engine runs it only while the GUID's slot on
 * this rank is empty, and hands it that slot (`item_v`); a create that finds
 * the slot occupied is parked there and dispatched by the occupant's destroy.
 * Two shapes:
 *   - the announce (arts_ooo_args_db_create_s): the home builds the block's
 *     directory for a creator on another rank, or for a creator here that
 *     acquires nothing;
 *   - a creator's own descriptor (arts_ooo_args_create_local_s), built
 *     privately on this rank: it is installed as is, and a creator that is
 *     not the block's home announces the block once its descriptor is
 *     installed.  Its slot is that of a GUID the create minted and named to
 *     no one, so the install cannot lose, and a loss ends the run.
 * The announce's lost install (the slot left the empty state the engine saw:
 * another create filled it, or a retire in flight took it) re-enters the
 * engine by GUID with the same args. */
void arts_handler_db_create(void *item_v, void *args_v) {
  arts_route_item_t *slot = (arts_route_item_t *)item_v;
  if (((const struct arts_ooo_args_create_local_s *)args_v)->size ==
      ARTS_OOO_CREATE_ADOPT) {
    const struct arts_ooo_args_create_local_s *l =
        (const struct arts_ooo_args_create_local_s *)args_v;
    if (!arts_db_create_install_local((arts_shared_ptr_t)l->descriptor, slot)) {
      ARTS_ERROR("arts_db_create: data block %lu: a freshly minted GUID found "
                 "its route slot taken",
                 (unsigned long)l->guid);
    }
    return;
  }
  const struct arts_ooo_args_db_create_s *p =
      (const struct arts_ooo_args_db_create_s *)args_v;
  unsigned int creator_rank = p->creator;
  arts_guid_t db_guid = p->db_guid;
  uint64_t db_size = p->db_size;
  /* NO_ACQUIRE: the creator neither acquires nor publishes, so the home is
   * the sole idle owner (not a non-owner awaiting a creator publish). */
  bool no_acquire = (p->flags & ARTS_DB_PROP_NO_ACQUIRE) != 0;

  /* The block's home directory is built only on the GUID's home rank, where
   * the descriptor is a full allocation.  Every descriptor installed on a
   * home rank is one a create built: an acquire of a block its own rank homes
   * parks on the empty slot instead of installing a cache-only stub. */
  assert((unsigned int)arts_guid_get_rank(db_guid) == arts_global_rank_id &&
         "home-directory init must run on the GUID home rank");

  /* Whether the home installs a buffer here is the arm's decision
   * (arts_db_create_install_home_buffer): an arm whose home holds the
   * canonical copy installs one now, an arm whose payload lives with its
   * owner leaves the home metadata-only.  A create that acquires nothing
   * installs none on any arm — it has no first user to place the payload
   * for, so the first use allocates it.  Either way a read that arrives
   * before the block has been published does NOT resolve to a NULL pointer —
   * the arm holds it (among the home's publication waiters, until the first
   * publish drains them), routes it to the rank that does hold the bytes, or,
   * where no publish is ever coming because nobody took a write hold,
   * materializes the block's first image on the spot.  What is undefined before
   * the first publish is the block's CONTENTS (OCR ch2: "value of the created
   * data block is undefined"), never whether it has storage. */
  struct arts_db_s *stub = (struct arts_db_s *)arts_malloc_aligned(
      sizeof(struct arts_db_s), ARTS_CACHE_LINE_SIZE);
  memset(stub, 0, sizeof(struct arts_db_s));
  stub->db_type = (arts_db_types_t)p->db_type;
  if (no_acquire) {
    /* Home is the idle RW owner from creation — identical to a locally created
     * DB that has already been released by its creator.  HOME_RECV would
     * leave the right with a creator that holds no cache — a phantom holder
     * (where the home revokes, the first GRANT_INVALIDATE would go to it) —
     * and the acquire would stall forever.
     *
     * CREATOR_HOME seeds ownership plus the creator's hold, but NO_ACQUIRE
     * means no EDT will ever release that hold, so it is collapsed to the
     * idle owner below: where the home revokes, the first GRANT_REQUEST's
     * INVALIDATE-to-self then drives writer_count to 0 and ships the GRANT;
     * where grants come back unasked, the home serves it from its own
     * possession. */
    arts_db_cache_init(&stub->cache, db_guid, db_size,
                       ARTS_DB_INIT_CREATOR_HOME, creator_rank);
    /* Collapse the create-time creator hold to the idle state: the
     * grant-bearing arms drop writer_count to the idle seed (the sentinel
     * alone where the home revokes, possession with no hold where grants come
     * back unasked); EXCL frees the lock+cache state so the first
     * GRANT_REQUEST / EXCL_REQUEST is granted rather than blocked behind a
     * hold no EDT will ever release. */
    db_create_no_acquire_idle(stub, no_acquire);
    /* No buffer here: a create that acquires nothing has no first user to
     * place the payload for, so its storage is allocated by whoever first
     * uses it (arts_db_buf_ensure) —
     * this rank when the first request it serves needs the bytes, on the
     * acquiring thread's node when the first user is local. */
  } else {
    arts_db_cache_init(&stub->cache, db_guid, db_size, ARTS_DB_INIT_HOME_RECV,
                       creator_rank);
  }
#ifdef ARTS_USE_CXL
  /* The creator minted the block's store before sending this create; the home
   * records it and allocates none.  Before the home's buffer install, which
   * adopts the slot on the residency that keeps no copy, and before the route
   * install, whose drain can serve a request out of it. */
  (void)arts_db_cxl_slot_record(&stub->cache, p->cxl_addr);
#endif
  /* The home's create-time buffer is the target a publish lands in, at
   * version 0 — "unpublished", which is what every serve and park predicate
   * on these arms keys on.  A create confers the block's write right on some
   * rank (its own, or the home under NO_ACQUIRE), so a publish is coming
   * wherever the creator acquires, and the target must exist before it can
   * arrive.  Which arms need one at all is the leaf's own decision: under
   * OWNER the home holds no payload and its leaf is a no-op. */
  if (!no_acquire) {
    arts_db_create_install_home_buffer(&stub->cache, db_size);
  }

  /* `mine` is this body's own reference across the install, whose drain
   * runs on the cb and can retire the descriptor (a destroy deferred before
   * the create). */
  arts_shared_ptr_t cb = arts_route_table_make_handle(stub, db_guid);
  stub->self_cb = cb;
  arts_shared_ptr_t mine = arts_shared_copy(cb);
  if (!arts_route_table_install_handle_into(slot, cb, db_guid)) {
    arts_shared_release(&mine);
    stub->self_cb = NULL;
    arts_shared_abandon(&cb);
    /* The descriptor was never published; the store stays the creator's,
     * named again by the replay. */
#ifdef ARTS_USE_CXL
    atomic_store_explicit(&stub->cache.cxl_addr, (uint64_t)0,
                          memory_order_relaxed);
#endif
    arts_db_free(stub);
    arts_ooo_dispatch_or_defer_guid(db_guid, OOO_DB_CREATE, p, sizeof(*p));
    return;
  }
#if (!defined(ARTS_VALIDITY_EXCL) && defined(ARTS_READ_SOURCE_HOME)) ||       \
    defined(ARTS_VALIDITY_FLUSH)
  /* Off the critical path: the credit flies while the creator EDT is still
   * writing, so a create -> write -> release sequence publishes with no
   * announce round.  A creator that took no right never publishes — no
   * credit.  Only while this block is still installed: the install's drain
   * can run a destroy deferred before the create, and a destroyed block's
   * buffer is on its way back to the pool. */
  if (!no_acquire && arts_route_table_live(mine, db_guid)) {
    arts_send_db_create_return(creator_rank, &stub->cache);
  }
#endif
  arts_shared_release(&mine);
}

/* ===== Sharer-side response handlers =============================== */

/* The HOME GRANT_RESPONSE handler arts_handler_db_grant_response lives in
 * coherence/grant_home.c; OWNER's overload lives in
 * coherence/grant_owner.c. */

#ifndef ARTS_VALIDITY_EXCL
/* Consume an in-flight rendezvous whose receiver-side object is gone: the
 * metadata packet arrived for a destroyed target, so nobody will ever expect
 * the txid — register a discard continuation that returns the landing once
 * (or as soon as) the write completion arrives, keeping the pairing table
 * leak-free.  A data-less reply carries no txid but may still name the
 * landing the requester advertised; it is returned at once. */
struct rdzv_discard_ctx_s {
  struct arts_db_buffer_s *landing;
};

/* The pairing and a teardown that finds the write never landed end the
 * landing alike, the context's one possession. */
static void rdzv_discard_cb(void *arg) {
  struct rdzv_discard_ctx_s *ctx = (struct rdzv_discard_ctx_s *)arg;
  arts_db_buf_landing_return(ctx->landing);
  arts_free(ctx);
}

void arts_db_rdzv_discard_landing(uint64_t txid, uint64_t len,
                                  uint64_t cookie) {
  if (txid == 0) {
    if (cookie != 0) {
      arts_db_buf_landing_return((struct arts_db_buffer_s *)(uintptr_t)cookie);
    }
    return;
  }
  struct rdzv_discard_ctx_s *ctx =
      (struct rdzv_discard_ctx_s *)arts_malloc(sizeof(*ctx));
  ctx->landing = (struct arts_db_buffer_s *)(uintptr_t)cookie;
  arts_net_rdzv_expect(txid, len, rdzv_discard_cb, rdzv_discard_cb, ctx);
}
#endif /* a fresh landing */

#if defined(ARTS_VALIDITY_VAL)
/* Rendezvous continuation for a data-bearing SNAPSHOT_RESPONSE: the snapshot
 * payload has fully landed in our advertised landing ("imm seen => landing
 * valid").  Install it without a copy (version-conditional; a stale landing
 * ends), then resume the parked EDT and its window's batch.  Fires on
 * {packet, write-completion} pairing, either arrival order, on a
 * dispatch-path progress thread.  The context borrows the read request's
 * count: the window stays open until the answer this callback commits. */
struct snapshot_landed_ctx_s {
  struct arts_db_s *db; /* the token's descriptor */
  arts_guid_t db_guid;
  struct arts_db_buffer_s *landing;
  uint64_t version;
  uint64_t data_size;
};

static void snapshot_landed_cb(void *arg) {
  struct snapshot_landed_ctx_s *ctx = (struct snapshot_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->db;
  if (arts_db_token_retired(db, ctx->db_guid)) {
    /* Retired while the pairing was outstanding: end the landing, resume
     * nothing (a teardown frees the parked readers), drop the count. */
    arts_db_buf_landing_return(ctx->landing);
    arts_free(ctx);
    arts_db_axis_drop(db, 1u);
    return;
  }
  struct arts_db_cache_s *cache = &db->cache;
  arts_db_buf_install_landed(cache, ctx->version, ctx->landing,
                             ctx->data_size);
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  bool closed = arts_db_ro_combine_on_terminal(cache);
  arts_db_census_served(census);
  arts_free(ctx);
  arts_db_axis_drop(db, closed ? 1u : 0u);
}

/* The teardown found the payload never landed: end the landing, the
 * context's one possession, and resume nothing. */
static void snapshot_landed_discard(void *arg) {
  struct snapshot_landed_ctx_s *ctx = (struct snapshot_landed_ctx_s *)arg;
  arts_db_buf_landing_return(ctx->landing);
  arts_free(ctx);
}

/* SNAPSHOT_RESPONSE, an answer: the wire (from another rank) and a
 * self-serve call it alike.  The token names the requester's descriptor,
 * which the read request's count keeps; a retired one only ends the landing
 * and drops that count.
 *
 * The response answers the requester's one open window, whose cohort is the
 * cache's own chain; with no window open it is fatal (checked in the CAS that
 * consumes the answer).  Bytes that travel one-sided are installed first,
 * version-conditionally: at a rank holding the write right the answer's
 * version is never above the buffer its writers use, which therefore stays.
 * A reply that moves none names a version this cache already holds, and
 * resumes against the live buffer.  The frame that closes the window drops
 * its count last.  Shared verbatim by HOME/OWNER. */
void arts_handler_db_snapshot_response(
    struct arts_db_snapshot_response_args_s *a) {
  if (a->data_present > 1u) {
    ARTS_ERROR("val: guid %lu: a snapshot response of unknown kind %u",
               (unsigned long)a->db_guid, a->data_present);
  }
  struct arts_db_s *db = arts_db_from_token(a->token, a->db_guid);
  if (arts_db_token_retired(db, a->db_guid)) {
    arts_db_rdzv_discard_landing(a->rdzv_txid, a->db_size, a->rdzv_cookie);
    arts_db_axis_drop(db, 1u);
    return;
  }
  struct arts_db_cache_s *cache = &db->cache;

  /* Every response kind carries the server's descriptor size; a first
   * touch, whose landing the name's bound sized, may reach either with the
   * exact size still unlearned. */
  arts_db_cache_learn_size(cache, a->db_size);

  if (a->data_present == 1 && a->rdzv_txid != 0) {
    /* The payload travels one-sided: pair this packet with the write
     * completion (either may arrive first); install+resume when both are
     * in. */
    struct snapshot_landed_ctx_s *ctx =
        (struct snapshot_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db = db;
    ctx->db_guid = a->db_guid;
    ctx->landing = (struct arts_db_buffer_s *)(uintptr_t)a->rdzv_cookie;
    ctx->version = a->version;
    ctx->data_size = a->db_size;
    arts_net_rdzv_expect(a->rdzv_txid, a->db_size, snapshot_landed_cb,
                         snapshot_landed_discard, ctx);
    return;
  }

  /* No PUT consumed the advertised landing.  Two readings, told apart by the
   * version the reply carries, and the landing's fate differs:
   *   - version 0 (ARTS_GRANT_VERSION_NONE, "the server holds nothing"):
   *     nobody has written the block, so there are no bytes to fetch, and
   *     this rank is entitled to storage of the declared size whatever its
   *     contents — adopt the landing it already allocated, stamped 1 rather
   *     than the 0 that means "nothing";
   *   - any other version is the server's dedup verdict (known_v >= cur_v)
   *     or a same-rank serve: this cache already holds bytes at that version
   *     (below) — return the landing. */
  if (a->rdzv_cookie != 0) {
    struct arts_db_buffer_s *landing =
        (struct arts_db_buffer_s *)(uintptr_t)a->rdzv_cookie;
    if (a->version == 0) {
      (void)arts_db_buf_adopt_landing(
          cache, 1u, landing,
          atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    } else {
      arts_db_buf_landing_return(landing);
    }
  }

  /* A server credits this rank with a version only where bytes at it reached
   * this cache: a PUT it served here, installed before the window that asked
   * for it closed, or a release made here.  The window keeps every later
   * request behind that install, so a reply that moves no bytes never names a
   * version above the one installed here. */
#ifndef NDEBUG
  {
    arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *buf =
        (struct arts_db_buffer_s *)arts_shared_get(buf_h);
    uint64_t held =
        buf != NULL ? atomic_load_explicit(&buf->version, memory_order_acquire)
                    : 0u;
    arts_db_buf_release(&buf_h);
    assert(a->version <= held &&
           "a reply that moves no bytes named a version this cache lacks");
  }
#endif
  bool closed = arts_db_ro_combine_on_terminal(cache);
  arts_db_axis_drop(db, closed ? 1u : 0u);
}
#endif /* the versioned-snapshot read path */

/* arts_handler_db_grant_invalidate (GRANT_INVALIDATE) lives per read source:
 * coherence/grant_home.c (commutative signed counter) and
 * coherence/grant_owner.c (publish-target-then-withdraw). */

/* arts_handler_db_publish_ack is the shared flight-completion body, defined
 * ONCE in coherence/coherence.c for every publishing arm (gated
 * !EXCL && (!OWNER || INV)); the exclusion arm has no synchronous publish and
 * its dispatcher fatals on the message. */

/* The arm's step at a caching rank, between the notice's lookup and the
 * cache's retire, on the descriptor the lookup pinned; it returns the read
 * grants it cancelled, which the answer reports.  EXCL·RETAIN cancels the
 * read grant this rank holds with its debt, whatever its reader count; no
 * other arm has a step. */
static inline uint32_t cache_destroy_arm_step(struct arts_db_s *db) {
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  return arts_excl_cancel_read_grant(&db->cache);
#else
  (void)db;
  return 0u;
#endif
}

/* Cat-C pure body (CACHE_DESTROY).  The wire dispatcher has already looked
 * the cache up once, with a held ref, and passes the db_s as item_v (cache is
 * its FIRST member, offset 0), or NULL on a miss; a home never sends this to
 * its own rank.  Its home tells each rank on its roster once, from the
 * destroy whose retire detached the block; every such rank installed its
 * cache before the request that put it there, so in a run inside the contract
 * the lookup hits unless that cache is gone already.
 *
 * On a hit the arm's step runs, then the route-slot detach of the object the
 * message was dispatched on (CAS value→NULL + drop the install ref), through
 * its self_cb under the dispatcher's ref, which keeps the descriptor across
 * the retire; the cb deleter (arts_db_cache_destructor) runs at refcount 0 and
 * does the cleanup (free the parked-waiter nodes).  A parked EDT is an acquire
 * the destroy contract excludes, and so is a release still waiting for its
 * publish (a destroy follows the release of every hold), so no wake is
 * attempted.  Hit or miss, and whether or not the retire found the cache
 * still installed, the notice is answered once, after the retire, to the
 * home the header names, echoing its token unchanged, with the read grants
 * the arm's step cancelled (0 on a miss): the home's round owes one unit for
 * it.  Nothing here parks or looks the block up again. */
void arts_handler_db_cache_destroy(void *item_v, void *args_v) {
  const struct arts_db_cache_destroy_args_s *a =
      (const struct arts_db_cache_destroy_args_s *)args_v;
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  uint32_t cancelled = 0u;
  if (db != NULL) {
    cancelled = cache_destroy_arm_step(db);
    (void)arts_ooo_retire(a->db_guid, db->self_cb);
  }
  arts_send_db_cache_destroy_ack(a->sender, a->db_guid, a->home_token,
                                 cancelled);
}

/* arts_handler_db_cache_destroy_ack, the home's side of the round, is the
 * round's own (coherence/destroy.c). */

/* The OWNER SNAPSHOT_REDIRECT handler arts_handler_db_snapshot_redirect lives
 * in coherence/val/owner.c (owner-side, REDIRECT only exists under OWNER). */
