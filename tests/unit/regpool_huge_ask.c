/* When the pool asks for huge pages under a mapping, and until when.
 *
 * The test is the kernel of the pool's advice on a declared machine
 * (regpool_numa_sim.h): it holds what each node has free in huge pages, as the
 * pool reads it, and every chunk populated under a standing request takes one
 * from the node it is placed on, an interleaved mapping's from its nodes in
 * turn.  A chunk that finds none is what the pool must never cause: a real
 * kernel would compact memory, give up file cache or go to another node.
 * Legs, each in a process of its own (M: the pool's margin):
 *
 *   plenty     the request is made once, over the whole mapping, before any
 *              page of it is resident, and never withdrawn; slab and oversize;
 *   runs_out   a node with M and a few more: the request is withdrawn from the
 *              batch before which less than M is left to the mapping's end, and
 *              the next mapping is not asked for;
 *   short      a node with less than M in huge pages, and any amount in base
 *              pages: nothing is asked for, until it is given more;
 *   spread     an interleaved mapping: one member that runs short ends the
 *              request of all of it, and one short from the start prevents it;
 *   herd       threads that populate one slab at once, longer than what the
 *              node has free: together they find a free huge page each time;
 *   herd_held  the order of a withdrawal: a pool may tell its other threads to
 *              stop reading only once the withdrawal has taken effect.  One
 *              thread is let run until it withdraws, and every other one starts
 *              its next batch only then, while no withdrawal takes effect
 *              before all eight threads are inside one.  Threads that still
 *              read all get there; one that takes the first withdrawal for done
 *              populates under the request, past what is free;
 *   setting    a kernel that gives huge pages unasked, one that gives none, one
 *              whose setting is hidden, and one whose huge page is no chunk:
 *              nothing is asked for and the free blocks are not even read;
 *   hidden     the list of free blocks cannot be read: nothing is asked for,
 *              and a request that stands when it vanishes is withdrawn;
 *   refused    the kernel refuses the advice: nothing is withdrawn or read on;
 *   stuck      the kernel refuses the withdrawal: every later batch reads and
 *              tries again;
 *   unplaced   a mapping the kernel places is not asked for.
 *
 * In every leg every page of every mapping is resident.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* The pool's own calls alone: the allocator advises its memory too. */
static int ask_madvise(void *addr, size_t len, int advice);
#define madvise ask_madvise
#include "regpool_counted.h"
#undef madvise
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define GIB ((size_t)1 << 30)
#define CHUNK REGPOOL_POPULATE_CHUNK
#define SLAB_BYTES (32 * MIB)
#define DIRECT (160 * MIB)
#define NCHUNKS(len) ((unsigned)((len) / CHUNK))
#define ON_REQUEST "always [madvise] never"
#define HERD 8

static const char *g_leg;
static bool g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_huge_ask: %s: ", g_leg);                            \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
      g_failed = true;                                                         \
    }                                                                          \
  } while (0)

static pthread_mutex_t g_kernel = PTHREAD_MUTEX_INITIALIZER;
static bool g_refuses, g_refuses_withdrawal;
static unsigned g_hide_after; /* chunks after which the list hides, or 0 */
/* The last range asked for and what became of it. */
static unsigned g_asks, g_withdrawals, g_chunks, g_huge, g_found_none;
static uintptr_t g_base, g_from;
static size_t g_len, g_from_len;
static bool g_late;

static void reset(void) {
  g_asks = g_withdrawals = g_chunks = g_huge = g_found_none = 0;
  g_base = g_from = 0;
  g_len = g_from_len = 0;
  g_late = false;
  atomic_store_explicit(&regpool_sim_buddy_reads, 0u, memory_order_relaxed);
}

static void set_huge_free(int node, size_t chunks) {
  atomic_store_explicit(&regpool_sim_huge_free[node], chunks,
                        memory_order_relaxed);
}

/* herd_held (g_withdrawers: its threads; 0 in every other leg): how many of
 * them have reached their first chunk, and how many a withdrawal. */
static unsigned g_withdrawers;
static _Atomic(unsigned) g_populating, g_withdrawing;
static __thread int t_herd = -1; /* the thread's place in the herd */
static __thread bool t_populated;

/* The limit lets a pool that never gets there end, so that it can be judged;
 * a correct one passes whether it was reached or not. */
static void wait_until(_Atomic(unsigned) *count, unsigned want) {
  for (int ms = 0;
       ms < 2000 && atomic_load_explicit(count, memory_order_relaxed) < want;
       ms++)
    usleep(1000);
}

/* Before the thread's first chunk is populated: all have read by then, and
 * found room; then the first one goes on alone until it withdraws. */
static void hold_population(void) {
  if (g_withdrawers == 0 || t_herd < 0 || t_populated)
    return;
  t_populated = true;
  atomic_fetch_add_explicit(&g_populating, 1u, memory_order_relaxed);
  if (t_herd == 0)
    wait_until(&g_populating, g_withdrawers);
  else
    wait_until(&g_withdrawing, 1);
}

static void hold_withdrawal(void) {
  if (g_withdrawers == 0)
    return;
  atomic_fetch_add_explicit(&g_withdrawing, 1u, memory_order_relaxed);
  wait_until(&g_withdrawing, g_withdrawers);
}

/* The chunk at `addr` takes a huge page of the node its policy names. */
static void take(uintptr_t addr) {
  const regpool_sim_mbind_t *p = regpool_sim_mbind_at((void *)g_base);
  int node = 0;
  if (p != NULL) {
    unsigned long left = p->mask;
    unsigned turn = (unsigned)((addr - g_base) / CHUNK) %
                    (unsigned)__builtin_popcountl(p->mask);
    while (turn-- > 0)
      left &= left - 1;
    node = __builtin_ctzl(left);
  }
  g_huge++;
  /* One taker at a time (g_kernel); the readers hold no lock. */
  size_t free_now =
      atomic_load_explicit(&regpool_sim_huge_free[node], memory_order_relaxed);
  if (free_now == 0)
    g_found_none++;
  else
    set_huge_free(node, free_now - 1);
}

static int ask_madvise(void *addr, size_t len, int advice) {
  uintptr_t at = (uintptr_t)addr;
  int rc = 0;
  if (advice == MADV_NOHUGEPAGE)
    hold_withdrawal();
  if (advice == MADV_POPULATE_WRITE)
    hold_population();
  pthread_mutex_lock(&g_kernel);
  if (advice == MADV_HUGEPAGE) {
    bool mapped, any, all;
    regpool_sim_probe(at, len, &mapped, &any, &all);
    g_late |= !mapped || any;
    g_asks++;
    if (g_refuses) {
      errno = EINVAL;
      rc = -1;
    } else {
      g_base = at;
      g_len = len;
      g_from = at + len;
      g_from_len = 0;
    }
  } else if (advice == MADV_NOHUGEPAGE) {
    g_withdrawals++;
    if (g_refuses_withdrawal) {
      errno = ENOMEM;
      rc = -1;
    } else if (at < g_from) {
      g_from = at;
      g_from_len = len;
    }
  } else if (advice == MADV_POPULATE_WRITE) {
    for (size_t off = 0; off < len; off += CHUNK) {
      g_chunks++;
      if (at + off >= g_base && at + off < g_from)
        take(at + off);
      if (g_chunks == g_hide_after)
        regpool_sim_buddy_hidden = true;
    }
  }
  pthread_mutex_unlock(&g_kernel);
  if (advice == MADV_POPULATE_WRITE) {
    for (size_t off = 0; off < len; off += (size_t)sysconf(_SC_PAGESIZE))
      ((volatile unsigned char *)addr)[off] = 0;
    regpool_sim_touch(addr, len);
  }
  return rc;
}

/* The margin in chunks: a batch for each CPU of the machine. */
static size_t margin(void) {
  return (size_t)sysconf(_SC_NPROCESSORS_ONLN) * REGPOOL_SETTLE_CHUNKS;
}

static void declare(int nodes, size_t huge_free) {
  regpool_sim_declare(nodes, REGPOOL_SIM_FREE);
  regpool_sim_set_machine_available((size_t)1 << 40);
  for (int n = 0; n < nodes; n++) {
    regpool_sim_set_node_free(n, 64 * GIB);
    set_huge_free(n, huge_free);
  }
  regpool_sim_set_thread_node(0);
  regpool_sim_huge_setting = ON_REQUEST;
}

static void init(int nodes, uint64_t set) {
  arts_regpool_set_topology((unsigned)nodes, 0, set, NULL);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, (unsigned)nodes)) {
    printf("FAIL regpool_huge_ask: %s: init failed\n", g_leg);
    _exit(1);
  }
}

/* The one mapping made since the reset, `len` bytes: asked for whole and in
 * time, under its first `huge` chunks to the end. */
static void check(const char *what, size_t len, unsigned huge) {
  unsigned n = NCHUNKS(len);
  bool mapped = false, any, all = false;
  if (g_base != 0)
    regpool_sim_probe(g_base, g_len, &mapped, &any, &all);
  CHECK(g_asks == 1 && !g_late && g_len == len && mapped && all,
        "%s: asked for %u times, over %zu MiB%s, %s", what, g_asks, g_len / MIB,
        g_late ? ", on resident pages" : "",
        mapped && all ? "all resident" : "a page not resident");
  CHECK(g_chunks == n && g_huge == huge,
        "%s: %u chunks populated, %u under the request; expected %u and %u",
        what, g_chunks, g_huge, n, huge);
  CHECK(g_withdrawals == (huge < n ? 1u : 0u) &&
            g_from == g_base + huge * CHUNK &&
            g_from + g_from_len == g_base + len,
        "%s: withdrawn %u times, not from chunk %u to the end", what,
        g_withdrawals, huge);
  CHECK(g_found_none == 0, "%s: %u chunks found no free huge page", what,
        g_found_none);
}

/* The mapping made since the reset was not asked for. */
static void check_not_asked(const char *what, size_t len) {
  CHECK(g_asks == 0 && g_withdrawals == 0 && g_chunks == NCHUNKS(len),
        "%s: asked for %u times, withdrawn %u times, %u chunks populated", what,
        g_asks, g_withdrawals, g_chunks);
}

static void direct(void) {
  reset();
  void *p = arts_regpool_alloc_aligned(DIRECT, 64);
  bool mapped = false, any, all = false;
  if (p != NULL)
    regpool_sim_probe((uintptr_t)p, DIRECT, &mapped, &any, &all);
  CHECK(mapped && all, "a page of an oversize block is not resident");
}

static unsigned reads(void) {
  return atomic_load_explicit(&regpool_sim_buddy_reads, memory_order_relaxed);
}

static void leg_plenty(int nodes) {
  declare(nodes, margin() + 1000);
  reset();
  init(nodes, 1);
  check("slab", SLAB_BYTES, NCHUNKS(SLAB_BYTES));
  direct();
  check("oversize", DIRECT, NCHUNKS(DIRECT));
  /* One reading to ask, and one a batch. */
  CHECK(reads() == 1 + NCHUNKS(DIRECT) / REGPOOL_SETTLE_CHUNKS,
        "the free blocks were read %u times", reads());
}

static void leg_runs_out(void) {
  declare(2, margin() + 6);
  reset();
  init(2, 1);
  /* Before the first two batches the node has 6 and 2 chunks beyond M. */
  check("slab", SLAB_BYTES, 2 * REGPOOL_SETTLE_CHUNKS);
  direct();
  check_not_asked("oversize after the node ran short", DIRECT);
  set_huge_free(0, margin() + 21);
  direct();
  check("oversize", DIRECT, 6 * REGPOOL_SETTLE_CHUNKS);
}

static void leg_short(void) {
  declare(2, margin() - 1);
  reset();
  init(2, 1);
  check_not_asked("slab", SLAB_BYTES);
  direct();
  check_not_asked("oversize", DIRECT);
  set_huge_free(0, margin() + 1000);
  direct();
  check("oversize once the node has more", DIRECT, NCHUNKS(DIRECT));
}

static void leg_spread(void) {
  declare(4, margin() + 1000);
  reset();
  init(4, 0xb);
  direct();
  const regpool_sim_mbind_t *p = regpool_sim_mbind_at((void *)g_base);
  CHECK(p != NULL && p->mode == REGPOOL_SIM_MPOL_INTERLEAVE && p->mask == 0xb,
        "the mapping is not interleaved over the caller's set");
  check("all with room", DIRECT, NCHUNKS(DIRECT));
  /* Node 1 gives chunks 1, 4, 7, 10 and has less than M before the fourth
   * batch. */
  set_huge_free(1, margin() + 3);
  direct();
  check("a member runs short", DIRECT, 3 * REGPOOL_SETTLE_CHUNKS);
  set_huge_free(1, margin() - 1);
  direct();
  check_not_asked("a member is short", DIRECT);
}

static pthread_barrier_t g_start;
static void *herd(void *arg) {
  t_herd = (int)(intptr_t)arg;
  regpool_sim_set_thread_node(0);
  pthread_barrier_wait(&g_start);
  (void)arts_regpool_grow(0);
  return NULL;
}

static void leg_herd(bool held) {
  declare(2, margin() + 1000);
  init(2, 1);
  CHECK(arts_regpool_grow(0), "the slab before the herd's was not made");
  g_huge_margin = HERD * REGPOOL_SETTLE_CHUNKS * CHUNK; /* a CPU for each */
  set_huge_free(0, HERD * REGPOOL_SETTLE_CHUNKS + 5);
  g_withdrawers = held ? HERD : 0;
  reset();
  pthread_t t[HERD];
  pthread_barrier_init(&g_start, NULL, HERD);
  for (int i = 0; i < HERD; i++)
    if (pthread_create(&t[i], NULL, herd, (void *)(intptr_t)i) != 0)
      _exit(1);
  for (int i = 0; i < HERD; i++)
    pthread_join(t[i], NULL);
  /* A thread that comes once the slab is published makes one more, which is
   * not asked for: the node is short by then. */
  CHECK(g_asks == 1 && g_chunks >= NCHUNKS(g_len) &&
            NCHUNKS(g_len) > HERD * REGPOOL_SETTLE_CHUNKS + 5 &&
            g_withdrawals != 0,
        "asked for %u times, %u chunks populated of %u, withdrawn %u times: "
        "not one slab longer than what is free",
        g_asks, g_chunks, NCHUNKS(g_len), g_withdrawals);
  CHECK(g_huge != 0 && g_found_none == 0,
        "%u chunks populated under the request, %u of them with no free huge "
        "page",
        g_huge, g_found_none);
  if (held)
    printf("regpool_huge_ask: %s: %u of %u threads were inside a withdrawal\n",
           g_leg, atomic_load_explicit(&g_withdrawing, memory_order_relaxed),
           HERD);
}

static void leg_setting(const char *setting, size_t huge_bytes) {
  declare(2, margin() + 1000);
  regpool_sim_huge_setting = setting;
  regpool_sim_huge_bytes = huge_bytes;
  reset();
  init(2, 1);
  check_not_asked("slab", SLAB_BYTES);
  CHECK(reads() == 0, "the free blocks were read %u times", reads());
  direct();
  check_not_asked("oversize", DIRECT);
}

static void leg_hidden(void) {
  declare(2, margin() + 1000);
  regpool_sim_buddy_hidden = true;
  reset();
  init(2, 1);
  check_not_asked("slab", SLAB_BYTES);
  regpool_sim_buddy_hidden = false;
  g_hide_after = 10;
  direct();
  check("oversize", DIRECT, 3 * REGPOOL_SETTLE_CHUNKS);
}

static void leg_refused(void) {
  declare(2, margin() + 1000);
  g_refuses = true;
  reset();
  init(2, 1);
  CHECK(g_asks == 1 && g_withdrawals == 0 && reads() == 1 &&
            g_chunks == NCHUNKS(SLAB_BYTES),
        "asked %u times, withdrawn %u times, %u readings", g_asks,
        g_withdrawals, reads());
}

static void leg_stuck(void) {
  declare(2, margin() + 1000);
  init(2, 1);
  g_refuses_withdrawal = true;
  set_huge_free(0, margin() + 6);
  direct();
  unsigned batches = NCHUNKS(DIRECT) / REGPOOL_SETTLE_CHUNKS;
  /* The first two batches found the margin. */
  CHECK(reads() == 1 + batches && g_withdrawals == batches - 2,
        "%u readings and %u withdrawals over %u batches", reads(),
        g_withdrawals, batches);
}

static void leg_unplaced(void) {
  declare(2, margin() + 1000);
  reset();
  init(2, 0);
  regpool_sim_set_node_free(0, 0);
  regpool_sim_set_node_free(1, 0);
  direct();
  check_not_asked("oversize", DIRECT);
}

#define LEGS(X)                                                                \
  X(leg_plenty(1))                                                             \
  X(leg_plenty(2))                                                             \
  X(leg_runs_out())                                                            \
  X(leg_short())                                                               \
  X(leg_spread())                                                              \
  X(leg_herd(false))                                                           \
  X(leg_herd(true))                                                            \
  X(leg_setting("[always] madvise never", CHUNK))                              \
  X(leg_setting("always madvise [never]", CHUNK))                              \
  X(leg_setting(NULL, CHUNK))                                                  \
  X(leg_setting(ON_REQUEST, 16 * CHUNK))                                       \
  X(leg_hidden())                                                              \
  X(leg_refused())                                                             \
  X(leg_stuck())                                                               \
  X(leg_unplaced())

/* With an argument, only the legs whose name holds it. */
int main(int argc, char **argv) {
  if (sysconf(_SC_PAGESIZE) != 4096) {
    /* The declared list of free blocks counts in base pages of 4 KiB. */
    printf("PASS regpool_huge_ask: nothing is declared for this page size\n");
    return 0;
  }
  bool failed = false;
#define RUN(leg)                                                               \
  do {                                                                         \
    if (argc > 1 && strstr(#leg, argv[1]) == NULL)                             \
      break;                                                                   \
    fflush(stdout);                                                            \
    pid_t pid = fork();                                                        \
    if (pid == 0) {                                                            \
      g_leg = #leg;                                                            \
      leg;                                                                     \
      fflush(stdout);                                                          \
      _exit(g_failed);                                                         \
    }                                                                          \
    int status = 1;                                                            \
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status != 0) {           \
      printf("FAIL regpool_huge_ask: %s ended with status %#x\n", #leg,        \
             (unsigned)status);                                                \
      failed = true;                                                           \
    }                                                                          \
  } while (0);
  LEGS(RUN)
  if (failed)
    return 1;
  printf("PASS regpool_huge_ask\n");
  return 0;
}
