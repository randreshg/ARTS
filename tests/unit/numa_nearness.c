/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_numa_nearness: the key that orders the nodes of a machine by how near
 * they are, from its containment and its latency table.
 *
 * Asserted on declared machines (no hwloc, no host fact); wherever a table is
 * given, no pair of nodes is ever ordered against it, and the pairs it ties
 * are ordered by the containment:
 *  - a table that holds one value for every pair of distinct nodes, with two
 *    packages of two nodes: from every node its package's other node is nearer
 *    than both nodes of the other package, which stay tied;
 *  - a table that separates the packages;
 *  - two packages of two groups, a fast and a second node in each group, the
 *    table calling another group's fast node nearer than the own group's
 *    second one: the table's order;
 *  - a node with no CPU attached to a package, which the table calls farther
 *    than the other package's: the other package's comes first; hung on the
 *    machine itself it is ordered by the table as well, and among equals it is
 *    the farthest by containment;
 *  - one package of four nodes;
 *  - no table: the containment's order; no containment: the table's; neither:
 *    every pair of distinct nodes tied; one node;
 *  - numbers below the count that name no node: farther than every node, with
 *    a table, a containment, both or neither;
 *  - the diagonal is the smallest key of its row, and writing the keys over
 *    the table gives the same keys;
 *  - the widest machine (ARTS_MAX_NUMA_NODES nodes, many distinct latencies).
 */

#include "arts/system/placement.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *arts_malloc(size_t size) { return malloc(size); }
void arts_free(void *ptr) { free(ptr); }

static int fails;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL numa_nearness: " __VA_ARGS__);                              \
      printf("\n");                                                            \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

#define N4 4u
#define ALL(n) (UINT64_MAX >> (64u - (n)))

/* Levels apart on a machine whose node i sits in package pkg[i]; a negative
 * package is a node hung on the machine itself. */
static void apart_of(unsigned n, const int *pkg, uint8_t *apart) {
  for (unsigned i = 0; i < n; i++) {
    for (unsigned j = 0; j < n; j++) {
      uint8_t v = 0;
      if (i != j) {
        v = (pkg[i] >= 0 && pkg[i] == pkg[j]) ? 1 : 2;
      }
      apart[i * n + j] = v;
    }
  }
}

static int sign(uint32_t a, uint32_t b) { return (a > b) - (a < b); }

/* Every row of `key` orders a pair as `lat` does, and a pair `lat` ties as
 * the containment levels do (`apart` NULL = no containment). */
static void table_first(unsigned n, const uint32_t *key, const uint32_t *lat,
                        const uint8_t *apart, const char *what) {
  for (unsigned f = 0; f < n; f++) {
    for (unsigned a = 0; a < n; a++) {
      for (unsigned b = 0; b < n; b++) {
        int want = sign(lat[f * n + a], lat[f * n + b]);
        if (want == 0) {
          want = (apart != NULL) ? sign(apart[f * n + a], apart[f * n + b])
                                 : sign(a != f, b != f);
        }
        CHECK(sign(key[f * n + a], key[f * n + b]) == want,
              "%s: from %u, nodes %u and %u compare %d by key, expected %d",
              what, f, a, b, sign(key[f * n + a], key[f * n + b]), want);
      }
    }
  }
}

static void diagonal_least(unsigned n, const uint32_t *key, const char *what) {
  for (unsigned f = 0; f < n; f++) {
    for (unsigned t = 0; t < n; t++) {
      CHECK(key[f * n + f] <= key[f * n + t],
            "%s: from %u, node %u has a smaller key than the node itself", what,
            f, t);
    }
  }
}

int main(void) {
  static const int two_by_two[N4] = {0, 0, 1, 1};
  uint8_t apart[N4 * N4];
  uint32_t flat[N4 * N4], split[N4 * N4], key[N4 * N4];
  apart_of(N4, two_by_two, apart);
  for (unsigned i = 0; i < N4; i++) {
    for (unsigned j = 0; j < N4; j++) {
      flat[i * N4 + j] = (i == j) ? 10u : 20u;
      split[i * N4 + j] = (i == j) ? 10u : (i / 2 == j / 2 ? 11u : 20u);
    }
  }

  /* One value for every pair of distinct nodes. */
  arts_numa_nearness(N4, ALL(N4), apart, flat, key);
  diagonal_least(N4, key, "flat table");
  table_first(N4, key, flat, apart, "flat table");
  for (unsigned f = 0; f < N4; f++) {
    unsigned partner = f ^ 1u;
    unsigned other = (f + 2u) % N4;
    CHECK(key[f * N4 + partner] < key[f * N4 + other] &&
              key[f * N4 + partner] < key[f * N4 + (other ^ 1u)],
          "flat table: from %u, its package's node %u is not nearer than "
          "the other package's",
          f, partner);
    CHECK(key[f * N4 + other] == key[f * N4 + (other ^ 1u)],
          "flat table: from %u, the other package's two nodes are not tied", f);
  }

  /* A table that says what the containment says. */
  arts_numa_nearness(N4, ALL(N4), apart, split, key);
  diagonal_least(N4, key, "split table");
  table_first(N4, key, split, apart, "split table");

  /* A table that says the opposite for one pair. */
  {
    uint32_t wrong[N4 * N4];
    memcpy(wrong, flat, sizeof wrong);
    wrong[2 * N4 + 0] = 12u; /* from node 2, node 0 nearer than node 3 */
    arts_numa_nearness(N4, ALL(N4), apart, wrong, key);
    table_first(N4, key, wrong, apart, "contradicting table");
    CHECK(key[2 * N4 + 0] < key[2 * N4 + 3],
          "contradicting table: from 2, node 3 ranks before node 0, which "
          "the table calls nearer");
  }

  /* Two packages of two groups; in each group a fast node (even) and a second
   * one (odd).  From a fast node the table orders: the other group's fast
   * node of its package before its own group's second node. */
  {
    enum { N8 = 8 };
    uint8_t ap[N8 * N8];
    uint32_t lat[N8 * N8], k[N8 * N8];
    for (unsigned i = 0; i < N8; i++) {
      for (unsigned j = 0; j < N8; j++) {
        bool group = i / 2 == j / 2, pack = i / 4 == j / 4, fast = !(j & 1u);
        ap[i * N8 + j] = (i == j) ? 0 : (group ? 1 : (pack ? 2 : 3));
        uint32_t v = pack ? (fast ? (group ? 10u : 12u) : (group ? 13u : 14u))
                          : (fast ? 21u : 23u);
        lat[i * N8 + j] = (i == j) ? 10u : v;
      }
    }
    arts_numa_nearness(N8, ALL(N8), ap, lat, k);
    diagonal_least(N8, k, "two kinds of memory");
    table_first(N8, k, lat, ap, "two kinds of memory");
    CHECK(k[0 * N8 + 2] < k[0 * N8 + 1],
          "two kinds of memory: from 0, its group's second node ranks before "
          "the other group's fast one");
  }

  /* A node with no CPU attached to each package (1 and 3), farther by the
   * table than the other package's fast node. */
  {
    uint32_t lat[N4 * N4] = {10, 30, 20, 40, 30, 10, 40, 20,
                             20, 40, 10, 30, 40, 20, 30, 10};
    arts_numa_nearness(N4, ALL(N4), apart, lat, key);
    diagonal_least(N4, key, "attached memory");
    table_first(N4, key, lat, apart, "attached memory");
    CHECK(key[0 * N4 + 2] < key[0 * N4 + 1],
          "attached memory: from 0, the package's node with no CPU ranks "
          "before the other package's node");
  }

  /* One package of four nodes on a ring. */
  {
    static const int one[N4] = {0, 0, 0, 0};
    uint32_t ring[N4 * N4];
    for (unsigned i = 0; i < N4; i++) {
      for (unsigned j = 0; j < N4; j++) {
        unsigned d = (i > j) ? i - j : j - i;
        ring[i * N4 + j] = (d == 0) ? 10u : (d == 2 ? 22u : 16u);
      }
    }
    apart_of(N4, one, apart);
    arts_numa_nearness(N4, ALL(N4), apart, ring, key);
    diagonal_least(N4, key, "one package");
    table_first(N4, key, ring, apart, "one package");
    apart_of(N4, two_by_two, apart);
  }

  /* A fifth node with no CPU, hung on the machine. */
  {
    enum { N5 = 5 };
    static const int pkg[N5] = {0, 0, 1, 1, -1};
    uint8_t ap[N5 * N5];
    uint32_t lat[N5 * N5], k[N5 * N5];
    apart_of(N5, pkg, ap);
    for (unsigned i = 0; i < N5; i++) {
      for (unsigned j = 0; j < N5; j++) {
        lat[i * N5 + j] = (i == j) ? 10u : ((i == 4 || j == 4) ? 30u : 20u);
      }
    }
    arts_numa_nearness(N5, ALL(N5), ap, lat, k);
    diagonal_least(N5, k, "memory-only node");
    table_first(N5, k, lat, ap, "memory-only node");
    /* With no table it is as far as the other package's nodes. */
    arts_numa_nearness(N5, ALL(N5), ap, NULL, k);
    CHECK(k[0 * N5 + 1] < k[0 * N5 + 2] && k[0 * N5 + 2] == k[0 * N5 + 4],
          "memory-only node: with no table it is not tied with the other "
          "package's nodes");
  }

  /* One source, and none. */
  arts_numa_nearness(N4, ALL(N4), NULL, split, key);
  diagonal_least(N4, key, "no containment");
  table_first(N4, key, split, NULL, "no containment");
  arts_numa_nearness(N4, ALL(N4), apart, NULL, key);
  diagonal_least(N4, key, "no table");
  CHECK(key[2 * N4 + 3] < key[2 * N4 + 0] && key[2 * N4 + 0] == key[2 * N4 + 1],
        "no table: from 2 the containment's order is lost");
  arts_numa_nearness(N4, ALL(N4), NULL, NULL, key);
  diagonal_least(N4, key, "no source");
  CHECK(key[1 * N4 + 0] == key[1 * N4 + 2] &&
            key[1 * N4 + 2] == key[1 * N4 + 3],
        "no source: distinct nodes are not tied");
  {
    uint32_t one = 0;
    arts_numa_nearness(1, ALL(1), NULL, split, &one);
    CHECK(one == 0, "one node: its key to itself is %u", one);
  }

  /* Numbers 0 and 2 name no node.  Their latency cells hold the smallest
   * value, which must count for nothing. */
  {
    const uint64_t present = 0xAu;
    uint32_t lat[N4 * N4] = {0};
    lat[1 * N4 + 1] = lat[3 * N4 + 3] = 10u;
    lat[1 * N4 + 3] = lat[3 * N4 + 1] = 20u;
    static const struct {
      bool contained, tabled;
    } source[] = {{true, true}, {true, false}, {false, true}, {false, false}};
    for (unsigned s = 0; s < 4; s++) {
      arts_numa_nearness(N4, present, source[s].contained ? apart : NULL,
                         source[s].tabled ? lat : NULL, key);
      for (unsigned f = 1; f < N4; f += 2) {
        unsigned peer = 4u - f;
        CHECK(key[f * N4 + f] < key[f * N4 + peer] &&
                  key[f * N4 + peer] < key[f * N4 + 0] &&
                  key[f * N4 + peer] < key[f * N4 + 2],
              "holes, source %u: from %u, a number with no node is not farther "
              "than every node",
              s, f);
      }
    }
  }

  /* The keys written over the table. */
  {
    uint32_t in_place[N4 * N4];
    memcpy(in_place, split, sizeof in_place);
    arts_numa_nearness(N4, ALL(N4), apart, split, key);
    arts_numa_nearness(N4, ALL(N4), apart, in_place, in_place);
    CHECK(memcmp(in_place, key, sizeof key) == 0,
          "in place: the keys differ from those written elsewhere");
  }

  /* The widest machine, many distinct latencies, every level a byte holds. */
  {
    enum { W = ARTS_MAX_NUMA_NODES };
    static uint32_t lat[W * W], k[W * W];
    static uint8_t ap[W * W];
    for (unsigned i = 0; i < W; i++) {
      for (unsigned j = 0; j < W; j++) {
        lat[i * W + j] = (i == j) ? 0u : 1000u + 7919u * ((i * W + j) % 1021u);
        ap[i * W + j] = (i == j) ? 0u : (uint8_t)(255u - (j % 3u));
      }
    }
    arts_numa_nearness(W, ALL(W), ap, lat, k);
    diagonal_least(W, k, "widest machine");
    table_first(W, k, lat, ap, "widest machine");
  }

  if (fails != 0) {
    return 1;
  }
  printf("PASS numa_nearness\n");
  return 0;
}
