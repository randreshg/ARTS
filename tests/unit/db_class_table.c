/* SPDX-License-Identifier: Apache-2.0
 *
 * db_class_table — the size classes of data blocks: all 1,024 rows of the
 * class table against an independent computation, and the arithmetic the
 * allocator derives from them.
 *
 * Every row h is checked against this unit's own formulas, written in 128-bit
 * integers with no shared macro:
 *   - the bound 64 * (exp ? (32 + man) << (exp - 1) : man) and the stride (the
 *     bound, or 64 for hint 0), against ARTS_DB_BOUND_OF_HINT,
 *     ARTS_DB_STRIDE_OF_HINT and the row's stride column;
 *   - mul = ceil(2^(63 + s) / stride), s the least integer with 2^s >= stride,
 *     against the row's mul;
 *   - the class's slots, floor(2^42 / stride) less one where the stride
 *     divides 2^42, so slots * stride < 2^42 and no larger slot count keeps
 *     that; the 37 classes the exception reaches;
 *   - M and E at T in {1, 2, 7, 8, 20, 256, 1024} threads, and the counts the
 *     allocator's design states for T = 20 (classes of one chunk, classes with
 *     a magazine).
 * The division arts_db_name_slot is exact at k * stride - 1, k * stride and
 * k * stride + stride - 1 for the first three and last three slots of every
 * class, at the last position below 2^42 and at the one-past-end position, at
 * 10^4 random positions per class, under random rank fields; and row 1023,
 * which is no class, reduces every position below 2^42 (a word whose hint is
 * all ones divides by 63 * 2^36).  arts_db_name_make builds
 * slot * stride under the rank and class fields.
 *
 * The public queries are checked on the same words against the same
 * definitions: arts_db_offset is the position less slot * stride,
 * arts_db_start the word less that offset, arts_db_stride the stride,
 * arts_db_size_bound the definition's bound (zero for class 0), and
 * arts_db_home the rank field less one (mod 4096), over every value of the
 * rank field.
 *
 * No runtime: guid.c is #include'd with libc-backed shims.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 4;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(rc ? rc : 70);
}
void *arts_malloc(size_t s) { return malloc(s); }
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    return NULL;
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }

#include "../../libs/src/core/gas/guid.c"

#include "arts/gas/db_names.h"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

typedef unsigned __int128 u128;

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL db_class_table: " __VA_ARGS__);                \
    _exit(1);                                                                  \
  } while (0)

#define POSITIONS ((u128)1 << 42)
#define ROWS (ARTS_DB_CLASS_COUNT + 1u)

static_assert(ARTS_DB_CLASS_COUNT == 1023u, "1,023 classes");
static_assert(sizeof(arts_db_class_table) / sizeof(arts_db_class_table[0]) ==
                  1024u,
              "one row per value of the hint field");

/* The bound of hint h in bytes, by the definition alone. */
static u128 own_bound(unsigned h) {
  unsigned e = h >> 5, m = h & 31u;
  u128 granules = e ? (u128)(32u + m) << (e - 1u) : (u128)m;
  return granules * 64u;
}

static u128 own_stride(unsigned h) {
  return h == 0 ? (u128)64 : own_bound(h);
}

static unsigned own_ceil_log2(u128 v) {
  unsigned s = 0;
  while (((u128)1 << s) < v) {
    s++;
  }
  return s;
}

static uint64_t own_slots(unsigned h) {
  u128 st = own_stride(h);
  u128 n = POSITIONS / st;
  if (POSITIONS % st == 0) {
    n--;
  }
  return (uint64_t)n;
}

static unsigned own_magazine(uint64_t slots, unsigned t) {
  uint64_t q = slots / (512ull * t);
  if (q > 64) {
    q = 64;
  }
  return q < 2 ? 0u : (unsigned)q;
}

static unsigned own_entries(unsigned t) {
  unsigned c = (t + 15u) / 16u;
  unsigned e = c > 16u ? c : 16u;
  return 2u * t < e ? 2u * t : e;
}

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return g_rng;
}

static arts_guid_t word_at(unsigned rank_field, unsigned cls, uint64_t p) {
  return (arts_guid_t)(((uint64_t)rank_field << 52) | ((uint64_t)cls << 42) | p);
}

static void check_slot(unsigned cls, uint64_t p, uint64_t stride) {
  unsigned rf = 1u + (unsigned)(rnd() % 4094u);
  arts_guid_t w = word_at(rf, cls, p);
  uint64_t got = arts_db_name_slot(w);
  uint64_t off = p - (p / stride) * stride;
  if (arts_db_offset(w) != off || arts_db_start(w) != (arts_guid_t)((uint64_t)w - off) ||
      arts_db_stride(w) != stride ||
      arts_db_size_bound(w) != (cls == 0 ? 0u : (uint64_t)own_bound(cls)) ||
      arts_db_home(w) != rf - 1u) {
    FAIL("class %u stride %lu: word %lx has offset %lu, start %lx, stride "
         "%lu, bound %lu, home %u; the definitions say %lu, %lx, %lu, %lu, "
         "%u\n",
         cls, (unsigned long)stride, (unsigned long)w,
         (unsigned long)arts_db_offset(w), (unsigned long)arts_db_start(w),
         (unsigned long)arts_db_stride(w), (unsigned long)arts_db_size_bound(w),
         arts_db_home(w), (unsigned long)off, (unsigned long)(w - off),
         (unsigned long)stride,
         (unsigned long)(cls == 0 ? 0u : (uint64_t)own_bound(cls)), rf - 1u);
  }
  if (got != p / stride) {
    FAIL("class %u stride %lu: position %lu reduces to slot %lu, not %lu\n",
         cls, (unsigned long)stride, (unsigned long)p, (unsigned long)got,
         (unsigned long)(p / stride));
  }
}

int main(void) {
  unsigned pow2_classes = 0;
  unsigned one_chunk = 0;
  unsigned magazine_classes_t20 = 0;
  const unsigned threads[] = {1, 2, 7, 8, 20, 256, 1024};

  /* Entry counts as the design states them: 2T below eight threads, 16 from
   * 8 to 256, 64 at 1,024. */
  {
    const unsigned want_t[] = {1, 2, 7, 8, 20, 256, 1024};
    const unsigned want_e[] = {2, 4, 14, 16, 16, 16, 64};
    for (unsigned i = 0; i < 7; i++) {
      if (arts_db_names_depot_entries(want_t[i]) != want_e[i] ||
          own_entries(want_t[i]) != want_e[i]) {
        FAIL("E(%u) = %u, expected %u\n", want_t[i],
             (unsigned)arts_db_names_depot_entries(want_t[i]), want_e[i]);
      }
    }
  }

  for (unsigned h = 0; h < ROWS; h++) {
    const arts_db_class_t *row = &arts_db_class_table[h];
    u128 stride = own_stride(h);

    if ((u128)ARTS_DB_BOUND_OF_HINT(h) != own_bound(h)) {
      FAIL("hint %u: ARTS_DB_BOUND_OF_HINT %lu, the definition %lu\n", h,
           (unsigned long)ARTS_DB_BOUND_OF_HINT(h),
           (unsigned long)own_bound(h));
    }
    if ((u128)ARTS_DB_STRIDE_OF_HINT(h) != stride) {
      FAIL("hint %u: ARTS_DB_STRIDE_OF_HINT %lu, the definition %lu\n", h,
           (unsigned long)ARTS_DB_STRIDE_OF_HINT(h), (unsigned long)stride);
    }
    if ((u128)row->stride != stride) {
      FAIL("row %u: stride %lu, the definition %lu\n", h,
           (unsigned long)row->stride, (unsigned long)stride);
    }
    if (stride < 64 || stride % 64 != 0 || stride >= POSITIONS) {
      FAIL("hint %u: stride %lu is no multiple of 64 below 2^42\n", h,
           (unsigned long)stride);
    }

    unsigned s = own_ceil_log2(stride);
    u128 num = (u128)1 << (63u + s);
    u128 mul = (num + stride - 1u) / stride;
    if (mul >> 64) {
      FAIL("row %u: the definition of mul leaves 64 bits\n", h);
    }
    if (row->mul != (uint64_t)mul) {
      FAIL("row %u: mul %lx, the definition %lx\n", h,
           (unsigned long)row->mul, (unsigned long)(uint64_t)mul);
    }

    /* The row's reduction through arts_db_name_slot's own arithmetic is the
     * one under test below; here, the stride the query takes the shift from. */
    if ((64u - (unsigned)__builtin_clzll(row->stride - 1u)) != s) {
      FAIL("row %u: the query's shift %u, the definition %u\n", h,
           64u - (unsigned)__builtin_clzll(row->stride - 1u), s);
    }

    /* Classes: slots, M and E. */
    uint64_t slots = 0;
    if (h < ARTS_DB_CLASS_COUNT) {
      slots = own_slots(h);
      if (arts_db_class_slots(h) != slots) {
        FAIL("class %u: slots %lu, the definition %lu\n", h,
             (unsigned long)arts_db_class_slots(h), (unsigned long)slots);
      }
      if (slots == 0 || (u128)slots * stride >= POSITIONS ||
          (u128)(slots + 1) * stride < POSITIONS) {
        FAIL("class %u: %lu slots of stride %lu are not the most that fit "
             "below 2^42\n",
             h, (unsigned long)slots, (unsigned long)stride);
      }
      if (POSITIONS % stride == 0) {
        pow2_classes++;
        if ((u128)slots * stride != POSITIONS - stride) {
          FAIL("class %u: a power-of-two stride keeps floor(2^42/stride) - 1 "
               "slots, got %lu\n",
               h, (unsigned long)slots);
        }
      }
      if (slots <= 512) {
        one_chunk++;
      }
      for (unsigned i = 0; i < sizeof(threads) / sizeof(threads[0]); i++) {
        unsigned t = threads[i];
        unsigned m = own_magazine(slots, t);
        if (arts_db_names_magazine_size(slots, t) != m) {
          FAIL("class %u T=%u: M %u, the definition %u\n", h, t,
               (unsigned)arts_db_names_magazine_size(slots, t), m);
        }
        if (m != 0 && (m < 2 || m > 64)) {
          FAIL("class %u T=%u: M %u outside {0} and [2, 64]\n", h, t, m);
        }
        if (t == 20 && m != 0) {
          magazine_classes_t20++;
        }
        if (arts_db_names_depot_entries(t) != own_entries(t)) {
          FAIL("T=%u: E %u, the definition %u\n", t,
               (unsigned)arts_db_names_depot_entries(t), own_entries(t));
        }
      }
    }

    /* The division: the class's first three and last three slots, and every
     * position near a boundary of each. */
    uint64_t span = h < ARTS_DB_CLASS_COUNT ? slots : (uint64_t)(POSITIONS / stride);
    uint64_t ks[6];
    unsigned nk = 0;
    for (uint64_t k = 0; k < 3 && k < span; k++) {
      ks[nk++] = k;
    }
    for (uint64_t k = span >= 3 ? span - 3 : 0; k < span; k++) {
      if (k >= 3) {
        ks[nk++] = k;
      }
    }
    for (unsigned i = 0; i < nk; i++) {
      uint64_t k = ks[i];
      uint64_t start = (uint64_t)(k * stride);
      if (k > 0) {
        check_slot(h, start - 1u, (uint64_t)stride);
      }
      check_slot(h, start, (uint64_t)stride);
      check_slot(h, start + (uint64_t)stride - 1u, (uint64_t)stride);
      if (h < ARTS_DB_CLASS_COUNT) {
        unsigned r = (unsigned)(rnd() % 4094u);
        arts_guid_t w = arts_db_name_make(r, h, k);
        if (w != word_at(r + 1u, h, start) ||
            arts_db_name_slot(w) != k) {
          FAIL("class %u slot %lu: arts_db_name_make %lx, expected %lx\n", h,
               (unsigned long)k, (unsigned long)w,
               (unsigned long)word_at(r + 1u, h, start));
        }
      }
    }
    /* The last position below 2^42, and one past the last block's end. */
    check_slot(h, (uint64_t)(POSITIONS - 1u), (uint64_t)stride);
    if (h < ARTS_DB_CLASS_COUNT) {
      check_slot(h, (uint64_t)((u128)slots * stride), (uint64_t)stride);
      check_slot(h, (uint64_t)((u128)slots * stride - 1u), (uint64_t)stride);
    }
    for (unsigned i = 0; i < 10000; i++) {
      check_slot(h, rnd() & (uint64_t)(POSITIONS - 1u), (uint64_t)stride);
    }
    /* Random positions near random multiples of the stride. */
    for (unsigned i = 0; i < 1000; i++) {
      uint64_t k = rnd() % (uint64_t)(POSITIONS / stride);
      uint64_t base = (uint64_t)(k * stride);
      uint64_t p = base + (rnd() % 3u) - 1u;
      if (p < (uint64_t)POSITIONS && base + (uint64_t)stride <= (uint64_t)POSITIONS) {
        check_slot(h, p, (uint64_t)stride);
      }
    }
  }

  /* The home of every value of the rank field, whatever the rest of the
   * word: the field less one, zero wrapping to 4095. */
  for (unsigned f = 0; f < 4096u; f++) {
    for (unsigned c = 0; c < ROWS; c += 341u) {
      arts_guid_t w = word_at(f, c, rnd() & (uint64_t)(POSITIONS - 1u));
      if (arts_db_home(w) != ((f + 4095u) & 4095u)) {
        FAIL("rank field %u: arts_db_home %u\n", f, arts_db_home(w));
      }
    }
  }

  if (pow2_classes != 37u) {
    FAIL("%u classes have a stride dividing 2^42, expected 37\n", pow2_classes);
  }
  if (one_chunk != 287u) {
    FAIL("%u classes of at most 512 slots, the design states 287\n",
         one_chunk);
  }
  if (magazine_classes_t20 != 564u) {
    FAIL("%u classes with a magazine at T = 20, the design states 564\n",
         magazine_classes_t20);
  }

  /* The stated examples of the slot counts. */
  if (arts_db_class_slots(0) != (1ull << 36) - 1 ||
      arts_db_class_slots(1) != (1ull << 36) - 1) {
    FAIL("hints 0 and 1 have 2^36 - 1 slots\n");
  }
  for (unsigned h = 992; h < ARTS_DB_CLASS_COUNT; h++) {
    if (arts_db_class_slots(h) != 1) {
      FAIL("hint %u (at least 2 TiB) has %lu slots, expected 1\n", h,
           (unsigned long)arts_db_class_slots(h));
    }
  }

  printf("PASS db_class_table: %u rows, %u power-of-two strides, %u classes "
         "with a magazine at T = 20\n",
         (unsigned)ROWS, pow2_classes, magazine_classes_t20);
  return 0;
}
