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
#ifndef ARTS_GAS_GUID_H
#define ARTS_GAS_GUID_H
#include "arts.h"
#include <assert.h> /* static_assert, in C and in C++ */
#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file guid.h
 * @brief GUID layout and low-level GUID manipulation functions.
 *
 * A GUID is a 64-bit word whose top 12 bits are its rank field F, the home
 * rank plus one.  F = 0 is no name: NULL_GUID and the route table's key
 * markers have it, as small values do.  F = 4095 appears only in a
 * round-robin range's start word.  No bit is a kind:
 *
 * | Bits 63–52    | Bits 51–2   | Bits 1–0 |
 * |:-------------:|:-----------:|:--------:|
 * | rank + 1 (12) | key (50)    | tag (2)  |   an EDT (tag 11), an event (01)
 *
 * | Bits 63–52    | Bits 51–42  | Bits 41–0       |
 * |:-------------:|:-----------:|:---------------:|
 * | rank + 1 (12) | szhint (10) | position (42)   |   a data block's word
 *
 * - **rank** — a run has at most ARTS_RANK_LIMIT (4094) ranks, so every name
 *   is 2^52 or more read unsigned, and a name homed on rank 2047 or above is
 *   negative as an arts_guid_t.
 * - **key**  — an EDT's or an event's flat key.  Arithmetic on such a GUID
 *   (a range's i-th member is its start word plus i << 2) steps in units of
 *   the key and never reaches the tag.
 * - **tag**  — the lowest bit is set in every EDT's and event's word and clear
 *   in every block's start; bit 1 tells an EDT from an event.
 *
 * arts_guid_get_kind decodes: F = 0 → RESERVED; bit 0 clear → DB; tag 01 →
 * EVENT; tag 11 → EDT.  It answers for an object's own name, a block's start
 * included; a word inside a block may decode as any kind.
 *
 * All field access uses portable shift/mask macros — no C bitfield structs,
 * no endianness dependence.
 *
 * @note This is an internal header.  User code should include @c arts.h.
 */

/* ── GUID field dimensions ─────────────────────────────────────────────── */

#define ARTS_GUID_KEY_BITS 50
#define ARTS_GUID_RANK_BITS 12

/* ── Field positions (bit offset from LSB) ─────────────────────────────── */

#define ARTS_GUID_KEY_SHIFT 2
#define ARTS_GUID_RANK_SHIFT (ARTS_GUID_KEY_SHIFT + ARTS_GUID_KEY_BITS)

/* ── Per-field masks (in field-local position) ─────────────────────────── */

#define ARTS_GUID_KEY_MASK (((uint64_t)1 << ARTS_GUID_KEY_BITS) - 1)
#define ARTS_GUID_RANK_MASK (((uint64_t)1 << ARTS_GUID_RANK_BITS) - 1)

/** An event's tag and an EDT's (bits 1–0). */
#define ARTS_GUID_TAG_EVENT 1u
#define ARTS_GUID_TAG_EDT 3u

static_assert(ARTS_GUID_RANK_SHIFT + ARTS_GUID_RANK_BITS == 64,
              "the rank field is the word's top bits");
static_assert(ARTS_GUID_RANK_SHIFT == ARTS_WORD_RANK_SHIFT,
              "every GUID's rank field is the public layout's");

/* ── Extraction macros ─────────────────────────────────────────────────── */

/** The rank field F (bits 63–52): the home rank plus one, 0 in no name. */
#define ARTS_GUID_RANK_FIELD(g) ((uint64_t)(g) >> ARTS_GUID_RANK_SHIFT)

/** The home rank, F − 1 modulo 2^12: NULL_GUID and every other word with
 *  F = 0 decode to 4095, a round-robin range's start word (F = 4095) to
 *  ARTS_DISTRIBUTED_RANK; neither is a rank of any run. */
#define ARTS_GUID_GET_RANK(g)                                                  \
  ((ARTS_GUID_RANK_FIELD(g) + ARTS_GUID_RANK_MASK) & ARTS_GUID_RANK_MASK)

/** Whether the lowest bit is set: it is in every EDT's and event's word and
 *  in no block's start. */
#define ARTS_GUID_IS_FLAT(g) (((uint64_t)(g) & 1u) != 0)

/** The two lowest bits: an EDT's or an event's tag. */
#define ARTS_GUID_TAG(g)                                                       \
  ((unsigned int)((uint64_t)(g) & (((uint64_t)1 << ARTS_GUID_KEY_SHIFT) - 1)))

/** An EDT's or an event's flat key (bits 51–2). */
#define ARTS_GUID_FLAT_KEY(g)                                                  \
  (((uint64_t)(g) >> ARTS_GUID_KEY_SHIFT) & ARTS_GUID_KEY_MASK)

/* ── Construction macro ────────────────────────────────────────────────── */

/** Build an EDT's or an event's GUID from its kind (ARTS_GUID_EDT or
 *  ARTS_GUID_EVENT), home rank (a rank of the run, or ARTS_DISTRIBUTED_RANK)
 *  and flat key. */
#define ARTS_GUID_MAKE_FLAT(kind, rank, key)                                   \
  ((arts_guid_t)(((((uint64_t)(rank) + 1) & ARTS_GUID_RANK_MASK)               \
                  << ARTS_GUID_RANK_SHIFT) |                                   \
                 (((uint64_t)(key) & ARTS_GUID_KEY_MASK)                       \
                  << ARTS_GUID_KEY_SHIFT) |                                    \
                 ((unsigned int)(kind) == (unsigned int)ARTS_GUID_EDT          \
                      ? (uint64_t)ARTS_GUID_TAG_EDT                            \
                      : (uint64_t)ARTS_GUID_TAG_EVENT)))

/* ── A data block's word ───────────────────────────────────────────────────
 *
 * Below the rank field a block's word carries its size class and a position
 * (arts.h: ARTS_WORD_CLASS_SHIFT, ARTS_WORD_POSITION_MASK):
 *
 * | Bits 51–42  | Bits 41–0                          |
 * |:-----------:|:----------------------------------:|
 * | szhint (10) | position = slot * stride + offset  |
 *
 * **szhint** is the block's class: an upper bound on its size in 64-byte
 * granules, in a floating [exp:5 | man:5] form:
 *   exp == 0 : bound = man granules (exact for sizes < 32 granules)
 *   exp >  0 : bound = (32 + man) << (exp - 1)   (overshoot <= 1/32)
 * Every word of a block carries its block's bound: the create that makes the
 * block issues its name from the block's length (arts_db_name_issue), and the
 * lengths a create accepts, [0, ARTS_DB_SIZE_MAX], all encode below the
 * all-ones value, which is no class.  The bound lets any holder of the name
 * allocate a transfer landing for its first fetch without asking the home for
 * the size.  Encoding rounds UP, so bound >= exact always.
 *
 * **position**: the block's name, its start, is the position slot * stride
 * of its class (ARTS_DB_STRIDE_OF_HINT), the slot issued by the home's
 * allocator of names; the word start + k, for k below the block's length,
 * names the block and its byte k.  A class's slots times its stride is below
 * 2^42, so every word of a block keeps its rank and class fields, and a
 * start's bit 0 is clear.
 */

#define ARTS_GUID_DB_SZHINT_BITS (ARTS_WORD_RANK_SHIFT - ARTS_WORD_CLASS_SHIFT)
#define ARTS_GUID_DB_SZHINT_SHIFT ARTS_WORD_CLASS_SHIFT
#define ARTS_GUID_DB_SZHINT_MASK (((uint64_t)1 << ARTS_GUID_DB_SZHINT_BITS) - 1)

/** A slot is below 2^ARTS_GUID_DB_SLOT_BITS: the smallest stride is 64. */
#define ARTS_GUID_DB_SLOT_BITS (ARTS_WORD_CLASS_SHIFT - 6)

static_assert(ARTS_GUID_DB_SZHINT_SHIFT + ARTS_GUID_DB_SZHINT_BITS ==
                  ARTS_GUID_RANK_SHIFT,
              "a block's word fills the bits below the rank field");
static_assert(ARTS_DB_CLASS_COUNT == ARTS_GUID_DB_SZHINT_MASK,
              "the class field's all-ones value is no class");

/** A block's word's 10-bit size hint, its class (bits 51–42). */
#define ARTS_GUID_DB_GET_SZHINT(g)                                             \
  (((uint64_t)(g) >> ARTS_GUID_DB_SZHINT_SHIFT) & ARTS_GUID_DB_SZHINT_MASK)

/** The word of a data block from its home rank, size hint and position,
 *  each field as given: a start only where @p position is a multiple of the
 *  class's stride. */
#define ARTS_GUID_DB_WORD(rank, szhint, position)                              \
  ((arts_guid_t)(((((uint64_t)(rank) + 1) & ARTS_GUID_RANK_MASK)               \
                  << ARTS_GUID_RANK_SHIFT) |                                   \
                 (((uint64_t)(szhint) & ARTS_GUID_DB_SZHINT_MASK)              \
                  << ARTS_GUID_DB_SZHINT_SHIFT) |                              \
                 ((uint64_t)(position) & ARTS_WORD_POSITION_MASK)))

/** Encode a byte size in [0, ARTS_DB_SIZE_MAX] into the 10-bit szhint field
 *  (ceil — the decoded bound always covers the size).  A Debug build asserts
 *  the range; arts_db_create refuses a longer block before it issues. */
uint64_t arts_db_szhint_encode(uint64_t size_bytes);

/** The name of slot @p slot of class @p cls homed on @p rank: the start
 *  slot * stride.  Pure arithmetic: no table. */
static inline arts_guid_t arts_db_name_make(unsigned int rank, unsigned int cls,
                                            uint64_t slot) {
  return ARTS_GUID_DB_WORD(rank, cls, slot * ARTS_DB_STRIDE_OF_HINT(cls));
}

/** The slot of @p word: its position divided by its class's stride, exact on
 *  every word (the division arts_db_offset makes, through the same row). */
static inline uint64_t arts_db_name_slot(arts_guid_t word) {
  const arts_db_class_t *row =
      &arts_db_class_table[ARTS_GUID_DB_GET_SZHINT(word)];
  uint64_t p = (uint64_t)word & ARTS_WORD_POSITION_MASK;
  unsigned int s = 64u - (unsigned int)__builtin_clzll(row->stride - 1u);
  return (uint64_t)((__extension__(unsigned __int128)(p + p) * row->mul) >>
                    64) >>
         s;
}

/**
 * @brief Mint an EDT's or an event's GUID homed on @p rank.
 *
 * Takes the next key of the calling thread's counter for (@p rank, @p type)
 * and builds the GUID of kind @p type from it.
 *
 * @param rank  Home rank, a rank of this run.
 * @param type  Object kind (@ref arts_guid_kind_t), passed as unsigned int
 *              (callers may supply pre-cast values).  A flat kind only:
 *              ARTS_GUID_DB ends the run, since a data block's name is
 *              issued by its create (arts_db_name_issue).
 * @return A new GUID.
 */
arts_guid_t arts_guid_create_for_rank(unsigned int rank, unsigned int type);

/* The GUID geometry, written once by arts_guid_node_geometry_init before the
 * runtime threads are created; every thread only reads it, after the thread
 * creation that publishes it.  Each rank's flat keys are a slice of
 * arts_guid_flat_slice = 2^50 / N keys, this rank's from arts_guid_flat_base.
 * arts_guid_table_count is the rank's thread count (and the number of its
 * route tables); thread t mints from the block of arts_guid_keys_per_thread
 * keys at arts_guid_flat_base + t * arts_guid_keys_per_thread, and the last
 * arts_guid_flat_slice mod arts_guid_table_count keys of a slice are never
 * minted. */
extern uint64_t arts_guid_table_count;
extern uint64_t arts_guid_keys_per_thread;
extern uint64_t arts_guid_flat_base;
extern uint64_t arts_guid_flat_slice;

/** Set the GUID geometry, once, before the runtime threads are created.
 *  Reads arts_global_rank_id, arts_global_rank_count and
 *  arts_node_info.total_thread_count. */
void arts_guid_node_geometry_init(void);

/** Initialize the calling thread's GUID key counters. */
void arts_guid_key_generator_init();

/** The dense key the route table places a GUID by, and the GPU placement
 *  hashes: an EDT's or an event's flat key (bit 0 set: the bits below the
 *  rank field without the tag, below 2^50), and a block's [szhint | slot]
 *  (bit 0 clear: below 2^46, the slot through the class table).  Consecutive
 *  keys of one thread, and consecutive slots of one home and class, are
 *  consecutive dense keys; for the classes of stride 64 a start's key is its
 *  bits 51–6. */
static inline uint64_t arts_guid_route_key(arts_guid_t guid) {
  uint64_t w = (uint64_t)guid & (((uint64_t)1 << ARTS_GUID_RANK_SHIFT) - 1);
  if (ARTS_GUID_IS_FLAT(w)) {
    return w >> ARTS_GUID_KEY_SHIFT;
  }
  return (ARTS_GUID_DB_GET_SZHINT(w) << ARTS_GUID_DB_SLOT_BITS) |
         arts_db_name_slot((arts_guid_t)w);
}

/**
 * @brief The GPU a GUID hashes to.
 *
 * @param guid GUID to hash.
 * @return Its route key modulo the node's GPU count.
 */
uint64_t arts_guid_hash_key(arts_guid_t guid);

/** Sentinel rank value marking a "distributed" GUID range: a range GUID
 *  returned by @c arts_guid_reserve_range(kind, size, ARTS_HINT_ROUND_ROBIN)
 *  is encoded with it, so its rank field is 4095.
 *  @c arts_guid_from_index / @c arts_guid_index_from detect this marker
 *  and place individual GUIDs round-robin across ranks (home = idx % nrank).
 *  A real rank is below it: a run has at most ARTS_RANK_LIMIT ranks. */
#define ARTS_DISTRIBUTED_RANK 0xFFEu

static_assert(ARTS_DISTRIBUTED_RANK == ARTS_RANK_LIMIT &&
                  ARTS_DISTRIBUTED_RANK + 1u == ARTS_GUID_RANK_MASK,
              "the sentinel's field is the rank field's last value");

#ifdef __cplusplus
}
#endif

#endif
