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
**                                     for the                               **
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
#include "arts/gas/guid.h"

#include "arts.h"
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/utils/malloc.h"
#include "arts/utils/stdatomic_compat.h"
#include <assert.h>

/* Written once by arts_guid_node_geometry_init, before the runtime threads
 * are created; thread creation publishes them. */
uint64_t arts_guid_table_count = 0;
uint64_t arts_guid_keys_per_thread = 0;
uint64_t arts_guid_flat_base = 0;
uint64_t arts_guid_flat_slice = 0;

/* ── Data-block seq allocator ───────────────────────────────────────────────
 * A block's name carries [szhint:10 | seq:36] (see guid.h).  A rank mints the
 * seqs of the blocks it homes, and only those, from ONE counter shared by its
 * runtime threads, workers and progress threads alike: a thread claims chunks
 * of it and consumes each through a private cursor — the fast path is a plain
 * thread-local increment, the shared counter is touched once per chunk.  Seq
 * 0 is never minted. */
#define ARTS_GUID_DB_CHUNK ((uint64_t)1 << 14)

/* This rank's seq counter, the next unclaimed seq: set to 1 by
 * arts_guid_node_geometry_init before the runtime threads are created (thread
 * creation publishes it), 0 before that and after the cleanup.  An ID
 * counter: its accesses carry only its own value, since disjointness comes
 * from its RMWs alone. */
static _Atomic(uint64_t) db_seq_next;

struct db_seq_cursor_s {
  uint64_t cur;
  uint64_t end;
};
static ARTS_THREAD_LOCAL struct db_seq_cursor_s *t_db_cursor = NULL;
/* Every thread parks its cursor here (own slot, written once at lazy alloc)
 * so global cleanup can free what thread-local storage would strand. */
static struct db_seq_cursor_s **db_cursor_registry = NULL;

/* Claim `count` consecutive seqs on this rank's counter.  One atom is both
 * the count and the decision: concurrent claimants receive disjoint spans by
 * the definition of fetch-add, so contiguity and exclusivity need no lock and
 * no observe-then-claim step.  The bound is checked on the RETURNED base — a
 * pre-read check would itself be an observe-then-claim race. */
static uint64_t db_seq_claim(uint64_t count) {
  uint64_t base =
      atomic_fetch_add_explicit(&db_seq_next, count, memory_order_relaxed);
  if (base == 0) {
    /* DB mints require the counter the node geometry opens; reaching here
     * first is an initialization-order bug, not a recoverable state. */
    ARTS_ERROR("GUID generation: the DB seq counter is not initialized");
  }
  if (base + count > ARTS_GUID_DB_SEQ_MASK + 1) {
    ARTS_ERROR("GUID generation failed: DB seq space exhausted (home %u)",
               arts_global_rank_id);
  }
  return base;
}

static uint64_t db_seq_mint_one(void) {
  if (t_db_cursor == NULL) {
    t_db_cursor = (struct db_seq_cursor_s *)arts_calloc(
        1, sizeof(struct db_seq_cursor_s));
    if (db_cursor_registry != NULL) {
      db_cursor_registry[arts_thread_info.thread_id] = t_db_cursor;
    }
  }
  struct db_seq_cursor_s *c = t_db_cursor;
  if (c->cur == c->end) {
    c->cur = db_seq_claim(ARTS_GUID_DB_CHUNK);
    c->end = c->cur + ARTS_GUID_DB_CHUNK;
  }
  return c->cur++;
}

/* A thread's counter rows: one per (home, flat kind), the event's then the
 * EDT's. */
#define GUID_FLAT_KINDS 2u

uint64_t *arts_guid_generator_get_key(unsigned int rank, unsigned int type) {
  assert((type == ARTS_GUID_EVENT || type == ARTS_GUID_EDT) &&
         "only an EDT's or an event's key is counted");
  return &arts_node_info.keys[arts_thread_info.thread_id]
                             [(rank * GUID_FLAT_KINDS) +
                              (type == ARTS_GUID_EDT ? 1u : 0u)];
}

/* The first key of the calling thread's flat-kind block. */
static inline uint64_t thread_block_base(void) {
  return arts_guid_flat_base +
         (arts_guid_keys_per_thread * (uint64_t)arts_thread_info.thread_id);
}

/* The home a GUID is minted for: a rank of this run.  The caller resolves
 * the hint sentinels (ARTS_HINT_CURRENT_RANK, ARTS_HINT_ROUND_ROBIN) before
 * the encoder, and a run has at most ARTS_GUID_RANK_COUNT_MAX ranks, so a
 * home that passes fits the rank field. */
static void guid_home_check(unsigned int rank) {
  if (rank >= arts_global_rank_count) {
    /* The flat mint indexes each thread's counter row by home, sized to the
     * live rank count — an out-of-range home would be a heap write, not a
     * bad key.  Reject loudly at the boundary instead. */
    ARTS_ERROR("GUID encode: home rank %u out of range (ranks %u)", rank,
               arts_global_rank_count);
  }
}

arts_guid_t arts_guid_create_for_rank_internal(unsigned int rank,
                                               unsigned int type,
                                               unsigned int guid_count) {
  guid_home_check(rank);
  if (type == ARTS_GUID_DB) {
    ARTS_ERROR("GUID encode: a data block's GUID is minted by its create");
  }
  uint64_t key = 0;
  uint64_t *key_ptr = arts_guid_generator_get_key(rank, type);
  uint64_t value = *key_ptr;
  if (value + guid_count < arts_guid_keys_per_thread) {
    key = value + thread_block_base();
    (*key_ptr) += guid_count;
  } else {
    ARTS_ERROR("GUID generation failed: out of keys");
  }
  return ARTS_GUID_MAKE_FLAT(type, rank, key);
}

arts_guid_t arts_guid_create_for_rank(unsigned int rank, unsigned int type) {
  return arts_guid_create_for_rank_internal(rank, type, 1);
}

arts_guid_t arts_db_guid_mint(uint64_t len) {
  return ARTS_GUID_DB_MAKE(arts_global_rank_id, arts_db_szhint_encode(len),
                           db_seq_mint_one());
}

void arts_guid_generator_cleanup() {
  if (db_cursor_registry != NULL) {
    for (uint64_t t = 0; t < arts_guid_table_count; t++) {
      arts_free(db_cursor_registry[t]);
    }
    arts_free((void *)db_cursor_registry);
    db_cursor_registry = NULL;
  }
  /* The calling thread's cursor was in the registry. */
  t_db_cursor = NULL;
  atomic_store_explicit(&db_seq_next, (uint64_t)0, memory_order_relaxed);
}

void arts_guid_node_geometry_init(void) {
  /* Every key a thread mints lies in a range only it draws from, fixed by
   * values every rank shares (the key widths, the rank count) and its own
   * rank and thread ids.  Flat keys: rank r owns [r*S, (r+1)*S) with
   * S = 2^50 / N, and its thread t the block of arts_guid_keys_per_thread keys
   * from arts_guid_flat_base + t * arts_guid_keys_per_thread, so no rank's
   * thread count matters to another's.  DB seqs: a rank mints only the seqs
   * of the blocks it homes, so its whole seq space is its own. */
  uint64_t nrank = arts_global_rank_count ? arts_global_rank_count : 1;
  arts_guid_table_count = arts_node_info.total_thread_count;
  uint64_t slice = ((uint64_t)1 << ARTS_GUID_KEY_BITS) / nrank;
  arts_guid_keys_per_thread =
      arts_guid_table_count ? slice / arts_guid_table_count : 0;
  arts_guid_flat_base = slice * arts_global_rank_id;
  arts_guid_flat_slice = slice;

  /* Seq 0 stays unused. */
  atomic_store_explicit(&db_seq_next, (uint64_t)1, memory_order_relaxed);
  db_cursor_registry = (struct db_seq_cursor_s **)arts_calloc(
      arts_guid_table_count, sizeof(struct db_seq_cursor_s *));
}

void arts_guid_key_generator_init() {
  /* One counter per (rank, flat kind) in this thread's block, owned by this
   * thread alone. */
  arts_node_info.keys[arts_thread_info.thread_id] = (uint64_t *)arts_malloc(
      sizeof(uint64_t) * GUID_FLAT_KINDS * arts_global_rank_count);
  for (unsigned int i = 0; i < GUID_FLAT_KINDS * arts_global_rank_count; i++) {
    arts_node_info.keys[arts_thread_info.thread_id][i] = 1;
  }
}

/* The kind decode: arts_guid_get_kind and the range entries read a kind
 * through it alone.  A word with a zero rank field names nothing; otherwise a
 * clear lowest bit is a block's name and the tag tells an EDT from an event.
 * It answers for an object's own name, never for a value. */
static inline arts_guid_kind_t guid_kind_of(arts_guid_t guid) {
  if (ARTS_GUID_RANK_FIELD(guid) == 0) {
    return ARTS_GUID_RESERVED;
  }
  if (!ARTS_GUID_IS_FLAT(guid)) {
    return ARTS_GUID_DB;
  }
  return ARTS_GUID_TAG(guid) == ARTS_GUID_TAG_EDT ? ARTS_GUID_EDT
                                                  : ARTS_GUID_EVENT;
}

arts_guid_kind_t arts_guid_get_kind(arts_guid_t guid) {
  return guid_kind_of(guid);
}

unsigned int arts_guid_get_rank(arts_guid_t guid) {
  return (unsigned int)ARTS_GUID_GET_RANK(guid);
}

bool arts_guid_is_local(arts_guid_t guid) {
  return (arts_global_rank_id == arts_guid_get_rank(guid));
}

arts_guid_t arts_guid_reserve(arts_guid_kind_t kind, unsigned int rank) {
  if (kind != ARTS_GUID_EDT && kind != ARTS_GUID_EVENT) {
    ARTS_ERROR("arts_guid_reserve: kind %u cannot be reserved: only EDT and "
               "event GUIDs are, and a data block's GUID is issued by its "
               "create",
               (unsigned int)kind);
  }
  if (rank == ARTS_HINT_CURRENT_RANK) {
    rank = arts_global_rank_id;
  }
  return arts_guid_create_for_rank_internal(rank, (unsigned int)kind, 1);
}

arts_guid_t arts_guid_reserve_range(arts_guid_kind_t kind, unsigned int size,
                                    unsigned int rank) {
  if (kind != ARTS_GUID_EDT && kind != ARTS_GUID_EVENT) {
    ARTS_ERROR("arts_guid_reserve_range: kind %u cannot be reserved: only "
               "EDT and event GUIDs are, and a data block's GUID is issued by "
               "its create",
               (unsigned int)kind);
  }
  if (!size) {
    return NULL_GUID;
  }
  if (rank == ARTS_HINT_ROUND_ROBIN) {
    /* arts_guid_from_index plants labeled GUIDs at (idx%nrank,
     * base + idx/nrank) on every rank, so the SAME span [base, base+stride)
     * must be claimed on EVERY home's counter. */
    unsigned int nrank = arts_global_rank_count ? arts_global_rank_count : 1;
    /* ceil(size / nrank), with no sum that can wrap. */
    unsigned int stride = size / nrank + (size % nrank != 0);
    /* Per-thread counters, no concurrent writer on this row — the
     * read-max-store sequence is single-threaded by construction. */
    uint64_t base_value = 1;
    for (unsigned int r = 0; r < nrank; r++) {
      uint64_t v = *arts_guid_generator_get_key(r, (unsigned int)kind);
      if (v > base_value) {
        base_value = v;
      }
    }
    if (base_value + stride >= arts_guid_keys_per_thread) {
      ARTS_ERROR("GUID range reservation failed: thread key space exhausted");
    }
    for (unsigned int r = 0; r < nrank; r++) {
      *arts_guid_generator_get_key(r, (unsigned int)kind) = base_value + stride;
    }
    uint64_t encoded_key = base_value + thread_block_base();
    return ARTS_GUID_MAKE_FLAT((unsigned int)kind, ARTS_DISTRIBUTED_RANK,
                               encoded_key);
  }
  if (rank == ARTS_HINT_CURRENT_RANK) {
    rank = arts_global_rank_id;
  }
  return arts_guid_create_for_rank_internal(rank, (unsigned int)kind, size);
}

/* A range is a range of EDTs or of events; any other kind, a data block's
 * GUID or NULL_GUID among them, names no range. */
static inline void range_kind_check(const char *entry, arts_guid_t range_guid) {
  unsigned int kind = (unsigned int)guid_kind_of(range_guid);
  if (kind != ARTS_GUID_EDT && kind != ARTS_GUID_EVENT) {
    ARTS_ERROR("%s: GUID %lu is no range of EDTs or events", entry,
               (unsigned long)range_guid);
  }
}

arts_guid_t arts_guid_from_index(arts_guid_t range_guid, unsigned int idx) {
  range_kind_check("arts_guid_from_index", range_guid);
  if (ARTS_GUID_GET_RANK(range_guid) == ARTS_DISTRIBUTED_RANK) {
    /* Round-robin distribution: home = idx % nrank, key offset = idx / nrank.
     * Same (range, idx) on every rank yields the same GUID. */
    unsigned int nrank = arts_global_rank_count ? arts_global_rank_count : 1;
    unsigned int home = idx % nrank;
    uint64_t key = ARTS_GUID_FLAT_KEY(range_guid) + (idx / nrank);
    return ARTS_GUID_MAKE_FLAT(guid_kind_of(range_guid), home, key);
  }
  /* idx steps the key, above the tag.  An idx inside the range keeps it in
   * the key field (the caller's bound; nothing checks it), and past the key
   * field the carry reaches the rank field. */
  return (arts_guid_t)((uint64_t)range_guid +
                       ((uint64_t)idx << ARTS_GUID_KEY_SHIFT));
}

int64_t arts_guid_index_from(arts_guid_t range_guid, arts_guid_t guid) {
  range_kind_check("arts_guid_index_from", range_guid);
  if (guid_kind_of(range_guid) != guid_kind_of(guid)) {
    return -1;
  }
  if (ARTS_GUID_GET_RANK(range_guid) == ARTS_DISTRIBUTED_RANK) {
    /* Inverse of round-robin: idx = key_offset * nrank + home. */
    unsigned int nrank = arts_global_rank_count ? arts_global_rank_count : 1;
    uint64_t base_key = ARTS_GUID_FLAT_KEY(range_guid);
    uint64_t guid_key = ARTS_GUID_FLAT_KEY(guid);
    if (guid_key < base_key) {
      return -1;
    }
    unsigned int home = (unsigned int)ARTS_GUID_GET_RANK(guid);
    if (home >= nrank) {
      return -1;
    }
    return (int64_t)(((guid_key - base_key) * nrank) + home);
  }
  if (ARTS_GUID_GET_RANK(range_guid) != ARTS_GUID_GET_RANK(guid)) {
    return -1;
  }
  uint64_t start_key = ARTS_GUID_FLAT_KEY(range_guid);
  uint64_t check_key = ARTS_GUID_FLAT_KEY(guid);
  if (check_key < start_key) {
    return -1;
  }
  return (int64_t)(check_key - start_key);
}

uint64_t arts_guid_hash_key(arts_guid_t guid) {
  uint64_t key = arts_guid_route_key(guid);
  return key % (uint64_t)arts_node_info.gpu;
}

/* ── The class table ─────────────────────────────────────────────────────────
 * Row h's stride is 64 * 2^(exp - 1) * q with q = 32 + man (exp > 0), or
 * 64 * q with q = max(man, 1) (exp = 0), so s = ceil(log2 stride) is the
 * stride's power of two plus ceil(log2 q), and
 * mul = ceil(2^(63 + s) / stride) = ceil(2^(63 + ceil(log2 q)) / q). */
#define DB_CLASS_Q(h)                                                          \
  (((h) >> 5) != 0u ? 32u + ((h) & 31u) : ((h) & 31u) > 1u ? ((h) & 31u) : 1u)
#define DB_CLASS_CEIL_LOG2(q)                                                  \
  ((q) > 32u   ? 6u                                                            \
   : (q) > 16u ? 5u                                                            \
   : (q) > 8u  ? 4u                                                            \
   : (q) > 4u  ? 3u                                                            \
   : (q) > 2u  ? 2u                                                            \
   : (q) > 1u  ? 1u                                                            \
               : 0u)
#define DB_CLASS_MUL(h)                                                        \
  ((uint64_t)((((arts_uint128_t)1                                              \
                << (63u + DB_CLASS_CEIL_LOG2(DB_CLASS_Q(h)))) +                \
               DB_CLASS_Q(h) - 1u) /                                           \
              DB_CLASS_Q(h)))
#define DB_CLASS_ROW(h) {ARTS_DB_STRIDE_OF_HINT(h), DB_CLASS_MUL(h)}
#define DB_CLASS_EXP(e)                                                        \
  DB_CLASS_ROW((e) * 32u + 0u), DB_CLASS_ROW((e) * 32u + 1u),                  \
      DB_CLASS_ROW((e) * 32u + 2u), DB_CLASS_ROW((e) * 32u + 3u),              \
      DB_CLASS_ROW((e) * 32u + 4u), DB_CLASS_ROW((e) * 32u + 5u),              \
      DB_CLASS_ROW((e) * 32u + 6u), DB_CLASS_ROW((e) * 32u + 7u),              \
      DB_CLASS_ROW((e) * 32u + 8u), DB_CLASS_ROW((e) * 32u + 9u),              \
      DB_CLASS_ROW((e) * 32u + 10u), DB_CLASS_ROW((e) * 32u + 11u),            \
      DB_CLASS_ROW((e) * 32u + 12u), DB_CLASS_ROW((e) * 32u + 13u),            \
      DB_CLASS_ROW((e) * 32u + 14u), DB_CLASS_ROW((e) * 32u + 15u),            \
      DB_CLASS_ROW((e) * 32u + 16u), DB_CLASS_ROW((e) * 32u + 17u),            \
      DB_CLASS_ROW((e) * 32u + 18u), DB_CLASS_ROW((e) * 32u + 19u),            \
      DB_CLASS_ROW((e) * 32u + 20u), DB_CLASS_ROW((e) * 32u + 21u),            \
      DB_CLASS_ROW((e) * 32u + 22u), DB_CLASS_ROW((e) * 32u + 23u),            \
      DB_CLASS_ROW((e) * 32u + 24u), DB_CLASS_ROW((e) * 32u + 25u),            \
      DB_CLASS_ROW((e) * 32u + 26u), DB_CLASS_ROW((e) * 32u + 27u),            \
      DB_CLASS_ROW((e) * 32u + 28u), DB_CLASS_ROW((e) * 32u + 29u),            \
      DB_CLASS_ROW((e) * 32u + 30u), DB_CLASS_ROW((e) * 32u + 31u)

static_assert(sizeof(arts_db_class_t) == 16, "four rows to a cache line");

const arts_db_class_t arts_db_class_table[ARTS_DB_CLASS_COUNT + 1] = {
    DB_CLASS_EXP(0u),  DB_CLASS_EXP(1u),  DB_CLASS_EXP(2u),  DB_CLASS_EXP(3u),
    DB_CLASS_EXP(4u),  DB_CLASS_EXP(5u),  DB_CLASS_EXP(6u),  DB_CLASS_EXP(7u),
    DB_CLASS_EXP(8u),  DB_CLASS_EXP(9u),  DB_CLASS_EXP(10u), DB_CLASS_EXP(11u),
    DB_CLASS_EXP(12u), DB_CLASS_EXP(13u), DB_CLASS_EXP(14u), DB_CLASS_EXP(15u),
    DB_CLASS_EXP(16u), DB_CLASS_EXP(17u), DB_CLASS_EXP(18u), DB_CLASS_EXP(19u),
    DB_CLASS_EXP(20u), DB_CLASS_EXP(21u), DB_CLASS_EXP(22u), DB_CLASS_EXP(23u),
    DB_CLASS_EXP(24u), DB_CLASS_EXP(25u), DB_CLASS_EXP(26u), DB_CLASS_EXP(27u),
    DB_CLASS_EXP(28u), DB_CLASS_EXP(29u), DB_CLASS_EXP(30u), DB_CLASS_EXP(31u)};

/* ── szhint encode/decode ───────────────────────────────────────────────────
 * [exp:5 | man:5] over 64-byte granules (see guid.h).  Encoding rounds UP so
 * the decoded bound always covers the size. */

/* Defined on [0, ARTS_DB_SIZE_MAX], the lengths a create accepts. */
uint64_t arts_db_szhint_encode(uint64_t size_bytes) {
  assert(size_bytes <= ARTS_DB_SIZE_MAX &&
         "a create refuses a block past ARTS_DB_SIZE_MAX");
  uint64_t g = (size_bytes >> 6) + ((size_bytes & 63) != 0); /* ceil, no wrap */
  if (g < 32) {
    return g; /* exp 0: exact */
  }
  /* Normalize to (32+man) << (exp-1), man in [0,31], rounding the mantissa
   * up.  A carry out of the mantissa bumps the exponent (g was a power-step
   * boundary). */
  unsigned exp = 64 - (unsigned)__builtin_clzll(g) - 5; /* g >= 32 => >= 1 */
  uint64_t man = ((g + (((uint64_t)1 << (exp - 1)) - 1)) >> (exp - 1)) - 32;
  if (man > 31) {
    exp++;
    man = ((g + (((uint64_t)1 << (exp - 1)) - 1)) >> (exp - 1)) - 32;
  }
  return ((uint64_t)exp << 5) | man;
}
