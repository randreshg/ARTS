/* SPDX-License-Identifier: Apache-2.0
 *
 * db_names_mt — the allocator of data-block names under concurrency, driven
 * through its test hooks.
 *
 * Every class is shrunk to at most 1,024 slots and the geometry to 8-bit
 * chunks, two chunks to a segment and four segment pointers to a page, so a
 * class of a few hundred slots has four levels.  Threads are runtime threads
 * (a table of magazines under a thread id) or foreign (neither).  A hook
 * parks a thread at a named site until the test releases it; a gate holds the
 * first arrivals at a site until all have come.  Shapes (the first argument;
 * none runs every shape in turn and then checks that every decision site was
 * reached):
 *
 *   exact_full  takers and givers of a class held within one refill of full
 *               (a pool of tokens, one per name a taker may be owed, returned
 *               after a give has added), 8 runtime and 1 foreign thread, with
 *               magazines of 0 and 64 names and scheduling fuzz, a giver
 *               delayed between its publication and its add: no take is
 *               refused while a name is free and no taker reaches the bound;
 *   full_end    in forked children: the refusal's text at a truly full class,
 *               and a giver stopped between its publication and its add while
 *               the class shows nothing free (the take is refused with the
 *               refusal's text, not made to wait for a name no structure
 *               shows);
 *   stress      8 runtime and 2 foreign threads take and give at random with
 *               a flag per slot, the census and conservation checked at
 *               barriers and at the end (under the name quarantine also with
 *               rings of 3 and 5 names and the issued bits against the
 *               flags);
 *   emptier     a taker that empties a unit is parked before its clear, inside
 *               its window and before its re-mark, at every pair of adjacent
 *               levels, while a giver gives under the unit, a giver is parked
 *               inside its climb, and a second taker scans the unit: no free
 *               name is lost and every one is found afterwards;
 *   bound       a spent frontier, fewer free names than reserved and an
 *               emptier parked inside its window past a shortened bound: the
 *               run ends with the diagnostic (forked); with fresh names left
 *               the same parked emptier delays nobody;
 *   depot       a flush on one thread refilled on another, a full and an
 *               empty depot, an entry left partial, a claim of an entry
 *               another reader still copies, a fill that meets a reader before
 *               its drop, a claim whose swap fails, a foreign taker of one name
 *               of a larger entry;
 *   depot_race  a fill raced with a last reader's drop (ThreadSanitizer), a
 *               first use of a class raced by several threads;
 *   cost        the shared writes of each operation under the stated bound of
 *               its workload: a give or take that stays in a magazine writes
 *               nothing, a flush into the depot three words, a flush into the
 *               bitmap one per distinct word per level and one add, a refill
 *               from an entry three, from the frontier two, and a class with
 *               no magazine 2 (levels + 1) per name given back and taken.
 *
 * No runtime: guid.c and db_names.c are #include'd with libc-backed shims that
 * count the allocations still live.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 3;
unsigned int arts_global_rank_count = 4;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(rc ? rc : 70);
}

static _Atomic(long) g_live;
void *arts_malloc(size_t s) {
  atomic_fetch_add_explicit(&g_live, 1, memory_order_relaxed);
  return malloc(s);
}
void *arts_calloc(size_t n, size_t s) {
  atomic_fetch_add_explicit(&g_live, 1, memory_order_relaxed);
  return calloc(n, s);
}
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    return NULL;
  }
  memset(p, 0, n * s);
  atomic_fetch_add_explicit(&g_live, 1, memory_order_relaxed);
  return p;
}
void arts_free(void *p) {
  if (p != NULL) {
    atomic_fetch_sub_explicit(&g_live, 1, memory_order_relaxed);
  }
  free(p);
}

#include "arts/gas/db_names.h"

/* The class under test, the geometry and the seams. */
#define TCLS 100u
#define SLOT_CAP 1024u
static uint64_t g_slots = 300;
static unsigned g_mag = 0;
static unsigned g_entries = 0; /* 0: the formula */
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
static unsigned g_ring = 0; /* the class's ring size */
#define ARTS_DB_NAMES_RING_OF(cls, s, t)                                       \
  ((cls) == TCLS ? g_ring : arts_db_names_ring_size((s), (t)))
#define CENSUS_RINGS(c) ((c).rings)
#else
#define CENSUS_RINGS(c) ((uint64_t)0)
#endif
static uint64_t g_wait_ns = 5000000000ull;

#define ARTS_DB_NAMES_CHUNK_SHIFT 3
#define ARTS_DB_NAMES_SEGMENT_SHIFT 1
#define ARTS_DB_NAMES_PAGE_SHIFT 2
#define ARTS_DB_NAMES_SLOTS_OF(cls, s)                                         \
  ((cls) == TCLS ? g_slots : ((s) < SLOT_CAP ? (s) : (uint64_t)SLOT_CAP))
#define ARTS_DB_NAMES_MAGAZINE_OF(cls, s, t)                                   \
  ((cls) == TCLS ? g_mag : arts_db_names_magazine_size((s), (t)))
#define ARTS_DB_NAMES_DEPOT_OF(cls, t)                                         \
  ((cls) == TCLS && g_entries != 0 ? g_entries                                 \
                                   : arts_db_names_depot_entries(t))
#define ARTS_DB_NAMES_WAIT_NS g_wait_ns

static void mt_point(unsigned site, unsigned cls, uint64_t arg);
static void mt_window(unsigned site, unsigned cls, uint64_t arg);
static void mt_write(unsigned site, unsigned cls);
#define ARTS_DB_NAMES_POINT(site, cls, arg)                                    \
  mt_point((unsigned)(site), (unsigned)(cls), (uint64_t)(arg))
#define ARTS_DB_NAMES_WINDOW(site, cls, arg)                                   \
  mt_window((unsigned)(site), (unsigned)(cls), (uint64_t)(arg))
#define ARTS_DB_NAMES_WRITE(site, cls) mt_write((unsigned)(site), (unsigned)(cls))

#include "../../libs/src/core/gas/guid.c"

#include "../../libs/src/core/gas/db_names.c"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL db_names_mt: " __VA_ARGS__);                   \
    _exit(1);                                                                  \
  } while (0)

#define LU(x) ((unsigned long)(x))

/* ── Hooks ────────────────────────────────────────────────────────────────── */

#define ANYV (-1)
#define SITES 17
#define TRAPS 8
#define TRAP_TIMEOUT_NS (120ull * 1000000000ull)

struct trap_s {
  _Atomic(int) armed;
  int site;
  int tag;
  int64_t arg;
  int gate;    /* 0: park until released; n: until n arrivals or released */
  int maxpark; /* only the first arrivals are held */
  _Atomic(int) hits;
  _Atomic(int) go;
};
static struct trap_s g_trap[TRAPS];
static _Atomic(uint64_t) g_site_hits[SITES];
static unsigned g_fuzz_pct;
static int g_delay_site = -1;
static unsigned g_delay_every;
static unsigned g_delay_us;

static _Thread_local int t_tag = 0;
static _Thread_local uint64_t t_rng;
static _Thread_local uint64_t t_writes;
static _Thread_local uint64_t t_maxpass;
static _Thread_local uint64_t t_site_writes[SITES];

static uint64_t rnd(void) {
  if (t_rng == 0) {
    t_rng = 0x9e3779b97f4a7c15ull ^ ((uint64_t)(unsigned)t_tag << 32) ^
            (uint64_t)(uintptr_t)&t_rng;
  }
  t_rng ^= t_rng << 13;
  t_rng ^= t_rng >> 7;
  t_rng ^= t_rng << 17;
  return t_rng;
}

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* A thread that waits for another sleeps between looks: a parked thread or an
 * idle actor takes no CPU a runner needs. */
static void nap(void) {
  struct timespec ts = {0, 30000};
  nanosleep(&ts, NULL);
}

/* An inline hook runs a function on the thread that reaches the site, once,
 * inside the hook: the operation in progress stands still while the function
 * runs another operation to its end, the interleaving of a thread parked at
 * that site with another thread running. */
typedef void (*inl_fn)(void *);
struct inl_s {
  _Atomic(int) armed;
  int site;
  int64_t arg;
  inl_fn fn;
  void *ctx;
};
static struct inl_s g_inl[4];
static _Thread_local int t_in_inl;

static void inl_arm(int i, int site, int64_t arg, inl_fn fn, void *ctx) {
  struct inl_s *h = &g_inl[i];
  atomic_store_explicit(&h->armed, 0, memory_order_release);
  h->site = site;
  h->arg = arg;
  h->fn = fn;
  h->ctx = ctx;
  atomic_store_explicit(&h->armed, 1, memory_order_release);
}

/* Disarms every inline hook and returns how many were never reached. */
static int inl_off(void) {
  int pending = 0;
  for (int i = 0; i < 4; i++) {
    pending += atomic_exchange_explicit(&g_inl[i].armed, 0,
                                        memory_order_acq_rel);
  }
  return pending;
}

static void hook_inline(unsigned site, uint64_t arg) {
  if (t_in_inl) {
    return;
  }
  for (int i = 0; i < 4; i++) {
    struct inl_s *h = &g_inl[i];
    if (atomic_load_explicit(&h->armed, memory_order_acquire) &&
        h->site == (int)site && (h->arg == ANYV || h->arg == (int64_t)arg) &&
        atomic_exchange_explicit(&h->armed, 0, memory_order_acq_rel)) {
      t_in_inl = 1;
      h->fn(h->ctx);
      t_in_inl = 0;
    }
  }
}

static void trap_arm(int i, int site, int tag, int64_t arg, int gate,
                     int maxpark) {
  struct trap_s *t = &g_trap[i];
  atomic_store_explicit(&t->armed, 0, memory_order_release);
  t->site = site;
  t->tag = tag;
  t->arg = arg;
  t->gate = gate;
  t->maxpark = maxpark;
  atomic_store_explicit(&t->hits, 0, memory_order_relaxed);
  atomic_store_explicit(&t->go, 0, memory_order_relaxed);
  atomic_store_explicit(&t->armed, 1, memory_order_release);
}

static void trap_release(int i) {
  atomic_store_explicit(&g_trap[i].go, 1, memory_order_release);
}

static void trap_off(int i) {
  atomic_store_explicit(&g_trap[i].go, 1, memory_order_release);
  atomic_store_explicit(&g_trap[i].armed, 0, memory_order_release);
}

static void trap_wait(int i, int hits) {
  uint64_t t0 = now_ns();
  while (atomic_load_explicit(&g_trap[i].hits, memory_order_acquire) < hits) {
    if (now_ns() - t0 > TRAP_TIMEOUT_NS) {
      FAIL("trap %d: no arrival at site %d\n", i, g_trap[i].site);
    }
    nap();
  }
}

static void hook_traps(unsigned site, uint64_t arg) {
  for (int i = 0; i < TRAPS; i++) {
    struct trap_s *t = &g_trap[i];
    if (!atomic_load_explicit(&t->armed, memory_order_acquire) ||
        t->site != (int)site || (t->tag != ANYV && t->tag != t_tag) ||
        (t->arg != ANYV && t->arg != (int64_t)arg)) {
      continue;
    }
    int n = atomic_fetch_add_explicit(&t->hits, 1, memory_order_acq_rel) + 1;
    if (n > t->maxpark) {
      continue;
    }
    uint64_t t0 = now_ns();
    for (;;) {
      if (atomic_load_explicit(&t->go, memory_order_acquire)) {
        break;
      }
      if (t->gate > 0 &&
          atomic_load_explicit(&t->hits, memory_order_acquire) >= t->gate) {
        break;
      }
      if (now_ns() - t0 > TRAP_TIMEOUT_NS) {
        FAIL("a thread parked at site %u was never released\n", site);
      }
      nap();
    }
  }
}

static void hook_common(unsigned site, unsigned cls, uint64_t arg, bool point) {
  if (cls != TCLS) {
    return;
  }
  atomic_fetch_add_explicit(&g_site_hits[site], 1, memory_order_relaxed);
  if (site == ARTS_DB_NAMES_AT_PASS && arg > t_maxpass) {
    t_maxpass = arg;
  }
  if (point) {
    if (g_fuzz_pct != 0 && rnd() % 100 < g_fuzz_pct) {
      nap();
      if (rnd() % 64 == 0) {
        struct timespec ts = {0, 20000};
        nanosleep(&ts, NULL);
      }
    }
    if ((int)site == g_delay_site && g_delay_every != 0 &&
        rnd() % g_delay_every == 0) {
      struct timespec ts = {0, (long)g_delay_us * 1000};
      nanosleep(&ts, NULL);
    }
  }
  hook_traps(site, arg);
  hook_inline(site, arg);
}

static void mt_point(unsigned site, unsigned cls, uint64_t arg) {
  hook_common(site, cls, arg, true);
}

static void mt_window(unsigned site, unsigned cls, uint64_t arg) {
  hook_common(site, cls, arg, false);
}

static void mt_write(unsigned site, unsigned cls) {
  if (cls == TCLS) {
    t_writes++;
    t_site_writes[site]++;
  }
}

/* ── Threads ──────────────────────────────────────────────────────────────── */

struct th_s {
  pthread_t t;
  int tag;
  unsigned tid;
  bool runtime;
  void (*fn)(void *);
  void *arg;
};

static void *th_main(void *p) {
  struct th_s *s = (struct th_s *)p;
  t_tag = s->tag;
  arts_thread_info.thread_id = s->tid;
  arts_thread_info.group_pos = s->tid;
  if (s->runtime) {
    arts_db_names_thread_init();
  }
  s->fn(s->arg);
  return NULL;
}

static void th_start(struct th_s *s, int tag, unsigned tid, bool runtime,
                     void (*fn)(void *), void *arg) {
  s->tag = tag;
  s->tid = tid;
  s->runtime = runtime;
  s->fn = fn;
  s->arg = arg;
  if (pthread_create(&s->t, NULL, th_main, s) != 0) {
    FAIL("pthread_create\n");
  }
}

static void th_join(struct th_s *s) { pthread_join(s->t, NULL); }

/* An actor: a thread that performs the commands main sends it, one at a time,
 * so a sequence of operations on several threads is deterministic. */
enum { CMD_NONE, CMD_TAKE, CMD_GIVE, CMD_EXIT };

struct actor_s {
  struct th_s th;
  _Atomic(int) cmd;
  _Atomic(int) done;
  _Atomic(int) ready; /* its thread registered */
  uint64_t n;
  uint64_t *buf;
  uint64_t writes;   /* of the last command */
  uint64_t installs; /* of them, pointer installs */
  uint64_t maxpass;  /* the latest pass an obtain of the command reached */
};

/* The flags of the class under test: one per slot, set while a name is
 * issued.  A take sets it before the name is used and a give clears it before
 * the name is published, so a flag found in the wrong state is a name issued
 * twice or given twice. */
static _Atomic(uint8_t) *g_flags;
static uint64_t g_flag_slots;

/* Of a class's slots on this rank h, every other rank r holds the share
 * [r k, (r + 1) k), k = floor(slots / (64 R)), which no take returns; the
 * allocator holds the rest, slots' = slots - (R - 1) k. */
#define SHARE_F 64u
static uint64_t share_of(uint64_t slots) {
  return slots / ((uint64_t)SHARE_F * arts_global_rank_count);
}
static uint64_t home_slots(uint64_t slots) {
  return slots - (uint64_t)(arts_global_rank_count - 1u) * share_of(slots);
}
static bool in_share(uint64_t slots, uint64_t s) {
  uint64_t k = share_of(slots), own = (uint64_t)arts_global_rank_id * k;
  return s < (uint64_t)arts_global_rank_count * k && !(s >= own && s < own + k);
}

static void flag_take(uint64_t s) {
  if (s >= g_flag_slots) {
    FAIL("a take returned slot %lu of %lu\n", LU(s), LU(g_flag_slots));
  }
  if (in_share(g_flag_slots, s)) {
    FAIL("a take returned slot %lu, in another rank's share\n", LU(s));
  }
  if (atomic_exchange_explicit(&g_flags[s], 1, memory_order_acq_rel) != 0) {
    FAIL("slot %lu issued twice\n", LU(s));
  }
}

static void flag_give(uint64_t s) {
  if (atomic_exchange_explicit(&g_flags[s], 0, memory_order_acq_rel) == 0) {
    FAIL("slot %lu given while not issued\n", LU(s));
  }
}

static uint64_t flags_set(void) {
  uint64_t n = 0;
  for (uint64_t i = 0; i < g_flag_slots; i++) {
    n += atomic_load_explicit(&g_flags[i], memory_order_acquire) != 0;
  }
  return n;
}

static void actor_loop(void *p) {
  struct actor_s *a = (struct actor_s *)p;
  atomic_store_explicit(&a->ready, 1, memory_order_release);
  for (;;) {
    int c;
    while ((c = atomic_load_explicit(&a->cmd, memory_order_acquire)) ==
           CMD_NONE) {
      nap();
    }
    if (c == CMD_EXIT) {
      return;
    }
    uint64_t w0 = t_writes, i0 = t_site_writes[ARTS_DB_NAMES_AT_INSTALL];
    t_maxpass = 0;
    for (uint64_t i = 0; i < a->n; i++) {
      if (c == CMD_TAKE) {
        a->buf[i] = arts_db_names_take(TCLS);
        flag_take(a->buf[i]);
      } else {
        flag_give(a->buf[i]);
        arts_db_names_give_slot(TCLS, a->buf[i]);
      }
    }
    a->writes = t_writes - w0;
    a->maxpass = t_maxpass;
    a->installs = t_site_writes[ARTS_DB_NAMES_AT_INSTALL] - i0;
    atomic_store_explicit(&a->cmd, CMD_NONE, memory_order_relaxed);
    atomic_store_explicit(&a->done, 1, memory_order_release);
  }
}

static void actor_start(struct actor_s *a, int tag, unsigned tid,
                        bool runtime) {
  atomic_store_explicit(&a->cmd, CMD_NONE, memory_order_relaxed);
  atomic_store_explicit(&a->done, 1, memory_order_relaxed);
  atomic_store_explicit(&a->ready, 0, memory_order_relaxed);
  th_start(&a->th, tag, tid, runtime, actor_loop, a);
  while (!atomic_load_explicit(&a->ready, memory_order_acquire)) {
    nap();
  }
}

static void actor_send(struct actor_s *a, int cmd, uint64_t n, uint64_t *buf) {
  a->n = n;
  a->buf = buf;
  atomic_store_explicit(&a->done, 0, memory_order_relaxed);
  atomic_store_explicit(&a->cmd, cmd, memory_order_release);
}

static void actor_wait(struct actor_s *a) {
  uint64_t t0 = now_ns();
  while (!atomic_load_explicit(&a->done, memory_order_acquire)) {
    if (now_ns() - t0 > TRAP_TIMEOUT_NS) {
      FAIL("an actor's command never ended\n");
    }
    nap();
  }
}

static void actor_do(struct actor_s *a, int cmd, uint64_t n, uint64_t *buf) {
  actor_send(a, cmd, n, buf);
  actor_wait(a);
}

static void actor_stop(struct actor_s *a) {
  atomic_store_explicit(&a->cmd, CMD_EXIT, memory_order_release);
  th_join(&a->th);
}

/* ── The class under test ─────────────────────────────────────────────────── */

static unsigned g_threads = 12;

static void names_up(uint64_t slots, unsigned mag) {
  g_slots = slots;
  g_mag = mag;
  g_flag_slots = slots;
  g_flags = (_Atomic(uint8_t) *)calloc(slots + 1, 1);
  for (int i = 0; i < TRAPS; i++) {
    atomic_store_explicit(&g_trap[i].armed, 0, memory_order_relaxed);
  }
  arts_node_info.total_thread_count = g_threads;
  arts_thread_info.thread_id = 0;
  arts_thread_info.group_pos = 0;
  t_tag = 0;
  arts_db_names_node_init();
}

static void names_down(void) {
  arts_db_names_teardown();
  free((void *)g_flags);
  g_flags = NULL;
  g_entries = 0;
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  g_ring = 0;
#endif
  g_fuzz_pct = 0;
  g_delay_site = -1;
  g_wait_ns = 5000000000ull;
  if (atomic_load_explicit(&g_live, memory_order_relaxed) != 0) {
    FAIL("%ld allocations of the allocator live after its teardown\n",
         atomic_load_explicit(&g_live, memory_order_relaxed));
  }
}

/* The identity and conservation at a quiescent point: every take and give has
 * returned, and every name is issued (a flag), in a magazine, free, or
 * another rank's share, handed out and not created (leased). */
static struct arts_db_names_census_s quiesce(const char *where) {
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(TCLS, &c, why, sizeof(why))) {
    FAIL("%s: census: %s\n", where, why);
  }
  uint64_t issued = flags_set();
  if (c.avail != c.fresh + c.entries + c.bits) {
    FAIL("%s: avail %lu != fresh %lu + entries %lu + bits %lu\n", where,
         LU(c.avail), LU(c.fresh), LU(c.entries), LU(c.bits));
  }
  if (c.leased != g_flag_slots - home_slots(g_flag_slots)) {
    FAIL("%s: leased %lu, not the other ranks' shares %lu\n", where,
         LU(c.leased), LU(g_flag_slots - home_slots(g_flag_slots)));
  }
  if (c.avail + c.magazines + CENSUS_RINGS(c) + issued + c.leased !=
      g_flag_slots) {
    FAIL("%s: avail %lu + magazines %lu + rings %lu + issued %lu + leased %lu "
         "!= %lu slots\n",
         where, LU(c.avail), LU(c.magazines), LU(CENSUS_RINGS(c)), LU(issued),
         LU(c.leased), LU(g_flag_slots));
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  if (c.issued != issued || arts_db_names_issued() != issued) {
    FAIL("%s: the issued bits hold %lu names and the count %lu, the flags "
         "%lu\n",
         where, LU(c.issued), LU(arts_db_names_issued()), LU(issued));
  }
#endif
  return c;
}

/* Takes every name that is free to a foreign thread (those in avail; a
 * runtime thread's magazine holds its names out of reach), one at a time on
 * the calling thread, each of which must succeed: a name lost to the bitmap's
 * covering bits is owed and never found. */
static void drain_all(const char *where) {
  struct arts_db_names_census_s c = quiesce(where);
  const uint64_t want = c.avail;
  for (uint64_t i = 0; i < want; i++) {
    flag_take(arts_db_names_take(TCLS));
  }
  c = quiesce(where);
  if (c.avail != 0 ||
      flags_set() + c.magazines + CENSUS_RINGS(c) != home_slots(g_flag_slots)) {
    FAIL("%s: after taking every free name avail %lu, issued %lu, magazines "
         "%lu, rings %lu of %lu\n",
         where, LU(c.avail), LU(flags_set()), LU(c.magazines),
         LU(CENSUS_RINGS(c)), LU(g_flag_slots));
  }
}

/* ── Forked children (run-ending diagnostics) ─────────────────────────────── */

typedef void (*child_fn)(void);

static int run_child(child_fn fn, char *out, size_t cap) {
  int fds[2];
  if (pipe(fds) != 0) {
    FAIL("pipe\n");
  }
  (void)fflush(NULL);
  pid_t pid = fork();
  if (pid < 0) {
    FAIL("fork\n");
  }
  if (pid == 0) {
    close(fds[0]);
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    close(fds[1]);
    alarm(240);
    fn();
    _exit(0);
  }
  close(fds[1]);
  size_t n = 0;
  for (;;) {
    char sink[512];
    char *dst = n + 1 < cap ? out + n : sink;
    size_t room = n + 1 < cap ? cap - 1 - n : sizeof(sink);
    ssize_t r = read(fds[0], dst, room);
    if (r <= 0) {
      break;
    }
    if (n + 1 < cap) {
      n += (size_t)r;
    }
  }
  out[n] = 0;
  close(fds[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static void expect_end(child_fn fn, const char *what, const char *text) {
  char out[8192];
  int rc = run_child(fn, out, sizeof(out));
  if (rc != 1) {
    FAIL("%s: the child ended with status %d, expected the run's end (1)\n"
         "output: %s\n",
         what, rc, out);
  }
  if (strstr(out, text) == NULL) {
    FAIL("%s: the diagnostic lacks \"%s\"\noutput: %s\n", what, text, out);
  }
}

static void refusal_text(char *text, size_t n, uint64_t slots) {
  (void)slots;
  (void)snprintf(text, n,
                 "arts_db_create: no name of size class %u (blocks of %lu..%lu "
                 "bytes, stride %lu) is free on rank %u",
                 TCLS, LU(ARTS_DB_BOUND_OF_HINT(TCLS - 1u) + 1u),
                 LU(ARTS_DB_BOUND_OF_HINT(TCLS)),
                 LU(ARTS_DB_STRIDE_OF_HINT(TCLS)), arts_global_rank_id);
}

/* ── exact_full ───────────────────────────────────────────────────────────── */

struct ef_s {
  _Atomic(int64_t) tokens;
  unsigned iters;
  unsigned hold_max;
};

struct ef_worker_s {
  struct ef_s *ef;
  unsigned id;
  bool final_give;
};

static bool token_try(struct ef_s *ef) {
  int64_t t = atomic_load_explicit(&ef->tokens, memory_order_relaxed);
  while (t > 0) {
    if (atomic_compare_exchange_weak_explicit(&ef->tokens, &t, t - 1,
                                              memory_order_acq_rel,
                                              memory_order_relaxed)) {
      return true;
    }
  }
  return false;
}

static void ef_worker(void *p) {
  struct ef_worker_s *w = (struct ef_worker_s *)p;
  struct ef_s *ef = w->ef;
  uint64_t held[256];
  unsigned n = 0;
  for (unsigned it = 0; it < ef->iters; it++) {
    bool take = (rnd() % 100) < 58;
    if (take && n < ef->hold_max) {
      if (token_try(ef)) {
        uint64_t s = arts_db_names_take(TCLS);
        flag_take(s);
        held[n++] = s;
        continue;
      }
      take = false;
    }
    if (n > 0) {
      unsigned i = (unsigned)(rnd() % n);
      uint64_t s = held[i];
      held[i] = held[--n];
      flag_give(s);
      arts_db_names_give_slot(TCLS, s);
      atomic_fetch_add_explicit(&ef->tokens, 1, memory_order_release);
    } else {
      sched_yield();
    }
  }
  while (n > 0) {
    uint64_t s = held[--n];
    flag_give(s);
    arts_db_names_give_slot(TCLS, s);
    atomic_fetch_add_explicit(&ef->tokens, 1, memory_order_release);
  }
}

static void exact_full_run(uint64_t slots, unsigned mag, unsigned iters) {
  const unsigned runtime_threads = 8;
  struct ef_s ef;
  struct th_s th[9];
  struct ef_worker_s wk[9];
  names_up(slots, mag);
  g_fuzz_pct = 15;
  g_delay_site = ARTS_DB_NAMES_AT_ADD;
  g_delay_every = 24;
  g_delay_us = 150;
  /* A name a taker may be owed is a token; names sit in magazines out of
   * every other thread's reach, so those are no token's. */
  int64_t tokens = (int64_t)home_slots(slots) - (int64_t)runtime_threads * mag;
  if (mag != 0) {
    tokens -= 1;
  }
  atomic_store_explicit(&ef.tokens, tokens, memory_order_relaxed);
  ef.iters = iters;
  ef.hold_max = 100;
  for (unsigned i = 0; i < 9; i++) {
    wk[i].ef = &ef;
    wk[i].id = i;
    th_start(&th[i], (int)(i + 1), i + 1, i < runtime_threads, ef_worker,
             &wk[i]);
  }
  for (unsigned i = 0; i < 9; i++) {
    th_join(&th[i]);
  }
  struct arts_db_names_census_s c = quiesce("exact_full");
  if (flags_set() != 0) {
    FAIL("exact_full: %lu names still issued\n", LU(flags_set()));
  }
  if (c.avail + c.magazines + CENSUS_RINGS(c) != home_slots(slots)) {
    FAIL("exact_full: avail %lu + magazines %lu + rings %lu != slots' %lu\n",
         LU(c.avail), LU(c.magazines), LU(CENSUS_RINGS(c)),
         LU(home_slots(slots)));
  }
  names_down();
}

/* A truly full class: eight runtime threads take every name; the next take,
 * on a foreign thread, is refused. */
static uint64_t g_child_slots;
static unsigned g_child_mag;

static void child_truly_full(void) {
  names_up(g_child_slots, g_child_mag);
  struct actor_s act[8];
  uint64_t *buf[8];
  uint64_t per = home_slots(g_child_slots) / 8,
           rest = home_slots(g_child_slots) % 8;
  for (unsigned i = 0; i < 8; i++) {
    actor_start(&act[i], (int)(i + 1), i + 1, true);
    uint64_t n = per + (i < rest ? 1 : 0);
    buf[i] = (uint64_t *)calloc(n + 1, sizeof(uint64_t));
    actor_do(&act[i], CMD_TAKE, n, buf[i]);
  }
  (void)arts_db_names_take(TCLS);
  _exit(0);
}

/* A giver between its steps, and nothing else free: the class shows no free
 * name, so a take that runs beside it is refused, not made to wait for a name
 * no structure shows.  Its publication is the level-0 mark and its add comes
 * after it: stopped before the mark nothing is published or counted, stopped
 * before the add the name is published and not counted; a give that counted
 * first would show a name no bitmap holds at its first step. */
static int g_giver_site;

static void parked_giver_take(void *p) {
  (void)p;
  (void)arts_db_names_take(TCLS);
}

static void child_parked_giver(void) {
  g_wait_ns = 250000000ull;
  names_up(g_child_slots, 0);
  uint64_t slot = 0;
  for (uint64_t i = 0; i < home_slots(g_child_slots); i++) {
    uint64_t s = arts_db_names_take(TCLS);
    flag_take(s);
    if (i == 5) {
      slot = s;
    }
  }
  inl_arm(0, g_giver_site, g_giver_site == ARTS_DB_NAMES_AT_MARK ? 0 : ANYV,
          parked_giver_take, NULL);
  flag_give(slot);
  arts_db_names_give_slot(TCLS, slot);
  _exit(0);
}

static int shape_exact_full(void) {
  exact_full_run(300, 0, 30000);
  exact_full_run(1000, 64, 30000);
  exact_full_run(500, 2, 30000);
  return 0;
}

/* The class that is truly full, and the class whose one free name is between
 * its giver's publication and its add: the refusal's text, in forked
 * children. */
/* A reservation whose compare-and-swap fails reloads avail and tries again:
 * only a loaded zero refuses.  Another take runs to its end between the
 * reservation's load and its swap. */
static void reserve_other(void *p) {
  uint64_t *o = (uint64_t *)p;
  *o = arts_db_names_take(TCLS);
  flag_take(*o);
}

static int reserve_cas_retry(void) {
  uint64_t other = ~0ull;
  names_up(300, 0);
  for (unsigned i = 0; i < 100; i++) {
    flag_take(arts_db_names_take(TCLS));
  }
  inl_arm(0, ARTS_DB_NAMES_AT_RESERVE, ANYV, reserve_other, &other);
  uint64_t s = arts_db_names_take(TCLS);
  flag_take(s);
  if (inl_off() != 0 || other == ~0ull || other == s) {
    FAIL("reserve: a reservation beside another took %lu and %lu\n", LU(s),
         LU(other));
  }
  drain_all("reserve");
  names_down();
  return 0;
}

static int shape_full_end(void) {
  char text[200];
  (void)reserve_cas_retry();
  g_child_slots = 300;
  g_child_mag = 0;
  refusal_text(text, sizeof(text), g_child_slots);
  expect_end(child_truly_full, "full_end: a truly full class", text);
  /* Every thread takes whole refills (4 x 32 names), so no name is left in a
   * magazine: the class is full to the foreign thread that follows. */
  g_child_slots = 1024;
  g_child_mag = 64;
  refusal_text(text, sizeof(text), g_child_slots);
  expect_end(child_truly_full, "full_end: a truly full class (M = 64)", text);
  g_child_slots = 300;
  refusal_text(text, sizeof(text), g_child_slots);
  g_giver_site = ARTS_DB_NAMES_AT_MARK;
  expect_end(child_parked_giver, "full_end: a giver before its publication",
             text);
  g_giver_site = ARTS_DB_NAMES_AT_ADD;
  expect_end(child_parked_giver, "full_end: a giver between publication and add",
             text);
  return 0;
}

/* ── stress ───────────────────────────────────────────────────────────────── */

struct st_s {
  pthread_barrier_t bar;
  unsigned rounds;
  unsigned ops;
  unsigned hold_max;
  _Atomic(uint64_t) held_total;
  _Atomic(int) quit;
};

struct st_worker_s {
  struct st_s *st;
};

static void st_worker(void *p) {
  struct st_worker_s *w = (struct st_worker_s *)p;
  struct st_s *st = w->st;
  uint64_t held[128];
  unsigned n = 0;
  for (unsigned r = 0; r < st->rounds; r++) {
    for (unsigned k = 0; k < st->ops; k++) {
      bool take = n == 0 || (n < st->hold_max && (rnd() & 1));
      if (take) {
        uint64_t s = arts_db_names_take(TCLS);
        flag_take(s);
        held[n++] = s;
      } else {
        unsigned i = (unsigned)(rnd() % n);
        uint64_t s = held[i];
        held[i] = held[--n];
        flag_give(s);
        arts_db_names_give_slot(TCLS, s);
      }
    }
    atomic_fetch_add_explicit(&st->held_total, n, memory_order_relaxed);
    pthread_barrier_wait(&st->bar);
    pthread_barrier_wait(&st->bar);
  }
  while (n > 0) {
    uint64_t s = held[--n];
    flag_give(s);
    arts_db_names_give_slot(TCLS, s);
  }
}

static void stress_run(uint64_t slots, unsigned mag, unsigned ring,
                       unsigned rounds, unsigned ops) {
  const unsigned runtime_threads = 8, foreign_threads = 2;
  const unsigned n = runtime_threads + foreign_threads;
  struct st_s st;
  struct th_s th[10];
  struct st_worker_s wk[10];
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  g_ring = ring;
#else
  (void)ring;
#endif
  names_up(slots, mag);
  g_fuzz_pct = 10;
  st.rounds = rounds;
  st.ops = ops;
  st.hold_max = 40;
  atomic_store_explicit(&st.held_total, 0, memory_order_relaxed);
  pthread_barrier_init(&st.bar, NULL, n + 1);
  for (unsigned i = 0; i < n; i++) {
    wk[i].st = &st;
    th_start(&th[i], (int)(i + 1), i + 1, i < runtime_threads, st_worker,
             &wk[i]);
  }
  for (unsigned r = 0; r < rounds; r++) {
    pthread_barrier_wait(&st.bar);
    struct arts_db_names_census_s c = quiesce("stress");
    uint64_t held = atomic_exchange_explicit(&st.held_total, 0,
                                             memory_order_relaxed);
    if (flags_set() != held) {
      FAIL("stress: %lu flags set, the workers hold %lu\n", LU(flags_set()),
           LU(held));
    }
    (void)c;
    pthread_barrier_wait(&st.bar);
  }
  for (unsigned i = 0; i < n; i++) {
    th_join(&th[i]);
  }
  struct arts_db_names_census_s c = quiesce("stress end");
  if (flags_set() != 0 ||
      c.avail + c.magazines + CENSUS_RINGS(c) != home_slots(slots)) {
    FAIL("stress end: %lu issued, avail %lu, magazines %lu, rings %lu of "
         "%lu\n",
         LU(flags_set()), LU(c.avail), LU(c.magazines), LU(CENSUS_RINGS(c)),
         LU(slots));
  }
  pthread_barrier_destroy(&st.bar);
  names_down();
}

static int shape_stress(void) {
  stress_run(500, 0, 0, 30, 1500);
  stress_run(1000, 64, 0, 30, 1500);
  stress_run(500, 2, 0, 30, 1500);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  /* Rings keep returned names out of use: eight runtime threads hold up to
   * 40 names each beside rings of a few, well inside the class. */
  stress_run(500, 0, 3, 30, 1500);
  stress_run(1000, 64, 5, 30, 1500);
  stress_run(500, 2, 3, 30, 1500);
#endif
  return 0;
}

/* ── emptier ──────────────────────────────────────────────────────────────── */

/* Class of 300 slots: chunks of 8, segments of 16 (two chunks), a top unit of
 * eight segments (128 slots), four levels.  The lineage of slot 3 is the only
 * set bit of a chunk (d = 1), of a segment (d = 2) or of a top unit (d = 3);
 * `other` is the set bit that keeps the unit above it marked. */
#define EMP_SLOTS 300u

struct emp_s {
  unsigned d;
  unsigned j; /* the level of the bit the emptier clears: 1 to d */
  int variant;
  bool t2;
};

static uint64_t emp_other(unsigned d) { return d == 1 ? 8 : d == 2 ? 20 : 130; }
static uint64_t emp_under(unsigned j) { return j == 1 ? 4 : j == 2 ? 9 : 20; }
/* A slot under a sibling of the lineage's unit at level j, whose give climbs
 * through the covering bit the emptier clears. */
static uint64_t emp_climb_slot(unsigned j) {
  return j == 1 ? 9 : j == 2 ? 36 : 140;
}

static void emp_check(const char *where, const struct emp_s *e) {
  char w[160];
  (void)snprintf(w, sizeof(w), "emptier d=%u j=%u variant=%d t2=%d: %s", e->d,
                 e->j, e->variant, (int)e->t2, where);
  drain_all(w);
}

struct emp_ctx_s {
  uint64_t g;      /* the name a giver gives while the taker stands still */
  bool t2;         /* a second taker runs to its end beside it */
  uint64_t got;    /* the first taker's name */
  uint64_t got2;   /* the second taker's */
};

static void inl_give(void *p) {
  struct emp_ctx_s *c = (struct emp_ctx_s *)p;
  flag_give(c->g);
  arts_db_names_give_slot(TCLS, c->g);
}

static void inl_take2(void *p) {
  struct emp_ctx_s *c = (struct emp_ctx_s *)p;
  c->got2 = arts_db_names_take(TCLS);
  flag_take(c->got2);
}

static void inl_take2_if(void *p) {
  if (((struct emp_ctx_s *)p)->t2) {
    inl_take2(p);
  }
}

static void inl_give_take2(void *p) {
  inl_give(p);
  inl_take2_if(p);
}

static void inl_take_first(void *p) {
  struct emp_ctx_s *c = (struct emp_ctx_s *)p;
  c->got = arts_db_names_take(TCLS);
  flag_take(c->got);
  inl_take2_if(p);
}

/* One interleaving of an emptier with a giver and a second taker, each run to
 * its end while the other stands still at a site:
 *   0  the emptier before its clear of the level-j bit, a giver gives under
 *      the unit;
 *   1  as 0, then the emptier before its re-mark (the unit is not empty and
 *      its bit is clear) while a second taker descends and judges the units
 *      above;
 *   2  the emptier inside its window, after its clear, a giver gives under the
 *      unit;
 *   3  a giver inside its climb, after its level-0 bit and before its covering
 *      bit of level j, the emptier runs to its end.
 * Afterwards every name still free must be found. */
static void emp_run(const struct emp_s *e) {
  const uint64_t b1 = 3;
  struct emp_ctx_s c = {emp_under(e->j), e->t2, ~0ull, ~0ull};
  g_wait_ns = 400000000ull;
  names_up(EMP_SLOTS, 0);
  for (uint64_t i = 0; i < home_slots(EMP_SLOTS); i++) {
    flag_take(arts_db_names_take(TCLS));
  }
  flag_give(b1);
  arts_db_names_give_slot(TCLS, b1);
  flag_give(emp_other(e->d));
  arts_db_names_give_slot(TCLS, emp_other(e->d));
  switch (e->variant) {
  case 0:
    inl_arm(0, ARTS_DB_NAMES_AT_CLEAR, e->j, inl_give, &c);
    break;
  case 1:
    inl_arm(0, ARTS_DB_NAMES_AT_CLEAR, e->j, inl_give, &c);
    inl_arm(1, ARTS_DB_NAMES_IN_REMARK, e->j, inl_take2_if, &c);
    break;
  case 2:
    inl_arm(0, ARTS_DB_NAMES_IN_CLEARED, e->j, inl_give_take2, &c);
    break;
  default:
    inl_arm(0, ARTS_DB_NAMES_AT_MARK, e->j, inl_take_first, &c);
    break;
  }
  if (e->variant == 3) {
    uint64_t s = emp_climb_slot(e->j);
    flag_give(s);
    arts_db_names_give_slot(TCLS, s);
  } else {
    c.got = arts_db_names_take(TCLS);
    flag_take(c.got);
  }
  if (inl_off() != 0) {
    FAIL("emptier d=%u j=%u variant=%d: the operation never reached its "
         "site\n",
         e->d, e->j, e->variant);
  }
  emp_check("after the interleaving", e);
  names_down();
}

static int shape_emptier(void) {
  unsigned runs = 0;
  for (unsigned d = 1; d <= 3; d++) {
    for (unsigned j = 1; j <= d; j++) {
      for (int v = 0; v < 4; v++) {
        for (int t2 = 0; t2 < (v == 0 ? 1 : 2); t2++) {
          struct emp_s e = {d, j, v, t2 != 0};
          emp_run(&e);
          runs++;
        }
      }
    }
  }
  return runs == 0;
}

/* ── bound ────────────────────────────────────────────────────────────────── */

#define BOUND_SLOTS 40u

/* The emptier is a take of the last name of a chunk; before its clear a giver
 * returns the chunk's neighbour, and inside its window (its clear made, the
 * neighbour hidden behind the cleared bit) a second taker runs to its end. */
struct bound_ctx_s {
  uint64_t t2;
};

static void bound_give_neighbour(void *p) {
  (void)p;
  flag_give(1);
  arts_db_names_give_slot(TCLS, 1);
}

static void bound_take_other(void *p) {
  struct bound_ctx_s *c = (struct bound_ctx_s *)p;
  c->t2 = arts_db_names_take(TCLS);
  flag_take(c->t2);
}

static void bound_run(uint64_t taken, struct bound_ctx_s *c, uint64_t *got) {
  names_up(BOUND_SLOTS, 0);
  for (uint64_t i = 0; i < taken; i++) {
    flag_take(arts_db_names_take(TCLS));
  }
  flag_give(0);
  arts_db_names_give_slot(TCLS, 0);
  inl_arm(0, ARTS_DB_NAMES_AT_CLEAR, 1, bound_give_neighbour, c);
  inl_arm(1, ARTS_DB_NAMES_IN_CLEARED, 1, bound_take_other, c);
  *got = arts_db_names_take(TCLS);
  flag_take(*got);
  if (inl_off() != 0) {
    FAIL("bound: the emptier never reached its sites\n");
  }
}

static void child_bound_spent(void) {
  struct bound_ctx_s c = {~0ull};
  uint64_t got = 0;
  g_wait_ns = 250000000ull;
  bound_run(BOUND_SLOTS, &c, &got);
  _exit(0);
}

static int shape_bound(void) {
  char text[200];
  (void)snprintf(text, sizeof(text),
                 "arts_db_create: size class %u: a taker owing 1 names waited "
                 "0.25 s (avail 0, next %u, depot none)",
                 TCLS, BOUND_SLOTS);
  expect_end(child_bound_spent, "bound: a spent frontier", text);

  /* The same emptier inside its window with fresh names left: the second
   * taker takes the first fresh name and waits for nothing. */
  struct bound_ctx_s c = {~0ull};
  uint64_t got = ~0ull;
  bound_run(20, &c, &got);
  if (c.t2 != 20 || got != 0) {
    FAIL("bound: the taker beside an emptier in its window took slot %lu "
         "(expected the first fresh slot 20), the emptier slot %lu (expected "
         "0)\n",
         LU(c.t2), LU(got));
  }
  drain_all("bound");
  names_down();
  return 0;
}

/* ── depot ────────────────────────────────────────────────────────────────── */

/* A depot entry's state word: the count in its low six bits and a reader's
 * unit above them. */
#define EV_COUNT 0x3fu
#define EV_READER 0x40u

#define DEPOT_SLOTS 300u
#define DEPOT_MAG 16u
#define DEPOT_ENTRIES 4u

static _Atomic(uint32_t) *depot_words(void) {
  return atomic_load_explicit(&names_class[TCLS].depot, memory_order_acquire);
}

static uint32_t depot_word(unsigned e) {
  return atomic_load_explicit(&depot_words()[e], memory_order_acquire);
}

static const uint64_t *depot_room(unsigned e) {
  return names_entry_room(&names_class[TCLS], depot_words(), e);
}

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void expect_same_set(const uint64_t *got, const uint64_t *want,
                            unsigned n, const char *what) {
  uint64_t a[64], b[64];
  memcpy(a, got, n * sizeof(uint64_t));
  memcpy(b, want, n * sizeof(uint64_t));
  qsort(a, n, sizeof(uint64_t), cmp_u64);
  qsort(b, n, sizeof(uint64_t), cmp_u64);
  if (memcmp(a, b, n * sizeof(uint64_t)) != 0) {
    FAIL("depot: %s: names %lu... differ from the expected %lu...\n", what,
         LU(a[0]), LU(b[0]));
  }
}

static void depot_up(unsigned entries) {
  g_entries = entries;
  names_up(DEPOT_SLOTS, DEPOT_MAG);
}

/* A flushes: every give past the magazine's capacity moves its older half
 * into the first empty entry, in the order given, so entry e holds names
 * [e * half, (e + 1) * half) of the order A gave them in. */
static int depot_flow(void) {
  const unsigned half = DEPOT_MAG / 2;
  struct actor_s a, b;
  uint64_t held[DEPOT_SLOTS];
  uint64_t out[64];
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  actor_start(&b, 2, 2, true);
  actor_do(&a, CMD_TAKE, home_slots(DEPOT_SLOTS), held);
  /* The magazine fills: nothing reaches the depot. */
  actor_do(&a, CMD_GIVE, DEPOT_MAG, held);
  struct arts_db_names_census_s c = quiesce("depot");
  if (a.writes != 0 || c.entries != 0) {
    FAIL("depot: gives into a magazine wrote %lu words, entries %lu\n",
         LU(a.writes), LU(c.entries));
  }
  /* One more: the older half goes to entry 0, in order. */
  actor_do(&a, CMD_GIVE, 1, held + DEPOT_MAG);
  if (depot_word(0) != half ||
      memcmp(depot_room(0), held, half * sizeof(uint64_t)) != 0) {
    FAIL("depot: entry 0 holds word %x after the first flush\n",
         depot_word(0));
  }
  /* Fill every entry; the next flush goes to the bitmap. */
  uint64_t given = DEPOT_MAG + 1;
  for (unsigned e = 1; e < DEPOT_ENTRIES; e++) {
    actor_do(&a, CMD_GIVE, half, held + given);
    given += half;
    if (depot_word(e) != half ||
        memcmp(depot_room(e), held + (uint64_t)e * half,
               half * sizeof(uint64_t)) != 0) {
      FAIL("depot: entry %u holds word %x after its flush\n", e,
           depot_word(e));
    }
  }
  c = quiesce("depot full");
  if (c.entries != (uint64_t)DEPOT_ENTRIES * half || c.bits != 0) {
    FAIL("depot full: entries %lu bits %lu\n", LU(c.entries), LU(c.bits));
  }
  actor_do(&a, CMD_GIVE, half, held + given);
  given += half;
  c = quiesce("depot overflow");
  if (c.entries != (uint64_t)DEPOT_ENTRIES * half || c.bits != half) {
    FAIL("depot overflow: entries %lu bits %lu, expected %lu and %u\n",
         LU(c.entries), LU(c.bits), LU((uint64_t)DEPOT_ENTRIES * half), half);
  }
  /* B refills from the entries in order, each whole, then from the bitmap. */
  for (unsigned e = 0; e < DEPOT_ENTRIES; e++) {
    actor_do(&b, CMD_TAKE, half, out);
    expect_same_set(out, held + (uint64_t)e * half, half,
                    "the refill of an entry");
    if (depot_word(e) != 0) {
      FAIL("depot: entry %u holds word %x after its claim\n", e,
           depot_word(e));
    }
  }
  c = quiesce("depot drained");
  if (c.entries != 0 || c.bits != half) {
    FAIL("depot drained: entries %lu bits %lu\n", LU(c.entries), LU(c.bits));
  }
  actor_do(&b, CMD_TAKE, half, out);
  expect_same_set(out, held + (uint64_t)DEPOT_ENTRIES * half, half,
                  "the refill of the bitmap");
  /* An empty depot and an empty bitmap: the frontier serves, and every name
   * is back with its owner. */
  actor_do(&b, CMD_GIVE, half, out);
  actor_stop(&a);
  actor_stop(&b);
  drain_all("depot flow");
  names_down();
  return 0;
}

/* An entry left partial: a foreign taker takes one name of an entry of eight,
 * a flush then skips that entry and a refill takes what is left of it. */
static int depot_partial(void) {
  const unsigned half = DEPOT_MAG / 2;
  struct actor_s a, b;
  uint64_t held[DEPOT_SLOTS];
  uint64_t out[64];
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  actor_start(&b, 2, 2, true);
  actor_do(&a, CMD_TAKE, home_slots(DEPOT_SLOTS), held);
  actor_do(&a, CMD_GIVE, DEPOT_MAG + 1 + half, held); /* entries 0 and 1 */
  uint64_t f = arts_db_names_take(TCLS);              /* foreign: one name */
  flag_take(f);
  if (f != held[half - 1] || depot_word(0) != half - 1) {
    FAIL("depot: a foreign take of one name of entry 0 returned %lu (want "
         "%lu), word %x\n",
         LU(f), LU(held[half - 1]), depot_word(0));
  }
  /* A flush skips the partial entry. */
  actor_do(&a, CMD_GIVE, half, held + DEPOT_MAG + 1 + half);
  if (depot_word(0) != half - 1 || depot_word(2) != half) {
    FAIL("depot: after a flush entry 0 holds %x and entry 2 %x\n",
         depot_word(0), depot_word(2));
  }
  /* A refill of eight takes the seven that are left of entry 0 and one of
   * entry 1. */
  actor_do(&b, CMD_TAKE, half, out);
  uint64_t want[8];
  memcpy(want, held, (half - 1) * sizeof(uint64_t));
  want[half - 1] = held[2 * half - 1];
  expect_same_set(out, want, half, "the refill across a partial entry");
  actor_stop(&a);
  actor_stop(&b);
  flag_give(f);
  arts_db_names_give_slot(TCLS, f);
  drain_all("depot partial");
  names_down();
  return 0;
}

/* A foreign reader stands still after its claim (its copy not yet made) or
 * after its copy (its drop not yet made) while other threads run to their
 * ends: a claim of the rest of the entry must not wait for it, a flush must
 * fill another entry, and the reader's copy is of the name its claim took. */
struct readers_ctx_s {
  struct actor_s *a, *b;
  uint64_t *held;
  const uint64_t *first;
  int at_drop;
};

static void readers_beside(void *p) {
  struct readers_ctx_s *c = (struct readers_ctx_s *)p;
  const unsigned half = DEPOT_MAG / 2;
  uint64_t out[64];
  uint32_t w0 = depot_word(0);
  if ((w0 & EV_COUNT) != half - 1 || (w0 & ~EV_COUNT) != EV_READER) {
    FAIL("depot: a reader's claim left word %x on entry 0\n", w0);
  }
  if (!c->at_drop) {
    /* B claims the seven names that are left while R has not copied its
     * one, and does not wait for it. */
    actor_do(c->b, CMD_TAKE, half - 1, out);
    expect_same_set(out, c->first, half - 1, "a claim beside a reader");
    if (depot_word(0) != EV_READER) {
      FAIL("depot: entry 0 holds word %x after the second claim\n",
           depot_word(0));
    }
  }
  /* A flush meets the entry the reader holds: it fills another one. */
  actor_do(c->a, CMD_GIVE, half, c->held + DEPOT_MAG + 1);
  if (depot_word(0) == 0 || depot_word(0) == half) {
    FAIL("depot: entry 0 holds word %x beside a parked reader\n",
         depot_word(0));
  }
  unsigned filled = 0;
  for (unsigned e = 1; e < DEPOT_ENTRIES; e++) {
    filled += depot_word(e) == half;
  }
  if (filled != 1) {
    FAIL("depot: a flush beside a parked reader filled %u other entries\n",
         filled);
  }
}

static int depot_readers(int at_drop) {
  const unsigned half = DEPOT_MAG / 2;
  struct actor_s a, b;
  uint64_t held[DEPOT_SLOTS];
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  actor_start(&b, 2, 2, true);
  actor_do(&a, CMD_TAKE, home_slots(DEPOT_SLOTS), held);
  actor_do(&a, CMD_GIVE, DEPOT_MAG + 1, held); /* entry 0 holds 8 */
  uint64_t first[8];
  memcpy(first, depot_room(0), sizeof(first));
  struct readers_ctx_s c = {&a, &b, held, first, at_drop};
  inl_arm(0, at_drop ? ARTS_DB_NAMES_AT_DROP : ARTS_DB_NAMES_AT_COPY, 0,
          readers_beside, &c);
  uint64_t r = arts_db_names_take(TCLS); /* a foreign reader of one name */
  flag_take(r);
  if (inl_off() != 0) {
    FAIL("depot: the reader never reached its site\n");
  }
  if (r != first[half - 1]) {
    FAIL("depot: the parked reader copied name %lu, claimed %lu\n", LU(r),
         LU(first[half - 1]));
  }
  if (!at_drop && depot_word(0) != 0) {
    FAIL("depot: entry 0 holds word %x after its last reader dropped\n",
         depot_word(0));
  }
  actor_stop(&a);
  actor_stop(&b);
  drain_all("depot readers");
  names_down();
  return 0;
}

/* A claim whose compare-and-swap fails reloads the entry's word and claims
 * again in the same pass: it does not pass on to a later entry, the bitmap or
 * the frontier and come back in a later pass. */
static void cas_other_claim(void *p) {
  uint64_t *m = (uint64_t *)p;
  *m = arts_db_names_take(TCLS); /* changes the word the claim read */
  flag_take(*m);
}

static int depot_cas_retry(void) {
  struct actor_s a;
  uint64_t held[DEPOT_SLOTS];
  uint64_t m = ~0ull;
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  actor_do(&a, CMD_TAKE, home_slots(DEPOT_SLOTS), held);
  actor_do(&a, CMD_GIVE, DEPOT_MAG + 1, held); /* entry 0 holds held[0..8) */
  inl_arm(0, ARTS_DB_NAMES_AT_CLAIM, 0, cas_other_claim, &m);
  t_maxpass = 0;
  uint64_t f = arts_db_names_take(TCLS);
  flag_take(f);
  if (inl_off() != 0) {
    FAIL("depot: the claim never reached its site\n");
  }
  if (m != held[7] || f != held[6] || t_maxpass != 0) {
    FAIL("depot: a claim whose swap failed took %lu (want %lu) after %lu "
         "(want %lu) and reached pass %lu (want 0)\n",
         LU(f), LU(held[6]), LU(m), LU(held[7]), LU(t_maxpass));
  }
  actor_stop(&a);
  drain_all("depot cas retry");
  names_down();
  return 0;
}

/* The depot's fill raced with a last reader's drop, as many times as the
 * history allows: one entry, a runtime thread that fills it through its
 * flushes and a foreign thread that claims from it one name at a time. */
struct race_s {
  _Atomic(int) stop;
  unsigned rounds;
};

static void race_filler(void *p) {
  struct race_s *r = (struct race_s *)p;
  uint64_t held[40];
  for (unsigned i = 0; i < r->rounds; i++) {
    unsigned n = DEPOT_MAG + 1 + DEPOT_MAG / 2;
    for (unsigned k = 0; k < n; k++) {
      held[k] = arts_db_names_take(TCLS);
      flag_take(held[k]);
    }
    for (unsigned k = 0; k < n; k++) {
      flag_give(held[k]);
      arts_db_names_give_slot(TCLS, held[k]);
    }
  }
  atomic_store_explicit(&r->stop, 1, memory_order_release);
}

static void race_reader(void *p) {
  struct race_s *r = (struct race_s *)p;
  uint64_t held[8];
  while (!atomic_load_explicit(&r->stop, memory_order_acquire)) {
    unsigned n = 0;
    for (; n < 8 && !atomic_load_explicit(&r->stop, memory_order_acquire);
         n++) {
      held[n] = arts_db_names_take(TCLS);
      flag_take(held[n]);
    }
    for (unsigned k = 0; k < n; k++) {
      flag_give(held[k]);
      arts_db_names_give_slot(TCLS, held[k]);
    }
  }
}

static int depot_fill_drop_race(void) {
  struct race_s r;
  struct th_s f, rd;
  depot_up(1);
  atomic_store_explicit(&r.stop, 0, memory_order_relaxed);
  r.rounds = 3000;
  th_start(&f, 1, 1, true, race_filler, &r);
  th_start(&rd, 2, 2, false, race_reader, &r);
  th_join(&f);
  th_join(&rd);
  drain_all("depot race");
  names_down();
  return 0;
}

/* The class's first use raced by several threads: one depot kept, the others'
 * copies freed (the allocation count at the teardown). */
static void first_use(void *p) {
  struct actor_s *a = (struct actor_s *)p;
  uint64_t out[20];
  for (unsigned i = 0; i < 20; i++) {
    out[i] = arts_db_names_take(TCLS);
    flag_take(out[i]);
  }
  for (unsigned i = 0; i < 20; i++) {
    flag_give(out[i]);
    arts_db_names_give_slot(TCLS, out[i]);
  }
  (void)a;
}

static int depot_first_use(void) {
  const unsigned n = 6;
  struct th_s th[6];
  depot_up(DEPOT_ENTRIES);
  trap_arm(0, ARTS_DB_NAMES_AT_INSTALL, ANYV, 0, (int)n, (int)n);
  for (unsigned i = 0; i < n; i++) {
    th_start(&th[i], (int)(i + 1), i + 1, true, first_use, NULL);
  }
  for (unsigned i = 0; i < n; i++) {
    th_join(&th[i]);
  }
  trap_off(0);
  if (depot_words() == NULL) {
    FAIL("depot: no depot after the first uses\n");
  }
  drain_all("depot first use");
  names_down();
  return 0;
}

/* The depot's entries, one operation at a time. */
static int shape_depot(void) {
  (void)depot_flow();
  (void)depot_partial();
  (void)depot_readers(0);
  (void)depot_readers(1);
  (void)depot_cas_retry();
  return 0;
}

/* The depot under threads that race. */
static int shape_depot_race(void) {
  (void)depot_fill_drop_race();
  (void)depot_first_use();
  return 0;
}

/* ── cost ─────────────────────────────────────────────────────────────────── */

/* The shared writes a give of a half-magazine to the bitmap makes: one per
 * distinct level-0 word, one per distinct covering word at each level above,
 * and the add.  The words are the bitmap's by its stated layout: a segment's
 * 2^SS chunks of 2^CS bits, its summary of one bit per chunk, then top with
 * one bit per segment and its summary with one bit per 2^CS bits of top, every
 * bit laid out in 64-bit words. */
static uint64_t expect_mark_writes(const uint64_t *slots, uint32_t n) {
  struct arts_db_names_shape_s sh;
  arts_db_names_shape(TCLS, &sh);
  uint64_t s[64];
  memcpy(s, slots, n * sizeof(uint64_t));
  qsort(s, n, sizeof(uint64_t), cmp_u64);
  const unsigned cs = ARTS_DB_NAMES_CHUNK_SHIFT, ss = ARTS_DB_NAMES_SEGMENT_SHIFT;
  uint64_t writes = 0;
  for (unsigned level = 0; level < sh.levels; level++) {
    uint64_t last = UINT64_MAX;
    for (uint32_t i = 0; i < n; i++) {
      uint64_t chunk = s[i] >> cs, seg = chunk >> ss, unit = seg >> cs;
      uint64_t key;
      switch (level) {
      case 0: /* the slot's bit: its word of its segment */
        key = (seg << 16) | ((s[i] & (((uint64_t)1 << (cs + ss)) - 1)) >> 6);
        break;
      case 1: /* the chunk's bit in the segment's summary */
        key = (seg << 16) | ((chunk & (((uint64_t)1 << ss) - 1)) >> 6);
        break;
      case 2: /* the segment's bit in top */
        key = seg >> 6;
        break;
      default: /* the top unit's bit in top's summary */
        key = unit >> 6;
        break;
      }
      if (key != last) {
        writes++;
        last = key;
      }
    }
  }
  return writes + 1;
}

/* One slot, given back and taken again in a class whose every other name is
 * issued: the chain of levels is marked and cleared each time. */
static void cost_cycle(uint64_t slots, unsigned levels) {
  struct arts_db_names_shape_s sh;
  names_up(slots, 0);
  arts_db_names_shape(TCLS, &sh);
  if (sh.levels != levels) {
    FAIL("cost: %lu slots have %u levels, expected %u\n", LU(slots), sh.levels,
         levels);
  }
  for (uint64_t i = 0; i < home_slots(slots); i++) {
    flag_take(arts_db_names_take(TCLS));
  }
  const uint64_t slot = slots / 2;
  for (unsigned i = 0; i < 50; i++) {
    uint64_t w0 = t_writes;
    flag_give(slot);
    arts_db_names_give_slot(TCLS, slot);
    uint64_t gw = t_writes - w0;
    w0 = t_writes;
    uint64_t got = arts_db_names_take(TCLS);
    flag_take(got);
    uint64_t tw = t_writes - w0;
    if (got != slot || gw != levels + 1u || tw != levels + 1u) {
      FAIL("cost: %u levels: give wrote %lu and take %lu words (want %u each) "
           "for slot %lu\n",
           levels, LU(gw), LU(tw), levels + 1u, LU(got));
    }
  }
  names_down();
}

static void cost_actor(struct actor_s *a, int cmd, uint64_t n, uint64_t *buf) {
  actor_do(a, cmd, n, buf);
}

static int shape_cost(void) {
  cost_cycle(8, 1);
  cost_cycle(16, 2);
  cost_cycle(128, 3);
  cost_cycle(300, 4);

  /* A magazine absorbs a give and a take that stay inside it. */
  const unsigned half = DEPOT_MAG / 2;
  struct actor_s a;
  uint64_t held[DEPOT_SLOTS];
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  cost_actor(&a, CMD_TAKE, 2 * half, held);
  /* Two refills from the frontier: reserve and fetch_add each, and the
   * pointers of the structures that cover the slots, installed once. */
  if (a.writes != 4 + a.installs || a.installs == 0) {
    FAIL("cost: two frontier refills wrote %lu words, %lu of them installs\n",
         LU(a.writes), LU(a.installs));
  }
  for (unsigned i = 0; i < 400; i++) {
    cost_actor(&a, CMD_GIVE, 4, held + 4 * (i % 4));
    if (a.writes != 0) {
      FAIL("cost: four gives inside a magazine wrote %lu words\n",
           LU(a.writes));
    }
    cost_actor(&a, CMD_TAKE, 4, held + 4 * (i % 4));
    if (a.writes != 0) {
      FAIL("cost: four takes inside a magazine wrote %lu words\n",
           LU(a.writes));
    }
  }
  actor_stop(&a);
  names_down();

  /* A give-only thread: every flush into the depot writes the entry's CAS,
   * its publishing store and the add; a flush into the bitmap writes one word
   * per distinct word per level and the add.  A take-only thread: a refill
   * of a whole entry writes the reservation, the claim and the drop, a refill
   * from the frontier the reservation, the fetch_add and what it installs. */
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  actor_do(&a, CMD_TAKE, home_slots(DEPOT_SLOTS), held);
  uint64_t given = 0;
  /* The magazine fills for free. */
  actor_do(&a, CMD_GIVE, DEPOT_MAG, held);
  given = DEPOT_MAG;
  if (a.writes != 0) {
    FAIL("cost: filling a magazine wrote %lu words\n", LU(a.writes));
  }
  for (unsigned e = 0; e < DEPOT_ENTRIES; e++) {
    actor_do(&a, CMD_GIVE, 1, held + given++);
    if (a.writes != 3) {
      FAIL("cost: a flush into the depot wrote %lu words, expected 3\n",
           LU(a.writes));
    }
    actor_do(&a, CMD_GIVE, half - 1, held + given);
    given += half - 1;
    if (a.writes != 0) {
      FAIL("cost: gives inside a magazine wrote %lu words\n", LU(a.writes));
    }
  }
  /* The depot is full: each flush now marks the bitmap, one write per
   * distinct word per level, whether or not a covering bit already looks set,
   * and one add.  The slots it marks are the older half of the magazine, which
   * are the names given earliest of the last sixteen. */
  for (unsigned f = 0; f < 3; f++) {
    uint64_t older[8];
    memcpy(older, held + given - DEPOT_MAG, half * sizeof(uint64_t));
    uint64_t want = expect_mark_writes(older, half);
    actor_do(&a, CMD_GIVE, half, held + given);
    given += half;
    if (a.writes != want) {
      FAIL("cost: flush %u into the bitmap wrote %lu words, expected %lu\n",
           f, LU(a.writes), LU(want));
    }
  }
  actor_stop(&a);

  /* The take side, on a second thread: whole entries, then the bitmap. */
  actor_start(&a, 2, 2, true);
  for (unsigned e = 0; e < DEPOT_ENTRIES; e++) {
    uint64_t out[8];
    actor_do(&a, CMD_TAKE, half, out);
    if (a.writes != 3) {
      FAIL("cost: a refill of a whole entry wrote %lu words, expected 3\n",
           LU(a.writes));
    }
  }
  {
    uint64_t out[8];
    actor_do(&a, CMD_TAKE, half, out);
    /* One reservation, at most one fetch_and per name, and the clears and
     * re-marks of the emptied units. */
    if (a.writes < 2 || a.writes > 1 + half + 2 * 4) {
      FAIL("cost: a refill from the bitmap wrote %lu words\n", LU(a.writes));
    }
  }
  actor_stop(&a);
  names_down();

  /* A refill from the frontier: the reservation, the fetch_add and the
   * pointer installs of the structures it covers. */
  depot_up(DEPOT_ENTRIES);
  actor_start(&a, 1, 1, true);
  uint64_t out[8];
  actor_do(&a, CMD_TAKE, half, out);
  uint64_t w = a.writes - a.installs;
  actor_do(&a, CMD_TAKE, half, out);
  uint64_t w2 = a.writes - a.installs;
  /* The reservation and the fetch_add, and the installs apart. */
  if (w != 2 || w2 != 2) {
    FAIL("cost: frontier refills wrote %lu then %lu words besides installs\n",
         LU(w), LU(w2));
  }
  actor_stop(&a);
  names_down();
  return 0;
}

/* ── main ─────────────────────────────────────────────────────────────────── */

struct shape_s {
  const char *name;
  int (*fn)(void);
};

static const char *const k_site_names[SITES] = {
    "AT_RESERVE", "AT_PASS",  "AT_CLAIM",   "AT_COPY",  "AT_DROP",
    "AT_DESCEND", "AT_TAKE",  "AT_CLEAR",   "AT_FRESH", "AT_INSTALL",
    "AT_FLUSH",   "AT_FILL",  "AT_PUBLISH", "AT_MARK",  "AT_ADD",
    "IN_CLEARED", "IN_REMARK"};

int main(int argc, char **argv) {
  static const struct shape_s shapes[] = {
      {"exact_full", shape_exact_full}, {"full_end", shape_full_end},
      {"stress", shape_stress},
      {"emptier", shape_emptier},       {"bound", shape_bound},
      {"depot", shape_depot},           {"depot_race", shape_depot_race},
      {"cost", shape_cost},
  };
  const unsigned n = (unsigned)(sizeof(shapes) / sizeof(shapes[0]));
  const char *want = argc > 1 ? argv[1] : NULL;
  unsigned ran = 0;
  for (unsigned i = 0; i < n; i++) {
    if (want != NULL && strcmp(want, shapes[i].name) != 0) {
      continue;
    }
    if (shapes[i].fn() != 0) {
      FAIL("shape %s\n", shapes[i].name);
    }
    ran++;
  }
  if (ran == 0) {
    FAIL("no shape named %s\n", want);
  }
  if (want == NULL) {
    /* Every decision site outside the emptier's window is a hook point and
     * every write has its site: each was reached. */
    for (unsigned s = 0; s < SITES; s++) {
      if (atomic_load_explicit(&g_site_hits[s], memory_order_relaxed) == 0) {
        FAIL("the hook site %s was never reached\n", k_site_names[s]);
      }
    }
  }
  printf("PASS db_names_mt: %u shapes\n", ran);
  return 0;
}
