/* SPDX-License-Identifier: Apache-2.0
 *
 * INV protocol (write-invalidate) type layouts.  Both read sources share
 * them; the build selects exactly one.
 *
 * A rank's cache carries two planes that share no word.  The reader plane is
 * one 64-bit word (cache_state, INV_CACHE_*): durable read copies, at most
 * one fetch in flight, and the chain of acquires parked on it; the word also
 * holds the axis of this rank's write request, which the grant plane drives.
 * The writer plane is the migrating write grant every grant-bearing arm
 * shares (writer_count and the grant fields below; coherence/grant.c).
 *
 * The invalidation round is what makes this arm INV: its three words (struct
 * arts_db_inv_round_s) — one word (round_queue) that is both the hold
 * admitting one round at a time and the queue of releases awaiting the next
 * round, the armed round's outstanding acks (round_acks) and the armed
 * round's batch (round_entries) — and the list of copies a round retires.  A
 * release completes only once the round that covers it has an ack from
 * every copy it retired: the call returns, and its EDT's later synchronizing
 * operations and its later operations on the block wait behind its record
 * in the EDT's queue until then.  Under OWNER one that finds no copy left to
 * retire, with nothing of its EDT open, completes at its call: no round, no
 * record.
 *
 * The read source decides where the canonical bytes live, and with them
 * where the round runs.  Under HOME a release's publish carries its payload
 * into the home's stable buffer, the home serves reads from it, stamped with
 * the home's publication axis, and the home runs the round over its copy
 * roster.  Under OWNER the bytes stay with the grant's holder, the home
 * redirects reads to the holder, which records each reader it serves in its
 * own cache (served), and the holder's releases run the round on its own
 * cache over that list, with nothing sent to the home; the list travels with
 * the grant.
 *
 * Invariants of the reader word (the arbiters keep them):
 *   - a fetch is open (inflight) exactly while ro is REQ or REQ_KILL, so at
 *     most one read reply is in flight per rank;
 *   - a chain is parked only while a fetch is open: the reader that opens a
 *     fetch parks in the same CAS, and the chain is taken by the fetch's
 *     reply or by the cover of a write permission installed on this rank
 *     (arts_db_grant_cover), which leaves the fetch open with nobody parked
 *     on it until that reply or GONE closes it; so a VALID copy has an empty
 *     chain and a covering acquire is a pure load;
 *   - a second INVALIDATE on a kill-marked fetch is unreachable: the ack it
 *     owes keeps the round that marked it open, and rounds serialize.
 */
#ifndef ARTS_COHERENCE_INV_TYPES_H
#define ARTS_COHERENCE_INV_TYPES_H

#include "arts/coherence/types_common.h"
#ifndef ARTS_VALIDITY_INV
#error "inv/types.h is the INV layout; this translation unit's cell is another"
#endif
#include "arts/coherence/census.h" /* ARTS_DB_CENSUS */
#include "arts/rank_bitset.h"
#include "arts/utils/stdatomic_compat.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── cache word: the READER plane and the write request's axis ──────────
 * Identical under both read sources — what differs between HOME and OWNER is
 * where a fetch is SERVED FROM, never what the requester's word does.
 *
 *   [ ro:2 (63..62) | inflight:1 (61) | rw:2 (60..59) | owed:1 (58) |
 *     spare:29 (57..29) | head_ro:29 (28..0) ]
 *
 *   ro       ∈ {IDLE, REQ, REQ_KILL, VALID}.  VALID survives reader release:
 *              a reader holding it is a pure load — no message, no CAS, no
 *              version compare.  A copy dies exactly one way: an INVALIDATE
 *              arrived.
 *   inflight = a read reply is on the wire to this rank.  Set by the CAS that
 *              issues a fetch, cleared by the CAS the reply lands in; no new
 *              fetch may open while it is set, so at most one reply is ever in
 *              flight per rank and a landing reply always belongs to the unique
 *              open fetch.
 *   rw       = the write request's axis: IDLE, OPEN (claimed, not yet
 *              committed) or SENT.  Only the thread whose claim moved it to
 *              OPEN commits or gives back that OPEN; only the grant closes a
 *              SENT.  The two axes are independent: a reader opens or joins a
 *              fetch whatever rw holds, and the grant's clear of rw serves
 *              the parked writers alone (the cover, where the read source
 *              has one, is a step of its own on the chain).
 *   owed     = the answer to the block's destroy notice waits for the open
 *              fetch: set only while inflight is set, by the CAS that defers
 *              the answer (the notice's, or the home rank's own destroy
 *              frame), after the descriptor's retire; the closing CAS that
 *              finds it clears it with the fetch and sends the answer.
 *   head_ro  = head of the parked-reader chain, an index into the cache's
 *              reader pool (0 = empty), as wide as the pool's index space.
 *              The head lives IN the word so parking IS the acquire's own
 *              decision CAS (a parked node can never miss the fetch it
 *              joined) and the publishing CAS, or a cover's, grabs the whole
 *              chain in the same atom (its committer owns exactly the cohort
 *              it took and serves it as the continuation of its own
 *              transition, however late that runs).
 *
 * The WRITER plane is not here.  Write ownership is the migrating grant
 * (coherence/grant.c): this rank's writers and its possession of the grant
 * live in writer_count, RW waiters park on the cache's pending_rw Treiber
 * stack, and the home's rw_holder and grant queue say where the grant is and
 * who asked for it next.  The write plane lives in writer_count and the grant
 * plane, never in this word: rw says only whether this rank's write request
 * is out, and the word carries no writer count and no ownership bit.
 *
 * The install-lane arbitration stamp is not in this word either: it is the
 * buffer's own version field.  Two asynchronous installs can target one rank's
 * buffer slot (a read reply and an ownership transfer), neither can put the
 * pointer swap inside its own decision CAS, so the swap is stamp-conditional
 * (larger wins, a stale one retreats and ends its buffer) and always ordered
 * BEFORE the publishing CAS.  Nothing reads it to decide whether a copy is
 * still valid — only the arrival of an INVALIDATE decides that.
 */
#define INV_CACHE_HEAD_BITS ARTS_DB_READER_IDX_BITS
#define INV_CACHE_ST_BITS 2
#define INV_CACHE_FLAG_BITS 1

#define INV_CACHE_HEAD_RO_SHIFT 0
#define INV_CACHE_INFLIGHT_SHIFT 61
#define INV_CACHE_RO_SHIFT (INV_CACHE_INFLIGHT_SHIFT + INV_CACHE_FLAG_BITS)

#define INV_CACHE_HEAD_MASK ((uint64_t)((1ULL << INV_CACHE_HEAD_BITS) - 1))
#define INV_CACHE_ST_MASK ((uint64_t)0x3ULL)
#define INV_CACHE_FLAG_MASK ((uint64_t)0x1ULL)

/* ro values */
#define INV_RO_IDLE 0u
#define INV_RO_REQ 1u
#define INV_RO_REQ_KILL 2u /* in-flight fetch marked by an INVALIDATE */
#define INV_RO_VALID 3u

#define INV_CACHE_RO(s)                                                        \
  ((uint32_t)(((s) >> INV_CACHE_RO_SHIFT) & INV_CACHE_ST_MASK))
#define INV_CACHE_INFLIGHT(s)                                                  \
  ((uint32_t)(((s) >> INV_CACHE_INFLIGHT_SHIFT) & INV_CACHE_FLAG_MASK))
#define INV_CACHE_HEAD_RO(s)                                                   \
  ((uint32_t)(((s) >> INV_CACHE_HEAD_RO_SHIFT) & INV_CACHE_HEAD_MASK))
#define INV_CACHE_RW_SHIFT 59
#define INV_CACHE_RW(s) ((uint32_t)(((s) >> INV_CACHE_RW_SHIFT) & 0x3ULL))
#define INV_CACHE_RW_AT(rw) ((uint64_t)(rw) << INV_CACHE_RW_SHIFT)
#define INV_CACHE_RW_FIELD INV_CACHE_RW_AT(0x3u)
#define INV_CACHE_WITH_REQ(s, rw)                                              \
  (((s) & ~INV_CACHE_RW_FIELD) |                                               \
   (((uint64_t)(rw) & 0x3ULL) << INV_CACHE_RW_SHIFT))
#define INV_RW_IDLE 0u
#define INV_RW_OPEN 1u
#define INV_RW_SENT 2u
#define INV_CACHE_OWED_SHIFT 58
#define INV_CACHE_OWED_BIT ((uint64_t)1ULL << INV_CACHE_OWED_SHIFT)
#define INV_CACHE_OWED(s) ((uint32_t)(((s) >> INV_CACHE_OWED_SHIFT) & 0x1ULL))
#define INV_CACHE_MAKE(ro, inflight, hro)                                      \
  ((((uint64_t)(ro) & INV_CACHE_ST_MASK) << INV_CACHE_RO_SHIFT) |              \
   (((uint64_t)(inflight) & INV_CACHE_FLAG_MASK) << INV_CACHE_INFLIGHT_SHIFT) |\
   (((uint64_t)(hro) & INV_CACHE_HEAD_MASK) << INV_CACHE_HEAD_RO_SHIFT))
/* The fields in place, for the arbiter's transitions of the word. */
#define INV_CACHE_RO_AT(ro) ((uint64_t)(ro) << INV_CACHE_RO_SHIFT)
#define INV_CACHE_RO_FIELD INV_CACHE_RO_AT(INV_CACHE_ST_MASK)
#define INV_CACHE_INFLIGHT_BIT (INV_CACHE_FLAG_MASK << INV_CACHE_INFLIGHT_SHIFT)
#define INV_CACHE_HEAD_FIELD (INV_CACHE_HEAD_MASK << INV_CACHE_HEAD_RO_SHIFT)

/* ── round word: the invalidation round's hold and its queue ─────────────
 * Identical under both read sources.
 *
 *   round_queue = [ entries awaiting the next round | OPEN (bit 0) ]
 *
 * An entry is arts_malloc'd, so bit 0 of its address is free to carry the
 * hold: 0 = no round, OPEN = a round is held with nothing waiting, and
 * entries imply OPEN.  Who holds the write grant, who is queued for it, and
 * whether a transfer is in flight are NOT here: they are the grant plane's
 * pending_rw / grant_baton (and rw_holder where the home revokes), shared
 * with every other migrating-grant arm.
 */
#define INV_ROUND_OPEN ((uintptr_t)1)
/* List words of the whole rank space: a round keeps one target mask per word
 * on its stack. */
#define INV_ROUND_MAX_WORDS ((unsigned int)((ARTS_RANK_LIMIT + 63u) / 64u))

static_assert(INV_CACHE_RO_SHIFT + INV_CACHE_ST_BITS == 64,
              "cache word must pack to exactly 64 bits");
static_assert(INV_RO_VALID <= INV_CACHE_ST_MASK,
              "reader state encodings must fit the 2-bit field");
static_assert(INV_CACHE_RW_SHIFT + INV_CACHE_ST_BITS ==
                  INV_CACHE_INFLIGHT_SHIFT,
              "the write axis sits right below inflight");
static_assert(INV_CACHE_HEAD_RO_SHIFT + INV_CACHE_HEAD_BITS <=
                  INV_CACHE_RW_SHIFT,
              "the chain head stays below the write axis");
static_assert(INV_CACHE_OWED_SHIFT + 1 == INV_CACHE_RW_SHIFT &&
                  INV_CACHE_HEAD_RO_SHIFT + INV_CACHE_HEAD_BITS <=
                      INV_CACHE_OWED_SHIFT,
              "owed is the highest spare bit, right below the write axis");
/* The spare bits between the chain head and owed. */
#define INV_CACHE_SPARE_                                                       \
  (((1ULL << INV_CACHE_OWED_SHIFT) - 1ULL) &                                   \
   ~((1ULL << (INV_CACHE_HEAD_RO_SHIFT + INV_CACHE_HEAD_BITS)) - 1ULL))
#define INV_CACHE_PIN_                                                         \
  INV_CACHE_WITH_REQ(INV_CACHE_MAKE(INV_RO_REQ_KILL, 1u, 0x15A5A5A5u),         \
                     INV_RW_SENT)
static_assert(INV_CACHE_RO(INV_CACHE_PIN_) == INV_RO_REQ_KILL &&
                  INV_CACHE_INFLIGHT(INV_CACHE_PIN_) == 1u &&
                  INV_CACHE_RW(INV_CACHE_PIN_) == INV_RW_SENT &&
                  INV_CACHE_HEAD_RO(INV_CACHE_PIN_) == 0x15A5A5A5u &&
                  INV_CACHE_OWED(INV_CACHE_PIN_) == 0u &&
                  (INV_CACHE_PIN_ & INV_CACHE_SPARE_) == 0u,
              "cache word field round-trip");
#undef INV_CACHE_PIN_
#undef INV_CACHE_SPARE_
static_assert(INV_ROUND_OPEN == 1u, "the hold is bit 0 of round_queue");

struct arts_cut_s;

/* ── round entry ─────────────────────────────────────────────────────────── */
/* One per write half awaiting its invalidation round on the rank that runs
 * it.  A batch is every entry a round's holder took at once; it is
 * order-insensitive (at most one entry carries data).  Every field is written
 * by the producer before the round_queue CAS that publishes the entry (or
 * before the claim, when the producer runs the entry itself) and read by the
 * holder that took it: plain.
 */
struct arts_db_inv_entry_s {
  /* The next entry of the batch: written by the producer before the
   * round_queue CAS that publishes the entry, read by the holder after the
   * RMW that took it. */
  struct arts_db_inv_entry_s *next;
#ifdef ARTS_READ_SOURCE_OWNER
  /* The write half's record in its EDT's queue, charged with this entry's
   * unit before the CAS that publishes the entry; the round's finish takes
   * that unit. */
  struct arts_cut_s *cut;
#else
  uint64_t vnew;
  unsigned int releaser_rank;
  uint64_t token; /* the releaser's flight's answer token */
  /* The releaser handed the write right back with this release.  The round's
   * finish accepts it, after the batch's acks: not before, because the home
   * may not hand the block on while a stale copy of it still stands. */
  unsigned int returns_grant;
  /* The payload has landed in place in the stable buffer (the commit leg
   * submits the entry only once its PUT has completed); the round bumps the
   * buffer's version.  A same-rank release moves no bytes. */
  bool landed;
#endif
};

/* ── the invalidation round's three words ─────────────────────────────── */
/* The engine's run, finish and submit take them with the descriptor of the
 * rank that runs the round, which holds what a round reads beside them (the
 * list of copies, the count of an armed round and, under HOME, the
 * publication axis) and which the round's INVALIDATEs name as its token.
 * That rank is the block's home under HOME, in the home's descriptor, and
 * the rank that holds the write grant under OWNER, in every rank's cache. */
struct arts_db_inv_round_s {
  /* [releases awaiting the next round | INV_ROUND_OPEN]: 0 = no round, OPEN =
   * a round is held with nothing waiting, and entries imply OPEN.  The hold
   * lasts from a claim to an end: it belongs to whoever runs a round (the
   * release that claimed it, or a finisher that took more), to the acks
   * while a round is armed, and to whoever finishes it.  Every write after
   * init is an RMW: a release claims an idle word (CAS 0 -> OPEN, acquire:
   * the previous holder's end; it runs its own entry) or pushes onto a held
   * one (CAS h -> e|OPEN, release: the entry); the holder ends the round (CAS
   * OPEN -> 0, release: what it wrote under the hold, to the next claim) or
   * takes what arrived (exchange -> OPEN, acquire: every entry pushed since).
   * Under OWNER a write half that read the whole list empty loads the word
   * with acquire: 0 means that every round whose exchange emptied the list has
   * ended.
   * Of a push and an end, the later reads the other, so no release is left
   * behind and no store->load pair exists. */
  _Atomic(uintptr_t) round_queue;
  /* Outstanding INVALIDATE_ACKs of the armed round.  The holder arms it with
   * a release store before the first INVALIDATE leaves, so every ack (caused
   * by one of those messages) follows the ARM and no write races it; each
   * ack is an acq_rel fetch_sub, and the one that returns 1 finishes the
   * round, acquiring the ARM's writes (round_entries) and every earlier ack.
   * A round that retires no copy is never armed. */
  _Atomic(uint32_t) round_acks;
  /* The armed round's batch: written by the holder before the ARM, read and
   * cleared by the ack that finishes the round, so round_acks orders every
   * access (and round_queue between holders): plain.  The teardown reads it
   * after the last reference, the quiescence walk after the teardown's
   * stop. */
  struct arts_db_inv_entry_s *round_entries;
};

/* ── per-rank DB cache ──────────────────────────────────────────────────── */
/* The reader plane lives in cache_state (durable copies, one in-flight fetch,
 * one parked chain).  The writer plane is the migrating sentinel grant, held in
 * the fields shared with every other grant-bearing arm: writer_count carries
 * local writers plus a +1 sentinel while this rank holds the grant, so
 * writer_count > 0 IS "this rank may write".  Under RETAIN nothing withdraws
 * the sentinel except a GRANT_INVALIDATE, which is what makes the grant
 * sticky; under PURGE the holder gives it back at its own idle edge.  Under
 * OWNER the same word also carries ARTS_GRANT_UNCONFIRMED, so "may write"
 * additionally means the home has published the directory flip; the negative
 * value it produces is why the signed test is the predicate and not a
 * convenience.
 *
 * The version axis is the buffer's own version field, bumped by each write
 * half, a release's or a publish's, of a run of several ranks.
 * A second, publication-numbering counter would be redundant: no home-issued
 * grant sequence exists for a local install count to race against. */
struct arts_db_cache_s {
  /* Reader plane (INV_CACHE_*), and the write axis (INV_CACHE_RW_*).  Every
   * modification is an acq_rel CAS from an acquire load: a parker's CAS
   * carries its node's fields to the CAS that grabs the chain (DELIVER, or a
   * cover), and DELIVER's carries the install it follows to every acquire
   * that then finds the copy VALID.  The write axis's claim and clear each
   * pair with the pending_rw stack through a seq_cst fence
   * (arts_db_acquire_remote_rw, arts_db_grant_rearm), and its clear carries
   * the grant's install on writer_count (under OWNER, the unconfirmed
   * marker's clear too) to every later winner of the axis, whose claim
   * acquires it before its re-test reads writer_count
   * (arts_db_acquire_remote_rw).  The CAS that sets owed carries
   * notice_home_token to the closing CAS that clears it. */
  _Atomic(uint64_t) cache_state;
  /* Local writers + the ownership sentinel.  A CAS-loop "increment if > 0"
   * is the whole RW fast path: > 0 means this rank holds the grant.  Every
   * write after the cache is published is a read-modify-write: an install's
   * release carries the buffer and the learned size to the admission that
   * sees the right held, and a writer's acq_rel decrement carries its bytes
   * and version bump to whichever decrement reaches the transfer edge. */
  _Atomic(unsigned int) writer_count;
  /* The rank owed_ack_token's ack goes to (see there). */
  unsigned int owed_ack_rank;
  /* The installed buffer.  Orders: a slot's (arts_shared_slot_t,
   * shared.h): an install's release carries the bytes to whoever loads the
   * slot.  A covering reader decides from cache_state before it loads the
   * slot, so what orders an install before that decision is DELIVER's CAS on
   * cache_state, not the slot. */
  _Atomic(arts_shared_slot_t) buffer;
  /* RW waiters parked on this rank (Treiber, order-free drain-all): every
   * waiter is woken regardless of order, so a LIFO stack suffices. */
  arts_lf_stack_t pending_rw;
  struct arts_db_reader_pool_s reader_pool; /* nodes of the reader chain */
  /* The token of the round whose ack a kill-marked fetch owes, and in
   * owed_ack_rank the rank that sent its INVALIDATE.  Both written by the
   * INVALIDATE that marks the fetch, before its cache_state CAS commits the
   * mark; read, to send the ack, by the doomed DELIVER, whose cache_state CAS
   * finds the mark.  Plain, ordered by cache_state: a block runs one round at
   * a time, and the next round's INVALIDATE follows this ack. */
  uint64_t owed_ack_token;
#ifndef ARTS_RETENTION_PURGE
  /* Next transfer target, published by the INVALIDATE handler BEFORE it
   * withdraws the sentinel.  ARTS_NO_PENDING_OWNER = none pending.  Publishing
   * before the withdrawal is what makes a separate flag redundant: whichever
   * actor drives writer_count to exactly 0 reads this field and ships, and
   * that decrement reads the withdrawal's release sequence, so the field is
   * plain. */
  unsigned int incoming_new_owner;
  struct arts_rdzv_landing_s incoming_new_owner_rdzv;
  /* The version the pending new owner reported holding (its request's
   * have_version), published with the two fields above; the 0-edge actor
   * ships no payload when the canonical bytes are at that very version. */
  uint64_t incoming_new_owner_have;
  /* The pending new owner's answer token, published with the three fields
   * above; the 0-edge actor's GRANT_RESPONSE echoes it. */
  uint64_t incoming_new_owner_token;
  /* The transfer's home token, published with the fields above; the
   * GRANT_RESPONSE carries it to the new owner's CONFIRM. */
  uint64_t incoming_new_owner_home_token;
#endif
#if defined(ARTS_READ_SOURCE_OWNER) && ARTS_DB_CENSUS
  /* Whether the grant this rank installed last was shipped by another rank:
   * written by the install before its CONFIRM leaves, read by the drain that
   * CONFIRM's acknowledgement runs, which the delivery orders after it. */
  bool census_install_remote;
#endif
  /* Always NULL in this arm.  INV's sharer plane deliberately carries no
   * version ledger — a dedup watermark on it would stop the plane being
   * write-driven — but the shared transfer helper reads this field to decide
   * whether a map travels with ownership, and NULL selects its empty branch. */
  struct arts_rank_to_u64_map_s *cached_version;
  arts_guid_t db_guid;
  /* The block's exact size once learned, 0 until then; relaxed throughout
   * (see the VAL layout and arts_db_cache_learn_size). */
  _Atomic(uint64_t) db_size;
  /* 1 until a buffer has been installed, 0 after: stored 0 with release
   * after the slot's install and read with acquire at the fast exit (see the
   * VAL layout). */
  _Atomic(uint8_t) payload_pending;

#ifdef ARTS_READ_SOURCE_HOME
  /* A create of this block on another rank's home owes this rank's
   * descriptor its credit answer (MSG_DB_CREATE_RETURN): 1 from the
   * creator's private build until the answer's exchange to 0, which drops
   * the count the creator took for it.  Relaxed: the count orders the
   * descriptor, and the teardown's sweep reads it after every thread
   * stopped, to drop that count for an answer the end cut. */
  _Atomic(uint8_t) credit_owed;
  /* Publish write-combining — the write-side twin of VAL's RO combining
   * window.  The flight word, its waiter stack, the parked uncovered
   * waiters and the publish credit follow VAL·HOME's layout protocol exactly
   * (see coherence/val/types.h). */
  _Atomic(unsigned int) pub_flight;
  arts_lf_stack_t pub_waiters;
  _Atomic(arts_lf_link_t *) pub_parked;
  _Atomic(uint64_t) home_pub_addr;
  _Atomic(uint64_t) home_pub_rkey;
  _Atomic(uint64_t) home_pub_txid;
#else
  /* The ranks this rank served a read while it held the write grant, or
   * that the grant's trailer brought: the copies its next round retires.
   * Words sized and zeroed with the cache, freed with it.  A serve's
   * fetch_or (inv_holder_serve in inv/owner.c, reached by the redirect's
   * handler and, when the holder word names the home, by the home's request
   * handler and the drains of the held reads), a round's exchange of each word
   * (writing 0), the ship's exchange of each word into the trailer, a write
   * half's CAS of 0 with 0 on each word (inv_nothing_to_retire), and an
   * install's fetch_or of the trailer and fetch_and of its own bit are every
   * write after init, each acq_rel, and every exchange takes every word, none
   * skipped on a zero load: of a serve's fetch_or and a round's or the
   * ship's exchange, or that CAS, of its word, the later reads the other, so
   * either that round or the trailer names the reader, or the CAS fails, or
   * the serve's following loads are ordered after the exchange or the CAS.
   * Bits leave the list only by the exchanges.  No rank's bit is set in its
   * own list but between an install's merge and its clear, when no round of
   * that rank runs. */
  struct arts_rank_bitset_s served;
  /* The round this rank runs while it holds the write grant. */
  struct arts_db_inv_round_s round;
#endif
};

/** Internal DataBlock descriptor (INV protocol).
 *
 *  The per-rank coherence cache is embedded by value as the FIRST member.
 *  Non-home ranks allocate a cache-only footprint (arts_db_cache_stub_size()
 *  = offsetof(round) under HOME, offsetof(bounced) under OWNER) that includes
 *  home_initialized, notice_home_token and the grant plane's home fields but
 *  omits the read plane's.
 *
 *  The home directory is two independent planes that share no word:
 *    - the migrating write grant (pending_rw / grant_baton, plus
 *      rw_holder / pending_install_owner where the home revokes and the return
 *      latch where it does not), identical to every other grant-bearing arm
 *      and driven by coherence/grant.c;
 *    - the read plane: under HOME the invalidation round and its copy roster
 *      (round / roster) and the publication axis its serves stamp (hver);
 *      under OWNER the reads held for a migration's CONFIRM (bounced). */
struct arts_db_s {
  struct arts_db_cache_s cache; /**< FIRST — coherence state. */
  arts_db_types_t db_type;
  bool home_initialized;
  /* Non-owning alias to the control block this descriptor is installed
   * with, armed right after the cb is made and before the install publishes
   * the descriptor; cleared on a lost install that abandons that cb.  Inside
   * the cache-only stub's span: every descriptor has one.  Ordered by the
   * install that publishes the descriptor.  It holds no count: the deleter
   * runs before the cb is freed, so it is valid while any count on the
   * descriptor is held, and a frame holding one upgrades with
   * arts_shared_copy or, once the descriptor is installed, retires the block
   * through it (arts_ooo_retire). */
  arts_shared_ptr_t self_cb;
#ifdef ARTS_RETENTION_PURGE
  /* The home token of the destroy round whose answer owed defers (under
   * RETAIN it follows grant_baton): written by the frame that may defer it
   * (the notice, or the home rank's own destroy frame) before its step on
   * cache_state, read by the closer whose CAS finds owed.  Plain, ordered by
   * cache_state: a descriptor is told of its destroy once.  Inside the
   * cache-only stub, which is all a notified rank may hold. */
  uint64_t notice_home_token;
#endif

  /* ---- migrating write grant (home side; see coherence/grant.c) ---- */
#ifndef ARTS_RETENTION_PURGE
  /* The holder a revocation targets; a home whose grants come back unasked
   * revokes no one, and its own possession is its whole directory.  Stored
   * release and loaded acquire under the baton; under OWNER the read
   * requests' loads are outside it (directory.h), and the word also carries
   * the holder's number (below). */
  _Atomic(unsigned int) rw_holder;
  /* The requester the round in flight transfers the grant to: relaxed,
   * ordered by the baton (directory.h). */
  _Atomic(unsigned int) pending_install_owner;
#endif
  struct arts_home_grantreq_queue_s pending_rw; /* Vyukov MPSC, pop-one */
  /* The serving baton, a claim counter (directory.h). */
  _Atomic(uint64_t) grant_baton;
#ifndef ARTS_RETENTION_PURGE
  uint64_t notice_home_token; /* as under PURGE, above */
#endif
#ifdef ARTS_RETENTION_PURGE
  /* Single-slot return latch.  A voluntary return is never rejected: it is
   * either accepted at once or parked here for the thread already inside the
   * home's serving tail.  Both sides publish then check and consume by CAS, so
   * exactly one of them accepts any given return.  Grants are serialized, so
   * at most one return can be outstanding and one slot suffices. */
  _Atomic(unsigned int) pending_return_from;
  /* The reply the returner waits on, owned by the latched return: written
   * before the latch CAS publishes the slot, read by the latch's one
   * consumer after its consuming CAS. */
  uint64_t pending_return_cut;
  uint64_t pending_return_token;
  uint64_t pending_return_version;
  uint8_t pending_return_ack;
  uint8_t pending_return_credit;
#endif

#ifdef ARTS_READ_SOURCE_HOME
  /* ---- invalidation round (home side; INV's own) ---- */
  struct arts_db_inv_round_s round;
  /* The home's canonical publication axis, advanced to each round's highest
   * published version.  It is NOT the installed buffer's version, and must not
   * be: a home-resident owner writes THROUGH the home buffer in place, so its
   * releases change the bytes without ever swapping an install — the buffer's
   * own lane stands still while the data moves on.  Serving readers off that
   * lane hands two different rounds the same stamp, and the receiver's
   * version-conditional install then rejects the newer copy while its state
   * machine still marks it valid: a reader left on bytes from a write window
   * that has already closed.  Written only by the round's holder (its own
   * load is relaxed, the hold orders it), with a release store made after the
   * batch's bytes are in place; a serve loads it with acquire at any time, so
   * the bytes it then sends are at least the ones the stamp names. */
  _Atomic(uint64_t) hver;
  /* Copy roster (the round's targets).  A read serve's fetch_or and the
   * round's snapshot exchange pair on the word itself: the later of the two
   * reads the other, so either the round names the reader or the serve is
   * ordered after the snapshot and the stamp made before it.  The exchange
   * writes the batch's releasers back in: they are sharers from their
   * release on. */
  struct arts_rank_bitset_s roster;
#else
  /* Reads a holder returned after it shipped the grant, held until the
   * CONFIRM of the tenure their redirect named (struct
   * arts_db_inv_bounced_s, one node each).  Pushed by the bounce's frame
   * (arts_handler_db_inv_request), which then loads rw_holder again and
   * drains the list when the word changed; drained also by the CONFIRM
   * after its flip (arts_db_grant_holder_left).  The push and every drain
   * are acq_rel RMWs of the head and every drain is unconditional, so of a
   * push and the flip's drain the later reads the other: either the drain
   * takes the read, or the push's re-load reads the flip and its frame
   * drains it.  Empty when the destroy round ends. */
  arts_lf_stack_t bounced;
#endif
  /* destroy fan-out roster; the first holder's bit is set at home init (it
   * names a rank to tell only for a creator on another rank that holds the
   * block), every other by arts_rank_bitset_note */
  struct arts_rank_bitset_s cached_ranks;
  /* The home's destroy round (types_common.h). */
  struct arts_db_destroy_round_s destroy_round;

#ifdef ARTS_GPU_LAYOUT
  /* GPU staging state.  The lock exists only for an ARTS_DB_GPU block (NULL
   * otherwise) and is set before the create publishes the descriptor.  A CPU
   * EDT running with the block holds its read side for the whole body;
   * staging and the LC merges hold its write side.  The lock orders every
   * access to version and time_stamp; version is atomic only because
   * concurrent read-side holders bump it. */
  pthread_rwlock_t *gpu_lock;
  _Atomic(unsigned int) version; /* LC version */
  unsigned int time_stamp;       /* LC time stamp */
#endif
} ARTS_ALIGNED_MAX;

#ifndef ARTS_RETENTION_PURGE
/* ── the holder word's encoding (rw_holder) ─────────────────────────────── */
/* A load of the word passes the value it read through arts_db_holder_rank
 * and arts_db_holder_number, and a store writes a word made by
 * arts_db_holder_word; each access states its own order (directory.h).
 * Under HOME the holder's rank is the whole word and the number reads 0.
 * Under OWNER the word is [number:15 | rank:16]: the number starts at 0 with
 * the descriptor and the CONFIRM's flip advances it, modulo 2^15; the home
 * sends it on a redirect and compares the whole word with the holder and the
 * number a bounce echoes, so a bounce sent in an earlier tenure of the same
 * holder is told apart.  It decides no copy's validity. */
#ifdef ARTS_READ_SOURCE_OWNER
#define ARTS_DB_HOLDER_RANK_BITS 16u
#define ARTS_DB_HOLDER_NUMBER_MASK 0x7FFFu
static_assert(ARTS_RANK_LIMIT < (1u << ARTS_DB_HOLDER_RANK_BITS),
              "a rank fits the holder word's rank field");
static inline unsigned int arts_db_holder_rank(unsigned int word) {
  return word & ((1u << ARTS_DB_HOLDER_RANK_BITS) - 1u);
}
static inline unsigned int arts_db_holder_number(unsigned int word) {
  return (word >> ARTS_DB_HOLDER_RANK_BITS) & ARTS_DB_HOLDER_NUMBER_MASK;
}
static inline unsigned int arts_db_holder_word(unsigned int rank,
                                               unsigned int number) {
  return ((number & ARTS_DB_HOLDER_NUMBER_MASK) << ARTS_DB_HOLDER_RANK_BITS) |
         rank;
}
#else
static inline unsigned int arts_db_holder_rank(unsigned int word) {
  return word;
}
static inline unsigned int arts_db_holder_number(unsigned int word) {
  (void)word;
  return 0u;
}
static inline unsigned int arts_db_holder_word(unsigned int rank,
                                               unsigned int number) {
  (void)number;
  return rank;
}
#endif
#endif

#ifdef ARTS_READ_SOURCE_OWNER
/* A read held on the home's bounced list: who asked, where its answer lands
 * and the token it echoes.  Written by the bounce's frame before its push,
 * read by the drain that takes it, which frees it. */
struct arts_db_inv_bounced_s {
  arts_lf_link_t link; /* FIRST — Treiber membership */
  unsigned int requester;
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
  /* The teardown's quiescence walk's alone: the holder word the read is
   * held at (the one its bounce matched), written with the node's other
   * fields and read by the walk after every other thread stopped. */
  unsigned int held_at;
#endif
  struct arts_rdzv_landing_s rdzv;
  uint64_t token;
};
static_assert(offsetof(struct arts_db_inv_bounced_s, rdzv) ==
                  offsetof(struct arts_db_inv_bounced_s, requester) +
                      2u * sizeof(unsigned int),
              "the walk's field fills the hole after requester, so the "
              "node's layout is one with it or without it");
#endif

/* ── pure arbiters (see arbiters.c) ─────────────────────────────────────── */
/* Pure functions, identical under both read sources, in arbiters.c, which
 * engine.c and the read-source unit include: the reader word's decider
 * (fetch / park / publish / invalidate, a CAS-retry loop body), and the
 * round's own deciders, which only engine.c runs: a release's decision on
 * round_queue (a CAS-retry loop body) and the two per-word helpers of the
 * roster snapshot.  None knows anything about ownership — that is the grant
 * plane's, and it does not live in a word. */

/* arg: ACQ_RO takes the parking node's pool index; the rest ignore it. */
#define INV_CACHE_OP_ACQ_RO 0
#define INV_CACHE_OP_DELIVER 1    /* a read reply landed (publish attempt) */
#define INV_CACHE_OP_INVALIDATE 2
#define INV_CACHE_OP_KILL_PURGE 3 /* reserved invalidate after the kill serve */
#define INV_CACHE_OP_RW_CLAIM 6
#define INV_CACHE_OP_RW_COMMIT 7
#define INV_CACHE_OP_RW_GIVE 8
#define INV_CACHE_OP_RW_CLEAR 9   /* the grant lands: SENT -> IDLE */
/* the destroy's answer defers while the fetch is out */
#define INV_CACHE_OP_NOTICE 10
#define INV_CACHE_OP_GONE 11      /* the fetch's request found no block */
#define INV_CACHE_OP_COVER 12     /* a write permission installed here */

#define INV_CACHE_ACT_NONE 0
#define INV_CACHE_ACT_SELF_SERVE 1   /* covering VALID copy: pure load, run */
#define INV_CACHE_ACT_SEND_RO 2      /* opened the fetch: park + send */
#define INV_CACHE_ACT_PARK 3         /* chained onto the in-flight fetch */
#define INV_CACHE_ACT_PUBLISH 4      /* installed: serve the grabbed chain */
#define INV_CACHE_ACT_PUBLISH_KILL 5 /* + reserved purge + owed ack after */
#define INV_CACHE_ACT_PURGE_ACK 7    /* INVALIDATE on VALID: purged, ack */
#define INV_CACHE_ACT_KILL_MARKED 8  /* INVALIDATE on REQ: ack owed */
#define INV_CACHE_ACT_NOOP_ACK 9     /* INVALIDATE idempotent: ack */
/* owed recorded: the fetch's closer answers */
#define INV_CACHE_ACT_DEFER 10
/* closed on owed: nothing served; the closer sends the destroy's answer */
#define INV_CACHE_ACT_RETIRED 11
#define INV_CACHE_ACT_GONE 12        /* closed by GONE with no answer owed */
#define INV_CACHE_ACT_WON 13
#define INV_CACHE_ACT_COVER 14       /* took the chain: the caller serves it */
/* A reply for no request, a commit or give-back of an axis that is not OPEN,
 * or a state no transition reaches: the caller raises. */
#define INV_CACHE_ACT_LATE 15

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_INV_TYPES_H */
