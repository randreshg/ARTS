/* SPDX-License-Identifier: Apache-2.0
 *
 * The node facts arts_get_thread_mask reports for a DECLARED hwloc topology
 * (libs/src/core/system/topology.c, included here; the machine is declared
 * through HWLOC_SYNTHETIC as in topology_thread_mask.c, or, to carry a latency
 * table or a memory set that excludes nodes, written as an XML topology and
 * loaded from there, so every case runs and asserts the same on any host).
 * With no latency table:
 *
 *  - two packages of two NUMA nodes: from every node its package's other node
 *    is nearer than the other package's two, which are tied;
 *  - two packages of two groups of two NUMA nodes, and two groups of two nodes
 *    with no package object: from every node the order is its group's node,
 *    then what shares a package, then the rest;
 *  - one package of four NUMA nodes, and a machine of one node: nothing tells
 *    two nodes apart, the nearness is unknown;
 *  - a NUMA node hung on the machine itself beside two packages of two nodes:
 *    from a package's node its package's other node is the nearest, and the
 *    machine's node is as far as the other package's two.
 *
 * With a latency table no pair is ordered against it, and the pairs it ties
 * follow the containment: a table of one value for every pair on two packages
 * and on one package; two packages of two groups with a fast and a second node
 * in each group; a node attached to a package that the table calls farther
 * than the other package's; a table that does not cover every node.
 *
 * Node numbers: a memory set that excludes a node, and a sparse numbering,
 * leave the numbers below the count that name no node farther than every node,
 * out of the nodes and out of the rank's set; a thread whose CPU the memory set
 * leaves with no node counts for no node.
 */

#include "arts/system/shutdown.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Standalone stubs for runtime symbols referenced by ARTS_ERROR/ARTS_INFO. */
unsigned int arts_global_rank_id = 0;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin);
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  fprintf(stderr, "arts_abort(%u)\n", (unsigned)rc);
  _exit(rc ? rc : 1);
}
void *arts_malloc(size_t size) { return malloc(size); }
void arts_free(void *ptr) { free(ptr); }

#include "../../libs/src/core/system/topology.c"

ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

static int fails;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL topology_numa_nearness: " __VA_ARGS__);                     \
      printf("\n");                                                            \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

static struct arts_numa_facts_s facts;

/* The facts of the machine `desc` declares, for a rank of one thread. */
static void facts_of(const char *desc) {
  unsetenv("HWLOC_COMPONENTS");
  unsetenv("HWLOC_FSROOT");
  unsetenv("HWLOC_CPUID_PATH");
  unsetenv("HWLOC_XMLFILE");
  if (setenv("HWLOC_SYNTHETIC", desc, 1) != 0) {
    fprintf(stderr, "FAIL topology_numa_nearness: setenv\n");
    exit(1);
  }
  struct arts_config_s c;
  memset(&c, 0, sizeof(c));
  c.thread_count = 1;
  c.worker_thread_count = 1;
  struct thread_mask_s flat[1];
  arts_get_thread_mask(&c, flat, &facts);
}

static int sign(uint32_t a, uint32_t b) { return (a > b) - (a < b); }

/* The facts of the machine `desc` declares, written as an XML topology and
 * loaded from there.  `desc` has `nodes` NUMA nodes; `table`, when given, is
 * the latency the operating system reports among the first `covered` of them,
 * in the order of `desc`; `keep`, when not 0, is the memory set by node number,
 * every other node being removed; the rank's one thread is on the CPU `cpu`. */
static void facts_xml(const char *desc, unsigned nodes, const uint64_t *table,
                      unsigned covered, uint64_t keep, unsigned cpu) {
  unsetenv("HWLOC_XMLFILE");
  hwloc_topology_t t;
  hwloc_obj_t objs[ARTS_MAX_NUMA_NODES];
  static uint64_t values[ARTS_MAX_NUMA_NODES * ARTS_MAX_NUMA_NODES];
  char path[] = "topology_numa_nearness.XXXXXX";
  int fd = mkstemp(path);
  bool ok = fd >= 0 && hwloc_topology_init(&t) == 0 &&
            hwloc_topology_set_synthetic(t, desc) == 0 &&
            hwloc_topology_load(t) == 0 &&
            (unsigned)hwloc_get_nbobjs_by_type(t, HWLOC_OBJ_NUMANODE) == nodes;
  if (ok) {
    if (table != NULL) {
      for (unsigned i = 0; i < covered; i++) {
        objs[i] = hwloc_get_obj_by_type(t, HWLOC_OBJ_NUMANODE, i);
      }
      memcpy(values, table, (size_t)covered * covered * sizeof(values[0]));
      hwloc_distances_add_handle_t h = hwloc_distances_add_create(
          t, "NUMALatency",
          HWLOC_DISTANCES_KIND_FROM_OS | HWLOC_DISTANCES_KIND_MEANS_LATENCY, 0);
      ok = h != NULL &&
           hwloc_distances_add_values(t, h, covered, objs, values, 0) == 0 &&
           hwloc_distances_add_commit(t, h, 0) == 0;
    }
    if (ok && keep != 0) {
      hwloc_bitmap_t set = hwloc_bitmap_alloc();
      hwloc_bitmap_from_ulong(set, (unsigned long)keep);
      ok = hwloc_topology_restrict(t, set, HWLOC_RESTRICT_FLAG_BYNODESET) == 0;
      hwloc_bitmap_free(set);
    }
    ok = ok && hwloc_topology_export_xml(t, path, 0) == 0;
    hwloc_topology_destroy(t);
  }
  if (fd >= 0) {
    close(fd);
  }
  if (!ok) {
    fprintf(stderr, "FAIL topology_numa_nearness: cannot declare %s\n", desc);
    if (fd >= 0) {
      unlink(path);
    }
    exit(1);
  }
  unsetenv("HWLOC_SYNTHETIC");
  unsetenv("HWLOC_COMPONENTS");
  setenv("HWLOC_XMLFILE", path, 1);
  struct arts_config_s c;
  memset(&c, 0, sizeof(c));
  c.thread_count = 1;
  c.worker_thread_count = 1;
  c.shared_pu_pool = true;
  c.pu_offset = cpu;
  struct thread_mask_s flat[1];
  arts_get_thread_mask(&c, flat, &facts);
  unsetenv("HWLOC_XMLFILE");
  unlink(path);
}

/* One latency for every pair of distinct nodes, 10 on the diagonal. */
static const uint64_t *flat_table(unsigned n) {
  static uint64_t v[ARTS_MAX_NUMA_NODES * ARTS_MAX_NUMA_NODES];
  for (unsigned i = 0; i < n * n; i++) {
    v[i] = (i / n == i % n) ? 10u : 20u;
  }
  return v;
}

static uint32_t key(unsigned from, unsigned to) {
  return facts.distance[(size_t)from * facts.node_count + to];
}

int main(int argc, char **argv) {
  if (argc > 1) { /* print what a description gives */
    facts_of(argv[1]);
    printf("nodes=%u known=%d\n", facts.node_count, facts.distance_known);
    for (unsigned f = 0; f < facts.node_count; f++) {
      for (unsigned t = 0; t < facts.node_count; t++) {
        printf(" %08x", key(f, t));
      }
      printf("\n");
    }
    return 0;
  }

  facts_of("pack:2 numa:2 core:4 pu:2");
  CHECK(facts.node_count == 4 && facts.distance_known,
        "two packages of two nodes: %u nodes, nearness known %d",
        facts.node_count, facts.distance_known);
  if (facts.node_count == 4 && facts.distance_known) {
    for (unsigned f = 0; f < 4; f++) {
      unsigned partner = f ^ 1u, other = (f + 2u) % 4u;
      CHECK(key(f, f) < key(f, partner) && key(f, partner) < key(f, other) &&
                key(f, other) == key(f, other ^ 1u),
            "two packages of two nodes: from %u the keys are %x (itself), %x "
            "(node %u of its package), %x and %x (the other package)",
            f, key(f, f), key(f, partner), partner, key(f, other),
            key(f, other ^ 1u));
    }
  }

  facts_of("pack:2 group:2 numa:2 core:2 pu:1");
  CHECK(facts.node_count == 8 && facts.distance_known,
        "two packages of two groups: %u nodes, nearness known %d",
        facts.node_count, facts.distance_known);
  if (facts.node_count == 8 && facts.distance_known) {
    for (unsigned f = 0; f < 8; f++) {
      for (unsigned t = 0; t < 8; t++) {
        unsigned level = (t == f)           ? 0
                         : (t / 2 == f / 2) ? 1
                         : (t / 4 == f / 4) ? 2
                                            : 3;
        for (unsigned u = 0; u < 8; u++) {
          unsigned lu = (u == f)           ? 0
                        : (u / 2 == f / 2) ? 1
                        : (u / 4 == f / 4) ? 2
                                           : 3;
          CHECK((level < lu) == (key(f, t) < key(f, u)) &&
                    (level == lu) == (key(f, t) == key(f, u)),
                "two packages of two groups: from %u, nodes %u (level %u, "
                "key %x) and %u (level %u, key %x) are out of order",
                f, t, level, key(f, t), u, lu, key(f, u));
        }
      }
    }
  }

  /* The same machine with a latency table of one value for every pair. */
  facts_xml("pack:2 numa:2 core:4 pu:2", 4, flat_table(4), 4, 0, 0);
  CHECK(facts.node_count == 4 && facts.distance_known,
        "flat latency table: %u nodes, nearness known %d", facts.node_count,
        facts.distance_known);
  if (facts.node_count == 4 && facts.distance_known) {
    for (unsigned f = 0; f < 4; f++) {
      unsigned partner = f ^ 1u, other = (f + 2u) % 4u;
      CHECK(key(f, f) < key(f, partner) && key(f, partner) < key(f, other) &&
                key(f, other) == key(f, other ^ 1u),
            "flat latency table: from %u the keys are %x (itself), %x (node "
            "%u of its package), %x and %x (the other package)",
            f, key(f, f), key(f, partner), partner, key(f, other),
            key(f, other ^ 1u));
    }
  }
  /* One package: the table is all that tells two nodes apart. */
  facts_xml("pack:1 numa:4 core:2 pu:1", 4, flat_table(4), 4, 0, 0);
  CHECK(facts.node_count == 4 && facts.distance_known &&
            key(0, 0) < key(0, 1) && key(0, 1) == key(0, 2) &&
            key(0, 1) == key(0, 3) && key(2, 0) == key(2, 3),
        "flat latency table, one package: %u nodes, known %d, keys %x %x %x %x",
        facts.node_count, facts.distance_known, key(0, 0), key(0, 1), key(0, 2),
        key(0, 3));

  /* Two packages of two groups, a fast and a second node in each group; the
   * table calls another group's fast node of the package nearer than the own
   * group's second one. */
  {
    uint64_t lat[64];
    for (unsigned i = 0; i < 8; i++) {
      for (unsigned j = 0; j < 8; j++) {
        bool group = i / 2 == j / 2, pack = i / 4 == j / 4, fast = !(j & 1u);
        uint64_t v = pack ? (fast ? (group ? 10u : 12u) : (group ? 13u : 14u))
                          : (fast ? 21u : 23u);
        lat[i * 8 + j] = (i == j) ? 10u : v;
      }
    }
    facts_xml("pack:2 group:2 [numa] [numa] core:2 pu:1", 8, lat, 8, 0, 0);
    CHECK(facts.node_count == 8 && facts.distance_known,
          "two kinds of memory: %u nodes, nearness known %d", facts.node_count,
          facts.distance_known);
    if (facts.node_count == 8 && facts.distance_known) {
      for (unsigned f = 0; f < 8; f++) {
        for (unsigned a = 0; a < 8; a++) {
          for (unsigned b = 0; b < 8; b++) {
            int by_table =
                sign((uint32_t)lat[f * 8 + a], (uint32_t)lat[f * 8 + b]);
            CHECK(by_table == 0 || sign(key(f, a), key(f, b)) == by_table,
                  "two kinds of memory: from %u, nodes %u and %u are ordered "
                  "against the table (keys %x %x)",
                  f, a, b, key(f, a), key(f, b));
          }
        }
      }
      CHECK(key(0, 2) < key(0, 1) && key(0, 0) < key(0, 2),
            "two kinds of memory: from 0 the keys of nodes 0, 2 and 1 are %x "
            "%x %x",
            key(0, 0), key(0, 2), key(0, 1));
    }
  }

  /* A second node attached to each package, farther by the table than the
   * other package's first. */
  {
    static const uint64_t lat[16] = {10, 30, 20, 40, 30, 10, 40, 20,
                                     20, 40, 10, 30, 40, 20, 30, 10};
    facts_xml("pack:2 [numa] [numa] core:2 pu:1", 4, lat, 4, 0, 0);
    CHECK(facts.node_count == 4 && facts.distance_known &&
              key(0, 0) < key(0, 2) && key(0, 2) < key(0, 1) &&
              key(0, 1) < key(0, 3),
          "attached memory: %u nodes, from 0 the keys are %x %x %x %x",
          facts.node_count, key(0, 0), key(0, 1), key(0, 2), key(0, 3));
  }

  /* A table that covers nodes 0 to 2 alone: what it does not cover is farther
   * than what it does, node 2's own partner included. */
  facts_xml("pack:2 [numa] [numa] core:2 pu:1", 4, flat_table(3), 3, 0, 0);
  CHECK(facts.node_count == 4 && facts.distance_known &&
            key(2, 2) < key(2, 0) && key(2, 0) == key(2, 1) &&
            key(2, 1) < key(2, 3),
        "partial table: %u nodes, from 2 the keys are %x %x %x %x",
        facts.node_count, key(2, 0), key(2, 1), key(2, 2), key(2, 3));

  /* A memory set that excludes node 0 of two packages of two nodes: the
   * numbers 1..3 remain, and 0 is farther than all of them. */
  facts_xml("pack:2 [numa] [numa] core:2 pu:1", 4, flat_table(4), 4, 0xEu, 0);
  CHECK(facts.node_count == 4 && facts.distance_known &&
            facts.nodes == 0xEull && facts.rank_nodes != 0 &&
            (facts.rank_nodes & ~0xEull) == 0,
        "node 0 excluded: %u nodes, known %d, nodes 0x%llx, rank set 0x%llx",
        facts.node_count, facts.distance_known, (unsigned long long)facts.nodes,
        (unsigned long long)facts.rank_nodes);
  if (facts.node_count == 4 && facts.distance_known) {
    CHECK(key(2, 2) < key(2, 3) && key(2, 3) < key(2, 1) &&
              key(2, 1) < key(2, 0),
          "node 0 excluded: from 2 the keys of 2, 3, 1, 0 are %x %x %x %x",
          key(2, 2), key(2, 3), key(2, 1), key(2, 0));
  }

  /* A memory set that excludes both nodes of the thread's package: its CPU
   * has no node, and the rank's set is the nodes the machine has. */
  facts_xml("pack:2 [numa] [numa] core:2 pu:1", 4, flat_table(4), 4, 0xCu, 0);
  CHECK(facts.node_count == 4 && facts.distance_known &&
            facts.rank_nodes == 0xCull && key(2, 2) < key(2, 3) &&
            key(2, 3) < key(2, 0) && key(2, 0) == key(2, 1),
        "a package with no memory: %u nodes, known %d, rank set 0x%llx",
        facts.node_count, facts.distance_known,
        (unsigned long long)facts.rank_nodes);

  /* Node 0 stays and the thread's CPU is on package 1, which the memory set
   * leaves with no node: the thread sits on no node, node 0 included. */
  facts_xml("pack:2 [numa] [numa] core:2 pu:1", 4, flat_table(4), 4, 0x3u, 2);
  CHECK(facts.nodes == 0x3ull && facts.rank_nodes == 0x3ull,
        "a thread beside node 0 with no node: nodes 0x%llx, rank set 0x%llx",
        (unsigned long long)facts.nodes, (unsigned long long)facts.rank_nodes);

  /* The same where every node has a CPU of its own and the thread's is the
   * excluded node's. */
  facts_xml("pack:2 numa:2 core:1 pu:1", 4, flat_table(4), 4, 0xDu, 1);
  CHECK(facts.nodes == 0xDull && facts.rank_nodes == 0xDull,
        "the thread's own node excluded: nodes 0x%llx, rank set 0x%llx",
        (unsigned long long)facts.nodes, (unsigned long long)facts.rank_nodes);

  /* Sparse numbers: the nodes are 0, 1, 4 and 5. */
  facts_of("pack:2 [numa(indexes=0,1,4,5)] [numa] core:2 pu:1");
  CHECK(facts.node_count == 6 && facts.distance_known && facts.nodes == 0x33ull,
        "sparse numbers: node_count %u, nearness known %d, nodes 0x%llx",
        facts.node_count, facts.distance_known,
        (unsigned long long)facts.nodes);
  if (facts.node_count == 6 && facts.distance_known) {
    CHECK(key(4, 4) < key(4, 5) && key(4, 5) < key(4, 0) &&
              key(4, 0) == key(4, 1) && key(4, 1) < key(4, 2) &&
              key(4, 1) < key(4, 3),
          "sparse numbers: from 4 the keys of 4, 5, 0, 1, 2, 3 are %x %x %x "
          "%x %x %x",
          key(4, 4), key(4, 5), key(4, 0), key(4, 1), key(4, 2), key(4, 3));
  }

  facts_of("group:2 numa:2 core:2 pu:1");
  CHECK(facts.node_count == 4 && facts.distance_known,
        "no package object: %u nodes, nearness known %d", facts.node_count,
        facts.distance_known);
  if (facts.node_count == 4 && facts.distance_known) {
    CHECK(key(0, 0) < key(0, 1) && key(0, 1) < key(0, 2) &&
              key(0, 2) == key(0, 3),
          "no package object: from 0 the keys are %x %x %x %x", key(0, 0),
          key(0, 1), key(0, 2), key(0, 3));
  }

  facts_of("pack:1 numa:4 core:2 pu:1");
  CHECK(facts.node_count == 4 && !facts.distance_known,
        "one package of four nodes: %u nodes, nearness known %d; expected "
        "four equidistant nodes",
        facts.node_count, facts.distance_known);

  facts_of("core:4 pu:2");
  CHECK(facts.node_count == 1 && !facts.distance_known,
        "one node: %u nodes, nearness known %d", facts.node_count,
        facts.distance_known);

  facts_of("[numa] pack:2 l3:2 [numa] core:2 pu:1");
  CHECK(facts.node_count == 5 && facts.distance_known,
        "a node on the machine itself: %u nodes, nearness known %d",
        facts.node_count, facts.distance_known);
  if (facts.node_count == 5 && facts.distance_known) {
    /* The machine's node is the one every other node is equally far from. */
    unsigned top = 5;
    for (unsigned n = 0; n < 5; n++) {
      bool flat = true;
      for (unsigned t = 0; t < 5; t++) {
        if (t != n && key(n, t) != key(n, (n + 1) % 5)) {
          flat = false;
        }
      }
      if (flat) {
        CHECK(top == 5, "a node on the machine itself: two such nodes");
        top = n;
      }
    }
    CHECK(top < 5, "a node on the machine itself: no node is equally far "
                   "from every other");
    for (unsigned f = 0; f < 5 && top < 5; f++) {
      if (f == top) {
        continue;
      }
      /* Its package's other node is the one strictly nearest; the machine's
       * node is as far as the other package's two. */
      unsigned nearest = 5, ties = 0;
      for (unsigned t = 0; t < 5; t++) {
        if (t == f) {
          continue;
        }
        if (key(f, t) < key(f, top)) {
          nearest = t;
        } else if (key(f, t) == key(f, top)) {
          ties++;
        }
      }
      CHECK(nearest < 5 && ties == 3,
            "a node on the machine itself: from %u, %u nodes are as far as "
            "the machine's node %u; expected it and the other package's two",
            f, ties, top);
    }
  }

  if (fails != 0) {
    return 1;
  }
  printf("PASS topology_numa_nearness\n");
  return 0;
}
