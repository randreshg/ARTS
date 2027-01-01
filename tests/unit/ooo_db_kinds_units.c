/* SPDX-License-Identifier: Apache-2.0
 *
 * The out-of-order engine's data-block kinds at a block's home, through the
 * engine's, the route table's and the destroy round's own sources.
 *
 * A message, a home-rank acquire or a home-rank destroy that finds no live
 * block at the block's home enters the engine as one of five kinds (a packet,
 * a read, an acquire, a destroy, the landing of a block an offered EDT writes)
 * and parks on its name's route slot.  The
 * engine runs a parked node exactly once, on the block the slot holds when the
 * node is taken, while that block is live: installed, its home stored and
 * tagged with its name, the engine's pin held across the run.  A node that
 * meets a block installed and not yet live parks and runs once the home is
 * stored: of a parker and an install, either the install's drain takes the
 * node, or the parker's re-read after its push sees the home stored and drains
 * it itself.  A node of another name left on a slot that changed hands follows
 * its own name and never runs on the slot's block.  Every pin the engine takes
 * is released, and a node is freed by the thread that runs it.
 *
 * From the home's retire to its destroy round's end the block stays the value
 * of its slot under its window tag, which equals no key.  A read that meets it
 * is answered GONE from its copy; any other kind parks there and its own
 * re-read leaves it parked.  The round's end takes the block out of its slot
 * and returns the key, re-drives the chain (each node follows its name to a
 * reservation of its own), and only then gives the name; a node parked on such
 * a reservation runs on the name's next block once that is installed.
 *
 * Every interleaving is forced at hold points, never by a timer: a thread runs
 * to its next hold point and waits there until the test lets it go on, each
 * wait bounded and failing with its own line.  The hold points are the
 * engine's between a park's push and its re-read, the route table's around an
 * install's CAS and after a removal's key claim, the round's between its
 * end's removal and its give, and those the test places by wrapping a callee
 * of the sources it compiles: before and after an entry's lookup (its key
 * checked, then its value loaded), after a re-read's value load, before a
 * park's push (its decision taken), before an install's drain (its home
 * stored) and before a removal's re-drive (the value emptied, the key
 * returned).  A
 * reference of the slots, of each block's tag, home and references, and of
 * each node's place and fate, written from the rules above, predicts every
 * step and is compared with the route table after it.
 *
 * PURE test: no arts_rt, no ports.  A scenario named on the command line runs
 * alone.
 */
#include <stddef.h>
#include <stdint.h>

/* The hold points, one bit each. */
enum kinds_site {
  KS_LOOKED = 1u << 0,         /* an engine entry's value load */
  KS_PARKED = 1u << 1,         /* a park's push, before its re-read */
  KS_RELOADED = 1u << 2,       /* a re-read's value load */
  KS_BEFORE_CAS = 1u << 3,     /* an install's reservation, before its CAS */
  KS_AFTER_CAS = 1u << 4,      /* an install's CAS, before its home store */
  KS_BEFORE_DRAIN = 1u << 5,   /* an install's home store, before its drain */
  KS_BEFORE_REDRIVE = 1u << 6, /* a removal's emptied slot, before re-drive */
  KS_END_BETWEEN = 1u << 7,    /* a round's end, re-driven, name not given */
  KS_BEFORE_LOOK = 1u << 8, /* an engine entry's key check, before its load */
  KS_BEFORE_PUSH = 1u << 9, /* a park's decision, before its push */
};
struct arts_route_item_s;
struct arts_db_s;
static void kinds_point(unsigned int site);
static void kinds_after_park(struct arts_route_item_s *slot);
static void kinds_retire_claim(uint64_t key);
static void kinds_round_point(int site, struct arts_db_s *db);
#define OOO_AFTER_PARK(slot) kinds_after_park(slot)
#define ROUTE_TABLE_BEFORE_INSTALL_CAS(key)                                    \
  ((void)(key), kinds_point(KS_BEFORE_CAS))
#define ROUTE_TABLE_AFTER_INSTALL_CAS(key)                                     \
  ((void)(key), kinds_point(KS_AFTER_CAS))
#define ROUTE_TABLE_AFTER_RETIRE_CLAIM(key) kinds_retire_claim((uint64_t)(key))
#define ARTS_DB_DESTROY_POINT(site, db) kinds_round_point((int)(site), (db))

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "gas/guid.c"
#include "utils/shared.c"

/* Every header the engine includes, first, so that the value load's wrapper
 * renames the engine's own calls alone. */
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/counter/Preamble.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/event.h"
#include "arts/gas/db_names.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/transport/protocol.h"
#include "arts/utils/lockfree_lifo.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

static arts_shared_ptr_t kinds_load(_Atomic(arts_shared_slot_t) *slot);
static void kinds_push(arts_lf_stack_t *s, arts_lf_link_t *n);
#define arts_shared_slot_load kinds_load
#define arts_lf_stack_push kinds_push
#include "ooo.c"
#undef arts_shared_slot_load
#undef arts_lf_stack_push

static void kinds_drain_on(struct arts_route_item_s *slot,
                           arts_shared_ptr_t installed);
static void kinds_redrive(struct arts_route_item_s *slot);
#define arts_ooo_drain_on kinds_drain_on
#define arts_ooo_redrive_all kinds_redrive
#include "gas/route_table.c"
#undef arts_ooo_drain_on
#undef arts_ooo_redrive_all

#include "coherence/destroy.c"

#include "route_install_test.h"

/* ---- the runtime's environment ---- */

unsigned int arts_global_rank_id = 0u;
unsigned int arts_global_rank_count = 1u;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;

#include "counter_stubs.h"

#ifdef ARTS_DEBUG_INJECTION
void arts_sched_fuzz_point(void) {}
#endif

static const char *g_scenario = "setup";
static char g_order[96];
static char g_step[200];

static void failf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void failf(const char *fmt, ...) {
  char m[768];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m, sizeof(m), fmt, ap);
  va_end(ap);
  printf("FAIL ooo_db_kinds_units: %s%s%s%s: %s: %s\n", g_scenario,
         g_order[0] ? " [" : "", g_order, g_order[0] ? "]" : "", g_step, m);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL ooo_db_kinds_units: %s: %s: the runtime ended the run (status "
         "%d)\n",
         g_scenario, g_step, rc);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

/* The runtime's allocations not yet freed. */
static _Atomic(long) g_live_allocs;
void *arts_malloc(size_t n) {
  (void)atomic_fetch_add_explicit(&g_live_allocs, 1, memory_order_relaxed);
  return malloc(n);
}
void *arts_calloc(size_t n, size_t s) {
  (void)atomic_fetch_add_explicit(&g_live_allocs, 1, memory_order_relaxed);
  return calloc(n, s);
}
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    abort();
  }
  memset(p, 0, n * s);
  (void)atomic_fetch_add_explicit(&g_live_allocs, 1, memory_order_relaxed);
  return p;
}
void arts_free(void *p) {
  if (p != NULL) {
    (void)atomic_fetch_sub_explicit(&g_live_allocs, 1, memory_order_relaxed);
  }
  free(p);
}

/* No round here starts a row of an arm. */
unsigned int arts_db_home_open_rows(struct arts_db_s *db) {
  (void)db;
  return 0u;
}

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

#define WAIT_NS (20ull * 1000000000ull)

/* ---- the threads the test drives ---- */

#define ACTORS 4u
#define THREADS (ACTORS + 1u)
#define RUNNER_MAIN 0u
#define AT_RUNNING 0u
#define AT_IDLE (1u << 29)
#define AT_DONE (1u << 30)
/* A bound on the parks of one engine entry: each node an entry's drains move
 * parks once more at most, so an entry past it re-parks a node its own
 * re-read must have left parked. */
#define PARK_BOUND 32u

enum { PH_NONE, PH_LOOKUP, PH_RELOAD };

/* A place a node can be parked: the slot that publishes a name (name >= 0),
 * or one slot by its address. */
struct mref {
  int name;
  arts_route_item_t *ptr;
};

/* The reference's view of a thread's job. */
struct m_actor {
  bool started, done;
  unsigned int key_drained; /* re-reads that drain by the key check alone */
  int pin;                  /* the block its held load pinned, or -1 */
  struct mref slot;
  struct mref push_at; /* where its decision will push, before the push */
  bool push_check;
};

struct actor {
  unsigned int id;
  const char *name;
  pthread_t th;
  void (*job)(struct actor *);
  int node, block;
  _Atomic(unsigned int) mask;
  _Atomic(unsigned int) at;
  _Atomic(int) go;
  _Atomic(int) quit;
  /* The thread's own, read by the test once the thread is held. */
  int load_phase;
  unsigned int parks;
  arts_route_item_t *first_push;
  struct m_actor m;
};

static struct actor g_act[ACTORS];
#define P1 (&g_act[0])
#define P2 (&g_act[1])
#define INST (&g_act[2])
#define ENDER (&g_act[3])
static _Thread_local struct actor *t_actor;
static _Thread_local unsigned int t_main_parks;

static const char *runner_name(unsigned int id) {
  return id == RUNNER_MAIN ? "the test's thread" : g_act[id - 1u].name;
}

static const char *site_name(unsigned int s) {
  switch (s) {
  case KS_LOOKED:
    return "its lookup's load";
  case KS_PARKED:
    return "its push";
  case KS_RELOADED:
    return "its re-read's load";
  case KS_BEFORE_CAS:
    return "the install's reservation";
  case KS_AFTER_CAS:
    return "the install's CAS";
  case KS_BEFORE_DRAIN:
    return "the install's home store";
  case KS_BEFORE_REDRIVE:
    return "the removal's key return";
  case KS_END_BETWEEN:
    return "the round's re-drive, before the give";
  case KS_BEFORE_LOOK:
    return "its key check, before its load";
  case KS_BEFORE_PUSH:
    return "its decision, before its push";
  case AT_DONE:
    return "the end of its job";
  case AT_IDLE:
    return "idle";
  default:
    return "running";
  }
}

static void actor_wait_go(struct actor *a, const char *where) {
  uint64_t t0 = 0u;
  unsigned int spins = 0u;
  while (atomic_load_explicit(&a->go, memory_order_acquire) == 0) {
    if ((++spins & 1023u) == 0u) {
      uint64_t t = now_ns();
      if (t0 == 0u) {
        t0 = t;
      } else if (t - t0 > WAIT_NS) {
        failf("%s was not let go on at %s within the bound", a->name, where);
      }
    }
    sched_yield();
  }
  atomic_store_explicit(&a->go, 0, memory_order_relaxed);
}

static void kinds_point(unsigned int site) {
  struct actor *a = t_actor;
  if (a == NULL) {
    return;
  }
  unsigned int m = atomic_load_explicit(&a->mask, memory_order_relaxed);
  if ((m & site) == 0u) {
    return;
  }
  atomic_store_explicit(&a->mask, m & ~site, memory_order_relaxed);
  atomic_store_explicit(&a->at, site, memory_order_release);
  actor_wait_go(a, site_name(site));
}

static void *actor_main(void *p) {
  struct actor *a = (struct actor *)p;
  t_actor = a;
  arts_thread_info.thread_id = a->id;
  for (;;) {
    actor_wait_go(a, "its next job");
    if (atomic_load_explicit(&a->quit, memory_order_relaxed) != 0) {
      return NULL;
    }
    a->parks = 0u;
    a->first_push = NULL;
    a->load_phase = PH_NONE;
    a->job(a);
    atomic_store_explicit(&a->at, AT_DONE, memory_order_release);
  }
}

static void actor_wait_held(struct actor *a) {
  uint64_t t0 = now_ns();
  unsigned int spins = 0u;
  while (atomic_load_explicit(&a->at, memory_order_acquire) == AT_RUNNING) {
    if ((++spins & 1023u) == 0u && now_ns() - t0 > WAIT_NS) {
      failf("%s reached neither a hold point nor the end of its job within "
            "the bound (it waits on another thread)",
            a->name);
    }
    sched_yield();
  }
}

/* Lets a held or idle thread run on to the first hold point of `mask`, or to
 * the end of its job. */
static void actor_go(struct actor *a, unsigned int mask) {
  atomic_store_explicit(&a->mask, mask, memory_order_relaxed);
  atomic_store_explicit(&a->at, AT_RUNNING, memory_order_relaxed);
  atomic_store_explicit(&a->go, 1, memory_order_release);
  actor_wait_held(a);
}

static void actors_start(void) {
  static const char *const names[ACTORS] = {"parker P1", "parker P2",
                                            "the installer", "the ender"};
  for (unsigned int i = 0; i < ACTORS; i++) {
    struct actor *a = &g_act[i];
    a->id = i + 1u;
    a->name = names[i];
    atomic_store_explicit(&a->mask, 0u, memory_order_relaxed);
    atomic_store_explicit(&a->at, AT_IDLE, memory_order_relaxed);
    atomic_store_explicit(&a->go, 0, memory_order_relaxed);
    atomic_store_explicit(&a->quit, 0, memory_order_relaxed);
    if (pthread_create(&a->th, NULL, actor_main, a) != 0) {
      failf("no thread for %s", a->name);
    }
  }
}

static void actors_stop(void) {
  for (unsigned int i = 0; i < ACTORS; i++) {
    struct actor *a = &g_act[i];
    unsigned int at = atomic_load_explicit(&a->at, memory_order_acquire);
    if (at != AT_IDLE && at != AT_DONE) {
      failf("%s is held at %s at the scenario's end", a->name, site_name(at));
    }
    atomic_store_explicit(&a->quit, 1, memory_order_relaxed);
    atomic_store_explicit(&a->go, 1, memory_order_release);
    (void)pthread_join(a->th, NULL);
  }
}

/* ---- the reference ---- */

#define MAX_NAMES 4
#define MAX_BLOCKS 6
#define MAX_NODES 12
#define KINDS_CLASS 1u

enum m_tag { T_NAME, T_WINDOW, T_ZERO };
enum m_nst { MN_UNSENT, MN_PARKED, MN_TAKEN, MN_RAN, MN_GONE };
enum on_run { RUN_RECORD, RUN_ROUND_OPEN, RUN_ROUND_END };

struct m_name {
  arts_guid_t g;
  bool published;
  arts_route_item_t *slot; /* bound from the table after each step */
  int block;
  int gives;
};

struct m_block {
  int name;
  struct arts_db_s *db;
  arts_shared_ptr_t cb;
  arts_shared_ptr_t keeper;
  enum m_tag tag;
  bool in_slot, home, installed, released, deleted;
  arts_route_item_t *slot, *old_slot;
  int holders; /* the counts the scenario and the runtime's frames hold */
  int pins;    /* the engine's pins held by held threads */
  int units;
};

/* A packet's copy: its header and the node it is. */
struct kinds_packet {
  struct arts_msg_header_s header;
  uint32_t id;
  uint32_t pad;
};

struct m_node {
  unsigned int id;
  ooo_kind_t kind;
  int name;
  enum on_run on_run;
  enum m_nst st;
  struct mref loc;
  unsigned int seq;
  int ran_block;
  unsigned int by;
  int64_t expect_refs;
  union {
    struct kinds_packet pk;
    struct arts_ooo_args_db_acquire_s acq;
    struct arts_db_destroy_args_s des;
  } args;
};

static struct {
  struct m_name names[MAX_NAMES];
  int nnames;
  struct m_block blocks[MAX_BLOCKS];
  int nblocks;
  struct m_node nodes[MAX_NODES];
  int nnodes;
  unsigned int seq;
  uint64_t rounds_started;
  int64_t rounds_open;
  int end_read_block, end_read_node;
} M;

/* What the sources did, per node, name and block. */
struct rec {
  _Atomic(int) runs, gone;
  _Atomic(uintptr_t) on;
  _Atomic(unsigned int) by, gone_by;
};
static struct rec g_rec[MAX_NODES];
static _Atomic(int) g_gives[MAX_NAMES];
static int g_step_gives[MAX_NAMES];
static _Atomic(int) g_deleted[MAX_BLOCKS];
static _Atomic(int) g_end_read; /* the node the round's end sends, or -1 */
static _Atomic(int) g_end_read_block;
#ifdef ARTS_DEBUG_LANDING_BALANCE
static uint64_t g_rounds_base;
static int64_t g_open_base;
#endif
static long g_alloc_base;
static uint64_t g_name_slot = 16u;

static const char *kind_name(ooo_kind_t k) {
  switch (k) {
  case OOO_DB_PACKET:
    return "packet";
  case OOO_DB_READ:
    return "read";
  case OOO_DB_ACQUIRE:
    return "acquire";
  case OOO_DB_DESTROY:
    return "destroy";
  case OOO_DB_MOVE_LAND:
    return "landing of an offered block";
  default:
    return "a kind of no data block";
  }
}

static int64_t shared_refs(arts_shared_ptr_t cb) {
  return arts_shared_debug_refs(cb);
}
static bool shared_in_slot(arts_shared_ptr_t cb) {
  return atomic_load_explicit(&cb->count, memory_order_relaxed) >=
         SHARED_HOLD / 2;
}

static arts_route_item_t *slot_of(arts_guid_t g) {
  return arts_route_table_search_for_key(arts_get_route_table(g), g);
}

static struct mref ref_name(int name) {
  struct mref r = {name, NULL};
  return r;
}
static struct mref ref_ptr(arts_route_item_t *p) {
  struct mref r = {-1, p};
  return r;
}

static arts_route_item_t *ref_phys(struct mref s) {
  if (s.name >= 0) {
    return M.names[s.name].published ? M.names[s.name].slot : NULL;
  }
  return s.ptr;
}

static bool ref_same(struct mref a, struct mref b) {
  if (a.name >= 0 && a.name == b.name) {
    return true;
  }
  arts_route_item_t *pa = ref_phys(a);
  return pa != NULL && pa == ref_phys(b);
}

static bool m_publishes(struct mref s, int name) {
  const struct m_name *N = &M.names[name];
  if (!N->published) {
    return false;
  }
  if (s.name >= 0) {
    return s.name == name;
  }
  return N->slot != NULL && N->slot == s.ptr;
}

static int m_slot_block(struct mref s) {
  if (s.name >= 0) {
    return M.names[s.name].published ? M.names[s.name].block : -1;
  }
  for (int i = 0; i < M.nnames; i++) {
    if (m_publishes(s, i)) {
      return M.names[i].block;
    }
  }
  return -1;
}

/* A reservation of the name: the slot that publishes it, or a new one. */
static struct mref m_reserve(int name) {
  struct m_name *N = &M.names[name];
  if (!N->published) {
    N->published = true;
    N->slot = NULL;
    N->block = -1;
  }
  return ref_name(name);
}

static struct mref m_norm(struct mref s, int name) {
  if (m_publishes(s, name)) {
    return ref_name(name);
  }
  if (s.name >= 0) {
    if (!M.names[s.name].published || M.names[s.name].slot == NULL) {
      failf("the reference cannot place a node on the slot of %lx",
            (unsigned long)M.names[s.name].g);
    }
    return ref_ptr(M.names[s.name].slot);
  }
  return s;
}

static void m_run(struct m_node *n, int b, unsigned int by, int extra);
static void m_dispatch(struct m_node *n, struct mref s, unsigned int by);
static void m_finish(int b, unsigned int by);

static void m_gone(struct m_node *n, unsigned int by) {
  n->st = MN_GONE;
  n->by = by;
}

/* The nodes on one slot, in the order they were pushed, taken off it. */
static int m_take(struct mref s, int *out) {
  int k = 0;
  for (int i = 0; i < M.nnodes; i++) {
    if (M.nodes[i].st == MN_PARKED && ref_same(M.nodes[i].loc, s)) {
      out[k++] = i;
    }
  }
  for (int i = 1; i < k; i++) {
    for (int j = i; j > 0 && M.nodes[out[j - 1]].seq > M.nodes[out[j]].seq;
         j--) {
      int t = out[j];
      out[j] = out[j - 1];
      out[j - 1] = t;
    }
  }
  for (int i = 0; i < k; i++) {
    M.nodes[out[i]].st = MN_TAKEN;
  }
  return k;
}

static void m_drain(struct mref s, unsigned int by) {
  int list[MAX_NODES];
  int k = m_take(s, list);
  for (int i = 0; i < k; i++) {
    m_dispatch(&M.nodes[list[i]], s, by);
  }
}

/* The re-read after a push: the slot's value and key decide whether the
 * pusher drains the slot itself. */
static void m_rescue(struct m_node *n, struct mref s, unsigned int by) {
  int b = m_slot_block(s);
  bool drain = false;
  if (b >= 0) {
    const struct m_block *B = &M.blocks[b];
    if (B->tag == T_NAME && B->name == n->name) {
      drain = B->home;
    } else {
      drain =
          n->kind == OOO_DB_READ || !(B->tag == T_WINDOW && B->name == n->name);
    }
  }
  if (drain || !m_publishes(s, n->name)) {
    m_drain(s, by);
  }
}

static void m_park(struct m_node *n, struct mref s, unsigned int by,
                   bool rescue) {
  n->st = MN_PARKED;
  n->loc = m_norm(s, n->name);
  n->seq = ++M.seq;
  if (rescue) {
    m_rescue(n, s, by);
  }
}

/* An entry of the engine with a node, at slot s: a slot that no longer
 * publishes the node's name sends it on by its name; a live block of the name
 * runs it under a pin of its own; the name's block in its window answers a
 * read GONE and parks any other kind; an empty slot or a block not yet live
 * parks it. */
static void m_dispatch(struct m_node *n, struct mref s, unsigned int by) {
  for (int guard = 0;; guard++) {
    if (guard > 8) {
      failf("the reference sends node %u on without end", n->id);
    }
    if (!m_publishes(s, n->name)) {
      s = m_reserve(n->name);
      continue;
    }
    int b = m_slot_block(s);
    if (b >= 0) {
      const struct m_block *B = &M.blocks[b];
      if (B->tag == T_WINDOW) {
        if (n->kind == OOO_DB_READ) {
          m_gone(n, by);
          return;
        }
        break;
      }
      if (!B->home) {
        break;
      }
      m_run(n, b, by, 1);
      return;
    }
    break;
  }
  m_park(n, s, by, true);
}

static void m_begin_retire(int b) {
  struct m_block *B = &M.blocks[b];
  B->holders++;
  B->units = 1;
  B->tag = T_WINDOW;
  M.rounds_started++;
  M.rounds_open++;
}

/* The removal of a block from its slot: the value emptied, the tag cleared and
 * the key returned; what is parked there is now on a slot that publishes no
 * name of the reference. */
static void m_end_leave(int b) {
  struct m_block *B = &M.blocks[b];
  struct m_name *N = &M.names[B->name];
  if (!B->in_slot) {
    failf("the reference removes block %d, which is in no slot", b);
  }
  arts_route_item_t *old = B->slot != NULL ? B->slot : N->slot;
  if (old == NULL) {
    failf("the reference lost the slot of block %d", b);
  }
  for (int i = 0; i < M.nnodes; i++) {
    if (M.nodes[i].st == MN_PARKED && M.nodes[i].loc.name == B->name) {
      M.nodes[i].loc = ref_ptr(old);
    }
  }
  N->published = false;
  N->block = -1;
  B->in_slot = false;
  B->tag = T_ZERO;
  B->old_slot = old;
}

/* The removal's re-drive: each node follows its name. */
static void m_end_redrive(int b, unsigned int by) {
  struct m_block *B = &M.blocks[b];
  int list[MAX_NODES];
  int k = m_take(ref_ptr(B->old_slot), list);
  for (int i = 0; i < k; i++) {
    struct m_node *n = &M.nodes[list[i]];
    m_dispatch(n, m_reserve(n->name), by);
  }
  if (M.end_read_block == b) {
    struct m_node *r = &M.nodes[M.end_read_node];
    M.end_read_block = -1;
    m_dispatch(r, m_reserve(r->name), by);
  }
}

static void m_end_give(int b) {
  struct m_block *B = &M.blocks[b];
  B->holders--;
  M.names[B->name].gives++;
  M.rounds_open--;
}

static void m_finish(int b, unsigned int by) {
  struct m_block *B = &M.blocks[b];
  if (B->units <= 0) {
    failf("the reference finishes a unit block %d does not owe", b);
  }
  if (--B->units == 0) {
    m_end_leave(b);
    m_end_redrive(b, by);
    m_end_give(b);
  }
}

static void m_run(struct m_node *n, int b, unsigned int by, int extra) {
  struct m_block *B = &M.blocks[b];
  n->st = MN_RAN;
  n->ran_block = b;
  n->by = by;
  n->expect_refs = B->holders + B->pins + extra;
  if (n->kind == OOO_DB_DESTROY && n->on_run != RUN_RECORD) {
    m_begin_retire(b);
    if (n->on_run == RUN_ROUND_OPEN) {
      B->units++;
    }
    m_finish(b, by);
  }
}

/* The install's own steps: its reservation (with the arrival's own
 * reference), its CAS (the install's reference to the slot), its home store,
 * and its drain, which runs each node of the name on the block while it is
 * live and sends every other node through the engine. */
static void mi_reserve(int b) {
  M.blocks[b].holders++;
  (void)m_reserve(M.blocks[b].name);
}
static void mi_cas(int b) {
  struct m_block *B = &M.blocks[b];
  struct m_name *N = &M.names[B->name];
  N->block = b;
  B->in_slot = true;
  B->installed = true;
  B->holders--;
  B->slot = N->slot;
}
static void mi_home(int b) { M.blocks[b].home = true; }
static void mi_drain(int b, unsigned int by) {
  struct m_block *B = &M.blocks[b];
  struct mref s = B->slot != NULL ? ref_ptr(B->slot) : ref_name(B->name);
  int list[MAX_NODES];
  int k = m_take(s, list);
  for (int i = 0; i < k; i++) {
    struct m_node *n = &M.nodes[list[i]];
    if (n->name == B->name && B->tag == T_NAME && B->home) {
      m_run(n, b, by, 0);
    } else {
      m_dispatch(n, s, by);
    }
  }
  B->holders--;
}

/* ---- the stages of the threads' jobs, as the reference predicts them ---- */

/* An entry's key check: the slot that publishes its name, reserved if none
 * does. */
static void m_pk(struct actor *a) {
  struct m_node *n = &M.nodes[a->node];
  a->m.slot = m_reserve(n->name);
  a->m.pin = -1;
}

/* The entry's value load from the slot its key check passed on, the block it
 * finds there pinned. */
static void m_plv(struct actor *a) {
  a->m.pin = m_slot_block(a->m.slot);
  if (a->m.pin >= 0) {
    M.blocks[a->m.pin].pins++;
  }
}

static void m_pl(struct actor *a) {
  m_pk(a);
  m_plv(a);
}

static void m_push_own(struct actor *a, struct mref s) {
  struct m_node *n = &M.nodes[a->node];
  m_park(n, s, a->id, false);
  a->m.slot = s;
  a->m.push_check = true;
}

/* The lookup's decision, on the block it pinned as that block is now: the
 * node runs, is answered GONE, or is to be pushed onto a slot (push_at), the
 * one the entry holds when it decides.  True when the job ends here. */
static bool m_decide(struct actor *a) {
  struct m_node *n = &M.nodes[a->node];
  int b = a->m.pin;
  a->m.pin = -1;
  a->m.push_at = a->m.slot;
  if (b < 0) {
    return false;
  }
  struct m_block *B = &M.blocks[b];
  bool ours = B->tag == T_NAME && B->name == n->name;
  bool window = B->tag == T_WINDOW && B->name == n->name;
  if (ours && B->home) {
    m_run(n, b, a->id, 0);
    B->pins--;
    a->m.done = true;
    return true;
  }
  B->pins--;
  if (window) {
    if (n->kind == OOO_DB_READ) {
      m_gone(n, a->id);
      a->m.done = true;
      return true;
    }
    return false;
  }
  if (ours) {
    return false;
  }
  /* The pinned block left the slot: the entry follows its name. */
  struct mref s = m_reserve(n->name);
  int b2 = m_slot_block(s);
  if (b2 >= 0) {
    struct m_block *B2 = &M.blocks[b2];
    if (B2->tag == T_WINDOW) {
      if (n->kind == OOO_DB_READ) {
        m_gone(n, a->id);
        a->m.done = true;
        return true;
      }
    } else if (B2->home) {
      m_run(n, b2, a->id, 1);
      a->m.done = true;
      return true;
    }
  }
  a->m.push_at = s;
  return false;
}

static void m_pp(struct actor *a) {
  if (!m_decide(a)) {
    m_push_own(a, a->m.push_at);
  }
}
static void m_pdecide(struct actor *a) { (void)m_decide(a); }
static void m_ppush(struct actor *a) { m_push_own(a, a->m.push_at); }

static void m_pr1(struct actor *a) {
  a->m.pin = m_slot_block(a->m.slot);
  if (a->m.pin >= 0) {
    M.blocks[a->m.pin].pins++;
  }
}

static void m_pr2(struct actor *a) {
  struct m_node *n = &M.nodes[a->node];
  int b = a->m.pin;
  a->m.pin = -1;
  bool drain = false;
  if (b >= 0) {
    struct m_block *B = &M.blocks[b];
    if (B->tag == T_NAME && B->name == n->name) {
      drain = B->home;
    } else {
      drain =
          n->kind == OOO_DB_READ || !(B->tag == T_WINDOW && B->name == n->name);
    }
    B->pins--;
  }
  if (!drain && !m_publishes(a->m.slot, n->name) && n->st == MN_PARKED &&
      ref_same(n->loc, a->m.slot)) {
    a->m.key_drained++;
  }
  if (drain || !m_publishes(a->m.slot, n->name)) {
    m_drain(a->m.slot, a->id);
  }
  a->m.done = true;
}

static void m_pr(struct actor *a) {
  m_pr1(a);
  m_pr2(a);
}

static void m_i0(struct actor *a) { mi_reserve(a->block); }
static void m_ic(struct actor *a) { mi_cas(a->block); }
static void m_i0c(struct actor *a) {
  mi_reserve(a->block);
  mi_cas(a->block);
}
static void m_i0ch(struct actor *a) {
  mi_reserve(a->block);
  mi_cas(a->block);
  mi_home(a->block);
}
static void m_ih(struct actor *a) { mi_home(a->block); }
static void m_id(struct actor *a) {
  mi_drain(a->block, a->id);
  a->m.done = true;
}
static void m_ihd(struct actor *a) {
  mi_home(a->block);
  mi_drain(a->block, a->id);
  a->m.done = true;
}

static void m_e12(struct actor *a) {
  struct m_block *B = &M.blocks[a->block];
  if (B->units != 1) {
    failf("the reference's ender finishes block %d with %d units owed",
          a->block, B->units);
  }
  B->units = 0;
  m_end_leave(a->block);
}
static void m_e3(struct actor *a) { m_end_redrive(a->block, a->id); }
static void m_e4(struct actor *a) {
  m_end_give(a->block);
  a->m.done = true;
}

/* ---- the scenario's objects ---- */

static void block_deleter(void *p) {
  struct arts_db_s *db = (struct arts_db_s *)p;
  int b = -1;
  for (int i = 0; i < M.nblocks; i++) {
    if (M.blocks[i].db == db) {
      b = i;
    }
  }
  if (b < 0) {
    failf("a block's deleter ran for a descriptor the scenario does not hold");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_clear(db);
#endif
  (void)atomic_fetch_add_explicit(&g_deleted[b], 1, memory_order_relaxed);
  memset(db, 0xA5, sizeof(*db));
  free(db);
}

static _Atomic(int) g_event_deleted;
/* An event's storage ends where a page that may not be touched begins. */
static size_t g_page;
static void event_deleter(void *p) {
  (void)atomic_fetch_add_explicit(&g_event_deleted, 1, memory_order_relaxed);
  void *base = (void *)((uintptr_t)p & ~(uintptr_t)(g_page - 1u));
  (void)munmap(base, 2u * g_page);
}

static void *event_storage(void) {
  g_page = (size_t)sysconf(_SC_PAGESIZE);
  char *base = (char *)mmap(NULL, 2u * g_page, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == (char *)MAP_FAILED ||
      mprotect(base + g_page, g_page, PROT_NONE) != 0) {
    failf("no guarded storage for the event");
  }
  void *obj = base + g_page - sizeof(struct arts_event_s);
  memset(obj, 0, sizeof(struct arts_event_s));
  return obj;
}

static void past_storage(int sig) {
  (void)sig;
  static const char m[] =
      "FAIL ooo_db_kinds_units: a re-read pinning an object of another kind: "
      "the re-read read the pinned object's storage past its end\n";
  (void)write(STDOUT_FILENO, m, sizeof(m) - 1u);
  _exit(1);
}

static int name_add(arts_guid_t g) {
  if (M.nnames == MAX_NAMES) {
    failf("too many names");
  }
  struct m_name *N = &M.names[M.nnames];
  N->g = g;
  N->published = false;
  N->slot = NULL;
  N->block = -1;
  N->gives = 0;
  return M.nnames++;
}

static int name_new(void) {
  return name_add(arts_db_name_make(0u, KINDS_CLASS, g_name_slot++));
}

/* A block as its create's arrival makes it: the control block's first
 * reference is the install's, and the scenario keeps one of its own. */
static int block_new(int name) {
  if (M.nblocks == MAX_BLOCKS) {
    failf("too many blocks");
  }
  int b = M.nblocks++;
  struct m_block *B = &M.blocks[b];
  memset(B, 0, sizeof(*B));
  void *mem = NULL;
  if (posix_memalign(&mem, 64, sizeof(struct arts_db_s)) != 0) {
    failf("no memory for a descriptor");
  }
  struct arts_db_s *db = (struct arts_db_s *)mem;
  memset(db, 0, sizeof(*db));
  db->db_type = ARTS_DB;
  db->cache.db_guid = M.names[name].g;
  arts_db_destroy_round_init(db);
  B->cb = arts_route_table_make_handle(db, M.names[name].g, ARTS_GUID_DB);
  db->self_cb = B->cb;
  B->keeper = arts_shared_copy(B->cb);
  B->db = db;
  B->name = name;
  B->tag = T_NAME;
  B->holders = 2;
  return b;
}

static int node_new(int name, ooo_kind_t kind, enum on_run on_run) {
  if (M.nnodes == MAX_NODES) {
    failf("too many nodes");
  }
  int i = M.nnodes++;
  struct m_node *n = &M.nodes[i];
  memset(n, 0, sizeof(*n));
  n->id = (unsigned int)i;
  n->kind = kind;
  n->name = name;
  n->on_run = on_run;
  n->st = MN_UNSENT;
  n->ran_block = -1;
  switch (kind) {
  case OOO_DB_PACKET:
  case OOO_DB_READ:
  case OOO_DB_MOVE_LAND:
    n->args.pk.header.message_type =
        kind == OOO_DB_READ ? MSG_DB_INV_REQUEST : MSG_DB_GRANT_REQUEST;
    n->args.pk.header.size = sizeof(struct kinds_packet);
    n->args.pk.header.rank = 1u;
    n->args.pk.id = (uint32_t)i;
    break;
  case OOO_DB_ACQUIRE:
    n->args.acq.edt = (struct arts_edt_s *)(uintptr_t)(0x1000u + 64u * i);
    n->args.acq.slot = (uint32_t)i;
    n->args.acq.serialized = (i & 1) != 0;
#ifdef ARTS_DEBUG_WAKE_GUID
    n->args.acq.edt_guid = ARTS_GUID_MAKE_FLAT(ARTS_GUID_EDT, 0u, 0x777u + i);
#endif
    break;
  case OOO_DB_DESTROY:
    n->args.des.requester = (unsigned int)i;
    n->args.des.db_guid = M.names[name].g;
    break;
  default:
    failf("a node of a kind of no data block");
  }
  return i;
}

static uint32_t node_args_size(const struct m_node *n) {
  switch (n->kind) {
  case OOO_DB_ACQUIRE:
    return sizeof(n->args.acq);
  case OOO_DB_DESTROY:
    return sizeof(n->args.des);
  default:
    return sizeof(n->args.pk);
  }
}

static unsigned int payload_id(struct arts_ooo_payload_s *p) {
  const void *a = arts_ooo_payload_args(p);
  switch (p->kind) {
  case OOO_DB_PACKET:
  case OOO_DB_READ:
  case OOO_DB_MOVE_LAND:
    return ((const struct kinds_packet *)a)->id;
  case OOO_DB_ACQUIRE:
    return ((const struct arts_ooo_args_db_acquire_s *)a)->slot;
  case OOO_DB_DESTROY:
    return ((const struct arts_db_destroy_args_s *)a)->requester;
  default:
    failf("a node of a kind of no data block is parked");
  }
  return 0u;
}

static void send_node(struct m_node *n) {
  arts_ooo_dispatch_or_defer_guid(M.names[n->name].g, n->kind, &n->args,
                                  node_args_size(n));
}

/* A create's arrival as the home runs it: its own reference across the
 * install, which takes the reservation the early messages made or a new
 * one, and drains it. */
static void arrive(struct m_block *B) {
  arts_shared_ptr_t mine = arts_shared_copy(B->cb);
  if (!arts_route_table_install_reserved(B->cb, M.names[B->name].g)) {
    failf("the install of %lx found its slot taken",
          (unsigned long)M.names[B->name].g);
  }
  arts_shared_release(&mine);
}

static void job_send(struct actor *a) {
  a->load_phase = PH_LOOKUP;
  send_node(&M.nodes[a->node]);
  a->load_phase = PH_NONE;
}
static void job_arrive(struct actor *a) { arrive(&M.blocks[a->block]); }
static void job_finish(struct actor *a) {
  arts_db_destroy_finish(M.blocks[a->block].db);
}

/* ---- the hooks ---- */

static arts_shared_ptr_t kinds_load(_Atomic(arts_shared_slot_t) *slot) {
  struct actor *a = t_actor;
  if (a != NULL && a->load_phase == PH_LOOKUP) {
    kinds_point(KS_BEFORE_LOOK);
  }
  arts_shared_ptr_t h = arts_shared_slot_load(slot);
  if (a != NULL) {
    if (a->load_phase == PH_LOOKUP) {
      a->load_phase = PH_NONE;
      kinds_point(KS_LOOKED);
    } else if (a->load_phase == PH_RELOAD) {
      a->load_phase = PH_NONE;
      kinds_point(KS_RELOADED);
    }
  }
  return h;
}

static void kinds_push(arts_lf_stack_t *s, arts_lf_link_t *n) {
  kinds_point(KS_BEFORE_PUSH);
  arts_lf_stack_push(s, n);
}

static void kinds_after_park(struct arts_route_item_s *slot) {
  struct actor *a = t_actor;
  unsigned int *parks = a != NULL ? &a->parks : &t_main_parks;
  if (++*parks > PARK_BOUND) {
    failf("%s parked a node %u times in one entry of the engine: a re-read "
          "drained a node it must leave parked",
          a != NULL ? a->name : "the test's thread", *parks);
  }
  if (a == NULL) {
    return;
  }
  if (a->first_push == NULL) {
    a->first_push = slot;
    a->load_phase = PH_RELOAD;
  }
  kinds_point(KS_PARKED);
}

static void kinds_drain_on(struct arts_route_item_s *slot,
                           arts_shared_ptr_t installed) {
  kinds_point(KS_BEFORE_DRAIN);
  arts_ooo_drain_on(slot, installed);
}

static void kinds_redrive(struct arts_route_item_s *slot) {
  kinds_point(KS_BEFORE_REDRIVE);
  arts_ooo_redrive_all(slot);
}

static void kinds_retire_claim(uint64_t key) {
  for (int i = 0; i < M.nnames; i++) {
    if ((uint64_t)M.names[i].g == key &&
        atomic_load_explicit(&g_gives[i], memory_order_relaxed) !=
            g_step_gives[i]) {
      failf("a removal claimed the slot of %lx after its name was given",
            (unsigned long)key);
    }
  }
}

static void kinds_round_point(int site, struct arts_db_s *db) {
  if (site != (int)ARTS_DB_DESTROY_END_BETWEEN) {
    return;
  }
  int b = atomic_load_explicit(&g_end_read_block, memory_order_relaxed);
  if (b >= 0 && M.blocks[b].db == db) {
    int id = atomic_load_explicit(&g_end_read, memory_order_relaxed);
    atomic_store_explicit(&g_end_read_block, -1, memory_order_relaxed);
    send_node(&M.nodes[id]);
    if (atomic_load_explicit(&g_rec[id].gone, memory_order_relaxed) != 0) {
      failf("the next block's early read of %lx, sent between the round's "
            "removal of the block and the give of its name, was answered "
            "GONE: it met the destroyed block's window",
            (unsigned long)db->cache.db_guid);
    }
    if (atomic_load_explicit(&g_rec[id].runs, memory_order_relaxed) != 0) {
      failf("the next block's early read of %lx, sent between the round's "
            "removal of the block and the give of its name, ran on the "
            "destroyed block",
            (unsigned long)db->cache.db_guid);
    }
  }
  kinds_point(KS_END_BETWEEN);
}

static unsigned int runner_id(void) {
  return t_actor != NULL ? t_actor->id : RUNNER_MAIN;
}

/* Every data-block kind's handler: the node runs once, on a live block of
 * its own name, under a reference the engine holds for the run. */
static void kinds_ran(void *item, ooo_kind_t kind, unsigned int id) {
  if (id >= (unsigned int)M.nnodes) {
    failf("a %s handler ran for a node the scenario never sent",
          kind_name(kind));
  }
  struct m_node *n = &M.nodes[id];
  arts_guid_t g = M.names[n->name].g;
  struct arts_db_s *db = (struct arts_db_s *)item;
  if (n->kind != kind) {
    failf("node %u (%s) ran under the %s handler", id, kind_name(n->kind),
          kind_name(kind));
  }
  if (db == NULL) {
    failf("node %u ran on no block", id);
  }
  if (db->cache.db_guid != g) {
    failf("node %u of %lx ran on the block of %lx: a drain ran a node on a "
          "block other than its name's",
          id, (unsigned long)g, (unsigned long)db->cache.db_guid);
  }
  /* Live: tagged with its name, its home stored, and its name's slot holding
   * it. */
  arts_route_item_t *home = (arts_route_item_t *)arts_shared_home(db->self_cb);
  bool tagged = arts_shared_tag(db->self_cb) == (uint64_t)g;
  bool held = false;
  if (home != NULL &&
      atomic_load_explicit(&home->key, memory_order_acquire) == g) {
    arts_shared_slot_t v =
        atomic_load_explicit(&home->value, memory_order_acquire);
    held = v.cb == db->self_cb;
  }
  if (!tagged || home == NULL || !held) {
    failf("node %u of %lx ran on its block while that block is not live "
          "(tag %lx, home %s, %s by its name's slot)",
          id, (unsigned long)g, (unsigned long)arts_shared_tag(db->self_cb),
          home != NULL ? "stored" : "not stored", held ? "held" : "not held");
  }
  if (atomic_load_explicit(&g_rec[id].runs, memory_order_relaxed) != 0) {
    failf("node %u ran twice", id);
  }
  if (n->st != MN_RAN) {
    failf("node %u ran on %s; the reference does not run it here", id,
          runner_name(runner_id()));
  }
  if (M.blocks[n->ran_block].db != db) {
    failf("node %u ran on another block of its name than the reference's", id);
  }
  int64_t refs = shared_refs(db->self_cb);
  if (refs != n->expect_refs) {
    failf("node %u ran on its block holding %lld reference(s); the reference "
          "%lld: the block was not held for the run as it is pinned",
          id, (long long)refs, (long long)n->expect_refs);
  }
  atomic_store_explicit(&g_rec[id].on, (uintptr_t)db, memory_order_relaxed);
  atomic_store_explicit(&g_rec[id].by, runner_id(), memory_order_relaxed);
  atomic_store_explicit(&g_rec[id].runs, 1, memory_order_relaxed);
  if (kind == OOO_DB_DESTROY && n->on_run != RUN_RECORD) {
    if (!arts_db_destroy_begin(db, 1u)) {
      failf("the destroy of node %u did not begin its round", id);
    }
    if (!arts_db_destroy_retire(db)) {
      failf("the destroy of node %u retired a block that was not live", id);
    }
    if (n->on_run == RUN_ROUND_OPEN) {
      (void)arts_db_destroy_charge(db);
    }
    arts_db_destroy_finish(db);
  }
}

void arts_handler_db_packet(void *item, void *args) {
  kinds_ran(item, OOO_DB_PACKET, ((const struct kinds_packet *)args)->id);
}
void arts_handler_db_read(void *item, void *args) {
  kinds_ran(item, OOO_DB_READ, ((const struct kinds_packet *)args)->id);
}
void arts_handler_db_move_land(void *item, void *args) {
  kinds_ran(item, OOO_DB_MOVE_LAND, ((const struct kinds_packet *)args)->id);
}
void arts_db_acquire_refire(void *item, void *args) {
  kinds_ran(item, OOO_DB_ACQUIRE,
            ((const struct arts_ooo_args_db_acquire_s *)args)->slot);
}
void arts_handler_db_destroy(void *item, void *args) {
  kinds_ran(item, OOO_DB_DESTROY,
            ((const struct arts_db_destroy_args_s *)args)->requester);
}

/* GONE answers a read alone, from its copy, while the read's block is in its
 * window: the slot publishing the name holds the block under its window
 * tag. */
void arts_db_read_gone(const struct arts_msg_header_s *packet) {
  const struct kinds_packet *p = (const struct kinds_packet *)packet;
  if ((p->header.message_type != MSG_DB_INV_REQUEST &&
       p->header.message_type != MSG_DB_GRANT_REQUEST) ||
      p->header.size != sizeof(struct kinds_packet) ||
      p->id >= (uint32_t)M.nnodes || M.nodes[p->id].kind != OOO_DB_READ) {
    failf("GONE answered a payload that is no read request's copy");
  }
  unsigned int id = p->id;
  arts_guid_t g = M.names[M.nodes[id].name].g;
  arts_route_item_t *s = slot_of(g);
  arts_shared_slot_t v = {NULL, 0u};
  if (s != NULL) {
    v = atomic_load_explicit(&s->value, memory_order_acquire);
  }
  if (v.cb == NULL || arts_shared_tag(v.cb) != arts_route_window_tag(g)) {
    failf("read node %u of %lx was answered GONE while no slot holds its "
          "block in its window",
          id, (unsigned long)g);
  }
  if (atomic_load_explicit(&g_rec[id].gone, memory_order_relaxed) != 0) {
    failf("read node %u was answered GONE twice", id);
  }
  atomic_store_explicit(&g_rec[id].gone_by, runner_id(), memory_order_relaxed);
  atomic_store_explicit(&g_rec[id].gone, 1, memory_order_relaxed);
}

static void unexpected(void *item, void *args) {
  (void)item;
  (void)args;
  failf("a handler of a kind the test never sends ran");
}
void arts_handler_edt_create(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_create(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_satisfy_slot(void *i, void *a) { unexpected(i, a); }
void arts_handler_edt_satisfy_slot(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_add_dependence(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_try_dependence(void *i, void *a) { unexpected(i, a); }
void arts_handler_edt_destroy(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_destroy(void *i, void *a) { unexpected(i, a); }

void arts_db_name_give(arts_guid_t start) {
  for (int i = 0; i < M.nnames; i++) {
    if (M.names[i].g == start) {
      (void)atomic_fetch_add_explicit(&g_gives[i], 1, memory_order_relaxed);
      return;
    }
  }
  failf("the name %lx was given, which no scenario made", (unsigned long)start);
}

/* ---- the comparison ---- */

static const char *node_desc(const struct m_node *n, char *buf, size_t len) {
  switch (n->st) {
  case MN_UNSENT:
    snprintf(buf, len, "not sent");
    break;
  case MN_PARKED:
  case MN_TAKEN:
    if (n->loc.name >= 0) {
      snprintf(buf, len, "parked on the slot publishing %lx",
               (unsigned long)M.names[n->loc.name].g);
    } else {
      snprintf(buf, len, "parked on a slot that publishes no name of it");
    }
    break;
  case MN_RAN:
    snprintf(buf, len, "run once on block %d by %s", n->ran_block,
             runner_name(n->by));
    break;
  case MN_GONE:
    snprintf(buf, len, "answered GONE once by %s", runner_name(n->by));
    break;
  }
  return buf;
}

static void compare(void) {
  /* Where each node is parked, in the route table. */
  arts_route_item_t *real_at[MAX_NODES];
  memset(real_at, 0, sizeof(real_at));
  int real_parked = 0;
  for (uint64_t ti = 0; ti < route_place.tables; ti++) {
    for (arts_route_table_t *t = arts_node_info.route_table[ti]; t != NULL;
         t = route_table_next(t)) {
      for (uint64_t i = 0; i < (uint64_t)t->size * COLLISION_RESOLVES; i++) {
        arts_route_item_t *s = &t->data[i];
        for (arts_lf_link_t *l =
                 atomic_load_explicit(&s->ooo_list.head, memory_order_acquire);
             l != NULL;
             l = atomic_load_explicit(&l->next, memory_order_acquire)) {
          struct arts_ooo_payload_s *p = (struct arts_ooo_payload_s *)l;
          unsigned int id = payload_id(p);
          if (id >= (unsigned int)M.nnodes) {
            failf("a node the scenario never sent is parked");
          }
          if (real_at[id] != NULL) {
            failf("node %u is parked twice", id);
          }
          if (p->kind != M.nodes[id].kind ||
              p->guid != M.names[M.nodes[id].name].g) {
            failf("node %u is parked under another kind or name", id);
          }
          real_at[id] = s;
          real_parked++;
        }
      }
    }
  }

  /* Each node's fate: run once, answered GONE once, or parked. */
  char d[160];
  for (int i = 0; i < M.nnodes; i++) {
    const struct m_node *n = &M.nodes[i];
    const struct rec *r = &g_rec[i];
    int runs = atomic_load_explicit(&r->runs, memory_order_relaxed);
    int gone = atomic_load_explicit(&r->gone, memory_order_relaxed);
    bool parked = real_at[i] != NULL;
    if (runs != (n->st == MN_RAN) || gone != (n->st == MN_GONE) ||
        parked != (n->st == MN_PARKED)) {
      char where[96];
      if (parked) {
        arts_guid_t k =
            atomic_load_explicit(&real_at[i]->key, memory_order_relaxed);
        snprintf(where, sizeof(where), "parked on a slot keyed %lx",
                 (unsigned long)k);
      } else {
        snprintf(where, sizeof(where), "on no slot");
      }
      failf("node %u (%s of %lx) ran %d time(s), was answered GONE %d "
            "time(s) and is %s; the reference: %s",
            n->id, kind_name(n->kind), (unsigned long)M.names[n->name].g, runs,
            gone, where, node_desc(n, d, sizeof(d)));
    }
    if (n->st == MN_RAN) {
      if (atomic_load_explicit(&r->on, memory_order_relaxed) !=
          (uintptr_t)M.blocks[n->ran_block].db) {
        failf("node %u ran on another block than the reference's", n->id);
      }
      unsigned int by = atomic_load_explicit(&r->by, memory_order_relaxed);
      if (by != n->by) {
        failf("node %u ran on %s; the reference: %s", n->id, runner_name(by),
              node_desc(n, d, sizeof(d)));
      }
    }
    if (n->st == MN_GONE) {
      unsigned int by = atomic_load_explicit(&r->gone_by, memory_order_relaxed);
      if (by != n->by) {
        failf("node %u was answered GONE by %s; the reference: %s", n->id,
              runner_name(by), node_desc(n, d, sizeof(d)));
      }
    }
  }

  /* The names: the slot that publishes each, bound for the steps after. */
  for (int i = 0; i < M.nnames; i++) {
    struct m_name *N = &M.names[i];
    arts_route_item_t *real = slot_of(N->g);
    if (N->published) {
      if (real == NULL) {
        int on = 0;
        for (int j = 0; j < M.nnodes; j++) {
          on += M.nodes[j].st == MN_PARKED && M.nodes[j].loc.name == i;
        }
        failf("no route slot publishes %lx; the reference holds a "
              "reservation of it, with %d node(s) parked on it",
              (unsigned long)N->g, on);
      }
      if (N->slot != NULL && N->slot != real) {
        failf("the slot publishing %lx moved", (unsigned long)N->g);
      }
      N->slot = real;
    } else if (real != NULL) {
      failf("a route slot publishes %lx; the reference has none",
            (unsigned long)N->g);
    }
  }
  for (unsigned int i = 0; i < ACTORS; i++) {
    struct actor *a = &g_act[i];
    if (!a->m.started || a->m.slot.name < 0) {
      continue;
    }
    if (M.names[a->m.slot.name].published) {
      a->m.slot = ref_ptr(M.names[a->m.slot.name].slot);
    }
  }
  for (unsigned int i = 0; i < ACTORS; i++) {
    struct actor *a = &g_act[i];
    if (a->m.started && a->m.push_at.name >= 0 &&
        M.names[a->m.push_at.name].published) {
      a->m.push_at = ref_ptr(M.names[a->m.push_at.name].slot);
    }
  }
  for (unsigned int i = 0; i < ACTORS; i++) {
    struct actor *a = &g_act[i];
    if (a->m.push_check) {
      a->m.push_check = false;
      if (a->first_push == NULL || a->first_push != ref_phys(a->m.slot)) {
        failf("%s pushed its node onto another slot than the reference's",
              a->name);
      }
    }
  }
  for (int b = 0; b < M.nblocks; b++) {
    struct m_block *B = &M.blocks[b];
    if (B->in_slot && B->slot == NULL) {
      B->slot = M.names[B->name].slot;
    }
  }

  /* Each parked node on the reference's slot. */
  for (int i = 0; i < M.nnodes; i++) {
    const struct m_node *n = &M.nodes[i];
    if (n->st == MN_PARKED) {
      arts_route_item_t *want = ref_phys(n->loc);
      if (want == NULL || want != real_at[i]) {
        failf("node %u is parked on another slot than the reference's (%s)",
              n->id, node_desc(n, d, sizeof(d)));
      }
    }
  }
  int model_parked = 0;
  for (int i = 0; i < M.nnodes; i++) {
    model_parked += M.nodes[i].st == MN_PARKED;
  }
  if (real_parked != model_parked) {
    failf("%d node(s) are parked; the reference %d", real_parked, model_parked);
  }

  /* Each name's slot holds the reference's block, and each name was given
   * as often as the reference gives it. */
  for (int i = 0; i < M.nnames; i++) {
    const struct m_name *N = &M.names[i];
    if (N->published) {
      arts_shared_slot_t v =
          atomic_load_explicit(&N->slot->value, memory_order_acquire);
      arts_shared_ptr_t want = N->block >= 0 ? M.blocks[N->block].cb : NULL;
      if (v.cb != want) {
        failf("the slot publishing %lx holds %s; the reference: %s",
              (unsigned long)N->g, v.cb == NULL ? "nothing" : "a block",
              want == NULL ? "nothing" : "its block");
      }
    }
    int gives = atomic_load_explicit(&g_gives[i], memory_order_relaxed);
    if (gives != N->gives) {
      failf("the name %lx was given %d time(s); the reference %d",
            (unsigned long)N->g, gives, N->gives);
    }
  }

  /* Each block's tag, home, place in its slot and references. */
  for (int b = 0; b < M.nblocks; b++) {
    const struct m_block *B = &M.blocks[b];
    int del = atomic_load_explicit(&g_deleted[b], memory_order_relaxed);
    if (B->deleted) {
      if (del != 1) {
        failf("block %d's deleter ran %d time(s); the reference: once", b, del);
      }
      continue;
    }
    if (del != 0) {
      failf("block %d was deleted; the reference holds %d reference(s) on "
            "it",
            b, B->holders + B->pins);
    }
    arts_guid_t g = M.names[B->name].g;
    uint64_t want_tag = B->tag == T_NAME     ? (uint64_t)g
                        : B->tag == T_WINDOW ? arts_route_window_tag(g)
                                             : 0u;
    uint64_t tag = arts_shared_tag(B->cb);
    if (tag != want_tag) {
      failf("block %d of %lx carries tag %lx; the reference %lx", b,
            (unsigned long)g, (unsigned long)tag, (unsigned long)want_tag);
    }
    void *home = arts_shared_home(B->cb);
    if ((home != NULL) != B->home ||
        (B->home && B->slot != NULL && home != B->slot)) {
      failf("block %d's home is %s; the reference: %s", b,
            home != NULL ? "stored" : "not stored",
            B->home ? "the slot it was installed into" : "not stored");
    }
    if (shared_in_slot(B->cb) != B->in_slot) {
      failf("block %d is %s a slot; the reference: %s", b,
            shared_in_slot(B->cb) ? "held by" : "out of",
            B->in_slot ? "held by its slot" : "out of every slot");
    }
    int64_t refs = shared_refs(B->cb);
    if (refs != B->holders + B->pins) {
      failf("block %d holds %lld reference(s); the reference %d (%d the "
            "scenario's and its frames', %d pins of held threads): a pin the "
            "engine took is not released, or a count moved",
            b, (long long)refs, B->holders + B->pins, B->holders, B->pins);
    }
  }

#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_started() - g_rounds_base != M.rounds_started ||
      arts_db_destroy_rounds_outstanding() - g_open_base != M.rounds_open) {
    failf(
        "%llu round(s) started and %lld open; the reference %llu and %lld",
        (unsigned long long)(arts_db_destroy_rounds_started() - g_rounds_base),
        (long long)(arts_db_destroy_rounds_outstanding() - g_open_base),
        (unsigned long long)M.rounds_started, (long long)M.rounds_open);
  }
#endif
#ifdef ARTS_DEBUG_INJECTION
  /* The debug read of the parked nodes agrees, kind by kind. */
  static const ooo_kind_t kinds[5] = {OOO_DB_PACKET, OOO_DB_READ,
                                      OOO_DB_ACQUIRE, OOO_DB_DESTROY,
                                      OOO_DB_MOVE_LAND};
  for (int i = 0; i < M.nnames; i++) {
    const struct m_name *N = &M.names[i];
    if (!N->published) {
      continue;
    }
    for (int k = 0; k < 5; k++) {
      unsigned int want = 0u;
      for (int j = 0; j < M.nnodes; j++) {
        const struct m_node *n = &M.nodes[j];
        want += n->st == MN_PARKED && n->name == i && n->kind == kinds[k] &&
                ref_phys(n->loc) == N->slot;
      }
      unsigned int got = arts_ooo_debug_parked(N->g, kinds[k], MSG_COUNT);
      if (got != want) {
        failf("arts_ooo_debug_parked reads %u %s node(s) on %lx; the "
              "reference %u",
              got, kind_name(kinds[k]), (unsigned long)N->g, want);
      }
    }
  }
#endif
}

/* ---- the steps ---- */

static void step(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void step(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_step, sizeof(g_step), fmt, ap);
  va_end(ap);
  for (int i = 0; i < M.nnames; i++) {
    g_step_gives[i] = atomic_load_explicit(&g_gives[i], memory_order_relaxed);
  }
  t_main_parks = 0u;
}

struct stage {
  unsigned int mask;
  void (*model)(struct actor *);
  const char *what;
  const char *code;
};

static const struct stage PARKER4[] = {
    {KS_LOOKED, m_pl, "looks the slot up", "L"},
    {KS_PARKED, m_pp, "decides on its lookup", "P"},
    {KS_RELOADED, m_pr1, "re-reads the slot", "R"},
    {0u, m_pr2, "decides on its re-read", "D"},
};
static const struct stage PARKER6[] = {
    {KS_BEFORE_LOOK, m_pk, "checks the slot's key", "K"},
    {KS_LOOKED, m_plv, "loads the slot's value", "L"},
    {KS_BEFORE_PUSH, m_pdecide, "decides on its lookup", "P"},
    {KS_PARKED, m_ppush, "pushes its node", "U"},
    {KS_RELOADED, m_pr1, "re-reads the slot", "R"},
    {0u, m_pr2, "decides on its re-read", "D"},
};
static const struct stage PARKER3[] = {
    {KS_LOOKED, m_pl, "looks the slot up", "L"},
    {KS_PARKED, m_pp, "decides on its lookup", "P"},
    {0u, m_pr, "re-reads the slot and decides", "R"},
};
static const struct stage INSTALLER4[] = {
    {KS_BEFORE_CAS, m_i0, "reserves the slot", "r"},
    {KS_AFTER_CAS, m_ic, "installs the block (CAS)", "c"},
    {KS_BEFORE_DRAIN, m_ih, "stores the home", "h"},
    {0u, m_id, "drains the slot", "d"},
};
static const struct stage INSTALLER3[] = {
    {KS_AFTER_CAS, m_i0c, "reserves and installs the block (CAS)", "c"},
    {KS_BEFORE_DRAIN, m_ih, "stores the home", "h"},
    {0u, m_id, "drains the slot", "d"},
};
static const struct stage INSTALL_TO_DRAIN = {
    KS_BEFORE_DRAIN, m_i0ch, "reserves, installs and stores the home", "h"};
static const struct stage INSTALL_TO_CAS = {
    KS_AFTER_CAS, m_i0c, "reserves and installs the block (CAS)", "c"};
static const struct stage INSTALL_HOME_DRAIN = {
    0u, m_ihd, "stores the home and drains the slot", "d"};
static const struct stage ENDER3[] = {
    {KS_BEFORE_REDRIVE, m_e12,
     "ends the round: the slot emptied and its key "
     "returned",
     "e"},
    {KS_END_BETWEEN, m_e3, "re-drives the slot's chain", "v"},
    {0u, m_e4, "gives the name", "g"},
};

static void do_stage(struct actor *a, const struct stage *st,
                     void (*job)(struct actor *)) {
  step("%s %s", a->name, st->what);
  if (a->m.done) {
    if (atomic_load_explicit(&a->at, memory_order_acquire) != AT_DONE) {
      failf("%s did not end its job where the reference ends it", a->name);
    }
    compare();
    return;
  }
  st->model(a);
  if (!a->m.started) {
    a->m.started = true;
    a->job = job;
  }
  actor_go(a, st->mask);
  unsigned int at = atomic_load_explicit(&a->at, memory_order_acquire);
  unsigned int want = a->m.done ? AT_DONE : st->mask;
  if (at != want) {
    failf("%s is at %s; the reference has it at %s", a->name, site_name(at),
          site_name(want));
  }
  compare();
}

static void main_send(int node) {
  struct m_node *n = &M.nodes[node];
  step("the test sends node %d (%s of %lx)", node, kind_name(n->kind),
       (unsigned long)M.names[n->name].g);
  m_dispatch(n, m_reserve(n->name), RUNNER_MAIN);
  send_node(n);
  compare();
}

static void main_install(int b) {
  step("block %d is installed", b);
  mi_reserve(b);
  mi_cas(b);
  mi_home(b);
  mi_drain(b, RUNNER_MAIN);
  arrive(&M.blocks[b]);
  compare();
}

/* A destroy frame on the block: the round begins, the home is retired, the
 * frame charges `notices` notices and finishes its own unit; then `read`, if
 * any, reaches the home. */
static void main_frame(int b, int notices, int read) {
  step("block %d's destroy frame (%d notice(s))%s", b, notices,
       read >= 0 ? ", then a read request reaches the home" : "");
  m_begin_retire(b);
  M.blocks[b].units += notices;
  m_finish(b, RUNNER_MAIN);
  if (read >= 0) {
    m_dispatch(&M.nodes[read], m_reserve(M.nodes[read].name), RUNNER_MAIN);
  }
  struct arts_db_s *db = M.blocks[b].db;
  if (!arts_db_destroy_begin(db, 1u)) {
    failf("the frame's begin lost");
  }
  if (!arts_db_destroy_retire(db)) {
    failf("the frame's retire found the block not live");
  }
  for (int i = 0; i < notices; i++) {
    (void)arts_db_destroy_charge(db);
  }
  arts_db_destroy_finish(db);
  if (read >= 0) {
    send_node(&M.nodes[read]);
  }
}

static void main_answer(int b) {
  step("the last notice of block %d's round is answered", b);
  m_finish(b, RUNNER_MAIN);
  arts_db_destroy_finish(M.blocks[b].db);
  compare();
}

/* A block installed and live leaves its slot with no round, its reference in
 * the slot dropped. */
static void main_remove(int b) {
  step("block %d leaves its slot", b);
  struct m_block *B = &M.blocks[b];
  m_end_leave(b);
  m_end_redrive(b, RUNNER_MAIN);
  if (!arts_route_table_set_destroyed_if(M.names[B->name].g, B->cb)) {
    failf("the removal of block %d did not find it in its slot", b);
  }
  compare();
}

static void main_release(int b) {
  struct m_block *B = &M.blocks[b];
  step("the scenario drops its references to block %d", b);
  B->holders--;
  if (!B->installed) {
    B->holders--;
  }
  B->released = true;
  if (B->holders + B->pins == 0 && !B->in_slot) {
    B->deleted = true;
  }
  if (!B->installed) {
    arts_shared_ptr_t c = B->cb;
    arts_shared_release(&c);
  }
  arts_shared_release(&B->keeper);
  compare();
}

static void registry_prune(void) {
#ifdef ARTS_RETIRED_HOME_REGISTRY
  unsigned int me = arts_thread_info.thread_id;
  for (unsigned int t = 0; t < THREADS; t++) {
    arts_thread_info.thread_id = t;
    arts_db_retired_home_prune();
  }
  arts_thread_info.thread_id = me;
#endif
}

static void merge_begin(void) {
  memset(&M, 0, sizeof(M));
  M.end_read_block = -1;
  M.end_read_node = -1;
  for (int i = 0; i < MAX_NODES; i++) {
    atomic_store_explicit(&g_rec[i].runs, 0, memory_order_relaxed);
    atomic_store_explicit(&g_rec[i].gone, 0, memory_order_relaxed);
    atomic_store_explicit(&g_rec[i].on, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_rec[i].by, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_rec[i].gone_by, 0u, memory_order_relaxed);
  }
  for (int i = 0; i < MAX_NAMES; i++) {
    atomic_store_explicit(&g_gives[i], 0, memory_order_relaxed);
  }
  for (int i = 0; i < MAX_BLOCKS; i++) {
    atomic_store_explicit(&g_deleted[i], 0, memory_order_relaxed);
  }
  atomic_store_explicit(&g_end_read, -1, memory_order_relaxed);
  atomic_store_explicit(&g_end_read_block, -1, memory_order_relaxed);
  for (unsigned int i = 0; i < ACTORS; i++) {
    memset(&g_act[i].m, 0, sizeof(g_act[i].m));
    g_act[i].m.pin = -1;
    g_act[i].m.slot = ref_ptr(NULL);
    g_act[i].m.push_at = ref_ptr(NULL);
    g_act[i].node = -1;
    g_act[i].block = -1;
  }
  g_order[0] = '\0';
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_rounds_base = arts_db_destroy_rounds_started();
  g_open_base = arts_db_destroy_rounds_outstanding();
#endif
  g_alloc_base = atomic_load_explicit(&g_live_allocs, memory_order_relaxed);
}

/* Every job ended, every block out of its slot and dropped, nothing parked,
 * and every allocation the scenario made freed. */
static void merge_end(void) {
  for (unsigned int i = 0; i < ACTORS; i++) {
    if (g_act[i].m.started && !g_act[i].m.done) {
      step("the scenario's end");
      failf("%s has not ended its job", g_act[i].name);
    }
  }
  for (int i = 0; i < M.nnodes; i++) {
    if (M.nodes[i].st == MN_PARKED) {
      step("the scenario's end");
      failf("node %d is left parked", i);
    }
  }
  for (int b = 0; b < M.nblocks; b++) {
    if (M.blocks[b].in_slot) {
      main_remove(b);
    }
  }
  for (int b = 0; b < M.nblocks; b++) {
    if (!M.blocks[b].released) {
      main_release(b);
    }
  }
  step("the scenario's end");
  for (int i = 0; i < M.nnames; i++) {
    if (M.names[i].published) {
      failf("a reservation of %lx is left", (unsigned long)M.names[i].g);
    }
  }
  for (int b = 0; b < M.nblocks; b++) {
    if (!M.blocks[b].deleted) {
      failf("block %d is not deleted", b);
    }
  }
  registry_prune();
  long live = atomic_load_explicit(&g_live_allocs, memory_order_relaxed);
  if (live != g_alloc_base) {
    failf("%ld runtime allocation(s) left", live - g_alloc_base);
  }
}

/* ---- every order of several threads' stages ---- */

struct lane {
  struct actor *a;
  const struct stage *st;
  int n;
  void (*job)(struct actor *);
};

typedef void (*merge_body_fn)(struct lane *, int, const int *, int, void *);

static int g_seq[24];
static unsigned long g_merges;

static void merge_walk(struct lane *l, int nl, int *left, int pos, int total,
                       merge_body_fn body, void *ctx) {
  if (pos == total) {
    g_merges++;
    body(l, nl, g_seq, total, ctx);
    return;
  }
  for (int i = 0; i < nl; i++) {
    if (left[i] > 0) {
      left[i]--;
      g_seq[pos] = i;
      merge_walk(l, nl, left, pos + 1, total, body, ctx);
      left[i]++;
    }
  }
}

static void merges(struct lane *l, int nl, merge_body_fn body, void *ctx) {
  int left[8];
  int total = 0;
  for (int i = 0; i < nl; i++) {
    left[i] = l[i].n;
    total += l[i].n;
  }
  merge_walk(l, nl, left, 0, total, body, ctx);
}

static void run_merge(struct lane *l, int nl, const int *seq, int total) {
  int at[8] = {0};
  size_t o = 0;
  for (int k = 0; k < total; k++) {
    const struct lane *x = &l[seq[k]];
    o += (size_t)snprintf(g_order + o, sizeof(g_order) - o, "%s%u%s",
                          k ? " " : "", x->a->id, x->st[at[seq[k]]].code);
    at[seq[k]]++;
  }
  memset(at, 0, sizeof(at));
  for (int k = 0; k < total; k++) {
    struct lane *x = &l[seq[k]];
    do_stage(x->a, &x->st[at[seq[k]]++], x->job);
  }
}

/* ---- the scenarios ---- */

/* The window tag of a block's start equals no key: a start has its six low
 * bits clear (every stride is a multiple of 64), so the tag, the start with
 * bit 1 set, is neither a start nor an EDT's or event's GUID (bit 0 set),
 * names one start alone, and keeps the start's non-zero rank field, which no
 * key marker has.  Checked on every class's first three and last slots at six
 * ranks from 0 to 4093, which suffices: the bits judged depend on the class's
 * stride alone (a multiple of 64 whose last slot's position stays below the
 * position mask, so no carry reaches the class field) and on the rank field,
 * rank + 1, which is never 0. */
static void scenario_window_tag(void) {
  g_scenario = "the window tag equals no key";
  step("every class's first three and last slots at six ranks from 0 to "
       "4093");
  static const unsigned int ranks[] = {0u, 1u, 2u, 2046u, 2047u, 4093u};
  static const uint64_t keys[] = {0u, 1u, 2u, (uint64_t)1 << 49,
                                  ARTS_GUID_KEY_MASK};
  static const uint64_t versions[] = {0u, 1u, ROUTE_KEY_VERSION_MASK};
  unsigned long checked = 0u;
  for (size_t ri = 0; ri < sizeof(ranks) / sizeof(ranks[0]); ri++) {
    unsigned int r = ranks[ri];
    for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
      uint64_t stride = ARTS_DB_STRIDE_OF_HINT(cls);
      if (stride == 0u || stride % 64u != 0u) {
        failf("class %u's stride %llu is not a multiple of 64", cls,
              (unsigned long long)stride);
      }
      uint64_t last = ARTS_WORD_POSITION_MASK / stride;
      uint64_t slots[] = {0u, 1u, 2u, last};
      for (size_t si = 0; si < 4; si++) {
        if (slots[si] > last) {
          continue;
        }
        arts_guid_t start = arts_db_name_make(r, cls, slots[si]);
        if (((uint64_t)start & 63u) != 0u ||
            ARTS_GUID_DB_GET_SZHINT(start) != cls ||
            ARTS_GUID_GET_RANK(start) != r || arts_db_start(start) != start) {
          failf("slot %llu of class %u on rank %u is no start of its class "
                "and rank",
                (unsigned long long)slots[si], cls, r);
        }
        uint64_t tag = arts_route_window_tag(start);
        if (tag == (uint64_t)start || (tag & 1u) != 0u || (tag & 63u) == 0u ||
            (tag & ~(uint64_t)2) != (uint64_t)start ||
            ARTS_GUID_RANK_FIELD(tag) == 0u ||
            arts_db_start((arts_guid_t)tag) == (arts_guid_t)tag) {
          failf("the window tag %lx of %lx reads as a start, an EDT's or an "
                "event's GUID, another start's tag or a key marker",
                (unsigned long)tag, (unsigned long)start);
        }
        if (tag == (uint64_t)ARTS_ROUTE_KEY_RETIRING ||
            tag == (uint64_t)ROUTE_KEY_BUSY) {
          failf("the window tag %lx equals a key marker", (unsigned long)tag);
        }
        for (size_t vi = 0; vi < 3; vi++) {
          if (tag == (uint64_t)ROUTE_KEY_CLAIM(versions[vi]) ||
              tag == (uint64_t)ROUTE_KEY_LOST(versions[vi])) {
            failf("the window tag %lx equals a claim marker",
                  (unsigned long)tag);
          }
        }
        for (size_t ki = 0; ki < sizeof(keys) / sizeof(keys[0]); ki++) {
          arts_guid_t edt = ARTS_GUID_MAKE_FLAT(ARTS_GUID_EDT, r, keys[ki]);
          arts_guid_t ev = ARTS_GUID_MAKE_FLAT(ARTS_GUID_EVENT, r, keys[ki]);
          if (!ARTS_GUID_IS_FLAT(edt) || !ARTS_GUID_IS_FLAT(ev) ||
              tag == (uint64_t)edt || tag == (uint64_t)ev) {
            failf("the window tag %lx equals an EDT's or an event's GUID",
                  (unsigned long)tag);
          }
        }
        checked++;
      }
    }
  }
  printf("ok   %s: %lu starts\n", g_scenario, checked);
}

struct order_tally {
  ooo_kind_t kind;
  unsigned long hit, rescue, drain;
};

/* One parker against an install: every order of the parker's lookup, its
 * decision (and push), its re-read and its decision on it, against the
 * install's reservation, CAS, home store and drain.  The node runs once, on
 * the live block. */
static void body_install_order(struct lane *l, int nl, const int *seq,
                               int total, void *vctx) {
  struct order_tally *c = (struct order_tally *)vctx;
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int x = node_new(n, c->kind, RUN_RECORD);
  P1->node = x;
  INST->block = b;
  run_merge(l, nl, seq, total);
  const struct m_node *nx = &M.nodes[x];
  if (nx->st != MN_RAN) {
    failf("the reference leaves node %d %s", x,
          nx->st == MN_PARKED ? "parked" : "unrun");
  }
  if (nx->by == INST->id) {
    c->drain++;
  } else if (P1->m.push_check || P1->first_push != NULL) {
    c->rescue++;
  } else {
    c->hit++;
  }
  merge_end();
}

static void scenario_install_order(void) {
  static const ooo_kind_t kinds[5] = {OOO_DB_PACKET, OOO_DB_READ,
                                      OOO_DB_ACQUIRE, OOO_DB_DESTROY,
                                      OOO_DB_MOVE_LAND};
  g_scenario = "one parker against an install";
  actors_start();
  for (int k = 0; k < 5; k++) {
    struct order_tally c = {kinds[k], 0u, 0u, 0u};
    struct lane l[2] = {{P1, PARKER4, 4, job_send},
                        {INST, INSTALLER4, 4, job_arrive}};
    unsigned long before = g_merges;
    merges(l, 2, body_install_order, &c);
    g_order[0] = '\0';
    step("the tally of kind %s", kind_name(kinds[k]));
    if (c.hit == 0u || c.rescue == 0u || c.drain == 0u) {
      failf("not every runner occurs: %lu hits, %lu by the parker's re-read, "
            "%lu by the install's drain",
            c.hit, c.rescue, c.drain);
    }
    printf("ok   %s, kind %s: %lu orders (%lu hits, %lu by the parker's "
           "re-read, %lu by the install's drain)\n",
           g_scenario, kind_name(kinds[k]), g_merges - before, c.hit, c.rescue,
           c.drain);
  }
  actors_stop();
}

/* Two parkers (a read and an acquire) against an install: every order of
 * their lookups, decisions and re-reads against the install's CAS, home store
 * and drain.  Each node runs once, on the live block. */
static void body_two_parkers(struct lane *l, int nl, const int *seq, int total,
                             void *vctx) {
  unsigned long *by_other = (unsigned long *)vctx;
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  P1->node = node_new(n, OOO_DB_READ, RUN_RECORD);
  P2->node = node_new(n, OOO_DB_ACQUIRE, RUN_RECORD);
  INST->block = b;
  run_merge(l, nl, seq, total);
  for (int i = 0; i < 2; i++) {
    if (M.nodes[i].st != MN_RAN) {
      failf("the reference leaves node %d unrun", i);
    }
  }
  if (M.nodes[0].by == P2->id || M.nodes[1].by == P1->id) {
    (*by_other)++;
  }
  merge_end();
}

static void scenario_two_parkers(void) {
  g_scenario = "two parkers against an install";
  actors_start();
  unsigned long by_other = 0u;
  struct lane l[3] = {{P1, PARKER3, 3, job_send},
                      {P2, PARKER3, 3, job_send},
                      {INST, INSTALLER3, 3, job_arrive}};
  unsigned long before = g_merges;
  merges(l, 3, body_two_parkers, &by_other);
  g_order[0] = '\0';
  step("the tally");
  if (by_other == 0u) {
    failf("no order has a parker's re-read run the other parker's node");
  }
  printf("ok   %s: %lu orders (%lu with a node run by the other parker's "
         "re-read)\n",
         g_scenario, g_merges - before, by_other);
  actors_stop();
}

/* The read request a destroy's notice answer waits for reaches the home in
 * the block's window and is answered GONE: by its lookup there, by the
 * install's drain that meets the window, and by its own re-read after a push
 * the install's drain missed.  Any other kind there parks and is re-driven by
 * the round's end to the name's next block. */
static void covered_check(int r) {
  if (atomic_load_explicit(&g_rec[r].gone, memory_order_relaxed) != 1) {
    failf("the read request that reached the block's home after its retire "
          "was not answered GONE: the destroy answer deferred to it is never "
          "sent and the round never ends");
  }
}

static void scenario_covered_read(void) {
  g_scenario = "a read in the window";
  actors_start();

  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int r = node_new(n, OOO_DB_READ, RUN_RECORD);
  main_install(b);
  main_frame(b, 1, r);
  covered_check(r);
  compare();
  main_answer(b);
  merge_end();
  printf("ok   %s: its lookup meets the window\n", g_scenario);

  for (int k = 0; k < 2; k++) {
    merge_begin();
    n = name_new();
    b = block_new(n);
    int x = node_new(n, k == 0 ? OOO_DB_READ : OOO_DB_PACKET, RUN_RECORD);
    main_send(x);
    INST->block = b;
    do_stage(INST, &INSTALL_TO_DRAIN, job_arrive);
    main_frame(b, 1, -1);
    compare();
    do_stage(INST, &INSTALLER4[3], job_arrive);
    if (k == 0) {
      covered_check(x);
      main_answer(b);
    } else {
      main_answer(b);
      main_install(block_new(n));
    }
    merge_end();
    printf(
        "ok   %s: kind %s, parked before the install, which drains it in the "
        "window\n",
        g_scenario, kind_name(M.nodes[x].kind));
  }

  for (int k = 0; k < 2; k++) {
    merge_begin();
    n = name_new();
    b = block_new(n);
    int x = node_new(n, k == 0 ? OOO_DB_READ : OOO_DB_PACKET, RUN_RECORD);
    P1->node = x;
    do_stage(P1, &PARKER4[0], job_send);
    main_install(b);
    main_frame(b, 1, -1);
    compare();
    do_stage(P1, &PARKER4[1], job_send);
    do_stage(P1, &PARKER4[2], job_send);
    do_stage(P1, &PARKER4[3], job_send);
    if (k == 0) {
      covered_check(x);
      main_answer(b);
    } else {
      if (P1->parks != 1u) {
        failf("the packet's entry parked it %u times in the window: its "
              "re-read drained it",
              P1->parks);
      }
      main_answer(b);
      main_install(block_new(n));
    }
    merge_end();
    printf(
        "ok   %s: kind %s, pushed after the install's drain meets the window "
        "at its re-read\n",
        g_scenario, kind_name(M.nodes[x].kind));
  }
  actors_stop();
}

/* In the window a lookup misses, no slot answers for the window tag, each
 * kind but the read parks once and its re-read leaves it parked, the read is
 * answered GONE; the round's end empties the slot and returns its key,
 * re-drives the chain to a reservation of the name, and gives the name only
 * after that: a next block's early read sent between the two parks on the
 * reservation, and the name's next install runs every node. */
static void scenario_window_kinds(void) {
  g_scenario = "every kind in the window, and the round's end";
  actors_start();
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int p = node_new(n, OOO_DB_PACKET, RUN_RECORD);
  int a = node_new(n, OOO_DB_ACQUIRE, RUN_RECORD);
  int d = node_new(n, OOO_DB_DESTROY, RUN_RECORD);
  int r = node_new(n, OOO_DB_READ, RUN_RECORD);
  int r2 = node_new(n, OOO_DB_READ, RUN_RECORD);
  main_install(b);
  main_frame(b, 1, -1);
  compare();
  step("lookups of block %d in its window", b);
  arts_guid_t g = M.names[n].g;
  arts_shared_ptr_t h = arts_route_table_lookup_db(g);
  if (h != NULL) {
    failf("a lookup of %lx hits the block in its window", (unsigned long)g);
  }
  if (arts_route_table_live(M.blocks[b].cb, g)) {
    failf("the block in its window reads as live");
  }
  arts_guid_t wt = (arts_guid_t)arts_route_window_tag(g);
  if (slot_of(wt) != NULL) {
    failf("a slot publishes the window tag of %lx", (unsigned long)g);
  }
  h = arts_route_table_lookup(wt);
  if (h != NULL) {
    failf("a lookup of the window tag of %lx hits", (unsigned long)g);
  }
  const int parkers[3] = {p, a, d};
  for (int i = 0; i < 3; i++) {
    main_send(parkers[i]);
    if (t_main_parks != 1u) {
      failf("the %s's entry parked it %u times in the window",
            kind_name(M.nodes[parkers[i]].kind), t_main_parks);
    }
  }
  main_send(r);
  M.end_read_block = b;
  M.end_read_node = r2;
  atomic_store_explicit(&g_end_read, r2, memory_order_relaxed);
  atomic_store_explicit(&g_end_read_block, b, memory_order_relaxed);
  ENDER->block = b;
  do_stage(ENDER, &ENDER3[0], job_finish);
  do_stage(ENDER, &ENDER3[1], job_finish);
  do_stage(ENDER, &ENDER3[2], job_finish);
  main_install(block_new(n));
  merge_end();
  printf("ok   %s\n", g_scenario);
  actors_stop();
}

/* A round that begins and ends between an install's CAS and its home store
 * (the end finds the slot by its key): the early nodes are re-driven to a
 * reservation of the name, the name is given once, and the install's drain,
 * meeting a block that is no longer live, sends them on by their name; the
 * name's next install runs them. */
static void scenario_end_before_home(void) {
  g_scenario = "a round that ends before its block's home is stored";
  actors_start();
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int r = node_new(n, OOO_DB_READ, RUN_RECORD);
  int p = node_new(n, OOO_DB_PACKET, RUN_RECORD);
  main_send(r);
  main_send(p);
  INST->block = b;
  do_stage(INST, &INSTALL_TO_CAS, job_arrive);
  main_frame(b, 0, -1);
  compare();
  do_stage(INST, &INSTALL_HOME_DRAIN, job_arrive);
  main_install(block_new(n));
  merge_end();
  printf("ok   %s\n", g_scenario);
  actors_stop();
}

/* A home-rank destroy parked before the install runs in the install's drain
 * and begins the block's round there: with the round left open, a read later
 * in the drain is answered GONE and a packet parks in the window; with the
 * round ended inside the drain, both park on a reservation of the name.  The
 * destroy parked while the install is between its CAS and its home store runs
 * the same way, once the home is stored. */
static void scenario_destroy_in_drain(void) {
  g_scenario = "a destroy run by the install's drain";
  actors_start();
  for (int k = 0; k < 2; k++) {
    merge_begin();
    int n = name_new();
    int b = block_new(n);
    int d =
        node_new(n, OOO_DB_DESTROY, k == 0 ? RUN_ROUND_OPEN : RUN_ROUND_END);
    int r = node_new(n, OOO_DB_READ, RUN_RECORD);
    int p = node_new(n, OOO_DB_PACKET, RUN_RECORD);
    main_send(d);
    main_send(r);
    main_send(p);
    main_install(b);
    if (k == 0) {
      main_answer(b);
    }
    main_install(block_new(n));
    merge_end();
    printf("ok   %s: the round %s\n", g_scenario,
           k == 0 ? "left open" : "ended inside the drain");
  }

  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int d = node_new(n, OOO_DB_DESTROY, RUN_ROUND_OPEN);
  int r = node_new(n, OOO_DB_READ, RUN_RECORD);
  INST->block = b;
  do_stage(INST, &INSTALL_TO_CAS, job_arrive);
  main_send(d);
  main_send(r);
  do_stage(INST, &INSTALL_HOME_DRAIN, job_arrive);
  main_answer(b);
  merge_end();
  printf("ok   %s: parked on a block installed and not yet live\n", g_scenario);
  actors_stop();
}

/* Two names whose slots share a route window. */
static arts_guid_t collide(arts_guid_t g, bool event) {
  arts_route_table_t *t = arts_get_route_table(g);
  uint64_t w = get_route_table_key((uint64_t)g, t->shift);
  for (uint64_t k = (uint64_t)1 << 20; k < ((uint64_t)1 << 20) + 200000u; k++) {
    arts_guid_t c = event ? ARTS_GUID_MAKE_FLAT(ARTS_GUID_EVENT, 0u, k)
                          : arts_db_name_make(0u, KINDS_CLASS, k);
    if (arts_get_route_table(c) == t &&
        get_route_table_key((uint64_t)c, t->shift) == w) {
      return c;
    }
  }
  failf("no GUID shares the route window of %lx", (unsigned long)g);
  return 0;
}

/* A parker of one name holds its lookup of the name's empty reservation while
 * the name's block lives and is destroyed and another name takes the returned
 * slot; its push lands on that slot.  The other name's install drains it and
 * sends it on by its own name; it never runs on the other name's block, and
 * the first name's next install runs it. */
static void scenario_other_name(void) {
  g_scenario = "a node on a slot that changed hands";
  actors_start();
  merge_begin();
  int n1 = name_new();
  int n2 = name_add(collide(M.names[n1].g, false));
  int b1 = block_new(n1);
  int b2 = block_new(n2);
  int x = node_new(n1, OOO_DB_PACKET, RUN_RECORD);
  int y = node_new(n2, OOO_DB_READ, RUN_RECORD);
  P1->node = x;
  do_stage(P1, &PARKER4[0], job_send);
  main_install(b1);
  main_frame(b1, 0, -1);
  compare();
  main_send(y);
  if (M.names[n2].slot != ref_phys(P1->m.slot)) {
    failf("the second name's reservation did not take the slot the first "
          "returned");
  }
  do_stage(P1, &PARKER4[1], job_send);
  main_install(b2);
  do_stage(P1, &PARKER4[2], job_send);
  do_stage(P1, &PARKER4[3], job_send);
  main_install(block_new(n1));
  merge_end();
  printf("ok   %s\n", g_scenario);
  actors_stop();
}

/* A parker stalled across a whole block's life: its push precedes the
 * block's install, whose drain runs its node; the block is destroyed, an
 * event takes the returned slot, and the parker's re-read pins the event,
 * whose retire then clears its tag.  The re-read decides from the tag alone,
 * reading nothing of the event as a block (the event's storage ends where a
 * page that may not be touched begins), and drains the slot it no longer
 * names. */
static void scenario_stale_pin(void) {
  g_scenario = "a re-read pinning an object of another kind";
  actors_start();
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int x = node_new(n, OOO_DB_PACKET, RUN_RECORD);
  P1->node = x;
  do_stage(P1, &PARKER4[0], job_send);
  do_stage(P1, &PARKER4[1], job_send);
  main_install(b);
  main_frame(b, 0, -1);
  compare();

  step("an event takes the returned slot");
  arts_guid_t e = collide(M.names[n].g, true);
  void *obj = event_storage();
  atomic_store_explicit(&g_event_deleted, 0, memory_order_relaxed);
  arts_shared_ptr_t ecb = arts_route_table_make_handle(obj, e, ARTS_GUID_EVENT);
  arts_shared_ptr_t ekeep = arts_shared_copy(ecb);
  if (!install_if_absent(ecb, e)) {
    failf("the event's install lost");
  }
  if (slot_of(e) != ref_phys(P1->m.slot)) {
    failf("the event did not take the slot the block returned");
  }
  compare();
  do_stage(P1, &PARKER4[2], job_send);
  step("the event's retire");
  struct sigaction fault, before;
  memset(&fault, 0, sizeof(fault));
  fault.sa_handler = past_storage;
  sigemptyset(&fault.sa_mask);
  (void)sigaction(SIGSEGV, &fault, &before);
  if (shared_refs(ecb) != 2 || !shared_in_slot(ecb)) {
    failf("the re-read did not pin the event");
  }
  if (!arts_route_table_set_destroyed_if(e, ecb)) {
    failf("the event's retire lost");
  }
  compare();
  do_stage(P1, &PARKER4[3], job_send);
  (void)sigaction(SIGSEGV, &before, NULL);
  step("the event's last reference");
  if (shared_refs(ecb) != 1 || shared_in_slot(ecb) ||
      arts_shared_tag(ecb) != 0u) {
    failf("the re-read's pin of the event is not released");
  }
  arts_shared_release(&ekeep);
  if (atomic_load_explicit(&g_event_deleted, memory_order_relaxed) != 1 ||
      slot_of(e) != NULL) {
    failf("the event was not deleted once with its last reference");
  }
  merge_end();
  printf("ok   %s\n", g_scenario);
  actors_stop();
}

/* One parker against the round's end: every order of its key check, value
 * load, decision, push, re-read and decision on it against the end's removal,
 * re-drive and give.  A read that decides on the window is answered GONE;
 * every other node, and a read that decides after the removal, parks on a
 * reservation of the name and runs on the name's next block.  A node pushed
 * onto the slot the end returned, after the end's re-drive, is drained by its
 * own re-read, whose key check finds the slot no longer names it. */
struct end_tally {
  ooo_kind_t kind;
  unsigned long gone, rerun, key_drained;
};

static void body_end_order(struct lane *l, int nl, const int *seq, int total,
                           void *vctx) {
  struct end_tally *c = (struct end_tally *)vctx;
  merge_begin();
  int n = name_new();
  int b = block_new(n);
  int x = node_new(n, c->kind, RUN_RECORD);
  snprintf(g_order, sizeof(g_order), "setup");
  main_install(b);
  main_frame(b, 1, -1);
  compare();
  P1->node = x;
  ENDER->block = b;
  run_merge(l, nl, seq, total);
  c->key_drained += P1->m.key_drained;
  if (M.nodes[x].st == MN_PARKED) {
    main_install(block_new(n));
    c->rerun++;
  } else if (M.nodes[x].st == MN_GONE) {
    c->gone++;
  } else {
    failf("the reference leaves node %d neither parked nor answered", x);
  }
  merge_end();
}

static void scenario_end_order(void) {
  g_scenario = "one parker against the round's end";
  actors_start();
  static const ooo_kind_t kinds[2] = {OOO_DB_READ, OOO_DB_PACKET};
  for (int k = 0; k < 2; k++) {
    struct end_tally c = {kinds[k], 0u, 0u, 0u};
    struct lane l[2] = {{P1, PARKER6, 6, job_send},
                        {ENDER, ENDER3, 3, job_finish}};
    unsigned long before = g_merges;
    merges(l, 2, body_end_order, &c);
    g_order[0] = '\0';
    step("the tally of kind %s", kind_name(kinds[k]));
    if (c.rerun == 0u || c.key_drained == 0u ||
        (kinds[k] == OOO_DB_READ && c.gone == 0u)) {
      failf("not every outcome occurs: %lu answered GONE, %lu run on the "
            "next block, %lu drained by their re-read's key check",
            c.gone, c.rerun, c.key_drained);
    }
    printf("ok   %s, kind %s: %lu orders (%lu answered GONE, %lu run on the "
           "next block, %lu of them drained by their re-read's key check)\n",
           g_scenario, kind_name(kinds[k]), g_merges - before, c.gone, c.rerun,
           c.key_drained);
  }
  actors_stop();
}

static void rt_init(void) {
  arts_thread_info.thread_id = 0u;
  arts_node_info.total_thread_count = 1u;
  arts_guid_node_geometry_init();
  arts_route_table_node_init(64u, 6u);
  arts_route_table_register_deleter(ARTS_GUID_DB, block_deleter);
  arts_route_table_register_deleter(ARTS_GUID_EVENT, event_deleter);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(THREADS);
#endif
}

struct scenario {
  const char *name;
  void (*run)(void);
};

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  rt_init();
  static const struct scenario all[] = {
      {"window_tag", scenario_window_tag},
      {"install_order", scenario_install_order},
      {"two_parkers", scenario_two_parkers},
      {"covered_read", scenario_covered_read},
      {"window_kinds", scenario_window_kinds},
      {"end_before_home", scenario_end_before_home},
      {"destroy_in_drain", scenario_destroy_in_drain},
      {"other_name", scenario_other_name},
      {"stale_pin", scenario_stale_pin},
      {"end_order", scenario_end_order},
  };
  size_t ran = 0u;
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
    if (argc > 1 && strcmp(argv[1], all[i].name) != 0) {
      continue;
    }
    all[i].run();
    ran++;
  }
  g_scenario = "end";
  g_order[0] = '\0';
  step("the run's end");
  if (ran == 0u) {
    failf("no scenario is named %s", argv[1]);
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_reclaim();
#endif
  arts_route_table_node_cleanup();
  long live = atomic_load_explicit(&g_live_allocs, memory_order_relaxed);
  if (live != 0) {
    failf("%ld runtime allocation(s) left", live);
  }
  printf("PASS ooo_db_kinds_units: %zu scenario(s), %lu orders\n", ran,
         g_merges);
  return 0;
}
