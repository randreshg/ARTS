/* SPDX-License-Identifier: Apache-2.0
 *
 * Single-thread functional + edge coverage of the Chase-Lev deque
 * (libs/src/core/utils/deque.c).  No concurrency: this pins the owner-side
 * contract that the race tests build on.
 *
 * Properties exercised:
 *   1. LIFO via push_front / pop_front: items come back newest-first; the
 *      deque drains to empty (pop_front returns NULL) and stays empty.
 *   2. FIFO via push_front / pop_back: the steal end returns oldest-first
 *      (single-threaded, so pop_back's CAS always succeeds against a quiet
 *      top).  Drains to empty.
 *   3. Segment grow + doubling + modulo wrap: pushing past the initial
 *      capacity forces grow_circular_array (size*2); after several grows the
 *      whole sequence is still recovered in order, proving the [t,b) copy and
 *      i%size indexing across multiple segments is correct.  We start with a
 *      small deque so the index wraps within a segment too.
 *   4. Interleaved push/pop_front then push again reuses slots via modulo.
 *   5. A size==1 deque: push_front's grow trigger `b >= a->size - 1 + t` is
 *      (bottom >= top) there, which holds at init, so the first push grows
 *      the array — the ordinary ring that keeps one slot free.  Its first
 *      push and pop work across that grow.  It is the smallest deque config
 *      load accepts: worker_init_deque_size=0 is refused.
 *   6. arts_deque_length: what the pushes and the pops at both ends leave,
 *      0 on an empty deque, across a grow too.
 */

#include "arts/utils/deque.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Encode small integers as non-NULL pointers (NULL is the empty sentinel). */
static inline void *enc(uint64_t v) { return (void *)(uintptr_t)(v + 1); }
static inline uint64_t dec(void *p) { return (uint64_t)(uintptr_t)p - 1; }

static int fail(const char *msg) {
  (void)fprintf(stderr, "FAIL deque_single_thread: %s\n", msg);
  return 1;
}

int main(void) {
  /* ---- 1. LIFO: push_front N, pop_front returns reverse order. ---- */
  {
    struct arts_deque_s *d = arts_deque_new(8);
    const uint64_t N = 5;
    for (uint64_t i = 0; i < N; i++) {
      arts_deque_push_front(d, enc(i), 0);
    }
    for (uint64_t i = 0; i < N; i++) {
      void *o = arts_deque_pop_front(d);
      if (o == NULL)
        return fail("LIFO: premature empty");
      uint64_t got = dec(o);
      uint64_t want = N - 1 - i; /* newest first */
      if (got != want) {
        (void)fprintf(
            stderr, "LIFO: pos %" PRIu64 " got %" PRIu64 " want %" PRIu64 "\n",
            i, got, want);
        return fail("LIFO order wrong");
      }
    }
    if (arts_deque_pop_front(d) != NULL)
      return fail("LIFO: not empty");
    /* repeated pop on empty stays empty (bottom restored to top). */
    if (arts_deque_pop_front(d) != NULL)
      return fail("LIFO: empty unstable");
    arts_deque_delete(d);
  }

  /* ---- 2. FIFO: push_front N, pop_back returns insertion order. ---- */
  {
    struct arts_deque_s *d = arts_deque_new(8);
    const uint64_t N = 5;
    for (uint64_t i = 0; i < N; i++) {
      arts_deque_push_front(d, enc(i), 0);
    }
    for (uint64_t i = 0; i < N; i++) {
      void *o = arts_deque_pop_back(d);
      if (o == NULL)
        return fail("FIFO: premature empty");
      uint64_t got = dec(o);
      if (got != i) { /* oldest first */
        (void)fprintf(stderr, "FIFO: pos %" PRIu64 " got %" PRIu64 "\n", i,
                      got);
        return fail("FIFO order wrong");
      }
    }
    if (arts_deque_pop_back(d) != NULL)
      return fail("FIFO: not empty");
    arts_deque_delete(d);
  }

  /* ---- 3. Grow + wrap: push far past the initial capacity (forces several
   *        doublings), pop_back drains all in FIFO order. ---- */
  {
    const unsigned int init = 2;
    struct arts_deque_s *d = arts_deque_new(init);
    const uint64_t N = 1000; /* 2 -> 4 -> 8 -> ... many grows */
    for (uint64_t i = 0; i < N; i++) {
      arts_deque_push_front(d, enc(i), 0);
    }
    /* pop_back (FIFO) should return 0,1,2,...,N-1 — proves the grow copy of
     * the live window [t,b) and the i%size indexing across segments. */
    for (uint64_t i = 0; i < N; i++) {
      void *o = arts_deque_pop_back(d);
      if (o == NULL)
        return fail("grow: premature empty");
      if (dec(o) != i) {
        (void)fprintf(stderr, "grow: pos %" PRIu64 " got %" PRIu64 "\n", i,
                      dec(o));
        return fail("grow: value lost/reordered across segments");
      }
    }
    if (arts_deque_pop_back(d) != NULL)
      return fail("grow: not empty");
    arts_deque_delete(d);
  }

  /* ---- 3b. Grow then LIFO drain (pop_front across grown segments). ---- */
  {
    struct arts_deque_s *d = arts_deque_new(2);
    const uint64_t N = 500;
    for (uint64_t i = 0; i < N; i++) {
      arts_deque_push_front(d, enc(i), 0);
    }
    for (uint64_t i = 0; i < N; i++) {
      void *o = arts_deque_pop_front(d);
      if (o == NULL)
        return fail("grow-LIFO: premature empty");
      uint64_t want = N - 1 - i;
      if (dec(o) != want)
        return fail("grow-LIFO: order wrong");
    }
    if (arts_deque_pop_front(d) != NULL)
      return fail("grow-LIFO: not empty");
    arts_deque_delete(d);
  }

  /* ---- 4. Interleaved push/pop_front, then re-push: modulo slot reuse. ----
   */
  {
    struct arts_deque_s *d = arts_deque_new(4);
    arts_deque_push_front(d, enc(10), 0);
    arts_deque_push_front(d, enc(11), 0);
    if (dec(arts_deque_pop_front(d)) != 11)
      return fail("interleave a");
    arts_deque_push_front(d, enc(12), 0);
    if (dec(arts_deque_pop_front(d)) != 12)
      return fail("interleave b");
    if (dec(arts_deque_pop_front(d)) != 10)
      return fail("interleave c");
    if (arts_deque_pop_front(d) != NULL)
      return fail("interleave d");
    arts_deque_delete(d);
  }

  /* ---- 5. size==1 deque: the grow trigger (b>=t) holds at init, so the
   *        first push grows. ---- */
  {
    struct arts_deque_s *d = arts_deque_new(1);
    arts_deque_push_front(d, enc(7), 0);
    void *o = arts_deque_pop_front(d);
    if (o == NULL || dec(o) != 7)
      return fail("size==1: push/pop broken");
    arts_deque_delete(d);
  }

  /* ---- 6. The length, in a segment and across grows. ---- */
  for (unsigned int size = 2; size <= 8; size *= 4) {
    struct arts_deque_s *d = arts_deque_new(size);
    if (arts_deque_length(d) != 0)
      return fail("length: a new deque");
    if (arts_deque_pop_front(d) != NULL || arts_deque_length(d) != 0)
      return fail("length: after a pop that found nothing");
    for (uint64_t i = 0; i < 3; i++)
      arts_deque_push_front(d, enc(i), 0);
    if (arts_deque_length(d) != 3)
      return fail("length: three pushes");
    arts_deque_push_front(d, enc(3), 0);
    if (arts_deque_pop_front(d) == NULL || arts_deque_pop_back(d) == NULL)
      return fail("length: premature empty");
    if (arts_deque_length(d) != 2)
      return fail("length: four pushes and a pop at each end");
    arts_deque_delete(d);
  }

  printf("PASS deque_single_thread: LIFO/FIFO/grow/wrap/size==1 "
         "boundary/length OK\n");
  return 0;
}

/* ── libc-backed shims so the test links deque.c without the ARTS runtime ── */
void *arts_calloc_aligned(size_t nmemb, size_t size, size_t align) {
  void *p = NULL;
  size_t total = nmemb * size;
  if (align < sizeof(void *))
    align = sizeof(void *);
  /* round total up to a multiple of align (posix_memalign requirement). */
  size_t rem = total % align;
  if (rem)
    total += align - rem;
  if (posix_memalign(&p, align, total) != 0)
    return NULL;
  memset(p, 0, total);
  return p;
}
void arts_free(void *ptr) { free(ptr); }
