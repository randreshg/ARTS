/* SPDX-License-Identifier: Apache-2.0
 *
 * db_names_issued — the allocator's name quarantine: the rank's count of names
 * issued and not handed back, the issued bitmap that ends the run on a double
 * issue or on a hand-back of a name not issued, the per-thread rings that
 * keep a handed-back name out of use for the thread's next R gives of its
 * class, and the teardown's conservation.
 *
 * Built only where ARTS_DEBUG_DB_NAME_QUARANTINE is on.  Like db_names_seq it
 * compiles guid.c and db_names.c with libc-backed shims that count the
 * allocations still live; every class is shrunk to at most 1,024 slots, the
 * class under test takes the slots, the magazine size and the ring size a
 * shape sets.  Shapes (the first argument; none runs every shape in turn):
 *
 *   ring_size  R = min(64, slots / (256 T)) for a table of (slots, T), for
 *              every real class at several T, and as node init fixes it
 *              (arts_db_names_shape, the geometry seam);
 *   count      arts_db_names_issued() and the census's issued bits follow
 *              takes and hand-backs exactly, a name's hand-back being its give
 *              (never its leaving the ring), the entry points by word
 *              included;
 *   ring       a model of the class (live names, the ring's FIFO, the free
 *              names) against a random walk on a runtime thread with a
 *              magazine of 0, 2, 7 and 64 names and a ring of 0, 1, 3 and 64:
 *              a take never returns a name that is live or in the ring, and
 *              with no magazine returns a returned name before a fresh one;
 *              the census counts the ring's names; a name left the ring after
 *              exactly R further gives, oldest first; without a ring (R = 0,
 *              a foreign thread) a name is reusable at once;
 *   double     a take of a name still issued and a give of a name not issued
 *              end the run with the diagnostic naming the name (forked
 *              children): the slot given raw and taken again, the same
 *              through the entry points, a give twice (the first sitting in
 *              the ring or not), of a slot never taken, at or past the
 *              class's slots, or in a segment never installed;
 *   teardown   conservation with names never handed back (a GPU kind's), the
 *              NAMES-INFO line only when a count remains, and the run-ending
 *              texts of a name left uncounted, a count that disagrees with
 *              the bitmaps, and a slot both issued and free;
 *   threads    each runtime thread's ring is its own and the teardown frees
 *              it; concurrent takers and givers on runtime and foreign
 *              threads leave the count, the issued bits and conservation
 *              exact.
 *
 * PURE test: no arts_rt, no ports.
 */

#ifndef ARTS_DEBUG_DB_NAME_QUARANTINE
#error "db_names_issued needs ARTS_DEBUG_DB_NAME_QUARANTINE"
#endif

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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

/* The class under test and the geometry. */
#define TCLS 100u
#define SLOT_CAP 1024u
static uint64_t g_slots = 200; /* the class under test */
static unsigned g_mag = 0;     /* its magazine size */
static unsigned g_ring = 0;    /* its ring size */

#define ARTS_DB_NAMES_CHUNK_SHIFT 3
#define ARTS_DB_NAMES_SEGMENT_SHIFT 1
#define ARTS_DB_NAMES_PAGE_SHIFT 2
#define ARTS_DB_NAMES_SLOTS_OF(cls, s)                                         \
  ((cls) == TCLS ? g_slots : ((s) < SLOT_CAP ? (s) : (uint64_t)SLOT_CAP))
#define ARTS_DB_NAMES_MAGAZINE_OF(cls, s, t)                                   \
  ((cls) == TCLS ? g_mag : arts_db_names_magazine_size((s), (t)))
#define ARTS_DB_NAMES_DEPOT_OF(cls, t) arts_db_names_depot_entries(t)
#define ARTS_DB_NAMES_RING_OF(cls, s, t)                                       \
  ((cls) == TCLS ? g_ring : arts_db_names_ring_size((s), (t)))
#define ARTS_DB_NAMES_POINT(site, cls, arg) ((void)(site), (void)(cls), (void)(arg))
#define ARTS_DB_NAMES_WINDOW(site, cls, arg) ((void)(site), (void)(cls), (void)(arg))
#define ARTS_DB_NAMES_WRITE(site, cls) ((void)(site), (void)(cls))

#include "../../libs/src/core/gas/guid.c"

#include "../../libs/src/core/gas/db_names.c"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL db_names_issued: " __VA_ARGS__);               \
    _exit(1);                                                                  \
  } while (0)

#define LU(x) ((unsigned long)(x))

static uint64_t g_rng = 0x2545f4914f6cdd1dull;
static uint64_t rnd(void) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return g_rng;
}

/* ── The unit's lifetime of the allocator ─────────────────────────────────── */

static unsigned g_threads = 1;

static void names_up(uint64_t slots, unsigned mag, unsigned ring,
                     bool runtime_thread) {
  g_slots = slots;
  g_mag = mag;
  g_ring = ring;
  arts_node_info.total_thread_count = g_threads;
  arts_thread_info.thread_id = 0;
  arts_thread_info.group_pos = 0;
  arts_db_names_node_init();
  if (runtime_thread) {
    arts_db_names_thread_init();
  }
}

static void names_down(void) {
  arts_db_names_teardown();
  if (atomic_load_explicit(&g_live, memory_order_relaxed) != 0) {
    FAIL("%ld allocations of the allocator live after its teardown\n",
         atomic_load_explicit(&g_live, memory_order_relaxed));
  }
}

/* ── Forked children (run-ending diagnostics) ─────────────────────────────── */

typedef void (*child_fn)(void);

/* Runs fn in a child that builds its own state (the parent holds no
 * allocation of the allocator when it forks) and returns the child's status;
 * its output goes to out. */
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
    alarm(120);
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
  char out[4096];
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

/* ── ring_size ────────────────────────────────────────────────────────────── */

/* R written as a search, not as the header's quotient: the largest r in
 * [0, 64] for which r rings of T threads fit in the 1/256 of the class. */
static uint32_t ring_by_search(uint64_t slots, unsigned t) {
  uint64_t threads = t ? t : 1u;
  uint32_t r = 64;
  while (r > 0 && (uint64_t)r * 256u * threads > slots) {
    r--;
  }
  return r;
}

static void expect_shape_ring(unsigned cls, uint32_t want, const char *where) {
  struct arts_db_names_shape_s sh;
  arts_db_names_shape(cls, &sh);
  if (sh.ring != want) {
    FAIL("%s: class %u has ring %u, expected %u\n", where, cls, sh.ring, want);
  }
}

#ifndef NDEBUG
static void child_ring_65(void) { names_up(200, 0, 65, true); }
#endif

static int shape_ring_size(void) {
  /* The table's boundary rows. */
  static const struct {
    uint64_t slots;
    unsigned t;
    uint32_t r;
  } rows[] = {
      {0, 1, 0},
      {255, 1, 0},
      {256, 1, 1},
      {511, 1, 1},
      {512, 1, 2},
      {256 * 64 - 1, 1, 63},
      {256 * 64, 1, 64},
      {256 * 64 + 255, 1, 64},
      {1ull << 42, 1, 64},
      {5119, 20, 0},
      {5120, 20, 1},
      {5120 * 64 - 1, 20, 63},
      {5120 * 64, 20, 64},
      {255, 0, 0}, /* T = 0 reads as 1 */
      {256, 0, 1},
  };
  for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    uint32_t got = arts_db_names_ring_size(rows[i].slots, rows[i].t);
    if (got != rows[i].r || ring_by_search(rows[i].slots, rows[i].t) != got) {
      FAIL("ring_size(%lu, %u) = %u (search %u), expected %u\n",
           LU(rows[i].slots), rows[i].t, got,
           ring_by_search(rows[i].slots, rows[i].t), rows[i].r);
    }
  }
  /* Every real class at several thread counts; the first class that has no
   * ring at T = 20 has a stride of at least 819.2 MiB. */
  static const unsigned ts[] = {1, 2, 7, 8, 20, 256, 1024};
  for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c++) {
    uint64_t s = arts_db_class_slots(c);
    for (unsigned i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) {
      if (arts_db_names_ring_size(s, ts[i]) != ring_by_search(s, ts[i])) {
        FAIL("class %u at T=%u: ring %u, expected %u\n", c, ts[i],
             arts_db_names_ring_size(s, ts[i]), ring_by_search(s, ts[i]));
      }
    }
    uint32_t r20 = arts_db_names_ring_size(s, 20);
    uint64_t stride = ARTS_DB_STRIDE_OF_HINT(c);
    if ((r20 == 0) != (stride > (uint64_t)((1ull << 42) / 5120))) {
      FAIL("class %u (stride %lu): ring %u at T=20\n", c, LU(stride), r20);
    }
  }
  /* As node init fixes it: the class under test by the seam, every other
   * class by the formula over its shrunk slots, for several T. */
  static const unsigned rings[] = {0, 1, 3, 64};
  for (unsigned t = 1; t <= 20; t += (t == 1 ? 6u : 12u)) {
    for (unsigned v = 0; v < 4; v++) {
      g_threads = t;
      names_up(200, 0, rings[v], true);
      for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c++) {
        uint64_t s = arts_db_class_slots(c);
        s = s < SLOT_CAP ? s : SLOT_CAP;
        expect_shape_ring(c, c == TCLS ? rings[v] : ring_by_search(s, t),
                          "node init");
      }
      names_down();
    }
  }
  g_threads = 1;
#ifndef NDEBUG
  /* A ring of more than 64 names is refused by node init. */
  {
    char out[4096];
    int rc = run_child(child_ring_65, out, sizeof(out));
    if (rc == 0 || rc == 1) {
      FAIL("a ring of 65 names: status %d, expected an assertion\n", rc);
    }
  }
#endif
  return 0;
}

/* ── The shares by rule ───────────────────────────────────────────────────
 *
 * Of a class's slots on this rank h, every other rank r holds the share
 * [r k, (r + 1) k), k = floor(slots / (64 R)); the frontier counts the rest,
 * slots' = slots - (R - 1) k, by a fresh index f that names slot h k + f while
 * f < k and (R - 1) k + f after. */
#define SHARE_F 64u
static uint64_t share_of(uint64_t slots) {
  return slots / ((uint64_t)SHARE_F * arts_global_rank_count);
}
static uint64_t home_slots(uint64_t slots) {
  return slots - (uint64_t)(arts_global_rank_count - 1u) * share_of(slots);
}
static uint64_t fresh_slot(uint64_t slots, uint64_t f) {
  uint64_t k = share_of(slots);
  return f < k ? (uint64_t)arts_global_rank_id * k + f
               : (uint64_t)(arts_global_rank_count - 1u) * k + f;
}

/* ── A model of the class under test ──────────────────────────────────────── */

struct model_s {
  uint8_t *live;   /* per slot: issued */
  uint8_t *inring; /* per slot: in the runtime thread's ring */
  uint8_t *freed;  /* per slot: returned to the allocator (bitmap) */
  uint64_t *list;  /* the live slots, unordered */
  uint64_t count;  /* live */
  uint64_t ring[64];
  unsigned rhead, rn, rcap;
  uint64_t next; /* the frontier */
  uint64_t nfree;
  uint64_t slots;
  unsigned cls;
  unsigned mag;
  bool exact; /* M = 0: the allocator's order is predictable */
  bool ringed;
};

static void model_init(struct model_s *m, uint64_t slots, unsigned mag,
                       unsigned ring, bool runtime_thread) {
  memset(m, 0, sizeof(*m));
  m->live = (uint8_t *)calloc(slots + 1, 1);
  m->inring = (uint8_t *)calloc(slots + 1, 1);
  m->freed = (uint8_t *)calloc(slots + 1, 1);
  m->list = (uint64_t *)calloc(slots + 1, sizeof(uint64_t));
  m->slots = slots;
  m->cls = TCLS;
  m->mag = mag;
  m->exact = mag == 0;
  m->ringed = runtime_thread && ring != 0;
  m->rcap = ring;
}

static void model_free(struct model_s *m) {
  free(m->live);
  free(m->inring);
  free(m->freed);
  free(m->list);
}

static uint64_t m_take(struct model_s *m) {
  uint64_t s = arts_db_names_take(m->cls);
  if (s >= m->slots) {
    FAIL("a take returned slot %lu of %lu\n", LU(s), LU(m->slots));
  }
  if (m->live[s]) {
    FAIL("slot %lu is live and was returned by a take\n", LU(s));
  }
  if (m->inring[s]) {
    FAIL("slot %lu sits in the ring and was returned by a take\n", LU(s));
  }
  if (m->exact) {
    if (m->nfree > 0) {
      if (!m->freed[s]) {
        FAIL("slot %lu is fresh but %lu returned names are free\n", LU(s),
             LU(m->nfree));
      }
      m->freed[s] = 0;
      m->nfree--;
    } else {
      if (s != fresh_slot(m->slots, m->next)) {
        FAIL(
            "slot %lu returned, the frontier is at fresh index %lu, slot %lu\n",
            LU(s), LU(m->next), LU(fresh_slot(m->slots, m->next)));
      }
      m->next++;
    }
  }
  m->live[s] = 1;
  m->list[m->count++] = s;
  return s;
}

static void m_to_allocator(struct model_s *m, uint64_t s) {
  if (m->exact) {
    m->freed[s] = 1;
    m->nfree++;
  }
}

/* The give of slot s, which the model knows live, through give_slot. */
static void m_give_at(struct model_s *m, uint64_t i) {
  uint64_t s = m->list[i];
  m->list[i] = m->list[--m->count];
  m->live[s] = 0;
  arts_db_names_give_slot(m->cls, s);
  if (!m->ringed) {
    m_to_allocator(m, s);
    return;
  }
  if (m->rn == m->rcap) {
    uint64_t oldest = m->ring[m->rhead];
    m->inring[oldest] = 0;
    m->ring[m->rhead] = s;
    m->rhead = (m->rhead + 1u) % m->rcap;
    m_to_allocator(m, oldest);
  } else {
    m->ring[(m->rhead + m->rn) % m->rcap] = s;
    m->rn++;
  }
  m->inring[s] = 1;
}

static void m_give_random(struct model_s *m) { m_give_at(m, rnd() % m->count); }

static void m_give(struct model_s *m, uint64_t s) {
  for (uint64_t i = 0; i < m->count; i++) {
    if (m->list[i] == s) {
      m_give_at(m, i);
      return;
    }
  }
  FAIL("the model holds no slot %lu\n", LU(s));
}

/* The census against the model at a quiescent point, the count and the
 * conservation identity with the rings. */
static struct arts_db_names_census_s check_model(struct model_s *m,
                                                 const char *where) {
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(m->cls, &c, why, sizeof(why))) {
    FAIL("%s: census: %s\n", where, why);
  }
  if (c.issued != m->count || arts_db_names_issued() != m->count) {
    FAIL("%s: issued bits %lu, count %lu, the model holds %lu\n", where,
         LU(c.issued), LU(arts_db_names_issued()), LU(m->count));
  }
  if (c.rings != (m->ringed ? m->rn : 0u)) {
    FAIL("%s: the ring holds %lu names, the model %u\n", where, LU(c.rings),
         m->ringed ? m->rn : 0u);
  }
  /* No remote create arrives here: every other rank's share is leased. */
  uint64_t home = home_slots(m->slots);
  if (c.leased != m->slots - home) {
    FAIL("%s: leased %lu, not the other ranks' shares %lu\n", where,
         LU(c.leased), LU(m->slots - home));
  }
  if (c.issued + c.leased + c.magazines + c.rings + c.entries + c.bits +
          c.fresh !=
      m->slots) {
    FAIL("%s: issued %lu + leased %lu + magazines %lu + rings %lu + entries "
         "%lu + bits %lu + fresh %lu != %lu slots\n",
         where, LU(c.issued), LU(c.leased), LU(c.magazines), LU(c.rings),
         LU(c.entries), LU(c.bits), LU(c.fresh), LU(m->slots));
  }
  if (m->exact && (c.bits != m->nfree || c.magazines != 0 || c.entries != 0 ||
                   c.fresh != home - (m->next < home ? m->next : home))) {
    FAIL("%s: bits %lu, magazines %lu, entries %lu, fresh %lu; the model has "
         "%lu free, frontier %lu\n",
         where, LU(c.bits), LU(c.magazines), LU(c.entries), LU(c.fresh),
         LU(m->nfree), LU(m->next));
  }
  return c;
}

/* ── count ────────────────────────────────────────────────────────────────── */

static int count_variant(unsigned mag, unsigned ring, bool runtime_thread) {
  const uint64_t slots = 120;
  char where[64];
  (void)snprintf(where, sizeof(where), "count M=%u R=%u %s", mag, ring,
                 runtime_thread ? "runtime" : "foreign");
  names_up(slots, mag, ring, runtime_thread);
  if (arts_db_names_issued() != 0) {
    FAIL("%s: a fresh node issued %lu names\n", where,
         LU(arts_db_names_issued()));
  }
  uint64_t taken[40];
  for (unsigned i = 0; i < 40; i++) {
    taken[i] = arts_db_names_take(TCLS);
    if (arts_db_names_issued() != i + 1u) {
      FAIL("%s: after %u takes the count is %lu\n", where, i + 1u,
           LU(arts_db_names_issued()));
    }
  }
  /* A hand-back is the give itself: the count drops at the give whether the
   * name enters the ring, evicts an older one or goes on at once, and does
   * not move when a name leaves the ring. */
  for (unsigned i = 0; i < 40; i++) {
    arts_db_names_give_slot(TCLS, taken[i]);
    if (arts_db_names_issued() != 39u - i) {
      FAIL("%s: after %u gives the count is %lu, expected %u\n", where, i + 1u,
           LU(arts_db_names_issued()), 39u - i);
    }
  }
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(TCLS, &c, why, sizeof(why)) || c.issued != 0) {
    FAIL("%s: census after every give: %s (issued %lu)\n", where, why,
         LU(c.issued));
  }
  /* The same through the entry points by word, with a name the count holds. */
  uint64_t len = ARTS_DB_BOUND_OF_HINT(TCLS);
  arts_guid_t w[10];
  for (unsigned i = 0; i < 10; i++) {
    w[i] = arts_db_name_issue(len);
    if (arts_db_names_issued() != i + 1u) {
      FAIL("%s: issue %u leaves the count at %lu\n", where, i,
           LU(arts_db_names_issued()));
    }
  }
  for (unsigned i = 0; i < 10; i++) {
    arts_db_name_give(w[i]);
  }
  if (arts_db_names_issued() != 0) {
    FAIL("%s: every name given by its word leaves the count at %lu\n", where,
         LU(arts_db_names_issued()));
  }
  /* Names never handed back (a GPU kind's) stay counted. */
  for (unsigned i = 0; i < 7; i++) {
    (void)arts_db_name_issue(len);
  }
  if (arts_db_names_issued() != 7) {
    FAIL("%s: seven names never handed back count %lu\n", where,
         LU(arts_db_names_issued()));
  }
  if (!arts_db_names_census(TCLS, &c, why, sizeof(why)) || c.issued != 7) {
    FAIL("%s: census with seven issued: %s (issued %lu)\n", where, why,
         LU(c.issued));
  }
  names_down();
  if (arts_db_names_issued() != 0) {
    FAIL("%s: the teardown left the count at %lu\n", where,
         LU(arts_db_names_issued()));
  }
  return 0;
}

static int shape_count(void) {
  const unsigned mags[] = {0, 2, 7, 64};
  const unsigned rings[] = {0, 1, 3, 64};
  for (unsigned m = 0; m < 4; m++) {
    for (unsigned r = 0; r < 4; r++) {
      (void)count_variant(mags[m], rings[r], true);
    }
  }
  (void)count_variant(0, 5, false);
  (void)count_variant(64, 5, false);
  return 0;
}

/* ── ring ─────────────────────────────────────────────────────────────────── */

static void ring_walk(struct model_s *m, unsigned phases, const char *where) {
  const uint64_t live_max = m->slots > 80 ? m->slots - 70 : m->slots / 2;
  uint64_t ops = 0;
  for (unsigned ph = 0; ph < phases; ph++) {
    uint64_t target = ph % 3 == 0 ? live_max : ph % 3 == 1 ? 0 : rnd() % (live_max + 1);
    while (m->count < target) {
      (void)m_take(m);
      if ((++ops & 7) == 0) {
        (void)check_model(m, where);
      }
    }
    while (m->count > target) {
      m_give_random(m);
      if ((++ops & 7) == 0) {
        (void)check_model(m, where);
      }
    }
    (void)check_model(m, where);
    for (unsigned i = 0; i < 40 && m->count > 0 && m->count < live_max; i++) {
      if (rnd() & 1) {
        m_give_random(m);
      } else {
        (void)m_take(m);
      }
      (void)check_model(m, where);
    }
  }
}

/* A name given to the ring leaves it after exactly R further gives, oldest
 * first, and is the only free name then: with M = 0 the next take returns it
 * and no ring name before it. */
static void ring_fifo(unsigned ring) {
  const uint64_t slots = 200;
  struct model_s m;
  char where[64];
  (void)snprintf(where, sizeof(where), "ring_fifo R=%u", ring);
  names_up(slots, 0, ring, true);
  model_init(&m, slots, 0, ring, true);
  const unsigned extra = 6;
  uint64_t first[80];
  for (unsigned i = 0; i < ring + extra; i++) {
    first[i] = m_take(&m);
  }
  for (unsigned i = 0; i < ring + extra; i++) {
    m_give(&m, first[i]);
  }
  struct arts_db_names_census_s c = check_model(&m, where);
  if (c.rings != ring || c.bits != extra || c.issued != 0) {
    FAIL("%s: after %u gives the ring holds %lu (R), the bitmap %lu (%u), "
         "issued %lu\n",
         where, ring + extra, LU(c.rings), LU(c.bits), extra, LU(c.issued));
  }
  /* The names the ring evicted are the oldest ones, and come back first. */
  uint8_t seen[80] = {0};
  for (unsigned i = 0; i < extra; i++) {
    uint64_t s = m_take(&m);
    if (s >= extra || seen[s]) {
      FAIL("%s: take %u returned slot %lu, expected one of the first %u\n",
           where, i, LU(s), extra);
    }
    seen[s] = 1;
  }
  /* Then only fresh names while the ring holds the rest. */
  uint64_t fresh = m_take(&m);
  if (fresh != ring + extra) {
    FAIL("%s: after the evicted names the take returned %lu, expected the "
         "frontier %u\n",
         where, LU(fresh), ring + extra);
  }
  /* One give pushes the oldest ring name out; it alone is free. */
  uint64_t out_order[80];
  for (unsigned i = 0; i < ring; i++) {
    out_order[i] = first[extra + i];
  }
  uint64_t cur = fresh;
  for (unsigned i = 0; i < ring; i++) {
    m_give(&m, cur);
    uint64_t s = m_take(&m);
    if (s != out_order[i]) {
      FAIL("%s: give %u of the ring's life: the take returned %lu, the oldest "
           "name was %lu\n",
           where, i, LU(s), LU(out_order[i]));
    }
    cur = s;
    (void)check_model(&m, where);
  }
  while (m.count > 0) {
    m_give_random(&m);
  }
  (void)check_model(&m, where);
  model_free(&m);
  names_down();
}

/* Without a ring a name is reusable at once. */
static void ring_none(unsigned mag, bool runtime_thread, unsigned ring) {
  names_up(200, mag, ring, runtime_thread);
  uint64_t a = arts_db_names_take(TCLS);
  arts_db_names_give_slot(TCLS, a);
  uint64_t b = arts_db_names_take(TCLS);
  if (a != b) {
    FAIL("no ring (M=%u R=%u %s): the name %lu given was not the next take "
         "(%lu)\n",
         mag, ring, runtime_thread ? "runtime" : "foreign", LU(a), LU(b));
  }
  names_down();
}

/* With a ring the same give and take return another name, the first one
 * standing in the ring. */
static void ring_hides(unsigned mag, unsigned ring) {
  names_up(200, mag, ring, true);
  uint64_t a = arts_db_names_take(TCLS);
  arts_db_names_give_slot(TCLS, a);
  for (unsigned i = 0; i < 150; i++) {
    if (arts_db_names_take(TCLS) == a) {
      FAIL("ring R=%u M=%u: slot %lu came back at take %u, inside its ring\n",
           ring, mag, LU(a), i);
    }
  }
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(TCLS, &c, why, sizeof(why)) || c.rings != 1) {
    FAIL("ring R=%u M=%u: census %s, rings %lu\n", ring, mag, why, LU(c.rings));
  }
  names_down();
}

/* The default formula reaches the entry points: a real class of 1,024 slots
 * on one thread has R = 4. */
static void ring_default_formula(void) {
  g_threads = 1;
  names_up(200, 0, 0, true);
  unsigned cls = 0;
  for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c++) {
    if (c != TCLS && arts_db_class_slots(c) >= SLOT_CAP) {
      cls = c;
      break;
    }
  }
  struct arts_db_names_shape_s sh;
  arts_db_names_shape(cls, &sh);
  if (sh.ring != 4 || sh.slots != SLOT_CAP) {
    FAIL("class %u of %lu slots has ring %u, expected 4\n", cls, LU(sh.slots),
         sh.ring);
  }
  uint64_t len = ARTS_DB_BOUND_OF_HINT(cls);
  arts_guid_t w[12];
  for (unsigned i = 0; i < 12; i++) {
    w[i] = arts_db_name_issue(len);
  }
  for (unsigned i = 0; i < 12; i++) {
    arts_db_name_give(w[i]);
  }
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(cls, &c, why, sizeof(why)) || c.rings != 4 ||
      c.issued != 0) {
    FAIL("class %u: census %s, rings %lu issued %lu\n", cls, why, LU(c.rings),
         LU(c.issued));
  }
  names_down();
}

static int shape_ring(void) {
  const unsigned mags[] = {0, 2, 7, 64};
  const unsigned rings[] = {0, 1, 3, 64};
  for (unsigned m = 0; m < 4; m++) {
    for (unsigned r = 0; r < 4; r++) {
      char where[64];
      (void)snprintf(where, sizeof(where), "ring walk M=%u R=%u", mags[m],
                     rings[r]);
      struct model_s md;
      names_up(300, mags[m], rings[r], true);
      model_init(&md, 300, mags[m], rings[r], true);
      ring_walk(&md, 18, where);
      while (md.count > 0) {
        m_give_random(&md);
      }
      (void)check_model(&md, where);
      model_free(&md);
      names_down();
    }
  }
  /* A foreign thread has no ring whatever R is. */
  for (unsigned r = 0; r < 2; r++) {
    char where[64];
    (void)snprintf(where, sizeof(where), "ring walk foreign R=%u",
                   r ? 3u : 0u);
    struct model_s md;
    names_up(300, 0, r ? 3u : 0u, false);
    model_init(&md, 300, 0, r ? 3u : 0u, false);
    ring_walk(&md, 18, where);
    while (md.count > 0) {
      m_give_random(&md);
    }
    (void)check_model(&md, where);
    model_free(&md);
    names_down();
  }
  for (unsigned r = 1; r < 4; r++) {
    ring_fifo(rings[r]);
  }
  ring_fifo(2);
  ring_fifo(64 - 1);
  ring_none(0, true, 0);
  ring_none(0, false, 3);
  ring_none(64, true, 0);
  ring_none(64, false, 3);
  ring_hides(0, 1);
  ring_hides(0, 3);
  ring_hides(7, 3);
  ring_default_formula();
  return 0;
}

/* ── double ───────────────────────────────────────────────────────────────── */

static unsigned g_child_mag;
static unsigned g_child_ring;
static bool g_child_runtime;
static uint64_t g_child_slot; /* the slot a give-untaken child gives */

static void child_report(uint64_t slot) {
  (void)printf("SLOT %lu\n", LU(slot));
  (void)fflush(stdout);
}

/* A slot issued, given back to the allocator without the facility (the issued
 * bit stays set), and taken again until it returns. */
static void child_double_take(void) {
  names_up(200, g_child_mag, g_child_ring, g_child_runtime);
  uint64_t s = arts_db_names_take(TCLS);
  child_report(s);
  names_give(TCLS, s);
  for (unsigned i = 0; i < 400; i++) {
    (void)arts_db_names_take(TCLS);
  }
  _exit(0);
}

static void child_double_take_issue(void) {
  names_up(200, g_child_mag, g_child_ring, g_child_runtime);
  uint64_t len = ARTS_DB_BOUND_OF_HINT(TCLS);
  arts_guid_t w = arts_db_name_issue(len);
  child_report(arts_db_name_slot(w));
  names_give(TCLS, arts_db_name_slot(w));
  for (unsigned i = 0; i < 400; i++) {
    (void)arts_db_name_issue(len);
  }
  _exit(0);
}

/* The slot given back twice: the first hand-back may sit in the ring. */
static void child_double_give(void) {
  names_up(200, g_child_mag, g_child_ring, g_child_runtime);
  uint64_t s = arts_db_names_take(TCLS);
  child_report(s);
  arts_db_names_give_slot(TCLS, s);
  arts_db_names_give_slot(TCLS, s);
  _exit(0);
}

static void child_double_give_word(void) {
  names_up(200, g_child_mag, g_child_ring, g_child_runtime);
  arts_guid_t w = arts_db_name_issue(ARTS_DB_BOUND_OF_HINT(TCLS));
  child_report(arts_db_name_slot(w));
  arts_db_name_give(w);
  arts_db_name_give(w);
  _exit(0);
}

/* A slot that is not issued: one of an installed segment never taken, one at
 * and one past the class's slots, one in a segment no take installed. */
static void child_give_untaken(void) {
  names_up(200, 0, g_child_ring, g_child_runtime);
  (void)arts_db_names_take(TCLS);
  arts_db_names_give_slot(TCLS, g_child_slot);
  _exit(0);
}

/* The child prints the slot its take or issue returned; the diagnostic must
 * name exactly that slot's word.  A child that names no slot of its own is
 * given the slot it acts on. */
static void expect_named(child_fn fn, const char *what, const char *tail,
                         bool slot_given, uint64_t slot) {
  char out[4096];
  int rc = run_child(fn, out, sizeof(out));
  if (rc != 1) {
    FAIL("%s: the child ended with status %d, expected the run's end (1)\n"
         "output: %s\n",
         what, rc, out);
  }
  if (!slot_given) {
    const char *p = strstr(out, "SLOT ");
    if (p == NULL) {
      FAIL("%s: the child reported no slot\noutput: %s\n", what, out);
    }
    slot = strtoul(p + 5, NULL, 10);
  }
  char text[200];
  (void)snprintf(text, sizeof(text), "data block name %lu %s",
                 LU(arts_db_name_make(arts_global_rank_id, TCLS, slot)), tail);
  if (strstr(out, text) == NULL) {
    FAIL("%s: the diagnostic lacks \"%s\"\noutput: %s\n", what, text, out);
  }
}

static void expect_hand_back_end(child_fn fn, const char *what, bool given,
                                 uint64_t slot) {
  expect_named(fn, what, "was handed back while not issued", given, slot);
}

static void expect_double_take(child_fn fn, const char *what) {
  expect_named(fn, what, "was issued twice", false, 0);
}

static int shape_double(void) {
  const unsigned mags[] = {0, 2, 64};
  const unsigned rings[] = {0, 3};
  char what[96];
  for (unsigned m = 0; m < 3; m++) {
    for (unsigned r = 0; r < 2; r++) {
      for (unsigned rt = 0; rt < 2; rt++) {
        g_child_mag = rt ? mags[m] : 0;
        g_child_ring = rings[r];
        g_child_runtime = rt != 0;
        (void)snprintf(what, sizeof(what), "double take M=%u R=%u %s",
                       g_child_mag, g_child_ring, rt ? "runtime" : "foreign");
        expect_double_take(child_double_take, what);
        expect_double_take(child_double_take_issue, what);
        (void)snprintf(what, sizeof(what), "double give M=%u R=%u %s",
                       g_child_mag, g_child_ring, rt ? "runtime" : "foreign");
        expect_hand_back_end(child_double_give, what, false, 0);
        expect_hand_back_end(child_double_give_word, what, false, 0);
      }
    }
  }
  /* A slot never taken, in the segment slot 0 installed. */
  g_child_ring = 3;
  g_child_runtime = true;
  g_child_slot = 1;
  expect_hand_back_end(child_give_untaken, "give of a slot never taken", true, 1);
  g_child_ring = 0;
  g_child_runtime = false;
  expect_hand_back_end(child_give_untaken, "give of a slot never taken", true, 1);
  /* At and past the class's slots. */
  g_child_slot = 200;
  expect_hand_back_end(child_give_untaken, "give of slot == slots", true, 200);
  g_child_slot = 205;
  expect_hand_back_end(child_give_untaken, "give of slot > slots", true, 205);
  /* In a segment no take installed. */
  g_child_slot = 150;
  expect_hand_back_end(child_give_untaken,
                       "give of a slot in an uninstalled segment", true, 150);
  g_child_ring = 3;
  g_child_runtime = true;
  expect_hand_back_end(child_give_untaken,
                       "give of a slot in an uninstalled segment (ring)", true,
                       150);
  return 0;
}

/* ── teardown ─────────────────────────────────────────────────────────────── */

static unsigned g_info_left; /* names a child leaves issued */

/* Names issued by length and never handed back (a GPU kind's), some given. */
static void child_info(void) {
  names_up(300, g_child_mag, g_child_ring, g_child_runtime);
  uint64_t len = ARTS_DB_BOUND_OF_HINT(TCLS);
  arts_guid_t w[60];
  for (unsigned i = 0; i < 60; i++) {
    w[i] = arts_db_name_issue(len);
  }
  for (unsigned i = g_info_left; i < 60; i++) {
    arts_db_name_give(w[i]);
  }
  arts_db_names_teardown();
  _exit(0);
}

/* A name taken without the facility's mark: the issued bitmap lacks it. */
static void child_uncounted(void) {
  names_up(200, 0, 3, true);
  (void)names_take(TCLS);
  arts_db_names_teardown();
  _exit(0);
}

/* The rank's count raised without a mark. */
static void child_count_off(void) {
  names_up(200, 0, 3, true);
  atomic_fetch_add_explicit(&names_issued_count, 1u, memory_order_relaxed);
  arts_db_names_teardown();
  _exit(0);
}

/* A slot both issued and free. */
static void child_both(void) {
  names_up(200, 0, 0, true);
  uint64_t s = arts_db_names_take(TCLS);
  names_give(TCLS, s);
  arts_db_names_teardown();
  _exit(0);
}

static int teardown_conservation(unsigned mag, unsigned ring, bool runtime) {
  char where[64];
  (void)snprintf(where, sizeof(where), "teardown M=%u R=%u %s", mag, ring,
                 runtime ? "runtime" : "foreign");
  const uint64_t slots = 300;
  struct model_s m;
  names_up(slots, mag, ring, runtime);
  model_init(&m, slots, mag, ring, runtime);
  /* Other classes: names never handed back and some handed back. */
  uint64_t other = 0;
  for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c += 11) {
    if (c == TCLS) {
      continue;
    }
    uint64_t taken = arts_db_names_take(c);
    if (rnd() & 1) {
      arts_db_names_give_slot(c, taken);
    } else {
      other++;
    }
  }
  for (unsigned i = 0; i < 90; i++) {
    (void)m_take(&m);
  }
  for (unsigned i = 0; i < 50; i++) {
    m_give_random(&m);
  }
  /* The model counts the class under test alone. */
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(TCLS, &c, why, sizeof(why)) || c.issued != 40) {
    FAIL("%s: census %s, issued %lu\n", where, why, LU(c.issued));
  }
  if (arts_db_names_issued() != 40 + other) {
    FAIL("%s: the rank counts %lu, expected %lu\n", where,
         LU(arts_db_names_issued()), LU(40 + other));
  }
  model_free(&m);
  names_down(); /* conservation holds with every name never handed back */
  return 0;
}

static int shape_teardown(void) {
  const unsigned mags[] = {0, 64};
  const unsigned rings[] = {0, 3, 64};
  for (unsigned m = 0; m < 2; m++) {
    for (unsigned r = 0; r < 3; r++) {
      (void)teardown_conservation(mags[m], rings[r], true);
    }
  }
  (void)teardown_conservation(0, 3, false);

#if ARTS_LOG_LEVEL >= 3
  char out[4096];
  char text[128];
  g_child_mag = 0;
  g_child_ring = 3;
  g_child_runtime = true;
  g_info_left = 17;
  int rc = run_child(child_info, out, sizeof(out));
  (void)snprintf(text, sizeof(text),
                 "NAMES-INFO: 17 names issued and not handed back");
  if (rc != 0 || strstr(out, text) == NULL) {
    FAIL("a teardown with 17 names left: status %d, output: %s\n", rc, out);
  }
  g_child_mag = 64;
  g_info_left = 1;
  rc = run_child(child_info, out, sizeof(out));
  (void)snprintf(text, sizeof(text),
                 "NAMES-INFO: 1 names issued and not handed back");
  if (rc != 0 || strstr(out, text) == NULL) {
    FAIL("a teardown with one name left: status %d, output: %s\n", rc, out);
  }
  g_info_left = 0;
  rc = run_child(child_info, out, sizeof(out));
  if (rc != 0 || strstr(out, "NAMES-INFO") != NULL) {
    FAIL("a teardown with every name given printed an info line: status %d, "
         "output: %s\n",
         rc, out);
  }
#endif
  char text2[160];
  (void)snprintf(text2, sizeof(text2), "data block names: size class %u: issued ",
                 TCLS);
  expect_end(child_uncounted, "a name taken without its mark", text2);
  expect_end(child_count_off, "a count above the bitmaps",
             "data block names: 1 names counted issued, but the issued bitmaps "
             "hold 0");
  (void)snprintf(text2, sizeof(text2),
                 "data block names: size class %u: slot 0 is both issued and "
                 "free",
                 TCLS);
  expect_end(child_both, "a slot both issued and free", text2);
  return 0;
}

/* ── threads ──────────────────────────────────────────────────────────────── */

#define TH_WORKERS 4u

struct th_arg_s {
  unsigned id;
  unsigned ops;
  unsigned hold_max;
  uint64_t seed;
  uint64_t kept; /* names the worker never hands back */
  bool runtime;
};

static void *th_worker(void *p) {
  struct th_arg_s *a = (struct th_arg_s *)p;
  arts_thread_info.thread_id = a->id;
  arts_thread_info.group_pos = a->id;
  if (a->runtime) {
    arts_db_names_thread_init();
  }
  uint64_t held[64];
  unsigned n = 0;
  uint64_t x = a->seed;
  for (unsigned k = 0; k < a->ops; k++) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    bool take = n == 0 || (n < a->hold_max && (x & 1));
    if (take) {
      held[n++] = arts_db_names_take(TCLS);
    } else {
      unsigned i = (unsigned)((x >> 8) % n);
      uint64_t s = held[i];
      held[i] = held[--n];
      arts_db_names_give_slot(TCLS, s);
    }
  }
  /* Hand every name back but the last three: those stay counted. */
  while (n > 3) {
    arts_db_names_give_slot(TCLS, held[--n]);
  }
  a->kept = n;
  return NULL;
}

static void threads_run(unsigned mag, unsigned ring) {
  const uint64_t slots = 700;
  g_threads = TH_WORKERS + 1u;
  names_up(slots, mag, ring, false);
  {
    pthread_t th[TH_WORKERS + 1];
    struct th_arg_s a[TH_WORKERS + 1];
    for (unsigned i = 0; i < TH_WORKERS + 1u; i++) {
      a[i].id = i + 1u;
      a[i].ops = 4000;
      a[i].hold_max = 40;
      a[i].seed = 0x9e3779b97f4a7c15ull * (i + 1u);
      a[i].kept = 0;
      a[i].runtime = i < TH_WORKERS;
      if (pthread_create(&th[i], NULL, th_worker, &a[i]) != 0) {
        FAIL("no thread\n");
      }
    }
    for (unsigned i = 0; i < TH_WORKERS + 1u; i++) {
      pthread_join(th[i], NULL);
    }
    uint64_t kept = 0;
    for (unsigned i = 0; i < TH_WORKERS + 1u; i++) {
      kept += a[i].kept;
    }
    struct arts_db_names_census_s c;
    char why[256];
    if (!arts_db_names_census(TCLS, &c, why, sizeof(why))) {
      FAIL("threads M=%u R=%u: census: %s\n", mag, ring, why);
    }
    if (c.issued != kept || arts_db_names_issued() != kept) {
      FAIL("threads M=%u R=%u: issued bits %lu, count %lu, the workers kept "
           "%lu\n",
           mag, ring, LU(c.issued), LU(arts_db_names_issued()), LU(kept));
    }
    /* Every runtime thread gave at least R names of the class, so its ring
     * is full; a foreign thread has none. */
    if (c.rings != (uint64_t)ring * TH_WORKERS) {
      FAIL("threads M=%u R=%u: the rings hold %lu names, expected %u\n", mag,
           ring, LU(c.rings), ring * TH_WORKERS);
    }
  }
  names_down();
  g_threads = 1;
}

/* Each runtime thread's ring is its own: one thread's gives fill its ring and
 * touch no other's, and the teardown frees every ring. */
static void *th_ring_filler(void *p) {
  struct th_arg_s *a = (struct th_arg_s *)p;
  arts_thread_info.thread_id = a->id;
  arts_thread_info.group_pos = a->id;
  arts_db_names_thread_init();
  uint64_t held[16];
  for (unsigned i = 0; i < a->ops; i++) {
    held[i] = arts_db_names_take(TCLS);
  }
  for (unsigned i = 0; i < a->ops; i++) {
    arts_db_names_give_slot(TCLS, held[i]);
  }
  return NULL;
}

static void threads_own_rings(void) {
  const unsigned ring = 5;
  g_threads = TH_WORKERS;
  names_up(300, 0, ring, false);
  for (unsigned i = 0; i < TH_WORKERS; i++) {
    struct th_arg_s a = {i, (i + 1u) * 3u, 0, 0, 0, true};
    pthread_t th;
    pthread_create(&th, NULL, th_ring_filler, &a);
    pthread_join(th, NULL);
    struct arts_db_names_census_s c;
    char why[256];
    if (!arts_db_names_census(TCLS, &c, why, sizeof(why))) {
      FAIL("own rings: %s\n", why);
    }
    uint64_t want = 0;
    for (unsigned j = 0; j <= i; j++) {
      unsigned gives = (j + 1u) * 3u;
      want += gives < ring ? gives : ring;
    }
    if (c.rings != want || c.issued != 0 || arts_db_names_issued() != 0) {
      FAIL("own rings: after thread %u the rings hold %lu names, expected "
           "%lu; issued %lu, count %lu\n",
           i, LU(c.rings), LU(want), LU(c.issued),
           LU(arts_db_names_issued()));
    }
  }
  names_down();
  g_threads = 1;
}

static int shape_threads(void) {
  threads_own_rings();
  threads_run(0, 3);
  threads_run(6, 3);
  threads_run(2, 1);
  return 0;
}

/* ── main ─────────────────────────────────────────────────────────────────── */

struct shape_s {
  const char *name;
  int (*fn)(void);
};

int main(int argc, char **argv) {
  static const struct shape_s shapes[] = {
      {"ring_size", shape_ring_size}, {"count", shape_count},
      {"ring", shape_ring},           {"double", shape_double},
      {"teardown", shape_teardown},   {"threads", shape_threads},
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
  printf("PASS db_names_issued: %u shapes\n", ran);
  return 0;
}
