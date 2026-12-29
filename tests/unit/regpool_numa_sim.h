/* A machine a test describes to the registered pool, in place of the one it
 * runs on, so the pool's placement and sizing decisions can be driven and
 * observed identically on any host.
 *
 * Including this header defines the link-time wrappers of `sched_getcpu`,
 * `syscall` and `fopen`, which the pool calls for every fact it takes from
 * the machine but the process's CPU affinity: the CPU a thread runs on
 * (sched_getcpu) and its node (getcpu, through syscall), the node a range is
 * placed on (mbind, through syscall), the node each page of a range is on and
 * its move to another (move_pages, through syscall), what the machine can
 * still give (/proc/meminfo's MemAvailable), a node's free pages and file
 * cache (its sysfs meminfo) and a node's CPUs (its sysfs cpulist).  Include it
 * in exactly one translation unit of a test program and link that program with
 * -Wl,--wrap=sched_getcpu,--wrap=syscall,--wrap=fopen: the link sends every
 * call the program's own objects make (the pool's and the allocator's
 * included) to the wrapper, and the C library's own definition stays its
 * __real_ name.  Until regpool_sim_declare() is called every call goes to the
 * C library unchanged.
 *
 * Once a machine of n nodes is declared:
 *   - getcpu reports the node set for the calling thread: node 0 unless
 *     regpool_sim_set_thread_node said otherwise.  A declaration sets the
 *     declaring thread back to node 0; any other live thread keeps the node
 *     it set, and a thread created later starts on node 0.  As the CPU,
 *     getcpu reports a number that stands for that node in this declaration
 *     and is no real CPU's, and sched_getcpu reports the same number: a
 *     caller that keeps the node it read for a CPU reads it again once the
 *     thread is moved or the machine declared again, and never takes a real
 *     CPU it saw before for a declared one;
 *   - mbind is recorded and reported successful without reaching the
 *     kernel, so a policy naming a node the host lacks is still observable
 *     (regpool_sim_mbind_at);
 *   - move_pages is answered from a model of where pages are and never
 *     reaches the kernel.  The model knows the pages of the ranges whose
 *     latest policy prefers one node, the range's home.  A page takes its
 *     place when it is first touched: when a test says so
 *     (regpool_sim_touch, from its wrapper of the populating call) or, for
 *     a page no test spoke of, when it is first asked about.  The place is
 *     the home, unless the home has no room left for a first touch
 *     (regpool_sim_set_node_pages) or the stray pattern picks the page
 *     (regpool_sim_stray_pattern: of the pages touched from then on, after
 *     `skip` of them every `every`-th, `count` in all); such a page is a
 *     stray, on the next node after its home, whose room it takes.  A call
 *     that only asks reports each page's node.  A call that moves pages
 *     takes them in the order given: a page on the target already is passed
 *     over; a busy page (regpool_sim_busy: runs of strays, and every n-th
 *     one, for its first move or for good) is not moved, and either the
 *     call goes on to the pages after it, as the kernel does for a page it
 *     cannot move, or, declared so, the call ends there, as the kernel does
 *     when the pages before it were a huge page it had to give up on; a
 *     target with no room left (regpool_sim_set_node_pages), or a call that
 *     has moved its quota (regpool_sim_move_quota), ends the call in the
 *     form declared (regpool_sim_full_form), each as a kernel has been seen
 *     to put it: with ENOMEM as the call's own error and no status written
 *     at all (the default); with a count of the pages not moved, no error,
 *     and EBUSY as the status of some of them; or with success, the pages
 *     not moved carrying EBUSY where a huge page would begin and EFAULT
 *     elsewhere.  Any other page moves.  A call that left a page for
 *     another reason returns how many of its pages are not on the target,
 *     counted from where it ended when it ended early, and writes the
 *     target as the status of every page, the unmoved ones included: such
 *     a call's statuses are unspecified, and a caller that believes them
 *     is wrong.
 *     A page declared so reports no node (-EFAULT) to a call that asks: from
 *     its first touch (regpool_sim_touch_none), or once a moving call has
 *     split its huge page (regpool_sim_split), until it is populated again
 *     (regpool_sim_refill_lands).
 *     regpool_sim_move_error makes the next moving call fail with an errno
 *     and move nothing, once; regpool_sim_refuse_move_pages makes every
 *     moving call after a number of them fail with an errno and move
 *     nothing, and with `queries` every asking call too, from the one after
 *     the question that follows the last served move, or with `recheck` from
 *     that question on.  The
 *     model counts the pages away from their home, now and at most
 *     (regpool_sim_off_home, regpool_sim_off_home_max).  What it does not
 *     model: a page's place changes only by a move the caller asks for; a
 *     node's room is a count of pages, not free and reclaimable memory; a
 *     range that is unmapped keeps its pages' places until a test forgets
 *     it (regpool_sim_forget) or a new policy is set over its addresses;
 *     ranges with no one-node preference have no pages in it.  Every call
 *     is logged (regpool_sim_moves) with what its pages held at the call,
 *     and regpool_sim_move_ok states what a call the pool makes must
 *     satisfy; a test may set regpool_sim_move_pages_enter, called by the
 *     calling thread before the call is looked at, and
 *     regpool_sim_move_pages_hook, called with the call's log entry before
 *     it returns;
 *   - /proc/meminfo reads as one line, MemAvailable, carrying the declared
 *     machine availability (regpool_sim_set_machine_available, default
 *     REGPOOL_SIM_MACHINE_DEFAULT);
 *   - in a node's sysfs directory only meminfo can exist, and only for a
 *     node below n; every other file — the cpulist included, so a pool given
 *     no node set takes every declared node as the caller's — and every
 *     path of a node at or above n does not exist;
 *   - a node's meminfo follows its mode (the declared one, or what
 *     regpool_sim_set_node_mode set for that node):
 *       REGPOOL_SIM_UNKNOWN    it does not exist: the pool treats unknown
 *                              availability as room;
 *       REGPOOL_SIM_FREE       it reads MemFree as the byte count
 *                              regpool_sim_set_node_free declared for the
 *                              node, and Active(file), Inactive(file),
 *                              Dirty and Writeback as the byte counts
 *                              regpool_sim_set_node_file declared (each 0
 *                              until declared), in whole KiB, at every
 *                              read — what the pool maps or moves does not
 *                              change them;
 *       REGPOOL_SIM_SELF_FULL  it reads as empty when it is the calling
 *                              thread's next fopen after a /proc/meminfo
 *                              read — the grow sizing that node's own slab —
 *                              and as REGPOOL_SIM_SELF_FULL_OTHER otherwise,
 *                              so every node is full to itself and has room
 *                              to every other reader.  A node the pool is
 *                              told to treat as full is never read, so the
 *                              read after a grow's machine read is then not
 *                              that node's: do not combine the two.
 *
 * A test may set regpool_sim_node_read_hook: every meminfo read of a
 * declared node calls it, on the reading thread, before the stream is made,
 * so a test can hold a grow inside its reading.
 *
 * Declaring a machine also clears ARTS_REGPOOL_FORCE_FULL_NODES from the
 * environment, so a test that wants nodes forced full sets it afterwards
 * and an inherited value never changes what a test asserts.  The process's
 * CPU affinity is still the host's; with every cpulist absent it never
 * narrows the node set.
 *
 * Every mbind is logged with all its arguments and with what the range held
 * at the call (regpool_sim_policy_ok states what a policy the pool sets must
 * satisfy), and the getcpu calls and the machine and node meminfo reads the
 * sim answers are counted (regpool_sim_consulted; regpool_sim_reads_of for
 * each node), so a pool that stops consulting the declared machine fails the
 * test rather than passing on the host's facts.
 *
 * The node COUNT is not simulated: a test passes it to arts_regpool_init or
 * arts_regpool_set_topology, since the pool's own count lists the host's
 * sysfs directory.
 *
 * Threads: the calling thread's node and each kind of stream (machine,
 * node) are per thread — a stream has one buffer per thread, which that
 * thread's next open of the same kind overwrites, and the pool reads and
 * closes each stream before it opens the next.  The declared values are plain
 * variables: declare them before a second thread runs.  The counters are
 * atomic and count every call whatever thread makes it, and the policy log,
 * the log of move_pages calls and the model of where pages are are read and
 * written under one lock; read the logs once the threads that use the pool
 * are done. */
#ifndef REGPOOL_NUMA_SIM_H
#define REGPOOL_NUMA_SIM_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef enum {
  REGPOOL_SIM_UNKNOWN,
  REGPOOL_SIM_FREE,
  REGPOOL_SIM_SELF_FULL,
} regpool_sim_avail_t;

typedef struct {
  uintptr_t base;
  unsigned long len;
  int mode;
  unsigned long mask;    /* first word of the nodemask */
  unsigned long maxnode; /* the kernel reads maxnode - 1 bits of the mask */
  unsigned long flags;
  bool mapped;   /* every page of the range was mapped at the call */
  bool resident; /* some page of the range was resident at the call */
} regpool_sim_mbind_t;

#define REGPOOL_SIM_MAX_NODES 64
/* Above every real CPU number (the kernel's limit is 8192). */
#define REGPOOL_SIM_CPU_BASE (1 << 20)
#define REGPOOL_SIM_MAX_MBINDS 1024
#define REGPOOL_SIM_MPOL_PREFERRED 1
#define REGPOOL_SIM_MPOL_INTERLEAVE 3
#define REGPOOL_SIM_MPOL_MF_MOVE 2
#define REGPOOL_SIM_MAX_MOVES 8192
#define REGPOOL_SIM_MAX_RANGES 256
/* In a page's place: its node plus one in the low bits (0: not touched
 * yet), and whether a moving call stops at it, once or for good. */
#define REGPOOL_SIM_AT_NODE 0x3fu
/* In the node's bits: populated, and on no node any more. */
#define REGPOOL_SIM_AT_NONE 0x3fu
/* On a page that is not busy: a moving call split its huge page. */
#define REGPOOL_SIM_AT_SPLIT 0x40u
/* Where a page on no node lands when its range is populated again. */
#define REGPOOL_SIM_REFILL_TOUCH 0 /* as a first touch does */
#define REGPOOL_SIM_REFILL_HOME 1  /* on its home */
#define REGPOOL_SIM_REFILL_NONE 2  /* on no node still */
#define REGPOOL_SIM_AT_STUCK 0x40u
#define REGPOOL_SIM_AT_BUSY 0x80u
/* How a moving call ends when its target has no room. */
#define REGPOOL_SIM_FULL_ENOMEM 0 /* -1, ENOMEM, no status written */
#define REGPOOL_SIM_FULL_COUNT 1  /* a count; EBUSY for some pages */
#define REGPOOL_SIM_FULL_QUIET 2  /* 0; EBUSY and EFAULT for the pages */

/* One move_pages call. */
typedef struct {
  bool move; /* it names target nodes; false: it only asks */
  long pid;
  unsigned long count; /* pages named */
  uintptr_t first, last;
  unsigned long flags;
  int home;        /* the node the pages' range prefers, or -1: none found */
  int target;      /* move: the node named for the first page */
  bool one_node;   /* move: every page was sent to `target` */
  bool ordered;    /* the pages ascend, each on a page boundary */
  bool resident;   /* every page named was resident at the call */
  bool in_range;   /* every page lies in the range of the first */
  void **pages;    /* the caller's array: valid inside the hook only */
  unsigned strays; /* pages of it away from their home at the call */
  unsigned moved;  /* move: pages it brought to the target */
  long result;
  int err;
} regpool_sim_move_t;

/* The pages of one range with a one-node preference. */
typedef struct {
  unsigned policy; /* index of the policy in the log */
  uintptr_t base;
  size_t pages;
  int home;
  unsigned char *at; /* a place a page */
} regpool_sim_range_t;
#define REGPOOL_SIM_MACHINE_DEFAULT ((size_t)64 << 30)
#define REGPOOL_SIM_SELF_FULL_OTHER ((size_t)1 << 40)

static int regpool_sim_nodes; /* 0: not declared, the real machine answers */
static unsigned regpool_sim_declarations; /* one per regpool_sim_declare */
static regpool_sim_avail_t regpool_sim_avail[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_machine_avail;
static size_t regpool_sim_node_free[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_node_active[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_node_inactive[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_node_dirty[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_node_writeback[REGPOOL_SIM_MAX_NODES];
static __thread int regpool_sim_thread_node = -1;
static __thread bool regpool_sim_after_machine_read;
/* The policy log and its length: appended under the lock. */
static pthread_mutex_t regpool_sim_mbind_lock = PTHREAD_MUTEX_INITIALIZER;
static regpool_sim_mbind_t regpool_sim_mbinds[REGPOOL_SIM_MAX_MBINDS];
static unsigned regpool_sim_nmbinds; /* logged, at most the log's size */
/* Call counters, bumped by whichever thread calls: only their own values. */
static _Atomic(unsigned) regpool_sim_mbind_calls;
static _Atomic(unsigned) regpool_sim_getcpu_calls;
static _Atomic(unsigned) regpool_sim_machine_reads;
/* Meminfo reads of a declared node, and of each. */
static _Atomic(unsigned) regpool_sim_node_reads;
static _Atomic(unsigned) regpool_sim_reads_of[REGPOOL_SIM_MAX_NODES];
/* The model of where pages are and the log of move_pages calls: under the
 * policy log's lock. */
static regpool_sim_range_t regpool_sim_ranges[REGPOOL_SIM_MAX_RANGES];
static unsigned regpool_sim_nranges;
static size_t regpool_sim_held[REGPOOL_SIM_MAX_NODES]; /* pages on a node */
static size_t regpool_sim_touch_room[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_total_room[REGPOOL_SIM_MAX_NODES];
static size_t regpool_sim_touched; /* pages touched since the pattern */
static size_t regpool_sim_stray_skip, regpool_sim_stray_every;
static size_t regpool_sim_stray_left;  /* strays the pattern still makes */
static size_t regpool_sim_strays_made; /* strays, for the busy pattern */
static size_t regpool_sim_busy_first, regpool_sim_busy_run;
static size_t regpool_sim_busy_period;
static size_t regpool_sim_busy_every;
static bool regpool_sim_busy_stuck, regpool_sim_busy_abandons;
static size_t regpool_sim_quota; /* pages a moving call moves at most; 0: all */
static size_t regpool_sim_quota_period; /* of that many calls, the first only */
static size_t regpool_sim_quota_calls;
static int regpool_sim_full; /* REGPOOL_SIM_FULL_* */
static size_t regpool_sim_off_home, regpool_sim_off_home_max;
static size_t regpool_sim_split_left; /* chunks a moving call splits */
static size_t regpool_sim_none_left;  /* pages that report no node at once */
static size_t regpool_sim_unbacked;   /* pages populated and on no node */
static int regpool_sim_refill;        /* REGPOOL_SIM_REFILL_* */
static size_t regpool_sim_refills;    /* pages populated again */
static size_t regpool_sim_came_home;  /* those a call had emptied, at home */
static int regpool_sim_next_move_errno;
static int regpool_sim_refused_errno;
static bool regpool_sim_refused_queries;
static bool regpool_sim_refused_recheck;
static unsigned regpool_sim_refused_after; /* moving calls still served */
static unsigned regpool_sim_moving_calls;
static bool regpool_sim_asks_after_move; /* the last call served moved pages */
static regpool_sim_move_t regpool_sim_moves[REGPOOL_SIM_MAX_MOVES];
static unsigned regpool_sim_nmoves; /* logged, at most the log's size */
static _Atomic(unsigned) regpool_sim_move_calls;
/* Set before a second thread runs; NULL calls nothing.  The first is called
 * by the calling thread before the call is looked at, with whether it moves
 * and its first page, and may wait; the second under the lock, with the
 * call's log entry, before the call returns. */
static void (*regpool_sim_move_pages_enter)(bool move, uintptr_t first);
static void (*regpool_sim_move_pages_hook)(const regpool_sim_move_t *call);
/* The machine's huge pages: what transparent_hugepage/enabled reads (NULL: the
 * file is missing), and of each node the 2 MiB blocks /proc/buddyinfo lists
 * free (a machine with the list hidden: regpool_sim_buddy_hidden).  Beside them
 * the list names smaller blocks and a DMA32 zone, which are none of them.  The
 * blocks change while other threads read them, relaxed: only their own value;
 * the rest is set while one thread runs. */
static const char *regpool_sim_huge_setting;
static size_t regpool_sim_huge_bytes = 2 * 1024 * 1024; /* hpage_pmd_size */
static bool regpool_sim_buddy_hidden;
static _Atomic(size_t) regpool_sim_huge_free[REGPOOL_SIM_MAX_NODES];
static _Atomic(unsigned) regpool_sim_buddy_reads;
/* SELF_FULL reads: a node read as empty by its own grow, and as having room
 * by anyone else. */
static _Atomic(unsigned) regpool_sim_self_reads[REGPOOL_SIM_MAX_NODES];
static _Atomic(unsigned) regpool_sim_other_reads[REGPOOL_SIM_MAX_NODES];
/* Set before a second thread runs; NULL calls nothing. */
static void (*regpool_sim_node_read_hook)(int node);

static inline void regpool_sim_declare(int nodes, regpool_sim_avail_t avail) {
  if (nodes < 1 || nodes > REGPOOL_SIM_MAX_NODES)
    abort();
  regpool_sim_nodes = nodes;
  regpool_sim_declarations++;
  for (int i = 0; i < REGPOOL_SIM_MAX_NODES; i++)
    regpool_sim_avail[i] = avail;
  regpool_sim_after_machine_read = false;
  regpool_sim_thread_node = -1;
  unsetenv("ARTS_REGPOOL_FORCE_FULL_NODES");
  regpool_sim_machine_avail = REGPOOL_SIM_MACHINE_DEFAULT;
  memset(regpool_sim_node_free, 0, sizeof regpool_sim_node_free);
  memset(regpool_sim_node_active, 0, sizeof regpool_sim_node_active);
  memset(regpool_sim_node_inactive, 0, sizeof regpool_sim_node_inactive);
  memset(regpool_sim_node_dirty, 0, sizeof regpool_sim_node_dirty);
  memset(regpool_sim_node_writeback, 0, sizeof regpool_sim_node_writeback);
  for (int i = 0; i < REGPOOL_SIM_MAX_NODES; i++) {
    atomic_store_explicit(&regpool_sim_reads_of[i], 0u, memory_order_relaxed);
    regpool_sim_held[i] = 0;
    regpool_sim_touch_room[i] = SIZE_MAX;
    regpool_sim_total_room[i] = SIZE_MAX;
  }
  for (unsigned i = 0; i < regpool_sim_nranges; i++)
    free(regpool_sim_ranges[i].at);
  regpool_sim_nranges = 0;
  regpool_sim_touched = 0;
  regpool_sim_stray_skip = 0;
  regpool_sim_stray_every = 1;
  regpool_sim_stray_left = 0;
  regpool_sim_strays_made = 0;
  regpool_sim_busy_first = 0;
  regpool_sim_busy_run = 0;
  regpool_sim_busy_period = 0;
  regpool_sim_busy_every = 0;
  regpool_sim_busy_stuck = false;
  regpool_sim_busy_abandons = false;
  regpool_sim_quota = 0;
  regpool_sim_quota_period = 0;
  regpool_sim_quota_calls = 0;
  regpool_sim_full = REGPOOL_SIM_FULL_ENOMEM;
  regpool_sim_off_home = 0;
  regpool_sim_off_home_max = 0;
  regpool_sim_split_left = 0;
  regpool_sim_none_left = 0;
  regpool_sim_unbacked = 0;
  regpool_sim_refill = REGPOOL_SIM_REFILL_TOUCH;
  regpool_sim_refills = 0;
  regpool_sim_came_home = 0;
  regpool_sim_next_move_errno = 0;
  regpool_sim_refused_errno = 0;
  regpool_sim_refused_queries = false;
  regpool_sim_refused_recheck = false;
  regpool_sim_refused_after = 0;
  regpool_sim_moving_calls = 0;
  regpool_sim_asks_after_move = false;
  regpool_sim_nmoves = 0;
  atomic_store_explicit(&regpool_sim_move_calls, 0u, memory_order_relaxed);
  regpool_sim_nmbinds = 0;
  atomic_store_explicit(&regpool_sim_mbind_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&regpool_sim_getcpu_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&regpool_sim_machine_reads, 0, memory_order_relaxed);
  atomic_store_explicit(&regpool_sim_node_reads, 0, memory_order_relaxed);
  for (int i = 0; i < REGPOOL_SIM_MAX_NODES; i++) {
    atomic_store_explicit(&regpool_sim_self_reads[i], 0, memory_order_relaxed);
    atomic_store_explicit(&regpool_sim_other_reads[i], 0, memory_order_relaxed);
  }
}

static inline void regpool_sim_set_thread_node(int node) {
  regpool_sim_thread_node = node;
}

static inline void regpool_sim_set_machine_available(size_t bytes) {
  regpool_sim_machine_avail = bytes;
}

static inline void regpool_sim_set_node_mode(int node,
                                             regpool_sim_avail_t avail) {
  if (node < 0 || node >= REGPOOL_SIM_MAX_NODES)
    abort();
  regpool_sim_avail[node] = avail;
}

static inline void regpool_sim_set_node_free(int node, size_t bytes) {
  if (node < 0 || node >= REGPOOL_SIM_MAX_NODES)
    abort();
  regpool_sim_node_free[node] = bytes;
}

/* A REGPOOL_SIM_FREE node's file figures: its active and inactive file
 * pages, and the dirty and under-writeback pages of its file cache. */
static inline void regpool_sim_set_node_file(int node, size_t active,
                                             size_t inactive, size_t dirty,
                                             size_t writeback) {
  if (node < 0 || node >= REGPOOL_SIM_MAX_NODES)
    abort();
  regpool_sim_node_active[node] = active;
  regpool_sim_node_inactive[node] = inactive;
  regpool_sim_node_dirty[node] = dirty;
  regpool_sim_node_writeback[node] = writeback;
}

/* How many pages `node` holds before a first touch lands elsewhere
 * (`touch`), and before a move to it fails (`total`); SIZE_MAX: no bound. */
static inline void regpool_sim_set_node_pages(int node, size_t touch,
                                              size_t total) {
  if (node < 0 || node >= REGPOOL_SIM_MAX_NODES)
    abort();
  regpool_sim_touch_room[node] = touch;
  regpool_sim_total_room[node] = total;
}

/* Of the pages touched from now on: after `skip` of them every `every`-th
 * is a stray, `count` in all. */
static inline void regpool_sim_stray_pattern(size_t skip, size_t every,
                                             size_t count) {
  regpool_sim_touched = 0;
  regpool_sim_stray_skip = skip;
  regpool_sim_stray_every = every ? every : 1;
  regpool_sim_stray_left = count;
}

/* Of the strays made from now on, the `run` ones from the `first` (counted
 * from 1; run 0: none), again every `period` strays after it (0: once), and
 * every `every`-th (0: none) are busy: a moving call does not move such a
 * page the first time it meets it, or with `stuck` any time, and with
 * `abandons` ends there. */
static inline void regpool_sim_busy(size_t first, size_t run, size_t period,
                                    size_t every, bool stuck, bool abandons) {
  regpool_sim_strays_made = 0;
  regpool_sim_busy_first = first;
  regpool_sim_busy_run = run;
  regpool_sim_busy_period = period;
  regpool_sim_busy_every = every;
  regpool_sim_busy_stuck = stuck;
  regpool_sim_busy_abandons = abandons;
}

/* How a moving call ends from now on when its target has no room, or the
 * call has moved its quota: one of REGPOOL_SIM_FULL_*. */
static inline void regpool_sim_full_form(int form) { regpool_sim_full = form; }

/* Every moving call moves `pages` pages at most and then ends as a call
 * whose target has no room (0: no such bound); with a `period`, only the
 * first of every `period` moving calls moves that many and the others move
 * none. */
static inline void regpool_sim_move_quota(size_t pages, size_t period) {
  regpool_sim_quota = pages;
  regpool_sim_quota_period = period;
  regpool_sim_quota_calls = 0;
}

/* The next `chunks` 2 MiB chunks a moving call reaches are huge pages the
 * target has no huge page for: the call splits each, moves its first page, or
 * leaves it where it is when the target has no room, and leaves the others
 * named with it on no node. */
static inline void regpool_sim_split(size_t chunks) {
  regpool_sim_split_left = chunks;
}

/* Where pages on no node land from now on when they are populated again: one
 * of REGPOOL_SIM_REFILL_*. */
static inline void regpool_sim_refill_lands(int where) {
  regpool_sim_refill = where;
}

/* The next `pages` pages touched report no node from the start. */
static inline void regpool_sim_touch_none(size_t pages) {
  regpool_sim_none_left = pages;
}

/* The next moving call fails with `err` and moves nothing. */
static inline void regpool_sim_move_error(int err) {
  regpool_sim_next_move_errno = err;
}

/* With the refusal below: also of the question that follows the last served
 * move. */
static inline void regpool_sim_refuse_recheck(void) {
  regpool_sim_refused_recheck = true;
}

/* Once `after` more moving calls were served, every moving call fails with
 * `err` and moves nothing, and with `queries` every asking call too, from
 * the one after the question that follows the last served move; err 0 ends
 * it. */
static inline void regpool_sim_refuse_move_pages(int err, bool queries,
                                                 unsigned after) {
  regpool_sim_refused_errno = err;
  regpool_sim_refused_queries = queries;
  regpool_sim_refused_after = after;
  regpool_sim_moving_calls = 0;
}

/* What every move_pages call the pool makes must satisfy: it names the
 * calling process and pages that ascend, each on a page boundary and each
 * resident — a page not populated yet, or of a range unmapped since, has no
 * node to report or to leave — all in one range whose policy prefers one
 * node; a call that only asks passes no flag; one that moves passes
 * MPOL_MF_MOVE alone, sends every page to that node and names no page that
 * was on it already. */
static inline bool regpool_sim_move_ok(const regpool_sim_move_t *m) {
  if (m == NULL || m->pid != 0 || m->count == 0 || !m->ordered ||
      !m->resident || !m->in_range || m->home < 0)
    return false;
  if (!m->move)
    return m->flags == 0;
  return m->flags == REGPOOL_SIM_MPOL_MF_MOVE && m->one_node &&
         m->target == m->home && m->strays == m->count;
}

/* Whether every logged move_pages call satisfies regpool_sim_move_ok. */
static inline bool regpool_sim_all_moves_ok(void) {
  for (unsigned i = 0; i < regpool_sim_nmoves; i++) {
    if (!regpool_sim_move_ok(&regpool_sim_moves[i]))
      return false;
  }
  return regpool_sim_nmoves ==
         atomic_load_explicit(&regpool_sim_move_calls, memory_order_relaxed);
}

/* How many logged move_pages calls name a first page in [base, base + len):
 * a range the pool must not ask about any more — one it has registered, or
 * handed out again — shows no new call. */
static inline unsigned regpool_sim_moves_in(const void *base, size_t len) {
  unsigned n = 0;
  for (unsigned i = 0; i < regpool_sim_nmoves; i++)
    n += regpool_sim_moves[i].first >= (uintptr_t)base &&
                 regpool_sim_moves[i].first < (uintptr_t)base + len
             ? 1u
             : 0u;
  return n;
}

/* The latest policy recorded for a range starting at `base`, or NULL. */
static inline const regpool_sim_mbind_t *
regpool_sim_mbind_at(const void *base) {
  for (unsigned i = regpool_sim_nmbinds; i-- > 0;) {
    if (regpool_sim_mbinds[i].base == (uintptr_t)base)
      return &regpool_sim_mbinds[i];
  }
  return NULL;
}

/* What every policy the pool sets must satisfy: a preference or an
 * interleave, never a policy that confines the range to its nodes (a fault
 * such a range's nodes cannot back is not reported to the process); set on
 * a mapped range none of whose pages is resident yet (a policy governs only
 * later faults, so one set after population places nothing), with no
 * MPOL_MF_* flag (there is nothing resident to move, and a preference must
 * not fail a mapping), and with a one-word mask that names only declared
 * nodes, at least one, all within the maxnode - 1 bits the kernel reads —
 * and no bit past the word, which the kernel would read from beyond the
 * mask. */
static inline bool regpool_sim_policy_ok(const regpool_sim_mbind_t *r) {
  int n = regpool_sim_nodes;
  unsigned long declared = n >= 64 ? ~0ul : (1ul << n) - 1;
  return r != NULL &&
         (r->mode == REGPOOL_SIM_MPOL_PREFERRED ||
          r->mode == REGPOOL_SIM_MPOL_INTERLEAVE) &&
         r->mapped && !r->resident && r->flags == 0 &&
         r->maxnode > (unsigned long)n &&
         r->maxnode <= 8 * sizeof(unsigned long) + 1 && r->mask != 0 &&
         (r->mask & ~declared) == 0;
}

/* Whether every logged policy satisfies regpool_sim_policy_ok. */
static inline bool regpool_sim_all_policies_ok(void) {
  for (unsigned i = 0; i < regpool_sim_nmbinds; i++) {
    if (!regpool_sim_policy_ok(&regpool_sim_mbinds[i]))
      return false;
  }
  return regpool_sim_nmbinds ==
         atomic_load_explicit(&regpool_sim_mbind_calls, memory_order_relaxed);
}

/* Whether the pool asked the declared machine for each kind of fact it
 * decides on: the calling thread's node, the machine's availability and a
 * node's. */
static inline bool regpool_sim_consulted(void) {
  unsigned getcpu =
      atomic_load_explicit(&regpool_sim_getcpu_calls, memory_order_relaxed);
  unsigned machine =
      atomic_load_explicit(&regpool_sim_machine_reads, memory_order_relaxed);
  unsigned node =
      atomic_load_explicit(&regpool_sim_node_reads, memory_order_relaxed);
  return getcpu > 0 && machine > 0 && node > 0;
}

/* For [base, base + len): whether every page is mapped (*mapped), whether
 * any is resident (*any) and whether all are (*all). */
static inline void regpool_sim_probe(uintptr_t base, unsigned long len,
                                     bool *mapped, bool *any, bool *all) {
  unsigned long page = (unsigned long)sysconf(_SC_PAGESIZE);
  unsigned char vec[4096];
  *mapped = true;
  *any = false;
  *all = true;
  for (unsigned long off = 0; off < len; off += sizeof vec * page) {
    unsigned long chunk =
        len - off < sizeof vec * page ? len - off : sizeof vec * page;
    if (mincore((void *)(base + off), chunk, vec) != 0) {
      *mapped = false;
      *all = false;
      return;
    }
    for (unsigned long i = 0; i < (chunk + page - 1) / page; i++) {
      if (vec[i] & 1)
        *any = true;
      else
        *all = false;
    }
  }
}

/* The model's record of the range whose latest policy holds `addr` and
 * prefers one node, made on first use; NULL when there is no such policy.
 * Caller holds the lock. */
static inline regpool_sim_range_t *regpool_sim_range_of(uintptr_t addr) {
  unsigned long page = (unsigned long)sysconf(_SC_PAGESIZE);
  for (unsigned i = regpool_sim_nmbinds; i-- > 0;) {
    const regpool_sim_mbind_t *r = &regpool_sim_mbinds[i];
    if (addr < r->base || addr >= r->base + r->len)
      continue;
    if (r->mode != REGPOOL_SIM_MPOL_PREFERRED || r->mask == 0 ||
        (r->mask & (r->mask - 1)) != 0)
      return NULL;
    for (unsigned k = regpool_sim_nranges; k-- > 0;) {
      if (regpool_sim_ranges[k].policy == i)
        return &regpool_sim_ranges[k];
    }
    if (regpool_sim_nranges == REGPOOL_SIM_MAX_RANGES)
      abort();
    regpool_sim_range_t *g = &regpool_sim_ranges[regpool_sim_nranges++];
    g->policy = i;
    g->base = r->base;
    g->pages = r->len / page;
    g->home = __builtin_ctzl(r->mask);
    g->at = calloc(g->pages, 1);
    if (g->at == NULL)
      abort();
    return g;
  }
  return NULL;
}

/* The node page `i` of `g` is on; negative when it is on none. */
static inline int regpool_sim_node_at(const regpool_sim_range_t *g, size_t i) {
  unsigned at = g->at[i] & REGPOOL_SIM_AT_NODE;
  return at == REGPOOL_SIM_AT_NONE ? -EFAULT : (int)at - 1;
}

/* Give page `i` of `g` its place if it has none: its first touch.  Caller
 * holds the lock. */
static inline void regpool_sim_touch_page(regpool_sim_range_t *g, size_t i) {
  if (g->at[i] != 0)
    return;
  if (regpool_sim_none_left != 0) {
    regpool_sim_none_left--;
    regpool_sim_unbacked++;
    g->at[i] = REGPOOL_SIM_AT_NONE;
    return;
  }
  int node = g->home;
  size_t nth = regpool_sim_touched++;
  bool stray = regpool_sim_held[node] >= regpool_sim_touch_room[node];
  if (regpool_sim_stray_left != 0 && nth >= regpool_sim_stray_skip &&
      (nth - regpool_sim_stray_skip) % regpool_sim_stray_every == 0) {
    regpool_sim_stray_left--;
    stray = true;
  }
  unsigned char at = 0;
  if (stray && regpool_sim_nodes > 1) {
    node = (g->home + 1) % regpool_sim_nodes;
    size_t made = ++regpool_sim_strays_made;
    size_t since = made >= regpool_sim_busy_first
                       ? made - regpool_sim_busy_first
                       : SIZE_MAX;
    if (since != SIZE_MAX && regpool_sim_busy_period != 0)
      since %= regpool_sim_busy_period;
    if ((regpool_sim_busy_run != 0 && since < regpool_sim_busy_run) ||
        (regpool_sim_busy_every != 0 && made % regpool_sim_busy_every == 0))
      at = (unsigned char)(REGPOOL_SIM_AT_BUSY |
                           (regpool_sim_busy_stuck ? REGPOOL_SIM_AT_STUCK : 0));
    if (++regpool_sim_off_home > regpool_sim_off_home_max)
      regpool_sim_off_home_max = regpool_sim_off_home;
  }
  regpool_sim_held[node]++;
  g->at[i] = (unsigned char)(at | (unsigned)(node + 1));
}

/* Page `i` of `g`, populated and on no node, is populated again.  Caller
 * holds the lock. */
static inline void regpool_sim_refill_page(regpool_sim_range_t *g, size_t i) {
  regpool_sim_refills++;
  if (regpool_sim_refill == REGPOOL_SIM_REFILL_NONE)
    return;
  unsigned split = g->at[i] & REGPOOL_SIM_AT_SPLIT;
  regpool_sim_unbacked--;
  g->at[i] = 0;
  if (regpool_sim_refill == REGPOOL_SIM_REFILL_HOME) {
    regpool_sim_held[g->home]++;
    g->at[i] = (unsigned char)(g->home + 1);
  } else {
    regpool_sim_touch_page(g, i);
  }
  regpool_sim_came_home +=
      split != 0 && regpool_sim_node_at(g, i) == g->home ? 1u : 0u;
  g->at[i] |= (unsigned char)split;
}

/* Tell the model that [addr, addr + len) was just populated: its pages take
 * their places now rather than when they are first asked about, and one that
 * is on no node takes one again. */
static inline void regpool_sim_touch(const void *addr, size_t len) {
  unsigned long page = (unsigned long)sysconf(_SC_PAGESIZE);
  pthread_mutex_lock(&regpool_sim_mbind_lock);
  regpool_sim_range_t *g = regpool_sim_range_of((uintptr_t)addr);
  if (g != NULL) {
    size_t first = ((uintptr_t)addr - g->base) / page;
    for (size_t i = first; i < first + len / page && i < g->pages; i++) {
      if ((g->at[i] & REGPOOL_SIM_AT_NODE) == REGPOOL_SIM_AT_NONE)
        regpool_sim_refill_page(g, i);
      else
        regpool_sim_touch_page(g, i);
    }
  }
  pthread_mutex_unlock(&regpool_sim_mbind_lock);
}

/* Tell the model that the range at `addr` was unmapped: its pages are on no
 * node any more. */
static inline void regpool_sim_forget(const void *addr) {
  pthread_mutex_lock(&regpool_sim_mbind_lock);
  for (unsigned k = regpool_sim_nranges; k-- > 0;) {
    regpool_sim_range_t *g = &regpool_sim_ranges[k];
    if (g->base != (uintptr_t)addr || g->at == NULL)
      continue;
    for (size_t i = 0; i < g->pages; i++) {
      int node = regpool_sim_node_at(g, i);
      if ((g->at[i] & REGPOOL_SIM_AT_NODE) == REGPOOL_SIM_AT_NONE)
        regpool_sim_unbacked--;
      if (node < 0) {
        g->at[i] = 0;
        continue;
      }
      regpool_sim_held[node]--;
      if (node != g->home)
        regpool_sim_off_home--;
      g->at[i] = 0;
    }
    break;
  }
  pthread_mutex_unlock(&regpool_sim_mbind_lock);
}

/* Answer a move_pages call from the model.  Caller holds the lock. */
static inline long regpool_sim_move_pages(long pid, unsigned long count,
                                          void **pages, const int *nodes,
                                          int *status, unsigned long flags) {
  unsigned long page = (unsigned long)sysconf(_SC_PAGESIZE);
  regpool_sim_move_t call = {0};
  call.move = nodes != NULL;
  call.pid = pid;
  call.count = count;
  call.flags = flags;
  call.pages = pages;
  call.home = -1;
  call.target = call.move && count != 0 ? nodes[0] : -1;
  call.one_node = true;
  call.ordered = true;
  call.resident = true;
  call.in_range = true;
  regpool_sim_range_t *g = NULL;
  if (count != 0) {
    call.first = (uintptr_t)pages[0];
    call.last = (uintptr_t)pages[count - 1];
    g = regpool_sim_range_of(call.first);
    if (g != NULL)
      call.home = g->home;
  }
  for (unsigned long i = 0; i < count; i++) {
    uintptr_t a = (uintptr_t)pages[i];
    if (a % page != 0 || (i != 0 && a <= (uintptr_t)pages[i - 1]))
      call.ordered = false;
    if (call.move && nodes[i] != call.target)
      call.one_node = false;
    if (g == NULL || a < g->base || (a - g->base) / page >= g->pages) {
      call.in_range = false;
      continue;
    }
    unsigned char vec;
    if (mincore((void *)a, page, &vec) != 0 || (vec & 1) == 0)
      call.resident = false;
    if (!call.move)
      regpool_sim_touch_page(g, (a - g->base) / page);
    int at = regpool_sim_node_at(g, (a - g->base) / page);
    if (at >= 0 && at != g->home)
      call.strays++;
  }
  bool refused =
      regpool_sim_refused_errno != 0 &&
      regpool_sim_moving_calls >= regpool_sim_refused_after &&
      (call.move ||
       (regpool_sim_refused_queries &&
        (regpool_sim_refused_recheck || !regpool_sim_asks_after_move)));
  regpool_sim_asks_after_move = call.move && !refused;
  if (call.move && !refused)
    regpool_sim_moving_calls++;
  if (refused) {
    call.result = -1;
    call.err = regpool_sim_refused_errno;
  } else if (!call.in_range) {
    call.result = -1;
    call.err = EFAULT;
  } else if (!call.move) {
    for (unsigned long i = 0; i < count; i++) {
      uintptr_t a = (uintptr_t)pages[i];
      status[i] = regpool_sim_node_at(g, (a - g->base) / page);
    }
  } else if (regpool_sim_next_move_errno != 0) {
    call.result = -1;
    call.err = regpool_sim_next_move_errno;
    regpool_sim_next_move_errno = 0;
  } else {
    unsigned long i = 0;
    bool full = false;
    size_t quota = regpool_sim_quota;
    if (quota != 0 && regpool_sim_quota_period != 0 &&
        regpool_sim_quota_calls++ % regpool_sim_quota_period != 0)
      quota = 0;
    bool limited = regpool_sim_quota != 0;
    uintptr_t split = 0; /* the chunk the call is splitting */
    for (; i < count; i++) {
      unsigned char *at = &g->at[((uintptr_t)pages[i] - g->base) / page];
      int from = regpool_sim_node_at(g, ((uintptr_t)pages[i] - g->base) / page);
      if (from == call.target || from < 0)
        continue;
      uintptr_t chunk = (uintptr_t)pages[i] & ~(((uintptr_t)2 << 20) - 1);
      if (chunk == split) {
        regpool_sim_held[from]--;
        regpool_sim_off_home--;
        regpool_sim_unbacked++;
        *at = REGPOOL_SIM_AT_NONE | REGPOOL_SIM_AT_SPLIT;
        continue;
      }
      if (regpool_sim_split_left != 0 && (*at & REGPOOL_SIM_AT_SPLIT) == 0) {
        regpool_sim_split_left--;
        split = chunk;
        *at |= REGPOOL_SIM_AT_SPLIT;
        if (regpool_sim_held[call.target] >=
            regpool_sim_total_room[call.target])
          continue;
      }
      if ((*at & REGPOOL_SIM_AT_BUSY) != 0) {
        if ((*at & REGPOOL_SIM_AT_STUCK) == 0)
          *at &= (unsigned char)~REGPOOL_SIM_AT_BUSY;
        if (regpool_sim_busy_abandons)
          break;
        continue;
      }
      if (regpool_sim_held[call.target] >=
              regpool_sim_total_room[call.target] ||
          (limited && call.moved >= quota)) {
        full = true;
        if (regpool_sim_full == REGPOOL_SIM_FULL_ENOMEM)
          call.err = ENOMEM;
        break;
      }
      regpool_sim_held[from]--;
      regpool_sim_held[call.target]++;
      if (from != g->home && call.target == g->home)
        regpool_sim_off_home--;
      else if (from == g->home)
        regpool_sim_off_home++;
      *at = (unsigned char)(call.target + 1);
      call.moved++;
    }
    unsigned long left = 0;
    for (unsigned long k = i < count ? i : 0; k < count; k++) {
      int at = regpool_sim_node_at(g, ((uintptr_t)pages[k] - g->base) / page);
      left += at >= 0 && at != call.target ? 1u : 0u;
    }
    call.result = call.err != 0 ? -1 : (long)left;
    for (unsigned long k = 0; k < count && call.err == 0; k++)
      status[k] = call.target;
    if (full && regpool_sim_full != REGPOOL_SIM_FULL_ENOMEM) {
      /* The pages from where the call ran out, as the form reports them. */
      bool quiet = regpool_sim_full == REGPOOL_SIM_FULL_QUIET;
      for (unsigned long k = i; k < count; k++) {
        uintptr_t a = (uintptr_t)pages[k];
        if (quiet)
          status[k] = a % ((uintptr_t)2 << 20) == 0 ? -EBUSY : -EFAULT;
        else if ((k - i) % 4 == 0)
          status[k] = -EBUSY;
      }
      if (quiet)
        call.result = 0;
    }
  }
  atomic_fetch_add_explicit(&regpool_sim_move_calls, 1u, memory_order_relaxed);
  if (regpool_sim_move_pages_hook != NULL)
    regpool_sim_move_pages_hook(&call);
  call.pages = NULL;
  if (regpool_sim_nmoves < REGPOOL_SIM_MAX_MOVES)
    regpool_sim_moves[regpool_sim_nmoves++] = call;
  if (call.result < 0)
    errno = call.err;
  return call.result;
}

static inline int regpool_sim_node_of_thread(void) {
  return regpool_sim_thread_node >= 0 ? regpool_sim_thread_node : 0;
}

/* The CPU that stands for the calling thread's node in this declaration. */
static inline int regpool_sim_cpu_of_thread(void) {
  return REGPOOL_SIM_CPU_BASE +
         (int)regpool_sim_declarations * REGPOOL_SIM_MAX_NODES +
         regpool_sim_node_of_thread();
}

long __real_syscall(long nr, ...);
int __real_sched_getcpu(void);
FILE *__real_fopen(const char *path, const char *mode);

long __wrap_syscall(long nr, ...) {
  va_list ap;
  va_start(ap, nr);
  long a0 = va_arg(ap, long), a1 = va_arg(ap, long), a2 = va_arg(ap, long);
  long a3 = va_arg(ap, long), a4 = va_arg(ap, long), a5 = va_arg(ap, long);
  va_end(ap);
  if (regpool_sim_nodes > 0) {
    if (nr == SYS_getcpu) {
      atomic_fetch_add_explicit(&regpool_sim_getcpu_calls, 1u,
                                memory_order_relaxed);
      unsigned *cpu = (unsigned *)a0, *node = (unsigned *)a1;
      if (cpu != NULL)
        *cpu = (unsigned)regpool_sim_cpu_of_thread();
      if (node != NULL)
        *node = (unsigned)regpool_sim_node_of_thread();
      return 0;
    }
    if (nr == SYS_mbind) {
      pthread_mutex_lock(&regpool_sim_mbind_lock);
      atomic_fetch_add_explicit(&regpool_sim_mbind_calls, 1u,
                                memory_order_relaxed);
      if (regpool_sim_nmbinds < REGPOOL_SIM_MAX_MBINDS) {
        regpool_sim_mbind_t *r = &regpool_sim_mbinds[regpool_sim_nmbinds++];
        r->base = (uintptr_t)a0;
        r->len = (unsigned long)a1;
        r->mode = (int)a2;
        r->mask = a3 != 0 ? *(const unsigned long *)a3 : 0;
        r->maxnode = (unsigned long)a4;
        r->flags = (unsigned long)a5;
        bool all;
        regpool_sim_probe(r->base, r->len, &r->mapped, &r->resident, &all);
      }
      pthread_mutex_unlock(&regpool_sim_mbind_lock);
      return 0;
    }
    if (nr == SYS_move_pages) {
      if (regpool_sim_move_pages_enter != NULL && a1 != 0)
        regpool_sim_move_pages_enter(a3 != 0, (uintptr_t)*(void **)a2);
      pthread_mutex_lock(&regpool_sim_mbind_lock);
      long rc =
          regpool_sim_move_pages(a0, (unsigned long)a1, (void **)a2,
                                 (const int *)a3, (int *)a4, (unsigned long)a5);
      int err = errno;
      pthread_mutex_unlock(&regpool_sim_mbind_lock);
      errno = err;
      return rc;
    }
  }
  return __real_syscall(nr, a0, a1, a2, a3, a4, a5);
}

int __wrap_sched_getcpu(void) {
  if (regpool_sim_nodes > 0)
    return regpool_sim_cpu_of_thread();
  return __real_sched_getcpu();
}

/* A read-only stream over `text`, which must outlive the stream. */
static inline FILE *regpool_sim_stream(const char *text) {
  return fmemopen((void *)text, strlen(text), "r");
}

FILE *__wrap_fopen(const char *path, const char *mode) {
  if (regpool_sim_nodes <= 0 || path == NULL)
    return __real_fopen(path, mode);
  bool own = regpool_sim_after_machine_read;
  regpool_sim_after_machine_read = false;
  if (strcmp(path, "/proc/meminfo") == 0) {
    atomic_fetch_add_explicit(&regpool_sim_machine_reads, 1u,
                              memory_order_relaxed);
    static __thread char machine[64];
    snprintf(machine, sizeof machine, "MemAvailable:   %zu kB\n",
             regpool_sim_machine_avail >> 10);
    regpool_sim_after_machine_read = true;
    return regpool_sim_stream(machine);
  }
  static const char thp_dir[] = "/sys/kernel/mm/transparent_hugepage/";
  if (strncmp(path, thp_dir, sizeof thp_dir - 1) == 0) {
    static __thread char thp[64];
    const char *file = path + sizeof thp_dir - 1;
    if (regpool_sim_huge_setting == NULL) {
      errno = ENOENT;
      return NULL;
    }
    if (strcmp(file, "enabled") == 0)
      snprintf(thp, sizeof thp, "%s\n", regpool_sim_huge_setting);
    else
      snprintf(thp, sizeof thp, "%zu\n", regpool_sim_huge_bytes);
    return regpool_sim_stream(thp);
  }
  if (strcmp(path, "/proc/buddyinfo") == 0) {
    static __thread char list[REGPOOL_SIM_MAX_NODES * 256 + 1];
    atomic_fetch_add_explicit(&regpool_sim_buddy_reads, 1u,
                              memory_order_relaxed);
    if (regpool_sim_buddy_hidden) {
      errno = EACCES;
      return NULL;
    }
    size_t at = 0;
    for (int i = 0; i < regpool_sim_nodes; i++)
      at += (size_t)snprintf(
          list + at, sizeof list - at,
          "Node %d, zone    DMA32      9      9      9      9      9      9"
          "      9      9      9   9999   9999 \n"
          "Node %d, zone   Normal   7777   7777   7777   7777   7777   7777"
          "   7777   7777   7777 %6zu      0 \n",
          i, i,
          atomic_load_explicit(&regpool_sim_huge_free[i],
                               memory_order_relaxed));
    return regpool_sim_stream(list);
  }
  static const char node_dir[] = "/sys/devices/system/node/node";
  if (strncmp(path, node_dir, sizeof node_dir - 1) != 0)
    return __real_fopen(path, mode);
  char *file = NULL;
  long n = strtol(path + sizeof node_dir - 1, &file, 10);
  if (file == path + sizeof node_dir - 1 || *file != '/')
    return __real_fopen(path, mode);
  file++;
  bool meminfo = strcmp(file, "meminfo") == 0;
  if (meminfo && n >= 0 && n < regpool_sim_nodes) {
    atomic_fetch_add_explicit(&regpool_sim_node_reads, 1u,
                              memory_order_relaxed);
    atomic_fetch_add_explicit(&regpool_sim_reads_of[n], 1u,
                              memory_order_relaxed);
    if (regpool_sim_node_read_hook != NULL)
      regpool_sim_node_read_hook((int)n);
  }
  if (n < 0 || n >= regpool_sim_nodes || !meminfo ||
      regpool_sim_avail[n] == REGPOOL_SIM_UNKNOWN) {
    errno = ENOENT;
    return NULL;
  }
  size_t bytes;
  static __thread char node[320];
  if (regpool_sim_avail[n] == REGPOOL_SIM_FREE) {
    snprintf(node, sizeof node,
             "Node %ld MemFree: %zu kB\n"
             "Node %ld Active(file): %zu kB\n"
             "Node %ld Inactive(file): %zu kB\n"
             "Node %ld Dirty: %zu kB\n"
             "Node %ld Writeback: %zu kB\n",
             n, regpool_sim_node_free[n] >> 10, n,
             regpool_sim_node_active[n] >> 10, n,
             regpool_sim_node_inactive[n] >> 10, n,
             regpool_sim_node_dirty[n] >> 10, n,
             regpool_sim_node_writeback[n] >> 10);
    return regpool_sim_stream(node);
  } else {
    bytes = own ? 0 : REGPOOL_SIM_SELF_FULL_OTHER;
    if (own)
      atomic_fetch_add_explicit(&regpool_sim_self_reads[n], 1u,
                                memory_order_relaxed);
    else
      atomic_fetch_add_explicit(&regpool_sim_other_reads[n], 1u,
                                memory_order_relaxed);
  }
  snprintf(node, sizeof node, "Node %ld MemFree: %zu kB\n", n, bytes >> 10);
  return regpool_sim_stream(node);
}

#endif /* REGPOOL_NUMA_SIM_H */
