/* SPDX-License-Identifier: Apache-2.0
 *
 * guid_encoding_roundtrip — pure-unit coverage of guid.c encode/decode, the
 * range allocator and the key geometry, with NO ARTS runtime.
 *
 * guid.c is #include'd directly so the generator's file-local state and the
 * per-thread counter rows can be driven straight from this TU.  node_init
 * runs the runtime's node init for one simulated rank:
 * arts_guid_node_geometry_init, then every thread's
 * arts_guid_key_generator_init.  The runtime symbols the
 * included file references (arts_node_info, arts_thread_info,
 * arts_global_rank_id/count, arts_abort, arts_malloc/calloc/free) are
 * shimmed with libc-backed definitions.
 *
 * The layout under test, restated here once so no oracle reads a field
 * through the macro or function it judges (F is the rank field, bits 63-52,
 * the home rank plus one):
 *
 *   EDT or event  [ F : 12 | key : 50 | tag : 2 ]   tag 11 an EDT, 01 an event
 *   data block    [ F : 12 | szhint : 10 | seq : 36 | 000000 ]
 *   no name       a word with F = 0 (NULL_GUID, the route table's markers,
 *                 values); F = 4095 only in a round-robin range's start word
 *   dense key     an EDT's or an event's key; a block's [szhint | seq]
 *
 * Properties asserted (all single-threaded — pure encoding contracts):
 *
 *   1. Field round-trip: ARTS_GUID_MAKE_FLAT(kind, rank, key) and
 *      ARTS_GUID_DB_MAKE(rank, szhint, seq) equal the words the test builds
 *      from its own field values and decode back by get_kind / get_rank /
 *      the field extractors; the dense route key equals the key (a flat
 *      word) or szhint << 36 | seq (a block name), consecutive keys and
 *      seqs give consecutive dense keys; every name is 2^52 or more and no
 *      name is -1 or -2; the decodes of NULL_GUID, the marker words and a
 *      word with F = 0 (RESERVED, rank 4095), and of every F.
 *   2. is_local matches arts_global_rank_id.
 *   3. A contiguous reserve_range of events mints `size` distinct GUIDs;
 *      from_index / index_from are exact inverses over [0,size); index_from
 *      returns -1 on a foreign-type GUID, on a foreign rank and on a key
 *      below the range start.  A round-robin range homes index i on rank
 *      i % nrank and inverts the same way, and index_from returns -1 below
 *      its base key and for a home past the last rank.
 *   4. Per-(rank,type) counters are disjoint: two reserves of the SAME rank
 *      advance, two reserves of DIFFERENT types never alias keys.
 *   5. Exhaustion of a thread's block or of the rank's DB seq space is a HARD
 *      ERROR (no wraparound) — verified in a forked child so the abort doesn't
 *      take the test process down.
 *   6. szhint: the data-block mint keys the length's encoding beside a seq
 *      of the rank's counter; the decoded bound covers every length up to
 *      ARTS_DB_SIZE_MAX, which decodes exactly, and stays below the all-ones
 *      value.
 *   7. Node init alone fixes the geometry, from the rank, the rank count and
 *      the rank's thread count.  Over simulated ranks of 2-5 threads each,
 *      every thread block lies in its rank's slice [r*S, (r+1)*S),
 *      S = 2^50 / N, no two blocks overlap, each thread's mints stay in its
 *      block, and each rank's data-block mints name that rank.
 *   8. Two ranks that run the same sequence (arts_guid_reserve and an
 *      explicit-rank arts_guid_reserve_range for EDTs and events, creates'
 *      mints for data blocks) get pairwise distinct GUIDs, each in its
 *      minter's slice.  The encoder's rank guards fail loudly (forked
 *      children): ARTS_HINT_ANY_RANK reaching a flat mint, a home >= N of
 *      every flat kind, a reservation of a data-block kind, and a flat mint
 *      of one.
 *   9. The rank's one DB seq counter starts at 1 after node init and is 0
 *      before it; seq 0 is never minted; a thread's consecutive mints are
 *      consecutive inside its chunk of 2^14 seqs and the next chunk is the
 *      counter's next span; the last chunk of the 2^36 seq space is leased
 *      whole and the mint after it is a hard error; a mint before node init
 *      is a hard error.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ── runtime symbol shims (must precede the #include of guid.c) ─────────── */
unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 1;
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

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL guid_encoding_roundtrip: " __VA_ARGS__);       \
    return 1;                                                                  \
  } while (0)

#define MAX_THREADS 5u

/* The layout under test, from the table above. */
#define L_RANK_SHIFT 52
#define L_KEY_SHIFT 2
#define L_KEY_BITS 50
#define L_SZ_SHIFT 42
#define L_SEQ_SHIFT 6
#define L_SEQ_BITS 36
#define L_TAG_EVENT 1u
#define L_TAG_EDT 3u
#define L_RANK_MAX 4094u  /* ranks in a run; rank r is stored as r + 1 */
#define L_DIST_RANK 4094u /* the round-robin range's home; its F is 4095 */
_Static_assert(ARTS_GUID_RANK_COUNT_MAX == L_RANK_MAX,
               "a run has exactly the ranks the rank field holds below its "
               "sentinel");
_Static_assert(ARTS_DISTRIBUTED_RANK == L_DIST_RANK,
               "the round-robin range's home is the first value past the "
               "ranks");

static uint64_t l_flat(unsigned int rank, uint64_t key, unsigned int tag) {
  return ((uint64_t)(rank + 1u) << L_RANK_SHIFT) | (key << L_KEY_SHIFT) |
         (uint64_t)tag;
}

static uint64_t l_block(unsigned int rank, uint64_t szhint, uint64_t seq) {
  return ((uint64_t)(rank + 1u) << L_RANK_SHIFT) | (szhint << L_SZ_SHIFT) |
         (seq << L_SEQ_SHIFT);
}

static uint64_t l_field(uint64_t w) { return w >> L_RANK_SHIFT; }

static uint64_t l_seq(uint64_t w) {
  return (w >> L_SEQ_SHIFT) & (((uint64_t)1 << L_SEQ_BITS) - 1);
}

static uint64_t l_key(uint64_t w) {
  return (w >> L_KEY_SHIFT) & (((uint64_t)1 << L_KEY_BITS) - 1);
}

/* The rank a field names: F - 1, with F = 0 (no name) wrapping to 4095. */
static unsigned int l_rank_of_field(uint64_t f) {
  return (unsigned int)((f + 4095u) & 4095u);
}

static void node_fini(void) {
  if (arts_node_info.keys != NULL) {
    for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
      free(arts_node_info.keys[t]);
    }
    free(arts_node_info.keys);
    arts_node_info.keys = NULL;
  }
  arts_guid_generator_cleanup();
}

/* The runtime's node init for rank `rank` of `nrank` with `threads` threads:
 * the geometry, then each thread's key counters.  Leaves thread 0 current. */
static void node_init(unsigned int rank, unsigned int nrank,
                      unsigned int threads) {
  node_fini();
  arts_global_rank_id = rank;
  arts_global_rank_count = nrank;
  arts_node_info.total_thread_count = threads;
  arts_node_info.keys = (uint64_t **)calloc(threads, sizeof(uint64_t *));
  arts_guid_node_geometry_init();
  for (unsigned int t = 0; t < threads; t++) {
    arts_thread_info.thread_id = t;
    arts_guid_key_generator_init();
  }
  arts_thread_info.thread_id = 0;
}

/* The geometry node init must set for rank r of n ranks with t threads, or
 * NULL when it does. */
static const char *geometry_mismatch(unsigned int r, unsigned int n,
                                     unsigned int t) {
  uint64_t slice = ((uint64_t)1 << L_KEY_BITS) / n;
  if (arts_guid_table_count != t) {
    return "arts_guid_table_count";
  }
  if (arts_guid_keys_per_thread != slice / t) {
    return "arts_guid_keys_per_thread";
  }
  if (arts_guid_flat_base != slice * r) {
    return "flat base";
  }
  if (arts_guid_flat_slice != slice) {
    return "flat slice";
  }
  if (atomic_load_explicit(&db_seq_next, memory_order_relaxed) != 1) {
    return "DB seq counter";
  }
  return NULL;
}

/* Runs `fn` in a forked child; true when the child ended through
 * arts_abort(1), the exit every ARTS_ERROR takes. */
static int dies(void (*fn)(void)) {
  pid_t pid = fork();
  if (pid == 0) {
    fn();
    _exit(0);
  }
  int st = 0;
  if (pid < 0 || waitpid(pid, &st, 0) != pid) {
    return 0;
  }
  return WIFEXITED(st) && WEXITSTATUS(st) == 1;
}

static void exhaust_db_space(void) {
  /* The rank's counter at the space's last seqs: the next chunk lease runs
   * past it. */
  node_init(0, 1, 1);
  atomic_store_explicit(&db_seq_next, ((uint64_t)1 << L_SEQ_BITS) - 4,
                        memory_order_relaxed);
  (void)arts_db_guid_mint(64);
}

/* The last chunk of the 2^36 seq space is leased whole; the mint after its
 * last seq is a hard error. */
static void exhaust_after_last_chunk(void) {
  node_init(0, 1, 1);
  atomic_store_explicit(&db_seq_next,
                        ((uint64_t)1 << L_SEQ_BITS) - ARTS_GUID_DB_CHUNK,
                        memory_order_relaxed);
  for (uint64_t i = 0; i < ARTS_GUID_DB_CHUNK; i++) {
    (void)arts_db_guid_mint(0);
  }
  (void)arts_db_guid_mint(0);
}

static void exhaust_last_key_plus_one(void) {
  node_init(0, 1, 1);
  *arts_guid_generator_get_key(0, ARTS_GUID_EDT) =
      arts_guid_keys_per_thread - 2;
  (void)arts_guid_create_for_rank(0, ARTS_GUID_EDT);
  (void)arts_guid_create_for_rank(0, ARTS_GUID_EDT);
}

static void mint_before_init(void) {
  node_fini();
  (void)arts_db_guid_mint(64);
}

static void exhaust_thread_block(void) {
  node_init(0, 1, 1);
  *arts_guid_generator_get_key(0, ARTS_GUID_EDT) =
      arts_guid_keys_per_thread - 4;
  for (int i = 0; i < 4; i++) {
    (void)arts_guid_create_for_rank(0, ARTS_GUID_EDT);
  }
}

static void encode_any_rank_flat(void) {
  (void)arts_guid_reserve_range(ARTS_GUID_EVENT, 2, ARTS_HINT_ANY_RANK);
}

static void encode_db_kind_flat(void) {
  (void)arts_guid_create_for_rank(0, ARTS_GUID_DB);
}

static void reserve_db_kind(void) {
  (void)arts_guid_reserve(ARTS_GUID_DB, 0);
}

static void reserve_range_db_kind(void) {
  (void)arts_guid_reserve_range(ARTS_GUID_DB, 2, 0);
}

static void encode_event_home_past_n(void) {
  (void)arts_guid_create_for_rank(arts_global_rank_count, ARTS_GUID_EVENT);
}

static void reserve_edt_home_past_n(void) {
  (void)arts_guid_reserve_range(ARTS_GUID_EDT, 2, arts_global_rank_count);
}

typedef struct {
  uint64_t lo, hi; /* [lo, hi) */
  unsigned int rank;
} block_t;

static int cmp_block(const void *a, const void *b) {
  const block_t *x = (const block_t *)a;
  const block_t *y = (const block_t *)b;
  return (x->lo > y->lo) - (x->lo < y->lo);
}

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a;
  uint64_t y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

int main(void) {

  /* ---- Test 1: field round-trip against the layout above, no cross-field
   * bleed. ---- */
  {
    const unsigned ranks[] = {0u, 1u, 2046u, 2047u, 4093u, L_DIST_RANK};
    const unsigned nranks = sizeof(ranks) / sizeof(ranks[0]);
    const arts_guid_kind_t flat_kinds[] = {ARTS_GUID_EVENT, ARTS_GUID_EDT};
    const unsigned tags[] = {L_TAG_EVENT, L_TAG_EDT};
    const uint64_t keys[] = {0u, 1u, (uint64_t)1 << 49,
                             ((uint64_t)1 << L_KEY_BITS) - 2u};
    for (unsigned t = 0; t < 2; t++) {
      for (unsigned ri = 0; ri < nranks; ri++) {
        for (unsigned ki = 0; ki < 4; ki++) {
          arts_guid_t g =
              ARTS_GUID_MAKE_FLAT(flat_kinds[t], ranks[ri], keys[ki]);
          uint64_t w = l_flat(ranks[ri], keys[ki], tags[t]);
          if ((uint64_t)g != w) {
            FAIL("flat word [rank %u | key %lu | tag %u] built as %lx, "
                 "not %lx\n",
                 ranks[ri], (unsigned long)keys[ki], tags[t], (unsigned long)g,
                 (unsigned long)w);
          }
          if (arts_guid_get_kind(g) != flat_kinds[t]) {
            FAIL("kind decode %u != %u\n", (unsigned)arts_guid_get_kind(g),
                 (unsigned)flat_kinds[t]);
          }
          if (arts_guid_get_rank(g) != ranks[ri]) {
            FAIL("rank decode %u != %u\n", arts_guid_get_rank(g), ranks[ri]);
          }
          if (ARTS_GUID_FLAT_KEY(g) != keys[ki] || l_key(w) != keys[ki]) {
            FAIL("key decode %lu != %lu\n",
                 (unsigned long)ARTS_GUID_FLAT_KEY(g), (unsigned long)keys[ki]);
          }
          if (arts_guid_route_key(g) != keys[ki]) {
            FAIL("dense key of a flat word %lx is %lu, not its key %lu\n",
                 (unsigned long)w, (unsigned long)arts_guid_route_key(g),
                 (unsigned long)keys[ki]);
          }
          if (w < ((uint64_t)1 << L_RANK_SHIFT) || w == (uint64_t)-1 ||
              w == (uint64_t)-2) {
            FAIL("flat word %lx is no name\n", (unsigned long)w);
          }
        }
      }
    }
    /* Block names: every szhint a mint can encode, seqs at both ends. */
    const uint64_t seqs[] = {1u, 2u, ((uint64_t)1 << L_SEQ_BITS) - 1u};
    for (unsigned ri = 0; ri < nranks; ri++) {
      for (uint64_t sz = 0; sz <= 1022u; sz++) {
        for (unsigned si = 0; si < 3; si++) {
          arts_guid_t g = ARTS_GUID_DB_MAKE(ranks[ri], sz, seqs[si]);
          uint64_t w = l_block(ranks[ri], sz, seqs[si]);
          if ((uint64_t)g != w || (w & 63u) != 0 ||
              w < ((uint64_t)1 << L_RANK_SHIFT) || w == (uint64_t)-1 ||
              w == (uint64_t)-2) {
            FAIL("block name [rank %u | szhint %lu | seq %lu] built as %lx, "
                 "not %lx\n",
                 ranks[ri], (unsigned long)sz, (unsigned long)seqs[si],
                 (unsigned long)g, (unsigned long)w);
          }
          if (arts_guid_get_kind(g) != ARTS_GUID_DB ||
              arts_guid_get_rank(g) != ranks[ri] ||
              ARTS_GUID_DB_GET_SZHINT(g) != sz ||
              ARTS_GUID_DB_GET_SEQ(g) != seqs[si] || l_seq(w) != seqs[si]) {
            FAIL("block name [rank %u | szhint %lu | seq %lu] did not "
                 "round-trip\n",
                 ranks[ri], (unsigned long)sz, (unsigned long)seqs[si]);
          }
          if (arts_guid_route_key(g) != ((sz << L_SEQ_BITS) | seqs[si])) {
            FAIL("dense key of block name %lx is %lx, not szhint << 36 | "
                 "seq\n",
                 (unsigned long)w, (unsigned long)arts_guid_route_key(g));
          }
          if (si > 0 && seqs[si] < ((uint64_t)1 << L_SEQ_BITS) - 1u) {
            /* seqs 1 and 2: consecutive seqs, consecutive dense keys */
            if (arts_guid_route_key(g) !=
                arts_guid_route_key(ARTS_GUID_DB_MAKE(ranks[ri], sz, 1)) + 1u) {
              FAIL("consecutive seqs gave non-consecutive dense keys\n");
            }
          }
        }
      }
    }
    /* Consecutive flat keys are consecutive dense keys. */
    for (unsigned t = 0; t < 2; t++) {
      for (uint64_t k = 5; k < 9; k++) {
        if (arts_guid_route_key(ARTS_GUID_MAKE_FLAT(flat_kinds[t], 3, k + 1)) !=
            arts_guid_route_key(ARTS_GUID_MAKE_FLAT(flat_kinds[t], 3, k)) +
                1u) {
          FAIL("consecutive flat keys gave non-consecutive dense keys\n");
        }
      }
    }
    /* Every value of the rank field decodes to F - 1, F = 0 to 4095 and
     * F = 4095 to the round-robin sentinel, whatever the rest of the word. */
    for (uint64_t f = 0; f < 4096u; f++) {
      const uint64_t rests[] = {0u, 5u, 0xABCDEF1u, 0xFFFFFFFFFFFFFu};
      for (unsigned ri = 0; ri < 4; ri++) {
        uint64_t w = (f << L_RANK_SHIFT) | rests[ri];
        if (arts_guid_get_rank((arts_guid_t)w) != l_rank_of_field(f) ||
            (f == 4095u && arts_guid_get_rank((arts_guid_t)w) != L_DIST_RANK) ||
            (f == 0u && arts_guid_get_rank((arts_guid_t)w) != 4095u)) {
          FAIL("rank decode of field %lu is %u\n", (unsigned long)f,
               arts_guid_get_rank((arts_guid_t)w));
        }
        if (f == 0u &&
            arts_guid_get_kind((arts_guid_t)w) != ARTS_GUID_RESERVED) {
          FAIL("a word with F = 0 (%lx) decodes to kind %u\n", (unsigned long)w,
               (unsigned)arts_guid_get_kind((arts_guid_t)w));
        }
        if (f != 0u && l_field(w) != f) {
          FAIL("the test's own field extractor is wrong\n");
        }
      }
    }
    /* NULL_GUID, the route table's markers and values name nothing. */
    const uint64_t nonames[] = {
        0u,
        1u,
        2u,
        42u,
        43u,
        ((uint64_t)1 << 50) | 7u,
        ((uint64_t)2 << 50) | 7u,
        ((uint64_t)1 << 50) | (((uint64_t)1 << 50) - 1u),
        ((uint64_t)2 << 50) | (((uint64_t)1 << 50) - 1u),
        ((uint64_t)1 << 52) - 1u};
    for (unsigned i = 0; i < sizeof(nonames) / sizeof(nonames[0]); i++) {
      arts_guid_t g = (arts_guid_t)nonames[i];
      if (arts_guid_get_kind(g) != ARTS_GUID_RESERVED ||
          arts_guid_get_rank(g) != 4095u) {
        FAIL("the word %lx with F = 0 decodes to kind %u, rank %u\n",
             (unsigned long)nonames[i], (unsigned)arts_guid_get_kind(g),
             arts_guid_get_rank(g));
      }
    }
    if (arts_guid_get_kind(NULL_GUID) != ARTS_GUID_RESERVED ||
        arts_guid_get_rank(NULL_GUID) != 4095u) {
      FAIL("NULL_GUID decodes to kind %u, rank %u\n",
           (unsigned)arts_guid_get_kind(NULL_GUID),
           arts_guid_get_rank(NULL_GUID));
    }
    /* OCR's two sentinels are no names: -1 is a round-robin start word whose
     * key no mint reaches, -2 has clear bit 0 but not the six clear bits of a
     * block's name. */
    if (arts_guid_get_rank((arts_guid_t)-1) != L_DIST_RANK ||
        ARTS_GUID_FLAT_KEY((arts_guid_t)-1) !=
            ((uint64_t)1 << L_KEY_BITS) - 1u) {
      FAIL("the sentinel -1 decodes to rank %u, key %lu\n",
           arts_guid_get_rank((arts_guid_t)-1),
           (unsigned long)ARTS_GUID_FLAT_KEY((arts_guid_t)-1));
    }
    if (arts_guid_get_rank((arts_guid_t)-2) != L_DIST_RANK ||
        ((uint64_t)-2 & 63u) == 0) {
      FAIL("the sentinel -2 decodes to rank %u\n",
           arts_guid_get_rank((arts_guid_t)-2));
    }
    /* No mint reaches key 2^50 - 1: with one rank and one thread the last
     * key a thread mints is 2^50 - 2. */
    node_init(0, 1, 1);
    *arts_guid_generator_get_key(0, ARTS_GUID_EDT) =
        arts_guid_keys_per_thread - 2;
    arts_guid_t lastk = arts_guid_create_for_rank(0, ARTS_GUID_EDT);
    if (l_key((uint64_t)lastk) != ((uint64_t)1 << L_KEY_BITS) - 2u) {
      FAIL("the last key of the only thread is %lu\n",
           (unsigned long)l_key((uint64_t)lastk));
    }
    if (!dies(exhaust_last_key_plus_one)) {
      FAIL("a mint past the last key did not hard-error\n");
    }
  }

  /* ---- Test 2: is_local. ---- */
  node_init(3, 4, 1);
  if (arts_guid_is_local(ARTS_GUID_DB_MAKE(3, 0, 5))) {
    /* ok */
  } else {
    FAIL("is_local(rank==self) returned false\n");
  }
  if (arts_guid_is_local(ARTS_GUID_DB_MAKE(4, 0, 5))) {
    FAIL("is_local(rank!=self) returned true\n");
  }

  /* ---- Test 3: contiguous range round-trip. ---- */
  node_init(0, 1, 1);
  const unsigned SIZE = 64;
  arts_guid_t start = arts_guid_reserve_range(ARTS_GUID_EVENT, SIZE, 0);
  if (start == NULL_GUID) {
    FAIL("reserve_range returned NULL_GUID\n");
  }
  arts_guid_t prev = NULL_GUID;
  for (unsigned i = 0; i < SIZE; i++) {
    arts_guid_t g = arts_guid_from_index(start, i);
    if (arts_guid_get_kind(g) != ARTS_GUID_EVENT) {
      FAIL("range[%u] kind mismatch\n", i);
    }
    if (arts_guid_get_rank(g) != 0) {
      FAIL("range[%u] rank mismatch\n", i);
    }
    if ((uint64_t)g != l_flat(0, l_key((uint64_t)start) + i, L_TAG_EVENT)) {
      FAIL("range[%u] is not the start word plus i << 2\n", i);
    }
    if (i > 0 && g == prev) {
      FAIL("range[%u] not distinct\n", i);
    }
    int64_t idx = arts_guid_index_from(start, g);
    if (idx != (int64_t)i) {
      FAIL("index_from(range[%u]) = %" PRId64 "\n", i, idx);
    }
    prev = g;
  }
  /* foreign-type GUID → -1 */
  arts_guid_t edt0 = arts_guid_reserve_range(ARTS_GUID_EDT, 1, 0);
  if (arts_guid_index_from(start, arts_guid_from_index(edt0, 0)) != -1) {
    FAIL("index_from did not reject foreign type\n");
  }
  /* key below range start → -1 (same type, smaller key) */
  arts_guid_t below =
      (arts_guid_t)l_flat(0, l_key((uint64_t)start) - 1, L_TAG_EVENT);
  if (arts_guid_index_from(start, below) != -1) {
    FAIL("index_from did not reject key below start\n");
  }
  /* same type and key, another rank → -1 */
  if (arts_guid_index_from(start, (arts_guid_t)l_flat(1, l_key((uint64_t)start),
                                                      L_TAG_EVENT)) != -1) {
    FAIL("index_from did not reject a foreign rank\n");
  }
  /* same rank and key, the other tag → -1 */
  if (arts_guid_index_from(start, (arts_guid_t)l_flat(0, l_key((uint64_t)start),
                                                      L_TAG_EDT)) != -1) {
    FAIL("index_from did not reject the other tag\n");
  }
  /* A round-robin range, over three ranks so a wrong home shows. */
  node_init(0, 3, 1);
  arts_guid_t dist =
      arts_guid_reserve_range(ARTS_GUID_EVENT, 8, ARTS_HINT_ROUND_ROBIN);
  if (dist == NULL_GUID) {
    FAIL("round-robin reserve_range returned NULL_GUID\n");
  }
  for (unsigned i = 0; i < 8; i++) {
    arts_guid_t g = arts_guid_from_index(dist, i);
    if (arts_guid_get_rank(g) != i % arts_global_rank_count ||
        arts_guid_index_from(dist, g) != (int64_t)i) {
      FAIL("round-robin range[%u] home or inverse\n", i);
    }
  }
  uint64_t base_key = l_key((uint64_t)dist);
  if (l_field((uint64_t)dist) != 4095u ||
      (uint64_t)dist != l_flat(L_DIST_RANK, base_key, L_TAG_EVENT)) {
    FAIL("a round-robin range's start word does not carry the sentinel\n");
  }
  for (unsigned i = 0; i < 8; i++) {
    if ((uint64_t)arts_guid_from_index(dist, i) !=
        l_flat(i % 3u, base_key + i / 3u, L_TAG_EVENT)) {
      FAIL("round-robin range[%u] is not (i mod N, base + i / N)\n", i);
    }
  }
  if (base_key == 0) {
    FAIL("round-robin range has base key 0\n");
  }
  if (arts_guid_index_from(
          dist, (arts_guid_t)l_flat(0, base_key - 1, L_TAG_EVENT)) != -1) {
    FAIL("index_from did not reject a key below the round-robin base\n");
  }
  if (arts_guid_index_from(dist, (arts_guid_t)l_flat(arts_global_rank_count,
                                                     base_key, L_TAG_EVENT)) !=
      -1) {
    FAIL("index_from did not reject a home past the last rank\n");
  }

  /* ---- Test 4: counter disjointness across type. ---- */
  node_init(0, 1, 1);
  arts_guid_t a = arts_db_guid_mint(64);
  arts_guid_t b = arts_db_guid_mint(64);
  if (a == b) {
    FAIL("two same-(rank,type) reserves aliased\n");
  }
  arts_guid_t e = arts_guid_create_for_rank(0, ARTS_GUID_EVENT);
  /* different kind → different word: the DB name's low bit is clear and the
   * event's tag is set. */
  if (a == e) {
    FAIL("DB and EVENT GUID aliased\n");
  }

  /* ---- Test 5: exhaustion is a HARD ERROR (forked children). ---- */
  if (!dies(exhaust_db_space)) {
    FAIL("DB seq space exhaustion did not hard-error\n");
  }
  if (!dies(exhaust_after_last_chunk)) {
    FAIL("the mint after the last seq of the space did not hard-error\n");
  }
  if (!dies(mint_before_init)) {
    FAIL("a DB mint before node init did not hard-error\n");
  }
  if (!dies(exhaust_thread_block)) {
    FAIL("flat-kind block exhaustion did not hard-error\n");
  }

  /* ---- Test 6: szhint — the mint keys the length's bound, which covers it,
   * and every length a create accepts encodes below the all-ones value. */
  {
    node_init(1, 2, 1);
    uint64_t probes[] = {0,    1,    63,   64,   65,   2047, 2048,
                         2049, 4095, 4096, 4097, 65536};
    for (unsigned i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint64_t sz = probes[i];
      arts_guid_t g = arts_db_guid_mint(sz);
      if (arts_guid_get_kind(g) != ARTS_GUID_DB ||
          arts_guid_get_rank(g) != 1u ||
          ARTS_GUID_DB_GET_SZHINT(g) != arts_db_szhint_encode(sz) ||
          l_seq((uint64_t)g) != i + 1u ||
          (uint64_t)g != l_block(1, arts_db_szhint_encode(sz), i + 1u)) {
        FAIL("the mint of a %lu-byte block did not key [szhint | own seq]\n",
             (unsigned long)sz);
      }
      uint64_t bound = arts_db_szhint_bound(g);
      if (bound < sz) {
        FAIL("szhint bound %lu < size %lu\n", (unsigned long)bound,
             (unsigned long)sz);
      }
      if (sz >= 4096 && bound > sz + sz / 32 + 64) {
        FAIL("szhint overshoot too large: size %lu bound %lu\n",
             (unsigned long)sz, (unsigned long)bound);
      }
      if (sz != 0 && bound == 0) {
        FAIL("a %lu-byte block decoded no bound\n", (unsigned long)sz);
      }
    }
    /* power sweep up to ARTS_DB_SIZE_MAX: the bound covers each length and the
     * one below it, and no length reaches the all-ones value. */
    for (uint64_t sz = 64; sz <= ARTS_DB_SIZE_MAX; sz <<= 1) {
      uint64_t hints[2] = {arts_db_szhint_encode(sz),
                           arts_db_szhint_encode(sz - 1)};
      uint64_t lens[2] = {sz, sz - 1};
      for (unsigned k = 0; k < 2; k++) {
        if (hints[k] >= ARTS_GUID_DB_SZHINT_MASK) {
          FAIL("size %lu encodes the all-ones value\n",
               (unsigned long)lens[k]);
        }
        arts_guid_t g = ARTS_GUID_DB_MAKE(1, hints[k], 7);
        if (arts_db_szhint_bound(g) < lens[k]) {
          FAIL("power sweep: bound %lu < size %lu\n",
               (unsigned long)arts_db_szhint_bound(g),
               (unsigned long)lens[k]);
        }
      }
    }
    /* ARTS_DB_SIZE_MAX, the largest length a create accepts, decodes
     * exactly. */
    {
      uint64_t hint = arts_db_szhint_encode(ARTS_DB_SIZE_MAX);
      arts_guid_t gm = ARTS_GUID_DB_MAKE(1, hint, 9);
      if (hint >= ARTS_GUID_DB_SZHINT_MASK ||
          arts_db_szhint_bound(gm) != ARTS_DB_SIZE_MAX) {
        FAIL("ARTS_DB_SIZE_MAX does not encode exactly\n");
      }
    }
  }

  /* ---- Test 7: node init fixes the geometry; the thread blocks of ranks of
   * 2-5 threads are disjoint and inside their rank's slice. ---- */
  {
    static const struct {
      unsigned int nrank;
      unsigned int count; /* simulated ranks */
      unsigned int rank[5];
      unsigned int threads[5];
    } shapes[] = {
        {5, 5, {0, 1, 2, 3, 4}, {2, 3, 4, 5, 2}},
        {3, 3, {0, 1, 2}, {4, 3, 2}},
        {2, 2, {0, 1}, {3, 5}},
        {L_RANK_MAX, 4, {0, 1, 2047, L_RANK_MAX - 1}, {5, 4, 3, 2}},
    };
    const uint64_t space = (uint64_t)1 << L_KEY_BITS;
    for (unsigned si = 0; si < sizeof(shapes) / sizeof(shapes[0]); si++) {
      unsigned int n = shapes[si].nrank;
      uint64_t slice = space / n;
      block_t blocks[5 * MAX_THREADS];
      unsigned int nblocks = 0;
      for (unsigned ri = 0; ri < shapes[si].count; ri++) {
        unsigned int r = shapes[si].rank[ri];
        unsigned int nt = shapes[si].threads[ri];
        node_init(r, n, nt);
        const char *bad = geometry_mismatch(r, n, nt);
        if (bad != NULL) {
          FAIL("rank %u of %u, %u threads: node init set the wrong %s\n", r, n,
               nt, bad);
        }
        if (slice * (r + 1) > space) {
          FAIL("rank %u of %u: the slice runs past the key field\n", r, n);
        }
        uint64_t base = arts_guid_flat_base;
        for (unsigned int t = 0; t < nt; t++) {
          uint64_t lo = base + arts_guid_keys_per_thread * t;
          uint64_t hi = lo + arts_guid_keys_per_thread;
          blocks[nblocks++] = (block_t){lo, hi, r};
          arts_thread_info.thread_id = t;
          unsigned int home = (r + t) % n;
          arts_guid_t gf = arts_guid_create_for_rank(home, ARTS_GUID_EVENT);
          *arts_guid_generator_get_key(home, ARTS_GUID_EDT) =
              arts_guid_keys_per_thread - 2;
          arts_guid_t gl = arts_guid_create_for_rank(home, ARTS_GUID_EDT);
          uint64_t first = l_key((uint64_t)gf);
          uint64_t last = l_key((uint64_t)gl);
          if ((uint64_t)gf != l_flat(home, lo + 1, L_TAG_EVENT) ||
              (uint64_t)gl != l_flat(home, hi - 2, L_TAG_EDT) ||
              first != lo + 1 || last != hi - 2) {
            FAIL("rank %u of %u, thread %u: mints left the block [%" PRIu64
                 ", %" PRIu64 ")\n",
                 r, n, t, lo, hi);
          }
          arts_guid_t db = arts_db_guid_mint(64);
          if (arts_guid_get_rank(db) != r || l_seq((uint64_t)db) != t + 1u ||
              (uint64_t)db != l_block(r, arts_db_szhint_encode(64), t + 1u)) {
            FAIL("rank %u of %u: a data-block mint does not name the rank "
                 "and the counter's next seq\n",
                 r, n);
          }
        }
        arts_thread_info.thread_id = 0;
        node_init(r, n, nt);
        bad = geometry_mismatch(r, n, nt);
        if (bad != NULL) {
          FAIL("rank %u of %u: node init after mints set the wrong %s\n", r, n,
               bad);
        }
      }
      qsort(blocks, nblocks, sizeof(blocks[0]), cmp_block);
      for (unsigned int i = 0; i < nblocks; i++) {
        if (blocks[i].lo < slice * blocks[i].rank ||
            blocks[i].hi > slice * (blocks[i].rank + 1)) {
          FAIL("%u ranks: a block of rank %u leaves its slice\n", n,
               blocks[i].rank);
        }
        if (i > 0 && blocks[i].lo < blocks[i - 1].hi) {
          FAIL("%u ranks: blocks of ranks %u and %u overlap\n", n,
               blocks[i - 1].rank, blocks[i].rank);
        }
      }
    }
  }

  /* ---- Test 8: two ranks running the same reserve sequence get distinct
   * GUIDs, each in its minter's slice; the encoder's rank guards. ---- */
  {
    enum { NRANK = 2, NKINDS = 3, PER_HOME = 2 + 3 };
    enum { PER_RANK = NKINDS * NRANK * PER_HOME };
    static const arts_guid_kind_t kinds[NKINDS] = {
        ARTS_GUID_DB, ARTS_GUID_EVENT, ARTS_GUID_EDT};
    static const unsigned int threads[NRANK] = {2, 3};
    uint64_t got[NRANK * PER_RANK];
    unsigned int n = 0;
    for (unsigned int r = 0; r < NRANK; r++) {
      node_init(r, NRANK, threads[r]);
      for (unsigned int ki = 0; ki < NKINDS; ki++) {
        for (unsigned int h = 0; h < NRANK; h++) {
          arts_guid_t seq[PER_HOME];
          if (kinds[ki] == ARTS_GUID_DB) {
            if (h != r) {
              continue; /* a data block is minted for the minting rank */
            }
            for (unsigned int i = 0; i < PER_HOME; i++) {
              seq[i] = arts_db_guid_mint((uint64_t)i * 64u);
            }
          } else {
            seq[0] = arts_guid_reserve(kinds[ki], h);
            seq[1] = arts_guid_reserve(kinds[ki], h);
            arts_guid_t range = arts_guid_reserve_range(kinds[ki], 3, h);
            for (unsigned int i = 0; i < 3; i++) {
              seq[2 + i] = arts_guid_from_index(range, i);
            }
          }
          for (unsigned int i = 0; i < PER_HOME; i++) {
            int in_slice =
                kinds[ki] == ARTS_GUID_DB
                    ? l_seq((uint64_t)seq[i]) != 0
                    : l_key((uint64_t)seq[i]) - arts_guid_flat_base <
                          arts_guid_keys_per_thread * arts_guid_table_count;
            if (arts_guid_get_kind(seq[i]) != kinds[ki] ||
                arts_guid_get_rank(seq[i]) != h || !in_slice) {
              FAIL("rank %u: GUID %u of kind %u on home %u is not its own\n", r,
                   i, (unsigned)kinds[ki], h);
            }
            got[n++] = (uint64_t)seq[i];
          }
        }
      }
    }
    qsort(got, n, sizeof(got[0]), cmp_u64);
    for (unsigned int i = 1; i < n; i++) {
      if (got[i] == got[i - 1]) {
        FAIL("two ranks running one reserve sequence minted GUID %" PRIx64
             " twice\n",
             got[i]);
      }
    }
    if (!dies(encode_any_rank_flat)) {
      FAIL("ARTS_HINT_ANY_RANK reached the encoder without a hard error\n");
    }
    if (!dies(reserve_db_kind) || !dies(reserve_range_db_kind)) {
      FAIL("a reservation of a data-block kind did not hard-error\n");
    }
    if (!dies(encode_db_kind_flat)) {
      FAIL("a flat mint of a data-block kind did not hard-error\n");
    }
    if (!dies(encode_event_home_past_n) || !dies(reserve_edt_home_past_n)) {
      FAIL("an EVENT or EDT home >= N did not hard-error\n");
    }
  }

  /* ---- Test 9: the rank's one DB seq counter. ---- */
  {
    node_fini();
    if (atomic_load_explicit(&db_seq_next, memory_order_relaxed) != 0) {
      FAIL("the DB seq counter is not 0 before node init\n");
    }
    node_init(0, 2, 1);
    const uint64_t chunk = ARTS_GUID_DB_CHUNK;
    if (atomic_load_explicit(&db_seq_next, memory_order_relaxed) != 1) {
      FAIL("the DB seq counter does not start at 1\n");
    }
    for (uint64_t i = 0; i < chunk; i++) {
      uint64_t q = l_seq((uint64_t)arts_db_guid_mint(0));
      if (q != 1 + i) {
        FAIL("mint %lu of the first chunk has seq %lu\n", (unsigned long)i,
             (unsigned long)q);
      }
    }
    if (atomic_load_explicit(&db_seq_next, memory_order_relaxed) !=
        1 + chunk) {
      FAIL("one chunk leased, the counter is not at 1 + chunk\n");
    }
    if (l_seq((uint64_t)arts_db_guid_mint(0)) != 1 + chunk ||
        atomic_load_explicit(&db_seq_next, memory_order_relaxed) !=
            1 + 2 * chunk) {
      FAIL("the second chunk is not the counter's next span\n");
    }
    /* The space's last chunk is leased whole. */
    node_init(0, 2, 1);
    const uint64_t space_end = (uint64_t)1 << L_SEQ_BITS;
    atomic_store_explicit(&db_seq_next, space_end - chunk,
                          memory_order_relaxed);
    if (l_seq((uint64_t)arts_db_guid_mint(0)) != space_end - chunk) {
      FAIL("the last chunk of the seq space was not leased\n");
    }
    uint64_t lastq = 0;
    arts_guid_t lastg = NULL_GUID;
    for (uint64_t i = 1; i < chunk; i++) {
      lastg = arts_db_guid_mint(0);
      lastq = l_seq((uint64_t)lastg);
    }
    if (lastq != space_end - 1 ||
        (uint64_t)lastg !=
            l_block(0, arts_db_szhint_encode(0), space_end - 1)) {
      FAIL("the last seq of the space is %lu, not 2^36 - 1\n",
           (unsigned long)lastq);
    }
  }

  node_fini();
  printf("PASS guid_encoding_roundtrip: field round-trip, range inverse, "
         "counter disjoint, exhaustion hard-errors, szhint bound-covers, "
         "rank-sliced thread blocks, same sequence distinct per rank, rank "
         "guards, data-block reservation and flat mint refused, the one DB "
         "seq counter\n");
  return 0;
}
