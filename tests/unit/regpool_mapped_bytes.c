/* What the pool says of its memory in every build: the bytes it has mapped,
 * those of them outside the rank's node set, and how often a node was found
 * full (BYTES_POOL_MAPPED, BYTES_POOL_MAPPED_OUTSIDE, NUM_POOL_NODE_FULL), read
 * at their counting sites on a declared machine.
 *
 *   life     the first slab and an oversize mapping are added when mapped; a
 *            free retires the mapping and takes nothing out, the reuse of a
 *            retired one adds nothing, and the unmapping takes out exactly
 *            what the mapping added; a spread mapping is not outside.
 *   outside  the rank's set full, by its free pages and, where the injected
 *            exhaustion is compiled, by that: the slab and the oversize
 *            mapping made on the node outside it count as outside, and so
 *            does a slab the kernel places once every node is full.
 *            A grow that asks two full nodes before the one with room counts
 *            both and warns of its own alone.
 *   full     a node that fills, stays full, recovers and fills again: every
 *            finding counts, while the warning is written once until a slab
 *            lands on the node.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "regpool_counted.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define BLOCK MIB
#define BIG (64 * MIB) /* a mapping of its own */
#define MAX_FILL 512
#define ROOMY ((size_t)64 << 30)
#define MACHINE ((size_t)1 << 40)
#define NO_ROOM ARTS_REGPOOL_NODE_HEADROOM

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_mapped_bytes: " __VA_ARGS__);                       \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

static void expect(const char *at, uint64_t mapped, uint64_t outside) {
  CHECK(pool_mapped() == mapped && pool_mapped_outside() == outside,
        "%s: mapped %llu outside %llu, want %llu and %llu", at,
        (unsigned long long)pool_mapped(),
        (unsigned long long)pool_mapped_outside(), (unsigned long long)mapped,
        (unsigned long long)outside);
}

static void start(int nodes, uint64_t set) {
  regpool_sim_declare(nodes, REGPOOL_SIM_FREE);
  regpool_sim_set_machine_available(MACHINE);
  for (int n = 0; n < nodes; n++)
    regpool_sim_set_node_free(n, ROOMY);
  regpool_sim_set_thread_node(0);
  pool_counts_reset();
  arts_regpool_set_topology((unsigned)nodes, 0, set, NULL);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, (unsigned)nodes)) {
    printf("FAIL regpool_mapped_bytes: init\n");
    exit(1);
  }
}

/* Allocates 1 MiB blocks until the pool has mapped more. */
static void grow_once(const char *at) {
  const uint64_t before = pool_mapped();
  for (int i = 0; i < MAX_FILL && pool_mapped() == before; i++)
    (void)arts_regpool_alloc_aligned(BLOCK, 64);
  CHECK(pool_mapped() > before, "%s: the pool did not grow", at);
}

static void life(void) {
  start(2, 0x3);
  expect("the first slab", SLAB_BYTES, 0);
  void *p = arts_regpool_alloc_aligned(BIG, 64);
  expect("an oversize mapping spread over the set", SLAB_BYTES + BIG, 0);
  arts_regpool_free(p);
  expect("its free, which retires it", SLAB_BYTES + BIG, 0);
  void *q = arts_regpool_alloc_aligned(BIG, 64);
  CHECK(q == p, "the retired mapping was not reused");
  expect("its reuse", SLAB_BYTES + BIG, 0);
  CHECK(regpool_evict_retired(SIZE_MAX) == 0, "a live mapping was unmapped");
  arts_regpool_free(q);
  CHECK(regpool_evict_retired(SIZE_MAX) == BIG, "nothing was unmapped");
  expect("its unmapping", SLAB_BYTES, 0);
  (void)arts_regpool_alloc_aligned(BIG, 64);
  arts_regpool_cleanup();
  expect("the pool's end, which leaves the slab mapped", SLAB_BYTES, 0);
}

static void outside(bool injected) {
  start(3, 0x3);
  expect("a slab on the rank's node", SLAB_BYTES, 0);
#ifdef ARTS_DEBUG_INJECTION
  if (injected)
    arts_regpool_set_forced_full(0x3);
#endif
  if (!injected) {
    regpool_sim_set_node_free(0, NO_ROOM);
    regpool_sim_set_node_free(1, NO_ROOM);
  }
  grow_once("the rank's nodes full");
  CHECK(pool_node_fulls() == 2, "two full nodes asked, %u counted",
        pool_node_fulls());
  uint64_t far = pool_mapped() - SLAB_BYTES;
  expect("a slab on the node outside", SLAB_BYTES + far, far);
  void *p = arts_regpool_alloc_aligned(BIG, 64);
  expect("an oversize mapping there", SLAB_BYTES + far + BIG, far + BIG);
  arts_regpool_free(p);
  (void)regpool_evict_retired(SIZE_MAX);
  expect("its unmapping", SLAB_BYTES + far, far);
#ifdef ARTS_DEBUG_INJECTION
  if (injected)
    arts_regpool_set_forced_full(0x7);
#endif
  if (!injected)
    regpool_sim_set_node_free(2, NO_ROOM);
  grow_once("every node full");
  uint64_t kernel = pool_mapped() - SLAB_BYTES - far;
  expect("a slab the kernel places", SLAB_BYTES + far + kernel, far + kernel);
  arts_regpool_cleanup();
}

static unsigned warnings(int fd) {
  static char text[1 << 16];
  ssize_t n = pread(fd, text, sizeof(text) - 1, 0);
  text[n > 0 ? n : 0] = '\0';
  unsigned count = 0;
  for (const char *s = text; (s = strstr(s, "no room for a")) != NULL; s++)
    count++;
  return count;
}

/* The pool's warnings go to fd 2, which is a file of this test's meanwhile. */
static void full(void) {
  int out = memfd_create("pool_warnings", 0);
  int given = dup(STDERR_FILENO);
  if (out < 0 || given < 0 || dup2(out, STDERR_FILENO) < 0) {
    printf("FAIL regpool_mapped_bytes: stderr\n");
    exit(1);
  }
  start(2, 0x3);
  const char *const at[] = {"a roomy node", "the node full", "still full",
                            "room again", "full again"};
  unsigned counted[5], lines[5];
  for (int i = 0; i < 5; i++) {
    if (i > 0) {
      regpool_sim_set_node_free(0, i == 3 ? ROOMY : NO_ROOM);
      grow_once(at[i]);
    }
    counted[i] = pool_node_fulls();
    lines[i] = warnings(out);
  }
  arts_regpool_cleanup();
  (void)dup2(given, STDERR_FILENO);
  close(given);
  close(out);
  static const unsigned want_counted[] = {0, 1, 2, 2, 3};
  static const unsigned want_lines[] = {0, 1, 1, 1, 2};
  for (int i = 0; i < 5; i++)
    CHECK(counted[i] == want_counted[i] && lines[i] == want_lines[i],
          "%s: %u counted and %u warned, want %u and %u", at[i], counted[i],
          lines[i], want_counted[i], want_lines[i]);
}

int main(void) {
  life();
  outside(false);
#ifdef ARTS_DEBUG_INJECTION
  outside(true);
#endif
  full();
  if (g_failed)
    return 1;
  printf("PASS regpool_mapped_bytes\n");
  return 0;
}
