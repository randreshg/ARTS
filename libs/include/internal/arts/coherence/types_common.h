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
#ifndef ARTS_COHERENCE_TYPES_COMMON_H
#define ARTS_COHERENCE_TYPES_COMMON_H
#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file types_common.h
 * @brief Protocol-agnostic DB-coherence layout types shared by every
 *        ARTS_VALIDITY build.
 *
 * The protocol-specific cache/db ownership layout lives in the per-protocol
 * coherence/<proto>/types.h, selected by arts/coherence/types.h.  Anything
 * here is identical in every protocol that carries it: the buffer, the
 * parked-read nodes, the shared defines/typedefs, and container_of.
 *
 * @note Internal header.  User code should include @c arts.h.
 */

/* A translation unit that sees a coherence layout is compiled for exactly one
 * cell, the cell of the runtime it links: one protocol; under VAL, INV and
 * EXCL one read source and one retention (FLUSH has neither axis); and
 * one payload store, which is CXL memory only on the EXCL·PURGE·HOME cell, with
 * exactly one residency. */
#if defined(ARTS_VALIDITY_VAL) + defined(ARTS_VALIDITY_INV) +                  \
        defined(ARTS_VALIDITY_EXCL) + defined(ARTS_VALIDITY_FLUSH) !=          \
    1
#error                                                                         \
    "exactly one of ARTS_VALIDITY_VAL, ARTS_VALIDITY_INV, ARTS_VALIDITY_EXCL and ARTS_VALIDITY_FLUSH must be defined"
#endif
#if defined(ARTS_VALIDITY_FLUSH)
#if defined(ARTS_READ_SOURCE_HOME) || defined(ARTS_READ_SOURCE_OWNER) ||       \
    defined(ARTS_RETENTION_PURGE) || defined(ARTS_RETENTION_RETAIN)
#error                                                                         \
    "ARTS_VALIDITY_FLUSH takes no ARTS_READ_SOURCE_* or ARTS_RETENTION_* macro"
#endif
#elif defined(ARTS_READ_SOURCE_HOME) + defined(ARTS_READ_SOURCE_OWNER) != 1
#error                                                                         \
    "exactly one of ARTS_READ_SOURCE_HOME and ARTS_READ_SOURCE_OWNER must be defined"
#elif defined(ARTS_RETENTION_PURGE) + defined(ARTS_RETENTION_RETAIN) != 1
#error                                                                         \
    "exactly one of ARTS_RETENTION_PURGE and ARTS_RETENTION_RETAIN must be defined"
#endif
#if defined(ARTS_USE_CXL)
#if !defined(ARTS_VALIDITY_EXCL) || !defined(ARTS_RETENTION_PURGE)
#error "ARTS_USE_CXL belongs to the EXCL·PURGE·HOME cell"
#endif
#if defined(ARTS_CXL_STAGED) + defined(ARTS_CXL_DIRECT) != 1
#error "ARTS_USE_CXL needs exactly one of ARTS_CXL_STAGED and ARTS_CXL_DIRECT"
#endif
#elif defined(ARTS_CXL_STAGED) || defined(ARTS_CXL_DIRECT)
#error "a CXL residency (ARTS_CXL_STAGED, ARTS_CXL_DIRECT) needs ARTS_USE_CXL"
#endif
/* The GPU library links the CPU-compiled object libraries beside the units
 * that compile the GPU code paths (ARTS_USE_GPU), so the descriptor's GPU
 * staging fields belong to every unit of a tree that builds that library
 * (ARTS_GPU_LAYOUT), never to the GPU units alone. */
#if defined(ARTS_USE_GPU) && !defined(ARTS_GPU_LAYOUT)
#error "ARTS_USE_GPU needs ARTS_GPU_LAYOUT"
#endif

#include "arts.h"

#include "arts/defs.h"
#include "arts/gas/guid.h"             /* ARTS_RANK_LIMIT (rank-sized fields) */
#include "arts/utils/lockfree_lifo.h"  /* arts_lf_stack_t / arts_lf_link_t */
#include "arts/utils/shared.h"         /* arts_shared_ptr_t (buffer cb) */
#include "arts/utils/stdatomic_compat.h"
#ifdef ARTS_GPU_LAYOUT
#include <pthread.h> /* pthread_rwlock_t (GPU staging lock) */
#endif
#include <assert.h> /* static_assert, in C and in C++ alike */
#include <stdbool.h>
#include <stddef.h> /* offsetof — container_of(cache, arts_db_s, cache) */
#include <stdint.h>
/* The home metadata embeds its destroy roster, a per-rank bit-set, by
 * value. */
#include "arts/rank_bitset.h"
#include "arts/coherence/census.h" /* ARTS_DB_CENSUS */

#ifdef ARTS_RETIRED_HOME_REGISTRY
struct arts_db_retired_home_s; /* coherence/destroy.c */
#endif

/* The home's destroy round (coherence.h), embedded in every arm's home after
 * its own home fields, so a cache-only stub never carries it.
 *
 * due: [begun:1 | units:31], 0 from construction.  begun is set by the one
 * begin that opens the round, a CAS from a word without it, and never
 * cleared, so every later begin fails, after the round's end as well.  units
 * are the units the round still owes: the frame that begins it, until its
 * finish (under EXCL·RETAIN also the home's retire, until the counting step
 * that retires the marked home), plus every unit charged and not yet
 * consumed (a notice's, the home rank's own read request's).  The begin's
 * CAS is relaxed on both halves (its site states why); every other write
 * while the runtime runs is an acq_rel RMW (a charge, a finish, an
 * answer's finish), so the one that takes the units from 1 to 0 reads every
 * earlier one and is the round's end, which leaves begun set.  The
 * teardown's sweep reads it, and closes a round left open, once every other
 * thread stopped.
 *
 * registry: the retired-home registry's node listing this home, written by
 * the frame that begins the round before its first notice, NULL from
 * construction otherwise; read by the descriptor's destructor, which the last
 * release of its count orders after that write. */
struct arts_db_destroy_round_s {
  _Atomic(uint32_t) due;
#ifdef ARTS_RETIRED_HOME_REGISTRY
  struct arts_db_retired_home_s *registry;
#endif
};
#define ARTS_DB_ROUND_BEGUN 0x80000000u
#define ARTS_DB_ROUND_UNITS 0x7fffffffu

/* Sentinel for arts_db_cache_s.incoming_new_owner meaning "no ownership
 * transfer pending".  A real rank is always < rank_count, so UINT_MAX is a safe
 * out-of-band value (and rank 0 is a valid owner, so 0 cannot be the sentinel).
 */
#define ARTS_NO_PENDING_OWNER ((unsigned int)-1)

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/*--- The grant word ------------------------------------------------------
 * writer_count = [UNCONFIRMED:1 (31) | OWN:1 (30) | CLOSED:1 (29) | count:29].
 *
 *   OWN          the write right is, and may stay, on this rank.  Under RETAIN
 *                it outlives every writer and only an INVALIDATE takes it off;
 *                writers still counted then hold the right until the last of
 *                them releases, whose edge leaves 0 and ships it.  Under PURGE
 *                it goes off with the last hold: OWN clear means count 0.
 *   count        the writers inside, plus the hold an install or a serve keeps
 *                for itself while it drains.
 *   UNCONFIRMED  (OWNER) this rank holds the right, but the home has not yet
 *                published the directory flip that names it.  Set and cleared
 *                by ADD and SUB of the bit, which commute with every step of
 *                the bits below it.
 *   CLOSED       the one hold the word counts is in transit to another rank
 *                with its EDT: the word gains no hold until the bit goes off,
 *                and whoever takes it off, or empties the word, looks at the
 *                parked writers behind a seq_cst fence.
 *
 * Every fact a write turn needs is in the one word, so the CAS that takes a
 * hold is itself the test: facts read apart could each be true at a different
 * instant.  0 alone says that neither the right nor a writer is here: a closed
 * word is positive as an int, since both are here until it is emptied. */
#define ARTS_GRANT_UNCONFIRMED 0x80000000u
#define ARTS_GRANT_OWN 0x40000000u
#define ARTS_GRANT_CLOSED 0x20000000u
#define ARTS_GRANT_COUNT_MASK 0x1fffffffu
#define ARTS_GRANT_OWN_OF(w) (((w) & ARTS_GRANT_OWN) != 0u)
#define ARTS_GRANT_COUNT_OF(w) ((w) & ARTS_GRANT_COUNT_MASK)
/* Seeds: possession with one hold under it, and possession alone.  A rank
 * takes the right from a grant or from the create that establishes the block,
 * never from itself. */
#define ARTS_GRANT_SEED_HOLDING (ARTS_GRANT_OWN | 1u)
#define ARTS_GRANT_SEED_IDLE (ARTS_GRANT_OWN)

/* A writer may take a hold on the word: confirmed, not empty, not closed. */
static ARTS_ALWAYS_INLINE bool arts_grant_joinable(unsigned int w) {
  return (int)w > 0 && (w & ARTS_GRANT_CLOSED) == 0u;
}

/* The word counts one writer and nothing keeps its hold here: the right may
 * stay on this rank or be promised to a next owner. */
static ARTS_ALWAYS_INLINE bool arts_grant_sole(unsigned int w) {
  return (w & ~ARTS_GRANT_OWN) == 1u;
}

#ifdef ARTS_RETENTION_PURGE
/* The count-dropping edge, as a pure function of the word committed by one
 * CAS.  `purgeable` is the caller's own position — a rank that can hand the
 * right back at all (not the home, in a run with peers).  Rows:
 *
 *   CLOSED                     ILLEGAL     its hold is in transit, and is
 *                                          released only once it arrived or
 *                                          the word was opened again
 *   own==0                     no-op       a double or spurious release
 *   own==1, c>1                [1, c-1]    other writers remain
 *   own==1, c==1, purgeable    [0, 0]      the idle edge: hand it back
 *   own==1, c==1, !purgeable   [1, 0]      the home goes idle: serve demand
 *   own==1, c==0               ILLEGAL     nothing to drop; a raw decrement
 *                                          here borrows the possession bit
 *                                          into the bits below it
 *
 * A next equal to cur means "commit nothing". */
#define ARTS_GRANT_ACT_NONE 0
#define ARTS_GRANT_ACT_RETURN 1
#define ARTS_GRANT_ACT_TAIL 2
#define ARTS_GRANT_ACT_ILLEGAL 3
static ARTS_ALWAYS_INLINE unsigned int
arts_grant_purge_release_next(unsigned int cur, bool purgeable,
                              unsigned int *out_act) {
  if ((cur & ARTS_GRANT_CLOSED) != 0u) {
    *out_act = ARTS_GRANT_ACT_ILLEGAL;
    return cur;
  }
  if (!ARTS_GRANT_OWN_OF(cur)) {
    /* Nothing is held, so nothing is owed: a double or spurious release. */
    *out_act = ARTS_GRANT_ACT_NONE;
    return cur;
  }
  unsigned int count = ARTS_GRANT_COUNT_OF(cur);
  if (count == 0u) {
    /* Possession with no hold under it.  A decrement here would borrow the
     * possession bit and leave a count that nothing can ever drain, so the
     * edge is refused rather than committed. */
    *out_act = ARTS_GRANT_ACT_ILLEGAL;
    return cur;
  }
  if (count > 1u) {
    *out_act = ARTS_GRANT_ACT_NONE;
    return ARTS_GRANT_OWN | (count - 1u);
  }
  if (purgeable) {
    *out_act = ARTS_GRANT_ACT_RETURN;
    return 0u;
  }
  /* The home's own idle edge: it keeps possession — there is nobody to hand
   * it back to — and becomes the server for whatever queued while it wrote. */
  *out_act = ARTS_GRANT_ACT_TAIL;
  return ARTS_GRANT_OWN;
}
#endif /* ARTS_RETENTION_PURGE */

/* Home-side single-slot return latch: no returner parked. */
#define ARTS_GRANT_NO_RETURNER ((unsigned int)-1)
#endif /* grant plane */

/* In-memory rendezvous landing descriptor — the coherence-side mirror of the
 * packed wire struct arts_msg_rdzv_landing_s (protocol.h): where a payload
 * sender may fi_writedata, keyed for pairing.  txid == 0 means "no landing"
 * everywhere (a data-less round).  cookie exists in the
 * cells whose requests advertise a fresh buffer, installed once the payload
 * has landed in it (VAL, INV, FLUSH): the advertiser-local pointer of that
 * buffer, only ever dereferenced back on the advertiser rank.  An EXCL
 * landing is the descriptor's one stable buffer, which the answer reaches
 * through its token, and carries none. */
struct arts_rdzv_landing_s {
  uint64_t addr;
  uint64_t key;
  uint64_t txid;
#ifndef ARTS_VALIDITY_EXCL
  uint64_t cookie;
#endif
};
#define ARTS_RDZV_NO_LANDING ((struct arts_rdzv_landing_s){0})

#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_RETAIN)
/*--- The holder word and the tenure's number ------------------------------
 * rw_holder = [number:15 | rank:16], the rank a revocation targets (and, under
 * OWNER, a read is redirected to) and the number of its tenure.  Every
 * departure of the write right gives the next tenure the next number, modulo
 * 2^15: the holder keeps its own (tenure), the message that carries the right
 * carries the new one, and the home is told it with the new holder's name.
 * Two messages about one block can overtake each other, so a write of the name
 * keeps the newer number (arts_db_holder_advance, arts_db_holder_confirm); an
 * order that came back, and under INV·OWNER a read, tells by the number it
 * was sent under whether the name has moved since.  It decides no copy's
 * validity.  A load passes the value it read through the first two
 * conversions, a store writes a word made by the third; each access states its
 * own order (directory.h). */
#define ARTS_DB_HOLDER_RANK_BITS 16u
#define ARTS_DB_HOLDER_NUMBER_MASK 0x7FFFu
/* In a rank's own tenure word, beside the number: the right came with an EDT
 * that moved here, set by the frame that installs it.  A grant's install writes
 * the number alone. */
#define ARTS_DB_TENURE_MOVED 0x8000u
/* And: the right left this rank with an EDT.  Written and read under assertions
 * alone: by an order that finds no right, and by the walk at the end, which
 * finds a home still named the holder where the news was cut. */
#define ARTS_DB_TENURE_LEFT 0x10000u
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
/* Whether tenure `a` follows tenure `b`, by serial comparison: exact while
 * the two are fewer than 2^14 tenures apart. */
static inline bool arts_tenure_newer(unsigned int a, unsigned int b) {
  unsigned int ahead = (a - b) & ARTS_DB_HOLDER_NUMBER_MASK;
  return ahead != 0u && ahead <= (ARTS_DB_HOLDER_NUMBER_MASK >> 1);
}

/* An order "hand the right on to new_owner" that met a rank without the right
 * and came back to the home, with the number it was sent under and the new
 * owner's landing, held version and answer token.  Written by the frame that
 * makes it, read by the one that takes it from the home's slot (kept_order)
 * and frees it. */
struct arts_db_kept_order_s {
  unsigned int new_owner;
  unsigned int number;
  struct arts_rdzv_landing_s rdzv;
  uint64_t have;
  uint64_t token;
};
#endif

/* The home's ownership-request FIFO: one queued requester per node.  Producers
 * are request handlers on any thread; the single consumer is the holder of the
 * arm's serving turn.  The stub is the permanent sentinel, embedded and never
 * freed separately.  FLUSH's home keeps no such queue and embeds none.  Operations and orders: coherence/directory.h. */
struct arts_home_grantreq_node_s {
  _Atomic(struct arts_home_grantreq_node_s *) next;
  unsigned int rank;
  uint64_t have_version; /* version the requester already holds */
  struct arts_rdzv_landing_s rdzv; /* the requester's transfer landing */
  uint64_t token; /* the requester's answer token (protocol.h) */
};

struct arts_home_grantreq_queue_s {
  _Atomic(struct arts_home_grantreq_node_s *) tail; /* producer end */
  _Atomic(struct arts_home_grantreq_node_s *) head; /* consumer end */
  struct arts_home_grantreq_node_s stub;            /* permanent sentinel */
};

/* The held-bytes counters need a buffer to carry what it added. */
#define ARTS_DB_HELD_COUNTED                                                   \
  (ENABLE_BYTES_DB_HELD_HOME || ENABLE_BYTES_DB_HELD_COPY)
enum {
  ARTS_DB_HELD_NONE = 0, /* not yet given its block's class */
  ARTS_DB_HELD_HOME,     /* a block homed on this rank */
  ARTS_DB_HELD_COPY,     /* a block homed on another rank */
};

/*--- Buffer ---------------------------------------------------------------
 * Holds version + user-visible data bytes.  Lifetime is managed by an
 * arts_shared_ptr_t control block (cache.buffer is the atomic slot; each
 * acquirer holds a strong ref).  No embedded refcount: the cb's strong count
 * IS the "cache-hold + per-acquirer" count, and the cb deleter ends the
 * buffer once the last holder releases — so a destroy concurrent with an
 * in-flight acquire can never free the bytes out from under a reader.
 *   version  monotonic per-buffer version stamp.  A write release's write
 *            half, which a publish runs alone, bumps it, on a run of several
 *            ranks, with an acq_rel fetch_add after the bytes were written,
 *            and the in-place publish commit stores it with release after
 *            the bytes landed; a load that names or serves those bytes is
 *            acquire, and a load whose bytes another edge already orders is
 *            relaxed.  A buffer not yet in a slot is stamped with atomic_init.
 *   cb       this buffer's own control block (== the slot's cb while
 *            installed).  A holder recovers it from its payload address, or,
 *            where the payload is external, from the descriptor its dep slot
 *            pins, to drop its acquire ref at release — safe because
 *            the holder's own ref keeps the buffer (hence buf->cb) alive
 *            until that release.
 *   data     this block's user-visible payload, db_size bytes, 64-byte
 *            aligned (cache-line atomicity).  Where the descriptor carries
 *            the bytes itself they follow the header at that offset; where
 *            the store is external the member points at it from that same
 *            offset, and the descriptor never owns, frees or zeroes them. */
struct arts_db_buffer_s {
  _Atomic(uint64_t) version; /* monotonic per buffer */
  arts_shared_ptr_t cb; /* this buffer's control block */
#if ARTS_DB_HELD_COUNTED
  /* What the buffer adds to its rank's held payload bytes, and under which
   * class: its return names no block, so the buffer says it.  Written before
   * the buffer is shared, read at its return. */
  uint64_t held_bytes;
  uint8_t held_class;
  char _pad[39]; /* the payload member lands at offset 64 */
#else
  char _pad[48]; /* the payload member lands at offset 64 */
#endif
#ifdef ARTS_CXL_DIRECT
  char *data; /* storage this descriptor refers to and does not own */
#else
  char data[]; /* db_size bytes — user-visible */
#endif
};

struct arts_db_cache_s;
struct arts_edt_s;

/* A waiting entry names its parked EDT by address (`edt`), which stays valid
 * while the entry is linked: the EDT cannot run before the entry's resolver
 * accounts its slot.  Under ARTS_DEBUG_WAKE_GUID `edt_guid`, right after
 * `edt`, keeps the EDT's GUID for the wake's check (db.h). */
#ifdef ARTS_DEBUG_WAKE_GUID
#define ARTS_DEP_WAITER_LAYOUT(T)                                              \
  static_assert(offsetof(T, edt_guid) == offsetof(T, edt) + sizeof(void *),    \
                "the waiter GUID sits right after the EDT pointer")
#else
#define ARTS_DEP_WAITER_LAYOUT(T)                                              \
  static_assert(sizeof(((T *)0)->edt) == sizeof(void *), "an EDT pointer")
#endif

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/*--- Parked readers ------------------------------------------------------
 * The readers a rank parks on its cache are nodes of a per-cache pool,
 * addressed by index (0 = none) so a chain head fits beside the arm's request
 * state in one word (VAL's req_state, INV's cache_state): parking is the
 * acquire's own decision CAS, and a serve takes a whole chain in the CAS that
 * decides it, which leaves the chain private to its server.  An index names
 * one node for the pool's whole life, and the storage goes with the cache
 * (arts_db_reader_pool_destroy).  Chunk k holds 2^(k+8) nodes, so the
 * directory stays small; the indices the chunks cover fit the head field. */
#define ARTS_DB_READER_IDX_BITS 29
#define ARTS_DB_READER_NCHUNKS 21u
#define ARTS_DB_READER_IDX_MAX                                                 \
  ((uint32_t)((1ULL << (ARTS_DB_READER_NCHUNKS + 8u)) - 256u))

/* A node's fields are written by its owner before the CAS that links it
 * (its park on the request word, or a push onto the free list) and read by
 * whoever a later acquiring CAS or load hands it to: the serve that took the
 * chain, or the pop that takes the node. */
struct arts_db_reader_node_s {
  /* Pool index of the next node, 0 = end.  A pop can also read it while the
   * node's next owner rewrites it; the pop's tagged CAS then fails and the
   * value is discarded: relaxed. */
  _Atomic(uint32_t) next;
  unsigned int slot;      /* dep slot of the parked acquire */
  struct arts_edt_s *edt; /* the parked EDT */
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
#if ARTS_DB_CENSUS
  bool census_held; /* its park found the right it waits for held here */
#endif
};
ARTS_DEP_WAITER_LAYOUT(struct arts_db_reader_node_s);

struct arts_db_reader_pool_s {
  /* The chunk directory, and each chunk in it, installed once by a CAS whose
   * release carries the zeroed storage to every acquire load of it. */
  _Atomic(uintptr_t) chunks;
  /* Bump allocator over the index space: only its own value. */
  _Atomic(uint32_t) next_fresh;
  /* The free list, [tag:32 | index:32], index 0 = empty.  Every change is an
   * acq_rel CAS that advances the tag: a push's release carries every link of
   * what it pushes (its own writes, and a served chain's links its server
   * acquired with the chain) to the pop that acquires the head naming them,
   * and a pop whose head was recycled inside its window fails on the tag. */
  _Atomic(uint64_t) free_head;
};
#endif

/*--- Pending RW waiters --------------------------------------------------
 * edt + slot together identify the parked EDT's dep slot to fill on
 * trigger.  The RW waiter chain is a Treiber stack (cache.pending_rw,
 * arts_lf_stack_t): the embedded link is owned by the stack (push prepends, a
 * take atomic-exchanges the whole chain out).  Producers are this rank's
 * acquiring threads; the consumer (a grant's drain) takes the whole chain and
 * wakes every waiter it took, so the consume is
 * order-free and a LIFO Treiber stack suffices; there is no FIFO or drain-one
 * requirement (that is the home grantreq queue, which stays Vyukov MPSC). */
struct arts_db_rw_waiter_s {
  arts_lf_link_t link; /* FIRST — required by arts_lf_stack_t */
  struct arts_edt_s *edt;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  unsigned int slot;
#if ARTS_DB_CENSUS
  bool census_held; /* its park found the write right held here */
#endif
};
static_assert(offsetof(struct arts_db_rw_waiter_s, link) == 0,
              "a stack's link is its node's first member");
ARTS_DEP_WAITER_LAYOUT(struct arts_db_rw_waiter_s);

/* Forward decl; sparse rank-keyed u64 map (owner-side dedup; protocol arms). */
struct arts_rank_to_u64_map_s;

/* Recover the wrapping struct arts_db_s from a coherence cache pointer.  cache
 * is the FIRST member of arts_db_s; container_of degenerates to the cache
 * address but is written as container_of for correctness-by-construction. */
#ifndef ARTS_CONTAINER_OF
#define ARTS_CONTAINER_OF(ptr, type, member)                                   \
  ((type *)((char *)(ptr) - offsetof(type, member)))
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_TYPES_COMMON_H */
