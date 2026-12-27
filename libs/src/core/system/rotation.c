/* SPDX-License-Identifier: Apache-2.0 */
#include "arts/system/rotation.h"

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#include "arts.h" /* ARTS_RANK_LIMIT */
#include "arts/utils/malloc.h"

static_assert(ARTS_RANK_LIMIT < UINT16_MAX, "16 bits hold any rank plus one");
static_assert((uint64_t)UINT_MAX * UINT_MAX <= UINT64_MAX - UINT_MAX,
              "a turn times a round's length, rounded up, fits 64 bits");

/* A turn whose window has begun: the end of the window, and whose it is. */
struct turn_s {
  uint32_t end;
  uint32_t rank;
};

static bool turn_before(struct turn_s a, struct turn_s b) {
  return a.end != b.end ? a.end < b.end : a.rank < b.rank;
}

/* A heap of turns, the first of them at its top. */
static void turn_push(struct turn_s *heap, unsigned int *n, struct turn_s t) {
  unsigned int i = (*n)++;
  while (i > 0u && turn_before(t, heap[(i - 1u) / 2u])) {
    heap[i] = heap[(i - 1u) / 2u];
    i = (i - 1u) / 2u;
  }
  heap[i] = t;
}

static struct turn_s turn_pop(struct turn_s *heap, unsigned int *n) {
  const struct turn_s top = heap[0];
  const struct turn_s last = heap[--*n];
  unsigned int i = 0;
  for (;;) {
    unsigned int child = (2u * i) + 1u;
    if (child >= *n) {
      break;
    }
    if (child + 1u < *n && turn_before(heap[child + 1u], heap[child])) {
      child++;
    }
    if (!turn_before(heap[child], last)) {
      break;
    }
    heap[i] = heap[child];
    i = child;
  }
  heap[i] = last;
  return top;
}

static unsigned int common_divisor(unsigned int a, unsigned int b) {
  while (b != 0u) {
    const unsigned int rest = a % b;
    a = b;
    b = rest;
  }
  return a;
}

unsigned int arts_rotation_round(const unsigned int *first_worker,
                                 unsigned int ranks, uint16_t **round) {
  unsigned int divisor = 0;
  for (unsigned int r = 0; r < ranks; r++) {
    assert(first_worker[r + 1u] > first_worker[r] && "a rank has a worker");
    divisor = common_divisor(first_worker[r + 1u] - first_worker[r], divisor);
  }
  const unsigned int length = first_worker[ranks] / divisor;
  uint16_t *order = (uint16_t *)arts_malloc((size_t)length * sizeof(*order));

  /* Of each rank only the next turn is held, on the heap once its window has
   * begun and before that in the list of the position where it begins:
   * begins[p] and then following[r] name the next rank of the list plus one, 0
   * ending it. */
  struct turn_s *heap =
      (struct turn_s *)arts_malloc((size_t)ranks * sizeof(*heap));
  uint32_t *turn = (uint32_t *)arts_calloc(ranks, sizeof(*turn));
  uint16_t *begins = (uint16_t *)arts_calloc(length, sizeof(*begins));
  uint16_t *following = (uint16_t *)arts_malloc(ranks * sizeof(*following));
  for (unsigned int r = 0; r < ranks; r++) {
    following[r] = begins[0];
    begins[0] = (uint16_t)(r + 1u);
  }
  unsigned int n = 0;
  for (unsigned int p = 0; p < length; p++) {
    for (unsigned int r1 = begins[p]; r1 != 0u; r1 = following[r1 - 1u]) {
      const unsigned int r = r1 - 1u;
      const uint64_t w = (first_worker[r + 1u] - first_worker[r]) / divisor;
      const uint64_t end = ((turn[r] + (uint64_t)1u) * length + w - 1u) / w;
      turn_push(heap, &n, (struct turn_s){.end = (uint32_t)end, .rank = r});
    }
    assert(n > 0u && "some window has begun and not been met");
    const struct turn_s t = turn_pop(heap, &n);
    assert(t.end > p && "a turn is within its window");
    order[p] = (uint16_t)t.rank;

    const uint64_t w =
        (first_worker[t.rank + 1u] - first_worker[t.rank]) / divisor;
    if (++turn[t.rank] < w) {
      const uint64_t begin = (uint64_t)turn[t.rank] * length / w;
      /* A window may begin at the position the turn before it took; it is met
       * from the next one on. */
      const unsigned int at = begin > p ? (unsigned int)begin : p + 1u;
      following[t.rank] = begins[at];
      begins[at] = (uint16_t)(t.rank + 1u);
    }
  }
  arts_free(following);
  arts_free(begins);
  arts_free(turn);
  arts_free(heap);
  *round = order;
  return length;
}
