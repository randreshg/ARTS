/* A number below the pool's bound that names no node is never a node to it:
 * the pool does not list it, grow on it or place on it, and a thread found on
 * it is served as one on the lowest node of the caller's set.
 *
 * The declared machines (regpool_numa_sim.h) have the latency keys the runtime
 * composes (arts_numa_nearness), and a number with no node reports no size,
 * which for a node means room.  Asserted:
 *
 *   full     nodes 0..3 against the numbers 0, 1, 4 and 5 below a bound of 6,
 *            every node and the machine out of room after init: both serve
 *            the same number of blocks, from the arena they have, and end in
 *            the pool's "could not satisfy" error, whose report has no line
 *            for a number that names no node;
 *   asking   a thread on a number that names no node, at init, in an
 *            allocation and in a grow: every block and every placement is on
 *            the lowest node of the caller's set, its order is that node's,
 *            and no order holds such a number; also where node 0 is one;
 *   unplaced such a thread initializes a machine whose every node is full:
 *            the slab the kernel places is made for the lowest node of the
 *            set, which serves the thread's allocations from it;
 *   forced   (ARTS_DEBUG_INJECTION) forcing such a number full is refused.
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
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "arts/memory/regpool.h"
#include "arts/system/placement.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define BLOCK MIB
#define MOST 200 /* far past the one arena a full machine has */
#define ROOMY ((size_t)64 << 30)
#define BOUND 6

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_absent_nodes: " __VA_ARGS__);                       \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

static bool is_node(uint64_t nodes, int n) {
  return n >= 0 && n < 64 && (nodes & ((uint64_t)1 << n)) != 0;
}

/* A machine of the nodes in `nodes` below `bound`, one level of containment,
 * every node with `room` free, the pool initialized by a thread on the number
 * `init_on` with `set` as the caller's node set. */
static void start(unsigned bound, uint64_t nodes, uint64_t set, int init_on,
                  size_t room, const char *leg) {
  uint8_t apart[BOUND * BOUND];
  uint32_t latency[BOUND * BOUND], keys[BOUND * BOUND];
  for (unsigned i = 0; i < bound; i++) {
    for (unsigned j = 0; j < bound; j++) {
      apart[i * bound + j] = (i == j) ? 0 : 2;
      latency[i * bound + j] = (i == j) ? 10u : 20u;
    }
  }
  arts_numa_nearness(bound, nodes, apart, latency, keys);
  regpool_sim_declare((int)bound, REGPOOL_SIM_UNKNOWN);
  for (int n = 0; n < (int)bound; n++) {
    if (is_node(nodes, n)) {
      regpool_sim_set_node_mode(n, REGPOOL_SIM_FREE);
      regpool_sim_set_node_free(n, room);
    }
  }
  regpool_sim_set_thread_node(init_on);
  arts_regpool_set_topology(bound, nodes, set, keys);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, 0)) {
    printf("FAIL regpool_absent_nodes: %s: init failed\n", leg);
    exit(1);
  }
}

static void check_policies(uint64_t nodes, const char *leg) {
  CHECK(regpool_sim_nmbinds > 0, "%s: no placement policy was set", leg);
  for (unsigned i = 0; i < regpool_sim_nmbinds; i++)
    CHECK((regpool_sim_mbinds[i].mask & ~nodes) == 0,
          "%s: a placement policy names mask 0x%lx", leg,
          regpool_sim_mbinds[i].mask);
}

/* Run `body` in a child whose output is collected into `out`; its wait
 * status. */
static int in_child(void (*body)(uint64_t), uint64_t arg, char *out,
                    size_t cap) {
  int fd[2];
  if (pipe(fd) != 0)
    abort();
  fflush(stdout);
  pid_t pid = fork();
  if (pid < 0)
    abort();
  if (pid == 0) {
    struct rlimit core;
    if (getrlimit(RLIMIT_CORE, &core) == 0) {
      core.rlim_cur = 0;
      (void)setrlimit(RLIMIT_CORE, &core);
    }
    close(fd[0]);
    if (dup2(fd[1], STDOUT_FILENO) < 0 || dup2(fd[1], STDERR_FILENO) < 0)
      _exit(2);
    body(arg);
    fflush(stdout);
    _exit(0);
  }
  close(fd[1]);
  size_t len = 0;
  ssize_t got;
  char sink[256];
  while ((got = read(fd[0], len + 1 < cap ? out + len : sink,
                     len + 1 < cap ? cap - 1 - len : sizeof sink)) > 0) {
    if (len + 1 < cap)
      len += (size_t)got;
  }
  out[len] = '\0';
  close(fd[0]);
  int status = 0;
  if (waitpid(pid, &status, 0) != pid)
    abort();
  return status;
}

/* Every node and the machine out of room after init: allocate until refused,
 * one "@block <node>" line a block.  The asking thread is on the machine's
 * third node. */
static void exhaust(uint64_t nodes) {
  int third = nodes == 0xFu ? 2 : 4;
  unsigned bound = nodes == 0xFu ? 4 : BOUND;
  start(bound, nodes, nodes, third, ROOMY, "full");
  for (int n = 0; n < (int)bound; n++) {
    if (is_node(nodes, n))
      regpool_sim_set_node_free(n, 0);
  }
  regpool_sim_set_machine_available(0);
  for (unsigned k = 0; k < MOST; k++) {
    void *p = arts_regpool_alloc_aligned(BLOCK, 64);
    const arts_regpool_mr_t *m = arts_regpool_lookup(p);
    if (m == NULL)
      _exit(3);
    printf("@block %d\n", m->numa_node);
    fflush(stdout);
  }
}

static unsigned count(const char *text, const char *what) {
  unsigned n = 0;
  for (const char *p = strstr(text, what); p != NULL; p = strstr(p + 1, what))
    n++;
  return n;
}

static void leg_full(void) {
  static char dense[1 << 16], sparse[1 << 16];
  int ds = in_child(exhaust, 0xFu, dense, sizeof dense);
  int ss = in_child(exhaust, 0x33u, sparse, sizeof sparse);
  unsigned dn = count(dense, "@block "), sn = count(sparse, "@block ");
  CHECK(strstr(dense, "could not satisfy") != NULL && dn > 0 && dn < MOST,
        "full: the dense machine served %u blocks, status %d:\n%s", dn, ds,
        dense);
  CHECK(strstr(sparse, "could not satisfy") != NULL && sn == dn && ss == ds,
        "full: the sparse machine served %u blocks, status %d; the dense one "
        "%u, status %d",
        sn, ss, dn, ds);
  CHECK(count(sparse, "@block 4\n") == sn,
        "full: a block of the sparse machine is not on the arena's node:\n%s",
        sparse);
  CHECK(strstr(sparse, "[REGPOOL] node 4:") != NULL &&
            strstr(sparse, "[REGPOOL] node 2:") == NULL &&
            strstr(sparse, "[REGPOOL] node 3:") == NULL,
        "full: the report of the sparse machine lists the wrong numbers:\n%s",
        sparse);
}

/* A thread on `off`, which names no node, on a machine of `nodes`: everything
 * it asks for is made on `expect`, the lowest node of `set`. */
static void asking(uint64_t nodes, uint64_t set, int off, int expect,
                   const char *leg) {
  start(BOUND, nodes, set, off, ROOMY, leg);
  unsigned real = (unsigned)__builtin_popcountll(nodes);

  void *p = arts_regpool_alloc_aligned(BLOCK, 64);
  const arts_regpool_mr_t *m = arts_regpool_lookup(p);
  CHECK(m != NULL && m->numa_node == expect,
        "%s: the block lies on node %d; expected %d", leg,
        m == NULL ? -2 : m->numa_node, expect);
  CHECK(arts_regpool_grow(off), "%s: the grow mapped nothing", leg);

  int here[BOUND], there[BOUND];
  unsigned n = arts_regpool_node_order(off, here, BOUND);
  unsigned e = arts_regpool_node_order(expect, there, BOUND);
  CHECK(n == real && e == real && here[0] == expect &&
            memcmp(here, there, n * sizeof here[0]) == 0,
        "%s: the order of %d has %u entries from %d; expected node %d's %u",
        leg, off, n, n > 0 ? here[0] : -1, expect, real);
  for (int from = 0; from < BOUND; from++) {
    n = arts_regpool_node_order(from, here, BOUND);
    for (unsigned i = 0; i < n; i++)
      CHECK(is_node(nodes, here[i]), "%s: the order of %d holds %d", leg, from,
            here[i]);
  }
  check_policies(nodes, leg);
  arts_regpool_free(p);
  arts_regpool_cleanup();
}

static void leg_unplaced(void) {
  const char *leg = "unplaced";
  start(BOUND, 0x33u, 0x30u, 2, 0, leg);
  void *p = arts_regpool_alloc_aligned(BLOCK, 64);
  CHECK(arts_regpool_lookup(p) != NULL, "%s: the block escaped", leg);
  char *report = NULL;
  size_t len = 0;
  FILE *f = open_memstream(&report, &len);
  if (f == NULL)
    abort();
  arts_regpool_report(f);
  fclose(f);
  CHECK(strstr(report, "[REGPOOL] node 4: state=carved") != NULL &&
            strstr(report, "[REGPOOL] total: slabs=1/") != NULL,
        "%s: the slab init made does not serve node 4:\n%s", leg, report);
  free(report);
  arts_regpool_free(p);
  arts_regpool_cleanup();
}

#ifdef ARTS_DEBUG_INJECTION
static void force_by_call(uint64_t mask) {
  start(BOUND, 0x33u, 0x33u, 0, ROOMY, "forced");
  arts_regpool_set_forced_full(mask);
}

static void force_by_environment(uint64_t node) {
  regpool_sim_declare(BOUND, REGPOOL_SIM_UNKNOWN);
  char value[8];
  snprintf(value, sizeof value, "%d", (int)node);
  setenv("ARTS_REGPOOL_FORCE_FULL_NODES", value, 1);
  arts_regpool_set_topology(BOUND, 0x33u, 0x33u, NULL);
  (void)arts_regpool_init(NULL, NULL, SLAB_BYTES, 0);
}

static void leg_forced(void) {
  static char out[1 << 12];
  int status = in_child(force_by_call, 0x4u, out, sizeof out);
  CHECK(status != 0 && strstr(out, "names a node this machine lacks") != NULL,
        "forced: the mask naming node 2 gave status %d:\n%s", status, out);
  status = in_child(force_by_environment, 2, out, sizeof out);
  CHECK(status != 0 && strstr(out, "names node 2, which is not a node") != NULL,
        "forced: the list naming node 2 gave status %d:\n%s", status, out);
}
#endif

int main(void) {
  leg_full();
  asking(0x33u, 0x30u, 2, 4, "asking, set {4,5}");
  asking(0x33u, 0x33u, 3, 0, "asking, every node");
  asking(0x32u, 0x32u, 0, 1, "asking, node 0 is none");
  leg_unplaced();
#ifdef ARTS_DEBUG_INJECTION
  leg_forced();
#endif
  if (g_failed)
    return 1;
  printf("PASS regpool_absent_nodes\n");
  return 0;
}
