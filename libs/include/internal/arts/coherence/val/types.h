/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
******************************************************************************/
#ifndef ARTS_COHERENCE_VAL_TYPES_H
#define ARTS_COHERENCE_VAL_TYPES_H
#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file val/types.h
 * @brief VAL (Multi-Reader, Node-Exclusive-Writer) cache/db layout.
 *
 * Selected by arts/coherence/types.h when ARTS_VALIDITY_VAL is defined.
 * The HOME vs OWNER read-source variant is chosen here by
 * ARTS_READ_SOURCE_OWNER.
 * The protocol-agnostic pieces (buffer, snapshot waiter, defines,
 * container_of) come from types_common.h; the of_cache/total_size/stub_size
 * helpers live in the dispatcher (types.h), after this header defines cache +
 * db_s.
 *
 * @note Internal header.  User code should include @c arts.h.
 */

#include "arts/coherence/types_common.h"
#ifndef ARTS_VALIDITY_VAL
#error "val/types.h is the VAL layout; this translation unit's cell is another"
#endif
#include "arts/coherence/census.h" /* ARTS_DB_CENSUS */

#include <assert.h>

/* ========================================================================= */

/*--- The request word ---------------------------------------------------
 * One 64-bit word per cache holds both axes' request state and the chain of
 * readers parked on the read axis.  The axes are independent: no transition
 * of one reads the other.
 *
 *   [ rw:2 (63..62) | ro:1 (61) | owed:1 (60) | spare:2 (59..58) |
 *     group:29 (57..29) | next:29 (28..0) ]
 *
 *   rw    the write request: IDLE, OPEN (claimed, not yet committed) or SENT.
 *         Only the thread whose claim moved it to OPEN commits or gives back
 *         that OPEN; only the grant closes a SENT.
 *   ro    a read request (the window) is out.  Its group is non-empty until
 *         a write permission installed on this rank covers the window: the
 *         cover takes group and next, and the window stays out, covered,
 *         until its own answer or GONE closes it.
 *   owed  the answer to the block's destroy notice waits for the window: set
 *         only while ro is set, by the CAS that defers the answer (the
 *         notice's, or the home rank's own destroy frame), after the
 *         descriptor's retire; the closing CAS that finds it clears it with
 *         the window and sends the answer.
 *   group the window's cohort, fixed when its request left (reader pool
 *         indices); served by the window's answer, or earlier by the cover.
 *   next  readers waiting for the next window, which the window's answer
 *         opens; served by the cover too; non-empty only while ro is set.
 */
#define VREQ_HEAD_BITS ARTS_DB_READER_IDX_BITS
#define VREQ_HEAD_MASK ((uint64_t)((1ULL << VREQ_HEAD_BITS) - 1))
#define VREQ_NEXT(s) ((uint32_t)((s) & VREQ_HEAD_MASK))
#define VREQ_GROUP(s) ((uint32_t)(((s) >> VREQ_HEAD_BITS) & VREQ_HEAD_MASK))
#define VREQ_RO(s) ((uint32_t)(((s) >> 61) & 1ULL))
#define VREQ_RW(s) ((uint32_t)(((s) >> 62) & 3ULL))
#define VREQ_MAKE(rw, ro, group, next)                                         \
  ((((uint64_t)(rw) & 3ULL) << 62) | (((uint64_t)(ro) & 1ULL) << 61) |        \
   (((uint64_t)(group) & VREQ_HEAD_MASK) << VREQ_HEAD_BITS) |                 \
   ((uint64_t)(next) & VREQ_HEAD_MASK))
static_assert(2 * VREQ_HEAD_BITS == 58,
              "the two chain heads fill the bits below the spares (59..58)");
#define VREQ_RW_IDLE 0u
#define VREQ_RW_OPEN 1u
#define VREQ_RW_SENT 2u
#define VREQ_PIN_ VREQ_MAKE(VREQ_RW_SENT, 1u, 0x15A5A5A5u, 7u)
static_assert(VREQ_RW(VREQ_PIN_) == VREQ_RW_SENT && VREQ_RO(VREQ_PIN_) == 1u &&
                  VREQ_GROUP(VREQ_PIN_) == 0x15A5A5A5u &&
                  VREQ_NEXT(VREQ_PIN_) == 7u &&
                  (VREQ_PIN_ & ((uint64_t)7u << 58)) == 0u,
              "request word field round-trip");
#undef VREQ_PIN_
/* The fields in place, for the arbiter's transitions of the word. */
#define VREQ_RW_AT(rw) ((uint64_t)(rw) << 62)
#define VREQ_RW_FIELD VREQ_RW_AT(3u)
#define VREQ_RO_BIT ((uint64_t)1ULL << 61)
#define VREQ_OWED_BIT ((uint64_t)1ULL << 60)
#define VREQ_OWED(s) ((uint32_t)(((s) >> 60) & 1ULL))
#define VREQ_GROUP_FIELD (VREQ_HEAD_MASK << VREQ_HEAD_BITS)
#define VREQ_NEXT_FIELD VREQ_HEAD_MASK
static_assert((VREQ_OWED_BIT & (VREQ_RW_FIELD | VREQ_RO_BIT | VREQ_GROUP_FIELD |
                                VREQ_NEXT_FIELD)) == 0u &&
                  VREQ_OWED(VREQ_OWED_BIT) == 1u,
              "owed is a spare bit of its own");

/* The request word's operations and the actions its arbiter returns. */
enum {
  VREQ_OP_ACQ_RO,    /* park a reader (idx), or open a request for it */
  VREQ_OP_ANSWER,    /* the window's request was answered */
  VREQ_OP_RW_CLAIM,  /* IDLE -> OPEN */
  VREQ_OP_RW_COMMIT, /* OPEN -> SENT */
  VREQ_OP_RW_GIVE,   /* OPEN -> IDLE */
  VREQ_OP_RW_CLEAR,  /* SENT -> IDLE where the grant lands */
  VREQ_OP_NOTICE,    /* the destroy's answer defers while the window is out */
  VREQ_OP_GONE,      /* the window's request found no block */
  VREQ_OP_COVER,     /* a write permission installed here serves the chains */
};
enum {
  VREQ_ACT_NONE,
  VREQ_ACT_PARK,       /* linked onto next */
  VREQ_ACT_SEND_RO,    /* opened a window with this reader as its cohort */
  VREQ_ACT_SERVE,      /* serve the window's cohort the answer took */
  VREQ_ACT_SERVE_SEND, /* + the next window opened: send its request */
  VREQ_ACT_WON,
  VREQ_ACT_DEFER,      /* owed recorded: the window's closer answers */
  /* closed on owed: nothing served, nothing opened; the closer sends the
   * destroy's answer */
  VREQ_ACT_RETIRED,
  VREQ_ACT_GONE, /* closed by GONE with no answer owed */
  /* both chains taken, the window left out: serve the pre-image's group and
   * next from the installed copy */
  VREQ_ACT_COVER,
  /* a transition from a state that does not allow it (an answer for no
   * request out, a commit or give-back of an axis that is not OPEN): the
   * caller raises it */
  VREQ_ACT_LATE,
};

/*--- Per-rank DB cache ---------------------------------------------------
 * Every rank that has acquired or hosts a given DB has one of these.  The
 * cache is the runtime's coherence-protocol state: ownership, the live
 * buffer, parked waiters, and destroy lifecycle.
 *
 *   writer_count   the grant word (types_common.h): the write right, the
 *                  writers inside and the states that keep others out.
 *                  > 0 ⇒ this rank holds RW ownership; 0 ⇒ it holds none;
 *                  < 0 (ARTS_GRANT_UNCONFIRMED set, OWNER only) ⇒ held
 *                  but the directory flip is not yet published, so the data is
 *                  here and readable while no RW EDT may run.  Reading the
 *                  sign is what makes the turn-taking CAS a complete test.
 *   buffer         currently-installed buffer, an atomic shared_ptr slot;
 *                  readers acquire via acquire_buf's acquire-and-validate load.
 *
 * The home-directory fields (pending_rw, grant_baton, rw_holder,
 * cached_ranks, cached_version, ...) are NOT here — they are inlined
 * directly in the wrapping struct arts_db_s, after this cache + db_type, and
 * reached via arts_db_of_cache(cache).  Non-home ranks allocate a cache-only
 * footprint that stops before them. */
struct arts_db_cache_s {
  /* Every write after the cache is published is a read-modify-write, so a
   * release RMW heads a release sequence the next acquire RMW or load reads:
   * an install's release carries the buffer, the learned size and (PURGE) the
   * grant generation to the admission that sees the right held; a writer's
   * acq_rel decrement carries its bytes and version bump to whichever
   * decrement reaches the transfer edge, which acquires them before it ships.
   * Every load outside the post-stop quiescence walk is acquire, a load
   * whose value a following CAS re-validates included. */
  _Atomic(unsigned int) writer_count;
#ifndef ARTS_RETENTION_PURGE
  /* The number of the tenure this rank holds the right in (types_common.h):
   * written by the frame that brings the right before its read-modify-write of
   * writer_count, read by the frame that sends the right on after its own.
   * Relaxed: the word orders it. */
  _Atomic(unsigned int) tenure;
#endif
  /* The home token of the destroy round whose answer owed defers: written by
   * the frame that may defer it (the notice, or the home rank's own destroy
   * frame) before its step on req_state, read by the closer whose CAS finds
   * owed.  Plain, ordered by req_state: a descriptor is told of its destroy
   * once.  It lies in the padding before the 16-aligned buffer slot, so it
   * costs the cache no byte. */
  uint64_t notice_home_token;
  /* The installed buffer.  Orders: a slot's (arts_shared_slot_t, shared.h).
   * An install's release carries the buffer and its bytes to every thread
   * that loads the slot, the one way a reader reaches them: no state of this
   * arm certifies a copy, every acquire asks its home. */
  _Atomic(arts_shared_slot_t) buffer;
  arts_guid_t db_guid;
  /* The block's exact size once this rank has learned it, 0 until then.
   * Every writer stores the one size the block was created with, so a
   * reader sees 0 or that size and nothing else: relaxed throughout
   * (arts_db_cache_learn_size).  A use that needs the exact size for an
   * allocation or a transfer length is ordered after the learn by its own
   * edge (the grant install, the route install, program order). */
  _Atomic(uint64_t) db_size;
  /* Does this cache's payload slot still need materializing?  Not 0 until a
   * buffer has been installed (1, or 2 and 3 while one thread makes it and
   * others may sleep for it: buffer.c), 0 after — the first entitled use of a
   * block whose create left it no storage is what installs one, and every later
   * use must find that out without touching the slot's refcount.  The 0 is
   * stored with release after the slot's install, and the fast exit that
   * reads it acquires the installed buffer with it.  The slot is monotone for a
   * live cache — only the destructor puts NULL back — so a 0 can never go
   * stale. */
  _Atomic(uint8_t) payload_pending;
#ifdef ARTS_READ_SOURCE_HOME
  /* A create of this block on another rank's home owes this rank's
   * descriptor its credit answer (MSG_DB_CREATE_RETURN): 1 from the
   * creator's private build until the answer's exchange to 0, which drops
   * the count the creator took for it.  Relaxed: the count orders the
   * descriptor, and the teardown's sweep reads it after every thread
   * stopped, to drop that count for an answer the end cut. */
  _Atomic(uint8_t) credit_owed;
#ifdef ARTS_RETENTION_PURGE
  /* Whether the right this rank has came with an EDT that moved here, for an
   * assertion alone (arts_db_right_came_unasked), so written in a Debug build
   * alone: by the frame that brings the right, before its read-modify-write of
   * writer_count.  Relaxed: the word orders it.  In a hole: it costs no
   * byte. */
  _Atomic(uint8_t) right_moved;
#endif
#endif
#ifndef ARTS_RETENTION_PURGE
  /* New owner rank for the next ownership transfer, published by this round's
   * GRANT_INVALIDATE handler BEFORE it withdraws the right.
   * ARTS_NO_PENDING_OWNER == no transfer pending.  The publish-before-
   * withdrawal ordering makes a separate transfer_pending flag
   * redundant: whichever actor drives writer_count to 0 (the INVALIDATE, or the
   * last release_rw) reads this field — any other value names the target,
   * so that actor ships the grant to it (GRANT_RESPONSE under both read
   * sources).  Single writer per round
   * (home baton gate), and the decrement that reaches 0 reads the withdrawal's
   * release sequence, so the field is plain.  Shared by both read sources:
   * the INVALIDATE carries new_owner under each. */
  unsigned int incoming_new_owner;
  /* The pending new owner's transfer landing, published together with (and
   * under the same single-writer / publish-before-withdraw discipline as)
   * incoming_new_owner: the 0-edge actor PUTs the transfer payload here. */
  struct arts_rdzv_landing_s incoming_new_owner_rdzv;
  /* The version the pending new owner reported holding (its request's
   * have_version), published with the two fields above; the 0-edge actor
   * ships no payload when the canonical bytes are at that very version. */
  uint64_t incoming_new_owner_have;
  /* The pending new owner's answer token, published with the three fields
   * above under the same discipline; the 0-edge actor's GRANT_RESPONSE
   * echoes it. */
  uint64_t incoming_new_owner_token;
  /* The transfer's home token, published with the fields above under the
   * same discipline; the GRANT_RESPONSE carries it to the new owner's
   * CONFIRM. */
  uint64_t incoming_new_owner_home_token;
#endif
  /* The request word (VREQ_* above).  Every write after init is an acq_rel
   * CAS: a reader's park carries its node's fields to the CAS that takes the
   * chain, and the write axis's claim and clear each pair with the pending_rw
   * stack through a seq_cst fence (arts_db_acquire_remote_rw,
   * arts_db_grant_rearm).  The write axis's clear also carries the grant's
   * install on writer_count (under OWNER, the unconfirmed marker's clear too)
   * to every later winner of the axis, whose claim acquires it before its
   * re-test reads writer_count (arts_db_acquire_remote_rw).  An answer's CAS,
   * and the cover's, carries no fact about the bytes it serves: its committer
   * installed them and serves the chains it took itself, and every other
   * reader reaches them through the slot.  The CAS that sets owed carries
   * notice_home_token to the closing CAS that clears it. */
  _Atomic(uint64_t) req_state;
  struct arts_db_reader_pool_s reader_pool; /* nodes of the word's chains */
#ifdef ARTS_READ_SOURCE_OWNER
  /* OWNER: owner-side dedup map.  Allocated with the cache and freed with it;
   * its content migrates with ownership (GRANT_RESPONSE serializes it). */
  struct arts_rank_to_u64_map_s *cached_version;
  /* Treiber stack of RW waiters parked on this rank (order-free drain-all). */
  arts_lf_stack_t pending_rw;
#if ARTS_DB_CENSUS
  /* Whether the grant this rank installed last was shipped by another rank:
   * written by the install before its CONFIRM leaves, read by the drain that
   * CONFIRM's acknowledgement runs, which the delivery orders after it. */
  bool census_install_remote;
#endif
#else
  /* Owner-side dedup map.  HOME never creates it (always NULL): home serves RO
   * via SNAPSHOT_REQUEST with the home->cached_version watermark, so the HOME
   * owner→owner transfer ships an EMPTY map.  The field exists so the shared
   * arts_db_send_grant_response (coherence/grant.c) compiles for
   * both read sources (it gates the map build on this being non-NULL). */
  struct arts_rank_to_u64_map_s *cached_version;
  /* Treiber stack of RW waiters parked on this rank (order-free drain-all). */
  arts_lf_stack_t pending_rw;

  /* HOME publish write-combining — the write-side twin of the RO combining
   * window below.  pub_flight is the one-word flight state ({FLYING,DIRTY}):
   * a claim (CAS 0->FLYING) or a join (CAS ->|DIRTY) follows the releaser's
   * push onto pub_waiters, and every reset of the word by the flight owner
   * is an exchange, so a join is either read by that reset (and its node
   * re-drained) or lands after it (and fails the owner's landing CAS).
   * pub_waiters holds a {version, cut record} node, in the write half's
   * record in its EDT's queue, for every write half (a release's or a
   * publish's) whose record is open until a covering publish is ACKed; a
   * drain pops a node before it takes the node's unit on the record and
   * touches it no more, and the record's phase ends only after every unit of
   * the record. */
  _Atomic(unsigned int) pub_flight;
  arts_lf_stack_t pub_waiters;
  /* Waiters a completing flight drained but its version did not cover, held
   * for the trailing flight's ACK.  Accessed only by the flight's completion,
   * one at a time, plus the teardown walk's relaxed read after every thread
   * has stopped: one completion that relaunches stores the chain with release
   * before it sends the trailing flight, and the completion that flight's ACK
   * runs takes it with an acquire load and clears it, so the pair carries the
   * chain's links; one that lands leaves it NULL before the landing CAS that
   * the next claim reads.  That the take reads the relaunch's store rests on
   * the flight's delivery and its ACK.  Non-NULL only while pub_flight is
   * FLYING. */
  _Atomic(arts_lf_link_t *) pub_parked;
  /* The durable publish credit: the home's stable buffer plus a
   * receiver-minted txid, refilled by a payload flight's ACK and first taught
   * by the create's credit answer.  txid is the presence flag (0 = none): a
   * teacher stores addr and rkey relaxed and then txid with release (the
   * credit answer by a compare-and-swap from 0, so it never overwrites a
   * refill), and the flight's acquire exchange of txid sees the whole
   * triple.  Every teacher names the same buffer. */
  _Atomic(uint64_t) home_pub_addr;
  _Atomic(uint64_t) home_pub_rkey;
  _Atomic(uint64_t) home_pub_txid;
#endif
};

/** Internal DataBlock descriptor.
 *
 *  The per-rank coherence cache (struct arts_db_cache_s) is embedded by value
 *  as the FIRST member: the cb object the route_table wraps is the db_s, and
 *  cache-to-db_s recovery is a zero-cost cast (cache == &db->cache, and since
 *  cache is first, (struct arts_db_s *)cache aliases the wrapping db_s).  Use
 *  arts_db_of_cache() for that recovery.  The GPU kinds
 *  (ARTS_DB_GPU_PIN/ARTS_DB_GPU) leave the cache zeroed (no DB-level
 *  coherence) and store their payload at (db + 1). */
struct arts_db_s {
  struct arts_db_cache_s cache; /**< FIRST — coherence state (embedded by
                                     value).  Zeroed for the GPU kinds. */
  arts_db_types_t db_type;      /**< Storage subtype (DB/GPU/GPU_PIN).  Placed
                                     right after the cache so a cache-only stub
                                     (arts_db_cache_stub_size()) still covers it
                                     — every coherence lookup/free reads it. */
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
  /* Home-directory metadata — present only on the rank that is the GUID home
   * for this DB.  Non-home / OWNER / creator-remote ranks allocate a cache-only
   * footprint of arts_db_cache_stub_size() bytes: it ends at the first home-arm
   * field below (rw_holder, or pending_rw where there is none), so it
   * INCLUDES home_initialized but omits every
   * home-arm field.  home_initialized MUST stay in bounds: the cache destructor
   * reads it on every free to decide whether to tear the home directory down —
   * on a stub it reads zeroed false and skips teardown.  The home-arm fields
   * are touched only on the home rank, never through a stub. */
  bool home_initialized; /**< one-shot init sentinel (set by arts_db_home_init).
                          */
#ifdef ARTS_READ_SOURCE_OWNER
  /* The write holder a revocation targets and a read is redirected to:
   * written by a CAS that keeps the newer tenure and loaded with
   * acquire (directory.h). */
  _Atomic(unsigned int) rw_holder;
  struct arts_home_grantreq_queue_s pending_rw; /* embedded Vyukov MPSC */
  /* The serving baton, a claim counter (directory.h). */
  _Atomic(uint64_t) grant_baton;
  /* destroy fan-out roster: creator, readers, writers; the bit of a creator
   * on another rank that holds the block is set at home init, every other by
   * arts_rank_bitset_note */
  struct arts_rank_bitset_s cached_ranks;
  /* The requester the round in flight transfers the grant to: relaxed,
   * ordered by the baton (directory.h). */
  _Atomic(unsigned int) pending_install_owner;
#else /* HOME */
#ifndef ARTS_RETENTION_PURGE
  /* The holder a revocation targets.  A home whose grants come back unasked
   * revokes no one, and its own possession is its whole directory.  Written
   * by a CAS that keeps the newer tenure and loaded
   * with acquire (directory.h). */
  _Atomic(unsigned int) rw_holder;
#endif
  struct arts_home_grantreq_queue_s pending_rw; /* embedded Vyukov MPSC */
  /* The serving baton, a claim counter (directory.h). */
  _Atomic(uint64_t) grant_baton;
  /* The RO dedup watermark (SNAPSHOT_REQUEST reply).  Not the destroy
   * roster: a rank can hold a cache the ledger never credits (a version-0
   * reply, a holder with no buffer). */
  struct arts_rank_to_u64_map_s *cached_version;
  /* destroy fan-out roster; the bit of a creator on another rank that holds
   * the block is set at home init, every other by arts_rank_bitset_note */
  struct arts_rank_bitset_s cached_ranks;
#ifndef ARTS_RETENTION_PURGE
  /* The requester the round in flight transfers the grant to: relaxed,
   * ordered by the baton (directory.h). */
  _Atomic(unsigned int) pending_install_owner;
#endif
#endif
#ifdef ARTS_RETENTION_PURGE
  /* Single-slot return latch.  A voluntary return is never rejected: it is
   * either accepted at once or parked here for the thread already inside the
   * home's serving tail.  Both sides publish then check and consume by CAS, so
   * exactly one of them accepts any given return.  Grants are serialized, so
   * at most one return can be outstanding and one slot suffices. */
  _Atomic(unsigned int) pending_return_from;
  /* The reply the returner's record awaits, owned by the latched return:
   * written before the latch CAS publishes the slot, read by the latch's one
   * consumer after its consuming CAS. */
  uint64_t pending_return_cut;
  uint64_t pending_return_token;
  uint64_t pending_return_version;
  uint8_t pending_return_ack;
  uint8_t pending_return_credit;
#endif
  /* The home's destroy round (types_common.h). */
  struct arts_db_destroy_round_s destroy_round;
#ifndef ARTS_RETENTION_PURGE
  /* An order that came back from a rank without the right, or NULL.  Its
   * handler exchanges it in and then reads rw_holder; whoever writes rw_holder
   * then exchanges it out, unconditionally: of the two exchanges the later
   * reads the other, so either the writer takes the order or the handler reads
   * the new name, and one of them sends it on.  A block has at most one order
   * out, so the slot is empty at every store. */
  _Atomic(struct arts_db_kept_order_s *) kept_order;
#endif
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

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_VAL_TYPES_H */
