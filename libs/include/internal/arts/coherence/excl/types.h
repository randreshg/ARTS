/* SPDX-License-Identifier: Apache-2.0
 *
 * EXCL protocol cache/db layout.
 *
 * Selected by arts/coherence/types.h when ARTS_VALIDITY_EXCL is defined.
 * The EXCL protocol uses a single lock_state word on the home rank to
 * serialize all access-mode transitions: the home grants or queues each
 * requester.  What a turn's end sends is the retention's: PURGE hands
 * copy and permission back to the home, and RETAIN keeps both until another
 * node asks for the block.
 *
 * @note Internal header.  User code should include @c arts.h.
 */

#ifndef ARTS_COHERENCE_EXCL_TYPES_H
#define ARTS_COHERENCE_EXCL_TYPES_H
#ifdef __cplusplus
extern "C" {
#endif

#include "arts/coherence/types_common.h"
#ifndef ARTS_VALIDITY_EXCL
#error                                                                         \
    "excl/types.h is the EXCL layout; this translation unit's cell is another"
#endif
#include "arts/rank_bitset.h"
#include "arts/utils/stdatomic_compat.h"
#include <assert.h> /* static_assert, in C and in C++ alike */
#include <stddef.h>
#include <stdint.h>

/* ── PURGE cache_state ────────────────────────────────────────────────────
 * Per-rank single 64-bit coherence word (PURGE retention only).
 * Layout: [ rw_state:2 (63..62) | ro_state:2 (61..60) | owed:1 (59) |
 *           spare:1 (58) | rw_count:28 (57..30) | ro_count:30 (29..0) ]
 *
 *   rw_state/ro_state ∈ {IDLE, REQ (request sent to home), GRANT (grant held)}
 *   owed      = the destroy's notice reached this rank, after the cache's
 *               retire, with the read request out: the request's closer (its
 *               read grant or GONE) takes the bit off in its own CAS and sends
 *               the answer the notice deferred, with notice_home_token.
 *   rw_count  = #RW EDTs on this rank acquired-not-released: parked on the
 *               write request while rw_state is REQ, holders under GRANT.
 *   ro_count  = #RO EDTs on this rank counted in the word: the readers
 *               parked on the read request while ro_state is REQ and no
 *               write grant is held, holders otherwise.  Write permission
 *               that arrives while the read request is out makes the readers
 *               parked on it holders under the write turn, with the writers;
 *               the request stays out, covered, until its own answer.
 *
 * Every transition — including the acquire's count++ — happens inside ONE
 * cache_compute_next CAS (see arbiters.c for why that atomicity is
 * load-bearing).  The two axes are independent: each request is opened by
 * its own axis's first unserved acquire and closed by its own answer, its
 * grant or, for the read request, GONE.  (GRANT,GRANT) is unreachable: home
 * never grants both to the same rank in PURGE. */
#ifdef ARTS_RETENTION_PURGE
#define CACHE_ST_IDLE 0u
#define CACHE_ST_REQ 1u
#define CACHE_ST_GRANT 2u
#define CACHE_CNT_BITS 30
#define CACHE_CNT_MASK ((uint64_t)0x3fffffffULL)
#define CACHE_RW_CNT_MASK ((uint64_t)0x0fffffffULL)
#define CACHE_RO_CNT(s) ((uint32_t)((s) & CACHE_CNT_MASK))
#define CACHE_RW_CNT(s)                                                        \
  ((uint32_t)(((s) >> CACHE_CNT_BITS) & CACHE_RW_CNT_MASK))
#define CACHE_RO_ST(s) ((uint32_t)(((s) >> 60) & 0x3ULL))
#define CACHE_RW_ST(s) ((uint32_t)(((s) >> 62) & 0x3ULL))
#define CACHE_OWED_SHIFT 59
#define CACHE_OWED_BIT ((uint64_t)1ULL << CACHE_OWED_SHIFT)
#define CACHE_OWED(s) ((uint32_t)(((s) >> CACHE_OWED_SHIFT) & 0x1ULL))
#define CACHE_MAKE(rws, ros, wc, rc)                                           \
  (((uint64_t)((rws) & 0x3ULL) << 62) | ((uint64_t)((ros) & 0x3ULL) << 60) |   \
   (((uint64_t)(wc) & CACHE_RW_CNT_MASK) << CACHE_CNT_BITS) |                  \
   ((uint64_t)(rc) & CACHE_CNT_MASK))
/* The fields in place, for the arbiter's transitions of the word. */
#define CACHE_RW_ST_AT(st) ((uint64_t)(st) << 62)
#define CACHE_RO_ST_AT(st) ((uint64_t)(st) << 60)
#define CACHE_RW_ST_FIELD CACHE_RW_ST_AT(0x3u)
#define CACHE_RO_ST_FIELD CACHE_RO_ST_AT(0x3u)
#define CACHE_RW_CNT_ONE ((uint64_t)1ULL << CACHE_CNT_BITS)
#define CACHE_RW_CNT_FIELD (CACHE_RW_CNT_MASK << CACHE_CNT_BITS)
#define CACHE_RO_CNT_ONE ((uint64_t)1ULL)
#define CACHE_RO_CNT_FIELD CACHE_CNT_MASK
static_assert((CACHE_OWED_BIT & (CACHE_RW_ST_FIELD | CACHE_RO_ST_FIELD |
                                 CACHE_RW_CNT_FIELD | CACHE_RO_CNT_FIELD)) ==
                  0u,
              "owed takes a spare bit of the word");
#endif /* ARTS_RETENTION_PURGE */

/* ── RETAIN cache_state ─────────────────────────────────────────────────────
 * Per-rank (owner) single 64-bit coherence word (RETAIN only).
 * Layout (MSB→LSB):
 *   [ ro_granted:1 (63) | owner:1 (62) | rw_st:2 (61..60) | ro_st:2 (59..58) |
 *     migrate_target:14 (57..44) | owed:1 (43) | spare:1 (42) |
 *     wc:20 (41..22) | rc:22 (21..0) ]
 *
 *   ro_granted = the read grant this rank holds came from the home (below);
 *                while the read request is still out, the early-recall token.
 *   owner-bit  = 1 when this node holds data ownership (fast-path RW/RO).
 *   rw_st/ro_st ∈ {IDLE=0, REQ=1, GRANT=2, and for ro_st GRANT_PURGE=3} —
 *                local RW/RO protocol state.
 *   migrate_target = rank of the next RW owner (set by home FORWARD);
 *                    ARTS_EXCL_NO_TARGET (the field's every bit, above
 *                    every rank) = no pending migration.
 *   owed       = the destroy's notice reached this rank, after the cache's
 *                retire, with the read request out: the request's closer (a
 *                read DELIVER, the owner's answer to its own forwarded
 *                request, or GONE) takes the bit off in its own CAS and sends
 *                the answer the notice deferred, with notice_home_token.  On
 *                the home rank the destroy's own frame records it for the
 *                home rank's request.
 *   wc         = #RW EDTs on this rank acquired-not-released: parked on the
 *                write request while rw_st is REQ, holders under GRANT.
 *   rc         = #RO EDTs on this rank counted in the word: the readers
 *                parked on the read request while nothing here serves a read
 *                (no write grant, no read grant, not resident), holders
 *                otherwise.  A migration that makes this rank the owner with
 *                its read request out makes the readers parked on it holders
 *                under the owner bit, with the writers; the request stays
 *                out, covered, until its own answer.  The two counts (20 and
 *                22 bits) are far above any number of concurrent EDTs.
 *
 * Single-word CAS discipline: every transition — the acquire's count++
 * included — is one CAS (see arbiters.c for why the acquire's atomicity is
 * load-bearing), and owner-bit + migrate_target are cleared atomically with
 * the wc 0-edge in cache_owner_compute_next (REL_RW path), so migration needs
 * no split-decrement or separate flag.  A transition moves only the fields it
 * changes, in place in the word, so owed and ro_granted ride every other
 * transition unchanged.
 *
 * Note: under RETAIN the home does NOT hold canonical data — the current owner
 * (owner-bit set) does.  home.cache.buffer is unused by the EXCL·RETAIN
 * path. */
#ifdef ARTS_RETENTION_RETAIN
#define CACHE_ST_IDLE 0u
#define CACHE_ST_REQ 1u
#define CACHE_ST_GRANT 2u
/* GRANT_PURGE — a grant that relinquishes VOLUNTARILY at the count zero edge,
 * i.e. a PURGE-flavoured grant.  The retention is really a per-grant
 * property: under PURGE every grant carries it, under RETAIN none does until
 * the home asks (a recall) or the home issues the grant pre-marked because a
 * writer was already queued.  Only ro_st uses the value today. */
#define CACHE_ST_GRANT_PURGE 3u

/* Field widths and shifts. */
#define CACHE_OWNER_RC_BITS 22
#define CACHE_OWNER_WC_BITS 20
#define CACHE_OWNER_MT_BITS 14 /* migrate_target: a rank or the sentinel */
#define CACHE_OWNER_ST_BITS 2  /* rw_st / ro_st */
#define CACHE_OWNER_OW_BITS 1  /* owner bit */

#define CACHE_OWNER_RC_SHIFT 0
#define CACHE_OWNER_WC_SHIFT                                                    \
  (CACHE_OWNER_RC_SHIFT + CACHE_OWNER_RC_BITS) /* 22                             \
                                              */
#define CACHE_OWNER_MT_SHIFT 44
#define CACHE_OWNER_RO_ST_SHIFT                                                 \
  (CACHE_OWNER_MT_SHIFT + CACHE_OWNER_MT_BITS) /* 58 */
#define CACHE_OWNER_RW_ST_SHIFT                                                 \
  (CACHE_OWNER_RO_ST_SHIFT + CACHE_OWNER_ST_BITS) /* 60 */
#define CACHE_OWNER_OW_SHIFT                                                    \
  (CACHE_OWNER_RW_ST_SHIFT + CACHE_OWNER_ST_BITS) /* 62 */

#define CACHE_OWNER_RC_MASK ((uint64_t)((1ULL << CACHE_OWNER_RC_BITS) - 1))
#define CACHE_OWNER_WC_MASK ((uint64_t)((1ULL << CACHE_OWNER_WC_BITS) - 1))
#define CACHE_OWNER_MT_MASK ((uint64_t)((1ULL << CACHE_OWNER_MT_BITS) - 1))
#define CACHE_OWNER_ST_MASK ((uint64_t)0x3ULL)
#define CACHE_OWNER_OW_MASK ((uint64_t)0x1ULL)

/* Getters. */
#define CACHE_RO_CNT(s)                                                        \
  ((uint32_t)(((s) >> CACHE_OWNER_RC_SHIFT) & CACHE_OWNER_RC_MASK))
#define CACHE_RW_CNT(s)                                                        \
  ((uint32_t)(((s) >> CACHE_OWNER_WC_SHIFT) & CACHE_OWNER_WC_MASK))
#define CACHE_MIGRATE_TARGET(s)                                                \
  ((uint32_t)(((s) >> CACHE_OWNER_MT_SHIFT) & CACHE_OWNER_MT_MASK))
#define CACHE_RO_ST(s)                                                         \
  ((uint32_t)(((s) >> CACHE_OWNER_RO_ST_SHIFT) & CACHE_OWNER_ST_MASK))
#define CACHE_RW_ST(s)                                                         \
  ((uint32_t)(((s) >> CACHE_OWNER_RW_ST_SHIFT) & CACHE_OWNER_ST_MASK))
#define CACHE_OWNER(s)                                                         \
  ((uint32_t)(((s) >> CACHE_OWNER_OW_SHIFT) & CACHE_OWNER_OW_MASK))

/* ro_granted flag — bit 63.  The home counts each read request it takes in
 * until one RO_RETURN gives the count back.  While ro_st holds a read grant
 * (GRANT or GRANT_PURGE) the bit says the grant came by DELIVER(RO), so this
 * rank owes that one RO_RETURN, which the transition that takes ro_st back
 * to IDLE pays: the zero edge of a grant marked for return, or a recall that
 * retires a resting grant.  The block's destroy closes the debt the other
 * way: its notice's step (CACHE_OP_NOTICE) takes a granted ro_st back to
 * IDLE with no RO_RETURN, and the notice's answer reports it cancelled.
 * Each of these is a CAS on this word from a granted state with the bit to
 * IDLE without it, so the first to commit closes the debt and the others
 * find none.  While ro_st is REQ it is a recall that overtook the request's
 * answer: a read DELIVER consumes it by committing the grant marked for
 * return, or by returning at once a grant that found no reader, and every
 * other closer of the request (the answer this rank gives its own request as
 * the owner, which sends the RO_RETURN itself, and GONE) clears it.  A read
 * served by the write grant or the resident copy is counted nowhere but rc
 * and touches neither ro_st nor this bit.  A rank has one read request out
 * at a time, so a single bit suffices. */
#define CACHE_OWNER_GRANTED_SHIFT 63
#define CACHE_OWNER_LEASED_MASK ((uint64_t)1ULL << CACHE_OWNER_GRANTED_SHIFT)
#define CACHE_GRANTED(s) (((s) & CACHE_OWNER_LEASED_MASK) != 0u)

#define CACHE_OWED_SHIFT 43
#define CACHE_OWED_BIT ((uint64_t)1ULL << CACHE_OWED_SHIFT)
#define CACHE_OWED(s) ((uint32_t)(((s) >> CACHE_OWED_SHIFT) & 0x1ULL))

/* Constructor (all fields). */
#define CACHE_MAKE(rws, ros, wc, rc)                                           \
  CACHE_MAKE_FULL(0u, (rws), (ros), ARTS_EXCL_NO_TARGET, (wc), (rc))

/* CACHE_MAKE_FULL: full constructor including owner-bit and migrate_target. */
#define CACHE_MAKE_FULL(own, rws, ros, mt, wc, rc)                             \
  (((uint64_t)((own) & CACHE_OWNER_OW_MASK) << CACHE_OWNER_OW_SHIFT) |           \
   ((uint64_t)((rws) & CACHE_OWNER_ST_MASK) << CACHE_OWNER_RW_ST_SHIFT) |        \
   ((uint64_t)((ros) & CACHE_OWNER_ST_MASK) << CACHE_OWNER_RO_ST_SHIFT) |        \
   ((uint64_t)((mt) & CACHE_OWNER_MT_MASK) << CACHE_OWNER_MT_SHIFT) |            \
   ((uint64_t)((wc) & CACHE_OWNER_WC_MASK) << CACHE_OWNER_WC_SHIFT) |            \
   ((uint64_t)((rc) & CACHE_OWNER_RC_MASK) << CACHE_OWNER_RC_SHIFT))

/* Sentinel for "no pending migration target". */
#define ARTS_EXCL_NO_TARGET                                                    \
  ((uint32_t)((1u << CACHE_OWNER_MT_BITS) - 1)) /* 0x3FFF */
static_assert(ARTS_RANK_LIMIT <= ARTS_EXCL_NO_TARGET,
              "migrate_target holds every rank below its sentinel");

/* The fields in place, for the arbiter's transitions of the word.  The
 * sentinel target is the field's every bit. */
#define CACHE_OWNER_BIT (CACHE_OWNER_OW_MASK << CACHE_OWNER_OW_SHIFT)
#define CACHE_RW_ST_AT(st) ((uint64_t)(st) << CACHE_OWNER_RW_ST_SHIFT)
#define CACHE_RO_ST_AT(st) ((uint64_t)(st) << CACHE_OWNER_RO_ST_SHIFT)
#define CACHE_RW_ST_FIELD CACHE_RW_ST_AT(CACHE_OWNER_ST_MASK)
#define CACHE_RO_ST_FIELD CACHE_RO_ST_AT(CACHE_OWNER_ST_MASK)
#define CACHE_MIGRATE_TARGET_FIELD (CACHE_OWNER_MT_MASK << CACHE_OWNER_MT_SHIFT)
#define CACHE_RW_CNT_ONE ((uint64_t)1ULL << CACHE_OWNER_WC_SHIFT)
#define CACHE_RW_CNT_FIELD (CACHE_OWNER_WC_MASK << CACHE_OWNER_WC_SHIFT)
#define CACHE_RO_CNT_ONE ((uint64_t)1ULL << CACHE_OWNER_RC_SHIFT)
#define CACHE_RO_CNT_FIELD (CACHE_OWNER_RC_MASK << CACHE_OWNER_RC_SHIFT)
static_assert((CACHE_OWED_BIT &
               (CACHE_OWNER_LEASED_MASK | CACHE_OWNER_BIT | CACHE_RW_ST_FIELD |
                CACHE_RO_ST_FIELD | CACHE_MIGRATE_TARGET_FIELD |
                CACHE_RW_CNT_FIELD | CACHE_RO_CNT_FIELD)) == 0u,
              "owed takes a spare bit of the word");
#endif                                         /* ARTS_RETENTION_RETAIN */

/* ── PURGE home lock_state ───────────────────────────────────────────────
 * (layout below)
 *
 * teardown records that a destroy arrived for a DB whose lock this home still
 * holds on someone's behalf.  It rides in the state word so that marking the
 * destroy and observing whether anyone still holds commit in ONE atom: the
 * destroy and the last release then race a single CAS instead of a flag and a
 * count that can each miss the other.  Whoever reaches the zero edge performs
 * the teardown, so the home outlives every release owed to it — which is what
 * lets the release itself be fire-and-forget.  The mark with both counts at
 * zero is the torn-down word, which no later transition leaves: it counts and
 * grants no acquire.
 *
 * state_bit is meaningful only when w>0 && r>0:
 *   EXCL_PHASE_BIT_RW (0) = RW phase held / RO waiters queued
 *   EXCL_PHASE_BIT_RO (1) = RO phase held / RW waiters queued
 * When w==0 || r==0 the state_bit is normalized to 0. */
#ifdef ARTS_RETENTION_PURGE
/* Layout: [ teardown:1 (63) | state_bit:1 (62) | spare:18 (61..44) |
 *           w:22 (43..22) | r:22 (21..0) ]
 * w and r count the write and read requests the home has taken in whose turn
 * has not come back.  A rank has one request out per axis, and a count runs
 * ahead of the ranks only by releases still on their way, so each count
 * holds one request of each of ARTS_RANK_LIMIT ranks. */
#define EXCL_STATE_R_BITS 22
#define EXCL_STATE_W_BITS 22
#define EXCL_STATE_R_MASK ((uint64_t)0x3fffffULL)
#define EXCL_STATE_W_MASK ((uint64_t)0x3fffffULL)
static_assert(EXCL_STATE_R_MASK >= ARTS_RANK_LIMIT &&
                  EXCL_STATE_W_MASK >= ARTS_RANK_LIMIT,
              "each count holds one request per rank");
#define EXCL_STATE_R(s) ((uint32_t)((s) & EXCL_STATE_R_MASK))
#define EXCL_STATE_W(s)                                                        \
  ((uint32_t)(((s) >> EXCL_STATE_R_BITS) & EXCL_STATE_W_MASK))
#define EXCL_STATE_BIT_SHIFT 62
#define EXCL_STATE_BIT(s) ((uint32_t)(((s) >> EXCL_STATE_BIT_SHIFT) & 0x1ULL))
#define EXCL_STATE_TEARDOWN_SHIFT 63
#define EXCL_STATE_TEARDOWN(s)                                                 \
  ((uint32_t)(((s) >> EXCL_STATE_TEARDOWN_SHIFT) & 0x1ULL))
#define LOCK_MAKE_STATE_TD(td, bit, w, r)                                      \
  (((uint64_t)((td) & 0x1ULL) << EXCL_STATE_TEARDOWN_SHIFT) |                  \
   ((uint64_t)((bit) & 0x1ULL) << EXCL_STATE_BIT_SHIFT) |                      \
   (((uint64_t)(w) & EXCL_STATE_W_MASK) << EXCL_STATE_R_BITS) |                \
   ((uint64_t)(r) & EXCL_STATE_R_MASK))
#define LOCK_MAKE_STATE(bit, w, r) LOCK_MAKE_STATE_TD(0u, bit, w, r)
#define EXCL_PHASE_BIT_RW 0u
#define EXCL_PHASE_BIT_RO 1u
/* The fields in place, for the arbiter's transitions of the word. */
#define EXCL_STATE_TEARDOWN_BIT ((uint64_t)1ULL << EXCL_STATE_TEARDOWN_SHIFT)
#define EXCL_STATE_PHASE_BIT ((uint64_t)1ULL << EXCL_STATE_BIT_SHIFT)
#define EXCL_STATE_W_ONE ((uint64_t)1ULL << EXCL_STATE_R_BITS)
#define EXCL_STATE_W_FIELD (EXCL_STATE_W_MASK << EXCL_STATE_R_BITS)
#define EXCL_STATE_R_ONE ((uint64_t)1ULL)
#define EXCL_STATE_R_FIELD EXCL_STATE_R_MASK
#endif /* ARTS_RETENTION_PURGE */

/* ── RETAIN home lock_state ────────────────────────────────────────────────
 * Layout (MSB→LSB): [ phase:2 (63..62) | owner:14 (61..48) |
 *                     w:24 (47..24) | r:24 (23..0) ]
 * (= 2+14+24+24 = 64 bits, no spare)
 *
 *   phase  ∈ {IDLE=0, RW=1, RO=2, MARKED=3} — current arbitration phase.
 *   owner  = rank of the current data-owning node.
 *            Packing owner here lets CONFIRM set owner+w--+phase in ONE CAS.
 *   w      = count of RW requests whose migration the home has not yet
 *            confirmed (the one migrating plus the queued ones); CONFIRM
 *            drops it, so an owner whose turn is confirmed is not counted.
 *   r      = the read requests the home has taken in whose RO_RETURN has not
 *            come back (held through a write phase, forwarded, or answered by
 *            the owner itself); the RO→RW flip fires at r==0.  r may
 *            transiently exceed the number of distinct reader ranks under
 *            network reorder (commutative ±1 accounting tolerates this).
 *
 * MARKED is the phase the block's destroy sets (EXCL_OP_TEARDOWN) on a word
 * not marked and no row clears; owner, w and r keep their meaning, and no row
 * reads the phase the word held before.  A marked word admits exactly its
 * counting steps, none of which moves the phase or decides an action:
 * EXCL_OP_RO_RET takes one from r for a read grant's return, EXCL_OP_RO_CANCEL
 * for a grant the notice cancelled or a read request held at the home that a
 * frame answers GONE, and EXCL_OP_CONFIRM takes one from w and writes the
 * owner.  An acquire leaves it unchanged, neither counted nor
 * served: a read request there is answered GONE, and a write request there
 * ends the run; a second destroy ends it at its round's begin, before any
 * row of the word.  No row raises a marked word's counts,
 * so at most one counting step takes it to w == 0 && r == 0
 * (lock_owner_zero_counts, arbiters.c), and that step retires the home: the
 * home stays installed, and every message by token that a count names finds
 * it, until its last count is answered.  The destroy round begins before the
 * mark's CAS, with a unit for that retire, so a counting step that retires
 * the home finds the round open and consumes the unit after the retire. */
#ifdef ARTS_RETENTION_RETAIN
#define EXCL_STATE_R_BITS 24
#define EXCL_STATE_W_BITS 24
#define EXCL_STATE_OWNER_BITS 14 /* a rank */
#define EXCL_STATE_PHASE_BITS 2

#define EXCL_STATE_R_SHIFT 0
#define EXCL_STATE_W_SHIFT (EXCL_STATE_R_SHIFT + EXCL_STATE_R_BITS)     /* 24 */
#define EXCL_STATE_OWNER_SHIFT (EXCL_STATE_W_SHIFT + EXCL_STATE_W_BITS) /* 48 */
#define EXCL_STATE_PHASE_SHIFT                                                  \
  (EXCL_STATE_OWNER_SHIFT + EXCL_STATE_OWNER_BITS) /* 62 */

#define EXCL_STATE_R_MASK ((uint64_t)((1ULL << EXCL_STATE_R_BITS) - 1))
#define EXCL_STATE_W_MASK ((uint64_t)((1ULL << EXCL_STATE_W_BITS) - 1))
#define EXCL_STATE_OWNER_MASK ((uint64_t)((1ULL << EXCL_STATE_OWNER_BITS) - 1))
#define EXCL_STATE_PHASE_MASK ((uint64_t)0x3ULL)
static_assert(EXCL_STATE_OWNER_MASK >= ARTS_RANK_LIMIT - 1u,
              "owner holds every rank");
static_assert(EXCL_STATE_R_MASK >= ARTS_RANK_LIMIT &&
                  EXCL_STATE_W_MASK >= ARTS_RANK_LIMIT,
              "each count holds one request per rank");

/* Phase constants. */
#define EXCL_PHASE_IDLE 0u
#define EXCL_PHASE_RW 1u
#define EXCL_PHASE_RO 2u
#define EXCL_PHASE_MARKED 3u

/* Getters. */
#define LOCK_R(s) ((uint32_t)(((s) >> EXCL_STATE_R_SHIFT) & EXCL_STATE_R_MASK))
#define LOCK_W(s) ((uint32_t)(((s) >> EXCL_STATE_W_SHIFT) & EXCL_STATE_W_MASK))
#define LOCK_OWNER(s)                                                          \
  ((uint32_t)(((s) >> EXCL_STATE_OWNER_SHIFT) & EXCL_STATE_OWNER_MASK))
#define LOCK_PHASE(s)                                                          \
  ((uint32_t)(((s) >> EXCL_STATE_PHASE_SHIFT) & EXCL_STATE_PHASE_MASK))

/* Constructor. */
#define LOCK_MAKE(phase, owner, w, r)                                          \
  (((uint64_t)((phase) & EXCL_STATE_PHASE_MASK) << EXCL_STATE_PHASE_SHIFT) |     \
   ((uint64_t)((owner) & EXCL_STATE_OWNER_MASK) << EXCL_STATE_OWNER_SHIFT) |     \
   ((uint64_t)((w) & EXCL_STATE_W_MASK) << EXCL_STATE_W_SHIFT) |                 \
   ((uint64_t)((r) & EXCL_STATE_R_MASK) << EXCL_STATE_R_SHIFT))

/* The fields in place, for the arbiter's transitions of the word. */
#define EXCL_STATE_PHASE_AT(p) ((uint64_t)(p) << EXCL_STATE_PHASE_SHIFT)
#define EXCL_STATE_PHASE_FIELD EXCL_STATE_PHASE_AT(EXCL_STATE_PHASE_MASK)
#define EXCL_STATE_OWNER_FIELD (EXCL_STATE_OWNER_MASK << EXCL_STATE_OWNER_SHIFT)
#define EXCL_STATE_W_ONE ((uint64_t)1ULL << EXCL_STATE_W_SHIFT)
#define EXCL_STATE_R_ONE ((uint64_t)1ULL << EXCL_STATE_R_SHIFT)
#define EXCL_STATE_R_FIELD (EXCL_STATE_R_MASK << EXCL_STATE_R_SHIFT)
#endif /* ARTS_RETENTION_RETAIN */

/* ── home lock_state transition ops + grant codes (PURGE) ────────────────
 * excl_compute_next(cur, op, &grant) is the home arbiter, a pure function of
 * the single lock_state word run inside a CAS-retry loop (arbiters.c, which
 * the retention's unit includes).  The acquire and release handlers run
 * the SAME arbiter locally when home == self: a local hit runs the handler
 * logic directly, with no wire round.
 */
#ifdef ARTS_RETENTION_PURGE
#define EXCL_OP_RW_ACQ 0
#define EXCL_OP_RO_ACQ 1
#define EXCL_OP_RW_REL 2
#define EXCL_OP_RO_REL 3
#define EXCL_OP_TEARDOWN 4 /* a destroy arrived; tear down at the zero edge */
#define LOCK_GRANT_NONE 0
#define LOCK_GRANT_ONE_RW 1
#define LOCK_GRANT_ALL_RO 2
/* Not a grant: the committer of this transition owns the DB's teardown.  At
 * most one transition per DB ever returns it. */
#define LOCK_GRANT_DESTROY 3
#endif /* ARTS_RETENTION_PURGE */

/* ── home lock_state transition ops + action codes (RETAIN) ────────────────
 * lock_owner_compute_next(cur, op, new_owner, &action) is the RETAIN home
 * arbiter (arbiters.c), with PURGE's CAS-retry pattern.  new_owner is read
 * only by EXCL_OP_CONFIRM (sets owner in the same word as w--/phase).  The
 * FORWARD recipient is LOCK_OWNER() of the returned word; the migrate target
 * and the served reader(s) are resolved by the caller from rw_waiters /
 * ro_waiters (a pure arbiter cannot peek the queues). */
#ifdef ARTS_RETENTION_RETAIN
#define EXCL_OP_RW_ACQ 0
#define EXCL_OP_RO_ACQ 1
#define EXCL_OP_CONFIRM 2 /* new owner confirms migration complete */
#define EXCL_OP_RO_RET 3  /* reader returns RO (r--) */
/* The destroy's mark: a word not marked takes phase MARKED (owner, w and r
 * kept); a marked word is left as it is. */
#define EXCL_OP_TEARDOWN 4
/* r-- on a marked word: a read grant its notice cancelled, or a read request
 * held at the home that its frame answered GONE; a word not marked is left
 * as it is. */
#define EXCL_OP_RO_CANCEL 5

#define EXCL_ACTION_NONE 0
#define EXCL_ACTION_FORWARD_MIGRATE                                            \
  1 /* home→owner: FORWARD(migrate→target)                                 \
     */
#define EXCL_ACTION_FORWARD_SERVE_ONE                                          \
  2 /* home→owner: FORWARD(serve→1 reader) */
#define EXCL_ACTION_FORWARD_SERVE_ALL                                          \
  3 /* home→owner: FORWARD(serve→held RO)                                  \
     */
#endif /* ARTS_RETENTION_RETAIN */

/* ── cache_state transition ops + actions (PURGE) ────────────────────────
 * cache_compute_next(cur, op, &action) (arbiters.c) is the cache-side
 * analogue of the home's excl_compute_next: a pure function of the current
 * word, run inside a CAS-retry loop.  The ACQ_* ops carry the count++ AND the
 * request/join decision inside the one CAS; the REL_* ops carry the count--
 * inside the CAS (the decrement and the 0-edge state change must be atomic
 * together); a read grant decides between serving and returning in the CAS
 * that closes its request.  See arbiters.c for the invariants this
 * single-atom shape upholds. */
#ifdef ARTS_RETENTION_PURGE
#define CACHE_OP_ACQ_RW 0
#define CACHE_OP_ACQ_RO 1
#define CACHE_OP_GRANT_RW 2
#define CACHE_OP_GRANT_RO 3
#define CACHE_OP_REL_RW 4
#define CACHE_OP_REL_RO 5
/* The destroy's notice, after the cache's retire: records owed when the read
 * request is out. */
#define CACHE_OP_NOTICE 10
/* GONE: the read request found no block; it closes the request. */
#define CACHE_OP_GONE 11

#define CACHE_ACT_NONE 0
#define CACHE_ACT_SELF_SERVE 1 /* a grant is held: serve the dep directly */
#define CACHE_ACT_SEND_RW 2    /* opened the RW request: park, then send */
#define CACHE_ACT_SEND_RO 3    /* opened the RO request: park, then send */
#define CACHE_ACT_PARK 4       /* its axis's request is out: park on it */
/* Write permission arrived (a write grant): serve rw_pending, then the
 * readers parked on the read request, holders now under the write turn. */
#define CACHE_ACT_DRAIN_RW 5
#define CACHE_ACT_DRAIN_RO 6 /* RO grant: serve ro_pending */
/* Send RW RELEASE (with the payload, unless it rests in the CXL store). */
#define CACHE_ACT_REL_RW 7
/* Send RO RELEASE (notify): the read grant goes back, at its last holder's
 * release or at once when it found no reader. */
#define CACHE_ACT_REL_RO 8
/* A grant that answers no request this rank has out, a read grant at a cache
 * whose destroy's answer is owed, a GONE for no read request out, a second
 * notice, or a count that would pass its field: the commit site raises it.
 * The arbiter leaves the word unchanged. */
#define CACHE_ACT_LATE 10
/* The notice recorded owed: the read request's closer answers it. */
#define CACHE_ACT_DEFER 12
/* GONE closed the read request with owed in its pre-image: the closer sends
 * the destroy's answer. */
#define CACHE_ACT_RETIRED 13
/* GONE closed the read request with no answer owed. */
#define CACHE_ACT_GONE 14
#endif /* ARTS_RETENTION_PURGE */

/* ── cache_state transition ops + actions (RETAIN) ─────────────────────────
 * cache_owner_compute_next(cur, op, &action) is the RETAIN owner-cache
 * arbiter (arbiters.c). */
#ifdef ARTS_RETENTION_RETAIN
#define CACHE_OP_ACQ_RW 0
#define CACHE_OP_ACQ_RO 1
/* A migration's DELIVER answered this rank's write request: the bytes are
 * resident here with the write permission, and the readers parked on the
 * read request, if it is out, are holders under the owner bit from this
 * transition on. */
#define CACHE_OP_GRANT_RW 2
/* A read DELIVER answered this rank's read request; MARKED when the home
 * issued the grant marked for return. */
#define CACHE_OP_GRANT_RO 3
#define CACHE_OP_REL_RW 4 /* local RW release: wc-- + 0-edge → migrate/noop */
#define CACHE_OP_REL_RO 5 /* local RO release: rc-- */
#define CACHE_OP_GRANT_RO_MARKED 7
/* The home forwarded this rank, the owner, its own read request: the
 * request's answer, given here from the resident bytes. */
#define CACHE_OP_OWN_RO 8
/* The destroy's notice, after the cache's retire (on the home rank, the
 * destroy's own step on the home rank's cache): a read grant, in either
 * granted state and whatever its reader count, returns to IDLE with its
 * ro_granted; a read request out records owed; an idle read axis is left as
 * it is.  A granted state without ro_granted, and owed already recorded, are
 * refused. */
#define CACHE_OP_NOTICE 10
/* GONE: the read request found no block; it closes the request, owed and an
 * early token with it. */
#define CACHE_OP_GONE 11
/* The forwards that serve another rank or migrate the block do not transit
 * the arbiter: arts_handler_db_excl_forward installs migrate_target or pushes
 * ro_serve itself (the target is not a pure-function output). */

/* Values are aligned with the PURGE block above so that a name shared by both
 * retentions also shares its number, and the acquire actions carry PURGE's
 * contract: a SELF_SERVE acquire never parks, and a SEND_* or PARK acquire
 * pushes its waiter after the CAS that counted it. */
#define CACHE_ACT_NONE 0
#define CACHE_ACT_SELF_SERVE 1 /* a grant or the resident copy serves the dep */
#define CACHE_ACT_SEND_RW 2    /* opened the RW request: park, then send */
#define CACHE_ACT_SEND_RO 3    /* opened the RO request: park, then send */
#define CACHE_ACT_PARK 4       /* its axis's request is out: park on it */
/* The transition makes this rank serve writes and reads (a migration's
 * DELIVER): serve rw_pending, then the readers parked on the read request,
 * holders now under the owner bit. */
#define CACHE_ACT_DRAIN_RW 5
/* A read grant found readers parked on its request: serve them. */
#define CACHE_ACT_DRAIN_RO 6
/* The rc zero edge was reached; or a read grant that found no reader and
 * owes its return at once closed the request in its CAS. */
#define CACHE_ACT_REL_RO 8
#define CACHE_ACT_MIGRATE 9  /* wc 0-edge + migrate_target set: send DELIVER */
/* A transition for no request this rank has out, a count that would pass its
 * field, a read grant at a rank that holds the write grant or the bytes, a
 * cancel of a read grant without ro_granted, or a second notice: the commit
 * site raises it.  The arbiter leaves the word unchanged. */
#define CACHE_ACT_LATE 10
/* The notice took a read grant and its ro_granted to IDLE. */
#define CACHE_ACT_CANCELLED 11
/* The notice recorded owed: the read request's closer answers it. */
#define CACHE_ACT_DEFER 12
/* A closer of the read request found owed in its pre-image: it closed the
 * request, admitting nothing, and sends the destroy's answer. */
#define CACHE_ACT_RETIRED 13
/* GONE closed the read request with no answer owed. */
#define CACHE_ACT_GONE 14

/* At a release CACHE_ACT_REL_RO marks the edge, NOT the wire send.  Whether a
 * RO_RETURN goes out is derived from the COMMITTED transition by the caller —
 * ro_st(cur) in {GRANT, GRANT_PURGE} && ro_st(next) == IDLE — because that
 * CAS is the exactly-once token and a concurrent recall must not be able to
 * make two sites send for one grant.  Under RETAIN the edge may relinquish
 * (GRANT_PURGE) or retain (GRANT); the engine must be driven either way. */
#endif /* ARTS_RETENTION_RETAIN */

/* Pending waiter (parked EDT dep slot) used in both ro_pending and rw_pending.
 * Same shape as VAL's RW waiter for consistency. */
struct arts_db_excl_waiter_s {
  arts_lf_link_t link; /* FIRST — required by arts_lf_stack_t */
  struct arts_edt_s *edt;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  unsigned int slot;
};
static_assert(offsetof(struct arts_db_excl_waiter_s, link) == 0,
              "a stack's link is its node's first member");
ARTS_DEP_WAITER_LAYOUT(struct arts_db_excl_waiter_s);

/* A read request queued on the home's ro_waiters.  Written before the push
 * that publishes it, read and freed by the frame whose drain took it (or by
 * the home's teardown). */
struct arts_lock_ro_node_s {
  arts_lf_link_t link; /* FIRST */
  unsigned int rank;
  struct arts_rdzv_landing_s rdzv; /* the requester's grant/serve landing */
  uint64_t token;                  /* the requester's answer token */
};

#if defined(ARTS_RETENTION_PURGE) && !defined(ARTS_USE_CXL)
/* A landing whose txid word decides it, carrying addr and key to the thread
 * whose acquire on txid reads the release that stored them (its protocol is
 * the member's, below). */
struct arts_excl_pub_landing_s {
  _Atomic(uint64_t) addr;
  _Atomic(uint64_t) key;
  _Atomic(uint64_t) txid;
};
#endif

/* Per-rank DB cache for the EXCL protocol.  PURGE and RETAIN share every
 * member but these: RETAIN adds ro_serve (the reader ranks the owner serves
 * during the RO phase), the migration landing and tokens and the read
 * grant's home token; PURGE adds, in rank memory, the home's publish landing
 * and the continuation of a release that found none, or, in a CXL build, the
 * block's store slot. */
struct arts_db_cache_s {
  /* This rank's coherence word (CACHE_* above).  After its init every write
   * is a CAS, and every RMW is acq_rel: it releases what its thread wrote
   * before it (installed or fetched bytes, migrate_rdzv, the descriptor's
   * notice_home_token, a holder's accesses to the block) to the
   * thread whose later RMW or acquire load of the word reads it.  An acquirer
   * that serves itself on the word sees the bytes, and the zero-edge actor
   * that ships, purges or returns them is ordered after every holder. */
  _Atomic(uint64_t) cache_state;
#if defined(ARTS_RETENTION_PURGE) && !defined(ARTS_USE_CXL)
  /* The continuation of a write release on this rank that found no landing
   * in the home's copy (its hold never received a grant, the turn a create on
   * this rank seeded, and the create's credit answer had not come): the
   * buffer reference its PUT is posted from, NULL while
   * none is registered.  Stored with release by that release, after the count
   * on this descriptor it takes for the continuation and before its announce
   * leaves; taken by an acquire exchange by the CTS's handler, which reads the
   * buffer after it (arts_handler_db_excl_cts).  One is registered at a time:
   * every later turn on this rank starts with a grant, which the home sends
   * only after the commit the handler sends after its exchange. */
  _Atomic(arts_shared_ptr_t) announce_source;
#endif
  /* Single stable backing store: allocated once (first grant/create), written
   * in place by arts_db_buf_write_inplace on every later grant/publish, freed
   * only at destroy.  The address never moves, so DBs holding internal
   * self-pointers stay valid.  Under RETAIN, data stays with the owner; the
   * home-rank cache.buffer is unused by the coherence path.  Orders: a
   * slot's (arts_shared_slot_t, shared.h), whose release publishes the
   * buffer once; the bytes a grant or publish writes in place reach a holder
   * through cache_state's CAS that admits it (above), never through the
   * slot. */
  _Atomic(arts_shared_slot_t) buffer;
  arts_lf_stack_t ro_pending; /* parked RO EDT waiters on this rank */
  arts_lf_stack_t rw_pending; /* parked RW EDT waiters on this rank */
#ifdef ARTS_RETENTION_RETAIN
  /* Reader ranks the owner must serve during the RO phase.  Home pushes via
   * FORWARD; the owner drains (DELIVER copy to each reader) when wc reaches 0.
   * This list cannot be packed into the single cache_state word. */
  arts_lf_stack_t ro_serve;
  /* The pending migrate target's landing (its stable buffer) and the two
   * tokens its DELIVER carries (the target's request's and the home's),
   * written by the FORWARD(migrate) handler BEFORE the CAS that publishes
   * migrate_target (single in-flight migration per owner — home serializes by
   * CONFIRM), read by whichever actor ships the DELIVER on the wc 0-edge, or
   * grants the write turn here when the target is this rank. */
  struct arts_rdzv_landing_s migrate_rdzv;
  uint64_t migrate_token;
  uint64_t migrate_home_token;
  /* The home's token for the read grant this rank holds, which its RO_RETURN
   * echoes; only the home turns it into a pointer.  Stored relaxed by the
   * read DELIVER's commit before the CAS that publishes the grant (0 at
   * cache init, before the cache is published); loaded relaxed by a sender
   * of the grant's RO_RETURN (a recall's retire, the zero edge of a marked
   * grant) after its CAS that took the granted state with its debt, which
   * reads from that commit's release sequence.  Every value written is the
   * block's one home descriptor, so a later grant's store racing an earlier
   * sender's load writes the same value: the field is atomic only so that
   * this race is defined. */
  _Atomic(uint64_t) ro_home_token;
#elif !defined(ARTS_USE_CXL)
  /* The home's publish landing for this rank's write turn (advertised in
   * the write grant, 1:1 with the release that ends the turn), the txid
   * deciding: 0 is no landing.  The grant's commit stores addr and key
   * relaxed and then txid with release, before the CAS that admits the
   * turn's writers; the turn a create on this rank seeded, which no grant
   * starts, finds the landing a create's credit answer stored, addr and key
   * relaxed and then txid by a compare-and-swap from 0 (release), or none.
   * The release at the turn's zero edge takes txid by an acquire exchange
   * for 0 and, on a landing, reads addr and key relaxed after it.  Every
   * writer names the home's one stable buffer, and a credit that lands after
   * that release is overwritten by the next turn's grant before any writer
   * of that turn runs. */
  struct arts_excl_pub_landing_s home_pub_rdzv;
#endif
  arts_guid_t db_guid;
  /* The block's exact size once learned, 0 until then; relaxed throughout
   * (see the VAL layout and arts_db_cache_learn_size). */
  _Atomic(uint64_t) db_size;
#ifdef ARTS_USE_CXL
  /* The block's slot in the CXL store between turns.  Recorded by a CAS from
   * 0, once per block per rank — by the create that made it, or by the first
   * grant that names it — read by both funnels, and cleared only on a cache
   * that was never published.  Only its own value: the slot's bytes move by
   * the store's flushes at the ownership edges, which the cache word
   * orders. */
  _Atomic(uint64_t) cxl_addr;
#endif
  /* 1 until a buffer has been installed, 0 after: stored 0 with release
   * after the slot's install and read with acquire at the fast exit (see the
   * VAL layout). */
  _Atomic(uint8_t) payload_pending;
#if defined(ARTS_RETENTION_PURGE) && !defined(ARTS_USE_CXL)
  /* A create of this block on another rank's home owes this rank's
   * descriptor its credit answer (MSG_DB_CREATE_RETURN): 1 from the
   * creator's private build until the answer's exchange to 0, which drops
   * the count the creator took for it.  Relaxed: the count orders the
   * descriptor, and the teardown's sweep reads it after every thread
   * stopped, to drop that count for an answer the end cut. */
  _Atomic(uint8_t) credit_owed;
#endif
};

#ifdef ARTS_USE_CXL
/* The arm's own observables: one read of the block's slot and one write back
 * per turn.  Statistics, relaxed throughout: only their own value.  Read only
 * by tests — the counter subsystem is compiled out by the tree's counters-off
 * default, and a counter-based oracle would change what the whole suite runs
 * under. */
extern _Atomic(uint64_t) arts_cxl_fetches;
extern _Atomic(uint64_t) arts_cxl_purges;
#endif

/** Internal DataBlock descriptor (EXCL protocol).
 *
 *  The per-rank coherence cache (struct arts_db_cache_s) is embedded by value
 *  as the FIRST member: the cb object the route_table wraps is the db_s, and
 *  cache-to-db_s recovery is a zero-cost cast.  Non-home ranks allocate a
 *  cache-only footprint (arts_db_cache_stub_size() = offsetof(lock_state))
 *  that includes home_initialized and notice_home_token but omits the
 *  home-directory fields. */
struct arts_db_s {
  struct arts_db_cache_s
      cache;               /**< FIRST — coherence state (embedded by value). */
  arts_db_types_t db_type; /**< Storage subtype; in bounds on cache stubs. */
  bool home_initialized; /**< One-shot init sentinel (arts_db_home_init). */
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
  /* The home token of the destroy round whose answer owed (cache_state)
   * defers: written by the notice after the cache's retire (under RETAIN on
   * the home rank, by the destroy's frame for the home rank's own cache) and
   * before its step on cache_state, read by the closer whose CAS finds owed.
   * Plain, ordered by cache_state: a descriptor is told of its destroy once.
   * Inside the cache-only stub, which is all a notified rank holds. */
  uint64_t notice_home_token;
  /* Home-directory fields — present only on the GUID home rank.  Cache-only
   * stubs (arts_db_cache_stub_size()) end at lock_state (the first home field),
   * so they include every member above but omit every home-arm field. */
  /* The home's arbitration word (layouts above).  After its init every
   * write is an acq_rel CAS of the arbiter, so each transition reads the one
   * before it: the committer of a transition that pops, peeks or drains a
   * waiter queue is ordered after every requester whose count it read, and
   * sees what that requester queued before its own CAS. */
  _Atomic(uint64_t) lock_state;
  struct arts_home_grantreq_queue_s rw_waiters; /* Vyukov MPSC, pop-one */
  arts_lf_stack_t ro_waiters;                  /* Treiber, XCHG drain */
  /* destroy fan-out roster; the bit of a creator on another rank that holds
   * the block is set at home init, every other by arts_rank_bitset_note */
  struct arts_rank_bitset_s cached_ranks;
#ifdef ARTS_RETENTION_RETAIN
  /* Recall roster: ranks that have issued a RO request since the last drain.
   * Its OWN bitset — cached_ranks is the monotone destroy set and is written by
   * RW requesters too.  Set with fetch_or BEFORE the requester's lock_state CAS
   * (the ordering that makes "untagged implies recalled" hold) and drained by
   * an exchange after the CAS that takes w 0->1; the lock_state RMW chain
   * between the two CASes carries the bit to the drain.  The set must stay a
   * fetch_or: a test-then-store fast path could skip the store on a stale read
   * of a bit a drain has already taken. */
  struct arts_rank_bitset_s ro_retainers;
#endif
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

#ifdef ARTS_RETENTION_PURGE
/* The home teardown (the destroy round's begin, then the home's retire, the
 * route slot's return, then the round over every rank that ever cached it,
 * coherence.h), called by the one transition that leaves lock_state marked
 * with nothing counted (the destroy or the last release). */
void arts_excl_home_teardown(struct arts_db_s *db, arts_guid_t db_guid);
#endif

#ifdef ARTS_RETENTION_RETAIN
/* The destroy's step on this rank's cache word (CACHE_OP_NOTICE), after the
 * cache's retire at a notified rank, and on the home rank by the destroy's
 * frame after the mark, under the unit it charged for the home rank's own
 * request.  It stores home_token in the descriptor, then decides in one step:
 * a read grant goes back to IDLE with its debt (*cancelled = 1, which the
 * answer reports); a read request out takes owed by a CAS, which the closer
 * of that request finds in its own CAS's pre-image and answers (true: the
 * answer and the token are the closer's); an idle read axis is left as it is
 * (false, *cancelled = 0).  A second notice, and a granted state without its
 * debt, are fatal. */
bool arts_excl_notice_step(struct arts_db_s *db, uint64_t home_token,
                           uint32_t *cancelled);
/* The notice's own step after its answer, at a notified rank: each read the
 * home forwarded here that ro_serve still holds is answered GONE, from the
 * node's own fields, and its count at the home returned by the node's home
 * token. */
void arts_excl_notice_serves(struct arts_db_s *db);
/* An answer's step on r for the read grant its notice cancelled
 * (EXCL_OP_RO_CANCEL on the marked word), under the unit the answer has yet
 * to consume; the step that takes the marked word to zero counts retires the
 * home and consumes the round's retire unit.  A word not marked is fatal. */
void arts_excl_answer_cancelled(struct arts_db_s *db);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_EXCL_TYPES_H */
