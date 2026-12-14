/* SPDX-License-Identifier: Apache-2.0
 *
 * Coherence protocol wire-message handlers (receive side) + home-side
 * dedup / ownership-transfer helpers.
 *
 * The matching arts_send_db_* SENDERS (packet fill + send) live in
 * senders.c.
 *
 * Resolution discipline.  A message that names a block (a request, a release
 * leg, a destroy, a hop, a home's invalidate or redirect — e.g.
 * GRANT_REQUEST / PUBLISH / DESTROY / GRANT_INVALIDATE / SNAPSHOT_REDIRECT /
 * FLUSH_COMMIT) runs on the block's descriptor at the rank it reaches: the
 * dispatcher resolves it once (arts_db_resolve), held across the call, and
 * hands a pure (item, args) body the cache.  At the home a miss parks in the
 * out-of-order engine (a create homed elsewhere does not wait for its home),
 * which runs the body on the block the create installs; every other rank
 * installs its descriptor before the request that makes the home name it, so
 * a miss there, a message for a block already destroyed, ends the run naming
 * the block and the message (arts_db_miss).  Three keep a miss action of
 * their own: a CACHE_DESTROY that finds no cache is still answered, since the
 * home's round owes a unit for every notice; EXCL·RETAIN's RECALL, which a
 * stale retainer bit may send after the notice, is dropped; and a read
 * request of VAL, INV or EXCL, or on VAL, INV and EXCL·RETAIN a hop of one,
 * is answered GONE, which its requester judges (at the home, GONE answers it
 * only in a destroyed home's window).  An (item, args) body operates on the
 * already-resolved, ref-pinned cache (the FIRST member of the db_s the caller
 * hands it) and does not look it up to operate on it.  A message handed over
 * as the whole packet (the EXCL·RETAIN FORWARD and RECALL) has a wire entry
 * that resolves its block once and a body on the object (a FORWARD that
 * serves this rank its own read request is an answer, below).  The answers
 * look nothing up:
 *   - Answers to this rank's own requests (VAL, INV; EXCL: EXCL_GRANT,
 *     EXCL_DELIVER, GONE, and under RETAIN the EXCL_FORWARD that serves the
 *     owner its own read request): the entry takes the requester's descriptor
 *     from the token the answer echoes, under the count the open request
 *     holds.  A VAL or INV read request's answer (SNAPSHOT_RESPONSE,
 *     INV_DELIVER, GONE), EXCL's GONE and EXCL·RETAIN's forward of the owner's
 *     own read request decide "retired" from the destroy's owed answer in the
 *     pre-image of their own closing CAS, after installing or ending the
 *     request's landing (GONE, which moved no bytes, only ends it, and on EXCL
 *     none), and read no tag; on owed each closes the request, serves nothing,
 *     sends the destroy's answer and drops that count, and what it installed
 *     is nothing anyone reads.  An EXCL read grant commits whatever the tag
 *     shows and decides in its CAS: EXCL·PURGE's never finds owed (the
 *     destroy's notice follows the home's zero counts, which wait for the
 *     grant's return), so finding it is fatal; EXCL·RETAIN's, on owed, admits
 *     nothing, returns the grant and sends the destroy's answer.  Any other
 *     answer runs the body on it or, when its tag shows it retired, commits
 *     nothing, ends the landing and drops that count (coherence.h; on EXCL,
 *     whose landing is the stable buffer, once any bytes in flight have
 *     landed).  The answers to a round a rank started (an INV round's acks,
 *     which reach the home under HOME and the write grant's holder under
 *     OWNER, a transfer's CONFIRM, the EXCL_CONFIRM that ends a migration)
 *     take that rank's descriptor from the token the round's messages carried
 *     (the INV round's token, the others' home token) the same way, under the
 *     round's count.
 *     So does EXCL·RETAIN's RORET, a read grant's return, under that grant's
 *     unit in r, which keeps the home installed: the destroy marks the word,
 *     keeping its counts, and the step that takes them to zero retires it.  A
 *     destroy notice's answer reports the read grants the notice cancelled
 *     (EXCL·RETAIN), whose step on r it takes before the round's.  Under
 *     EXCL·PURGE in rank memory the PUBLISH_CTS that answers a landing-less
 *     release's announce takes the releaser's descriptor from its token under
 *     the count that release's continuation holds.  FLUSH's answers resolve
 *     nothing: a fetch response reaches the block through the parked EDT it
 *     names, and an ACK or a CTS takes a unit of the write-back's cut record,
 *     whose held pin keeps the descriptor.  A create's credit answer takes
 *     the creator's descriptor from its token, under the count the creator
 *     took for it.
 *
 * Self-sends.  On this rank a block has one descriptor, which the sending
 * caller holds, so a sender whose target is this rank acts on it and never
 * resolves the GUID again (coherence.h, "Self-sends"): under a count of its
 * own (arts_db_on_self, arts_db_read_on_self) where the body can drop the
 * count its caller runs under, or on the caller's count once
 * arts_db_self_live found it live; a descriptor no longer live ends the run,
 * but for a read request this rank sends itself and VAL·OWNER's redirect of
 * one to the home's own rank, a hop, which are answered GONE as on the wire.
 * EXCL·RETAIN's RECALL alone runs on what a lookup finds when its descriptor
 * is not live, and drops a miss.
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
 * may carry the hand-back, accepted once the stamp is in place), INV·HOME runs
 * the release's invalidation round — so its whole body lives in the arm's own
 * TU.  Under OWNER a release publishes nothing to the home (VAL's ownership
 * moves owner to owner, INV's owner runs its round itself), and EXCL and
 * FLUSH have release messages of their own (EXCL_RELEASE, RETAIN's
 * owner-to-owner EXCL_DELIVER, FLUSH_COMMIT); none of them sends
 * MSG_DB_PUBLISH, so none defines this body. */

/* The DESTROY body: a block's destroy at its home, on the descriptor the
 * dispatcher resolved or the destroyer holds, either way under a count that
 * frame holds.  The storage kind decides.  A GPU kind lives on its creating
 * rank alone and keeps no home protocol: it is retired here, its storage going
 * once the last reference drops.  A coherent block goes to its arm
 * (arts_db_destroy_arrived): one begin per block opens the destroy round over
 * its own exact roster (the creator, the readers, every write requester), then
 * the descriptor is retired through its self_cb: both at once, on EXCL·PURGE
 * at the marked word's zero edge (by the destroy or the last counted release),
 * on EXCL·RETAIN the begin before the mark, the retire at the step emptying the
 * marked word; the descriptor stays until the round's last unit and every other
 * count are gone.  Any waiter left parked at destroy time (UB per OCR) is
 * never woken, and its slot's descriptor pin keeps the descriptor, and so the
 * waiter, until the process ends.  The caller is not held for the round. */
void arts_handler_db_destroy(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  const struct arts_db_destroy_args_s *a =
      (const struct arts_db_destroy_args_s *)args_v;
  if (db->db_type != ARTS_DB) {
    (void)arts_ooo_retire(a->db_guid, db->self_cb);
    return;
  }
  arts_db_destroy_arrived(db);
}

/* A create's arrival at the home (arts_handler_db_create), its credit answer
 * (arts_handler_db_create_return) and the names' refill and batch live in
 * db.c, with the create. */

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
 * ends), then close the window by its CAS, which resumes the window's batch
 * or, with the destroy's answer owed, sends that answer instead.  Fires on
 * {packet, write-completion} pairing, either arrival order, on a
 * dispatch-path progress thread.  The context borrows the read request's
 * count: the window stays open until the answer this callback commits. */
struct snapshot_landed_ctx_s {
  struct arts_db_s *db; /* the token's descriptor */
  struct arts_db_buffer_s *landing;
  uint64_t version;
  uint64_t data_size;
};

static void snapshot_landed_cb(void *arg) {
  struct snapshot_landed_ctx_s *ctx = (struct snapshot_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->db;
  struct arts_db_cache_s *cache = &db->cache;
  arts_db_buf_install_landed(cache, ctx->version, ctx->landing,
                             ctx->data_size);
  arts_free(ctx);
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  bool closed = arts_db_ro_combine_on_terminal(cache);
  arts_db_census_served(census);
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
 * which the read request's count keeps.  Whether that descriptor was retired
 * is decided by the window's closing CAS alone, after the install: with the
 * destroy's answer owed it closes the window and sends that answer, and a
 * landing it installed is one nothing reads.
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
   *     no write is published at the server, so there are no bytes to fetch,
   *     and this rank is entitled to storage of the declared size whatever
   *     its contents — adopt the landing it already allocated, stamped 1
   *     rather than the 0 that means "nothing";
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

/* GONE, an answer: the window's request or its redirect found no block.  The
 * landing the request advertised is ended first, on every path: no answer of
 * the request moved bytes into it.  The window's CAS then closes it and
 * decides (arts_db_ro_gone); the frame drops the read request's count
 * last. */
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  arts_db_rdzv_discard_landing(0u, 0u, p->cookie);
  arts_db_ro_gone(&db->cache);
  arts_db_axis_drop(db, 1u);
}
#endif /* the versioned-snapshot read path */

/* arts_handler_db_grant_invalidate (GRANT_INVALIDATE) lives per read source:
 * coherence/grant_home.c (commutative signed counter) and
 * coherence/grant_owner.c (publish-target-then-withdraw). */

/* arts_handler_db_publish_ack is the shared flight-completion body, defined
 * ONCE in coherence/coherence.c for every publishing arm (gated
 * !EXCL && (!OWNER || INV)); the exclusion arm has no synchronous publish and
 * its dispatcher fatals on the message. */

/* The arm's step at a caching rank after the cache's retire, on the
 * descriptor the lookup pinned: every arm but FLUSH defers the answer, in
 * one CAS on the word that holds the read axis, to the closer of this rank's
 * read request when it is out (arts_db_notice_defer), and the step returns
 * true.  EXCL·RETAIN's step (arts_excl_notice_step) also cancels the read
 * grant this rank holds with its debt, whatever its reader count, in that
 * CAS, and sets *cancelled, which the answer reports. */
static inline bool cache_destroy_owed_step(struct arts_db_s *db,
                                           uint64_t home_token,
                                           uint32_t *cancelled) {
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  return arts_excl_notice_step(db, home_token, cancelled);
#elif !defined(ARTS_VALIDITY_FLUSH)
  (void)cancelled;
  return arts_db_notice_defer(db, home_token);
#else
  (void)db;
  (void)home_token;
  (void)cancelled;
  return false;
#endif
}

/* The arm's step after the answer, or after the deferral of it, on the same
 * descriptor: EXCL·RETAIN answers each read the home forwarded here that
 * ro_serve still holds (arts_excl_notice_serves); no other arm has one. */
static inline void cache_destroy_serve_step(struct arts_db_s *db) {
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  arts_excl_notice_serves(db);
#else
  (void)db;
#endif
}

/* CACHE_DESTROY's pure body.  The wire dispatcher has already looked the
 * cache up once, with a held ref, and passes the db_s as item_v (cache is its
 * FIRST member, offset 0), or NULL on a miss, which this notice alone answers
 * rather than ending the run; a home never sends this to its own rank.  Its
 * home tells each rank on its roster once, from the frame that began the
 * block's round (the destroy or, on EXCL·PURGE, the last release); every such
 * rank installed its cache before the request that put it there, so in a run
 * inside the contract the lookup hits unless that cache is gone already.
 *
 * On a hit the route-slot detach of the object the message was dispatched on
 * runs first (CAS value→NULL + drop the install ref), through its self_cb
 * under the dispatcher's ref, which keeps the descriptor across the retire;
 * the cb deleter (arts_db_cache_destructor) runs at refcount 0 and does the
 * cleanup (free the parked-waiter nodes).  A parked EDT is an acquire the
 * destroy contract excludes, and so is a release still waiting for its
 * publish (a destroy follows the release of every hold), so no wake is
 * attempted.  Then the arm's step after the retire: with this rank's read
 * request out the answer is deferred to its closer, which sends it.  The
 * retire comes first, so the answer, whoever sends it, follows this rank's
 * retire; a closer that runs between the two finds no answer owed, commits
 * on the retired cache, and the CAS then finds the request closed (or, on
 * EXCL·RETAIN, a grant it cancels).  Otherwise, hit or miss, and whether or
 * not the retire found the cache still installed, the notice is answered
 * once, after the retire, to the home the header names, echoing its token
 * unchanged, with the read grants the arm's step cancelled (0 on a miss): the
 * home's round owes one unit for it.  Then, on a hit, EXCL·RETAIN's step
 * answers the reads ro_serve still holds.  Nothing here parks or looks the
 * block up again. */
void arts_handler_db_cache_destroy(void *item_v, void *args_v) {
  const struct arts_db_cache_destroy_args_s *a =
      (const struct arts_db_cache_destroy_args_s *)args_v;
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  uint32_t cancelled = 0u;
  if (db != NULL) {
    (void)arts_ooo_retire(a->db_guid, db->self_cb);
    if (cache_destroy_owed_step(db, a->home_token, &cancelled)) {
      cache_destroy_serve_step(db);
      return;
    }
  }
  arts_send_db_cache_destroy_ack(a->sender, a->db_guid, a->home_token,
                                 cancelled);
  if (db != NULL) {
    cache_destroy_serve_step(db);
  }
}

/* arts_handler_db_cache_destroy_ack, the home's side of the round, is the
 * round's own (coherence/destroy.c). */

/* The OWNER SNAPSHOT_REDIRECT handler arts_handler_db_snapshot_redirect lives
 * in coherence/val/owner.c (owner-side, REDIRECT only exists under OWNER). */
