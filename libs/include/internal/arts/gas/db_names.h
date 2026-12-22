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
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                      for the                              **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_GAS_DB_NAMES_H
#define ARTS_GAS_DB_NAMES_H

/**
 * @file db_names.h
 * @brief The allocator of data-block names.
 *
 * Per (home rank, size class) it hands out and takes back the slots
 * [0, slots) of the class; slot k names the block that starts at
 * k * stride.  Every other rank r holds, by rule, the share [r k, (r + 1) k)
 * of them (k = floor(slots / (ARTS_DB_NAMES_SHARE_DIVISOR R))), which its
 * creates name with no message (db_lease.h); the frontier counts the rest,
 * slots' = slots - (R - 1) k of them, by a fresh index (index f names slot
 * h k + f while f < k, this rank h's own slice, and (R - 1) k + f after),
 * so a take never issues another rank's share.  A rank's names of a class
 * are in exactly one place at a time: never issued (the frontier's indices
 * [next, slots')), handed out and not yet created (a share never begun, or a
 * name a batch handed a rank), issued (in use, or awaiting its destroy
 * round's end), in a runtime thread's magazine, in a depot entry, or set in
 * the bitmap of returned slots; a share's slot first reaches this allocator
 * when its block's destroy round gives it back.  Every count below obeys, in
 * every state,
 *
 *     avail = F + D + B - R - P
 *
 * with F = max(0, slots' - next), D the depot entries' counts, B the bits set
 * in the bitmap, R what takers reserved and have not yet obtained, P what
 * gives published and have not yet added; so a take is refused only when no
 * name of the class is free, and a taker that reserved obtains what it
 * reserved.
 *
 * A thread is a runtime thread when it called arts_db_names_thread_init;
 * every other thread is foreign: it takes and gives one name at a time
 * through the shared structures and holds none.
 *
 * The caller's duty: a name is given back only after the retire of its block
 * on every rank of its destroy round happens-before the give.  The allocator
 * carries that order to the next take of the name on every path (the
 * thread's magazine, a depot entry, the bitmap).
 *
 * The name quarantine (ARTS_DEBUG_DB_NAME_QUARANTINE) adds one more place,
 * a runtime thread's ring of a class, and one more state, handed back.  A
 * take marks its name in the class's issued bitmap; a give hands its name
 * back (clears that bit) and pushes it into the giving thread's ring, and a
 * full ring gives its oldest name to the places above, so a name stays out
 * of use for the thread's next R gives of its class (none without a ring:
 * a foreign thread, or R = 0).  A take, or the arrival of another rank's
 * create, that finds its bit set ends the run ("data block name <w> was
 * issued twice"), and so does a give that finds it clear ("data block name
 * <w> was handed back while not issued").  The rank counts the names issued
 * and not handed back; at a quiescent point every name of a class is in
 * exactly one place,
 *
 *     issued + leased + magazines + rings + entries + bits + fresh = slots,
 *
 * leased = (R - 1) k less the shares' creates arrived, plus the batches'
 * names whose creates have not arrived, and the teardown
 * (ARTS_DEBUG_TEARDOWN) checks that and the count, then prints "NAMES-INFO:
 * <n> names issued and not handed back, <m> handed out and not created" when
 * either is not 0, <m> counting the batches' names alone (information: a
 * block alive at the end, a round the end cut and a GPU kind's block all keep
 * their names, and a lease keeps the names its batches carried that no create
 * of its rank used).
 *
 * @note This is an internal header.  User code should include @c arts.h.
 */

#include "arts/gas/guid.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Class arithmetic (pure) ─────────────────────────────────────────────── */

/** The names of class @p cls on one rank: floor(2^42 / stride), less one
 *  where the stride divides 2^42, so slots * stride < 2^42 and every word
 *  of a block, and its one-past-end word, keeps the block's rank and class
 *  fields. */
static inline uint64_t arts_db_class_slots(unsigned int cls) {
  const uint64_t positions = (uint64_t)1 << ARTS_WORD_CLASS_SHIFT;
  const uint64_t stride = ARTS_DB_STRIDE_OF_HINT(cls);
  return positions / stride - (positions % stride == 0 ? 1u : 0u);
}

/** M: the capacity of a runtime thread's magazine of a class of @p slots
 *  names on a rank of @p threads runtime threads, min(64, slots / (512 T)),
 *  and 0 (no magazine and no depot) where that is below 2.  The magazines
 *  of a class hold at most 1/512 of it. */
static inline uint32_t arts_db_names_magazine_size(uint64_t slots,
                                                   unsigned int threads) {
  uint64_t q = slots / ((uint64_t)512 * (threads ? threads : 1u));
  uint64_t m = q < 64u ? q : 64u;
  return m < 2u ? 0u : (uint32_t)m;
}

/** E: the depot entries of a class with a magazine on a rank of
 *  @p threads runtime threads, min(2T, max(16, ceil(T / 16))). */
static inline uint32_t arts_db_names_depot_entries(unsigned int threads) {
  uint64_t t = threads ? threads : 1u;
  uint64_t ceil16 = (t + 15u) / 16u;
  uint64_t e = ceil16 > 16u ? ceil16 : 16u;
  return (uint32_t)(2u * t < e ? 2u * t : e);
}

/** R: the capacity of a runtime thread's ring of a class of @p slots names
 *  on a rank of @p threads runtime threads under the name quarantine,
 *  min(64, slots / (256 T)), 0 for none.  The rings of a class hold at most
 *  1/256 of it. */
static inline uint32_t arts_db_names_ring_size(uint64_t slots,
                                               unsigned int threads) {
  uint64_t r = slots / ((uint64_t)256 * (threads ? threads : 1u));
  return (uint32_t)(r < 64u ? r : 64u);
}

/** The share divisor: every other rank's share of a class holds
 *  floor(slots / (ARTS_DB_NAMES_SHARE_DIVISOR R)) of its names, R the rank
 *  count, so the shares of a class together hold less than
 *  1 / ARTS_DB_NAMES_SHARE_DIVISOR of it. */
#define ARTS_DB_NAMES_SHARE_DIVISOR 64u

/* ── Lifetime ────────────────────────────────────────────────────────────── */

/** Opens every class (classes 0 to ARTS_DB_CLASS_COUNT - 1) with its slots'
 *  names in the frontier and the other ranks' shares handed out, and the
 *  registry of runtime threads' tables.  Once, before any runtime thread
 *  exists; reads arts_node_info.total_thread_count, which bounds the thread
 *  ids arts_db_names_thread_init sees, and ends the run when
 *  arts_node_info.worker_thread_count is above the 65,535 waiting creates a
 *  lease counts. */
void arts_db_names_node_init(void);

/** Makes the calling thread a runtime thread: its table of magazines,
 *  registered under arts_thread_info.thread_id for the teardown.  Once per
 *  runtime thread, after node init and before the thread's first take or
 *  give. */
void arts_db_names_thread_init(void);

/** The teardown's oracle, then its frees.  Every thread that took or gave
 *  has stopped (no take or give is in progress, so R = P = 0): per class it
 *  checks avail = F + D + B, the covering invariant (a set bit's covering bit
 *  is set at every level above) and that no bit names a slot never issued,
 *  and a violation ends the run naming the class; under the name quarantine
 *  also each class's conservation (arts_db_names_census) and the rank's count
 *  against the bits its issued bitmaps hold, then the NAMES-INFO line.  Then
 *  it frees every magazine, ring, table, depot, segment, page, top and refill
 *  count array, and the calling thread is foreign.  A node init may follow. */
void arts_db_names_teardown(void);

/* ── Issue and give ──────────────────────────────────────────────────────── */

/** A name for a block of @p len bytes (at most ARTS_DB_SIZE_MAX) homed on
 *  this rank: the start of a slot of the class of @p len, issued to the
 *  caller alone until it is given back.  A returned slot is used before a
 *  fresh one whenever the taker can see it.  When no name of the class is
 *  free the run ends (arts_db_names_exhausted). */
arts_guid_t arts_db_name_issue(uint64_t len);

/** Gives back @p start, a name this rank issued, once its destroy round has
 *  ended (the caller's duty, above).  Never waits. */
void arts_db_name_give(arts_guid_t start);

/** arts_db_name_issue's take for class @p cls (below ARTS_DB_CLASS_COUNT):
 *  a slot.  A runtime thread pops its magazine and refills an empty one with
 *  floor(M / 2) names; a foreign thread, or any thread where M = 0, takes
 *  one.  Under the name quarantine it marks the slot issued. */
uint64_t arts_db_names_take(unsigned int cls);

/** arts_db_name_give's give of slot @p slot of class @p cls.  A runtime
 *  thread pushes it into its magazine, first flushing a full one's older
 *  half into an empty depot entry or else the bitmap and then adding that
 *  half to avail; a foreign thread, or any thread where M = 0, marks it in
 *  the bitmap and then adds one.  Under the name quarantine it first hands
 *  the slot back and passes it through the thread's ring. */
void arts_db_names_give_slot(unsigned int cls, uint64_t slot);

/** Reserves min(@p want, avail) names of class @p cls, at least one: one
 *  compare-and-swap of avail, retried after a failed attempt and refused only
 *  on a loaded zero, which ends the run (arts_db_names_exhausted).  Every
 *  name reserved must then be obtained (arts_db_names_obtain). */
uint64_t arts_db_names_reserve(unsigned int cls, uint64_t want);

/** Obtains @p count names of class @p cls that the caller reserved and writes
 *  their slots to @p out[0, count): from the depot (every entry with a count,
 *  from entry 0), then the bitmap, then the frontier, in passes until all are
 *  obtained.  It waits for another thread only when the frontier is spent
 *  and fewer free names are visible than it owes, the rest being hidden
 *  inside an emptier's window (between the emptier's clear of a covering bit
 *  and its re-mark); the wait spins, reads the clock at its first pass and at
 *  every 1,024th, yields there, and after ARTS_DB_NAMES_WAIT_NS ends the run
 *  ("size class <c>: a taker owing <k> names waited ..."). */
void arts_db_names_obtain(unsigned int cls, uint64_t count, uint64_t *out);

/* ── Shares, refills and arrivals ────────────────────────────────────────── */

/** k: the share of class @p cls of this rank's names that every other rank
 *  holds from the start, floor(slots / (ARTS_DB_NAMES_SHARE_DIVISOR R)) with
 *  R arts_global_rank_count; 0 for none.  Rank r's share is the slots
 *  [r k, (r + 1) k). */
uint64_t arts_db_names_share(unsigned int cls);

/** slots': the names of class @p cls that are not another rank's share,
 *  slots - (R - 1) k. */
uint64_t arts_db_names_home_slots(unsigned int cls);

/** arts_db_names_reserve without its end of the run: 0 when it loads an
 *  avail of zero. */
uint64_t arts_db_names_reserve_some(unsigned int cls, uint64_t want);

/** A batch of names of class @p cls for rank @p rank: reserves up to
 *  @p want, obtains them into @p out (room for @p want slots) in the order
 *  of every take, then adds their number to the rank's refill count, and
 *  returns it, 0 when no name is free.  It marks no name issued: each is
 *  marked when its create arrives (arts_db_names_arrive). */
uint64_t arts_db_names_hand_out(unsigned int cls, uint64_t want,
                                unsigned int rank, uint64_t *out);

/** The arrival of a create from rank @p rank of slot @p slot of class @p cls,
 *  which the rank took from its share (@p source 0) or from a batch
 *  (@p source 1): installs the structures that cover the slot, then, under
 *  the name quarantine, marks it issued, then counts it, before the caller
 *  installs its block.  A Debug build ends the run on a batch's name when
 *  the rank's refill count is zero. */
void arts_db_names_arrive(unsigned int cls, uint64_t slot, unsigned int source,
                          unsigned int rank);

#ifdef ARTS_DEBUG_INJECTION
/** The names of class @p cls handed to rank @p rank by batches whose creates
 *  have not arrived.  A relaxed load: a value, no edge. */
uint32_t arts_db_names_debug_refill_out(unsigned int cls, unsigned int rank);
#endif

/** Ends the run (status 1, origin RUNTIME_ERROR) naming class @p cls as
 *  having no free name on this rank, for a create on rank @p rank in EDT
 *  @p edt (NULL_GUID: not yet known), with how many of the class's names are
 *  free here: a count read while other threads run, a snapshot.
 *  Called where a create needs a name and the class has none: this rank's
 *  own create, or a refill a create of another rank waits on. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_db_names_exhausted(unsigned int cls, unsigned int rank,
                             arts_guid_t edt);

/* ── Queries ─────────────────────────────────────────────────────────────── */

/** Class @p cls's frontier: fresh indices [0, next) were issued at least
 *  once.  It only grows, and may pass the class's slots' by what takers that
 *  found the frontier spent asked for.  A relaxed load: a value, no edge. */
uint64_t arts_db_names_frontier(unsigned int cls);

/** Class @p cls's avail.  A relaxed load: a value, no edge. */
uint64_t arts_db_names_avail(unsigned int cls);

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
/** The names this rank issued and has not handed back, every class
 *  together: live blocks, names awaiting their destroy round's answers, and
 *  names no destroy gives back (a GPU kind's, a round the end cut).  One
 *  relaxed RMW per take and per give; a relaxed load: a value, no edge.
 *  Under ARTS_DEBUG_LANDING_BALANCE a reader whose acquire load of
 *  arts_db_destroy_rounds_outstanding() counts a round as ended reads the
 *  count after that round's hand-back; without that option no access
 *  publishes a round's end.  A descriptor's end is no such edge: it can come
 *  before the give. */
uint64_t arts_db_names_issued(void);
#endif

/** A class's geometry, fixed at node init. */
struct arts_db_names_shape_s {
  uint64_t stride;   /* bytes from one start to the next */
  uint64_t slots;    /* the class's names on one rank */
  uint64_t chunks;   /* level-0 units */
  uint64_t segments; /* units of level 1 */
  uint32_t magazine; /* M, 0 for none */
  uint32_t half;     /* floor(M / 2): a refill's reservation, an entry's room */
  uint32_t entries;  /* E, 0 where M = 0 */
  uint32_t levels;   /* 1 to 4: the root is the one unit at level levels - 1 */
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint32_t ring; /* R, 0 for none */
  uint32_t ring_pad;
#endif
};

/** Class @p cls's geometry. */
void arts_db_names_shape(unsigned int cls, struct arts_db_names_shape_s *out);

/* Whether a home counts the names it handed to other ranks and awaits a
 * create of: what a Debug build checks an arriving name and its census
 * against. */
#ifdef NDEBUG
#define ARTS_DB_NAMES_LEASES 0
#else
#define ARTS_DB_NAMES_LEASES 1
#endif

/** Class @p cls's accounting at a quiescent point. */
struct arts_db_names_census_s {
  uint64_t next;      /* the frontier */
  uint64_t avail;
  uint64_t fresh;     /* F = max(0, slots' - next) */
  uint64_t entries;   /* D: the depot entries' counts */
  uint64_t bits;      /* B: the bits set in the bitmap */
  uint64_t magazines; /* names in the registered threads' magazines */
#if ARTS_DB_NAMES_LEASES
  uint64_t leased; /* handed out to other ranks and not yet created */
#endif
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint64_t issued; /* the bits set in the class's issued bitmap */
  uint64_t rings;  /* names in the registered threads' rings */
#endif
};

/** Fills @p out for class @p cls and checks what the teardown checks:
 *  avail = F + D + B, no entry filling or read, the covering invariant, and
 *  no bit for a slot whose fresh index is at or past min(next, slots') (a
 *  share's slot has none); under the name quarantine also no such slot
 *  issued, none both issued and set in the bitmap, and issued + leased +
 *  magazines + rings + entries + bits + fresh = slots.  Returns
 *  false and writes the first violation to @p why (@p why_len bytes,
 *  NUL-terminated) when one fails.  The caller guarantees quiescence: no take
 *  or give of the class is in progress, and every take and give made before
 *  happens-before the call. */
bool arts_db_names_census(unsigned int cls, struct arts_db_names_census_s *out,
                          char *why, size_t why_len);

/* ── Test seams: compile-time macros a unit that includes db_names.c defines
 *    before it ──────────────────────────────────────────────────────────────
 *
 * Hooks, each passed a site below, the class and an argument the site names:
 *   ARTS_DB_NAMES_POINT(site, cls, arg)   a decision outside the calling
 *                                         thread's own clear-to-re-mark
 *                                         window (a re-mark's climb can still
 *                                         be inside another emptier's);
 *                                         default arts_sched_fuzz_point()
 *   ARTS_DB_NAMES_WINDOW(site, cls, arg)  inside an emptier's window, between
 *                                         its clear and its re-mark; default
 *                                         nothing
 *   ARTS_DB_NAMES_WRITE(site, cls)        beside every write of a shared word
 *                                         (each RMW, each compare-and-swap
 *                                         attempt, the publishing store);
 *                                         default nothing
 * Geometry, each read at node init and by every operation after it, so fixed
 * before node init:
 *   ARTS_DB_NAMES_CHUNK_SHIFT         log2 bits per chunk, and per unit of top
 *                                     and of its summary (default 9)
 *   ARTS_DB_NAMES_SEGMENT_SHIFT       log2 chunks per segment (default 9)
 *   ARTS_DB_NAMES_PAGE_SHIFT          log2 segment pointers per page
 *                                     (default 9)
 *   ARTS_DB_NAMES_SLOTS_OF(cls, s)    the class's slots, given the formula's
 *                                     s (default s; a shrunk class)
 *   ARTS_DB_NAMES_MAGAZINE_OF(cls, s, t)  M (default the formula above;
 *                                     0 or 2 to 64)
 *   ARTS_DB_NAMES_DEPOT_OF(cls, t)    E (default the formula above)
 *   ARTS_DB_NAMES_RING_OF(cls, s, t)  R under the name quarantine (default
 *                                     the formula above; 0 to 64)
 *   ARTS_DB_NAMES_WAIT_NS             the obtain's bound in nanoseconds
 *                                     (default 5 s)
 * A class of S slots has chunks = ceil(S / 2^CS) and
 * segments = ceil(chunks / 2^SS); its levels are 1 (one chunk: no covering
 * bit), 2 (one segment: the root is its summary), 3 (segments <= 2^CS: the
 * root is top) or 4 (the root is top's summary); S <= 2^(3 CS + SS). */
enum arts_db_names_site_e {
  /* Decision points (ARTS_DB_NAMES_POINT), and writes (ARTS_DB_NAMES_WRITE)
   * where the site names one. */
  ARTS_DB_NAMES_AT_RESERVE, /* before a reservation's CAS on avail; arg 0 */
  ARTS_DB_NAMES_AT_PASS,    /* an obtain's pass begins; arg: the pass, from 0 */
  ARTS_DB_NAMES_AT_CLAIM,   /* before a claim's CAS on an entry; arg: entry */
  ARTS_DB_NAMES_AT_COPY,    /* a claim succeeded, before its copy; arg: entry */
  ARTS_DB_NAMES_AT_DROP,    /* a claim copied, before its reader's drop (a
                               release RMW); arg: entry */
  ARTS_DB_NAMES_AT_DESCEND, /* a descent of the bitmap from its root begins;
                               arg 0 */
  ARTS_DB_NAMES_AT_TAKE,    /* before a take's level-0 fetch_and; arg: the
                               bits it asks for */
  ARTS_DB_NAMES_AT_CLEAR,   /* before an emptier's clear of a covering bit;
                               arg: the bit's level */
  ARTS_DB_NAMES_AT_FRESH,   /* before the frontier's fetch_add; arg: count */
  ARTS_DB_NAMES_AT_INSTALL, /* before a pointer install's CAS; arg 0 */
  ARTS_DB_NAMES_AT_FLUSH,   /* a full magazine's flush begins; arg: its half */
  ARTS_DB_NAMES_AT_FILL,    /* before a fill's CAS on an entry; arg: entry */
  ARTS_DB_NAMES_AT_PUBLISH, /* a fill wrote its slot numbers, before its
                               publishing store; arg: entry */
  ARTS_DB_NAMES_AT_MARK,    /* before a mark's fetch_or (a give's, from level
                               0, or a re-mark's climb above the re-marked
                               level); arg: the level */
  ARTS_DB_NAMES_AT_ADD,     /* a give published its names, before its add to
                               avail; arg: the count */
  /* Inside an emptier's window (ARTS_DB_NAMES_WINDOW), and the re-mark's
   * write (ARTS_DB_NAMES_WRITE). */
  ARTS_DB_NAMES_IN_CLEARED, /* after an emptier's clear, before its re-read;
                               arg: the cleared bit's level */
  ARTS_DB_NAMES_IN_REMARK,  /* the re-read found the unit marked, before the
                               re-mark at that level; arg: the level */
};

#ifdef __cplusplus
}
#endif

#endif /* ARTS_GAS_DB_NAMES_H */
