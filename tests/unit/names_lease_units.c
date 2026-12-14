/* SPDX-License-Identifier: Apache-2.0
 *
 * names_lease_units — the names a rank gives the blocks it creates on another
 * home (its lease of that home's class: a share by rule, then batches the
 * home hands out) and the home's side of them (the share's arithmetic, the
 * batch take, a create's arrival), with no runtime: guid.c, db_names.c and
 * db_lease.c are #include'd with libc-backed shims that count the
 * allocations still live.  Shapes (the first argument; none runs every shape
 * in turn):
 *
 *   share    every other rank's share of a class, floor(slots / (64 R)), and
 *            the names the home keeps, slots - (R - 1) share, at R = 2, 64,
 *            1,024 and 4,094: every class against its formula and against
 *            the table of representative classes below, and
 *            shrunk classes around every boundary of the formula;
 *   batch    the home's batch take: a full one, a short one, a refused one
 *            and a class used up; returned names before fresh ones (from the
 *            bitmap and from the depot); the refill count of the rank the
 *            batch goes to, added before the take returns; the counts made
 *            by a class's first non-empty batch (two racing first batches:
 *            one array, the loser's copy freed) and freed by the teardown;
 *            the reservation that returns 0 where the home's own take still
 *            ends the run (forked);
 *   arrive   a create's arrival at the home: the structures that cover its
 *            slot, then the issued mark, then the count (a share's or the
 *            refill count of its rank), and a batch's name that arrives with
 *            no batch outstanding to its rank, which ends the run (forked);
 *   decide   the lease on one thread against a reference of its word: every
 *            take's and every installer step's decision, the request each
 *            ask carries, the word after each step, each name handed out
 *            once, waiting takes served in the order they were pushed, dry,
 *            short and full answers, the cells' capacity, for shares of 0,
 *            1, 2, 4, 64 and 2^20 names and batch bounds above and below the
 *            share;
 *   seams    the seams on one thread, by name: what a waiting take's
 *            registration shows before its push, an answer installed there,
 *            a take that waits or reserves during the hand-offs, which the
 *            closing step reads, and a reservation older than the batch whose
 *            cell its claim takes (the share's last offset, or the old name
 *            in the cells, taken meanwhile by a later take);
 *   retry    each compare-and-swap on the word decides again when another
 *            party's step changes the word at the seam before it: a take
 *            (once, and through five changes that turn its decision from
 *            reserving to asking, waiting, asking, waiting and reserving), an
 *            answer's count (takes registering, a take reserving, a dry
 *            answer) and a closing step (from freeing the slot to asking, for
 *            more and for a waiting take; after a dry answer), each outcome
 *            the reference's decision on the word it commits;
 *   walk     random walks of the same reference, for shares of 0 to 64 and
 *            bounds of 1 to 1,024: takes before a request, with one out,
 *            between an answer's count and its closing step, between a
 *            waiting take's registration and its push, and another party's
 *            step before each compare-and-swap on the word (an answer too,
 *            before a take's);
 *   threads  takers and installers on threads: the lease table's installs raced
 *            by two makers held before each compare-and-swap (one copy
 *            installed, the loser's freed, both callers given the winner's), a
 *            reservation held before its claim while an installer thread
 *            installs a batch and another take spends the share, a waiting take
 *            held before its push while an answer counts it (the installer
 *            waits for that push alone), two takes waiting on two threads
 *            served by one answer in push order, the hand-offs held after an
 *            installer's pop left the queue's stub at its front while a take
 *            registers behind it (the closing step reads that take through the
 *            stub's link) and the next answer goes to a second installer, and T
 *            takers with one or two installers for shares of 0, 1, 2, 64 and
 *            2^20 names: one request out or one installer at a time, held never
 *            above the share, the request slot free only with no take waiting
 *            and, the last answer not dry, no fewer than the threshold held,
 *            every take one distinct name, every waiting take served, and at
 *            the end held equal to the share's unused names plus the names in
 *            the cells.  Each soak counts the windows it met: takes that
 *            waited, closing steps that asked for a waiting take, answers taken
 *            by another installer than the previous one, and the retries of
 *            each step's compare-and-swap (take/count/close).
 *
 * ARTS_SCHED_FUZZ=<pct> delays the threads at the lease's seams with that
 * probability while a phase's threads can interleave, and shortens each
 * soak's takes per taker to 10 / (10 + pct) of the plain count, at least 200;
 * under it a soak must meet every window its configuration can produce.  The
 * PASS line prints each soak's counts.
 *
 * Between a batch take and its names' arrival the names are counted in no
 * place of the home's census; the unit adds the refill counts to its identity
 * there, and hands every name back before the teardown's census.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 2;

/* The scenario under way, named by a run that ends where none was due. */
static _Atomic(const char *) g_scene = "start";
static uint64_t g_seed;
/* A forked child that expects the run's end, and what it reports then. */
static bool g_child;
static void (*g_child_note)(void);

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_child) {
    if (g_child_note != NULL) {
      g_child_note();
    }
  } else {
    (void)fprintf(stderr,
                  "FAIL names_lease_units: %s: the run ended (status %d)\n",
                  atomic_load_explicit(&g_scene, memory_order_relaxed), rc);
  }
  (void)fflush(NULL);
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
  size_t bytes = n * s != 0 ? n * s : 1;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, bytes)) {
    return NULL;
  }
  memset(p, 0, bytes);
  atomic_fetch_add_explicit(&g_live, 1, memory_order_relaxed);
  return p;
}
void arts_free(void *p) {
  if (p != NULL) {
    atomic_fetch_sub_explicit(&g_live, 1, memory_order_relaxed);
  }
  free(p);
}

/* The class under test (the 64-byte class, whose names keep their bits up to
 * 2^36 slots), its slots and magazine; every other class is capped unless a
 * scenario needs every class at its own size. */
#define TCLS 0u
#define SLOT_CAP 1024u
static uint64_t g_slots = SLOT_CAP;
static bool g_real_slots;
static unsigned g_mag;
#define ARTS_DB_NAMES_SLOTS_OF(cls, s)                                         \
  (g_real_slots     ? (uint64_t)(s)                                            \
   : (cls) == TCLS  ? g_slots                                                  \
   : (s) < SLOT_CAP ? (uint64_t)(s)                                            \
                    : (uint64_t)SLOT_CAP)
#define ARTS_DB_NAMES_MAGAZINE_OF(cls, s, t)                                   \
  ((cls) == TCLS && !g_real_slots ? g_mag                                      \
                                  : arts_db_names_magazine_size((s), (t)))
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
#define ARTS_DB_NAMES_RING_OF(cls, s, t)                                       \
  ((cls) == TCLS && !g_real_slots ? 0u : arts_db_names_ring_size((s), (t)))
#endif

static void names_point(unsigned site, unsigned cls);
#define ARTS_DB_NAMES_POINT(site, cls, arg)                                    \
  ((void)(arg), names_point((unsigned)(site), (unsigned)(cls)))
#define ARTS_DB_NAMES_WINDOW(site, cls, arg)                                   \
  ((void)(site), (void)(cls), (void)(arg))
#define ARTS_DB_NAMES_WRITE(site, cls) ((void)(site), (void)(cls))

struct arts_db_lease_s;
static void lease_point(unsigned site, struct arts_db_lease_s *lease);
#define ARTS_DB_LEASE_POINT(site, lease) lease_point((unsigned)(site), (lease))
static uint64_t g_bmax = 1024;
#define ARTS_DB_LEASE_BATCH_MAX g_bmax

#include "../../libs/src/core/gas/guid.c"

#include "../../libs/src/core/gas/db_names.c"

#include "../../libs/src/core/gas/db_lease.c"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL names_lease_units: %s: ",                      \
                  atomic_load_explicit(&g_scene, memory_order_relaxed));       \
    (void)fprintf(stderr, __VA_ARGS__);                                        \
    (void)fprintf(stderr, " (seed %lu)\n", (unsigned long)g_seed);             \
    (void)fflush(NULL);                                                        \
    _exit(1);                                                                  \
  } while (0)

#define LU(x) ((unsigned long)(x))

#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
#define ARTS_DB_NAMES_ISSUED_ON 1
#else
#define ARTS_DB_NAMES_ISSUED_ON 0
#endif

static void scene(const char *what) {
  atomic_store_explicit(&g_scene, what, memory_order_relaxed);
}

static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

/* ── Randomness and delays ───────────────────────────────────────────────── */

static unsigned g_fuzz_pct;
static _Thread_local uint64_t t_rng;

static uint64_t rnd(void) {
  if (t_rng == 0) {
    t_rng = (g_seed ^ 0x9e3779b97f4a7c15ull ^
             ((uint64_t)arts_thread_info.thread_id << 40)) |
            1u;
  }
  t_rng ^= t_rng << 13;
  t_rng ^= t_rng >> 7;
  t_rng ^= t_rng << 17;
  return t_rng;
}

static void nap_us(unsigned us) {
  struct timespec ts = {0, (long)us * 1000};
  nanosleep(&ts, NULL);
}

/* Set while a phase runs threads that can interleave at the lease's seams; a
 * phase on one thread with no other alive takes its seams undelayed. */
static _Atomic(int) g_interleave;

static void interleave(int on) {
  atomic_store_explicit(&g_interleave, on, memory_order_relaxed);
}

static void fuzz(void) {
  if (g_fuzz_pct != 0 &&
      atomic_load_explicit(&g_interleave, memory_order_relaxed) &&
      rnd() % 100 < g_fuzz_pct) {
    nap_us(1 + (unsigned)(rnd() % 40));
  }
}

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Waits for a flag a thread sets, failing with what was due. */
static unsigned g_bound_s = 120;
static void wait_flag(_Atomic(int) *flag, int value, const char *what) {
  uint64_t t0 = now_ms();
  while (atomic_load_explicit(flag, memory_order_acquire) != value) {
    if (now_ms() - t0 > (uint64_t)g_bound_s * 1000u) {
      FAIL("%s did not happen within %u s", what, g_bound_s);
    }
    nap_us(50);
  }
}

/* ── Seams ───────────────────────────────────────────────────────────────── */

static void (*g_install_hook)(void);
static void (*g_reg_hook)(struct arts_db_lease_s *);
static void (*g_handoff_hook)(struct arts_db_lease_s *);
static void (*g_reserved_hook)(struct arts_db_lease_s *);
static void (*g_decided_hook)(unsigned site, struct arts_db_lease_s *);
static void (*g_made_hook)(struct arts_db_lease_s *);

static void names_point(unsigned site, unsigned cls) {
  if (site == ARTS_DB_NAMES_AT_INSTALL && cls == TCLS &&
      g_install_hook != NULL) {
    g_install_hook();
  }
}

static void lease_point(unsigned site, struct arts_db_lease_s *lease) {
  switch (site) {
  case ARTS_DB_LEASE_REGISTERED:
    if (g_reg_hook != NULL) {
      g_reg_hook(lease);
    }
    break;
  case ARTS_DB_LEASE_HANDOFF:
    if (g_handoff_hook != NULL) {
      g_handoff_hook(lease);
    }
    break;
  case ARTS_DB_LEASE_RESERVED:
    if (g_reserved_hook != NULL) {
      g_reserved_hook(lease);
    }
    break;
  case ARTS_DB_LEASE_DECIDED_TAKE:
  case ARTS_DB_LEASE_DECIDED_SERVE:
  case ARTS_DB_LEASE_DECIDED_CLOSE:
    if (g_decided_hook != NULL) {
      g_decided_hook(site, lease);
    }
    break;
  case ARTS_DB_LEASE_MADE:
    if (g_made_hook != NULL) {
      g_made_hook(lease);
    }
    break;
  default:
    break;
  }
}

/* ── The allocator's lifetime ────────────────────────────────────────────── */

/* The share positions whose creates the scenario made arrive (source 0). */
static uint64_t g_share_arrived;

static void names_up(unsigned ranks, unsigned self, uint64_t slots,
                     unsigned workers) {
  arts_global_rank_count = ranks;
  arts_global_rank_id = self;
  g_slots = slots;
  g_share_arrived = 0;
  arts_node_info.total_thread_count = workers + 1;
  arts_node_info.worker_thread_count = workers;
  arts_thread_info.thread_id = 0;
  arts_thread_info.group_pos = 0;
  arts_db_names_node_init();
}

static void names_down(void) {
  interleave(0);
  g_install_hook = NULL;
  g_reg_hook = NULL;
  g_handoff_hook = NULL;
  g_reserved_hook = NULL;
  g_decided_hook = NULL;
  g_made_hook = NULL;
  arts_db_lease_teardown();
  arts_db_names_teardown();
  g_mag = 0;
  g_real_slots = false;
  long live = atomic_load_explicit(&g_live, memory_order_relaxed);
  if (live != 0) {
    FAIL("%ld allocations live after the teardowns", live);
  }
}

static _Atomic(uint32_t) *refill_counts(void) {
  return atomic_load_explicit(&names_class[TCLS].refill_out,
                              memory_order_acquire);
}

static uint32_t refill_of(unsigned rank) {
  _Atomic(uint32_t) *c = refill_counts();
  return c != NULL ? atomic_load_explicit(&c[rank], memory_order_relaxed) : 0u;
}

static uint64_t share_in(void) {
  return atomic_load_explicit(&names_class[TCLS].share_in,
                              memory_order_relaxed);
}

/* S1: of the class's slots on this rank h, every other rank r holds the
 * share [r k, (r + 1) k) by rule, k = floor(slots / (64 R)); the home's
 * allocator holds the rest, slots' = slots - (R - 1) k, and its frontier
 * names them by a fresh index f: slot h k + f while f < k, (R - 1) k + f
 * after, never a share position. */
#define SHARE_F 64u
static uint64_t share_k(void) {
  return g_slots / ((uint64_t)SHARE_F * arts_global_rank_count);
}
static uint64_t home_slots(void) {
  return g_slots - (uint64_t)(arts_global_rank_count - 1u) * share_k();
}
static uint64_t fresh_slot(uint64_t f) {
  uint64_t k = share_k();
  return f < k ? (uint64_t)arts_global_rank_id * k + f
               : (uint64_t)(arts_global_rank_count - 1u) * k + f;
}
static bool share_position(uint64_t slot) {
  uint64_t k = share_k(), own = (uint64_t)arts_global_rank_id * k;
  return slot < (uint64_t)arts_global_rank_count * k &&
         !(slot >= own && slot < own + k);
}

static uint64_t leased_total(void) {
  uint64_t n = 0;
  for (unsigned r = 0; r < arts_global_rank_count; r++) {
    n += refill_of(r);
  }
  return n;
}

/* The class's census at a quiescent point: its leased term is the names
 * handed out and not created, every other rank's share less the share names
 * whose creates arrived, plus what the batches handed out (§2.4); with it the
 * identity balances whatever is handed out. */
static void census_with_leased(const char *at) {
  struct arts_db_names_census_s c;
  char why[256];
  bool ok = arts_db_names_census(TCLS, &c, why, sizeof(why));
  if (!ok) {
    FAIL("%s: census: %s", at, why);
  }
  uint64_t leased = (uint64_t)(arts_global_rank_count - 1u) * share_k() -
                    g_share_arrived + leased_total();
  if (c.leased != leased) {
    FAIL("%s: the census's leased term is %lu, the shares and the batches "
         "hand out %lu",
         at, LU(c.leased), LU(leased));
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint64_t sum = c.issued + c.leased + c.magazines + c.rings + c.entries +
                 c.bits + c.fresh;
  if (sum != g_slots) {
    FAIL("%s: issued %lu + leased %lu + magazines %lu + rings %lu + entries "
         "%lu + bits %lu + fresh %lu = %lu, not the class's %lu slots",
         at, LU(c.issued), LU(c.leased), LU(c.magazines), LU(c.rings),
         LU(c.entries), LU(c.bits), LU(c.fresh), LU(sum), LU(g_slots));
  }
#endif
  if (c.avail != arts_db_names_avail(TCLS)) {
    FAIL("%s: census avail %lu, the class's %lu", at, LU(c.avail),
         LU(arts_db_names_avail(TCLS)));
  }
}

/* ── Forked children ─────────────────────────────────────────────────────── */

typedef void (*child_fn)(void);

/* Runs fn in a child; the parent holds no allocation of the allocator when
 * it forks.  Returns the child's status and its output in out. */
static int run_child(child_fn fn, char *out, size_t cap) {
  int fds[2];
  if (pipe(fds) != 0) {
    FAIL("pipe");
  }
  (void)fflush(NULL);
  pid_t pid = fork();
  if (pid < 0) {
    FAIL("fork");
  }
  if (pid == 0) {
    close(fds[0]);
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    close(fds[1]);
    g_child = true;
    alarm(120);
    fn();
    (void)fflush(NULL);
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

static void expect_end(child_fn fn, const char *what, const char *text,
                       const char *text2) {
  char out[8192];
  int rc = run_child(fn, out, sizeof(out));
  if (rc != 1) {
    FAIL("%s: the child ended with status %d, expected the run's end "
         "(1)\noutput: %s",
         what, rc, out);
  }
  if (strstr(out, text) == NULL) {
    FAIL("%s: the diagnostic lacks \"%s\"\noutput: %s", what, text, out);
  }
  if (text2 != NULL && strstr(out, text2) == NULL) {
    FAIL("%s: the end lacks \"%s\"\noutput: %s", what, text2, out);
  }
}

/* ── share ───────────────────────────────────────────────────────────────── */

static const unsigned k_ranks[4] = {2, 64, 1024, 4094};

/* A table of representative classes (divisor 64): slots and the share
 * at R = 2, 64, 1,024 and 4,094; the first class with no share; the names of
 * every class all shares hold together, per home. */
static const struct {
  unsigned cls;
  uint64_t slots;
  uint64_t k[4];
} k_share_rows[] = {
    {0, 68719476735ull, {536870911ull, 16777215ull, 1048575ull, 262272ull}},
    {64, 1073741823ull, {8388607ull, 262143ull, 16383ull, 4098ull}},
    {192, 67108863ull, {524287ull, 16383ull, 1023ull, 256ull}},
    {320, 4194303ull, {32767ull, 1023ull, 63ull, 16ull}},
    {448, 262143ull, {2047ull, 63ull, 3ull, 1ull}},
    {576, 16383ull, {127ull, 3ull, 0, 0}},
    {704, 1023ull, {7ull, 0, 0, 0}},
    {832, 63ull, {0, 0, 0, 0}},
    {960, 3ull, {0, 0, 0, 0}},
};
static const unsigned k_first_unshared[4] = {800, 640, 512, 449};
static const uint64_t k_preshared[4] = {3451696555ull, 6795507222ull,
                                        6896361153ull, 6900695675ull};

static void check_share(unsigned cls, uint64_t slots, unsigned ranks,
                        const char *what) {
  uint64_t k = arts_db_names_share(cls);
  uint64_t want = slots / (64ull * ranks);
  if (k != want) {
    FAIL("%s: class %u of %lu slots at R = %u: a share of %lu, not "
         "floor(slots / (64 R)) = %lu",
         what, cls, LU(slots), ranks, LU(k), LU(want));
  }
  if (arts_db_names_home_slots(cls) != slots - (uint64_t)(ranks - 1) * k) {
    FAIL("%s: class %u of %lu slots at R = %u: the home keeps %lu names, not "
         "slots - (R - 1) share = %lu",
         what, cls, LU(slots), ranks, LU(arts_db_names_home_slots(cls)),
         LU(slots - (uint64_t)(ranks - 1) * k));
  }
  if (64u * (uint64_t)(ranks - 1) * k >= slots) {
    FAIL("%s: class %u of %lu slots at R = %u: the shares hold %lu names, "
         "not less than 1/64 of the class",
         what, cls, LU(slots), ranks, LU((uint64_t)(ranks - 1) * k));
  }
  if ((k == 0) != (slots < 64ull * ranks)) {
    FAIL("%s: class %u of %lu slots at R = %u: a share of %lu", what, cls,
         LU(slots), ranks, LU(k));
  }
}

static int shape_share(void) {
  for (unsigned ri = 0; ri < 4; ri++) {
    unsigned ranks = k_ranks[ri];
    scene("share: every class at its own size");
    g_real_slots = true;
    names_up(ranks, 0, 0, 1);
    uint64_t total = 0;
    unsigned first = ARTS_DB_CLASS_COUNT;
    for (unsigned cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
      uint64_t slots = arts_db_class_slots(cls);
      struct arts_db_names_shape_s sh;
      arts_db_names_shape(cls, &sh);
      if (sh.slots != slots) {
        FAIL("class %u opened with %lu slots, its formula %lu", cls,
             LU(sh.slots), LU(slots));
      }
      check_share(cls, slots, ranks, "every class");
      uint64_t k = arts_db_names_share(cls);
      if (k == 0 && first == ARTS_DB_CLASS_COUNT) {
        first = cls;
      }
      if (k != 0 && first != ARTS_DB_CLASS_COUNT) {
        FAIL("at R = %u class %u has a share after class %u had none", ranks,
             cls, first);
      }
      total += (uint64_t)(ranks - 1) * k;
    }
    for (unsigned i = 0; i < sizeof(k_share_rows) / sizeof(k_share_rows[0]);
         i++) {
      unsigned cls = k_share_rows[i].cls;
      if (arts_db_class_slots(cls) != k_share_rows[i].slots) {
        FAIL("class %u has %lu slots, the table's %lu", cls,
             LU(arts_db_class_slots(cls)), LU(k_share_rows[i].slots));
      }
      if (arts_db_names_share(cls) != k_share_rows[i].k[ri]) {
        FAIL("class %u at R = %u: a share of %lu, the table's %lu", cls, ranks,
             LU(arts_db_names_share(cls)), LU(k_share_rows[i].k[ri]));
      }
    }
    if (first != k_first_unshared[ri]) {
      FAIL("at R = %u the first class with no share is %u, the table's %u",
           ranks, first, k_first_unshared[ri]);
    }
    if (total != k_preshared[ri]) {
      FAIL("at R = %u the shares of every class hold %lu names per home, the "
           "table's %lu",
           ranks, LU(total), LU(k_preshared[ri]));
    }
    names_down();

    scene("share: shrunk classes");
    /* Fixed sizes, then the formula's boundaries at this R. */
    static const uint64_t fixed[] = {1,    2,       63,      64,        65,
                                     127,  128,     129,     1000,      1023,
                                     1024, 1048576, 1048583, 1073741824};
    const uint64_t r64 = 64ull * ranks;
    const uint64_t edges[] = {r64 - 1,     r64,     r64 + 1,
                              2 * r64 - 1, 2 * r64, 3 * r64};
    for (unsigned i = 0; i < 20; i++) {
      uint64_t s = i < 14 ? fixed[i] : edges[i - 14];
      names_up(ranks, 0, s, 1);
      check_share(TCLS, s, ranks, "a shrunk class");
      names_down();
    }
  }
  return 0;
}

/* ── batch ───────────────────────────────────────────────────────────────── */

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return x < y ? -1 : x > y;
}

static void expect_distinct(uint64_t *s, uint64_t n, uint64_t slots,
                            const char *what) {
  uint64_t *c = (uint64_t *)malloc((n ? n : 1) * sizeof(uint64_t));
  memcpy(c, s, n * sizeof(uint64_t));
  qsort(c, n, sizeof(uint64_t), cmp_u64);
  for (uint64_t i = 0; i < n; i++) {
    if (c[i] >= slots) {
      FAIL("%s: slot %lu of a class of %lu", what, LU(c[i]), LU(slots));
    }
    if (i > 0 && c[i] == c[i - 1]) {
      FAIL("%s: slot %lu handed out twice", what, LU(c[i]));
    }
  }
  free(c);
}

/* Hands every name of a batch back: its create arrives, then the block's end
 * gives it back. */
static void arrive_and_give(const uint64_t *s, uint64_t n, unsigned rank) {
  for (uint64_t i = 0; i < n; i++) {
    arts_db_names_arrive(TCLS, s[i], 1, rank);
  }
  for (uint64_t i = 0; i < n; i++) {
    arts_db_names_give_slot(TCLS, s[i]);
  }
}

static void expect_counts(const uint32_t *want, unsigned ranks,
                          const char *at) {
  for (unsigned r = 0; r < ranks; r++) {
    if (refill_of(r) != want[r]) {
      FAIL("%s: the refill count of rank %u is %u, the batches handed it %u",
           at, r, refill_of(r), want[r]);
    }
  }
}

static void child_take_of_full_class(void) {
  names_up(4, 0, 2, 1);
  (void)arts_db_names_take(TCLS);
  (void)arts_db_names_take(TCLS);
  (void)arts_db_names_reserve(TCLS, 1);
}

/* Two batch takes racing at a class's first non-empty batch: each waits at
 * the counts' install until both are there. */
static _Atomic(int) g_gate_hits;
static _Thread_local bool t_gate;
static void gate_install(void) {
  if (!t_gate) {
    return;
  }
  atomic_fetch_add_explicit(&g_gate_hits, 1, memory_order_acq_rel);
  uint64_t t0 = now_ms();
  while (atomic_load_explicit(&g_gate_hits, memory_order_acquire) < 2) {
    if (now_ms() - t0 > (uint64_t)g_bound_s * 1000u) {
      FAIL("the second racing batch never reached the counts' install");
    }
    nap_us(20);
  }
}

struct racer_s {
  pthread_t t;
  unsigned rank;
  uint64_t want, got;
  uint64_t out[128];
};

static void *racer_main(void *p) {
  struct racer_s *r = (struct racer_s *)p;
  t_gate = true;
  r->got = arts_db_names_hand_out(TCLS, r->want, r->rank, r->out);
  return NULL;
}

static int shape_batch(void) {
  scene("batch: the home's allocator before any batch");
  names_up(4, 0, 4096, 1);
  if (arts_db_names_avail(TCLS) != home_slots() ||
      arts_db_names_frontier(TCLS) != 0) {
    FAIL("node init left avail %lu and the frontier at %lu: the home's "
         "allocator holds slots' = %lu of the class's 4096 slots, the other "
         "ranks' shares not",
         LU(arts_db_names_avail(TCLS)), LU(arts_db_names_frontier(TCLS)),
         LU(home_slots()));
  }
  {
    /* The frontier hands out its own slice, then the slots past every
     * share, in its fresh order, and never another rank's share. */
    uint64_t taken[17];
    for (unsigned i = 0; i < 17; i++) {
      taken[i] = arts_db_names_take(TCLS);
      if (share_position(taken[i]) || taken[i] != fresh_slot(i)) {
        FAIL("the home's take %u returned slot %lu, the frontier's %lu", i,
             LU(taken[i]), LU(fresh_slot(i)));
      }
    }
    for (unsigned i = 0; i < 17; i++) {
      arts_db_names_give_slot(TCLS, taken[i]);
    }
  }
  if (refill_counts() != NULL) {
    FAIL("the refill counts exist before any batch");
  }
  names_down();

  scene("batch: a full batch from the frontier");
  {
    names_up(4, 0, 4096, 1);
    static uint64_t s[1024];
    uint64_t r = arts_db_names_hand_out(TCLS, 1024, 1, s);
    if (r != 1024) {
      FAIL("a batch of 1024 from a class of 4096 free names gave %lu", LU(r));
    }
    for (uint64_t i = 0; i < r; i++) {
      if (share_position(s[i]) || s[i] != fresh_slot(i)) {
        FAIL("the batch's name %lu is slot %lu, the frontier's %lu", LU(i),
             LU(s[i]), LU(fresh_slot(i)));
      }
    }
    const uint32_t c1[4] = {0, 1024, 0, 0};
    expect_counts(c1, 4, "after a full batch to rank 1");
    if (arts_db_names_avail(TCLS) != home_slots() - 1024) {
      FAIL("avail %lu after a batch of 1024", LU(arts_db_names_avail(TCLS)));
    }
    census_with_leased("a full batch outstanding");
    arrive_and_give(s, r, 1);
    const uint32_t c0[4] = {0, 0, 0, 0};
    expect_counts(c0, 4, "after the batch's creates arrived");
    census_with_leased("the batch handed back");
    names_down();
  }

  scene("batch: returned names before fresh ones, from the bitmap");
  {
    names_up(4, 0, 4096, 1);
    uint64_t t[10];
    for (unsigned i = 0; i < 10; i++) {
      t[i] = arts_db_names_take(TCLS);
    }
    arts_db_names_give_slot(TCLS, t[2]);
    arts_db_names_give_slot(TCLS, t[5]);
    arts_db_names_give_slot(TCLS, t[7]);
    uint64_t s[8];
    uint64_t r = arts_db_names_hand_out(TCLS, 5, 2, s);
    if (r != 5) {
      FAIL("a batch of 5 gave %lu", LU(r));
    }
    uint64_t head[3] = {s[0], s[1], s[2]};
    qsort(head, 3, sizeof(uint64_t), cmp_u64);
    if (head[0] != t[2] || head[1] != t[5] || head[2] != t[7] ||
        s[3] != fresh_slot(10) || s[4] != fresh_slot(11)) {
      FAIL("a batch of 5 with slots %lu, %lu and %lu returned gave %lu %lu "
           "%lu %lu %lu: the returned names, then the frontier's 10 and 11",
           LU(t[2]), LU(t[5]), LU(t[7]), LU(s[0]), LU(s[1]), LU(s[2]), LU(s[3]),
           LU(s[4]));
    }
    arts_db_names_give_slot(TCLS, t[0]);
    arts_db_names_give_slot(TCLS, t[1]);
    uint64_t s2[2];
    if (arts_db_names_hand_out(TCLS, 1, 3, s2) != 1 ||
        (s2[0] != t[0] && s2[0] != t[1]) ||
        arts_db_names_frontier(TCLS) != 12) {
      FAIL("a batch of 1 with two names returned gave slot %lu and left the "
           "frontier at %lu",
           LU(s2[0]), LU(arts_db_names_frontier(TCLS)));
    }
    const uint32_t c[4] = {0, 0, 5, 1};
    expect_counts(c, 4, "after the batches to ranks 2 and 3");
    census_with_leased("two batches outstanding");
    arrive_and_give(s, 5, 2);
    arrive_and_give(s2, 1, 3);
    for (unsigned i = 0; i < 10; i++) {
      if (i != 0 && i != 1 && i != 2 && i != 5 && i != 7) {
        arts_db_names_give_slot(TCLS, t[i]);
      }
    }
    census_with_leased("everything handed back");
    names_down();
  }

  scene("batch: returned names before fresh ones, from the depot");
  {
    g_mag = 4;
    names_up(4, 0, 4096, 1);
    arts_db_names_thread_init();
    uint64_t t[24];
    for (unsigned i = 0; i < 24; i++) {
      t[i] = arts_db_names_take(TCLS);
    }
    for (unsigned i = 0; i < 24; i++) {
      arts_db_names_give_slot(TCLS, t[i]);
    }
    struct arts_db_names_census_s c;
    char why[256];
    if (!arts_db_names_census(TCLS, &c, why, sizeof(why))) {
      FAIL("census: %s", why);
    }
    if (c.entries == 0) {
      FAIL("the scenario put no name in the depot (magazines %lu, bits %lu)",
           LU(c.magazines), LU(c.bits));
    }
    /* The names this thread's magazine holds are not visible to the take. */
    const struct db_names_magazine_s *mag = names_threads[0]->mag[TCLS];
    uint64_t visible = 24 - mag->n;
    uint64_t next = arts_db_names_frontier(TCLS);
    uint64_t s[64];
    uint64_t r = arts_db_names_hand_out(TCLS, visible + 3, 1, s);
    if (r != visible + 3) {
      FAIL("a batch of %lu gave %lu", LU(visible + 3), LU(r));
    }
    for (uint64_t i = 0; i < visible; i++) {
      bool returned = false;
      for (unsigned j = 0; j < 24; j++) {
        returned = returned || s[i] == t[j];
      }
      for (uint32_t j = 0; j < mag->n; j++) {
        returned = returned && s[i] != mag->slot[j];
      }
      if (!returned) {
        FAIL("the batch's name %lu, slot %lu, is not one of the %lu returned "
             "names the depot and the bitmap hold",
             LU(i), LU(s[i]), LU(visible));
      }
    }
    for (uint64_t i = 0; i < 3; i++) {
      if (s[visible + i] != fresh_slot(next + i)) {
        FAIL("the batch's name %lu is slot %lu: after the returned names the "
             "frontier's %lu",
             LU(visible + i), LU(s[visible + i]), LU(fresh_slot(next + i)));
      }
    }
    expect_distinct(s, r, 4096, "the batch from the depot");
    census_with_leased("a batch from the depot outstanding");
    arrive_and_give(s, r, 1);
    census_with_leased("everything handed back");
    names_down();
  }

  scene("batch: a short batch, a refused one, a class used up");
  {
    names_up(4, 0, 10, 1);
    uint64_t a[4], b[8], c[2];
    memset(c, 0xa5, sizeof(c));
    if (arts_db_names_hand_out(TCLS, 4, 1, a) != 4) {
      FAIL("a batch of 4 from 10 free names");
    }
    uint64_t r = arts_db_names_hand_out(TCLS, 8, 2, b);
    if (r != 6) {
      FAIL("a batch of 8 from 6 free names gave %lu, the 6", LU(r));
    }
    if (arts_db_names_avail(TCLS) != 0) {
      FAIL("avail %lu after the class was handed out",
           LU(arts_db_names_avail(TCLS)));
    }
    if (arts_db_names_hand_out(TCLS, 2, 3, c) != 0) {
      FAIL("a batch from a class with no free name gave names");
    }
    if (c[0] != 0xa5a5a5a5a5a5a5a5ull || c[1] != 0xa5a5a5a5a5a5a5a5ull) {
      FAIL("a refused batch wrote its output");
    }
    if (arts_db_names_reserve_some(TCLS, 1) != 0) {
      FAIL("a reservation of a class with no free name reserved");
    }
    const uint32_t cnt[4] = {0, 4, 6, 0};
    expect_counts(cnt, 4, "after a short and a refused batch");
    census_with_leased("the class handed out");
    uint64_t all[10];
    memcpy(all, a, sizeof(a));
    memcpy(all + 4, b, 6 * sizeof(uint64_t));
    expect_distinct(all, 10, 10, "the class handed out in two batches");
    arrive_and_give(a, 4, 1);
    arrive_and_give(b, 6, 2);
    census_with_leased("everything handed back");
    names_down();
  }

  scene("batch: a refused first batch makes no counts");
  {
    names_up(4, 0, 3, 1);
    uint64_t t[3], s[2];
    for (unsigned i = 0; i < 3; i++) {
      t[i] = arts_db_names_take(TCLS);
    }
    if (arts_db_names_hand_out(TCLS, 2, 1, s) != 0) {
      FAIL("a batch from a class with no free name gave names");
    }
    if (refill_counts() != NULL) {
      FAIL("a refused batch made the class's refill counts");
    }
    for (unsigned i = 0; i < 3; i++) {
      arts_db_names_give_slot(TCLS, t[i]);
    }
    names_down();
  }

  scene("batch: a reservation of some names");
  {
    names_up(4, 0, 100, 1);
    uint64_t s[100];
    if (arts_db_names_reserve_some(TCLS, 30) != 30 ||
        arts_db_names_avail(TCLS) != 70) {
      FAIL("a reservation of 30 from 100 free names");
    }
    arts_db_names_obtain(TCLS, 30, s);
    if (arts_db_names_reserve_some(TCLS, 200) != 70 ||
        arts_db_names_avail(TCLS) != 0) {
      FAIL("a reservation of 200 from 70 free names did not take the 70");
    }
    arts_db_names_obtain(TCLS, 70, s + 30);
    if (arts_db_names_reserve_some(TCLS, 1) != 0) {
      FAIL("a reservation of a class with no free name reserved");
    }
    expect_distinct(s, 100, 100, "the reserved names");
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
    for (unsigned i = 0; i < 100; i++) {
      names_issued_mark(TCLS, s[i]);
    }
#endif
    for (unsigned i = 0; i < 100; i++) {
      arts_db_names_give_slot(TCLS, s[i]);
    }
    names_down();
  }

  scene("batch: the home's take of a class with no free name");
  expect_end(child_take_of_full_class,
             "a reservation of a class with no free name",
             "no name of size class", NULL);

  scene("batch: two racing first batches");
  {
    names_up(4, 0, 4096, 1);
    /* The structures that cover the batches' slots exist, so the counts'
     * install is the only one the takes reach. */
    arts_db_names_give_slot(TCLS, arts_db_names_take(TCLS));
    long live = atomic_load_explicit(&g_live, memory_order_relaxed);
    atomic_store_explicit(&g_gate_hits, 0, memory_order_relaxed);
    g_install_hook = gate_install;
    struct racer_s r[2] = {{.rank = 1, .want = 100}, {.rank = 2, .want = 50}};
    for (int i = 0; i < 2; i++) {
      pthread_create(&r[i].t, NULL, racer_main, &r[i]);
    }
    for (int i = 0; i < 2; i++) {
      pthread_join(r[i].t, NULL);
    }
    g_install_hook = NULL;
    if (atomic_load_explicit(&g_gate_hits, memory_order_relaxed) != 2) {
      FAIL("the counts' install was reached %d times by two first batches",
           atomic_load_explicit(&g_gate_hits, memory_order_relaxed));
    }
    if (r[0].got != 100 || r[1].got != 50) {
      FAIL("two batches of 100 and 50 gave %lu and %lu", LU(r[0].got),
           LU(r[1].got));
    }
    long now = atomic_load_explicit(&g_live, memory_order_relaxed);
    if (now != live + 1) {
      FAIL("two racing first batches left %ld count arrays live, not one",
           now - live);
    }
    const uint32_t c[4] = {0, 100, 50, 0};
    expect_counts(c, 4, "after two racing first batches");
    uint64_t all[150];
    memcpy(all, r[0].out, 100 * sizeof(uint64_t));
    memcpy(all + 100, r[1].out, 50 * sizeof(uint64_t));
    expect_distinct(all, 150, 4096, "two racing batches");
    census_with_leased("two racing batches outstanding");
    arrive_and_give(r[0].out, 100, 1);
    arrive_and_give(r[1].out, 50, 2);
    census_with_leased("everything handed back");
    names_down();
  }
  return 0;
}

/* ── arrive ──────────────────────────────────────────────────────────────── */

/* What the arrival had done when it installed its first structure. */
static struct {
  _Atomic(int) hits;
  uint64_t share_in, refill1, issued;
} g_at_install;

static uint64_t issued_count(void) {
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  return arts_db_names_issued();
#else
  return 0;
#endif
}

static void record_install(void) {
  if (atomic_fetch_add_explicit(&g_at_install.hits, 1, memory_order_relaxed) ==
      0) {
    g_at_install.share_in = share_in();
    g_at_install.refill1 = refill_of(1);
    g_at_install.issued = issued_count();
  }
}

static bool slot_issued(uint64_t slot) {
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  uint64_t k = 0, bit = 0;
  names_word_t *iw = names_issued_words(&names_class[TCLS], slot, &k, &bit);
  return iw != NULL &&
         (atomic_load_explicit(&iw[k], memory_order_relaxed) & bit) != 0;
#else
  (void)slot;
  return true;
#endif
}

static bool covered(uint64_t slot) {
  struct db_names_class_s *c = &names_class[TCLS];
  return names_segment(c, slot >> (NAMES_CS + NAMES_SS)) != NULL &&
         (c->levels < 3 ||
          atomic_load_explicit(&c->top_words, memory_order_acquire) != NULL);
}

static uint64_t g_twice_slot;
static void note_counts(void) {
  (void)fprintf(stderr, "child counts: share_in %lu issued %lu\n",
                LU(share_in()), LU(issued_count()));
}
static void child_share_twice(void) {
  g_child_note = note_counts;
  arts_db_names_arrive(TCLS, g_twice_slot, 0, 1);
}

static void child_batch_name_no_batch(void) {
  names_up(2, 0, 4096, 1);
  arts_db_names_arrive(TCLS, 5, 1, 1);
}

static void child_batch_name_other_rank(void) {
  names_up(4, 0, 4096, 1);
  uint64_t s[2];
  (void)arts_db_names_hand_out(TCLS, 2, 1, s);
  arts_db_names_arrive(TCLS, s[0], 1, 2);
}

static void child_batch_name_after_batch(void) {
  names_up(4, 0, 4096, 1);
  uint64_t s[1];
  (void)arts_db_names_hand_out(TCLS, 1, 3, s);
  arts_db_names_arrive(TCLS, s[0], 1, 3);
  arts_db_names_arrive(TCLS, 7, 1, 3);
}

static int shape_arrive(void) {
  /* A class of 2^26 slots: 256 segments of 2^18, a top above them; at R = 2
   * rank 1's share is [2^19, 2^20), in segments 2 and 3. */
  const uint64_t slots = 1ull << 26;
  const uint64_t k = slots / 128;
  scene("arrive: a share's create");
  names_up(2, 0, slots, 1);
  if (arts_db_names_share(TCLS) != k) {
    FAIL("the share of a class of 2^26 slots at R = 2 is %lu",
         LU(arts_db_names_share(TCLS)));
  }
  const uint64_t s = k + 5;
  if (covered(s) || atomic_load_explicit(&names_class[TCLS].root,
                                         memory_order_acquire) != NULL) {
    FAIL("a structure of the class exists before any take or arrival");
  }
  atomic_store_explicit(&g_at_install.hits, 0, memory_order_relaxed);
  g_install_hook = record_install;
  arts_db_names_arrive(TCLS, s, 0, 1);
  g_share_arrived = 1;
  g_install_hook = NULL;
  if (atomic_load_explicit(&g_at_install.hits, memory_order_relaxed) == 0) {
    FAIL("a share's arrival installed no structure for its slot");
  }
  if (g_at_install.share_in != 0) {
    FAIL("a share's arrival counted it before the structures covering its "
         "slot were installed");
  }
  if (g_at_install.issued != 0) {
    FAIL("a share's arrival marked its name issued before the structures "
         "covering its slot were installed");
  }
  if (!covered(s)) {
    FAIL("a share's arrival left its slot's segment or top uninstalled");
  }
  if (names_segment(&names_class[TCLS], 0) != NULL) {
    FAIL("a share's arrival installed a segment that does not cover its slot");
  }
  if (!slot_issued(s) ||
      issued_count() != (ARTS_DB_NAMES_ISSUED_ON ? 1u : 0u)) {
    FAIL("a share's arrival did not mark its name issued");
  }
  if (share_in() != 1 || refill_counts() != NULL) {
    FAIL("a share's arrival counted %lu shares and made refill counts %s",
         LU(share_in()), refill_counts() != NULL ? "too" : "not");
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  scene("arrive: a share's create arrives twice");
  g_twice_slot = s;
  expect_end(child_share_twice, "a name that arrives while issued",
             "was issued twice", "child counts: share_in 1 issued 1");
#endif

  scene("arrive: a batch's create");
  uint64_t b[2];
  if (arts_db_names_hand_out(TCLS, 2, 1, b) != 2) {
    FAIL("a batch of 2");
  }
  arts_db_names_arrive(TCLS, b[0], 1, 1);
  if (refill_of(1) != 1 || !slot_issued(b[0]) || share_in() != 1) {
    FAIL("a batch name's arrival left the refill count at %u, the share "
         "count at %lu",
         refill_of(1), LU(share_in()));
  }
  /* A batch's name whose structures are absent: the arrival's order on the
   * refill count's path. */
  const uint64_t far = 7 * (1ull << 18) + 3;
  atomic_store_explicit(&g_at_install.hits, 0, memory_order_relaxed);
  uint64_t issued_before = issued_count();
  g_install_hook = record_install;
  arts_db_names_arrive(TCLS, far, 1, 1);
  g_install_hook = NULL;
  if (atomic_load_explicit(&g_at_install.hits, memory_order_relaxed) == 0) {
    FAIL("an arrival in a segment never installed installed nothing");
  }
  if (g_at_install.refill1 != 1) {
    FAIL("a batch name's arrival took its refill count before the structures "
         "covering its slot were installed");
  }
  if (g_at_install.issued != issued_before) {
    FAIL("a batch name's arrival marked it issued before the structures "
         "covering its slot were installed");
  }
  if (!covered(far) || !slot_issued(far) || refill_of(1) != 0) {
    FAIL("a batch name's arrival left its slot uncovered, unmarked or the "
         "refill count at %u",
         refill_of(1));
  }
  /* Hand back: the share's name and b[0] arrived and are given back, as
   * their destroys give them; b[1] never arrived and goes back to the
   * allocator as it was handed out; far never left the frontier, so only its
   * mark goes. */
  arts_db_names_give_slot(TCLS, s);
  arts_db_names_give_slot(TCLS, b[0]);
  names_give(TCLS, b[1]);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  names_hand_back(TCLS, far);
#endif
  census_with_leased("every arrival handed back");
  names_down();

#ifndef NDEBUG
  scene("arrive: a batch's name with no batch outstanding to its rank");
  expect_end(child_batch_name_no_batch, "a class with no batch yet",
             "arrived from rank 1 as a batch's name", NULL);
  expect_end(child_batch_name_other_rank, "a batch handed to another rank",
             "arrived from rank 2 as a batch's name", NULL);
  expect_end(child_batch_name_after_batch,
             "a rank whose batch's names all arrived",
             "arrived from rank 3 as a batch's name", NULL);
#endif
  return 0;
}

/* ── The lease on one thread, against a reference of its word ────────────── */

typedef enum arts_db_lease_act_e act_t;
static const char *act_name(act_t a) {
  switch (a) {
  case ARTS_DB_LEASE_NAME:
    return "NAME";
  case ARTS_DB_LEASE_ASK:
    return "ASK";
  case ARTS_DB_LEASE_WAIT:
    return "WAIT";
  case ARTS_DB_LEASE_SERVE:
    return "SERVE";
  case ARTS_DB_LEASE_DONE:
    return "DONE";
  }
  return "?";
}

/* The reference of the lease's word, from the description in db_lease.h:
 * what a take, an answer and a closing step each make of it.  The messages
 * call it "the rows". */
struct rows_s {
  uint64_t k, b, thr, w;
  uint64_t held, waiters;
  bool dry, asking;
  bool out;        /* a request asked for and not answered */
  bool installing; /* an answer's installer holds the request slot */
  uint64_t out_want;
  unsigned out_waiting;
  uint64_t serving; /* hand-offs the answer's count took and not made */
  uint64_t share_next;
};

static uint64_t rows_thr(uint64_t k, uint64_t b) {
  return (min64(k, b) + 1) / 2;
}

static uint64_t rows_cap(uint64_t k, uint64_t b, uint64_t w) {
  return min64(b, k + w) + rows_thr(k, b) + w;
}

static uint64_t rows_want(const struct rows_s *m) {
  return min64(m->b, m->k - m->held + m->waiters);
}

static uint64_t rows_word(const struct rows_s *m) {
  return (m->asking ? LEASE_ASKING : 0) | (m->dry ? LEASE_DRY : 0) |
         (m->waiters << 46) | m->held;
}

/* A take: a reservation while one is held, else a registration; the request
 * slot set by the take that finds it free and either waits or leaves fewer
 * than the threshold held with the last answer not dry. */
static act_t rows_take(struct rows_s *m, bool *registers, bool *sets_slot) {
  if (m->held > 0) {
    m->held--;
    *registers = false;
    *sets_slot = !m->asking && !m->dry && m->held < m->thr;
  } else {
    m->waiters++;
    *registers = true;
    *sets_slot = !m->asking;
  }
  if (*sets_slot) {
    m->asking = true;
    m->out = true;
    m->out_want = rows_want(m);
    m->out_waiting = m->waiters != 0;
  }
  return *sets_slot   ? ARTS_DB_LEASE_ASK
         : *registers ? ARTS_DB_LEASE_WAIT
                      : ARTS_DB_LEASE_NAME;
}

/* An answer of n names: they serve the waiters first, the rest is held; dry
 * exactly when n is 0; the request slot stays with the installer. */
static void rows_serve(struct rows_s *m, uint64_t n) {
  uint64_t served = min64(n, m->waiters);
  m->waiters -= served;
  m->held += n - served;
  m->dry = n == 0;
  m->serving = served;
  m->out = false;
  m->installing = true;
}

/* The closing step: asks again for a waiter or, not dry, for a supply below
 * the threshold; frees the slot otherwise. */
static act_t rows_close(struct rows_s *m) {
  m->installing = false;
  if (m->waiters != 0 || (!m->dry && m->held < m->thr)) {
    m->out = true;
    m->out_want = rows_want(m);
    m->out_waiting = m->waiters != 0;
    return ARTS_DB_LEASE_ASK;
  }
  m->asking = false;
  return ARTS_DB_LEASE_DONE;
}

/* Properties every committed value of the word has. */
static void word_invariants(uint64_t w, uint64_t k, uint64_t thr,
                            const char *at) {
  uint64_t held = lease_held(w), waiters = lease_waiters(w);
  bool dry = (w & LEASE_DRY) != 0, asking = (w & LEASE_ASKING) != 0;
  if (held > k) {
    FAIL("%s: %lu names held, above the share of %lu", at, LU(held), LU(k));
  }
  if (waiters != 0 && held != 0) {
    FAIL("%s: %lu takes wait while %lu names are held", at, LU(waiters),
         LU(held));
  }
  if (!asking && waiters != 0) {
    FAIL("%s: %lu takes wait and no request is out", at, LU(waiters));
  }
  if (!asking && !dry && held < thr) {
    FAIL("%s: %lu names held, below the threshold %lu, the last answer not "
         "dry, and no request is out",
         at, LU(held), LU(thr));
  }
}

#define NODES 64
#define SENT_BYTE 0xa5
static const uint64_t SENT_SLOT = 0xfeedfacecafebeefull;

struct tk_s {
  struct arts_db_lease_waiter_s node;
  struct arts_db_lease_out_s out;
  bool in_use;
};

/* An operation of the driver under way: a take or an answer.  The rows'
 * effect of each of its steps on the word is applied at the seam before the
 * step's compare-and-swap, at the attempt where nothing changes the word any
 * more, so what is expected is the rows' decision on the word that
 * compare-and-swap commits. */
enum { OP_TAKE = 1, OP_ANSWER = 2 };
struct op_s {
  int kind;
  unsigned num; /* a take's number */
  struct tk_s *t;
  bool decided, reg, sets;
  act_t act;
  uint64_t want, word;
  unsigned waiting;
  _Atomic(uint64_t) *cells_before;
  unsigned calls;
  uint64_t n;
  bool served, closed, oldest_read;
  act_t close_act;
  arts_guid_t oldest;
  unsigned close_calls;
};
#define LEVELS 8

struct drv_s {
  struct arts_db_lease_s *L;
  struct rows_s m;
  uint64_t base, pool_next, pool_end, slots;
  struct tk_s tk[NODES];
  unsigned fifo[NODES];
  unsigned fhead, fcount;
  uint64_t *cells;
  uint64_t ncells, cells_cap;
  uint8_t *seen;
  unsigned edt_next;
  uint64_t names, asks;
  struct op_s op[LEVELS];
  unsigned level;
  /* Plans of a scenario, each acting on the outermost operation only; a
   * decided plan returns whether it changed the word. */
  unsigned handoff_calls;
  void (*handoff_plan)(struct drv_s *, unsigned call);
  void (*reg_plan)(struct drv_s *);
  void (*reserved_plan)(struct drv_s *);
  bool (*decided_plan)(struct drv_s *, unsigned site, unsigned call);
  bool walk;
  uint64_t batch[1024];
  uint64_t nbatch;
  uint64_t last_claim;
};
static struct drv_s *g_drv;

static void out_sentinel(struct arts_db_lease_out_s *o) {
  memset(o, SENT_BYTE, sizeof(*o));
}

static bool out_untouched(const struct arts_db_lease_out_s *o) {
  const unsigned char *p = (const unsigned char *)o;
  for (size_t i = 0; i < sizeof(*o); i++) {
    if (p[i] != SENT_BYTE) {
      return false;
    }
  }
  return true;
}

static void expect_word(struct drv_s *d, const char *at) {
  uint64_t w = atomic_load_explicit(&d->L->ctl, memory_order_relaxed);
  uint64_t r = rows_word(&d->m);
  if (w != r) {
    FAIL("%s: the word holds %lu held, %lu waiting%s%s; the rows: %lu held, "
         "%lu waiting%s%s",
         at, LU(lease_held(w)), LU(lease_waiters(w)),
         (w & LEASE_DRY) ? ", dry" : "",
         (w & LEASE_ASKING) ? ", the request slot set" : "", LU(d->m.held),
         LU(d->m.waiters), d->m.dry ? ", dry" : "",
         d->m.asking ? ", the request slot set" : "");
  }
  word_invariants(w, d->m.k, d->m.thr, at);
}

static void seen_slot(struct drv_s *d, uint64_t slot, const char *at) {
  if (slot >= d->slots) {
    FAIL("%s: slot %lu of a class of %lu", at, LU(slot), LU(d->slots));
  }
  if (d->seen[slot >> 3] & (1u << (slot & 7))) {
    FAIL("%s: slot %lu handed out twice", at, LU(slot));
  }
  d->seen[slot >> 3] |= (uint8_t)(1u << (slot & 7));
  d->names++;
}

/* A name claimed for a reservation: the share's next offset while one is
 * left, else a slot the cells hold. */
static void expect_claim(struct drv_s *d, arts_guid_t name, unsigned source,
                         bool share_first, const char *at) {
  if ((uint64_t)ARTS_GUID_GET_RANK(name) != 0 ||
      ARTS_GUID_DB_GET_SZHINT(name) != TCLS) {
    FAIL("%s: the name 0x%lx is not of the lease's home and class", at,
         LU(name));
  }
  uint64_t slot = arts_db_name_slot(name);
  if (name != arts_db_name_make(0, TCLS, slot)) {
    FAIL("%s: the name 0x%lx is no start", at, LU(name));
  }
  if (share_first && d->m.share_next < d->m.k) {
    if (source != 0 || slot != d->base + d->m.share_next) {
      FAIL("%s: slot %lu from source %u; the share's next offset is slot %lu",
           at, LU(slot), source, LU(d->base + d->m.share_next));
    }
    d->m.share_next++;
  } else {
    uint64_t i = 0;
    while (i < d->ncells && d->cells[i] != slot) {
      i++;
    }
    if (source != 1 || i == d->ncells) {
      FAIL("%s: slot %lu from source %u is no batch's name the cells hold", at,
           LU(slot), source);
    }
    d->cells[i] = d->cells[--d->ncells];
  }
  d->last_claim = slot;
  seen_slot(d, slot, at);
}

static struct tk_s *node_get(struct drv_s *d) {
  for (unsigned i = 0; i < NODES; i++) {
    if (!d->tk[i].in_use) {
      d->tk[i].in_use = true;
      return &d->tk[i];
    }
  }
  FAIL("no free node");
}

static unsigned tk_index(struct drv_s *d, struct tk_s *t) {
  return (unsigned)(t - d->tk);
}

static struct op_s *op_push(struct drv_s *d, int kind) {
  if (d->level + 1 >= LEVELS) {
    FAIL("operations nested too deep");
  }
  struct op_s *p = &d->op[++d->level];
  memset(p, 0, sizeof(*p));
  p->kind = kind;
  return p;
}

static void drv_answer(struct drv_s *d, uint64_t n);

/* One take, its decision and request checked against the rows. */
static act_t drv_take(struct drv_s *d) {
  struct tk_s *t = node_get(d);
  sem_init(&t->node.posted, 0, 0);
  t->node.edt = (arts_guid_t)(0x7000u + ++d->edt_next);
  t->node.slot = SENT_SLOT;
  out_sentinel(&t->out);
  struct op_s *p = op_push(d, OP_TAKE);
  p->num = d->edt_next;
  p->t = t;
  act_t got = arts_db_lease_take(d->L, &t->node, &t->out);
  d->level--;
  if (!p->decided) {
    FAIL("take %u returned without the seam before its compare-and-swap",
         p->num);
  }
  if (got != p->act) {
    FAIL("take %u returned %s; the rows decide %s", p->num, act_name(got),
         act_name(p->act));
  }
  if (got == ARTS_DB_LEASE_ASK) {
    d->asks++;
    if (atomic_load_explicit(&d->L->cells, memory_order_relaxed) == NULL) {
      FAIL("take %u asked with no cells installed for the answer", p->num);
    }
    if (t->out.want != p->want) {
      FAIL("take %u asks for %lu names; the rows ask min(B, share - held + "
           "waiting) = %lu",
           p->num, LU(t->out.want), LU(p->want));
    }
    if (t->out.want < 1 || t->out.want > d->m.b) {
      FAIL("take %u asks for %lu names, outside 1 to the batch bound %lu",
           p->num, LU(t->out.want), LU(d->m.b));
    }
    if (t->out.waiting != p->waiting) {
      FAIL("take %u asks with waiting %u; the rows %u", p->num, t->out.waiting,
           p->waiting);
    }
    if (t->out.waiting_edt != (p->reg ? t->node.edt : NULL_GUID)) {
      FAIL("take %u asks naming EDT 0x%lx, not %s", p->num,
           LU(t->out.waiting_edt), p->reg ? "its own" : "none");
    }
  }
  if (p->reg) {
    if (atomic_load_explicit(&d->L->waiters.head, memory_order_relaxed) !=
        &t->node.link) {
      FAIL("take %u returned %s with its node not the queue's newest", p->num,
           act_name(got));
    }
    if (t->node.slot != SENT_SLOT || sem_trywait(&t->node.posted) == 0) {
      FAIL("take %u returned %s with its node written or posted", p->num,
           act_name(got));
    }
    d->fifo[(d->fhead + d->fcount++) % NODES] = tk_index(d, t);
  } else {
    expect_claim(d, t->out.name, t->out.source, true, "a take's name");
    sem_destroy(&t->node.posted);
    t->in_use = false;
  }
  expect_word(d, "after a take");
  return got;
}

/* A random legal step of another party at a seam before a compare-and-swap
 * of the outermost operation: a take, or, before a take's, an answer. */
static bool walk_change(struct drv_s *d, unsigned site) {
  uint64_t before = atomic_load_explicit(&d->L->ctl, memory_order_relaxed);
  bool outer_take = site == ARTS_DB_LEASE_DECIDED_TAKE;
  if (outer_take && d->m.out && !d->m.installing && rnd() % 2 == 0) {
    uint64_t want = d->m.out_want, n;
    if (!d->m.out_waiting && rnd() % 3 == 0) {
      n = 0;
    } else {
      n = 1 + rnd() % want;
    }
    drv_answer(d, n);
  } else if (d->m.held > 0 || d->fcount + (outer_take ? 1u : 0u) < d->m.w) {
    (void)drv_take(d);
  } else {
    return false;
  }
  return atomic_load_explicit(&d->L->ctl, memory_order_relaxed) != before;
}

/* The seam before each compare-and-swap on the word: a plan (or a walk) of
 * the outermost operation may change the word first; at the attempt where
 * nothing does, the operation's step is applied to the rows. */
static void drv_decided_hook(unsigned site, struct arts_db_lease_s *L) {
  struct drv_s *d = g_drv;
  if (d == NULL || d->level == 0) {
    FAIL("a compare-and-swap's seam with no operation under way");
  }
  struct op_s *p = &d->op[d->level];
  bool take = site == ARTS_DB_LEASE_DECIDED_TAKE;
  bool close = site == ARTS_DB_LEASE_DECIDED_CLOSE;
  if (p->kind != (take ? OP_TAKE : OP_ANSWER)) {
    FAIL("a compare-and-swap's seam of another operation's step");
  }
  if (close && !p->oldest_read) {
    /* The closing step read the queue's oldest node before its first
     * decision and reads it no more. */
    p->oldest_read = true;
    p->oldest = d->fcount ? d->tk[d->fifo[d->fhead]].node.edt : NULL_GUID;
  }
  bool done = take ? p->decided : close ? p->closed : p->served;
  if (done) {
    FAIL("%s: a compare-and-swap failed with nothing changing the word",
         take    ? "a take"
         : close ? "a closing step"
                 : "an answer's count");
  }
  unsigned call = close ? p->close_calls++ : p->calls++;
  if (d->level == 1) {
    uint64_t before = atomic_load_explicit(&L->ctl, memory_order_relaxed);
    bool changed = false;
    if (d->decided_plan != NULL) {
      changed = d->decided_plan(d, site, call);
    } else if (d->walk && rnd() % 100 < 20) {
      changed = walk_change(d, site);
    }
    if (changed &&
        atomic_load_explicit(&L->ctl, memory_order_relaxed) != before) {
      return;
    }
  }
  if (take) {
    p->act = rows_take(&d->m, &p->reg, &p->sets);
    p->want = d->m.out_want;
    p->waiting = d->m.out_waiting;
    p->word = rows_word(&d->m);
    p->cells_before = atomic_load_explicit(&L->cells, memory_order_relaxed);
    p->decided = true;
  } else if (close) {
    p->close_act = rows_close(&d->m);
    p->closed = true;
  } else {
    rows_serve(&d->m, p->n);
    p->served = true;
  }
}

/* The seam between a waiting take's registration and its push. */
static void drv_reg_hook(struct arts_db_lease_s *L) {
  struct drv_s *d = g_drv;
  struct op_s *p = d != NULL ? &d->op[d->level] : NULL;
  if (p == NULL || p->kind != OP_TAKE || !p->decided || !p->reg) {
    FAIL("a registration's seam with no take registering");
  }
  struct tk_s *t = p->t;
  uint64_t w = atomic_load_explicit(&L->ctl, memory_order_relaxed);
  if ((w & LEASE_ASKING) == 0) {
    FAIL("take %u: a waiting take is registered and no request is out", p->num);
  }
  if (w != p->word) {
    FAIL("take %u: at its registration the word holds %lu held, %lu "
         "waiting; the rows %lu held, %lu waiting",
         p->num, LU(lease_held(w)), LU(lease_waiters(w)),
         LU(lease_held(p->word)), LU(lease_waiters(p->word)));
  }
  if (atomic_load_explicit(&L->waiters.head, memory_order_relaxed) ==
      &t->node.link) {
    FAIL("take %u: its node is on the queue before its registration's seam",
         p->num);
  }
  if (p->sets) {
    if (!out_untouched(&t->out)) {
      FAIL("take %u: the request was formed before the waiting take's node "
           "was pushed",
           p->num);
    }
    if (atomic_load_explicit(&L->cells, memory_order_relaxed) !=
        p->cells_before) {
      FAIL("take %u: the cells were installed before the waiting take's node "
           "was pushed",
           p->num);
    }
  }
  if (d->level != 1) {
    return;
  }
  if (d->reg_plan != NULL) {
    void (*plan)(struct drv_s *) = d->reg_plan;
    d->reg_plan = NULL;
    plan(d);
  } else if (d->walk && d->m.out && !d->m.installing && rnd() % 2 == 0) {
    /* An answer installed now serves only nodes already pushed. */
    uint64_t cap = min64(d->m.out_want, d->fcount);
    uint64_t n;
    if (!d->m.out_waiting && rnd() % 3 == 0) {
      n = 0;
    } else if (cap == 0) {
      return;
    } else {
      n = 1 + rnd() % cap;
    }
    drv_answer(d, n);
  }
}

/* The seam between a reserving take's compare-and-swap and its claim. */
static void drv_reserved_hook(struct arts_db_lease_s *L) {
  struct drv_s *d = g_drv;
  struct op_s *p = d != NULL ? &d->op[d->level] : NULL;
  if (p == NULL || p->kind != OP_TAKE || !p->decided || p->reg) {
    FAIL("a reservation's seam with no take reserving");
  }
  uint64_t w = atomic_load_explicit(&L->ctl, memory_order_relaxed);
  if (w != p->word) {
    FAIL("take %u: at its reservation the word holds %lu held, %lu "
         "waiting; the rows %lu held, %lu waiting",
         p->num, LU(lease_held(w)), LU(lease_waiters(w)),
         LU(lease_held(p->word)), LU(lease_waiters(p->word)));
  }
  arts_guid_t unset;
  memset(&unset, SENT_BYTE, sizeof(unset));
  if (p->t->out.name != unset) {
    FAIL("take %u: its name was claimed before its reservation's seam", p->num);
  }
  if (d->level == 1 && d->reserved_plan != NULL) {
    void (*plan)(struct drv_s *) = d->reserved_plan;
    d->reserved_plan = NULL;
    plan(d);
  }
}

/* The seam at every hand-off step of the outermost answer. */
static void drv_handoff_hook(struct arts_db_lease_s *L) {
  (void)L;
  struct drv_s *d = g_drv;
  if (d == NULL || d->level != 1 || d->op[1].kind != OP_ANSWER) {
    return;
  }
  unsigned call = d->handoff_calls++;
  if (d->handoff_plan != NULL) {
    d->handoff_plan(d, call);
  } else if (d->walk && rnd() % 100 < 30) {
    for (unsigned i = 0, n = 1 + (unsigned)(rnd() % 2); i < n; i++) {
      if (d->m.held > 0 || d->fcount < d->m.w) {
        (void)drv_take(d);
      }
    }
  }
}

/* The answer to the request out: n names (or none) installed, then the
 * hand-offs and the closing step, each checked against the rows. */
static void drv_answer(struct drv_s *d, uint64_t n) {
  if (!d->m.out || d->m.installing) {
    FAIL("an answer with no request out");
  }
  if (n > d->m.out_want || (n == 0 && d->m.out_waiting)) {
    FAIL("the unit answers %lu to a request of %lu", LU(n), LU(d->m.out_want));
  }
  uint64_t slots[1024];
  if (n > 1024 || d->pool_next + n > d->pool_end) {
    FAIL("the home's names for batches ran out");
  }
  for (uint64_t i = 0; i < n; i++) {
    slots[i] = d->pool_next++;
    if (d->ncells == d->cells_cap) {
      FAIL("more names in the cells than the unit tracks");
    }
    d->cells[d->ncells++] = slots[i];
    d->batch[i] = slots[i];
  }
  d->nbatch = n;
  /* The answer is in its installer's hands: no other request is out. */
  d->m.out = false;
  d->m.installing = true;
  struct op_s *p = op_push(d, OP_ANSWER);
  p->n = n;
  if (n != 0) {
    arts_db_lease_install(d->L, slots, n);
  } else {
    arts_db_lease_dry(d->L);
  }
  if (!p->served) {
    FAIL("an answer's count returned without the seam before its "
         "compare-and-swap");
  }
  expect_word(d, n != 0 ? "after an answer's count" : "after a dry answer");
  for (;;) {
    struct arts_db_lease_out_s o;
    out_sentinel(&o);
    bool closing = d->m.serving == 0;
    act_t got = arts_db_lease_serve_next(d->L, &o);
    if (!closing) {
      if (got != ARTS_DB_LEASE_SERVE) {
        FAIL("an installer with %lu hand-offs to make returned %s",
             LU(d->m.serving), act_name(got));
      }
      if (d->fcount == 0) {
        FAIL("an installer served with no waiting take pushed");
      }
      struct tk_s *t = &d->tk[d->fifo[d->fhead]];
      if (o.node != &t->node) {
        unsigned other = 0;
        for (unsigned i = 0; i < NODES; i++) {
          other = o.node == &d->tk[i].node ? i : other;
        }
        FAIL("the installer served node %u before node %u, which was pushed "
             "first",
             other, tk_index(d, t));
      }
      d->fhead = (d->fhead + 1) % NODES;
      d->fcount--;
      if (o.name != arts_db_name_make(0, TCLS, t->node.slot)) {
        FAIL("a SERVE's name 0x%lx is not its node's slot %lu", LU(o.name),
             LU(t->node.slot));
      }
      expect_claim(d, o.name, o.source, false, "a waiting take's name");
      sem_post(&t->node.posted);
      if (sem_trywait(&t->node.posted) != 0) {
        FAIL("a served node's post did not wake its take");
      }
      sem_destroy(&t->node.posted);
      t->in_use = false;
      d->m.serving--;
      continue;
    }
    if (!p->closed) {
      FAIL("the closing step returned without the seam before its "
           "compare-and-swap");
    }
    act_t want = p->close_act;
    if (got != want) {
      FAIL("the closing step returned %s; the rows decide %s with %lu "
           "waiting, %lu held%s",
           act_name(got), act_name(want), LU(d->m.waiters), LU(d->m.held),
           d->m.dry ? ", dry" : "");
    }
    if (got == ARTS_DB_LEASE_ASK) {
      d->asks++;
      if (o.want != d->m.out_want || o.waiting != d->m.out_waiting) {
        FAIL("the closing step asks for %lu names, waiting %u; the rows "
             "min(B, share - held + waiting) = %lu, waiting %u",
             LU(o.want), o.waiting, LU(d->m.out_want), d->m.out_waiting);
      }
      if (o.want < 1 || o.want > d->m.b) {
        FAIL("the closing step asks for %lu names, outside 1 to %lu",
             LU(o.want), LU(d->m.b));
      }
      if (o.waiting_edt != (o.waiting ? p->oldest : NULL_GUID)) {
        FAIL("the closing step's request names EDT 0x%lx, not the oldest "
             "waiting take's when the step read the queue, 0x%lx",
             LU(o.waiting_edt), LU(o.waiting ? p->oldest : NULL_GUID));
      }
    }
    d->level--;
    expect_word(d, "after the closing step");
    return;
  }
}

static void drv_open(struct drv_s *d, unsigned ranks, uint64_t slots,
                     uint64_t b, unsigned w) {
  memset(d, 0, sizeof(*d));
  g_bmax = b;
  names_up(ranks, 1, slots, w);
  d->L = arts_db_lease_of(0, TCLS);
  if (arts_db_lease_of(0, TCLS) != d->L) {
    FAIL("a second look-up made another lease of one home and class");
  }
  uint64_t k = arts_db_names_share(TCLS);
  d->m.k = k;
  d->m.b = b;
  d->m.thr = rows_thr(k, b);
  d->m.w = w;
  d->m.held = k;
  d->base = k;
  d->slots = slots;
  d->pool_next = (uint64_t)ranks * k;
  d->pool_end = slots;
  d->cells_cap = 8192;
  d->cells = (uint64_t *)calloc(d->cells_cap, sizeof(uint64_t));
  d->seen = (uint8_t *)calloc(slots / 8 + 1, 1);
  struct arts_db_lease_s *L = d->L;
  if (L->share != k || L->base != k || L->thr != d->m.thr ||
      L->cap != rows_cap(k, b, w) || L->home != 0 || L->cls != TCLS) {
    FAIL("a lease of share %lu, B %lu, W %u holds share %lu, first slot %lu, "
         "threshold %lu, %lu cells; the rows: %lu, %lu, %lu, %lu",
         LU(k), LU(b), w, LU(L->share), LU(L->base), LU(L->thr), LU(L->cap),
         LU(k), LU(k), LU(d->m.thr), LU(rows_cap(k, b, w)));
  }
  if (atomic_load_explicit(&L->cells, memory_order_relaxed) != NULL ||
      atomic_load_explicit(&L->rule_next, memory_order_relaxed) != 0 ||
      atomic_load_explicit(&L->waiters.head, memory_order_relaxed) !=
          &L->waiters.stub) {
    FAIL("a new lease has cells, a share offset used or a waiting take");
  }
  expect_word(d, "a new lease");
  g_drv = d;
  g_reg_hook = drv_reg_hook;
  g_handoff_hook = drv_handoff_hook;
  g_reserved_hook = drv_reserved_hook;
  g_decided_hook = drv_decided_hook;
}

/* Answers every request until the slot is free, then checks the lease's
 * supply against the rows: held is the share's unused offsets plus the
 * names in the cells. */
static void drv_close(struct drv_s *d) {
  d->walk = false;
  d->handoff_plan = NULL;
  d->reg_plan = NULL;
  d->reserved_plan = NULL;
  d->decided_plan = NULL;
  for (unsigned guard = 0; d->m.out; guard++) {
    if (guard > 10000) {
      FAIL("the requests never ended");
    }
    drv_answer(d, d->m.out_want);
  }
  if (d->m.asking || d->m.waiters != 0 || d->fcount != 0 || d->level != 0) {
    FAIL("the requests ended with a take waiting");
  }
  struct arts_db_lease_s *L = d->L;
  uint64_t used = atomic_load_explicit(&L->rule_next, memory_order_relaxed);
  if (used != d->m.share_next) {
    FAIL("the share's next offset is %lu; %lu offsets were handed out",
         LU(used), LU(d->m.share_next));
  }
  _Atomic(uint64_t) *cell =
      atomic_load_explicit(&L->cells, memory_order_relaxed);
  uint64_t in_cells = 0;
  uint64_t *got = (uint64_t *)calloc(L->cap + 1, sizeof(uint64_t));
  for (uint64_t i = 0; cell != NULL && i < L->cap; i++) {
    uint64_t v = atomic_load_explicit(&cell[i], memory_order_relaxed);
    if (v != 0) {
      got[in_cells++] = v - 1;
    }
  }
  if (in_cells != d->ncells) {
    FAIL("the cells hold %lu names; the batches left %lu", LU(in_cells),
         LU(d->ncells));
  }
  qsort(got, in_cells, sizeof(uint64_t), cmp_u64);
  qsort(d->cells, d->ncells, sizeof(uint64_t), cmp_u64);
  for (uint64_t i = 0; i < in_cells; i++) {
    if (got[i] != d->cells[i]) {
      FAIL("the cells hold slot %lu where the batches left %lu", LU(got[i]),
           LU(d->cells[i]));
    }
  }
  free(got);
  uint64_t held =
      lease_held(atomic_load_explicit(&L->ctl, memory_order_relaxed));
  if (held != (d->m.k - d->m.share_next) + in_cells) {
    FAIL("%lu names held; the share's %lu unused offsets and %lu names in the "
         "cells",
         LU(held), LU(d->m.k - d->m.share_next), LU(in_cells));
  }
  free(d->cells);
  free(d->seen);
  g_drv = NULL;
  names_down();
}

static void take_n(struct drv_s *d, unsigned n, act_t last) {
  for (unsigned i = 0; i < n; i++) {
    act_t a = drv_take(d);
    if (i + 1 == n && a != last) {
      FAIL("the scripted take %u returned %s, the script %s", i + 1,
           act_name(a), act_name(last));
    }
  }
}

static void expect_state(struct drv_s *d, bool asking, uint64_t held,
                         uint64_t waiters, const char *at) {
  if (d->m.asking != asking || d->m.held != held || d->m.waiters != waiters) {
    FAIL("%s: the script expects %lu held, %lu waiting%s", at, LU(held),
         LU(waiters), asking ? ", a request out" : "");
  }
}

/* A walk: random takes, answers (short, full, dry), and steps of another
 * party at the seams. */
static void drv_walk(unsigned ranks, uint64_t slots, uint64_t b, unsigned w,
                     uint64_t seed, unsigned steps) {
  struct drv_s d;
  drv_open(&d, ranks, slots, b, w);
  d.walk = true;
  t_rng = seed | 1u;
  for (unsigned i = 0; i < steps; i++) {
    uint64_t r = rnd() % 100;
    if (d.m.out && r < 35) {
      uint64_t want = d.m.out_want, n;
      if (!d.m.out_waiting && rnd() % 4 == 0) {
        n = 0;
      } else if (rnd() % 3 == 0) {
        n = 1 + rnd() % want;
      } else {
        n = want;
      }
      drv_answer(&d, n);
    } else if (d.m.held > 0 || d.fcount < w) {
      (void)drv_take(&d);
    } else if (d.m.out) {
      drv_answer(&d, d.m.out_want);
    }
  }
  drv_close(&d);
}

static void plan_register_wait(struct drv_s *d, unsigned call) {
  if (call == 0) {
    if (drv_take(d) != ARTS_DB_LEASE_WAIT) {
      FAIL("a take during the hand-offs did not wait");
    }
  }
}

static int shape_decide(void) {
  scene("decide: the cells' capacity");
  {
    /* The cells' capacities at W = 64, B = 1,024 and the derived bound
     * for other shapes: an answer's names plus the cells full when it
     * lands. */
    static const struct {
      uint64_t slots, k, cap;
    } rows[] = {{68719476735ull, 1048575, 1600},
                {67108863ull, 1023, 1600},
                {4194303ull, 63, 223},
                {262143ull, 3, 133},
                {16383ull, 0, 128}};
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      g_bmax = 1024;
      names_up(1024, 1, rows[i].slots, 64);
      struct arts_db_lease_s *L = arts_db_lease_of(0, TCLS);
      if (L->share != rows[i].k || L->cap != rows[i].cap) {
        FAIL("a lease of share %lu at W = 64 holds %lu cells, the table's %lu",
             LU(L->share), LU(L->cap), LU(rows[i].cap));
      }
      names_down();
    }
    static const uint64_t ks[] = {0, 1, 2, 3, 5, 64, 1000, 1u << 20};
    static const uint64_t bs[] = {1, 2, 4, 16, 1024};
    static const unsigned ws[] = {1, 2, 4, 64};
    for (unsigned a = 0; a < sizeof(ks) / sizeof(ks[0]); a++) {
      for (unsigned b = 0; b < sizeof(bs) / sizeof(bs[0]); b++) {
        for (unsigned c = 0; c < sizeof(ws) / sizeof(ws[0]); c++) {
          g_bmax = bs[b];
          names_up(2, 1, 128 * ks[a] + 127, ws[c]);
          struct arts_db_lease_s *L = arts_db_lease_of(0, TCLS);
          uint64_t thr = rows_thr(ks[a], bs[b]);
          uint64_t need = min64(bs[b], ks[a] + ws[c]) + thr + ws[c] - 1;
          if (L->share != ks[a] || L->thr != thr ||
              L->cap != rows_cap(ks[a], bs[b], ws[c]) || L->cap < need) {
            FAIL("a lease of share %lu, B %lu, W %u: threshold %lu and %lu "
                 "cells; the rows: threshold %lu and %lu cells, at least %lu",
                 LU(ks[a]), LU(bs[b]), ws[c], LU(L->thr), LU(L->cap), LU(thr),
                 LU(rows_cap(ks[a], bs[b], ws[c])), LU(need));
          }
          names_down();
        }
      }
    }
  }

  scene("decide: a share of 2, B = 4");
  {
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 127, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    take_n(&d, 2, ARTS_DB_LEASE_WAIT);
    expect_state(&d, true, 0, 2, "two takes wait behind the request");
    drv_answer(&d, 2);
    if (!d.m.out || d.m.out_waiting) {
      FAIL("the closing step after both waiters were served did not ask for "
           "the supply below the threshold");
    }
    drv_answer(&d, 2);
    expect_state(&d, false, 2, 0, "a full answer");
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    take_n(&d, 1, ARTS_DB_LEASE_WAIT);
    drv_answer(&d, 1);
    drv_answer(&d, 2);
    drv_close(&d);
  }

  scene("decide: no share, B = 4");
  {
    struct drv_s d;
    drv_open(&d, 2, 100, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    take_n(&d, 2, ARTS_DB_LEASE_WAIT);
    drv_answer(&d, 1);
    if (!d.m.out || d.m.out_want != 2) {
      FAIL("a short answer left two takes waiting with no request for them");
    }
    drv_answer(&d, 1);
    drv_answer(&d, 1);
    expect_state(&d, false, 0, 0, "every waiting take served");
    take_n(&d, 4, ARTS_DB_LEASE_WAIT);
    drv_answer(&d, d.m.out_want);
    drv_close(&d);
  }

  scene("decide: a share of 1, B = 4");
  {
    struct drv_s d;
    drv_open(&d, 2, 128 + 50, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    take_n(&d, 1, ARTS_DB_LEASE_WAIT);
    drv_answer(&d, 1);
    drv_answer(&d, 1);
    expect_state(&d, false, 1, 0, "the supply back at the share");
    drv_close(&d);
  }

  scene("decide: dry answers");
  {
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 0);
    expect_state(&d, false, 1, 0, "a dry answer to a request no take waits on");
    if (!d.m.dry) {
      FAIL("a dry answer");
    }
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 4);
    expect_state(&d, false, 3, 0, "an answer after a dry one");
    take_n(&d, 2, ARTS_DB_LEASE_ASK);
    take_n(&d, 2, ARTS_DB_LEASE_WAIT);
    drv_answer(&d, 0);
    if (!d.m.out || !d.m.out_waiting) {
      FAIL("a dry answer with a take waiting freed the slot");
    }
    drv_answer(&d, 4);
    drv_close(&d);
  }

  scene("decide: a share of 64, B = 16");
  {
    struct drv_s d;
    drv_open(&d, 2, 64 * 128 + 5, 16, 4);
    take_n(&d, 56, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 16);
    expect_state(&d, false, 23, 0, "a full batch of B names");
    take_n(&d, 16, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 5);
    expect_state(&d, false, 12, 0, "a short answer above the threshold");
    take_n(&d, 5, ARTS_DB_LEASE_ASK);
    drv_close(&d);
  }

  scene("decide: a share of 64, B = 1024");
  {
    struct drv_s d;
    drv_open(&d, 2, 64 * 128 + 5, 1024, 4);
    take_n(&d, 33, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 33);
    expect_state(&d, false, 64, 0, "an answer that fills the share");
    take_n(&d, 68, ARTS_DB_LEASE_WAIT);
    drv_close(&d);
  }

  scene("decide: a share of 2^20, B = 1024");
  {
    struct drv_s d;
    drv_open(&d, 2, 128ull << 20, 1024, 4);
    take_n(&d, (1u << 20) - 511, ARTS_DB_LEASE_ASK);
    if (d.m.out_want != 1024) {
      FAIL("the first request asks for %lu", LU(d.m.out_want));
    }
    take_n(&d, 100, ARTS_DB_LEASE_NAME);
    drv_answer(&d, 1024);
    expect_state(&d, false, 1435, 0, "a batch of B");
    drv_close(&d);
  }

  return 0;
}

/* ── seams ───────────────────────────────────────────────────────────────── */

static void plan_answer_one(struct drv_s *d) { drv_answer(d, 1); }

/* At an older reservation's seam: a batch answers the request out, then a
 * later take spends the share's last offset. */
static void plan_batch_then_share(struct drv_s *d) {
  drv_answer(d, d->m.out_want);
  if (drv_take(d) != ARTS_DB_LEASE_NAME) {
    FAIL("a take after the batch did not take a name");
  }
}

/* At an older reservation's seam: a batch answers the request out, then a
 * later take whose scan starts at the old name's cell claims it. */
static uint64_t g_old_slot;
static void plan_batch_then_old_cell(struct drv_s *d) {
  drv_answer(d, 2);
  _Atomic(uint64_t) *cell =
      atomic_load_explicit(&d->L->cells, memory_order_relaxed);
  unsigned at = 0;
  while (at < d->L->cap &&
         atomic_load_explicit(&cell[at], memory_order_relaxed) !=
             g_old_slot + 1) {
    at++;
  }
  if (at == d->L->cap) {
    FAIL("the old name is not in the cells");
  }
  unsigned save = arts_thread_info.thread_id;
  arts_thread_info.thread_id = at;
  act_t a = drv_take(d);
  arts_thread_info.thread_id = save;
  if (a != ARTS_DB_LEASE_ASK || d->last_claim != g_old_slot) {
    FAIL("a later take scanning from the old name's cell returned %s with "
         "slot %lu, not the old slot %lu",
         act_name(a), LU(d->last_claim), LU(g_old_slot));
  }
}

static void plan_reserve_during_handoff(struct drv_s *d, unsigned call) {
  if (call == 0) {
    if (drv_take(d) != ARTS_DB_LEASE_NAME) {
      FAIL("a take that reserves during the hand-offs asked or waited");
    }
  }
}

static int shape_seams(void) {
  scene("seams: a waiting take's registration before its push");
  {
    struct drv_s d;
    drv_open(&d, 2, 100, 4, 4);
    /* The first take of a lease with no share registers and sets the
     * request slot: at the seam the word counts it with the slot set, its
     * node is not yet pushed, the cells are not yet installed and its
     * request not yet formed (the seam's hook checks each). */
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    take_n(&d, 1, ARTS_DB_LEASE_WAIT);
    /* An answer installed while the third take's push is pending: it serves
     * the first, and the closing step asks for the two others. */
    d.reg_plan = plan_answer_one;
    take_n(&d, 1, ARTS_DB_LEASE_WAIT);
    if (!d.m.out || d.m.out_want != 2 || !d.m.out_waiting) {
      FAIL("an answer at a registration's seam did not ask for the two takes "
           "left waiting");
    }
    drv_answer(&d, 2);
    drv_close(&d);
  }

  scene("seams: a take that waits during the hand-offs");
  {
    struct drv_s d;
    drv_open(&d, 2, 100, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.handoff_plan = plan_register_wait;
    d.handoff_calls = 0;
    drv_answer(&d, 1);
    d.handoff_plan = NULL;
    if (!d.m.out || !d.m.out_waiting || d.m.out_want != 1) {
      FAIL("the closing step did not ask for the take that registered "
           "during the hand-offs");
    }
    drv_answer(&d, 1);
    drv_close(&d);
  }

  scene("seams: a take that reserves during the hand-offs");
  {
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 3, ARTS_DB_LEASE_ASK);
    d.handoff_plan = plan_reserve_during_handoff;
    d.handoff_calls = 0;
    drv_answer(&d, 1);
    d.handoff_plan = NULL;
    if (!d.m.out || d.m.out_waiting) {
      FAIL("the closing step did not ask for the supply a take during the "
           "hand-offs left below the threshold");
    }
    drv_close(&d);
  }

  scene("seams: a reservation older than the batch whose cell it claims, "
        "the share spent by a later take");
  {
    /* A share of 4, threshold 2: the third take asks; the fourth reserves
     * the last name held; at its seam the batch is installed and a later
     * take spends the share's last offset, so the older reservation's claim
     * takes one of the batch's names. */
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    uint64_t first = d.pool_next, n = d.m.out_want;
    d.reserved_plan = plan_batch_then_share;
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    if (d.reserved_plan != NULL) {
      FAIL("the reservation's seam was never reached");
    }
    if (d.last_claim < first || d.last_claim >= first + n) {
      FAIL("the older reservation claimed slot %lu, not one of the batch's "
           "[%lu, %lu)",
           LU(d.last_claim), LU(first), LU(first + n));
    }
    drv_close(&d);
  }

  scene("seams: a reservation older than the batch whose cell it claims, "
        "the old cell taken by a later take");
  {
    /* The share spent and one old name in the cells while a request is out:
     * a take reserves it; at its seam a batch of two is installed and a
     * later take claims the old name, so the older reservation's claim
     * takes one of the batch's. */
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    g_old_slot = d.pool_next;
    drv_answer(&d, 1);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    expect_state(&d, true, 1, 0, "one old name held, a request out");
    uint64_t first = d.pool_next;
    d.reserved_plan = plan_batch_then_old_cell;
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    if (d.last_claim < first || d.last_claim >= first + 2) {
      FAIL("the older reservation claimed slot %lu, not one of the batch's "
           "[%lu, %lu)",
           LU(d.last_claim), LU(first), LU(first + 2));
    }
    drv_close(&d);
  }

  scene("seams: an ask that does not wait carries its name");
  {
    /* The take claims its name before it returns the ask, whose answer
     * cannot come before its send: with the share spent and one name left
     * in the cells, that name is the one the ask carries. */
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_ASK);
    drv_answer(&d, 2);
    take_n(&d, 2, ARTS_DB_LEASE_ASK);
    drv_close(&d);
  }
  return 0;
}

/* ── retry ───────────────────────────────────────────────────────────────── */

/* The rows' decision of the operation under way on the word as it is now:
 * a take's action, or an answer's count's or closing step's next word and
 * request. */
static act_t peek_take(const struct rows_s *m) {
  struct rows_s c = *m;
  bool r, s;
  return rows_take(&c, &r, &s);
}

static uint64_t peek_serve(const struct rows_s *m, uint64_t n) {
  struct rows_s c = *m;
  rows_serve(&c, n);
  return rows_word(&c);
}

static uint64_t peek_close(const struct rows_s *m) {
  struct rows_s c = *m;
  act_t a = rows_close(&c);
  return a == ARTS_DB_LEASE_DONE
             ? 0
             : (c.out_want << 2) | (c.out_waiting << 1) | 1u;
}

static uint64_t peek_of(struct drv_s *d, unsigned site) {
  switch (site) {
  case ARTS_DB_LEASE_DECIDED_TAKE:
    return (uint64_t)peek_take(&d->m);
  case ARTS_DB_LEASE_DECIDED_SERVE:
    return peek_serve(&d->m, d->op[1].n);
  default:
    return peek_close(&d->m);
  }
}

/* A change at the seam must change the operation's decision. */
static void expect_flip(struct drv_s *d, unsigned site, unsigned call,
                        uint64_t was) {
  if (peek_of(d, site) == was) {
    FAIL("the change at the seam's call %u leaves the rows' decision as it "
         "was",
         call);
  }
}

static void take_expect(struct drv_s *d, act_t want, const char *what) {
  act_t a = drv_take(d);
  if (a != want) {
    FAIL("%s returned %s, not %s", what, act_name(a), act_name(want));
  }
}

static bool plan_take_once(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_TAKE || call != 0) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  take_expect(d, ARTS_DB_LEASE_NAME, "another take reserving");
  expect_flip(d, site, call, was);
  return true;
}

/* A take that decided to reserve, then, change after change: to ask, to
 * wait, to ask, to wait, and to reserve again. */
static bool plan_take_chain(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_TAKE || call > 4) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  switch (call) {
  case 0:
    take_expect(d, ARTS_DB_LEASE_NAME, "another take reserving");
    break;
  case 1:
    take_expect(d, ARTS_DB_LEASE_ASK, "another take asking");
    break;
  case 2:
    drv_answer(d, 0);
    break;
  case 3:
    take_expect(d, ARTS_DB_LEASE_ASK, "another take registering");
    break;
  default:
    drv_answer(d, d->m.out_want);
    break;
  }
  expect_flip(d, site, call, was);
  return true;
}

/* An answer's count that must count one more waiting take, three times. */
static bool plan_serve_waiters(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_SERVE || call > 2) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  take_expect(d, ARTS_DB_LEASE_WAIT, "a take registering");
  expect_flip(d, site, call, was);
  return true;
}

/* An answer's count that must count one name fewer held. */
static bool plan_serve_reserve(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_SERVE || call != 0) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  take_expect(d, ARTS_DB_LEASE_NAME, "a take reserving");
  expect_flip(d, site, call, was);
  return true;
}

/* A closing step that decided to free the slot, then must ask: for the
 * supply below the threshold, for more of it, and for a waiting take. */
static bool plan_close_chain(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_CLOSE || call > 2) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  take_expect(d, call < 2 ? ARTS_DB_LEASE_NAME : ARTS_DB_LEASE_WAIT,
              call < 2 ? "a take reserving" : "a take registering");
  expect_flip(d, site, call, was);
  return true;
}

/* A closing step after a dry answer that decided to free the slot, then
 * must ask for a take that registers. */
static bool plan_close_dry(struct drv_s *d, unsigned site, unsigned call) {
  if (site != ARTS_DB_LEASE_DECIDED_CLOSE || call != 0) {
    return false;
  }
  uint64_t was = peek_of(d, site);
  take_expect(d, ARTS_DB_LEASE_WAIT, "a take registering");
  expect_flip(d, site, call, was);
  return true;
}

/* The outermost operation just ended reached the seam before its
 * compare-and-swap once per change and once more for the attempt that
 * committed. */
static void expect_attempts(struct drv_s *d, bool close, unsigned want) {
  unsigned got = close ? d->op[1].close_calls : d->op[1].calls;
  if (got != want) {
    FAIL("the seam before the compare-and-swap was reached %u times, not %u",
         got, want);
  }
}

static int shape_retry(void) {
  scene("retry: a take decides again after one change");
  {
    /* A share of 2, threshold 1: the take decides to reserve (2 to 1); at
     * its seam another take reserves, so on the word it now finds the take
     * leaves fewer than the threshold and asks. */
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    d.decided_plan = plan_take_once;
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = NULL;
    expect_attempts(&d, false, 2);
    drv_close(&d);
  }

  scene("retry: a take decides again after each of five changes");
  {
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    d.decided_plan = plan_take_chain;
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    d.decided_plan = NULL;
    expect_attempts(&d, false, 6);
    drv_close(&d);
  }

  scene("retry: an answer's count counts the takes that register at its seam");
  {
    /* A share of 2: the second take asks for 2 with nothing held; at the
     * answer's seam three takes register, one by one. */
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = plan_serve_waiters;
    drv_answer(&d, 2);
    d.decided_plan = NULL;
    expect_attempts(&d, false, 4);
    expect_state(&d, true, 0, 1, "two takes served, one left waiting");
    drv_close(&d);
  }

  scene("retry: an answer's count after a take reserved at its seam");
  {
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = plan_serve_reserve;
    drv_answer(&d, 3);
    d.decided_plan = NULL;
    expect_attempts(&d, false, 2);
    expect_state(&d, false, 3, 0, "the batch on the supply a take lowered");
    drv_close(&d);
  }

  scene("retry: a dry answer's count with takes registering at its seam");
  {
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = plan_serve_waiters;
    drv_answer(&d, 0);
    d.decided_plan = NULL;
    expect_attempts(&d, false, 4);
    if (!d.m.out || !d.m.out_waiting) {
      FAIL("a dry answer counted takes registering at its seam and freed the "
           "slot");
    }
    drv_close(&d);
  }

  scene("retry: a closing step decides again after each of three changes");
  {
    /* A share of 4, threshold 2: an answer of one name brings the supply to
     * 2 and the closing step decides to free the slot; at its seam two
     * takes reserve and a third registers. */
    struct drv_s d;
    drv_open(&d, 2, 4 * 128 + 3, 4, 4);
    take_n(&d, 2, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = plan_close_chain;
    drv_answer(&d, 1);
    d.decided_plan = NULL;
    expect_attempts(&d, true, 4);
    if (!d.m.out || !d.m.out_waiting || d.m.out_want != 4) {
      FAIL("the closing step did not ask for 4 with a take waiting");
    }
    drv_close(&d);
  }

  scene("retry: a closing step after a dry answer, a take registered at its "
        "seam");
  {
    struct drv_s d;
    drv_open(&d, 2, 2 * 128 + 50, 4, 4);
    take_n(&d, 1, ARTS_DB_LEASE_NAME);
    take_n(&d, 1, ARTS_DB_LEASE_ASK);
    d.decided_plan = plan_close_dry;
    drv_answer(&d, 0);
    d.decided_plan = NULL;
    expect_attempts(&d, true, 2);
    if (!d.m.out || !d.m.out_waiting) {
      FAIL("the closing step after a dry answer freed the slot with a take "
           "waiting");
    }
    drv_close(&d);
  }
  return 0;
}

static int shape_walk(void) {
  scene("walks");
  {
    static const uint64_t ks[] = {0, 1, 2, 3, 4, 7, 64};
    static const uint64_t bs[] = {1, 2, 4, 16, 1024};
    static const unsigned ws[] = {1, 3};
    uint64_t seed = 1;
    for (unsigned a = 0; a < sizeof(ks) / sizeof(ks[0]); a++) {
      for (unsigned b = 0; b < sizeof(bs) / sizeof(bs[0]); b++) {
        for (unsigned c = 0; c < sizeof(ws) / sizeof(ws[0]); c++) {
          for (unsigned s = 0; s < 12; s++) {
            drv_walk(1024, 65536 * ks[a] + 60000, bs[b], ws[c],
                     (s < 10 ? seed++ : g_seed + seed++), 300);
          }
        }
      }
    }
  }
  return 0;
}

/* ── threads ─────────────────────────────────────────────────────────────── */

/* The home: requests in the order sent, answered by an installer thread. */
struct req_s {
  uint64_t want;
  unsigned waiting;
  arts_guid_t edt;
  int who; /* the installer to answer it, -1 for any */
};
#define QCAP 16
static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_qc = PTHREAD_COND_INITIALIZER;
static struct req_s g_q[QCAP];
static unsigned g_qh, g_qn, g_busy;
static bool g_qstop;

/* The request slot as a token: a take's ask takes it, an installer's
 * closing step gives it back (at the seam before that step) and takes it
 * again when it asks. */
static _Atomic(int) g_tok;
static _Atomic(uint64_t) g_progress;

static void tok_take(const char *who) {
  if (atomic_fetch_add_explicit(&g_tok, 1, memory_order_acq_rel) != 0) {
    FAIL("%s asked while a request was out or an installer held the slot", who);
  }
}

static void q_send(struct req_s r) {
  pthread_mutex_lock(&g_qm);
  if (g_qn == QCAP) {
    FAIL("requests piled up");
  }
  g_q[(g_qh + g_qn++) % QCAP] = r;
  pthread_cond_broadcast(&g_qc);
  pthread_mutex_unlock(&g_qm);
}

/* Takes the oldest request addressed to installer me (-1: any request). */
static bool q_take(struct req_s *r, int me) {
  pthread_mutex_lock(&g_qm);
  for (;;) {
    bool mine =
        g_qn != 0 && (me < 0 || g_q[g_qh].who < 0 || g_q[g_qh].who == me);
    if (mine || g_qstop) {
      break;
    }
    pthread_cond_wait(&g_qc, &g_qm);
  }
  if (g_qn == 0 || (me >= 0 && g_q[g_qh].who >= 0 && g_q[g_qh].who != me)) {
    pthread_mutex_unlock(&g_qm);
    return false;
  }
  *r = g_q[g_qh];
  g_qh = (g_qh + 1) % QCAP;
  g_qn--;
  g_busy++;
  pthread_mutex_unlock(&g_qm);
  return true;
}

static void q_done(void) {
  pthread_mutex_lock(&g_qm);
  g_busy--;
  pthread_cond_broadcast(&g_qc);
  pthread_mutex_unlock(&g_qm);
}

static void q_reset(void) {
  pthread_mutex_lock(&g_qm);
  g_qh = g_qn = g_busy = 0;
  g_qstop = false;
  pthread_mutex_unlock(&g_qm);
  atomic_store_explicit(&g_tok, 0, memory_order_relaxed);
}

/* What the takers and installers recorded. */
struct mt_s {
  struct arts_db_lease_s *L;
  uint64_t k, b, thr, base, share_end, pool_lo;
  unsigned takers, per, dry_pct, short_pct;
  _Atomic(uint64_t) pool_next;
  uint64_t pool_end;
  uint64_t *installed;
  uint64_t installed_cap;
  _Atomic(uint64_t) ninstalled;
  _Atomic(int) final;
  _Atomic(uint64_t) requests, answers;
  /* The windows a soak meets: takes that found the request slot held and
   * waited (WAIT); closing steps that asked for a take waiting (a take the
   * answer did not serve, or one that registered during the hand-offs);
   * answers taken by another installer than the previous answer's (the
   * waiter queue's consumer handed between threads); and the attempts at
   * each step's compare-and-swap on the word, beyond one per step (another
   * thread's step changed the word between the decision and the CAS). */
  _Atomic(uint64_t) waits, waiting_asks, switches;
  _Atomic(uint64_t) take_calls, serve_calls, close_calls;
  _Atomic(unsigned) last_installer;
  unsigned installers; /* a soak's installer threads, 0 outside the soaks */
};
static struct mt_s g_mt;

/* A soak's request goes to an installer its sender picks at random, as the
 * home's answers reach whichever progress thread dispatches them. */
static int soak_who(void) {
  return g_mt.installers > 1 ? (int)(rnd() % g_mt.installers) : -1;
}

static void mt_check_word(const char *at) {
  uint64_t w = atomic_load_explicit(&g_mt.L->ctl, memory_order_relaxed);
  word_invariants(w, g_mt.k, g_mt.thr, at);
}

static void mt_check_name(arts_guid_t name, unsigned source, const char *at) {
  uint64_t slot = arts_db_name_slot(name);
  if ((uint64_t)ARTS_GUID_GET_RANK(name) != 0 ||
      ARTS_GUID_DB_GET_SZHINT(name) != TCLS ||
      name != arts_db_name_make(0, TCLS, slot)) {
    FAIL("%s: the name 0x%lx is not of the lease's home and class", at,
         LU(name));
  }
  if (source == 0 ? (slot < g_mt.base || slot >= g_mt.share_end)
                  : (slot < g_mt.pool_lo || slot >= g_mt.pool_end)) {
    FAIL("%s: slot %lu from source %u is neither the share's nor a batch's", at,
         LU(slot), source);
  }
}

static void mt_wait(struct arts_db_lease_waiter_s *node) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += g_bound_s;
  for (;;) {
    if (sem_timedwait(&node->posted, &ts) == 0) {
      return;
    }
    if (errno == ETIMEDOUT) {
      FAIL("a waiting take was not served within %u s", g_bound_s);
    }
  }
}

struct taker_s {
  pthread_t t;
  unsigned id;
  uint64_t *slots;
  unsigned *sources;
  unsigned n;
};

static void *taker_main(void *p) {
  struct taker_s *tk = (struct taker_s *)p;
  arts_thread_info.thread_id = tk->id;
  arts_thread_info.group_pos = tk->id;
  for (unsigned i = 0; i < g_mt.per; i++) {
    struct arts_db_lease_waiter_s node;
    struct arts_db_lease_out_s out;
    sem_init(&node.posted, 0, 0);
    node.edt = (arts_guid_t)(((uint64_t)tk->id << 32) | (i + 1));
    node.slot = SENT_SLOT;
    act_t a = arts_db_lease_take(g_mt.L, &node, &out);
    mt_check_word("after a take on a thread");
    arts_guid_t name = NULL_GUID;
    unsigned source = 1;
    switch (a) {
    case ARTS_DB_LEASE_NAME:
      name = out.name;
      source = out.source;
      break;
    case ARTS_DB_LEASE_ASK:
      tok_take("a take");
      atomic_fetch_add_explicit(&g_mt.requests, 1, memory_order_relaxed);
      if (out.want < 1 || out.want > g_mt.b) {
        FAIL("a take asks for %lu names, outside 1 to %lu", LU(out.want),
             LU(g_mt.b));
      }
      if (out.waiting ? out.waiting_edt != node.edt
                      : out.waiting_edt != NULL_GUID) {
        FAIL("a take's ask names EDT 0x%lx", LU(out.waiting_edt));
      }
      if (!out.waiting) {
        name = out.name;
        source = out.source;
      }
      q_send(
          (struct req_s){out.want, out.waiting, out.waiting_edt, soak_who()});
      if (out.waiting) {
        mt_wait(&node);
        name = arts_db_name_make(0, TCLS, node.slot);
      }
      break;
    case ARTS_DB_LEASE_WAIT:
      atomic_fetch_add_explicit(&g_mt.waits, 1, memory_order_relaxed);
      mt_wait(&node);
      name = arts_db_name_make(0, TCLS, node.slot);
      break;
    default:
      FAIL("a take returned %s", act_name(a));
    }
    sem_destroy(&node.posted);
    mt_check_name(name, source, "a take's name");
    tk->slots[tk->n] = arts_db_name_slot(name);
    tk->sources[tk->n++] = source;
    atomic_fetch_add_explicit(&g_progress, 1, memory_order_relaxed);
    if (rnd() % 8 == 0) {
      sched_yield();
    }
  }
  return NULL;
}

/* An installer's seam: before its closing step it gives the slot's token
 * back; a closing step that asks takes it again. */
static _Thread_local bool t_installer;
static _Thread_local int t_park_handoff;
static _Thread_local bool t_park_reg;
static _Thread_local bool t_park_reserved;
static _Atomic(int) g_parked, g_release;

static void park_here(void) {
  atomic_store_explicit(&g_parked, 1, memory_order_release);
  wait_flag(&g_release, 1, "the release of a parked thread");
  atomic_store_explicit(&g_release, 0, memory_order_relaxed);
}

static void mt_reg_hook(struct arts_db_lease_s *L) {
  uint64_t w = atomic_load_explicit(&L->ctl, memory_order_relaxed);
  if ((w & LEASE_ASKING) == 0) {
    FAIL("a waiting take is registered on a thread and no request is out");
  }
  if (t_park_reg) {
    t_park_reg = false;
    park_here();
  }
  fuzz();
}

static void mt_reserved_hook(struct arts_db_lease_s *L) {
  (void)L;
  if (t_park_reserved) {
    t_park_reserved = false;
    park_here();
  }
  fuzz();
}

static void mt_decided_hook(unsigned site, struct arts_db_lease_s *L) {
  (void)L;
  if (atomic_load_explicit(&g_interleave, memory_order_relaxed)) {
    _Atomic(uint64_t) *calls =
        site == ARTS_DB_LEASE_DECIDED_TAKE    ? &g_mt.take_calls
        : site == ARTS_DB_LEASE_DECIDED_SERVE ? &g_mt.serve_calls
                                              : &g_mt.close_calls;
    atomic_fetch_add_explicit(calls, 1, memory_order_relaxed);
  }
  fuzz();
}

/* Two makers of a class's lease table held at each install until both are
 * there: [0] the class's array of lease pointers, [1] a lease. */
static _Atomic(int) g_made_hits[2];
static _Thread_local bool t_gate_made;
static void mt_made_hook(struct arts_db_lease_s *lease) {
  if (t_gate_made) {
    int k = lease != NULL;
    atomic_fetch_add_explicit(&g_made_hits[k], 1, memory_order_acq_rel);
    uint64_t t0 = now_ms();
    while (atomic_load_explicit(&g_made_hits[k], memory_order_acquire) < 2) {
      if (now_ms() - t0 > (uint64_t)g_bound_s * 1000u) {
        FAIL("the second maker never reached the install of %s",
             k ? "a lease" : "the class's array of lease pointers");
      }
      nap_us(20);
    }
  }
  fuzz();
}

static void mt_handoff_hook(struct arts_db_lease_s *L) {
  if (t_park_handoff > 0 && --t_park_handoff == 0) {
    park_here();
  }
  fuzz();
  if (t_installer && L->serving == 0) {
    if (atomic_fetch_sub_explicit(&g_tok, 1, memory_order_acq_rel) != 1) {
      FAIL("an installer's closing step found the request slot's token "
           "held elsewhere");
    }
  }
}

/* Answers one request: n of its names, or none, then the hand-offs. */
static void answer(const struct req_s *r) {
  uint64_t n = r->want;
  if (!atomic_load_explicit(&g_mt.final, memory_order_acquire)) {
    if (!r->waiting && rnd() % 100 < g_mt.dry_pct) {
      n = 0;
    } else if (rnd() % 100 < g_mt.short_pct) {
      n = 1 + rnd() % r->want;
    }
  }
  uint64_t slots[1024];
  if (n > 1024) {
    FAIL("a request of %lu names", LU(n));
  }
  uint64_t first =
      atomic_fetch_add_explicit(&g_mt.pool_next, n, memory_order_relaxed);
  if (first + n > g_mt.pool_end) {
    FAIL("the home's names for batches ran out");
  }
  for (uint64_t i = 0; i < n; i++) {
    slots[i] = first + i;
    uint64_t at =
        atomic_fetch_add_explicit(&g_mt.ninstalled, 1, memory_order_relaxed);
    if (at >= g_mt.installed_cap) {
      FAIL("more batch names installed than the takes and the cells use");
    }
    g_mt.installed[at] = slots[i];
  }
  atomic_fetch_add_explicit(&g_mt.answers, 1, memory_order_relaxed);
  unsigned me = arts_thread_info.thread_id;
  unsigned prev =
      atomic_exchange_explicit(&g_mt.last_installer, me, memory_order_relaxed);
  if (prev != 0 && prev != me) {
    atomic_fetch_add_explicit(&g_mt.switches, 1, memory_order_relaxed);
  }
  if (n != 0) {
    arts_db_lease_install(g_mt.L, slots, n);
  } else {
    arts_db_lease_dry(g_mt.L);
  }
  if ((atomic_load_explicit(&g_mt.L->ctl, memory_order_relaxed) &
       LEASE_ASKING) == 0) {
    FAIL("the request slot was free while an installer handed out");
  }
  mt_check_word("after an answer's count on a thread");
  for (;;) {
    struct arts_db_lease_out_s o;
    act_t a = arts_db_lease_serve_next(g_mt.L, &o);
    if (a == ARTS_DB_LEASE_SERVE) {
      if (o.source != 1) {
        FAIL("a waiting take's name from source %u", o.source);
      }
      mt_check_name(o.name, 1, "a waiting take's name");
      if (o.name != arts_db_name_make(0, TCLS, o.node->slot)) {
        FAIL("a SERVE's name is not its node's slot");
      }
      sem_post(&o.node->posted);
      atomic_fetch_add_explicit(&g_progress, 1, memory_order_relaxed);
      continue;
    }
    if (a == ARTS_DB_LEASE_ASK) {
      tok_take("an installer's closing step");
      atomic_fetch_add_explicit(&g_mt.requests, 1, memory_order_relaxed);
      if (o.waiting) {
        atomic_fetch_add_explicit(&g_mt.waiting_asks, 1, memory_order_relaxed);
      }
      if (o.want < 1 || o.want > g_mt.b) {
        FAIL("a closing step asks for %lu names, outside 1 to %lu", LU(o.want),
             LU(g_mt.b));
      }
      q_send((struct req_s){o.want, o.waiting, o.waiting_edt, soak_who()});
    } else if (a != ARTS_DB_LEASE_DONE) {
      FAIL("an installer's step returned %s", act_name(a));
    }
    mt_check_word("after a closing step on a thread");
    return;
  }
}

struct inst_s {
  pthread_t t;
  unsigned id;
  int idx;        /* the soak's installer index */
  unsigned limit; /* answers to take, 0 for no limit */
};

static void *installer_main(void *p) {
  struct inst_s *in = (struct inst_s *)p;
  arts_thread_info.thread_id = in->id;
  arts_thread_info.group_pos = in->id;
  t_installer = true;
  struct req_s r;
  for (unsigned done = 0; in->limit == 0 || done < in->limit; done++) {
    if (!q_take(&r, in->idx)) {
      break;
    }
    answer(&r);
    q_done();
  }
  return NULL;
}

static void mt_open(unsigned ranks, uint64_t slots, uint64_t b,
                    unsigned takers) {
  g_bmax = b;
  names_up(ranks, 1, slots, takers);
  memset(&g_mt, 0, sizeof(g_mt));
  g_mt.L = arts_db_lease_of(0, TCLS);
  g_mt.k = arts_db_names_share(TCLS);
  g_mt.b = b;
  g_mt.thr = rows_thr(g_mt.k, b);
  g_mt.base = g_mt.k;
  g_mt.share_end = 2 * g_mt.k;
  g_mt.pool_lo = (uint64_t)ranks * g_mt.k;
  atomic_store_explicit(&g_mt.pool_next, g_mt.pool_lo, memory_order_relaxed);
  g_mt.pool_end = slots;
  g_mt.installed_cap = 4096;
  g_mt.installed = (uint64_t *)calloc(g_mt.installed_cap, sizeof(uint64_t));
  q_reset();
  g_reg_hook = mt_reg_hook;
  g_handoff_hook = mt_handoff_hook;
  g_reserved_hook = mt_reserved_hook;
  g_decided_hook = mt_decided_hook;
  g_made_hook = mt_made_hook;
}

/* Waits until no request is out and no installer runs, then stops them. */
static void mt_quiesce(struct inst_s *in, unsigned n) {
  atomic_store_explicit(&g_mt.final, 1, memory_order_release);
  uint64_t t0 = now_ms();
  for (;;) {
    pthread_mutex_lock(&g_qm);
    bool idle = g_qn == 0 && g_busy == 0 &&
                atomic_load_explicit(&g_tok, memory_order_acquire) == 0;
    if (idle) {
      g_qstop = true;
      pthread_cond_broadcast(&g_qc);
    }
    pthread_mutex_unlock(&g_qm);
    if (idle) {
      break;
    }
    if (now_ms() - t0 > (uint64_t)g_bound_s * 1000u) {
      FAIL("the requests did not end within %u s", g_bound_s);
    }
    nap_us(200);
  }
  for (unsigned i = 0; i < n; i++) {
    pthread_join(in[i].t, NULL);
  }
}

/* The end: every take one distinct name; the share's names its first
 * offsets; the batches' names the installed ones, the rest in the cells;
 * held the share's unused offsets plus the names in the cells. */
static void mt_finish(struct taker_s *tk, unsigned takers, uint64_t prefix) {
  struct arts_db_lease_s *L = g_mt.L;
  uint64_t w = atomic_load_explicit(&L->ctl, memory_order_relaxed);
  word_invariants(w, g_mt.k, g_mt.thr, "at the end");
  if ((w & LEASE_ASKING) || lease_waiters(w) != 0) {
    FAIL("at the end a request is out or a take waits");
  }
  if (atomic_load_explicit(&g_mt.requests, memory_order_relaxed) !=
      atomic_load_explicit(&g_mt.answers, memory_order_relaxed)) {
    FAIL("%lu requests and %lu answers",
         LU(atomic_load_explicit(&g_mt.requests, memory_order_relaxed)),
         LU(atomic_load_explicit(&g_mt.answers, memory_order_relaxed)));
  }
  uint64_t total = prefix;
  for (unsigned i = 0; i < takers; i++) {
    if (tk[i].n != g_mt.per) {
      FAIL("taker %u made %u takes of %u", i, tk[i].n, g_mt.per);
    }
    total += tk[i].n;
  }
  uint64_t *all = (uint64_t *)malloc(total * sizeof(uint64_t));
  uint64_t n = 0, from_share = prefix, from_batch = 0;
  for (uint64_t i = 0; i < prefix; i++) {
    all[n++] = g_mt.base + i;
  }
  for (unsigned i = 0; i < takers; i++) {
    for (unsigned j = 0; j < tk[i].n; j++) {
      all[n++] = tk[i].slots[j];
      from_share += tk[i].sources[j] == 0;
      from_batch += tk[i].sources[j] != 0;
    }
  }
  qsort(all, n, sizeof(uint64_t), cmp_u64);
  for (uint64_t i = 1; i < n; i++) {
    if (all[i] == all[i - 1]) {
      FAIL("slot %lu handed to two takes", LU(all[i]));
    }
  }
  uint64_t used =
      min64(atomic_load_explicit(&L->rule_next, memory_order_relaxed), g_mt.k);
  if (from_share != used) {
    FAIL("%lu takes got the share's names; %lu offsets were used",
         LU(from_share), LU(used));
  }
  for (uint64_t i = 0; i < used; i++) {
    if (all[i] != g_mt.base + i) {
      FAIL("the share's offset %lu was never handed out", LU(i));
    }
  }
  uint64_t ninst = atomic_load_explicit(&g_mt.ninstalled, memory_order_relaxed);
  qsort(g_mt.installed, ninst, sizeof(uint64_t), cmp_u64);
  _Atomic(uint64_t) *cell =
      atomic_load_explicit(&L->cells, memory_order_relaxed);
  uint64_t in_cells = 0;
  uint64_t *left = (uint64_t *)calloc(L->cap + 1, sizeof(uint64_t));
  for (uint64_t i = 0; cell != NULL && i < L->cap; i++) {
    uint64_t v = atomic_load_explicit(&cell[i], memory_order_relaxed);
    if (v != 0) {
      left[in_cells++] = v - 1;
    }
  }
  if (from_batch + in_cells != ninst) {
    FAIL("%lu batch names installed; %lu handed to takes and %lu in the "
         "cells",
         LU(ninst), LU(from_batch), LU(in_cells));
  }
  /* The installed names are exactly the takes' batch names and the cells'. */
  uint64_t *got =
      (uint64_t *)malloc((from_batch + in_cells + 1) * sizeof(uint64_t));
  memcpy(got, all + used, from_batch * sizeof(uint64_t));
  memcpy(got + from_batch, left, in_cells * sizeof(uint64_t));
  qsort(got, from_batch + in_cells, sizeof(uint64_t), cmp_u64);
  for (uint64_t i = 0; i < ninst; i++) {
    if (got[i] != g_mt.installed[i]) {
      FAIL("slot %lu handed out or left in the cells, slot %lu installed",
           LU(got[i]), LU(g_mt.installed[i]));
    }
  }
  if (lease_held(w) != (g_mt.k - used) + in_cells) {
    FAIL("%lu names held at the end; the share's %lu unused offsets and %lu "
         "names in the cells",
         LU(lease_held(w)), LU(g_mt.k - used), LU(in_cells));
  }
  free(got);
  free(left);
  free(all);
  free(g_mt.installed);
  for (unsigned i = 0; i < takers; i++) {
    free(tk[i].slots);
    free(tk[i].sources);
  }
}

/* A watch that ends the run when nothing moves. */
static _Atomic(int) g_watch;
static void *watch_main(void *p) {
  (void)p;
  uint64_t last = 0, since = now_ms();
  while (atomic_load_explicit(&g_watch, memory_order_acquire)) {
    uint64_t now = atomic_load_explicit(&g_progress, memory_order_relaxed);
    if (now != last) {
      last = now;
      since = now_ms();
    } else if (now_ms() - since > (uint64_t)g_bound_s * 1000u) {
      FAIL("no take or hand-off for %u s", g_bound_s);
    }
    nap_us(20000);
  }
  return NULL;
}

struct mt_cfg_s {
  const char *name;
  const char *tag;
  unsigned ranks;
  uint64_t slots, b;
  unsigned takers, per, installers, dry_pct, short_pct;
  bool spend; /* the share spent on this thread down to the takes' count */
  /* The supply runs out within a run, so takes wait and the requests are
   * many.  False for a share above B, whose answers keep a supply: that soak
   * exists for the share's tail and the batches behind it, and makes few
   * waiting takes and few answers by its configuration. */
  bool runs_out;
};

/* What the threaded soaks ran, for the PASS line. */
static char g_soaks[1024];

/* A soak's takes per taker: as configured without fuzz; under fuzz, which
 * widens every window at the seams it delays, fewer by the factor
 * 10 / (10 + pct), and never fewer than 200. */
static unsigned soak_per(unsigned per) {
  unsigned scaled = (unsigned)((uint64_t)per * 10u / (10u + g_fuzz_pct));
  return g_fuzz_pct == 0 ? per : scaled < 200u ? 200u : scaled;
}

static void mt_run(const struct mt_cfg_s *c) {
  scene(c->name);
  mt_open(c->ranks, c->slots, c->b, c->takers);
  unsigned per = soak_per(c->per);
  size_t used = strlen(g_soaks);
  (void)snprintf(g_soaks + used, sizeof(g_soaks) - used, "%s%s %ux%u",
                 used ? ", " : "", c->tag, c->takers, per);
  g_mt.per = per;
  g_mt.installers = c->installers;
  free(g_mt.installed);
  g_mt.installed_cap = (uint64_t)c->takers * per + g_mt.L->cap + c->b + 16;
  g_mt.installed = (uint64_t *)calloc(g_mt.installed_cap, sizeof(uint64_t));
  g_mt.dry_pct = c->dry_pct;
  g_mt.short_pct = c->short_pct;
  /* The share's first offsets, taken on this thread with no other alive,
   * down to as many as one taker takes: the takers spend the rest and go
   * on to the batches. */
  uint64_t prefix = c->spend ? g_mt.k - per : 0;
  for (uint64_t i = 0; i < prefix; i++) {
    struct arts_db_lease_waiter_s node;
    struct arts_db_lease_out_s out;
    node.edt = (arts_guid_t)1;
    if (arts_db_lease_take(g_mt.L, &node, &out) != ARTS_DB_LEASE_NAME ||
        out.source != 0 || arts_db_name_slot(out.name) != g_mt.base + i) {
      FAIL("the share's take %lu", LU(i));
    }
  }
  struct taker_s tk[16];
  struct inst_s in[2];
  memset(tk, 0, sizeof(tk));
  memset(in, 0, sizeof(in));
  atomic_store_explicit(&g_watch, 1, memory_order_relaxed);
  pthread_t watch;
  interleave(1);
  pthread_create(&watch, NULL, watch_main, NULL);
  for (unsigned i = 0; i < c->installers; i++) {
    in[i].id = c->takers + 1 + i;
    in[i].idx = (int)i;
    pthread_create(&in[i].t, NULL, installer_main, &in[i]);
  }
  for (unsigned i = 0; i < c->takers; i++) {
    tk[i].id = 1 + i;
    tk[i].slots = (uint64_t *)calloc(per, sizeof(uint64_t));
    tk[i].sources = (unsigned *)calloc(per, sizeof(unsigned));
    pthread_create(&tk[i].t, NULL, taker_main, &tk[i]);
  }
  for (unsigned i = 0; i < c->takers; i++) {
    pthread_join(tk[i].t, NULL);
  }
  mt_quiesce(in, c->installers);
  atomic_store_explicit(&g_watch, 0, memory_order_release);
  pthread_join(watch, NULL);
  mt_finish(tk, c->takers, prefix);
  uint64_t takes = (uint64_t)c->takers * per;
  uint64_t answers = atomic_load_explicit(&g_mt.answers, memory_order_relaxed);
  uint64_t w = atomic_load_explicit(&g_mt.waits, memory_order_relaxed);
  uint64_t wa = atomic_load_explicit(&g_mt.waiting_asks, memory_order_relaxed);
  uint64_t sw = atomic_load_explicit(&g_mt.switches, memory_order_relaxed);
  uint64_t rt =
      atomic_load_explicit(&g_mt.take_calls, memory_order_relaxed) - takes;
  uint64_t rs =
      atomic_load_explicit(&g_mt.serve_calls, memory_order_relaxed) - answers;
  uint64_t rc =
      atomic_load_explicit(&g_mt.close_calls, memory_order_relaxed) - answers;
  char changes[32];
  if (c->installers > 1) {
    (void)snprintf(changes, sizeof(changes), "%lu", LU(sw));
  } else {
    (void)snprintf(changes, sizeof(changes), "-");
  }
  used = strlen(g_soaks);
  (void)snprintf(g_soaks + used, sizeof(g_soaks) - used,
                 " (waits %lu, waiting asks %lu, installer changes %s, "
                 "retries %lu/%lu/%lu)",
                 LU(w), LU(wa), changes, LU(rt), LU(rs), LU(rc));
  if (g_fuzz_pct != 0) {
    /* Under fuzz the soak must meet every window its configuration can
     * produce: one installer makes no installer change, and a soak whose
     * supply rarely runs out makes few waiting takes and few answers. */
    const char *missed =
        rt == 0                        ? "retried take"
        : c->installers > 1 && sw == 0 ? "answer taken by another installer"
        : c->runs_out && w == 0        ? "take that waited"
        : c->runs_out && wa == 0 ? "closing step that asked for a waiting take"
        : c->runs_out && rs == 0 ? "retried answer's count"
        : c->runs_out && rc == 0 ? "retried closing step"
                                 : NULL;
    if (missed != NULL) {
      FAIL("under fuzz the soak met no %s", missed);
    }
  }
  names_down();
}

/* One waiting take held before its push, on its own thread. */
struct one_s {
  pthread_t t;
  unsigned id;
  bool park_reg, park_reserved;
  struct arts_db_lease_waiter_s node;
  struct arts_db_lease_out_s out;
  _Atomic(int) act; /* the take's result, + 1 */
  _Atomic(int) served;
};

static void *one_main(void *p) {
  struct one_s *o = (struct one_s *)p;
  arts_thread_info.thread_id = o->id;
  t_park_reg = o->park_reg;
  t_park_reserved = o->park_reserved;
  /* The take's own thread writes what its push publishes. */
  o->node.edt = (arts_guid_t)(0x9000u + o->id);
  act_t a = arts_db_lease_take(g_mt.L, &o->node, &o->out);
  atomic_store_explicit(&o->act, (int)a + 1, memory_order_release);
  if (a == ARTS_DB_LEASE_ASK) {
    tok_take("a take");
    atomic_fetch_add_explicit(&g_mt.requests, 1, memory_order_relaxed);
    q_send((struct req_s){o->out.want, o->out.waiting, o->out.waiting_edt, -1});
  }
  if (a != ARTS_DB_LEASE_NAME && (a != ARTS_DB_LEASE_ASK || o->out.waiting)) {
    mt_wait(&o->node);
    atomic_store_explicit(&o->served, 1, memory_order_release);
  }
  return NULL;
}

static void one_start(struct one_s *o, unsigned id, bool park_reg) {
  memset(o, 0, sizeof(*o));
  o->id = id;
  o->park_reg = park_reg;
  sem_init(&o->node.posted, 0, 0);
  o->node.slot = SENT_SLOT;
  pthread_create(&o->t, NULL, one_main, o);
}

/* An installer that answers one request and serves step by step, its
 * progress visible to the scenario. */
struct step_s {
  pthread_t t;
  unsigned id;
  uint64_t n;
  int park_handoff;
  _Atomic(int) steps;
  struct arts_db_lease_waiter_s *served[8];
  _Atomic(int) last;    /* the last step's result, + 1 */
  unsigned ask_waiting; /* a closing ask's request */
  arts_guid_t ask_edt;
};

static void *step_main(void *p) {
  struct step_s *s = (struct step_s *)p;
  arts_thread_info.thread_id = s->id;
  t_installer = true;
  t_park_handoff = s->park_handoff;
  struct req_s r;
  if (!q_take(&r, -1)) {
    FAIL("no request for a stepping installer");
  }
  uint64_t n = s->n ? min64(s->n, r.want) : r.want;
  uint64_t slots[8];
  uint64_t first =
      atomic_fetch_add_explicit(&g_mt.pool_next, n, memory_order_relaxed);
  for (uint64_t i = 0; i < n; i++) {
    slots[i] = first + i;
  }
  atomic_fetch_add_explicit(&g_mt.answers, 1, memory_order_relaxed);
  arts_db_lease_install(g_mt.L, slots, n);
  for (int i = 0;; i++) {
    struct arts_db_lease_out_s o;
    act_t a = arts_db_lease_serve_next(g_mt.L, &o);
    atomic_store_explicit(&s->last, (int)a + 1, memory_order_release);
    if (a == ARTS_DB_LEASE_SERVE) {
      s->served[i] = o.node;
      atomic_store_explicit(&s->steps, i + 1, memory_order_release);
      sem_post(&o.node->posted);
      continue;
    }
    if (a == ARTS_DB_LEASE_ASK) {
      s->ask_waiting = o.waiting;
      s->ask_edt = o.waiting_edt;
      tok_take("an installer's closing step");
      atomic_fetch_add_explicit(&g_mt.requests, 1, memory_order_relaxed);
      q_send((struct req_s){o.want, o.waiting, o.waiting_edt, -1});
    }
    atomic_store_explicit(&s->steps, i + 1, memory_order_release);
    break;
  }
  q_done();
  return NULL;
}

struct maker_s {
  pthread_t t;
  unsigned home;
  struct arts_db_lease_s *got;
};

static void *maker_main(void *p) {
  struct maker_s *m = (struct maker_s *)p;
  arts_thread_info.thread_id = m->home + 1;
  t_gate_made = true;
  m->got = arts_db_lease_of(m->home, TCLS);
  return NULL;
}

/* Two takes of the lease of (home 0, the class) racing its install, both
 * held before the install's compare-and-swap until both are there; with the
 * class's array of lease pointers absent (array) they race that install
 * first.  One copy of each is installed, the loser's freed, and both callers
 * get the installed lease. */
static void race_makers(bool array) {
  names_up(4, 1, 4096, 2);
  if (!array) {
    (void)arts_db_lease_of(2, TCLS);
  }
  long live = atomic_load_explicit(&g_live, memory_order_relaxed);
  atomic_store_explicit(&g_made_hits[0], 0, memory_order_relaxed);
  atomic_store_explicit(&g_made_hits[1], 0, memory_order_relaxed);
  g_made_hook = mt_made_hook;
  struct maker_s m[2] = {{.home = 0}, {.home = 0}};
  interleave(1);
  for (int i = 0; i < 2; i++) {
    pthread_create(&m[i].t, NULL, maker_main, &m[i]);
  }
  for (int i = 0; i < 2; i++) {
    pthread_join(m[i].t, NULL);
  }
  g_made_hook = NULL;
  int arrays = atomic_load_explicit(&g_made_hits[0], memory_order_relaxed);
  int leases = atomic_load_explicit(&g_made_hits[1], memory_order_relaxed);
  if (arrays != (array ? 2 : 0) || leases != 2) {
    FAIL("the makers reached the array's install %d times and a lease's %d",
         arrays, leases);
  }
  if (m[0].got != m[1].got || m[0].got == NULL) {
    FAIL("the two racing callers were given two different leases");
  }
  lease_ptr_t *root =
      atomic_load_explicit(&lease_root[TCLS], memory_order_acquire);
  if (root == NULL ||
      atomic_load_explicit(&root[0], memory_order_acquire) != m[0].got) {
    FAIL("the racing callers were given a lease the table does not hold");
  }
  if (arts_db_lease_of(0, TCLS) != m[0].got) {
    FAIL("a look-up after the race found another lease");
  }
  long now = atomic_load_explicit(&g_live, memory_order_relaxed);
  long due = array ? 2 : 1;
  if (now - live != due) {
    FAIL("two racing makers left %ld allocations live, not %ld (%s)",
         now - live, due,
         array ? "one array of lease pointers and one lease" : "one lease");
  }
  names_down();
}

static int shape_threads(void) {
  scene("threads: the lease table's installs raced");
  race_makers(true);
  scene("threads: a lease's install raced");
  race_makers(false);

  scene("threads: a reservation older than the batch whose cell it claims");
  {
    /* A share of 4, threshold 2, on this thread: two takes, then a third
     * that asks.  A take on a thread reserves the last name held and is held
     * before its claim while an installer thread installs the batch and a
     * take on another thread spends the share's last offset; released, the
     * held take's claim takes one of the batch's names through the cell the
     * installer stored. */
    mt_open(2, 4 * 128 + 3, 4, 4);
    struct arts_db_lease_waiter_s own;
    struct arts_db_lease_out_s own_out;
    own.edt = (arts_guid_t)1;
    for (int i = 0; i < 2; i++) {
      if (arts_db_lease_take(g_mt.L, &own, &own_out) != ARTS_DB_LEASE_NAME) {
        FAIL("the share's first takes");
      }
    }
    if (arts_db_lease_take(g_mt.L, &own, &own_out) != ARTS_DB_LEASE_ASK ||
        own_out.waiting) {
      FAIL("the third take of a share of 4 did not ask");
    }
    tok_take("a take");
    atomic_fetch_add_explicit(&g_mt.requests, 1, memory_order_relaxed);
    q_send(
        (struct req_s){own_out.want, own_out.waiting, own_out.waiting_edt, -1});
    struct one_s held, later;
    memset(&held, 0, sizeof(held));
    held.park_reserved = true;
    sem_init(&held.node.posted, 0, 0);
    held.id = 1;
    held.node.edt = (arts_guid_t)0x9001;
    interleave(1);
    pthread_create(&held.t, NULL, one_main, &held);
    wait_flag(&g_parked, 1, "a take held before its claim");
    atomic_store_explicit(&g_parked, 0, memory_order_relaxed);
    uint64_t first =
        atomic_load_explicit(&g_mt.pool_next, memory_order_relaxed);
    struct step_s s;
    memset(&s, 0, sizeof(s));
    s.id = 5;
    pthread_create(&s.t, NULL, step_main, &s);
    pthread_join(s.t, NULL);
    if (atomic_load_explicit(&s.last, memory_order_relaxed) !=
        (int)ARTS_DB_LEASE_DONE + 1) {
      FAIL("the answer's closing step did not free the request slot");
    }
    one_start(&later, 2, false);
    pthread_join(later.t, NULL);
    if (atomic_load_explicit(&later.act, memory_order_relaxed) !=
            (int)ARTS_DB_LEASE_NAME + 1 ||
        later.out.source != 0 ||
        arts_db_name_slot(later.out.name) != g_mt.base + 3) {
      FAIL("the later take did not take the share's last offset");
    }
    atomic_store_explicit(&g_release, 1, memory_order_release);
    pthread_join(held.t, NULL);
    uint64_t slot = arts_db_name_slot(held.out.name);
    if (atomic_load_explicit(&held.act, memory_order_relaxed) !=
            (int)ARTS_DB_LEASE_NAME + 1 ||
        held.out.source != 1 || slot < first || slot >= first + 3) {
      FAIL("the older reservation claimed slot %lu from source %u, not one "
           "of the batch's [%lu, %lu)",
           LU(slot), held.out.source, LU(first), LU(first + 3));
    }
    mt_check_word("after the older reservation's claim");
    uint64_t w = atomic_load_explicit(&g_mt.L->ctl, memory_order_relaxed);
    if (lease_held(w) != 2 || (w & LEASE_ASKING) != 0) {
      FAIL("%lu names held after the claims; the batch's two others",
           LU(lease_held(w)));
    }
    sem_destroy(&held.node.posted);
    sem_destroy(&later.node.posted);
    free(g_mt.installed);
    names_down();
  }

  scene("threads: an answer counts a waiting take held before its push");
  {
    /* A share of 2: this thread takes one name, a take on a thread takes the
     * other and asks; one take waits, pushed; another registers and is held
     * before its push.  The answer's two names count both waiters. */
    mt_open(2, 2 * 128 + 50, 4, 4);
    struct arts_db_lease_waiter_s first;
    struct arts_db_lease_out_s first_out;
    first.edt = (arts_guid_t)1;
    if (arts_db_lease_take(g_mt.L, &first, &first_out) != ARTS_DB_LEASE_NAME) {
      FAIL("the first take of a share of 2 did not take a name");
    }
    struct one_s b, c, a;
    interleave(1);
    one_start(&b, 1, false);
    wait_flag(&b.act, (int)ARTS_DB_LEASE_ASK + 1, "the second take's ask");
    one_start(&c, 2, false);
    wait_flag(&c.act, (int)ARTS_DB_LEASE_WAIT + 1, "a waiting take's push");
    one_start(&a, 3, true);
    wait_flag(&g_parked, 1, "a waiting take at its registration");
    atomic_store_explicit(&g_parked, 0, memory_order_relaxed);
    struct step_s s, s2;
    memset(&s, 0, sizeof(s));
    memset(&s2, 0, sizeof(s2));
    s.id = 5;
    s.n = 2;
    pthread_create(&s.t, NULL, step_main, &s);
    wait_flag(&s.steps, 1, "the first hand-off");
    if (s.served[0] != &c.node) {
      FAIL("the first hand-off did not serve the take pushed first");
    }
    /* The second hand-off counted the held take: its pop waits for that
     * take's push and for nothing else. */
    nap_us(50000);
    if (atomic_load_explicit(&s.steps, memory_order_acquire) != 1) {
      FAIL("the installer made its second hand-off before the take it "
           "counted was pushed");
    }
    atomic_store_explicit(&g_release, 1, memory_order_release);
    wait_flag(&s.steps, 3, "the hand-off after the push");
    if (s.served[1] != &a.node) {
      FAIL("the second hand-off did not serve the take that was held");
    }
    if (atomic_load_explicit(&s.last, memory_order_acquire) !=
        (int)ARTS_DB_LEASE_ASK + 1) {
      FAIL("the closing step with nothing held did not ask");
    }
    pthread_join(s.t, NULL);
    s2.id = 6;
    pthread_create(&s2.t, NULL, step_main, &s2);
    pthread_join(s2.t, NULL);
    if (atomic_load_explicit(&s2.last, memory_order_relaxed) !=
        (int)ARTS_DB_LEASE_DONE + 1) {
      FAIL("the closing step with the share's worth held did not free the "
           "request slot");
    }
    pthread_join(b.t, NULL);
    pthread_join(c.t, NULL);
    pthread_join(a.t, NULL);
    if (atomic_load_explicit(&a.act, memory_order_relaxed) !=
            (int)ARTS_DB_LEASE_WAIT + 1 ||
        !atomic_load_explicit(&a.served, memory_order_relaxed) ||
        !atomic_load_explicit(&c.served, memory_order_relaxed) ||
        a.node.slot == c.node.slot) {
      FAIL("the two waiting takes were not served with two names");
    }
    mt_check_name(arts_db_name_make(0, TCLS, a.node.slot), 1, "a held take");
    mt_check_name(arts_db_name_make(0, TCLS, c.node.slot), 1, "a pushed take");
    mt_check_name(b.out.name, 0, "the asking take");
    sem_destroy(&a.node.posted);
    sem_destroy(&b.node.posted);
    sem_destroy(&c.node.posted);
    free(g_mt.installed);
    names_down();
  }

  scene("threads: two takes waiting on two threads, served in push order");
  {
    /* A share of 2: this thread takes one name and a take on a thread asks
     * for more with nothing left; two takes on two more threads register,
     * one pushed after the other; an installer thread answers with two
     * names and must serve them in the order they were pushed. */
    mt_open(2, 2 * 128 + 50, 4, 4);
    struct arts_db_lease_waiter_s first;
    struct arts_db_lease_out_s first_out;
    first.edt = (arts_guid_t)1;
    if (arts_db_lease_take(g_mt.L, &first, &first_out) != ARTS_DB_LEASE_NAME) {
      FAIL("the first take of a share of 2 did not take a name");
    }
    struct one_s b, c, e;
    interleave(1);
    one_start(&b, 1, false);
    wait_flag(&b.act, (int)ARTS_DB_LEASE_ASK + 1, "the second take's ask");
    one_start(&c, 2, false);
    wait_flag(&c.act, (int)ARTS_DB_LEASE_WAIT + 1, "the first waiting take");
    one_start(&e, 3, false);
    wait_flag(&e.act, (int)ARTS_DB_LEASE_WAIT + 1, "the second waiting take");
    struct step_s s, s2;
    memset(&s, 0, sizeof(s));
    memset(&s2, 0, sizeof(s2));
    s.id = 5;
    s.n = 2;
    pthread_create(&s.t, NULL, step_main, &s);
    pthread_join(s.t, NULL);
    if (s.served[0] != &c.node || s.served[1] != &e.node) {
      FAIL("the installer did not serve the two waiting takes in the order "
           "they were pushed");
    }
    s2.id = 6;
    pthread_create(&s2.t, NULL, step_main, &s2);
    pthread_join(s2.t, NULL);
    pthread_join(b.t, NULL);
    pthread_join(c.t, NULL);
    pthread_join(e.t, NULL);
    sem_destroy(&b.node.posted);
    sem_destroy(&c.node.posted);
    sem_destroy(&e.node.posted);
    free(g_mt.installed);
    names_down();
  }

  scene("threads: the hand-offs held while a take registers; the next "
        "answer on a second installer");
  {
    /* The first installer serves the one waiting take, whose pop leaves the
     * queue's stub at its front, and is held before its closing step; a take
     * on another thread registers and is pushed behind the stub, so the
     * closing step reads that take's EDT through the stub's link.  This
     * thread sees the push only by a relaxed load of that link, so the
     * push's release, read by the closing step's load, is the only edge from
     * the take's write of its EDT to the installer's read. */
    mt_open(2, 100, 4, 4);
    struct one_s b, c;
    interleave(1);
    one_start(&b, 1, false);
    wait_flag(&b.act, (int)ARTS_DB_LEASE_ASK + 1, "the first take's ask");
    struct step_s i1, i2;
    memset(&i1, 0, sizeof(i1));
    memset(&i2, 0, sizeof(i2));
    i1.id = 5;
    i1.n = 1;
    i1.park_handoff = 2;
    pthread_create(&i1.t, NULL, step_main, &i1);
    wait_flag(&g_parked, 1, "the installer after its first hand-off");
    atomic_store_explicit(&g_parked, 0, memory_order_relaxed);
    one_start(&c, 2, false);
    uint64_t t0 = now_ms();
    while (atomic_load_explicit(&g_mt.L->waiters.stub.next,
                                memory_order_relaxed) != &c.node.link) {
      if (now_ms() - t0 > (uint64_t)g_bound_s * 1000u) {
        FAIL("a take registering during the hand-offs was not pushed behind "
             "the queue's stub within %u s",
             g_bound_s);
      }
      nap_us(50);
    }
    pthread_mutex_lock(&g_qm);
    unsigned queued = g_qn;
    pthread_mutex_unlock(&g_qm);
    if (queued != 0) {
      FAIL("a request left while the installer held the request slot");
    }
    i2.id = 6;
    pthread_create(&i2.t, NULL, step_main, &i2);
    atomic_store_explicit(&g_release, 1, memory_order_release);
    pthread_join(i1.t, NULL);
    if (i1.served[0] != &b.node) {
      FAIL("the first installer did not serve the take pushed first");
    }
    if (atomic_load_explicit(&i1.last, memory_order_relaxed) !=
        (int)ARTS_DB_LEASE_ASK + 1) {
      FAIL("the closing step did not ask for the take that registered during "
           "the hand-offs");
    }
    pthread_join(i2.t, NULL);
    if (i2.served[0] != &c.node) {
      FAIL("the second installer did not serve the take that registered");
    }
    pthread_join(b.t, NULL);
    pthread_join(c.t, NULL);
    if (atomic_load_explicit(&c.act, memory_order_relaxed) !=
        (int)ARTS_DB_LEASE_WAIT + 1) {
      FAIL("a take registering during the hand-offs did not wait");
    }
    if (!i1.ask_waiting || i1.ask_edt != c.node.edt) {
      FAIL("the closing step's request names EDT 0x%lx, not the EDT 0x%lx of "
           "the take pushed behind the queue's stub",
           LU(i1.ask_edt), LU(c.node.edt));
    }
    sem_destroy(&b.node.posted);
    sem_destroy(&c.node.posted);
    free(g_mt.installed);
    names_down();
  }

  static const struct mt_cfg_s cfgs[] = {
      {"threads: no share, B = 4, 4 takers", "k0", 4094, 64ull * 4094 - 1, 4, 4,
       1500, 1, 0, 40, false, true},
      {"threads: a share of 1, B = 4, 4 takers", "k1", 1024, 65536 + 65535, 4,
       4, 1500, 1, 20, 40, false, true},
      {"threads: a share of 2, B = 4, 6 takers, two installers", "k2", 1024,
       2 * 65536 + 100, 4, 6, 1500, 2, 20, 40, false, true},
      {"threads: a share of 64, B = 16, 4 takers", "k64/16", 64,
       64 * 4096 + 1000, 16, 4, 2000, 1, 20, 40, false, true},
      {"threads: a share of 64, B = 1024, 8 takers, two installers", "k64/1024",
       64, 64 * 4096 + 1000, 1024, 8, 1500, 2, 20, 40, false, true},
      {"threads: a share of 2^20, B = 1024, 4 takers", "k2^20", 2, 128ull << 20,
       1024, 4, 3000, 1, 10, 30, true, false},
  };
  for (unsigned i = 0; i < sizeof(cfgs) / sizeof(cfgs[0]); i++) {
    mt_run(&cfgs[i]);
  }
  return 0;
}

/* ── main ────────────────────────────────────────────────────────────────── */

struct shape_s {
  const char *name;
  int (*fn)(void);
};

int main(int argc, char **argv) {
  static const struct shape_s shapes[] = {
      {"share", shape_share},   {"batch", shape_batch},
      {"arrive", shape_arrive}, {"decide", shape_decide},
      {"seams", shape_seams},   {"retry", shape_retry},
      {"walk", shape_walk},     {"threads", shape_threads},
  };
  const char *fz = getenv("ARTS_SCHED_FUZZ");
  if (fz != NULL && *fz != '\0') {
    char *end = NULL;
    long v = strtol(fz, &end, 10);
    if (*end != '\0' || v < 0 || v > 100) {
      FAIL("ARTS_SCHED_FUZZ=%s is not a percentage", fz);
    }
    g_fuzz_pct = (unsigned)v;
  }
#if defined(__SANITIZE_THREAD__)
  g_bound_s = 600;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
  g_bound_s = 600;
#endif
#endif
  g_seed = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 20);
  const unsigned n = (unsigned)(sizeof(shapes) / sizeof(shapes[0]));
  const char *want = argc > 1 ? argv[1] : NULL;
  unsigned ran = 0;
  for (unsigned i = 0; i < n; i++) {
    if (want != NULL && strcmp(want, shapes[i].name) != 0) {
      continue;
    }
    if (shapes[i].fn() != 0) {
      FAIL("shape %s", shapes[i].name);
    }
    ran++;
  }
  if (ran == 0) {
    FAIL("no shape named %s", want);
  }
  printf("PASS names_lease_units: %u shapes (fuzz %u%%%s%s)\n", ran, g_fuzz_pct,
         g_soaks[0] ? "; threaded soaks, takers x takes: " : "", g_soaks);
  return 0;
}
