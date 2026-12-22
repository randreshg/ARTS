/* SPDX-License-Identifier: Apache-2.0
 *
 * Footprint-counter balance of the arts_malloc/arts_calloc/arts_realloc/
 * arts_free family in libs/src/core/utils/malloc.c.
 *
 * The family stores no per-allocation header: it bumps
 * BYTES_MEMORY_FOOTPRINT by the size of the allocator's block (under mimalloc
 * the whole block, as the allocation reports it; under the C library the
 * block's usable size) on each alloc and decrements by the size the free
 * reports.  That size is at least the usable size and belongs to the block, so
 * matched alloc/free is exactly net zero.  This test pins:
 *
 *   1. Matched alloc/free leaves the footprint at its starting value (net 0),
 *      and the bump is no less than the allocator's usable size.
 *   2. size==0 semantics: arts_malloc(0)==NULL (no counter bump),
 *      arts_calloc(0,_)==arts_calloc(_,0)==NULL, arts_realloc(p,0) frees and
 *      returns NULL, arts_realloc(NULL,0)==NULL.
 *   3. calloc zero-initialises and balances.
 *   4. realloc (grow and shrink) re-bases the footprint to the new block and
 *      stays balanced across the eventual free.
 *   5. Concurrent consistency: N threads each malloc+free M blocks; the
 *      footprint counter (an atomic add/sub) returns to its start with no torn
 *      updates.
 *   6. The size at the free equals the size at the allocation, block by block,
 *      over sizes and alignments, for blocks freed in another order than they
 *      were made and on another thread, and after a realloc, in place or not:
 *      an aligned pointer may lie inside its block, and the free must still
 *      take out the whole of it.  Which allocator build this runs on, with or
 *      without padding, is the tree's build type.
 *
 * STANDALONE STRATEGY: malloc.c reaches the footprint macro and ARTS_ERROR via
 * the heavy "arts/system/print.h" -> runtime_state.h -> counter chain.  To
 * unit-test it without the runtime we pre-define the include guards of those
 * headers and supply our own minimal ARTS_ERROR / footprint macros, then
 * #include the malloc.c translation unit directly.  Our footprint macros target
 * a test-local atomic counter so we can observe balance exactly.  malloc.c
 * exposes ARTS_SYS_USABLE (mi_usable_size or ARTS_SYS_USABLE for whichever
 * allocator the build selected), which we reuse for the exact expected bumps so
 * the test is path-agnostic.  (Precedent: tests build edt_gpu.cu by
 * #include'ing edt.c.)
 */

#include "arts/utils/stdatomic_compat.h"
#include <inttypes.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- test-local footprint counter the included malloc.c will drive ---- */
static _Atomic(uint_least64_t) g_footprint;

/* ---- stub the runtime macros malloc.c expects, and block the heavy headers
 *      by pre-asserting their include guards. ---- */
#define ARTS_SYSTEM_PRINT_H 1 /* skip arts/system/print.h body */
#define ARTS_DEFS_H 1         /* skip arts/defs.h body */

/* print.h would have provided ARTS_ERROR (which aborts).  Keep the abort
 * semantics so invalid-param paths terminate as the real runtime does. */
#define ARTS_ERROR(...)                                                        \
  do {                                                                         \
    (void)fprintf(stderr, "ARTS_ERROR: " __VA_ARGS__);                         \
    (void)fprintf(stderr, "\n");                                               \
    abort();                                                                   \
  } while (0)

/* counter.h footprint macros (normally generated into Preamble.h). */
#define ENABLE_BYTES_MEMORY_FOOTPRINT 1
#define INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(v)                                 \
  atomic_fetch_add_explicit(&g_footprint, (uint64_t)(v), memory_order_relaxed)
#define DECREMENT_BYTES_MEMORY_FOOTPRINT_BY(v)                                 \
  atomic_fetch_sub_explicit(&g_footprint, (uint64_t)(v), memory_order_relaxed)

/* Now pull in the unit under test (also makes ARTS_SYS_USABLE visible). */
#include "../../libs/src/core/utils/malloc.c"

static uint64_t footprint(void) {
  return atomic_load_explicit(&g_footprint, memory_order_relaxed);
}

/* The size of the block that holds p: what an allocation of its class adds. */
static uint64_t block_of(void *p) {
#ifdef ARTS_MALLOC_MIMALLOC
  size_t pre = 0, post = 0;
  /* A request of the block's own usable size stays in place. */
  if (mi_urealloc(p, mi_usable_size(p), &pre, &post) != p || pre != post) {
    (void)fprintf(stderr, "FAIL malloc_footprint_balance: block_of moved\n");
    exit(1);
  }
  return post;
#else
  return ARTS_SYS_USABLE(p);
#endif
}

/* ---- the size at the free is the size at the allocation ---- */
#define S_KEEP 24
struct kept {
  void *p[S_KEEP];
  uint64_t in[S_KEEP]; /* what its allocation added */
  size_t size, align;
  int bad;
};

static void free_kept(struct kept *k) {
  for (int j = 0; j < S_KEEP; j++) {
    int i = (j * 7) % S_KEEP; /* not the order they were made in */
    uint64_t before = footprint();
    arts_free(k->p[i]);
    uint64_t out = before - footprint();
    if (out != k->in[i]) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: size %zu align %zu: the "
                    "allocation added %" PRIu64 ", the free took %" PRIu64 "\n",
                    k->size, k->align, k->in[i], out);
      k->bad = 1;
    }
  }
}
static void *free_elsewhere(void *arg) {
  free_kept((struct kept *)arg);
  return NULL;
}

static int sizes_and_alignments(void) {
  static const size_t aligns[] = {0,   16,   32,   64,    128,
                                  256, 1024, 4096, 65536, (size_t)1 << 20};
  int bad = 0;
  for (size_t a = 0; a < sizeof(aligns) / sizeof(aligns[0]); a++) {
    for (size_t size = 1; size < 400000; size += 1 + size / 9) {
      struct kept k = {.size = size, .align = aligns[a]};
      for (int i = 0; i < S_KEEP; i++) {
        uint64_t before = footprint();
        k.p[i] = aligns[a] == 0
                     ? (i % 2 ? arts_calloc(1, size) : arts_malloc(size))
                 : i % 2 ? arts_calloc_aligned(1, size, aligns[a])
                         : arts_malloc_aligned(size, aligns[a]);
        k.in[i] = footprint() - before;
        if (k.in[i] < size) {
          (void)fprintf(stderr,
                        "FAIL malloc_footprint_balance: size %zu align %zu "
                        "added %" PRIu64 "\n",
                        size, aligns[a], k.in[i]);
          bad = 1;
        }
      }
      pthread_t t;
      if (size % 4 == 0 && pthread_create(&t, NULL, free_elsewhere, &k) == 0) {
        (void)pthread_join(t, NULL);
      } else {
        free_kept(&k);
      }
      bad |= k.bad;
    }
  }
  return bad;
}

/* Resizes within a block, to a smaller one and to a larger one: the footprint
 * is the block's after each, and the free takes that. */
static int reallocs(void) {
  int bad = 0;
  for (size_t from = 1; from < 20000; from += 1 + from / 5) {
    for (size_t to = 1; to < 40000; to += 1 + to / 3) {
      uint64_t base = footprint();
      void *p = arts_realloc(arts_malloc(from), to);
      uint64_t held = footprint() - base;
      uint64_t block = block_of(p);
      arts_free(p);
      if (held != block || footprint() != base) {
        (void)fprintf(stderr,
                      "FAIL malloc_footprint_balance: realloc %zu -> %zu held "
                      "%" PRIu64 " of a block of %" PRIu64 ", left %" PRId64
                      "\n",
                      from, to, held, block, (int64_t)(footprint() - base));
        bad = 1;
      }
    }
  }
  return bad;
}

/* ---- concurrent balance ---- */
#define C_THREADS 10
#define C_ITERS 20000
static _Atomic(int) g_gate;

static void *churn(void *arg) {
  (void)arg;
  while (atomic_load_explicit(&g_gate, memory_order_acquire) == 0) {
  }
  for (int i = 0; i < C_ITERS; i++) {
    size_t sz = (size_t)((i % 257) + 1); /* 1..257 bytes */
    void *p = arts_malloc(sz);
    /* touch the memory so ASan would catch under-allocation */
    ((volatile char *)p)[0] = (char)i;
    ((volatile char *)p)[sz - 1] = (char)i;
    arts_free(p);
  }
  return NULL;
}

int main(void) {
  int rc = 0;
  atomic_init(&g_footprint, 0);

  /* ===== Part 1: matched alloc/free is net zero; bump == usable size. ===== */
  {
    uint64_t base = footprint();
    void *p = arts_malloc(123);
    uint64_t bumped = footprint() - base;
    size_t usable = ARTS_SYS_USABLE(p);
    if (bumped < usable || usable < 123) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: malloc(123) bumped %" PRIu64
                    ", expected at least usable=%zu (>=123)\n",
                    bumped, usable);
      rc = 1;
    }
    arts_free(p);
    if (footprint() != base) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: free did not restore "
                    "footprint (%" PRIu64 " != %" PRIu64 ")\n",
                    footprint(), base);
      rc = 1;
    }
  }

  /* ===== Part 2: size==0 / NULL semantics, no counter bump. ===== */
  {
    uint64_t base = footprint();
    if (arts_malloc(0) != NULL) {
      (void)fprintf(stderr, "FAIL malloc_footprint_balance: malloc(0)!=NULL\n");
      rc = 1;
    }
    if (arts_calloc(0, 16) != NULL || arts_calloc(16, 0) != NULL) {
      (void)fprintf(stderr, "FAIL malloc_footprint_balance: calloc 0 path\n");
      rc = 1;
    }
    if (arts_realloc(NULL, 0) != NULL) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: realloc(NULL,0)!=NULL\n");
      rc = 1;
    }
    /* realloc(p,0) frees and returns NULL, restoring footprint */
    void *p = arts_malloc(64);
    if (arts_realloc(p, 0) != NULL) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: realloc(p,0)!=NULL\n");
      rc = 1;
    }
    if (footprint() != base) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: zero-size paths perturbed "
                    "footprint (%" PRIu64 " != %" PRIu64 ")\n",
                    footprint(), base);
      rc = 1;
    }
  }

  /* ===== Part 3: calloc zero-initialises and balances. ===== */
  {
    uint64_t base = footprint();
    size_t n = 32, sz = 8;
    unsigned char *p = (unsigned char *)arts_calloc(n, sz);
    for (size_t i = 0; i < n * sz; i++) {
      if (p[i] != 0) {
        (void)fprintf(stderr,
                      "FAIL malloc_footprint_balance: calloc not zeroed\n");
        rc = 1;
        break;
      }
    }
    if (footprint() < base + ARTS_SYS_USABLE(p)) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: calloc footprint wrong\n");
      rc = 1;
    }
    arts_free(p);
    if (footprint() != base) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: calloc/free not net 0\n");
      rc = 1;
    }
  }

  /* ===== Part 4: realloc shrink re-bases the footprint and stays balanced. */
  {
    uint64_t base = footprint();
    void *p = arts_malloc(1000);
    void *q =
        arts_realloc(p, 100); /* shrink: footprint follows the new block */
    if (footprint() - base != block_of(q)) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: shrink footprint %" PRIu64
                    " != base+block %" PRIu64 "\n",
                    footprint(), base + block_of(q));
      rc = 1;
    }
    arts_free(q);
    if (footprint() != base) {
      (void)fprintf(
          stderr,
          "FAIL malloc_footprint_balance: realloc shrink+free not net "
          "0 (got %" PRIu64 ", expected %" PRIu64 ")\n",
          footprint(), base);
      rc = 1;
    }
  }

  /* ===== Part 5: realloc grow preserves bytes, re-bases, and balances. =====
   */
  {
    uint64_t base = footprint();
    unsigned char *p = (unsigned char *)arts_malloc(16);
    for (int i = 0; i < 16; i++) {
      p[i] = (unsigned char)(i + 1);
    }
    unsigned char *q = (unsigned char *)arts_realloc(p, 64); /* grow */
    for (int i = 0; i < 16; i++) {
      if (q[i] != (unsigned char)(i + 1)) {
        (void)fprintf(stderr,
                      "FAIL malloc_footprint_balance: grow lost byte %d\n", i);
        rc = 1;
        break;
      }
    }
    if (footprint() - base != block_of(q)) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: grow footprint %" PRIu64
                    " != base+block %" PRIu64 "\n",
                    footprint(), base + block_of(q));
      rc = 1;
    }
    arts_free(q);
    if (footprint() != base) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: grow/free not net 0\n");
      rc = 1;
    }
  }

  /* ===== Part 6: concurrent malloc/free returns footprint to start. ===== */
  {
    uint64_t base = footprint();
    atomic_init(&g_gate, 0);
    pthread_t th[C_THREADS];
    for (int i = 0; i < C_THREADS; i++) {
      pthread_create(&th[i], NULL, churn, NULL);
    }
    atomic_store_explicit(&g_gate, 1, memory_order_release);
    for (int i = 0; i < C_THREADS; i++) {
      pthread_join(th[i], NULL);
    }
    if (footprint() != base) {
      (void)fprintf(stderr,
                    "FAIL malloc_footprint_balance: concurrent net %" PRIu64
                    " != %" PRIu64 " (torn footprint updates)\n",
                    footprint(), base);
      rc = 1;
    }
  }

  /* ===== Part 7: the size at the free is the size at the allocation. ===== */
  rc |= sizes_and_alignments();
  rc |= reallocs();

  if (rc) {
    return 1;
  }
  printf("PASS malloc_footprint_balance: net-zero matched alloc/free, the free "
         "takes the block its allocation added over sizes and alignments, "
         "size==0 NULL paths, calloc zeroing, realloc grow/shrink "
         "re-base + net-correct, %d-thread concurrent balance\n",
         C_THREADS);
  return 0;
}
