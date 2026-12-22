/* Among the nodes on one side of the rank's node set, a full node's demand
 * goes to its own package's nodes before any other package's, where the
 * machine's latency table ties them.
 *
 * The declared machine (regpool_numa_sim.h) has two packages of two nodes,
 * {0, 1} and {2, 3}, and a latency table that holds one value for every pair
 * of distinct nodes.  The keys the pool is given are the ones the runtime
 * composes for such a machine (arts_numa_nearness).  The asking thread sits
 * on node 2, whose package partner, node 3, is neither the lowest-numbered
 * other node nor the one with the most free memory, so nothing but the
 * containment can put it first.  Asserted:
 *
 *   order      the candidate order from every node: the node, its package's
 *              other node, then the other package's nodes, the one with more
 *              free memory first; and with no containment given, free memory
 *              alone, as for any table that ties every pair.  With the rank's
 *              set {0, 1, 2}, which leaves node 2's partner out, nodes 0 and 1
 *              come before it: a node none of the rank's threads run on is
 *              the last resort;
 *   peer       node 2 full: its demand past its arena is served by a slab
 *              placed on node 3, none on node 0 or 1;
 *   far        node 3 full as well: the slab is placed in the other package,
 *              on the node the table calls nearer, though the other has more
 *              free memory; with the table tying them, on the one with more;
 *   arena      nodes 0 and 3 hold arenas, every node is full: node 2's demand
 *              is served from node 3's arena;
 *   direct     an oversize mapping node 2 cannot take is placed on node 3.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts/memory/regpool.h"
#include "arts/system/placement.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define BLOCK MIB
#define BLOCKS 40 /* past a 32 MiB arena, so the cascade must go on */
#define ROOMY ((size_t)64 << 30)
#define MACHINE ((size_t)1 << 40)
/* Usable room for a 32 MiB slab but not a 64 MiB one. */
#define BETWEEN (ARTS_REGPOOL_NODE_HEADROOM + 48 * MIB)
#define NO_ROOM ARTS_REGPOOL_NODE_HEADROOM
#define NODES 4

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_package_order: " __VA_ARGS__);                      \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

static uint32_t g_keys[NODES * NODES];

/* The keys of the declared machine; `far_near` < `far_far` makes the table
 * call node 0 nearer to node 2 than node 1 is, equal values tie every pair of
 * distinct nodes; `contained` false gives the pool the table alone. */
static void make_keys(uint32_t far_near, uint32_t far_far, bool contained) {
  uint8_t apart[NODES * NODES];
  uint32_t latency[NODES * NODES];
  for (unsigned i = 0; i < NODES; i++) {
    for (unsigned j = 0; j < NODES; j++) {
      apart[i * NODES + j] = (i == j) ? 0 : (i / 2 == j / 2 ? 1 : 2);
      latency[i * NODES + j] =
          (i == j) ? 10u : (i / 2 == j / 2 ? 20u : far_far);
    }
  }
  latency[2 * NODES + 0] = far_near;
  arts_numa_nearness(NODES, (1u << NODES) - 1u, contained ? apart : NULL,
                     latency, g_keys);
}

static unsigned node_grows(int node, const char *leg) {
  char *buf = NULL;
  size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  if (f == NULL)
    abort();
  arts_regpool_report(f);
  fclose(f);
  char key[32];
  snprintf(key, sizeof key, "[REGPOOL] node %d:", node);
  const char *line = strstr(buf, key);
  unsigned grows = 0;
  if (line == NULL ||
      sscanf(line,
             "[REGPOOL] node %*u: state=%*s arenas=%*u mapped=%*u grows=%u",
             &grows) != 1) {
    printf("FAIL regpool_package_order: %s: unparsable report:\n%s", leg, buf);
    exit(1);
  }
  free(buf);
  return grows;
}

/* The declared machine, every node roomy, the pool initialized by a thread on
 * `init_node` with `set` as the caller's node set. */
static void start(uint64_t set, int init_node, const char *leg) {
  regpool_sim_declare(NODES, REGPOOL_SIM_FREE);
  regpool_sim_set_machine_available(MACHINE);
  for (int n = 0; n < NODES; n++)
    regpool_sim_set_node_free(n, ROOMY);
  regpool_sim_set_thread_node(init_node);
  arts_regpool_set_topology(NODES, 0, set, g_keys);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, NODES)) {
    printf("FAIL regpool_package_order: %s: init failed\n", leg);
    exit(1);
  }
}

static void finish(const char *leg) {
  CHECK(regpool_sim_all_policies_ok(),
        "%s: a placement policy was set after population or with bad "
        "arguments",
        leg);
  CHECK(regpool_sim_consulted(), "%s: the declared machine was not consulted",
        leg);
  arts_regpool_cleanup();
}

static void alloc_blocks(unsigned n, int *where, const char *leg) {
  for (unsigned i = 0; i < n; i++) {
    void *p = arts_regpool_alloc_aligned(BLOCK, 64);
    const arts_regpool_mr_t *m = arts_regpool_lookup(p);
    CHECK(m != NULL, "%s: block %u escaped every registered slab", leg, i);
    where[i] = (m == NULL) ? -2 : m->numa_node;
    if (m != NULL)
      memset(p, 0x5A, BLOCK);
  }
}

/* The blocks past node 2's own arena all lie on `expect`. */
static void check_spill(const int *where, int expect, const char *leg) {
  unsigned own = 0;
  while (own < BLOCKS && where[own] == 2)
    own++;
  unsigned rest = own;
  while (rest < BLOCKS && where[rest] == expect)
    rest++;
  CHECK(own > 0 && own < BLOCKS && rest == BLOCKS,
        "%s: %u blocks on node 2, then block %u on node %d; expected node 2's "
        "arena, then a slab placed on node %d",
        leg, own, rest, rest < BLOCKS ? where[rest] : -1, expect);
}

static void leg_order(void) {
  const char *leg = "order";
  static const uint64_t sets[] = {0xFu, 0x4u};
  for (unsigned s = 0; s < 2; s++) {
    make_keys(20, 20, true);
    start(sets[s], 2, leg);
    regpool_sim_set_node_free(0, (size_t)8 << 30);
    regpool_sim_set_node_free(1, (size_t)4 << 30);
    regpool_sim_set_node_free(3, (size_t)4 << 30);
    int order[NODES];
    unsigned n = arts_regpool_node_order(2, order, NODES);
    CHECK(n == NODES && order[0] == 2 && order[1] == 3 && order[2] == 0 &&
              order[3] == 1,
          "%s: set 0x%llx: from node 2 the order is %d %d %d %d; expected 2, "
          "its package's node 3, then nodes 0 and 1 by free memory",
          leg, (unsigned long long)sets[s], order[0], order[1], order[2],
          order[3]);
    if (sets[s] == 0xFu) {
      for (int from = 0; from < NODES; from++) {
        n = arts_regpool_node_order(from, order, NODES);
        CHECK(n == NODES && order[0] == from && order[1] == (from ^ 1),
              "%s: from node %d the second candidate is node %d, not its "
              "package's other node",
              leg, from, order[1]);
      }
    }
    finish(leg);
  }

  make_keys(20, 20, true);
  start(0x7u, 2, leg);
  regpool_sim_set_node_free(0, (size_t)8 << 30);
  regpool_sim_set_node_free(1, (size_t)4 << 30);
  regpool_sim_set_node_free(3, (size_t)16 << 30);
  {
    int set_order[NODES];
    unsigned got = arts_regpool_node_order(2, set_order, NODES);
    CHECK(got == NODES && set_order[0] == 2 && set_order[1] == 0 &&
              set_order[2] == 1 && set_order[3] == 3,
          "%s: set 0x7: from node 2 the order is %d %d %d %d; expected 2, "
          "the set's nodes 0 and 1, then node 3 outside it",
          leg, set_order[0], set_order[1], set_order[2], set_order[3]);
  }
  finish(leg);

  /* No containment given: the table ties every pair, so free memory orders
   * them and node 0, with the most, comes first. */
  make_keys(20, 20, false);
  start(0xFu, 2, leg);
  regpool_sim_set_node_free(0, (size_t)8 << 30);
  regpool_sim_set_node_free(1, (size_t)4 << 30);
  regpool_sim_set_node_free(3, (size_t)4 << 30);
  int order[NODES];
  unsigned n = arts_regpool_node_order(2, order, NODES);
  CHECK(n == NODES && order[0] == 2 && order[1] == 0,
        "%s: with no containment the order from node 2 starts %d %d; expected "
        "2, then node 0 by free memory",
        leg, order[0], order[1]);
  finish(leg);
}

static void leg_peer(void) {
  const char *leg = "peer";
  make_keys(20, 20, true);
  start(0x4u, 2, leg);
  regpool_sim_set_node_free(2, NO_ROOM);
  regpool_sim_set_node_free(3, BETWEEN);
  int where[BLOCKS];
  alloc_blocks(BLOCKS, where, leg);
  check_spill(where, 3, leg);
  CHECK(node_grows(3, leg) == 1 && node_grows(0, leg) == 0 &&
            node_grows(1, leg) == 0,
        "%s: grows on nodes 0/1/3 are %u/%u/%u; expected one slab placed on "
        "node 3 alone",
        leg, node_grows(0, leg), node_grows(1, leg), node_grows(3, leg));
  finish(leg);
}

static void leg_far(void) {
  /* The table calls node 0 nearer to node 2 than node 1 is; node 1 has more
   * free memory. */
  const char *leg = "far-by-table";
  make_keys(20, 30, true);
  start(0x4u, 2, leg);
  regpool_sim_set_node_free(2, NO_ROOM);
  regpool_sim_set_node_free(3, NO_ROOM);
  regpool_sim_set_node_free(0, BETWEEN);
  int where[BLOCKS];
  alloc_blocks(BLOCKS, where, leg);
  check_spill(where, 0, leg);
  CHECK(node_grows(3, leg) == 0 && node_grows(1, leg) == 0,
        "%s: node 3 grew %u and node 1 grew %u; expected neither", leg,
        node_grows(3, leg), node_grows(1, leg));
  finish(leg);

  /* The table ties them: the one with more free memory takes the slab. */
  leg = "far-by-room";
  make_keys(20, 20, true);
  start(0x4u, 2, leg);
  regpool_sim_set_node_free(2, NO_ROOM);
  regpool_sim_set_node_free(3, NO_ROOM);
  regpool_sim_set_node_free(0, BETWEEN);
  alloc_blocks(BLOCKS, where, leg);
  check_spill(where, 1, leg);
  finish(leg);
}

static void leg_arena(void) {
  const char *leg = "arena";
  make_keys(20, 20, true);
  start(0xFu, 0, leg);
  regpool_sim_set_thread_node(3);
  int one;
  alloc_blocks(1, &one, leg);
  CHECK(one == 3, "%s: node 3's first block lies on node %d", leg, one);
  for (int n = 0; n < NODES; n++)
    regpool_sim_set_node_free(n, NO_ROOM);
  regpool_sim_set_thread_node(2);
  int where[4];
  alloc_blocks(4, where, leg);
  for (unsigned i = 0; i < 4; i++)
    CHECK(where[i] == 3,
          "%s: block %u of node 2's demand served from node %d; expected node "
          "3's arena",
          leg, i, where[i]);
  finish(leg);
}

static void leg_direct(void) {
  const char *leg = "direct";
  const size_t big = 24 * MIB; /* above half a slab: a mapping of its own */
  make_keys(20, 20, true);
  start(0x4u, 2, leg);
  regpool_sim_set_node_free(2, NO_ROOM);
  regpool_sim_set_node_free(3, ARTS_REGPOOL_NODE_HEADROOM + 64 * MIB);
  unsigned char *p = (unsigned char *)arts_regpool_alloc_aligned(big, 64);
  const arts_regpool_mr_t *m = arts_regpool_lookup(p);
  CHECK(m != NULL && m->numa_node == 3,
        "%s: the mapping is recorded on node %d; expected node 3", leg,
        m == NULL ? -2 : m->numa_node);
  const regpool_sim_mbind_t *b = regpool_sim_mbind_at(p);
  CHECK(b != NULL && b->mode == REGPOOL_SIM_MPOL_PREFERRED && b->mask == 0x8ul,
        "%s: the mapping's policy is mode %d mask 0x%lx; expected a preference "
        "for node 3",
        leg, b == NULL ? -1 : b->mode, b == NULL ? 0ul : b->mask);
  if (p != NULL) {
    p[0] = 0x5A;
    p[big - 1] = 0x5A;
    arts_regpool_free(p);
  }
  finish(leg);
}

int main(void) {
  leg_order();
  leg_peer();
  leg_far();
  leg_arena();
  leg_direct();
  if (g_failed)
    return 1;
  printf("PASS regpool_package_order\n");
  return 0;
}
