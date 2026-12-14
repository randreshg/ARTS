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
#include "arts/gas/db_names.h"

#include <assert.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/edt_context.h" /* the EDT a create that finds no name runs */
#include "arts/gas/db_lease.h"   /* B, the batch bound */
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/utils/malloc.h"
#include "arts/utils/stdatomic_compat.h"

/* ── Test seams (db_names.h) ───────────────────────────────────────────────── */

#ifndef ARTS_DB_NAMES_POINT
#define ARTS_DB_NAMES_POINT(site, cls, arg)                                    \
  ((void)(site), (void)(cls), (void)(arg), arts_sched_fuzz_point())
#endif
#ifndef ARTS_DB_NAMES_WINDOW
#define ARTS_DB_NAMES_WINDOW(site, cls, arg) ((void)(site), (void)(cls), (void)(arg))
#endif
#ifndef ARTS_DB_NAMES_WRITE
#define ARTS_DB_NAMES_WRITE(site, cls) ((void)(site), (void)(cls))
#endif
#ifndef ARTS_DB_NAMES_CHUNK_SHIFT
#define ARTS_DB_NAMES_CHUNK_SHIFT 9u
#endif
#ifndef ARTS_DB_NAMES_SEGMENT_SHIFT
#define ARTS_DB_NAMES_SEGMENT_SHIFT 9u
#endif
#ifndef ARTS_DB_NAMES_PAGE_SHIFT
#define ARTS_DB_NAMES_PAGE_SHIFT 9u
#endif
#ifndef ARTS_DB_NAMES_SLOTS_OF
#define ARTS_DB_NAMES_SLOTS_OF(cls, slots) ((void)(cls), (slots))
#endif
#ifndef ARTS_DB_NAMES_MAGAZINE_OF
#define ARTS_DB_NAMES_MAGAZINE_OF(cls, slots, threads)                         \
  ((void)(cls), arts_db_names_magazine_size((slots), (threads)))
#endif
#ifndef ARTS_DB_NAMES_DEPOT_OF
#define ARTS_DB_NAMES_DEPOT_OF(cls, threads)                                   \
  ((void)(cls), arts_db_names_depot_entries(threads))
#endif
#ifndef ARTS_DB_NAMES_WAIT_NS
#define ARTS_DB_NAMES_WAIT_NS (5ull * 1000000000ull)
#endif
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) && !defined(ARTS_DB_NAMES_RING_OF)
#define ARTS_DB_NAMES_RING_OF(cls, slots, threads)                             \
  ((void)(cls), arts_db_names_ring_size((slots), (threads)))
#endif

#define NAMES_CS ((unsigned int)(ARTS_DB_NAMES_CHUNK_SHIFT))
#define NAMES_SS ((unsigned int)(ARTS_DB_NAMES_SEGMENT_SHIFT))
#define NAMES_PS ((unsigned int)(ARTS_DB_NAMES_PAGE_SHIFT))

/* ── Structure ─────────────────────────────────────────────────────────────
 *
 * The bitmap of returned slots: level 0 is chunks of 2^CS bits, a set bit a
 * returned, free slot; a segment holds up to 2^SS chunks and, as level 1, a
 * summary of one bit per chunk; level 2, top, has one bit per segment and
 * level 3, top's summary, one bit per 2^CS bits of top.  A class has only
 * the levels its slots need, and its root is the one unit of its highest
 * level, which no bit covers.  A covering bit set means "the unit below may
 * hold a set bit"; every covering bit is set by a mark after the bits it
 * covers, and is cleared only by an emptier that then reads the unit again
 * and marks it again if it is not empty.
 *
 * A bitmap word: a give's level-0 fetch_or is a release that heads a release
 * sequence every later RMW of the word continues, and a take's level-0
 * fetch_and is an acquire that reads from it, so the giver's history (the old
 * block's retire) happens-before the taker's use of the slot.  At levels 1 to
 * 3 marks and clears are acq_rel RMWs: an emptier's clear later in a word's
 * order than a mark synchronizes with it, so the emptier's re-read sees the
 * level-0 bits that mark covered (same-word pairing of two RMWs).  Scans,
 * "all zero" checks and re-reads are relaxed: an RMW decides, and nothing is
 * dereferenced on a scanned value. */
typedef _Atomic(uint64_t) names_word_t;

/* A segment's words, its summary then its chunks, each part a whole number of
 * cache lines; zero-filled when installed.  A page's entry: one segment's
 * pointer.  A root's entry: one page's pointer.  Every pointer of the
 * structure is installed once by a compare-and-swap from NULL (acq_rel on
 * success, acquire on failure; a loser frees its untouched copy) and loaded
 * with acquire, so a loaded structure is seen zero-filled or later; NULL
 * means "nothing here" to a scan and is a defect to a mark. */
typedef _Atomic(names_word_t *) names_segment_ptr_t;
typedef _Atomic(names_segment_ptr_t *) names_page_ptr_t;

/* A depot entry's state word: [filling : 1 | readers : 25 | count : 6].  A
 * fill is a CAS from 0 to filling (acquire on success: the copies of every
 * earlier reader, whose drops are in the release sequence the zero word
 * ends, happen-before its writes of the slot numbers), then its writes, then
 * a release store of the count; a claim is a CAS that takes k off a non-zero
 * count and adds a reader (acquire on success: it reads the fill's store or
 * an RMW of its release sequence, so the fill's writes and the giver's
 * history happen-before its copy), then its copy of the k slot numbers at
 * [count - k, count) of the count it read, then a release drop of its
 * reader.  A failed CAS is followed by a fresh load of that word, never by a
 * pass-over.  The slot numbers are plain: written between a fill's two steps,
 * read between a claim and its drop. */
#define NAMES_ENTRY_COUNT 0x3fu
#define NAMES_ENTRY_READER 0x40u
#define NAMES_ENTRY_FILLING 0x80000000u

/* One class: a read-mostly line and a written line. */
struct db_names_class_s {
  /* Written by node init before any runtime thread exists (thread creation
   * publishes them), then only read. */
  uint64_t stride;
  uint64_t slots;
  uint64_t segments;
  uint32_t mag;     /* M */
  uint32_t half;    /* floor(M / 2) */
  uint32_t entries; /* E */
  uint32_t levels;
  /* Installed on demand as above.  The root and its pages, the segments and
   * top by the taker of fresh slots, before it hands on a slot they cover;
   * the depot (E state words, 16 to a line, then each entry's room for half
   * slot numbers) with the class's first magazine. */
  _Atomic(names_page_ptr_t *) root;
  _Atomic(names_word_t *) top_words;
  _Atomic(_Atomic(uint32_t) *) depot;
  /* The frontier: slots [0, next) left it.  Relaxed: a fresh slot was never
   * named, so leaving the frontier carries nothing. */
  _Atomic(uint64_t) next ARTS_ALIGNED_MAX;
  /* avail = F + D + B - R - P.  A give's add is a release RMW after its
   * publication; a reservation is a CAS, acq_rel on success and relaxed when
   * it fails or reads zero, so a taker whose reservation reads a give's add
   * (or a later RMW of the word) sees that give's names. */
  _Atomic(uint64_t) avail;
  /* One count per rank, the names a batch handed that rank whose creates
   * have not arrived: installed by a release compare-and-swap from NULL at
   * the class's first batch (a loser frees its own copy) and loaded with
   * acquire.  The counts and share_in, the shares' creates arrived, are
   * relaxed RMWs: values no access orders. */
  _Atomic(_Atomic(uint32_t) *) refill_out;
  _Atomic(uint64_t) share_in;
} ARTS_ALIGNED_MAX;

static_assert(sizeof(struct db_names_class_s) == 2 * ARTS_CACHE_LINE_SIZE,
              "a class is a read-mostly line and a written line");

/* A runtime thread's magazine of one class, last in first out: slot[n - 1]
 * is the newest.  Plain: only its thread writes it, and the teardown or a
 * census reads it after every take and give happened-before. */
struct db_names_magazine_s {
  uint32_t n;
  uint32_t pad;
  uint64_t slot[];
};

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
/* A runtime thread's ring of one class: the names it handed back last,
 * oldest at slot[head], n of them.  Plain, as a magazine. */
struct db_names_ring_s {
  uint32_t n;
  uint32_t head;
  uint64_t slot[];
};
#endif

/* A runtime thread's table: its id (the search start) and its magazine of
 * each class, made at its first take or give of the class (and its ring of
 * each class, made at its first give of the class).  Plain, as a
 * magazine. */
struct db_names_thread_s {
  unsigned int tid;
  struct db_names_magazine_s *mag[ARTS_DB_CLASS_COUNT];
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  struct db_names_ring_s *ring[ARTS_DB_CLASS_COUNT];
#endif
};

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
static_assert(sizeof(struct db_names_thread_s) ==
                  8192 + ARTS_DB_CLASS_COUNT * sizeof(void *),
              "a thread's table is 8 KiB, and its rings' pointers");
#else
static_assert(sizeof(struct db_names_thread_s) == 8192,
              "a thread's table is 8 KiB");
#endif

static struct db_names_class_s names_class[ARTS_DB_CLASS_COUNT];

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
/* R of each class, fixed by node init before any runtime thread exists. */
static uint32_t names_ring_cap[ARTS_DB_CLASS_COUNT];
/* The names issued and not handed back, every class: one relaxed RMW per
 * take and per hand-back, a value only.  A reader running beside the rounds
 * orders its load after a round's hand-back through its acquire of the count
 * of outstanding destroy rounds that ARTS_DEBUG_LANDING_BALANCE keeps, whose
 * release each give precedes.  The teardown reads it after every thread's
 * stop. */
static _Atomic(uint64_t) names_issued_count;
#endif

/* Every runtime thread's table by thread id, so the teardown reaches the
 * magazines of threads that have exited.  Allocated by node init; slot t is
 * written once by thread t's init and read only after every thread
 * stopped. */
static struct db_names_thread_s **names_threads;
static unsigned int names_thread_count;

/* The calling thread's table; NULL in a foreign thread.  Read by every issue
 * and give, so reached through the initial-exec model (defs.h). */
static ARTS_THREAD_LOCAL_IE struct db_names_thread_s *names_self;

/* ── Geometry ───────────────────────────────────────────────────────────── */

static inline uint64_t names_words(uint64_t bits) { return (bits + 63u) >> 6; }

/* ── Shares and the frontier's mapping ────────────────────────────────────
 *
 * Of class c's slots on this rank h, rank r != h holds the share [r k, (r+1)
 * k) by rule, k = floor(slots / (F R)); the frontier counts the others,
 * slots' = slots - (R - 1) k of them, by a fresh index f: f names slot h k +
 * f while f < k (h's own slice), and (R - 1) k + f after (the slots past
 * every share), so a take never issues another rank's share. */
static inline unsigned int names_ranks(void) {
  return arts_global_rank_count ? arts_global_rank_count : 1u;
}

static inline uint64_t names_share_of(const struct db_names_class_s *c) {
  return c->slots / ((uint64_t)ARTS_DB_NAMES_SHARE_DIVISOR * names_ranks());
}

static inline uint64_t names_fresh_slots(const struct db_names_class_s *c) {
  return c->slots - (uint64_t)(names_ranks() - 1u) * names_share_of(c);
}

static inline uint64_t names_fresh_slot(uint64_t k, uint64_t f) {
  return f < k ? (uint64_t)arts_global_rank_id * k + f
               : (uint64_t)(names_ranks() - 1u) * k + f;
}

/* Slot s's fresh index, or UINT64_MAX for another rank's share. */
static inline uint64_t names_slot_fresh(uint64_t k, uint64_t s) {
  uint64_t own = (uint64_t)arts_global_rank_id * k;
  if (s >= (uint64_t)names_ranks() * k) {
    return s - (uint64_t)(names_ranks() - 1u) * k;
  }
  return s >= own && s < own + k ? s - own : UINT64_MAX;
}

static inline uint64_t names_line_words(uint64_t words) {
  return (words + 7u) & ~(uint64_t)7u;
}

static inline uint64_t names_summary_words(void) {
  return names_line_words(names_words((uint64_t)1 << NAMES_SS));
}

static inline uint64_t names_top_summary_words(void) {
  return names_line_words(names_words((uint64_t)1 << NAMES_CS));
}

static inline uint64_t names_chunks(const struct db_names_class_s *c) {
  uint64_t n = (c->slots + ((uint64_t)1 << NAMES_CS) - 1) >> NAMES_CS;
  return n ? n : 1u;
}

static inline uint64_t names_segment_chunks(const struct db_names_class_s *c,
                                            uint64_t g) {
  uint64_t left = names_chunks(c) - (g << NAMES_SS);
  uint64_t full = (uint64_t)1 << NAMES_SS;
  return left < full ? left : full;
}

static inline uint64_t names_top_units(const struct db_names_class_s *c) {
  return (c->segments + ((uint64_t)1 << NAMES_CS) - 1) >> NAMES_CS;
}

static inline uint64_t names_pages(const struct db_names_class_s *c) {
  return (c->segments + ((uint64_t)1 << NAMES_PS) - 1) >> NAMES_PS;
}

static inline size_t names_depot_state_bytes(const struct db_names_class_s *c) {
  return (size_t)((c->entries + 15u) & ~15u) * sizeof(uint32_t);
}

static inline uint64_t *names_entry_room(const struct db_names_class_s *c,
                                         _Atomic(uint32_t) * entry_words, uint32_t e) {
  return (uint64_t *)((char *)entry_words + names_depot_state_bytes(c)) +
         (size_t)e * c->half;
}

/* log2 of a level-k unit's bits: a segment's summary has one per chunk; a
 * chunk, a unit of top and top's summary have 2^CS. */
static inline unsigned int names_unit_shift(unsigned int level) {
  return level == 1 ? NAMES_SS : NAMES_CS;
}

/* The unit of level k that covers unit x of level k - 1. */
static inline uint64_t names_parent(unsigned int k, uint64_t x) {
  return x >> names_unit_shift(k);
}

/* The level-k unit holding slot s's bit or covering bit. */
static inline uint64_t names_unit_of(unsigned int k, uint64_t s) {
  switch (k) {
  case 0:
    return s >> NAMES_CS;
  case 1:
    return s >> (NAMES_CS + NAMES_SS);
  default:
    return s >> (2u * NAMES_CS + NAMES_SS);
  }
}

static names_word_t *names_segment(struct db_names_class_s *c, uint64_t g) {
  names_page_ptr_t *pages =
      atomic_load_explicit(&c->root, memory_order_acquire);
  if (pages == NULL) {
    return NULL;
  }
  names_segment_ptr_t *page =
      atomic_load_explicit(&pages[g >> NAMES_PS], memory_order_acquire);
  if (page == NULL) {
    return NULL;
  }
  return atomic_load_explicit(&page[g & (((uint64_t)1 << NAMES_PS) - 1)],
                              memory_order_acquire);
}

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
/* Segment g's chunk words.  Under the name quarantine the segment's issued
 * bitmap follows them, as many words, one bit per slot as the chunks have:
 * a slot's bit is set while the slot is issued and not handed back.  It is
 * installed with the segment, so every slot ever issued has its word. */
static inline uint64_t names_segment_chunk_words(const struct db_names_class_s *c,
                                                 uint64_t g) {
  return names_line_words(names_words(names_segment_chunks(c, g) << NAMES_CS));
}

/* The issued words of slot s's segment, NULL when it was never installed;
 * *k the index of s's word among them and *bit its bit. */
static names_word_t *names_issued_words(struct db_names_class_s *c, uint64_t s,
                                        uint64_t *k, uint64_t *bit) {
  const unsigned int seg_shift = NAMES_CS + NAMES_SS;
  const uint64_t in_seg = s & (((uint64_t)1 << seg_shift) - 1);
  uint64_t g = s >> seg_shift;
  names_word_t *seg = names_segment(c, g);
  *k = in_seg >> 6;
  *bit = (uint64_t)1 << (in_seg & 63);
  return seg != NULL
             ? seg + names_summary_words() + names_segment_chunk_words(c, g)
             : NULL;
}
#endif

/* 2^shift bits of words w from bit off: a unit. */
struct names_unit_s {
  names_word_t *w;
  uint64_t off;
  unsigned int shift;
};

/* Unit x of level k; false when a pointer on its way is NULL. */
static bool names_unit(struct db_names_class_s *c, unsigned int k, uint64_t x,
                       struct names_unit_s *u) {
  names_word_t *p;
  uint64_t first = 0, off = 0;
  switch (k) {
  case 0:
    p = names_segment(c, x >> NAMES_SS);
    first = names_summary_words();
    off = (x & (((uint64_t)1 << NAMES_SS) - 1)) << NAMES_CS;
    break;
  case 1:
    p = names_segment(c, x);
    break;
  case 2:
    p = atomic_load_explicit(&c->top_words, memory_order_acquire);
    first = names_top_summary_words();
    off = x << NAMES_CS;
    break;
  default:
    p = atomic_load_explicit(&c->top_words, memory_order_acquire);
    break;
  }
  u->w = p != NULL ? p + first : NULL;
  u->off = off;
  u->shift = names_unit_shift(k);
  return p != NULL;
}

/* A structure a slot handed on, or a unit reached through, is installed:
 * its absence is a defect, which a Debug build reports. */
#ifndef NDEBUG
#define NAMES_MUST(found, cls, k, x)                                           \
  do {                                                                         \
    if (!(found)) {                                                            \
      ARTS_ERROR("data block names: size class %u: no structure holds unit "  \
                 "%lu of level %u",                                            \
                 (cls), (unsigned long)(x), (unsigned int)(k));                \
    }                                                                          \
  } while (0)
#else
#define NAMES_MUST(found, cls, k, x) ((void)(found))
#endif

static inline uint64_t names_unit_word_count(const struct names_unit_s *u) {
  return u->shift >= 6 ? (uint64_t)1 << (u->shift - 6) : 1u;
}

static inline uint64_t names_unit_mask(const struct names_unit_s *u) {
  return u->shift >= 6 ? ~(uint64_t)0
                       : (((uint64_t)1 << (1u << u->shift)) - 1)
                             << (u->off & 63);
}

static bool names_unit_empty(const struct names_unit_s *u) {
  uint64_t n = names_unit_word_count(u), base = u->off >> 6;
  uint64_t mask = names_unit_mask(u);
  for (uint64_t i = 0; i < n; i++) {
    if ((atomic_load_explicit(&u->w[base + i], memory_order_relaxed) & mask) !=
        0) {
      return false;
    }
  }
  return true;
}

/* The bit of level k + 1 that covers unit x of level k (k + 1 below the
 * class's levels). */
struct names_bit_s {
  names_word_t *bit_word;
  uint64_t mask;
};

static bool names_cover(struct db_names_class_s *c, unsigned int k, uint64_t x,
                        struct names_bit_s *b) {
  uint64_t i = x, first = 0;
  names_word_t *p;
  switch (k) {
  case 0:
    i = x & (((uint64_t)1 << NAMES_SS) - 1);
    p = names_segment(c, x >> NAMES_SS);
    break;
  case 1:
    p = atomic_load_explicit(&c->top_words, memory_order_acquire);
    first = names_top_summary_words();
    break;
  default:
    p = atomic_load_explicit(&c->top_words, memory_order_acquire);
    break;
  }
  b->bit_word = NULL;
  b->mask = (uint64_t)1 << (i & 63);
  if (p == NULL) {
    return false;
  }
  b->bit_word = p + first + (i >> 6);
  return true;
}

/* ── Installs ──────────────────────────────────────────────────────────── */

static names_page_ptr_t *names_install_root(struct db_names_class_s *c,
                                            unsigned int cls) {
  names_page_ptr_t *have = atomic_load_explicit(&c->root, memory_order_acquire);
  if (have != NULL) {
    return have;
  }
  names_page_ptr_t *mine = (names_page_ptr_t *)arts_calloc_aligned(
      names_pages(c), sizeof(names_page_ptr_t), ARTS_CACHE_LINE_SIZE);
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
  if (atomic_compare_exchange_strong_explicit(&c->root, &have, mine,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    return mine;
  }
  arts_free(mine);
  return have;
}

static names_segment_ptr_t *names_install_page(struct db_names_class_s *c,
                                               unsigned int cls,
                                               names_page_ptr_t *pages,
                                               uint64_t p) {
  names_segment_ptr_t *have =
      atomic_load_explicit(&pages[p], memory_order_acquire);
  if (have != NULL) {
    return have;
  }
  uint64_t left = c->segments - (p << NAMES_PS);
  uint64_t full = (uint64_t)1 << NAMES_PS;
  names_segment_ptr_t *mine = (names_segment_ptr_t *)arts_calloc_aligned(
      left < full ? left : full, sizeof(names_segment_ptr_t),
      ARTS_CACHE_LINE_SIZE);
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
  if (atomic_compare_exchange_strong_explicit(&pages[p], &have, mine,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
    return mine;
  }
  arts_free(mine);
  return have;
}

static void names_install_segment(struct db_names_class_s *c, unsigned int cls,
                                  names_segment_ptr_t *page, uint64_t g) {
  names_segment_ptr_t *seg_ptr = &page[g & (((uint64_t)1 << NAMES_PS) - 1)];
  names_word_t *have = atomic_load_explicit(seg_ptr, memory_order_acquire);
  if (have != NULL) {
    return;
  }
  uint64_t words =
      names_summary_words() +
      names_line_words(names_words(names_segment_chunks(c, g) << NAMES_CS));
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  words += names_segment_chunk_words(c, g);
#endif
  names_word_t *mine = (names_word_t *)arts_calloc_aligned(
      words, sizeof(names_word_t), ARTS_CACHE_LINE_SIZE);
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
  if (!atomic_compare_exchange_strong_explicit(seg_ptr, &have, mine,
                                               memory_order_acq_rel,
                                               memory_order_acquire)) {
    arts_free(mine);
  }
}

static void names_install_top(struct db_names_class_s *c, unsigned int cls) {
  names_word_t *have = atomic_load_explicit(&c->top_words, memory_order_acquire);
  if (have != NULL) {
    return;
  }
  uint64_t words =
      names_top_summary_words() +
      names_line_words(names_words(names_top_units(c) << NAMES_CS));
  names_word_t *mine = (names_word_t *)arts_calloc_aligned(
      words, sizeof(names_word_t), ARTS_CACHE_LINE_SIZE);
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
  if (!atomic_compare_exchange_strong_explicit(&c->top_words, &have, mine,
                                               memory_order_acq_rel,
                                               memory_order_acquire)) {
    arts_free(mine);
  }
}

/* Every structure that covers slots [lo, hi). */
static void names_install(struct db_names_class_s *c, unsigned int cls,
                          uint64_t lo, uint64_t hi) {
  names_page_ptr_t *pages = names_install_root(c, cls);
  for (uint64_t g = lo >> (NAMES_CS + NAMES_SS);
       g <= (hi - 1) >> (NAMES_CS + NAMES_SS); g++) {
    names_install_segment(c, cls,
                          names_install_page(c, cls, pages, g >> NAMES_PS), g);
  }
  if (c->levels >= 3) {
    names_install_top(c, cls);
  }
}

/* ── Marks and clears ──────────────────────────────────────────────────── */

/* The covering bits of unit y of level k and of its ancestors, unconditionally:
 * one acq_rel fetch_or per level from k + 1 to the root's. */
static void names_climb(struct db_names_class_s *c, unsigned int cls,
                        unsigned int k, uint64_t y) {
  for (; k + 1 < c->levels; k++) {
    struct names_bit_s b;
    NAMES_MUST(names_cover(c, k, y, &b), cls, k, y);
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_MARK, cls, k + 1);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_MARK, cls);
    atomic_fetch_or_explicit(b.bit_word, b.mask, memory_order_acq_rel);
    y = names_parent(k + 1, y);
  }
}

/* Unit x of level k (below the root's level) was found empty: clear its
 * covering bit, read the unit again and, if it is not empty, mark that bit
 * again and climb; otherwise go on one level up while the covering unit is
 * empty too.  Between the clear and the re-mark the unit's later bits are
 * hidden from searches; the window holds no allocation, system call, lock or
 * wait. */
static void names_clear_check(struct db_names_class_s *c, unsigned int cls,
                              unsigned int k, uint64_t x) {
  for (;;) {
    struct names_bit_s b;
    NAMES_MUST(names_cover(c, k, x, &b), cls, k, x);
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_CLEAR, cls, k + 1);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_CLEAR, cls);
    atomic_fetch_and_explicit(b.bit_word, ~b.mask, memory_order_acq_rel);
    ARTS_DB_NAMES_WINDOW(ARTS_DB_NAMES_IN_CLEARED, cls, k + 1);
    struct names_unit_s u;
    NAMES_MUST(names_unit(c, k, x, &u), cls, k, x);
    if (!names_unit_empty(&u)) {
      ARTS_DB_NAMES_WINDOW(ARTS_DB_NAMES_IN_REMARK, cls, k + 1);
      ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_IN_REMARK, cls);
      atomic_fetch_or_explicit(b.bit_word, b.mask, memory_order_acq_rel);
      names_climb(c, cls, k + 1, names_parent(k + 1, x));
      return;
    }
    if (k + 2 >= c->levels) {
      return;
    }
    x = names_parent(k + 1, x);
    k++;
    NAMES_MUST(names_unit(c, k, x, &u), cls, k, x);
    if (!names_unit_empty(&u)) {
      return;
    }
  }
}

static void names_sort(uint64_t *s, uint32_t n) {
  for (uint32_t i = 1; i < n; i++) {
    uint64_t v = s[i];
    uint32_t j = i;
    for (; j > 0 && s[j - 1] > v; j--) {
      s[j] = s[j - 1];
    }
    s[j] = v;
  }
}

/* Marks n slots (sorted here) from level 0 up: one release fetch_or per
 * distinct level-0 word, then one acq_rel fetch_or per distinct covering word
 * at each level above, each after every bit below it. */
static void names_mark(struct db_names_class_s *c, unsigned int cls,
                       uint64_t *s, uint32_t n) {
  const unsigned int seg_shift = NAMES_CS + NAMES_SS;
  const uint64_t in_seg = ((uint64_t)1 << seg_shift) - 1;
  names_sort(s, n);
  for (uint32_t i = 0; i < n;) {
    uint64_t g = s[i] >> seg_shift, wi = (s[i] & in_seg) >> 6, bits = 0;
    uint32_t j = i;
    for (; j < n && s[j] >> seg_shift == g && (s[j] & in_seg) >> 6 == wi; j++) {
      bits |= (uint64_t)1 << (s[j] & in_seg & 63);
    }
    names_word_t *seg = names_segment(c, g);
#ifndef NDEBUG
    if (seg == NULL) {
      ARTS_ERROR("data block names: size class %u: a mark found no segment "
                 "for slot %lu",
                 cls, (unsigned long)s[i]);
    }
#endif
    names_word_t *give_word = seg + names_summary_words() + wi;
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_MARK, cls, 0);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_MARK, cls);
    uint64_t old =
        atomic_fetch_or_explicit(give_word, bits, memory_order_release);
#ifndef NDEBUG
    /* Sees a name given twice only when its first copy is in the bitmap: one
     * resting in a magazine or a depot entry is not seen here (the name
     * quarantine's issued bitmap sees one that arrives while the name is out
     * of use, at the hand-back). */
    if ((old & bits) != 0) {
      ARTS_ERROR("data block names: size class %u: slot %lu given while "
                 "already free",
                 cls,
                 (unsigned long)((g << seg_shift) + (wi << 6) +
                                 (uint64_t)__builtin_ctzll(old & bits)));
    }
#else
    (void)old;
#endif
    i = j;
  }
  /* Every covering bit is written, never tested first: a setter that read
   * the bit as set and skipped the write would pair, store then load, with an
   * emptier that cleared it and re-read the unit before this mark's lower
   * bit, and both could stand down with the names hidden. */
  for (unsigned int k = 0; k + 1 < c->levels; k++) {
    names_word_t *bit_word = NULL;
    uint64_t bits = 0, last = UINT64_MAX;
    for (uint32_t i = 0; i < n; i++) {
      uint64_t x = names_unit_of(k, s[i]);
      if (x == last) {
        continue;
      }
      last = x;
      struct names_bit_s b;
      NAMES_MUST(names_cover(c, k, x, &b), cls, k, x);
      if (b.bit_word == bit_word) {
        bits |= b.mask;
        continue;
      }
      if (bit_word != NULL) {
        ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_MARK, cls, k + 1);
        ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_MARK, cls);
        atomic_fetch_or_explicit(bit_word, bits, memory_order_acq_rel);
      }
      bit_word = b.bit_word;
      bits = b.mask;
    }
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_MARK, cls, k + 1);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_MARK, cls);
    atomic_fetch_or_explicit(bit_word, bits, memory_order_acq_rel);
  }
}

/* A give's add, after its publication. */
static void names_add(struct db_names_class_s *c, unsigned int cls,
                      uint64_t n) {
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_ADD, cls, n);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_ADD, cls);
  atomic_fetch_add_explicit(&c->avail, n, memory_order_release);
}

/* ── The depot ─────────────────────────────────────────────────────────── */

/* Fills the first entry found empty with n slot numbers; false when none
 * is. */
static bool names_fill(struct db_names_class_s *c, unsigned int cls,
                       _Atomic(uint32_t) * entry_words, const uint64_t *s, uint32_t n) {
  for (uint32_t e = 0; e < c->entries; e++) {
    uint32_t seen = atomic_load_explicit(&entry_words[e], memory_order_relaxed);
    if (seen != 0) {
      continue;
    }
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_FILL, cls, e);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_FILL, cls);
    if (!atomic_compare_exchange_strong_explicit(&entry_words[e], &seen,
                                                 NAMES_ENTRY_FILLING,
                                                 memory_order_acquire,
                                                 memory_order_relaxed)) {
      continue;
    }
    memcpy(names_entry_room(c, entry_words, e), s, (size_t)n * sizeof(uint64_t));
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_PUBLISH, cls, e);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_PUBLISH, cls);
    atomic_store_explicit(&entry_words[e], n, memory_order_release);
    return true;
  }
  return false;
}

/* Claims from every entry that has a count, from entry 0; returns what is
 * still owed. */
static uint64_t names_claim(struct db_names_class_s *c, unsigned int cls,
                            _Atomic(uint32_t) * entry_words, uint64_t owed,
                            uint64_t **out) {
  for (uint32_t e = 0; e < c->entries && owed != 0; e++) {
    uint32_t seen = atomic_load_explicit(&entry_words[e], memory_order_relaxed);
    while ((seen & NAMES_ENTRY_COUNT) != 0) {
      uint32_t have = seen & NAMES_ENTRY_COUNT;
      uint32_t k = owed < have ? (uint32_t)owed : have;
      ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_CLAIM, cls, e);
      ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_CLAIM, cls);
      if (atomic_compare_exchange_strong_explicit(
              &entry_words[e], &seen, seen - k + NAMES_ENTRY_READER, memory_order_acquire,
              memory_order_relaxed)) {
        ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_COPY, cls, e);
        memcpy(*out, names_entry_room(c, entry_words, e) + (have - k),
               (size_t)k * sizeof(uint64_t));
        *out += k;
        owed -= k;
        ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_DROP, cls, e);
        ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_DROP, cls);
        atomic_fetch_sub_explicit(&entry_words[e], NAMES_ENTRY_READER,
                                  memory_order_release);
        break;
      }
    }
  }
  return owed;
}

/* ── Take ─────────────────────────────────────────────────────────────── */

struct names_take_s {
  struct db_names_class_s *c;
  unsigned int cls;
  unsigned int tid; /* the search start; 0 in a foreign thread */
  uint64_t owed;
  uint64_t *out;
};

enum { NAMES_NOTHING, NAMES_TOOK, NAMES_RESTART };

/* The lowest k set bits of v. */
static inline uint64_t names_lowest(uint64_t v, uint64_t k) {
  uint64_t m = 0;
  for (; v != 0 && k != 0; k--) {
    uint64_t b = v & (~v + 1u);
    m |= b;
    v ^= b;
  }
  return m;
}

static bool names_chunk_empty_but(const struct names_unit_s *u, uint64_t wi) {
  uint64_t n = names_unit_word_count(u), base = u->off >> 6;
  for (uint64_t i = 0; i < n; i++) {
    if (i != wi &&
        atomic_load_explicit(&u->w[base + i], memory_order_relaxed) != 0) {
      return false;
    }
  }
  return true;
}

/* Takes from chunk ch: up to the owed number of the lowest set bits of a word
 * by one acquire fetch_and; a take that leaves the chunk empty runs its
 * clear-check. */
static int names_take_chunk(struct names_take_s *tk, uint64_t ch,
                            const struct names_unit_s *u) {
  struct db_names_class_s *c = tk->c;
  uint64_t n = names_unit_word_count(u), base = u->off >> 6;
  uint64_t mask = names_unit_mask(u);
  uint64_t first = (ch >> NAMES_SS) << (NAMES_CS + NAMES_SS);
  bool any = false, took = false;
  for (uint64_t i = 0; i < n && tk->owed != 0; i++) {
    uint64_t wi = (tk->tid + i) & (n - 1);
    uint64_t v =
        atomic_load_explicit(&u->w[base + wi], memory_order_relaxed) & mask;
    if (v == 0) {
      continue;
    }
    any = true;
    uint64_t m = names_lowest(v, tk->owed);
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_TAKE, tk->cls, m);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_TAKE, tk->cls);
    names_word_t *take_word = &u->w[base + wi];
    uint64_t old =
        atomic_fetch_and_explicit(take_word, ~m, memory_order_acquire);
    for (uint64_t got = old & m; got != 0; got &= got - 1) {
      *tk->out++ =
          first + ((base + wi) << 6) + (uint64_t)__builtin_ctzll(got);
      tk->owed--;
      took = true;
    }
    if ((old & ~m & mask) == 0 && names_chunk_empty_but(u, wi)) {
      if (c->levels > 1) {
        names_clear_check(c, tk->cls, 0, ch);
      }
      return took ? NAMES_TOOK : NAMES_RESTART;
    }
  }
  if (took) {
    return NAMES_TOOK;
  }
  if (!any) {
    if (c->levels > 1) {
      names_clear_check(c, tk->cls, 0, ch);
      return NAMES_RESTART;
    }
    return NAMES_NOTHING;
  }
  return NAMES_RESTART;
}

/* Descends from unit x of level k: through the set bits of each unit, from
 * the thread's start, to a chunk.  A unit below the root found empty is
 * clear-checked and the descent starts again from the root; a set bit over a
 * NULL pointer is passed over. */
static int names_descend(struct names_take_s *tk, unsigned int k, uint64_t x) {
  struct db_names_class_s *c = tk->c;
  struct names_unit_s u;
  if (!names_unit(c, k, x, &u)) {
    return NAMES_NOTHING;
  }
  if (k == 0) {
    return names_take_chunk(tk, x, &u);
  }
  uint64_t n = names_unit_word_count(&u), base = u.off >> 6;
  uint64_t mask = names_unit_mask(&u);
  unsigned int lo = u.shift < 6 ? (unsigned int)(u.off & 63) : 0u;
  bool any = false;
  for (uint64_t i = 0; i < n; i++) {
    uint64_t wi = (tk->tid + i) & (n - 1);
    uint64_t v =
        atomic_load_explicit(&u.w[base + wi], memory_order_relaxed) & mask;
    for (; v != 0; v &= v - 1) {
      any = true;
      uint64_t b = (wi << 6) + (uint64_t)__builtin_ctzll(v) - lo;
      int r = names_descend(tk, k - 1, (x << u.shift) + b);
      if (r != NAMES_NOTHING) {
        return r;
      }
    }
  }
  if (!any && k + 1 < c->levels) {
    names_clear_check(c, tk->cls, k, x);
    return NAMES_RESTART;
  }
  return NAMES_NOTHING;
}

/* Bound on an obtain's wait for an emptier's re-read and re-mark, a few
 * atomics with no allocation, system call, lock or wait inside them; anything
 * near it is a lost slot or a lost step. */
struct names_wait_s {
  struct timespec t0;
  unsigned int spins;
};

static void names_wait_expired(const struct names_take_s *tk, uint64_t ns) {
  struct db_names_class_s *c = tk->c;
  char counts[512];
  size_t len = 0;
  _Atomic(uint32_t) *entry_words = atomic_load_explicit(&c->depot, memory_order_acquire);
  if (entry_words == NULL) {
    (void)snprintf(counts, sizeof(counts), "none");
  } else {
    counts[0] = '\0';
    for (uint32_t e = 0; e < c->entries && len < sizeof(counts); e++) {
      int k = snprintf(counts + len, sizeof(counts) - len, "%s%u",
                       e ? "," : "",
                       atomic_load_explicit(&entry_words[e], memory_order_relaxed) &
                           NAMES_ENTRY_COUNT);
      len += k > 0 ? (size_t)k : 0u;
    }
  }
  (void)ns;
  unsigned long avail_now =
      (unsigned long)atomic_load_explicit(&c->avail, memory_order_relaxed);
  unsigned long next_now =
      (unsigned long)atomic_load_explicit(&c->next, memory_order_relaxed);
  ARTS_ERROR("arts_db_create: size class %u: a taker owing %lu names waited "
             "%g s (avail %lu, next %lu, depot %s)",
             tk->cls, (unsigned long)tk->owed,
             (double)(ARTS_DB_NAMES_WAIT_NS) / 1e9, avail_now, next_now,
             counts);
}

static void names_wait_tick(struct names_wait_s *w,
                            const struct names_take_s *tk) {
  if (w->spins++ == 0) {
    clock_gettime(CLOCK_MONOTONIC, &w->t0);
    return;
  }
  if ((w->spins & 1023u) != 0) {
    return;
  }
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  uint64_t ns = (uint64_t)(t.tv_sec - w->t0.tv_sec) * 1000000000ull +
                (uint64_t)t.tv_nsec - (uint64_t)w->t0.tv_nsec;
  if (ns > (uint64_t)(ARTS_DB_NAMES_WAIT_NS)) {
    names_wait_expired(tk, ns);
  }
  sched_yield();
}

/* The bitmap's part of a pass: descents from the root until nothing is owed
 * or the root shows nothing usable. */
static void names_bitmap(struct names_take_s *tk, struct names_wait_s *wait) {
  for (;;) {
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_DESCEND, tk->cls, 0);
    int r = names_descend(tk, tk->c->levels - 1u, 0);
    if (tk->owed == 0 || r == NAMES_NOTHING) {
      return;
    }
    if (r == NAMES_RESTART) {
      names_wait_tick(wait, tk);
    }
  }
}

/* The frontier's part of a pass: one fetch_add of fresh indices when next is
 * below slots', keeping the part below slots'; each index is mapped to its
 * slot, in at most two runs of consecutive slots (the indices below the
 * share k, then the rest), whose structures it installs first. */
static void names_fresh(struct names_take_s *tk) {
  struct db_names_class_s *c = tk->c;
  uint64_t fresh = names_fresh_slots(c);
  if (atomic_load_explicit(&c->next, memory_order_relaxed) >= fresh) {
    return;
  }
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_FRESH, tk->cls, tk->owed);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_FRESH, tk->cls);
  uint64_t base =
      atomic_fetch_add_explicit(&c->next, tk->owed, memory_order_relaxed);
  if (base >= fresh) {
    return;
  }
  uint64_t n = fresh - base < tk->owed ? fresh - base : tk->owed;
  uint64_t k = names_share_of(c);
  for (uint64_t f = base; f < base + n;) {
    uint64_t end = f < k && base + n > k ? k : base + n;
    uint64_t first = names_fresh_slot(k, f);
    names_install(c, tk->cls, first, first + (end - f));
    for (uint64_t i = 0; i < end - f; i++) {
      *tk->out++ = first + i;
    }
    f = end;
  }
  tk->owed -= n;
}

static void names_obtain(struct db_names_class_s *c, unsigned int cls,
                         unsigned int tid, uint64_t owed, uint64_t *out) {
  struct names_take_s tk = {c, cls, tid, owed, out};
  struct names_wait_s wait = {{0, 0}, 0};
  for (uint64_t pass = 0;; pass++) {
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_PASS, cls, pass);
    _Atomic(uint32_t) *entry_words =
        atomic_load_explicit(&c->depot, memory_order_acquire);
    if (entry_words != NULL) {
      tk.owed = names_claim(c, cls, entry_words, tk.owed, &tk.out);
      if (tk.owed == 0) {
        return;
      }
    }
    names_bitmap(&tk, &wait);
    if (tk.owed == 0) {
      return;
    }
    names_fresh(&tk);
    if (tk.owed == 0) {
      return;
    }
    names_wait_tick(&wait, &tk);
  }
}

static void names_class_full(const struct db_names_class_s *c,
                             unsigned int cls) {
  (void)c;
  arts_db_names_exhausted(cls, arts_global_rank_id,
                          arts_current_edt != NULL ? arts_current_edt->guid
                                                   : NULL_GUID);
}

static uint64_t names_reserve_some(struct db_names_class_s *c, unsigned int cls,
                                   uint64_t want) {
  uint64_t seen = atomic_load_explicit(&c->avail, memory_order_relaxed);
  for (;;) {
    if (seen == 0) {
      return 0;
    }
    uint64_t r = seen < want ? seen : want;
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_RESERVE, cls, 0);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_RESERVE, cls);
    if (atomic_compare_exchange_strong_explicit(&c->avail, &seen, seen - r,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
      return r;
    }
  }
}

static uint64_t names_reserve(struct db_names_class_s *c, unsigned int cls,
                              uint64_t want) {
  uint64_t r = names_reserve_some(c, cls, want);
  if (r == 0) {
    names_class_full(c, cls);
  }
  return r;
}

/* A thread's first use of a class: the class's depot if it has none yet,
 * then the thread's magazine, written whole now so that no first touch of it
 * falls later. */
static struct db_names_magazine_s *
names_magazine_make(struct db_names_class_s *c, unsigned int cls,
                    struct db_names_thread_s *t) {
  _Atomic(uint32_t) *entry_words = atomic_load_explicit(&c->depot, memory_order_acquire);
  if (entry_words == NULL) {
    _Atomic(uint32_t) *mine = (_Atomic(uint32_t) *)arts_calloc_aligned(
        1,
        names_depot_state_bytes(c) +
            (size_t)c->entries * c->half * sizeof(uint64_t),
        ARTS_CACHE_LINE_SIZE);
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
    ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
    if (!atomic_compare_exchange_strong_explicit(&c->depot, &entry_words, mine,
                                                 memory_order_acq_rel,
                                                 memory_order_acquire)) {
      arts_free(mine);
    }
  }
  size_t bytes =
      sizeof(struct db_names_magazine_s) + (size_t)c->mag * sizeof(uint64_t);
  struct db_names_magazine_s *m = (struct db_names_magazine_s *)arts_malloc(bytes);
  memset(m, 0, bytes);
  t->mag[cls] = m;
  return m;
}

/* The paths a take or a give leaves its magazine for stay out of line, so the
 * magazine's pop and push keep no frame. */
static ARTS_ATTRIBUTE(__noinline__) uint64_t
names_take_refill(struct db_names_class_s *c, unsigned int cls,
                  struct db_names_thread_s *t) {
  struct db_names_magazine_s *m = t->mag[cls];
  if (m == NULL) {
    m = names_magazine_make(c, cls, t);
  }
  uint64_t r = names_reserve(c, cls, c->half);
  names_obtain(c, cls, t->tid, r, m->slot);
  m->n = (uint32_t)r - 1u;
  return m->slot[m->n];
}

static ARTS_ATTRIBUTE(__noinline__) uint64_t
names_take_one(struct db_names_class_s *c, unsigned int cls,
               const struct db_names_thread_s *t) {
  uint64_t slot;
  names_reserve(c, cls, 1);
  names_obtain(c, cls, t != NULL ? t->tid : 0u, 1, &slot);
  return slot;
}

static inline uint64_t names_take(unsigned int cls) {
  assert(cls < ARTS_DB_CLASS_COUNT && "a name has a class");
  struct db_names_class_s *c = &names_class[cls];
  struct db_names_thread_s *t = names_self;
  if (ARTS_LIKELY(t != NULL && c->mag != 0)) {
    struct db_names_magazine_s *m = t->mag[cls];
    if (ARTS_LIKELY(m != NULL && m->n != 0)) {
      return m->slot[--m->n];
    }
    return names_take_refill(c, cls, t);
  }
  return names_take_one(c, cls, t);
}

/* ── Give ─────────────────────────────────────────────────────────────── */

/* A runtime thread's give into a magazine that is full or not yet made. */
static ARTS_ATTRIBUTE(__noinline__) void
names_give_flush(struct db_names_class_s *c, unsigned int cls,
                 struct db_names_thread_s *t, uint64_t slot) {
  struct db_names_magazine_s *m = t->mag[cls];
  if (m == NULL) {
    m = names_magazine_make(c, cls, t);
  } else {
    uint32_t h = c->half;
    ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_FLUSH, cls, h);
    _Atomic(uint32_t) *entry_words =
        atomic_load_explicit(&c->depot, memory_order_acquire);
    if (entry_words == NULL || !names_fill(c, cls, entry_words, m->slot, h)) {
      names_mark(c, cls, m->slot, h);
    }
    names_add(c, cls, h);
    memmove(m->slot, m->slot + h, (size_t)(m->n - h) * sizeof(uint64_t));
    m->n -= h;
  }
  m->slot[m->n++] = slot;
}

static ARTS_ATTRIBUTE(__noinline__) void
names_give_one(struct db_names_class_s *c, unsigned int cls, uint64_t slot) {
  names_mark(c, cls, &slot, 1);
  names_add(c, cls, 1);
}

static inline void names_give(unsigned int cls, uint64_t slot) {
  assert(cls < ARTS_DB_CLASS_COUNT && slot < names_class[cls].slots &&
         "a slot given back is one of its class");
  struct db_names_class_s *c = &names_class[cls];
  struct db_names_thread_s *t = names_self;
  if (ARTS_LIKELY(t != NULL && c->mag != 0)) {
    struct db_names_magazine_s *m = t->mag[cls];
    if (ARTS_LIKELY(m != NULL && m->n < c->mag)) {
      m->slot[m->n++] = slot;
      return;
    }
    names_give_flush(c, cls, t, slot);
    return;
  }
  names_give_one(c, cls, slot);
}

/* ── The name quarantine ───────────────────────────────────────────────── */

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
/* The take's mark of slot s issued, after the take obtained it.  Relaxed,
 * with its value used: the slot's history reaches this thread by the take's
 * own acquire, and an RMW reads the word's latest value, so of two takes of
 * one slot with no hand-back between them the later sees the earlier's bit,
 * ordered or not. */
static void names_issued_mark(unsigned int cls, uint64_t slot) {
  struct db_names_class_s *c = &names_class[cls];
  uint64_t k, bit;
  names_word_t *iw = names_issued_words(c, slot, &k, &bit);
  if (iw == NULL) {
    ARTS_ERROR("data block names: size class %u: no structure holds slot %lu "
               "it issued",
               cls, (unsigned long)slot);
  }
  uint64_t old = atomic_fetch_or_explicit(&iw[k], bit, memory_order_relaxed);
  if ((old & bit) != 0) {
    ARTS_ERROR("data block name %lu was issued twice",
               (unsigned long)arts_db_name_make(arts_global_rank_id, cls, slot));
  }
  atomic_fetch_add_explicit(&names_issued_count, 1u, memory_order_relaxed);
}

/* A give's hand-back: the slot's issued bit cleared, the count dropped.
 * Relaxed, with its value used: every legal hand-back follows its take by
 * happens-before (the block lived between them), and an RMW reads the
 * latest value, so a second hand-back made before the name is issued
 * again, or a hand-back of a slot never issued, sees the bit clear.  One
 * bit per slot cannot tell two lives apart: a second hand-back after a
 * reissue clears the later life's bit and is not seen here. */
static void names_hand_back(unsigned int cls, uint64_t slot) {
  struct db_names_class_s *c = &names_class[cls];
  uint64_t k = 0, bit = 0;
  names_word_t *iw =
      slot < c->slots ? names_issued_words(c, slot, &k, &bit) : NULL;
  if (iw == NULL ||
      (atomic_fetch_and_explicit(&iw[k], ~bit, memory_order_relaxed) & bit) ==
          0) {
    ARTS_ERROR("data block name %lu was handed back while not issued",
               (unsigned long)arts_db_name_make(arts_global_rank_id, cls, slot));
  }
  atomic_fetch_sub_explicit(&names_issued_count, 1u, memory_order_relaxed);
}

/* After its hand-back a name enters the giving runtime thread's ring of its
 * class, and the ring's oldest name, when the ring was full, goes on to the
 * allocator's give; without a ring (a foreign thread, R = 0) the name goes
 * on at once.  The ring is plain and thread-private: the allocator's give of
 * the name, later on this thread, carries the history it had at the
 * hand-back to its next take. */
static void names_ring_give(unsigned int cls, uint64_t slot) {
  struct db_names_thread_s *t = names_self;
  uint32_t cap = names_ring_cap[cls];
  if (t == NULL || cap == 0) {
    names_give(cls, slot);
    return;
  }
  struct db_names_ring_s *r = t->ring[cls];
  if (r == NULL) {
    size_t bytes = sizeof(struct db_names_ring_s) + (size_t)cap * sizeof(uint64_t);
    r = (struct db_names_ring_s *)arts_malloc(bytes);
    memset(r, 0, bytes);
    t->ring[cls] = r;
  }
  if (r->n < cap) {
    r->slot[(r->head + r->n) % cap] = slot;
    r->n++;
    return;
  }
  uint64_t oldest = r->slot[r->head];
  r->slot[r->head] = slot;
  r->head = (r->head + 1u) % cap;
  names_give(cls, oldest);
}

static inline uint64_t names_issue_slot(unsigned int cls) {
  uint64_t slot = names_take(cls);
  names_issued_mark(cls, slot);
  return slot;
}

static inline void names_return_slot(unsigned int cls, uint64_t slot) {
  names_hand_back(cls, slot);
  names_ring_give(cls, slot);
}

#define NAMES_TAKE(cls) names_issue_slot(cls)
#define NAMES_GIVE(cls, slot) names_return_slot(cls, slot)
#else
#define NAMES_TAKE(cls) names_take(cls)
#define NAMES_GIVE(cls, slot) names_give(cls, slot)
#endif

/* ── Entry points ──────────────────────────────────────────────────────── */

arts_guid_t arts_db_name_issue(uint64_t len) {
  unsigned int cls = (unsigned int)arts_db_szhint_encode(len);
  return arts_db_name_make(arts_global_rank_id, cls, NAMES_TAKE(cls));
}

void arts_db_name_give(arts_guid_t start) {
  unsigned int cls = (unsigned int)ARTS_GUID_DB_GET_SZHINT(start);
  uint64_t slot = arts_db_name_slot(start);
  assert(ARTS_GUID_GET_RANK(start) == arts_global_rank_id &&
         "a name is given back at its home");
  assert(start == arts_db_name_make(arts_global_rank_id, cls, slot) &&
         "a name given back is a start");
  NAMES_GIVE(cls, slot);
}

uint64_t arts_db_names_take(unsigned int cls) { return NAMES_TAKE(cls); }

void arts_db_names_give_slot(unsigned int cls, uint64_t slot) {
  NAMES_GIVE(cls, slot);
}

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
uint64_t arts_db_names_issued(void) {
  return atomic_load_explicit(&names_issued_count, memory_order_relaxed);
}
#endif

uint64_t arts_db_names_reserve(unsigned int cls, uint64_t want) {
  assert(cls < ARTS_DB_CLASS_COUNT && want != 0);
  return names_reserve(&names_class[cls], cls, want);
}

void arts_db_names_obtain(unsigned int cls, uint64_t count, uint64_t *out) {
  assert(cls < ARTS_DB_CLASS_COUNT);
  const struct db_names_thread_s *t = names_self;
  if (count != 0) {
    names_obtain(&names_class[cls], cls, t != NULL ? t->tid : 0u, count, out);
  }
}

/* ── Shares, refills and arrivals ──────────────────────────────────────── */

uint64_t arts_db_names_share(unsigned int cls) {
  assert(cls < ARTS_DB_CLASS_COUNT);
  unsigned int ranks = arts_global_rank_count ? arts_global_rank_count : 1u;
  return names_class[cls].slots /
         ((uint64_t)ARTS_DB_NAMES_SHARE_DIVISOR * ranks);
}

uint64_t arts_db_names_home_slots(unsigned int cls) {
  assert(cls < ARTS_DB_CLASS_COUNT);
  unsigned int ranks = arts_global_rank_count ? arts_global_rank_count : 1u;
  return names_class[cls].slots -
         (uint64_t)(ranks - 1u) * arts_db_names_share(cls);
}

uint64_t arts_db_names_reserve_some(unsigned int cls, uint64_t want) {
  assert(cls < ARTS_DB_CLASS_COUNT && want != 0);
  return names_reserve_some(&names_class[cls], cls, want);
}

static _Atomic(uint32_t) *names_refill_counts(struct db_names_class_s *c,
                                              unsigned int cls) {
  _Atomic(uint32_t) *have =
      atomic_load_explicit(&c->refill_out, memory_order_acquire);
  if (have != NULL) {
    return have;
  }
  _Atomic(uint32_t) *mine = (_Atomic(uint32_t) *)arts_calloc_aligned(
      arts_global_rank_count ? arts_global_rank_count : 1u,
      sizeof(_Atomic(uint32_t)), ARTS_CACHE_LINE_SIZE);
  ARTS_DB_NAMES_POINT(ARTS_DB_NAMES_AT_INSTALL, cls, 0);
  ARTS_DB_NAMES_WRITE(ARTS_DB_NAMES_AT_INSTALL, cls);
  if (atomic_compare_exchange_strong_explicit(&c->refill_out, &have, mine,
                                              memory_order_release,
                                              memory_order_acquire)) {
    return mine;
  }
  arts_free(mine);
  return have;
}

uint64_t arts_db_names_hand_out(unsigned int cls, uint64_t want,
                                unsigned int rank, uint64_t *out) {
  assert(cls < ARTS_DB_CLASS_COUNT && want != 0 && want <= UINT32_MAX &&
         rank < arts_global_rank_count && rank != arts_global_rank_id);
  struct db_names_class_s *c = &names_class[cls];
  uint64_t r = names_reserve_some(c, cls, want);
  if (r == 0) {
    return 0;
  }
  const struct db_names_thread_s *t = names_self;
  names_obtain(c, cls, t != NULL ? t->tid : 0u, r, out);
  _Atomic(uint32_t) *refill = names_refill_counts(c, cls);
  atomic_fetch_add_explicit(&refill[rank], (uint32_t)r, memory_order_relaxed);
  return r;
}

void arts_db_names_arrive(unsigned int cls, uint64_t slot, unsigned int source,
                          unsigned int rank) {
  assert(cls < ARTS_DB_CLASS_COUNT && slot < names_class[cls].slots &&
         source <= 1u && rank < arts_global_rank_count &&
         rank != arts_global_rank_id);
  struct db_names_class_s *c = &names_class[cls];
  names_install(c, cls, slot, slot + 1u);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  names_issued_mark(cls, slot);
#endif
  if (source == 0) {
    atomic_fetch_add_explicit(&c->share_in, 1u, memory_order_relaxed);
    return;
  }
  _Atomic(uint32_t) *refill =
      atomic_load_explicit(&c->refill_out, memory_order_acquire);
  uint32_t had =
      refill != NULL
          ? atomic_fetch_sub_explicit(&refill[rank], 1u, memory_order_relaxed)
          : 0u;
#ifndef NDEBUG
  if (had == 0) {
    ARTS_ERROR("data block name %lu arrived from rank %u as a batch's name, "
               "but no batch of size class %u handed to rank %u is "
               "outstanding",
               (unsigned long)arts_db_name_make(arts_global_rank_id, cls, slot),
               rank, cls, rank);
  }
#else
  (void)had;
#endif
}

#ifdef ARTS_DEBUG_INJECTION
uint32_t arts_db_names_debug_refill_out(unsigned int cls, unsigned int rank) {
  assert(cls < ARTS_DB_CLASS_COUNT && rank < arts_global_rank_count);
  _Atomic(uint32_t) *refill =
      atomic_load_explicit(&names_class[cls].refill_out, memory_order_acquire);
  return refill != NULL
             ? atomic_load_explicit(&refill[rank], memory_order_relaxed)
             : 0u;
}
#endif

uint64_t arts_db_names_frontier(unsigned int cls) {
  return atomic_load_explicit(&names_class[cls].next, memory_order_relaxed);
}

uint64_t arts_db_names_avail(unsigned int cls) {
  return atomic_load_explicit(&names_class[cls].avail, memory_order_relaxed);
}

void arts_db_names_shape(unsigned int cls, struct arts_db_names_shape_s *out) {
  const struct db_names_class_s *c = &names_class[cls];
  out->stride = c->stride;
  out->slots = c->slots;
  out->chunks = names_chunks(c);
  out->segments = c->segments;
  out->magazine = c->mag;
  out->half = c->half;
  out->entries = c->entries;
  out->levels = c->levels;
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  out->ring = names_ring_cap[cls];
  out->ring_pad = 0;
#endif
}

/* The names of class c handed to other ranks in batches and not yet
 * created.  Relaxed loads: exact once every thread stopped, a snapshot
 * otherwise. */
static uint64_t names_refilled(struct db_names_class_s *c) {
  uint64_t n = 0;
  _Atomic(uint32_t) *refill =
      atomic_load_explicit(&c->refill_out, memory_order_acquire);
  for (unsigned int r = 0; refill != NULL && r < names_ranks(); r++) {
    n += atomic_load_explicit(&refill[r], memory_order_relaxed);
  }
  return n;
}

/* The names of class c handed to other ranks and not yet created: the shares
 * by rule whose create has not arrived, and the batches' names. */
static uint64_t names_leased(struct db_names_class_s *c) {
  uint64_t shares = (uint64_t)(names_ranks() - 1u) * names_share_of(c);
  uint64_t in = atomic_load_explicit(&c->share_in, memory_order_relaxed);
  return (shares > in ? shares - in : 0u) + names_refilled(c);
}

void arts_db_names_exhausted(unsigned int cls, unsigned int rank,
                             arts_guid_t edt) {
  struct db_names_class_s *c = &names_class[cls];
  uint64_t k = names_share_of(c);
  uint64_t shares = (uint64_t)(names_ranks() - 1u) * k;
  uint64_t in = atomic_load_explicit(&c->share_in, memory_order_relaxed);
  uint64_t ls = shares > in ? shares - in : 0u;
  /* The 16 ranks the batches handed most, then the rest in one sum. */
  _Atomic(uint32_t) *refill =
      atomic_load_explicit(&c->refill_out, memory_order_acquire);
  unsigned int top[16];
  uint32_t top_n[16];
  unsigned int shown = 0, more = 0;
  uint64_t lb = 0, more_n = 0;
  for (unsigned int r = 0; refill != NULL && r < names_ranks(); r++) {
    uint32_t n = atomic_load_explicit(&refill[r], memory_order_relaxed);
    if (n == 0) {
      continue;
    }
    lb += n;
    if (shown == 16 && n <= top_n[15]) {
      more++;
      more_n += n;
      continue;
    }
    if (shown == 16) {
      more++;
      more_n += top_n[15];
      shown--;
    }
    unsigned int at = shown++;
    for (; at > 0 && top_n[at - 1] < n; at--) {
      top[at] = top[at - 1];
      top_n[at] = top_n[at - 1];
    }
    top[at] = r;
    top_n[at] = n;
  }
  char ranks[16 * 32 + 64];
  size_t used = 0;
  ranks[0] = '\0';
  for (unsigned int j = 0; j < shown; j++) {
    used +=
        (size_t)snprintf(ranks + used, sizeof(ranks) - used, "%srank %u: %u",
                         j == 0 ? "" : ", ", top[j], top_n[j]);
  }
  if (more != 0) {
    (void)snprintf(ranks + used, sizeof(ranks) - used,
                   "%s+%u more ranks holding %lu", shown == 0 ? "" : ", ", more,
                   (unsigned long)more_n);
  }
  uint64_t avail = atomic_load_explicit(&c->avail, memory_order_relaxed);
  uint64_t l = ls + lb;
  uint64_t u = c->slots > l + avail ? c->slots - l - avail : 0u;
  uint64_t lo = cls == 0 ? 0u : ARTS_DB_BOUND_OF_HINT(cls - 1u) + 1u;
  uint64_t hi = ARTS_DB_BOUND_OF_HINT(cls);
  uint32_t ring = 0;
  char issued[48] = "";
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  ring = names_ring_cap[cls];
  uint64_t marked = 0;
  for (uint64_t g = 0; g < c->segments; g++) {
    names_word_t *seg = names_segment(c, g);
    if (seg == NULL) {
      continue;
    }
    names_word_t *iw =
        seg + names_summary_words() + names_segment_chunk_words(c, g);
    for (uint64_t i = 0; i < names_segment_chunk_words(c, g); i++) {
      marked += (uint64_t)__builtin_popcountll(
          atomic_load_explicit(&iw[i], memory_order_relaxed));
    }
  }
  (void)snprintf(issued, sizeof(issued), " (issued: %lu)",
                 (unsigned long)marked);
#endif
  char edt_s[48];
  if (edt != NULL_GUID) {
    (void)snprintf(edt_s, sizeof(edt_s), "in EDT %lu", (unsigned long)edt);
  } else {
    (void)snprintf(edt_s, sizeof(edt_s), "in an EDT not yet known");
  }
  ARTS_ERROR(
      "arts_db_create: no name of size class %u (blocks of %lu..%lu bytes, "
      "stride %lu) is free on rank %u\n"
      "  for a create on rank %u %s: the class has %lu names on rank %u;\n"
      "  %lu in use or held by rank %u's threads%s (installed blocks, blocks "
      "awaiting their destroy round,\n"
      "     names in its threads' magazines and rings - at most %lu of them);\n"
      "  %lu handed out and not yet created: %lu of the shares by rule never "
      "begun,\n"
      "     %lu by refills (%s);\n"
      "  share per rank k_c = %lu (F = %u, R = %u), batch B = %u "
      "(a snapshot: counts read while other threads run)",
      cls, (unsigned long)lo, (unsigned long)hi, (unsigned long)c->stride,
      arts_global_rank_id, rank, edt_s, (unsigned long)c->slots,
      arts_global_rank_id, (unsigned long)u, arts_global_rank_id, issued,
      (unsigned long)((uint64_t)names_thread_count * (c->mag + ring)),
      (unsigned long)l, (unsigned long)ls, (unsigned long)lb, ranks,
      (unsigned long)k, ARTS_DB_NAMES_SHARE_DIVISOR, names_ranks(),
      (unsigned int)ARTS_DB_LEASE_BATCH_MAX);
}

/* ── Lifetime ─────────────────────────────────────────────────────────── */

void arts_db_names_node_init(void) {
  if (arts_node_info.worker_thread_count > 0xffffu) {
    ARTS_ERROR("arts_db_names_node_init: %u worker threads, but a lease "
               "counts at most 65,535 waiting creates",
               arts_node_info.worker_thread_count);
  }
  unsigned int threads = arts_node_info.total_thread_count;
  names_thread_count = threads;
  names_threads = (struct db_names_thread_s **)arts_calloc(
      threads ? threads : 1u, sizeof(struct db_names_thread_s *));
  for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
    struct db_names_class_s *c = &names_class[cls];
    uint64_t slots = ARTS_DB_NAMES_SLOTS_OF(cls, arts_db_class_slots(cls));
    c->stride = arts_db_class_table[cls].stride;
    c->slots = slots;
    uint64_t chunks = names_chunks(c);
    uint64_t segments =
        (chunks + ((uint64_t)1 << NAMES_SS) - 1) >> NAMES_SS;
    c->segments = segments;
    c->levels = chunks == 1                                 ? 1u
                : segments == 1                             ? 2u
                : segments <= ((uint64_t)1 << NAMES_CS)     ? 3u
                                                            : 4u;
    assert(segments <= ((uint64_t)1 << (2u * NAMES_CS)) &&
           "top's summary is one unit");
    uint32_t mag = ARTS_DB_NAMES_MAGAZINE_OF(cls, slots, threads);
    assert((mag == 0 || (mag >= 2 && mag <= 64)) && "a magazine holds 2 to 64");
    c->mag = mag;
    c->half = mag / 2u;
    c->entries = mag != 0 ? ARTS_DB_NAMES_DEPOT_OF(cls, threads) : 0u;
    assert((mag == 0 || c->entries >= 1) && "a class with a magazine has a depot");
    atomic_store_explicit(&c->root, NULL, memory_order_relaxed);
    atomic_store_explicit(&c->top_words, NULL, memory_order_relaxed);
    atomic_store_explicit(&c->depot, NULL, memory_order_relaxed);
    atomic_store_explicit(&c->next, 0, memory_order_relaxed);
    atomic_store_explicit(&c->avail, names_fresh_slots(c),
                          memory_order_relaxed);
    atomic_store_explicit(&c->refill_out, NULL, memory_order_relaxed);
    atomic_store_explicit(&c->share_in, 0, memory_order_relaxed);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
    uint32_t ring = ARTS_DB_NAMES_RING_OF(cls, slots, threads);
    assert(ring <= 64 && "a ring holds at most 64");
    names_ring_cap[cls] = ring;
#endif
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  atomic_store_explicit(&names_issued_count, 0, memory_order_relaxed);
#endif
}

void arts_db_names_thread_init(void) {
  unsigned int tid = arts_thread_info.thread_id;
  assert(tid < names_thread_count && names_threads[tid] == NULL &&
         "one table per runtime thread");
  struct db_names_thread_s *t =
      (struct db_names_thread_s *)arts_malloc(sizeof(struct db_names_thread_s));
  memset(t, 0, sizeof(*t));
  t->tid = tid;
  names_threads[tid] = t;
  names_self = t;
}

#define NAMES_FAIL(...)                                                        \
  do {                                                                         \
    (void)snprintf(why, why_len, __VA_ARGS__);                                 \
    return false;                                                              \
  } while (0)

bool arts_db_names_census(unsigned int cls, struct arts_db_names_census_s *out,
                          char *why, size_t why_len) {
  struct db_names_class_s *c = &names_class[cls];
  memset(out, 0, sizeof(*out));
  if (why_len != 0) {
    why[0] = '\0';
  }
  out->next = atomic_load_explicit(&c->next, memory_order_relaxed);
  out->avail = atomic_load_explicit(&c->avail, memory_order_relaxed);
  uint64_t fresh_slots = names_fresh_slots(c);
  uint64_t k = names_share_of(c);
  out->fresh = out->next < fresh_slots ? fresh_slots - out->next : 0u;
  /* The fresh indices the frontier issued; a share's slot has none, and
   * nothing tells one whose first life ended from one never begun. */
  uint64_t drawn = out->next < fresh_slots ? out->next : fresh_slots;
  out->leased = names_leased(c);

  _Atomic(uint32_t) *entry_words = atomic_load_explicit(&c->depot, memory_order_acquire);
  for (uint32_t e = 0; entry_words != NULL && e < c->entries; e++) {
    uint32_t w = atomic_load_explicit(&entry_words[e], memory_order_relaxed);
    if ((w & ~NAMES_ENTRY_COUNT) != 0 || (w & NAMES_ENTRY_COUNT) > c->half) {
      NAMES_FAIL("depot entry %u is filling, read or over its room (state "
                 "0x%x) at quiescence",
                 e, w);
    }
    out->entries += w & NAMES_ENTRY_COUNT;
  }

  for (unsigned int t = 0; names_threads != NULL && t < names_thread_count;
       t++) {
    if (names_threads[t] != NULL && names_threads[t]->mag[cls] != NULL) {
      out->magazines += names_threads[t]->mag[cls]->n;
    }
  }

  for (uint64_t g = 0; g < c->segments; g++) {
    names_word_t *seg = names_segment(c, g);
    if (seg == NULL) {
      continue;
    }
    bool seg_marked = false;
    for (uint64_t i = 0; i < names_segment_chunks(c, g); i++) {
      uint64_t ch = (g << NAMES_SS) + i;
      struct names_unit_s u;
      (void)names_unit(c, 0, ch, &u);
      uint64_t n = names_unit_word_count(&u), base = u.off >> 6;
      uint64_t mask = names_unit_mask(&u), held = 0;
      for (uint64_t wi = 0; wi < n; wi++) {
        uint64_t v =
            atomic_load_explicit(&u.w[base + wi], memory_order_relaxed) & mask;
        held += (uint64_t)__builtin_popcountll(v);
        for (uint64_t b = v; b != 0; b &= b - 1u) {
          uint64_t slot = (g << (NAMES_CS + NAMES_SS)) + ((base + wi) << 6) +
                          (uint64_t)__builtin_ctzll(b);
          uint64_t f = names_slot_fresh(k, slot);
          if (f != UINT64_MAX && f >= drawn) {
            NAMES_FAIL("slot %lu is set in the bitmap but was never issued "
                       "(next %lu)",
                       (unsigned long)slot, (unsigned long)out->next);
          }
        }
      }
      out->bits += held;
      if (c->levels > 1) {
        struct names_bit_s b;
        (void)names_cover(c, 0, ch, &b);
        bool covered =
            (atomic_load_explicit(b.bit_word, memory_order_relaxed) & b.mask) != 0;
        if (held != 0 && !covered) {
          NAMES_FAIL("chunk %lu holds %lu free slots but its bit at level 1 is "
                     "clear",
                     (unsigned long)ch, (unsigned long)held);
        }
        seg_marked = seg_marked || covered;
      }
    }
    if (c->levels > 2 && seg_marked) {
      struct names_bit_s b;
      if (!names_cover(c, 1, g, &b)) {
        NAMES_FAIL("segment %lu is installed but top is not", (unsigned long)g);
      }
      if ((atomic_load_explicit(b.bit_word, memory_order_relaxed) & b.mask) == 0) {
        NAMES_FAIL("segment %lu has a bit set at level 1 but its bit at level "
                   "2 is clear",
                   (unsigned long)g);
      }
    }
  }
  if (c->levels > 3) {
    for (uint64_t x = 0; x < names_top_units(c); x++) {
      struct names_unit_s u;
      if (!names_unit(c, 2, x, &u) || names_unit_empty(&u)) {
        continue;
      }
      struct names_bit_s b;
      (void)names_cover(c, 2, x, &b);
      if ((atomic_load_explicit(b.bit_word, memory_order_relaxed) & b.mask) == 0) {
        NAMES_FAIL("unit %lu of top has a bit set but its bit at level 3 is "
                   "clear",
                   (unsigned long)x);
      }
    }
  }
  if (out->avail != out->fresh + out->entries + out->bits) {
    NAMES_FAIL("avail %lu, but F %lu + D %lu + B %lu = %lu",
               (unsigned long)out->avail, (unsigned long)out->fresh,
               (unsigned long)out->entries, (unsigned long)out->bits,
               (unsigned long)(out->fresh + out->entries + out->bits));
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  /* Every name in exactly one place: issued, in a magazine, in a ring, in a
   * depot entry, set in the bitmap, or never left the frontier. */
  for (unsigned int t = 0; names_threads != NULL && t < names_thread_count;
       t++) {
    if (names_threads[t] != NULL && names_threads[t]->ring[cls] != NULL) {
      out->rings += names_threads[t]->ring[cls]->n;
    }
  }
  for (uint64_t g = 0; g < c->segments; g++) {
    names_word_t *seg = names_segment(c, g);
    if (seg == NULL) {
      continue;
    }
    names_word_t *fw = seg + names_summary_words();
    names_word_t *iw = fw + names_segment_chunk_words(c, g);
    for (uint64_t i = 0; i < names_segment_chunk_words(c, g); i++) {
      uint64_t v = atomic_load_explicit(&iw[i], memory_order_relaxed);
      uint64_t both = v & atomic_load_explicit(&fw[i], memory_order_relaxed);
      uint64_t first = (g << (NAMES_CS + NAMES_SS)) + (i << 6);
      if (both != 0) {
        NAMES_FAIL("slot %lu is both issued and free",
                   (unsigned long)(first + (uint64_t)__builtin_ctzll(both)));
      }
      for (uint64_t b = v; b != 0; b &= b - 1u) {
        uint64_t slot = first + (uint64_t)__builtin_ctzll(b);
        uint64_t f = names_slot_fresh(k, slot);
        if (f != UINT64_MAX && f >= drawn) {
          NAMES_FAIL("slot %lu is issued but never left the frontier (next "
                     "%lu)",
                     (unsigned long)slot, (unsigned long)out->next);
        }
      }
      out->issued += (uint64_t)__builtin_popcountll(v);
    }
  }
  uint64_t sum = out->issued + out->leased + out->magazines + out->rings +
                 out->entries + out->bits + out->fresh;
  if (sum != c->slots) {
    NAMES_FAIL("issued %lu + leased %lu + magazines %lu + rings %lu + entries "
               "%lu + bits %lu + fresh %lu = %lu, not the class's %lu slots",
               (unsigned long)out->issued, (unsigned long)out->leased,
               (unsigned long)out->magazines, (unsigned long)out->rings,
               (unsigned long)out->entries, (unsigned long)out->bits,
               (unsigned long)out->fresh, (unsigned long)sum,
               (unsigned long)c->slots);
  }
#endif
  return true;
}

#undef NAMES_FAIL

void arts_db_names_teardown(void) {
  char why[256];
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint64_t marked = 0;
  uint64_t refilled = 0;
#endif
  for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
    struct arts_db_names_census_s census;
    if (!arts_db_names_census(cls, &census, why, sizeof(why))) {
      ARTS_ERROR("data block names: size class %u: %s", cls, why);
    }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
    marked += census.issued;
    refilled += names_refilled(&names_class[cls]);
#endif
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint64_t counted =
      atomic_load_explicit(&names_issued_count, memory_order_relaxed);
  if (counted != marked) {
    ARTS_ERROR("data block names: %lu names counted issued, but the issued "
               "bitmaps hold %lu",
               (unsigned long)counted, (unsigned long)marked);
  }
  /* Information, never a verdict: a block alive at the end, a round the end
   * cut and a GPU kind's block all keep their names, and the other ranks'
   * leases keep the names of this rank their batches carried and no create
   * of theirs used. */
  if (counted != 0 || refilled != 0) {
    ARTS_DEBUG("NAMES-INFO: %lu names issued and not handed back, %lu handed "
               "out and not created",
               (unsigned long)counted, (unsigned long)refilled);
  }
#endif
  for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
    struct db_names_class_s *c = &names_class[cls];
    arts_free(atomic_load_explicit(&c->depot, memory_order_relaxed));
    arts_free(atomic_load_explicit(&c->refill_out, memory_order_relaxed));
    arts_free(atomic_load_explicit(&c->top_words, memory_order_relaxed));
    names_page_ptr_t *pages =
        atomic_load_explicit(&c->root, memory_order_relaxed);
    for (uint64_t p = 0; pages != NULL && p < names_pages(c); p++) {
      names_segment_ptr_t *page =
          atomic_load_explicit(&pages[p], memory_order_relaxed);
      uint64_t left = c->segments - (p << NAMES_PS);
      uint64_t full = (uint64_t)1 << NAMES_PS;
      for (uint64_t i = 0; page != NULL && i < (left < full ? left : full);
           i++) {
        arts_free(atomic_load_explicit(&page[i], memory_order_relaxed));
      }
      arts_free(page);
    }
    arts_free(pages);
  }
  for (unsigned int t = 0; names_threads != NULL && t < names_thread_count;
       t++) {
    struct db_names_thread_s *table = names_threads[t];
    if (table == NULL) {
      continue;
    }
    for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
      arts_free(table->mag[cls]);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
      arts_free(table->ring[cls]);
#endif
    }
    arts_free(table);
  }
  arts_free(names_threads);
  names_threads = NULL;
  names_thread_count = 0;
  memset(names_class, 0, sizeof(names_class));
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  memset(names_ring_cap, 0, sizeof(names_ring_cap));
  atomic_store_explicit(&names_issued_count, 0, memory_order_relaxed);
#endif
  names_self = NULL;
}
