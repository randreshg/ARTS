/* SPDX-License-Identifier: Apache-2.0
 *
 * The INV engine — everything both read sources run identically.
 *
 * The reader plane (fetch install and the transitions that take its chain)
 * and the invalidation round (the hold and its queue, the snapshot of the
 * list of copies, multicast, ack accounting, finish) live here, along with
 * the cache lifecycle and the wire senders.  What is left to the read-source
 * TUs is what "where do the canonical bytes live" actually changes:
 *
 *   - an RO acquire: served locally (HOME, at the home rank) or redirected to
 *     the current grant holder (OWNER);
 *   - a release: publishes the payload to the home, whose round it asks for
 *     (HOME), or joins the round of its own rank, the grant's holder, unless
 *     it finds no copy left to retire (OWNER);
 *   - a read request at the home: answered from the home's buffer (HOME) or
 *     forwarded to the holder (OWNER), which records the reader in its list.
 *
 * Write ownership is not here at all: it is the migrating grant
 * (coherence/grant.c plus its read-source half), shared with VAL.
 *
 * Compiled only for ARTS_VALIDITY=INV.
 */
#include "arts/coherence/inv/types.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_queue.h"
#include "arts/gas/guid.h"
#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/system/identity.h"
#include "arts/system/print.h" /* ARTS_ERROR */
#include "arts/system/schedfuzz.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
#include "arts/counter/Preamble.h"

/* ===== pure arbiters (private copy — see arbiters.c) ==================== */
#include "arbiters.c"

/* The teardown's count of the destroy answers deferred to a fetch and not yet
 * sent: a covered fetch can leave one in a legal run. */
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
#define INV_NOTICE_OWED_COUNT(n) arts_db_notice_answers_owed_add(n)
#else
#define INV_NOTICE_OWED_COUNT(n) ((void)0)
#endif

/* ===== the request axes (shared grant plane hooks) ======================= */
/* Commit `op` on the reader word; returns the pre-image, *post the image. */
static ARTS_ALWAYS_INLINE uint64_t inv_req_step(struct arts_db_cache_s *cache,
                                                int op, uint64_t *post,
                                                uint32_t *act) {
  uint64_t cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  uint64_t next;
  for (;;) {
    next = inv_cache_compute_next(cur, op, 0u, act);
    if (next == cur ||
        atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
      break;
    }
  }
  *post = next;
  return cur;
}

bool arts_db_rw_req_claim(struct arts_db_cache_s *cache) {
  uint64_t post;
  uint32_t act;
  (void)inv_req_step(cache, INV_CACHE_OP_RW_CLAIM, &post, &act);
  return act == INV_CACHE_ACT_WON;
}

void arts_db_rw_req_commit(struct arts_db_cache_s *cache) {
  uint64_t post;
  uint32_t act;
  uint64_t pre = inv_req_step(cache, INV_CACHE_OP_RW_COMMIT, &post, &act);
  if (act == INV_CACHE_ACT_LATE) {
    ARTS_ERROR("inv: guid %lu commits a write request it has not claimed "
               "(word=%llx)",
               (unsigned long)cache->db_guid, (unsigned long long)pre);
  }
}

void arts_db_rw_req_giveback(struct arts_db_cache_s *cache) {
  uint64_t post;
  uint32_t act;
  uint64_t pre = inv_req_step(cache, INV_CACHE_OP_RW_GIVE, &post, &act);
  if (act == INV_CACHE_ACT_LATE) {
    ARTS_ERROR("inv: guid %lu gives back a write request it has not claimed "
               "(word=%llx)",
               (unsigned long)cache->db_guid, (unsigned long long)pre);
  }
}

/* The grant lands (HOME: its install; OWNER: its confirmation) and closes the
 * write axis.  A fetch still out keeps whoever is parked on it for its own
 * reply; under HOME the install's cover served, before this clear, every
 * reader parked until then. */
void arts_db_rw_req_clear(struct arts_db_cache_s *cache) {
  uint64_t post;
  uint32_t act;
  uint64_t pre = inv_req_step(cache, INV_CACHE_OP_RW_CLEAR, &post, &act);
  if (act == INV_CACHE_ACT_LATE) {
    ARTS_ERROR("inv: guid %lu got a write grant it has no request out for "
               "(word=%llx)",
               (unsigned long)cache->db_guid, (unsigned long long)pre);
  }
}

bool arts_db_notice_defer(struct arts_db_s *db, uint64_t home_token) {
  struct arts_db_cache_s *cache = &db->cache;
  db->notice_home_token = home_token;
  arts_sched_fuzz_point(); /* widen the retire<->decision window */
  /* With no fetch out the step decides on its acquire load and writes
   * nothing.  That load cannot read the word as idle while a fetch is out:
   * the only step from idle to a fetch out is a reader's opening CAS
   * (arts_handler_db_acquire), which a notice inside the destroy contract is
   * ordered after, directly or through the CAS of a grant's cover that read
   * it, and no closer opens a next fetch. */
  uint64_t post;
  uint32_t act;
  uint64_t pre = inv_req_step(cache, INV_CACHE_OP_NOTICE, &post, &act);
  if (act == INV_CACHE_ACT_LATE) {
    ARTS_ERROR("inv: guid %lu was told of its destroy twice (word=%llx)",
               (unsigned long)cache->db_guid, (unsigned long long)pre);
  }
  if (act != INV_CACHE_ACT_DEFER) {
    return false;
  }
  INV_NOTICE_OWED_COUNT(1);
  INCREMENT_NUM_DB_NOTICE_DEFERRED_BY(1);
  return true;
}

/* ===== cache lifecycle ================================================== */

void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank) {
  /* Reader word: IDLE, no fetch open, chain empty.  A creator's copy is a
   * valid read copy — it holds the bytes it is about to write. */
  uint64_t seed = 0ULL;
  bool creator = (kind == ARTS_DB_INIT_CREATOR_HOME ||
                  kind == ARTS_DB_INIT_CREATOR_REMOTE);
  if (creator) {
    seed = INV_CACHE_MAKE(INV_RO_VALID, 0u, 0u);
  }
  atomic_store_explicit(&c->cache_state, seed, memory_order_relaxed);
  /* Grant plane.  A creator boots holding the write right with the
   * create-default RW acquire's own hold under it; everyone else starts at
   * the all-zero word, which IS "not the owner". */
  atomic_init(&c->writer_count, creator ? ARTS_GRANT_SEED_HOLDING : 0u);
  arts_pending_rw_queue_init(&c->pending_rw);
  c->owed_ack_token = 0u;
  c->owed_ack_version = 0u;

#ifndef ARTS_RETENTION_PURGE
  c->incoming_new_owner = ARTS_NO_PENDING_OWNER;
  c->incoming_new_owner_rdzv = ARTS_RDZV_NO_LANDING;
  c->incoming_new_owner_have = ARTS_GRANT_VERSION_NONE;
  c->incoming_new_owner_token = 0u;
  c->incoming_new_owner_home_token = 0u;
  /* The creator's tenure, the number the home names it with. */
  atomic_store_explicit(&c->tenure, 0u, memory_order_relaxed);
#endif
  /* INV's sharer plane carries no version ledger by construction; NULL selects
   * the shared transfer helper's empty-map branch. */
  c->cached_version = NULL;
#ifdef ARTS_READ_SOURCE_OWNER
  /* No reader served and no round held: every rank's cache can hold the
   * write grant. */
  arts_rank_bitset_init(&c->served, arts_global_rank_count);
  assert(c->served.nwords <= INV_ROUND_MAX_WORDS &&
         "a round keeps one target mask per list word on its stack");
  atomic_store_explicit(&c->round.round_queue, (uintptr_t)0,
                        memory_order_relaxed);
  atomic_store_explicit(&c->round.round_acks, 0u, memory_order_relaxed);
  c->round.round_entries = NULL;
#endif
  arts_db_cache_common_init(c, db_guid, db_size, kind, creator_rank);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* Frees the entries still queued on a round and the batch of a round that
 * never finished; their records are their EDTs' (edt_queue.h).  Under the
 * destroy contract both are empty.  Relaxed: the last-reference decrement
 * that runs this orders it after every pusher, each of which pushed under a
 * reference it released after. */
static void inv_round_free(struct arts_db_inv_round_s *round) {
  struct arts_db_inv_entry_s *e =
      (struct arts_db_inv_entry_s *)(atomic_exchange_explicit(
                                         &round->round_queue, (uintptr_t)0,
                                         memory_order_relaxed) &
                                     ~INV_ROUND_OPEN);
  while (e != NULL) {
    struct arts_db_inv_entry_s *nx = e->next;
    arts_free(e);
    e = nx;
  }
  for (e = round->round_entries; e != NULL;) {
    struct arts_db_inv_entry_s *nx = e->next;
    arts_free(e);
    e = nx;
  }
  round->round_entries = NULL;
}
#endif

void arts_db_cache_destructor(struct arts_db_cache_s *cache) {
  if (cache == NULL) {
    return;
  }
  arts_db_cache_common_destroy_pre(cache); /* buffer-NULL FIRST */
  arts_pending_rw_queue_destroy(&cache->pending_rw);
#ifdef ARTS_READ_SOURCE_OWNER
  inv_round_free(&cache->round);
  arts_rank_bitset_destroy(&cache->served);
#endif
  arts_db_cache_common_destroy_post(cache);
}

/* The reader plane's VALID is a claim to durable bytes, and it dies exactly
 * one way — an INVALIDATE arrives.  A create that takes no hold is given no
 * bytes, so seeding VALID there would leave a claim nothing can retire until
 * some later round happens to name this rank: its own reads would be answered
 * from a copy it never held, and the ensure that materializes a first image
 * would do so on a rank with no right to one.  Retract the claim instead, and
 * only the claim.  It runs on a descriptor the create built, before that
 * descriptor is published, so the word is the create's seed; the CAS keeps
 * every other field as it finds it. */
void arts_db_create_retract_creator_copy(struct arts_db_s *db) {
  struct arts_db_cache_s *cache = &db->cache;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (INV_CACHE_RO(cur) != INV_RO_VALID) {
      return;
    }
    next =
        INV_CACHE_WITH_REQ(INV_CACHE_MAKE(INV_RO_IDLE, INV_CACHE_INFLIGHT(cur),
                                          INV_CACHE_HEAD_RO(cur)),
                           INV_CACHE_RW(cur));
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
}

void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size) {
#ifdef ARTS_READ_SOURCE_HOME
  /* Under HOME the home owns ONE stable buffer for the DB's whole
   * lifetime, installed here at version 0: no write is published in it.
   * Publishes land in it one-sided and in place, the creator's first at
   * version 2 (its own buffer starts at 1).  A read is served from it as it
   * is, and a copy served before that publication is a roster member the
   * publication's round retires. */
  if (db_size > 0) {
    arts_db_buf_install(cache, /*new_version=*/0, /*data_payload=*/NULL,
                        db_size);
  }
#else
  /* Under OWNER the home holds routing and permission, never payload: a read
   * is redirected to the grant's holder (served here when the home holds the
   * grant), which serves it from its own copy; a create that acquires nothing
   * leaves its storage to its first use. */
  (void)cache;
  (void)db_size;
#endif
}

void arts_db_destroy_arrived(struct arts_db_s *db) {
  arts_db_home_destroy_now(db);
}

/* The teardown, run by the destroy: the destroy round's begin, which one
 * destroy of the block wins, then the winner's retire (the slot return) and
 * the round (coherence.h) over the roster, so its CACHE_DESTROYs leave once
 * however many destroys arrive; the roster is read after the retire, under
 * the count the destroy runs under, and each rank is charged before its
 * notice leaves, the round's units a word of their own,
 * apart from an invalidation round's acks.  The roster
 * is complete: every rank holding a cache of the block (its creator, every
 * read requester and every write requester) has a bit, so each is told.  No
 * pending_rw drain: the grant request queue is single-consumer (the transfer
 * baton's holder), and a legitimately destroyed DB has no outstanding
 * acquires.  No release is waited for: every release that awaits an answer
 * (a round, at the home or at the grant's holder, a hand-back) keeps its
 * EDT's destroy of the block, and the events that order another EDT's
 * destroy after it, behind that answer by its record in the EDT's queue, so
 * under the destroy contract none arrives after the destroy; a transfer's
 * CONFIRM that does (where the home revokes and nothing gates on it) reaches
 * the retired descriptor through its home token, which the baton tenure's
 * count keeps, and only ends the tenure.
 * Under OWNER the home rank's own fetch can be out, and the home sends its
 * own rank no notice: before the first notice leaves, the frame charges one
 * more unit and defers it to that fetch's closer, or gives it back at once
 * when no fetch is out.  Under HOME the home rank serves its own reads and
 * opens no fetch. */
void arts_db_home_destroy_now(struct arts_db_s *db) {
  if (!arts_db_destroy_begin(db, 1u)) {
    return;
  }
  bool detached = arts_db_destroy_retire(db);
  assert(detached && "the round's one retire found its home installed");
  (void)detached;
#ifdef ARTS_READ_SOURCE_OWNER
  uint64_t own_token = arts_db_destroy_charge(db);
  if (!arts_db_notice_defer(db, own_token)) {
    arts_db_destroy_finish(db);
  }
#endif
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

/* ===== the invalidation round ===========================================
 * INV's whole identity, and the only thing this arm adds to the shared grant.
 *
 * A release completes only once every copy of the data block it just wrote
 * is dead: the call returns, and its EDT's later synchronizing operations
 * and its later operations on the block wait behind its record in the EDT's
 * queue until then.  The rank that runs the round — the home under HOME,
 * the write grant's holder under OWNER — runs one round at a time, held
 * through round_queue (its declaration states the protocol): a release that
 * finds the word idle claims it and runs its own entry, one that finds it
 * held pushes its entry and leaves it to the holder.  A round stamps the
 * version of the payload that landed in place (HOME), snapshots the list of
 * copies (HOME: the home's roster; OWNER: the holder's served list) and,
 * only when the snapshot names a copy to retire, arms the ack count and
 * multicasts INVALIDATE.  It is finished by the thread that ran it when it
 * retired nothing (the release that claimed the round, or a finisher that
 * took the batch), or by the ack whose decrement reaches zero.  The finisher
 * answers the batch's releases, then ends the hold or takes what arrived
 * meanwhile and runs it, in a loop.  Under HOME it acknowledges each
 * releaser; an acknowledgement to a releaser on the home rank runs inline,
 * on the finisher, and its handler closes the records it covers there.
 * Under OWNER every releaser is the holder's rank, and the finisher takes
 * each entry's unit on its record.  Either way the closed records' EDTs run
 * what they parked behind them, other EDTs' included, on the finisher,
 * before it goes on, so a parked write half of this block pushes its entry
 * on the round the finisher still holds.
 *
 * A batch is order-insensitive: at most one version stamp (the entry that
 * carries data) and a set of commuting answers.  The snapshot is a per-word
 * exchange of every word, none skipped on a zero load, so a rank registered
 * during the round lands in the NEXT one — which is correct, because it will
 * be served the bytes this round published.  Under HOME the exchange writes
 * the batch's releasers back in, because a releaser's copy is a sharer's
 * copy from then on and only a later round may retire it; under OWNER it
 * writes 0, since the holder's own copy is the newest and the holder's bit
 * is never in its own list while it runs a round, and a holder that ships
 * passes its own rank on in the trailer.
 */

/* Under the hold.  Returns the batch when no copy needs retiring (the caller
 * finishes it), NULL when the round is armed (its last ack finishes it). */
static struct arts_db_inv_entry_s *
inv_round_run(struct arts_db_inv_round_s *round, struct arts_db_s *runner,
              struct arts_db_inv_entry_s *batch) {
  struct arts_db_cache_s *cache = &runner->cache;
  INCREMENT_NUM_INVALIDATE_ROUND_BY(1);
#ifdef ARTS_READ_SOURCE_HOME
  /* Single publication point: a landed entry's bytes are already IN PLACE in
   * the stable buffer (the commit-leg pairing gates the queue), so publishing
   * is the version stamp alone.  At most one entry of a batch carries data —
   * payload publishes are globally serialized (one flight per rank, the
   * releaser's count-dropping edge waits in its record for this round's ACK,
   * and the write right migrates only after) — which the stamp's
   * monotonicity check enforces loudly. */
  uint64_t maxv = 0;
  for (struct arts_db_inv_entry_s *e = batch; e != NULL; e = e->next) {
    if (e->vnew > maxv) {
      maxv = e->vnew;
    }
    if (e->landed) {
      arts_db_buf_bump_inplace(cache, e->vnew);
    }
  }
  /* Advance the publication axis over the WHOLE batch, data-less entries
   * included: a same-rank release moves no bytes (the home buffer IS the
   * owner's working buffer) but its round still retires every remote copy,
   * so it is a publication and readers served after it must be given a
   * stamp that says so. */
  if (maxv > atomic_load_explicit(&runner->hver, memory_order_relaxed)) {
    atomic_store_explicit(&runner->hver, maxv, memory_order_release);
  }
  /* The home rank is exempt: its own buffer is the canonical copy, and this
   * round just stamped it. */
  const unsigned int exempt = arts_global_rank_id;
  /* Self-exclusion names the ranks that actually WROTE this round — the
   * batch's releasers — not whatever the directory currently points at.
   * The justification for skipping a rank is "its copy is the newest by
   * definition", and that is true of a releaser.  Where the home
   * revokes, `rw_holder` may still name the previous generation, because
   * the home flips it only at the CONFIRM, well after the new owner has
   * installed and (under HOME, which has no confirm gate) already run and
   * released, so excluding by `rw_holder` would skip exactly the
   * ex-holder that this round exists to retire; where grants come back
   * unasked, the home names no holder at all. */
  unsigned int writers[8];
  unsigned int nwriters = 0;
  for (struct arts_db_inv_entry_s *e = batch; e != NULL; e = e->next) {
    bool seen = false;
    for (unsigned int k = 0; k < nwriters; k++) {
      if (writers[k] == e->releaser_rank) {
        seen = true;
        break;
      }
    }
    if (seen) {
      continue;
    }
    /* A batch holds releases of the one rank that holds the write
     * right, which leaves it only at a commit after that rank's round
     * finished, so it names one releaser; a releaser dropped here would be
     * a target of its own round and lose its sharer bit. */
    if (nwriters == (unsigned int)(sizeof(writers) / sizeof(writers[0]))) {
      ARTS_ERROR("inv: guid %lu round batch names more than %u releasers",
                 (unsigned long)cache->db_guid, nwriters);
    }
    writers[nwriters++] = e->releaser_rank;
  }
  /* Roster snapshot: per word, the targets are the copies the exchange took
   * out, and the batch's releasers are what it writes in (inv_round_keep_word;
   * a releaser's copy is a sharer's copy from its release on, durable until a
   * later round retires it).  That is what lets the next owner's first
   * release find the ex-holder however that owner's CONFIRM is timed where
   * the home revokes; a snapshot that dropped the writer left its copy live
   * and uninvalidated whenever that round beat the CONFIRM. */
  struct arts_rank_bitset_s *bs = &runner->roster;
  const unsigned int nwords = bs->nwords; /* <= INV_ROUND_MAX_WORDS (init) */
  uint64_t tmask[INV_ROUND_MAX_WORDS];
  uint32_t ntargets = 0;
  for (unsigned int wi = 0; wi < nwords; wi++) {
    uint64_t keep = inv_round_keep_word(wi * 64u, writers, nwriters, exempt);
    /* Same-word pairing with a read serve's fetch_or of this word
     * (arts_handler_db_inv_request): the later of the two reads the other,
     * so the serve is a target here or follows the stamp above. */
    uint64_t snap =
        atomic_exchange_explicit(&bs->words[wi], keep, memory_order_acq_rel);
    tmask[wi] = inv_round_targets_word(snap, keep, wi * 64u, exempt);
    ntargets += (uint32_t)__builtin_popcountll(tmask[wi]);
  }
#else
  (void)batch;
  /* The holder's list: every copy in it is a target, the exchange writes 0,
   * and the holder's own bit is not in it while it holds a round.  Same-word
   * pairing with a serve's fetch_or of each word (inv_holder_serve, in
   * inv/owner.c): the later of the two reads the other, so
   * either the round names the reader, or the serve follows this exchange
   * and the release's version bump before it, and is served those bytes. */
  struct arts_rank_bitset_s *bs = &cache->served;
  const unsigned int nwords = bs->nwords; /* <= INV_ROUND_MAX_WORDS (init) */
  uint64_t tmask[INV_ROUND_MAX_WORDS];
  uint32_t ntargets = 0;
  for (unsigned int wi = 0; wi < nwords; wi++) {
    tmask[wi] =
        atomic_exchange_explicit(&bs->words[wi], 0u, memory_order_acq_rel);
    ntargets += (uint32_t)__builtin_popcountll(tmask[wi]);
  }
#endif
  if (ntargets == 0u) {
    return batch;
  }
  /* Read after the snapshot, so every serve behind it, and every ship and serve
   * after this round, sends this version or a later one. */
#ifdef ARTS_READ_SOURCE_HOME
  const uint64_t version =
      atomic_load_explicit(&runner->hver, memory_order_acquire);
#else
  uint64_t version = 0u;
  {
    arts_shared_ptr_t h = arts_db_buf_acquire(cache);
    const struct arts_db_buffer_s *b =
        (const struct arts_db_buffer_s *)arts_shared_get(h);
    if (b != NULL) {
      version = atomic_load_explicit(&b->version, memory_order_acquire);
    }
    arts_db_buf_release(&h);
  }
#endif
  round->round_entries = batch;
  /* The round's count, under the caller's own: every ack reaches this
   * descriptor through the round token its INVALIDATE carries, and the one
   * that ends the round drops the count after the finish. */
  arts_db_axis_take(runner);
  /* ARM, before the first INVALIDATE leaves.  From here on nothing of the
   * round's state is read, only locals and the descriptor's fixed GUID and
   * self_cb: the last ack can finish this round, and start the next, before
   * this loop returns. */
  atomic_store_explicit(&round->round_acks, ntargets, memory_order_release);
  for (unsigned int wi = 0; wi < nwords; wi++) {
    for (uint64_t m = tmask[wi]; m != 0u; m &= m - 1u) {
      arts_send_db_inv_invalidate(
          runner, wi * 64u + (unsigned int)__builtin_ctzll(m), version);
    }
  }
  return NULL;
}

#ifdef ARTS_READ_SOURCE_OWNER
/* The continuation of a write half's round record, run by the thread whose
 * unit closed it: a release's count-dropping edge, at whose zero edge a
 * revocation's ship leaves with this rank's list, then the record's pin. */
static bool inv_round_record_done(struct arts_cut_s *cut) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(cut->q.held.pin);
  if (cut->edge) {
    arts_db_grant_release_commit(&db->cache);
  }
  arts_shared_release(&cut->q.held.pin);
  return false;
}
#endif

/* The batch's round is over.  Answer its releases (under HOME acknowledge
 * them and accept a hand-back; under OWNER take each entry's unit, one entry
 * at a time in the batch's order, a unit that closes its record running that
 * record's continuation here, the round still held, before the next), then
 * end the hold — or keep it for what arrived meanwhile and run that. */
static void inv_round_finish(struct arts_db_inv_round_s *round,
                             struct arts_db_s *runner,
                             struct arts_db_inv_entry_s *batch) {
  for (;;) {
#ifdef ARTS_READ_SOURCE_OWNER
    (void)runner;
    while (batch != NULL) {
      struct arts_db_inv_entry_s *e = batch;
      batch = e->next;
      struct arts_cut_s *cut = e->cut;
      arts_free(e);
      if (arts_edt_queue_unit(cut)) {
        arts_edt_queue_continue(cut, inv_round_record_done);
      }
    }
#else
    /* At most one entry in a batch can hand the write right back: only its
     * holder can, and there is exactly one. */
    struct arts_db_inv_entry_s *returning = NULL;
    while (batch != NULL) {
      struct arts_db_inv_entry_s *e = batch;
      batch = e->next;
      if (e->returns_grant != 0u) {
        assert(returning == NULL &&
               "one batch cannot carry two hand-backs of one write right");
        returning = e;
        continue;
      }
      /* A commit lands in the stable buffer, so the ACK refills the
       * releaser's in-place credit. */
      arts_send_db_publish_ack(e->releaser_rank, runner, 0u, e->vnew,
                               /*credit=*/true, e->token);
      arts_free(e);
    }
    if (returning != NULL) {
      /* Accepted only now, after the acks of the round that carried it: that
       * round has retired every stale copy (and stamped the publication
       * axis), so a block handed straight on from here carries no copy this
       * release has already invalidated.  Accepted under the hold, which is
       * safe only because the acceptance never waits on anything the round
       * gates; its acknowledgement leaves with the hand-back's answer, once
       * the home has applied it. */
      struct arts_db_grant_return_reply_s reply = {
          .cut = 0u,
          .token = returning->token,
          .version = returning->vnew,
          .ack = true,
          .credit = true,
      };
      unsigned int returner = returning->releaser_rank;
      arts_free(returning);
      arts_db_grant_return_arrived(runner, returner, &reply);
    }
#endif
    arts_sched_fuzz_point(); /* widen the window for a release to reach the
                                held round */
    /* Same-word pairing with inv_round_submit's push: of the push and this
     * end, the later reads the other -- the end fails and the take below
     * gets the entry, or the push reads 0 and claims the next round. */
    uintptr_t want = INV_ROUND_OPEN;
    if (atomic_compare_exchange_strong_explicit(
            &round->round_queue, &want, (uintptr_t)0, memory_order_release,
            memory_order_relaxed)) {
      return;
    }
    /* The end failed, so entries arrived: only the holder ends or empties
     * the word, and a push only adds.  Take them all and run them. */
    batch = (struct arts_db_inv_entry_s *)(atomic_exchange_explicit(
                                               &round->round_queue,
                                               INV_ROUND_OPEN,
                                               memory_order_acquire) &
                                           ~INV_ROUND_OPEN);
    assert(batch != NULL && "a failed end leaves entries to take");
    batch = inv_round_run(round, runner, batch);
    if (batch == NULL) {
      return; /* armed: its last ack finishes it */
    }
  }
}

/* Every release's entry point (HOME: the publish handler, the commit leg's
 * pairing continuation; OWNER: a write half that did not find itself with
 * nothing to retire): claim an idle round and run it, or queue behind the held
 * one for its holder to take. */
static void inv_round_submit(struct arts_db_inv_round_s *round,
                             struct arts_db_s *runner,
                             struct arts_db_inv_entry_s *e) {
  assert(((uintptr_t)e & INV_ROUND_OPEN) == 0u &&
         "an entry's address leaves bit 0 for the hold");
  uintptr_t h =
      atomic_load_explicit(&round->round_queue, memory_order_relaxed);
  bool claim;
  for (;;) {
    uintptr_t next = inv_round_submit_next(h, (uintptr_t)e, &claim);
    e->next =
        claim ? NULL : (struct arts_db_inv_entry_s *)(h & ~INV_ROUND_OPEN);
    arts_sched_fuzz_point(); /* widen the load<->CAS window */
    /* Same-word pairing with inv_round_finish's end (see there).  A claim
     * acquires the previous holder's end; a push releases its entry. */
    if (claim
            ? atomic_compare_exchange_weak_explicit(&round->round_queue, &h,
                                                    next, memory_order_acquire,
                                                    memory_order_relaxed)
            : atomic_compare_exchange_weak_explicit(&round->round_queue, &h,
                                                    next, memory_order_release,
                                                    memory_order_relaxed)) {
      break;
    }
  }
  if (!claim) {
    ARTS_DB_INV_LIST_STEP(runner->cache.db_guid, ROUND_PUSHED);
    return; /* the holder takes it */
  }
  ARTS_DB_INV_LIST_STEP(runner->cache.db_guid, ROUND_CLAIMED);
  struct arts_db_inv_entry_s *b = inv_round_run(round, runner, e);
  if (b != NULL) {
    inv_round_finish(round, runner, b); /* nothing to retire: finish it here */
  }
}

#ifdef ARTS_READ_SOURCE_OWNER
void arts_db_inv_round_write_half(struct arts_db_cache_s *cache, bool edge) {
  /* The record lies in the calling EDT's queue: at its turn, in the entry
   * the holder runs; at the call, appended.  Its pin and its edge are
   * written, and the round's unit charged, before the submit's CAS exposes
   * the entry; the frame's own unit keeps it open, so the frame touches it
   * until its drop, and no more after a drop that leaves a unit owed.  A
   * round with no copy to retire, run by this frame, has taken the round's
   * unit before the drop, which then reads 1. */
  struct arts_db_s *db = arts_db_of_cache(cache);
  struct arts_cut_s *cut =
      arts_edt_queue_open_frame_cut(cache->db_guid, ARTS_CUT_INV_ROUND);
  assert(db->self_cb != NULL && "a held block's descriptor has its handle");
  cut->q.held.pin = arts_shared_copy(db->self_cb);
  cut->edge = edge;
  struct arts_db_inv_entry_s *e =
      (struct arts_db_inv_entry_s *)arts_malloc(sizeof(*e));
  e->cut = cut;
  arts_cut_charge(cut, 1u); /* the round's, before the submit exposes it */
  inv_round_submit(&cache->round, db, e);
  if (arts_cut_frame_drop(cut)) {
    arts_edt_queue_continue(cut, inv_round_record_done);
  }
}
#endif

/* ===== the home's wire handler bodies (HOME: only its releases publish) == */

#ifdef ARTS_READ_SOURCE_HOME
/* Commit-leg pairing continuation: the dirty bytes are in the home landing;
 * submit the entry to the round.  The pairing holds the home descriptor the
 * publish ran on; the releaser's record holds its EDT's later operations
 * until the round's ACK, which keeps the block's destroy behind it. */
struct inv_pub_landed_ctx_s {
  arts_shared_ptr_t db_h;
  struct arts_db_inv_entry_s *entry;
};

static void inv_pub_landed_cb(void *arg) {
  struct inv_pub_landed_ctx_s *ctx = (struct inv_pub_landed_ctx_s *)arg;
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(ctx->db_h);
  arts_db_grant_leg_landed(db);
  inv_round_submit(&db->round, db, ctx->entry);
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* The teardown found the payload never landed: the entry was never queued,
 * so it and the pin are the context's own; nothing is submitted. */
static void inv_pub_landed_discard(void *arg) {
  struct inv_pub_landed_ctx_s *ctx = (struct inv_pub_landed_ctx_s *)arg;
  arts_free(ctx->entry);
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

void arts_handler_db_publish(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_publish_args_s *a = (struct arts_db_publish_args_s *)args_v;
  assert((a->returns_grant == 0u || a->rdzv_txid != 0u) &&
         "only a payload commit leg carries a hand-back");
  struct arts_db_cache_s *cache = &db->cache;
  if (a->data_size != 0 && a->rdzv_txid == 0) {
    /* Announce leg: advertise the STABLE buffer as the landing (the PUT
     * lands in place; bytes ahead of their round can only mix NEWER data
     * into unordered readers' copies, which the memory model permits — a
     * durable reader copy stays valid until its INVALIDATE regardless) and
     * mint the pairing txid.  Nothing is allocated; the round's install
     * point is a version stamp. */
    if (a->data_size >
        atomic_load_explicit(&cache->db_size, memory_order_relaxed)) {
      ARTS_ERROR("coherence: publish announce of %llu bytes exceeds the "
                 "DB's %llu-byte stable buffer",
                 (unsigned long long)a->data_size,
                 (unsigned long long)atomic_load_explicit(
                     &cache->db_size, memory_order_relaxed));
    }
    struct arts_rdzv_landing_s landing = ARTS_RDZV_NO_LANDING;
    arts_shared_ptr_t mh = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *master =
        (struct arts_db_buffer_s *)arts_shared_get(mh);
    if (master == NULL ||
        !arts_net_rdzv_local(
            master->data,
            atomic_load_explicit(&cache->db_size, memory_order_relaxed),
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
  struct arts_db_inv_entry_s *e =
      (struct arts_db_inv_entry_s *)arts_malloc(sizeof(*e));
  e->vnew = a->version;
  e->releaser_rank = a->releaser;
  e->token = a->token;
  e->returns_grant = a->returns_grant;
  e->landed = false;
  if (a->rdzv_txid != 0) {
    /* Commit leg: the entry may only queue once the one-sided payload has
     * fully landed in place — pair {commit, PUT completion} (either arrival
     * order) and submit from the pairing continuation.  Submitting on the
     * control packet alone would let the round stamp a torn landing as
     * published. */
    e->landed = true;
    struct inv_pub_landed_ctx_s *ctx =
        (struct inv_pub_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db_h = arts_shared_copy(db->self_cb);
    ctx->entry = e;
    arts_net_rdzv_expect(a->rdzv_txid, a->data_size, inv_pub_landed_cb,
                         inv_pub_landed_discard, ctx);
    return;
  }
  inv_round_submit(&db->round, db, e);
}
#endif /* ARTS_READ_SOURCE_HOME */

/* ===== Answers on tokens: DELIVER, INVALIDATE_ACK ======================= */

/* The slot gives up a buffer older than `version`, the one a round retired
 * copies for; whoever still uses it has its own ref.  The caller's step on the
 * reader word left no valid copy here and followed the round's snapshot, so
 * every buffer that comes to this rank after that step is at `version` or a
 * later one: what is older is the dead copy, every install replaces it rather
 * than keeps it, and no request that names its version is answered without
 * bytes.  One at `version` has the round's own bytes, which a grant may find
 * good enough to send none, and stays.  payload_pending stays 0: a rank whose
 * copy was retired makes no image. */
static void inv_copy_retire(struct arts_db_cache_s *cache, uint64_t version) {
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  const struct arts_db_buffer_s *b =
      (const struct arts_db_buffer_s *)arts_shared_get(h);
  if (b != NULL &&
      atomic_load_explicit(&b->version, memory_order_acquire) < version) {
    arts_sched_fuzz_point(); /* widen the look<->exchange window */
    (void)arts_shared_slot_compare_exchange(&cache->buffer, h, NULL);
  }
  arts_db_buf_release(&h);
}

bool arts_db_inv_read_here(struct arts_db_cache_s *cache,
                           struct arts_edt_s *edt, unsigned int slot) {
  arts_sched_fuzz_point(); /* widen the decision<->load window */
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  if (h == NULL &&
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) != 0u) {
    return false;
  }
  uint8_t census = arts_db_census_serving(false);
  arts_db_resolve_slot(edt, slot, h);
  arts_db_census_served(census);
  return true;
}

/* Publish + whole-chain grab: install the landed payload (home-issued
 * install-lane version; a stale install retreats and ends its landing), then
 * ONE word CAS takes {REQ->VALID, chain head -> 0} together; on a fetch a
 * cover served, the chain is whoever parked since, often nobody.  At a rank
 * that holds the write right the reply's version is never above the buffer
 * its writers use, so that buffer stays and the chain reads it.  The
 * kill-marked variant serves its cohort once, then executes the reserved
 * purge and the owed ack — the ack LAST, so the round that killed this fetch
 * cannot finish (and nothing newer can complete) until the doomed serve is
 * done.  A reader that joins a fetch a cover left out past its rank's own
 * tenure is therefore served nothing older than a release it is ordered
 * after: the rank keeps its buffer, at its own last release's version or
 * newer, over which a reply stamped no later installs nothing (a block with
 * no bytes has no buffer, and nothing to be older), and another rank's
 * release completes only behind that ack.  A CAS whose pre-image
 * carries owed found the descriptor retired: the fetch closes and the
 * destroy's answer goes, nothing is served, and a landing installed before
 * it is one nothing reads. The install comes before the CAS because the CAS
 * publishes VALID, which a covering reader then reads with no message. The
 * chain is served from one ref on the slot's buffer, taken before that CAS,
 * since a round may retire the copy and empty the slot right behind it. It is
 * there for a sized block: while the fetch is out an INVALIDATE only marks it,
 * and a retire still running behind an earlier ack takes a buffer older than
 * its round, while what this fetch installed or found is at that version or
 * later. It is no older than any release a reader of the chain is ordered
 * after, one that parks between the load and the CAS included: a release newer
 * than these bytes runs a round that names this rank, finds the fetch out and
 * waits for the ack this close owes. A write right that arrives meanwhile so
 * has the same version, its install keeps this buffer, and this rank's writers
 * write into it. Runs under the fetch's count, which the CAS closes and the
 * commit drops at its end. */
static void inv_deliver_commit(struct arts_db_s *db, uint64_t version,
                               struct arts_db_buffer_s *landing,
                               uint64_t data_size) {
  struct arts_db_cache_s *cache = &db->cache;
  if (landing != NULL) {
    (void)arts_db_buf_install_landed(cache, version, landing, data_size);
  }
  uint32_t act;
  uint64_t cur, next;
  arts_shared_ptr_t held = NULL;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (held == NULL && INV_CACHE_HEAD_RO(cur) != 0u) {
      held = arts_db_buf_acquire(cache);
      arts_sched_fuzz_point(); /* widen the load<->close window */
    }
    next = inv_cache_compute_next(cur, INV_CACHE_OP_DELIVER, 0u, &act);
    if (act == INV_CACHE_ACT_LATE) {
      ARTS_ERROR("inv: guid %lu got a read reply it has no fetch out for "
                 "(word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == INV_CACHE_ACT_RETIRED) {
    arts_db_buf_release(&held);
    INV_NOTICE_OWED_COUNT(-1);
    arts_send_db_notice_owed(db, db->notice_home_token);
    arts_db_axis_drop(db, 1u);
    return;
  }
  assert((INV_CACHE_HEAD_RO(cur) == 0u || held != NULL ||
          atomic_load_explicit(&cache->db_size, memory_order_relaxed) == 0u) &&
         "a fetch that is out keeps its rank's buffer");
  arts_sched_fuzz_point(); /* widen the close<->serve window */
  arts_db_reader_serve_chain_from(&cache->reader_pool, INV_CACHE_HEAD_RO(cur),
                                  held);
  arts_db_buf_release(&held);
  if (act == INV_CACHE_ACT_PUBLISH_KILL) {
    uint32_t pact;
    do {
      cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      /* The owed ack keeps the round armed, so nothing can retire the
       * transient valid copy before this purge. */
      if (INV_CACHE_RO(cur) != INV_RO_VALID) {
        ARTS_ERROR("inv: reserved purge found ro=%u (drifted)",
                   INV_CACHE_RO(cur));
      }
      next = inv_cache_compute_next(cur, INV_CACHE_OP_KILL_PURGE, 0u, &pact);
    } while (!atomic_compare_exchange_weak_explicit(
        &cache->cache_state, &cur, next, memory_order_acq_rel,
        memory_order_acquire));
    /* Read before the ack, which lets the next round begin and mark the next
     * fetch. */
    const uint64_t round_version = cache->owed_ack_version;
    arts_send_db_inv_invalidate_ack(cache->owed_ack_rank, cache->db_guid,
                                    cache->owed_ack_token); /* owed ack, LAST */
    inv_copy_retire(cache, round_version);
  }
  arts_db_axis_drop(db, 1u);
}

/* A one-sided deliver's pairing; it borrows the fetch's count. */
struct inv_landed_ctx_s {
  struct arts_db_s *db; /* the token's descriptor */
  struct arts_db_buffer_s *landing;
  uint64_t version;
  uint64_t data_size;
};

static void inv_deliver_on(struct arts_db_s *db,
                           const struct arts_msg_inv_deliver_packet_s *p);

static void inv_landed_cb(void *arg) {
  struct inv_landed_ctx_s *ctx = (struct inv_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->db;
  uint64_t version = ctx->version;
  struct arts_db_buffer_s *landing = ctx->landing;
  uint64_t data_size = ctx->data_size;
  arts_free(ctx);
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  inv_deliver_commit(db, version, landing, data_size);
  arts_db_census_served(census);
}

/* The teardown found the payload never landed: end the landing, the
 * context's one possession, and commit nothing. */
static void inv_landed_discard(void *arg) {
  struct inv_landed_ctx_s *ctx = (struct inv_landed_ctx_s *)arg;
  arts_db_buf_landing_return(ctx->landing);
  arts_free(ctx);
}

/* INV_DELIVER, an answer: the body runs on the requester's descriptor the
 * token names, whose retire, if any, the commit's CAS decides. */
void arts_handler_db_inv_deliver(void *payload, size_t size) {
  (void)size;
  struct arts_msg_inv_deliver_packet_s *p =
      (struct arts_msg_inv_deliver_packet_s *)payload;
  inv_deliver_on(arts_db_from_token(p->token, p->db_guid), p);
}

/* The DELIVER's body on the requester's descriptor, under the fetch's count,
 * which the commit drops (after a one-sided payload's pairing when one is in
 * flight). */
static void inv_deliver_on(struct arts_db_s *db,
                           const struct arts_msg_inv_deliver_packet_s *p) {
  /* Hinted first touch: the size may still be unlearned here. */
  arts_db_cache_learn_size(&db->cache, p->data_size);
  if (p->rdzv_txid != 0) {
    struct inv_landed_ctx_s *ctx =
        (struct inv_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db = db;
    ctx->landing = (struct arts_db_buffer_s *)(uintptr_t)p->rdzv_cookie;
    ctx->version = p->version;
    ctx->data_size = p->data_size;
    arts_net_rdzv_expect(p->rdzv_txid, p->data_size, inv_landed_cb,
                         inv_landed_discard, ctx);
    return;
  }
  /* Data-less reply.  The commit below turns this rank's copy VALID and
   * durable, so every later read is answered from it with no message at all —
   * which makes storage here mandatory, not optional: a sized block whose
   * cache holds no buffer would answer those reads with a NULL pointer
   * forever.  The advertised landing is that storage; adopt it when the cache
   * has none and return it to the pool when the cache already has one. */
  if (p->rdzv_cookie != 0) {
    /* Stamped at version 1 when the server held nothing: a live image may
     * never carry the version that means "holds nothing", or the first
     * release of real bytes would mint the same stamp and its install would
     * retreat as stale against the invented first image. */
    (void)arts_db_buf_adopt_landing(
        &db->cache, p->version ? p->version : 1u,
        (struct arts_db_buffer_s *)(uintptr_t)p->rdzv_cookie,
        atomic_load_explicit(&db->cache.db_size, memory_order_relaxed));
  } else if (atomic_load_explicit(&db->cache.db_size, memory_order_relaxed) !=
             0) {
    arts_shared_ptr_t have_h = arts_db_buf_acquire(&db->cache);
    bool have = (arts_shared_get(have_h) != NULL);
    if (have) {
      arts_db_buf_release(&have_h);
    } else {
      ARTS_ERROR("inv: data-less deliver for a sized block with neither a "
                 "landing nor a buffer to make valid");
    }
  }
  uint8_t census = arts_db_census_serving_from(p->header.rank);
  inv_deliver_commit(db, p->version, NULL, 0u);
  arts_db_census_served(census);
}

/* GONE, an answer: the fetch's request or a hop of it found no block.  The
 * landing the request advertised is ended first, on every path: no answer of
 * the request moved bytes into it.  Then one CAS closes the fetch and
 * decides; readers parked on it end the run naming the block, and an answer
 * the destroy owes goes.  A kill-marked fetch never meets GONE inside the
 * destroy contract: the round that marked it waits for the ack its DELIVER
 * owes, and a legal destroy follows that round.  Runs under the fetch's
 * count, which it drops at its end. */
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  arts_db_rdzv_discard_landing(0u, 0u, p->cookie);
  uint64_t post;
  uint32_t act;
  uint64_t pre = inv_req_step(&db->cache, INV_CACHE_OP_GONE, &post, &act);
  if (act == INV_CACHE_ACT_LATE) {
    ARTS_ERROR("inv: guid %lu got GONE with no fetch out (word=%llx)",
               (unsigned long)p->db_guid, (unsigned long long)pre);
  }
  if (INV_CACHE_HEAD_RO(pre) != 0u) {
    arts_db_gone_parked(p->db_guid);
  }
  if (act == INV_CACHE_ACT_RETIRED) {
    INV_NOTICE_OWED_COUNT(-1);
    arts_send_db_notice_owed(db, db->notice_home_token);
  }
  arts_db_axis_drop(db, 1u);
}

#ifdef ARTS_DEBUG_INJECTION
void (*arts_db_inv_invalidate_hook)(arts_guid_t db) = NULL;
#endif

/* Every ack of an INVALIDATE goes to round_rank, the rank that sent it (the
 * one that runs the round: the block's home under HOME, the write grant's
 * holder under OWNER), with the round's token: at once, or, when the
 * INVALIDATE kill-marks a fetch, by that fetch's DELIVER through
 * owed_ack_rank. */
void arts_handler_db_inv_invalidate(struct arts_db_s *db,
                                    unsigned int round_rank,
                                    uint64_t round_token, uint64_t version) {
  struct arts_db_cache_s *cache = &db->cache;
#ifdef ARTS_DEBUG_INJECTION
  if (arts_db_inv_invalidate_hook != NULL) {
    arts_db_inv_invalidate_hook(cache->db_guid);
  }
#endif
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    /* An invalidate can never hit the grant holder: a round never targets
     * the rank that holds the grant (under HOME the snapshot keeps the
     * releasers out, under OWNER that rank runs the round and its bit is not
     * in its own list), and rounds serialize.  Tested against the whole
     * word, so a hold still carrying ARTS_GRANT_UNCONFIRMED (negative, not
     * zero) counts as a holder here too. */
    if (atomic_load_explicit(&cache->writer_count, memory_order_acquire) !=
        0u) {
      ARTS_ERROR("inv: invalidate hit the grant holder");
    }
    next = inv_cache_compute_next(cur, INV_CACHE_OP_INVALIDATE, 0u, &act);
    if (act == INV_CACHE_ACT_KILL_MARKED) {
      /* Published by the CAS that commits the mark. */
      cache->owed_ack_token = round_token;
      cache->owed_ack_rank = round_rank;
      cache->owed_ack_version = version;
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == INV_CACHE_ACT_PURGE_ACK || act == INV_CACHE_ACT_NOOP_ACK) {
    arts_send_db_inv_invalidate_ack(round_rank, cache->db_guid, round_token);
    /* A valid copy, or, with the word idle, a former holder's, which came with
     * the right alone. */
    inv_copy_retire(cache, version);
  }
  /* PURGE_ACK answers at once, also while a reply's committer still serves the
   * chain its step to VALID took: that chain closed before this answer, so no
   * reader in it is ordered after the round's release.
   * KILL_MARKED: the ack is owed — the doomed DELIVER fires it after its
   * serve-once, keeping every pre-ack serve legally racy. */
}

/* An answer to a round: the round token names the descriptor that armed it,
 * and the round's count keeps it.  The decrement is the round's counting
 * step, taken whether or not that descriptor was retired since; the one that
 * ends the round finishes it on a live descriptor, and on a retired one
 * finishes nothing (a teardown resumes no releaser; the batch goes with the
 * descriptor), then drops the round's count, the frame's last access. */
void arts_handler_db_inv_invalidate_ack(
    const struct arts_msg_inv_invalidate_ack_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->round_token, p->db_guid);
#ifdef ARTS_READ_SOURCE_OWNER
  struct arts_db_inv_round_s *round = &db->cache.round;
#else
  struct arts_db_inv_round_s *round = &db->round;
#endif
  INCREMENT_NUM_INVALIDATE_ACK_BY(1);
  uint32_t prev =
      atomic_fetch_sub_explicit(&round->round_acks, 1u, memory_order_acq_rel);
  if (prev == 0u) {
    /* Every ack answers an INVALIDATE of the armed round, which stays armed
     * until its last ack: an ack that finds none outstanding breaks the
     * protocol. */
    ARTS_ERROR("inv: invalidate ack for DB[Guid:%lu] with no outstanding ack",
               (unsigned long)p->db_guid);
  }
  if (prev != 1u) {
    return;
  }
  if (!arts_db_token_retired(db, p->db_guid)) {
    struct arts_db_inv_entry_s *batch = round->round_entries;
    round->round_entries = NULL;
    inv_round_finish(round, db, batch);
  }
  arts_db_axis_drop(db, 1u);
}

/* ===== senders ========================================================== */
/* Control-only senders are plain packet fills; the payload-carrying trio
 * (deliver/publish) lands with the data-plane implementation. */

/* One message per copy in the round's snapshot: the multicast whose width is
 * what the round costs.  db is the descriptor of the rank that runs the
 * round, which the caller holds; it is the round's token.  The snapshot
 * never names that rank (under HOME the home is exempt, under OWNER the
 * holder's bit is not in its own list), so the sharer is another rank. */
void arts_send_db_inv_invalidate(struct arts_db_s *db, unsigned int sharer_rank,
                                 uint64_t version) {
  arts_guid_t db_guid = db->cache.db_guid;
  uint64_t round_token = arts_db_token(db);
  assert(sharer_rank != arts_global_rank_id &&
         "a round never targets the rank that runs it");
  struct arts_msg_inv_invalidate_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_INVALIDATE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.round_token = round_token;
  p.version = version;
  arts_transport_send_async((int)sharer_rank, (char *)&p, sizeof(p));
}

void arts_send_db_inv_invalidate_ack(unsigned int round_rank,
                                     arts_guid_t db_guid,
                                     uint64_t round_token) {
  struct arts_msg_inv_invalidate_ack_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_INVALIDATE_ACK);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.round_token = round_token;
  /* The INVALIDATE this answers came from another rank. */
  assert(round_rank != arts_global_rank_id &&
         "an INVALIDATE's ack goes to another rank");
  arts_transport_send_async((int)round_rank, (char *)&p, sizeof(p));
}

void arts_send_db_inv_request(struct arts_db_cache_s *cache,
                              arts_db_access_mode_t mode) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  struct arts_rdzv_landing_s rdzv = ARTS_RDZV_NO_LANDING;
  /* A FRESH landing per fetch: reception isolation when a read reply and an
   * ownership transfer are in flight together (each PUT lands in its own
   * buffer, installed or returned at commit).  Sized by the exact size when
   * known, else the GUID's szhint bound; txid==0 only where no payload moves
   * (a zero-size block, a one-rank run).
   *
   * Being the home rank does NOT excuse a requester from advertising one.
   * Only a home under OWNER asks (under HOME the home serves its own readers
   * from its canonical buffer), and it holds no bytes at all, so its own reads
   * are served by the holder, which is another rank except in an
   * ownership-transfer window, and need somewhere to land.  Skipping the
   * allocation there silently produced a data-less reply, leaving the reader
   * on whatever stale copy it already had. */
  uint64_t fetch_size = arts_db_first_fetch_size(cache);
  if (fetch_size != 0 && arts_global_rank_count > 1) {
    arts_db_buf_held(arts_db_buf_landing_alloc(fetch_size, &rdzv),
                     cache->db_guid);
  }
  uint64_t token = arts_db_token(arts_db_of_cache(cache));
  if (home_rank == arts_global_rank_id) {
    /* Self-send: the requester's cache is the home's descriptor, on which the
     * request body runs, or which GONE answers once it is no longer live.
     * Either can answer the fetch inline, dropping its count; the body runs
     * on under a count of its own. */
    struct arts_db_inv_request_args_s args = {
        .requester = arts_global_rank_id,
        .db_guid = db_guid,
        .mode = mode,
        .rdzv = rdzv,
        .token = token,
    };
    arts_db_read_on_self(arts_db_of_cache(cache), "MSG_DB_INV_REQUEST",
                         arts_handler_db_inv_request, &args, token,
                         rdzv.cookie);
    return;
  }
  struct arts_msg_inv_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_REQUEST);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.mode = (uint16_t)mode;
  p.flags = 0u;
  p.requester = arts_global_rank_id;
  p.rdzv.addr = rdzv.addr;
  p.rdzv.key = rdzv.key;
  p.rdzv.txid = rdzv.txid;
  p.rdzv.cookie = rdzv.cookie;
  p.token = token;
  if (mode != DB_MODE_RO ||
      !arts_net_send_held_read((int)home_rank, (char *)&p, sizeof(p))) {
    arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  }
}

bool arts_send_db_inv_deliver(unsigned int requester_rank, struct arts_db_s *db,
                              const struct arts_rdzv_landing_s *rdzv,
                              uint64_t token) {
  struct arts_db_cache_s *cache = &db->cache;
  struct arts_msg_inv_deliver_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_DELIVER);
  p.header.rank = arts_global_rank_id;
  p.db_guid = cache->db_guid;
  p.token = token;
  /* Always the DB's size (descriptor state): a first touch sized its landing
   * from the name's bound, so even a data-less reply must teach the exact
   * size.  Payload presence is signaled by rdzv_txid alone. */
  p.data_size = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  p.rdzv_txid = 0;
  p.rdzv_cookie = (rdzv != NULL) ? rdzv->cookie : 0;
  /* Serve from the CURRENT install; the ref pins the bytes across the PUT
   * (released by the fabric's local completion).  The stamp is the served
   * buffer's own version — it exists only to arbitrate the two asynchronous
   * install lanes at the requester, never to decide validity. */
  arts_shared_ptr_t src_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *src =
      (struct arts_db_buffer_s *)arts_shared_get(src_h);
  if (src == NULL && p.data_size != 0u &&
      requester_rank != arts_global_rank_id) {
    return false; /* an answer without bytes would make a valid copy of none */
  }
#ifdef ARTS_READ_SOURCE_HOME
  /* Stamp on the home's publication axis, never the buffer's own lane — see
   * hver.  The stamp exists only to arbitrate the receiver's two asynchronous
   * install lanes; nothing compares it to decide whether a copy is valid. */
  p.version = atomic_load_explicit(&arts_db_of_cache(cache)->hver,
                                   memory_order_acquire);
#else
  /* Owner-canonical: the served buffer's own version IS the axis, because
   * ownership migration carries it from owner to owner as one chain. */
  p.version = (src != NULL)
                  ? atomic_load_explicit(&src->version, memory_order_acquire)
                  : 0u;
#endif
  if (requester_rank == arts_global_rank_id) {
    /* Self-serve: the requester's cache IS this cache, so no payload moves and
     * the reply is dispatched inline.  Reachable whenever the server and the
     * reader are the same rank (a home that also holds the grant, or under
     * OWNER the holder the home names for a read request of that holder's
     * own).  With a buffer present the bytes are already where
     * they need to be and the landing goes back to the pool; with none, the
     * reply is about to mark this rank's copy VALID for a sized block, so the
     * landing becomes that copy's storage instead. */
    bool have_bytes = (src != NULL);
    if (have_bytes) {
      arts_db_buf_release(&src_h);
    }
    if (rdzv != NULL && rdzv->cookie != 0) {
      struct arts_db_buffer_s *landing =
          (struct arts_db_buffer_s *)(uintptr_t)rdzv->cookie;
      if (have_bytes) {
        arts_db_buf_landing_return(landing);
      } else {
        /* Version 1, never 0 — see the wire-side adopt above. */
        (void)arts_db_buf_adopt_landing(
            cache, p.version ? p.version : 1u, landing,
            atomic_load_explicit(&cache->db_size, memory_order_relaxed));
      }
      p.rdzv_cookie = 0;
    }
    /* The answer, as on the wire, on the descriptor the token names, whose
     * retire, if any, the commit's CAS decides; the landing is already
     * settled. */
    inv_deliver_on(arts_db_from_token(token, p.db_guid), &p);
    return true;
  }
  if (src == NULL || rdzv == NULL || rdzv->txid == 0) {
    if (src != NULL) {
      arts_db_buf_release(&src_h);
    }
    arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
    return true;
  }
  p.data_size = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  p.rdzv_txid = rdzv->txid;
  arts_net_put_payload(
      (int)requester_rank, rdzv->addr, rdzv->key, rdzv->txid, src->data,
      atomic_load_explicit(&cache->db_size, memory_order_relaxed),
      arts_db_buf_ref_release_cb, (void *)src_h);
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
  return true;
}

#ifdef ARTS_READ_SOURCE_HOME
/* A rank whose tenure of the write right ended keeps the bytes it wrote, so
 * from then on it is a sharer: the next owner's first release must
 * invalidate it like any other.  The home rank is exempt — its buffer IS the
 * canonical copy, kept current by every release's publish, so it is never
 * stale and never a target. */
void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int rank) {
  if (rank == arts_global_rank_id) {
    return;
  }
  (void)arts_rank_bitset_set(&db->roster, rank);
}
#endif

/* A create's hold is this arm's ordinary write hold, taken when the block was
 * made; the bytes under it are the cache's own, so the release needs no
 * pointer to them.  The release and the publish of that hold are the same
 * under both read sources, so they sit here rather than in the read-source
 * TU that defines arts_db_release_rw and arts_db_publish_rw. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  arts_db_release_rw(cache, NULL);
}

void arts_db_publish_created(struct arts_db_cache_s *cache) {
  arts_db_publish_rw(cache, NULL);
}

/* arts_handler_db_publish_ack — shared flight-completion body, defined once in
 * coherence/coherence.c for every publishing arm. */
