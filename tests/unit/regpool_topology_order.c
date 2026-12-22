/* A full node's demand on a declared machine, from the topology read to the
 * pool: the machine is declared to hwloc (HWLOC_SYNTHETIC), the runtime's
 * topology code reads it (arts_get_thread_mask), its bound, nodes and keys are
 * handed to the pool (arts_regpool_set_topology) with a node set of the
 * test's own, and the pool runs on the same machine declared to it
 * (regpool_numa_sim.h), so the node numbers the two sides use must be one
 * numbering.
 *
 *   two packages    two packages of two nodes, the asking thread on node 2
 *                   and the rank's set every node: node 3, its package's
 *                   other node, takes the demand although nodes 0 and 1 have
 *                   more free memory;
 *   sparse numbers  the same machine numbered 0, 1, 4 and 5, the asking
 *                   thread on node 4: node 5 takes it, and the numbers 2 and
 *                   3, which name no node and report no size, are not listed.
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
#include "arts/system/config.h"
#include "arts/system/topology.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define BLOCK MIB
#define BLOCKS 40 /* past a 32 MiB arena, so the cascade must go on */
#define ROOMY ((size_t)64 << 30)
#define NO_ROOM ARTS_REGPOOL_NODE_HEADROOM

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_topology_order: " __VA_ARGS__);                     \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

static struct arts_numa_facts_s facts;

/* `desc` has two packages of two nodes; `node` numbers them in package order
 * and `bound` is one past the highest.  The asking thread sits on node[2]. */
static void demand_of_full_node(const char *leg, const char *desc,
                                const int node[4], unsigned bound) {
  if (setenv("HWLOC_SYNTHETIC", desc, 1) != 0)
    abort();
  struct arts_config_s config;
  memset(&config, 0, sizeof config);
  config.thread_count = 1;
  config.worker_thread_count = 1;
  struct thread_mask_s thread[1];
  arts_get_thread_mask(&config, thread, &facts);
  CHECK(facts.node_count == bound && facts.distance_known,
        "%s: node_count %u, nearness known %d; expected %u", leg,
        facts.node_count, facts.distance_known, bound);

  regpool_sim_declare((int)bound, REGPOOL_SIM_UNKNOWN);
  for (unsigned i = 0; i < 4; i++) {
    regpool_sim_set_node_mode(node[i], REGPOOL_SIM_FREE);
    regpool_sim_set_node_free(node[i], ROOMY);
  }
  regpool_sim_set_thread_node(node[2]);
  /* The rank's threads are on every node of the machine. */
  uint64_t set = 0;
  for (unsigned i = 0; i < 4; i++)
    set |= (uint64_t)1 << node[i];
  arts_regpool_set_topology(facts.node_count, facts.nodes, set,
                            facts.distance_known ? facts.distance : NULL);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, 0)) {
    printf("FAIL regpool_topology_order: %s: init failed\n", leg);
    exit(1);
  }
  regpool_sim_set_node_free(node[0], (size_t)8 << 40);
  regpool_sim_set_node_free(node[1], (size_t)4 << 40);
  regpool_sim_set_node_free(node[2], NO_ROOM);

  int order[REGPOOL_SIM_MAX_NODES];
  unsigned n = arts_regpool_node_order(node[2], order, REGPOOL_SIM_MAX_NODES);
  CHECK(n == 4 && order[0] == node[2] && order[1] == node[3] &&
            order[2] == node[0] && order[3] == node[1],
        "%s: from node %d the order starts %d %d %d %d; expected %d %d %d %d",
        leg, node[2], order[0], order[1], order[2], order[3], node[2], node[3],
        node[0], node[1]);

  int where[BLOCKS];
  for (unsigned i = 0; i < BLOCKS; i++) {
    void *p = arts_regpool_alloc_aligned(BLOCK, 64);
    const arts_regpool_mr_t *m = arts_regpool_lookup(p);
    CHECK(m != NULL, "%s: block %u escaped every registered slab", leg, i);
    where[i] = (m == NULL) ? -2 : m->numa_node;
    if (m != NULL)
      memset(p, 0x5A, BLOCK);
  }
  unsigned own = 0;
  while (own < BLOCKS && where[own] == node[2])
    own++;
  unsigned rest = own;
  while (rest < BLOCKS && where[rest] == node[3])
    rest++;
  CHECK(own < BLOCKS && rest == BLOCKS,
        "%s: %u blocks on node %d, then block %u on node %d; expected the "
        "rest on node %d",
        leg, own, node[2], rest, rest < BLOCKS ? where[rest] : -1, node[3]);
  CHECK(regpool_sim_all_policies_ok(), "%s: a placement policy was wrong", leg);
  CHECK(regpool_sim_consulted(), "%s: the declared machine was not consulted",
        leg);
  arts_regpool_cleanup();
}

int main(void) {
  unsetenv("HWLOC_COMPONENTS");
  unsetenv("HWLOC_FSROOT");
  unsetenv("HWLOC_CPUID_PATH");
  unsetenv("HWLOC_XMLFILE");
  static const int dense[4] = {0, 1, 2, 3};
  demand_of_full_node("two packages", "pack:2 numa:2 core:2 pu:1", dense, 4);
  static const int sparse[4] = {0, 1, 4, 5};
  demand_of_full_node("sparse numbers",
                      "pack:2 [numa(indexes=0,1,4,5)] [numa] core:2 pu:1",
                      sparse, 6);
  if (g_failed)
    return 1;
  printf("PASS regpool_topology_order\n");
  return 0;
}
