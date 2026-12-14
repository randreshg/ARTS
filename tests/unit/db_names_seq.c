/* SPDX-License-Identifier: Apache-2.0
 *
 * db_names_seq — the allocator of data-block names on one thread at a time:
 * the exactness of "full", the order a returned name is used in, the end of a
 * class and the teardown's census and frees.
 *
 * Every class is shrunk to at most 1,024 slots and the geometry to 8-bit
 * chunks, two chunks to a segment and four segment pointers to a page, so a
 * class of a few hundred slots has the allocator's four levels; the class
 * under test takes the slots and the magazine size a shape sets.  Shapes (the
 * first argument; none runs every shape in turn):
 *
 *   init          node init opens every class with all its names in the
 *                 frontier, and a class's geometry follows its slot count;
 *   exact         a random walk of takes and gives with a model of the issued
 *                 names, on a runtime thread whose magazine holds 0, 2, 7 and
 *                 64 names and on a foreign thread: every name is distinct and
 *                 in range, no take is refused while a name is free, the count
 *                 identity and conservation hold after every few operations,
 *                 and a take of a full class ends the run with the diagnostic
 *                 (a forked child that builds its own state);
 *   order         create-all and destroy-all of one class for 1,000 rounds:
 *                 the frontier stays within the high-water mark plus what the
 *                 magazines, the depot and (under the name quarantine) the
 *                 rings can hold, a returned name is used before a fresh
 *                 one;
 *   frontier_end  the last names of a class are issued and the take after
 *                 them is refused, in classes of 1, 3 and a few hundred
 *                 names, a last chunk part full included;
 *   teardown      the census after random operations, the identity (with the
 *                 rings, under the name quarantine) and the covering
 *                 invariant at the teardown, every allocation freed
 *                 (the teardown leaves no allocation of the allocator), a
 *                 node init after a teardown, and the run-ending texts of a
 *                 violation and of a give of a free name.
 *
 * No runtime: guid.c and db_names.c are #include'd with libc-backed shims
 * that count the allocations still live.
 */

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
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
static unsigned g_ring = 0; /* its ring size */
#define ARTS_DB_NAMES_RING_OF(cls, s, t)                                       \
  ((cls) == TCLS ? g_ring : arts_db_names_ring_size((s), (t)))
#endif

#define ARTS_DB_NAMES_CHUNK_SHIFT 3
#define ARTS_DB_NAMES_SEGMENT_SHIFT 1
#define ARTS_DB_NAMES_PAGE_SHIFT 2
#define ARTS_DB_NAMES_SLOTS_OF(cls, s)                                         \
  ((cls) == TCLS ? g_slots : ((s) < SLOT_CAP ? (s) : (uint64_t)SLOT_CAP))
#define ARTS_DB_NAMES_MAGAZINE_OF(cls, s, t)                                   \
  ((cls) == TCLS ? g_mag : arts_db_names_magazine_size((s), (t)))
#define ARTS_DB_NAMES_DEPOT_OF(cls, t) arts_db_names_depot_entries(t)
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
    (void)fprintf(stderr, "FAIL db_names_seq: " __VA_ARGS__);                  \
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

static void names_up(uint64_t slots, unsigned mag, bool runtime_thread) {
  g_slots = slots;
  g_mag = mag;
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
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  g_ring = 0;
#endif
  if (atomic_load_explicit(&g_live, memory_order_relaxed) != 0) {
    FAIL("%ld allocations of the allocator live after its teardown\n",
         atomic_load_explicit(&g_live, memory_order_relaxed));
  }
}

/* ── The shares by rule ───────────────────────────────────────────────────
 *
 * Of a class's slots on this rank h, every other rank r holds the share
 * [r k, (r + 1) k), k = floor(slots / (64 R)); the frontier counts the rest,
 * slots' = slots - (R - 1) k, by a fresh index f that names slot h k + f while
 * f < k and (R - 1) k + f after, so no take returns another rank's share. */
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
/* Slot s's fresh index, or UINT64_MAX for another rank's share. */
static uint64_t slot_fresh(uint64_t slots, uint64_t s) {
  uint64_t k = share_of(slots), own = (uint64_t)arts_global_rank_id * k;
  if (s >= (uint64_t)arts_global_rank_count * k) {
    return s - (uint64_t)(arts_global_rank_count - 1u) * k;
  }
  return s >= own && s < own + k ? s - own : UINT64_MAX;
}

/* ── A model of the class under test ─────────────────────────────────────── */

struct model_s {
  uint8_t *issued; /* per slot */
  uint64_t *list;  /* the issued slots, unordered */
  uint64_t count;
  uint64_t slots;
  uint64_t home; /* slots': the names this rank's allocator holds */
  unsigned cls;
};

static void model_init(struct model_s *m, unsigned cls, uint64_t slots) {
  m->issued = (uint8_t *)calloc(slots + 1, 1);
  m->list = (uint64_t *)calloc(slots + 1, sizeof(uint64_t));
  m->count = 0;
  m->slots = slots;
  m->home = home_slots(slots);
  m->cls = cls;
}

static void model_free(struct model_s *m) {
  free(m->issued);
  free(m->list);
}

static uint64_t m_take(struct model_s *m) {
  uint64_t s = arts_db_names_take(m->cls);
  if (s >= m->slots) {
    FAIL("class %u: a take returned slot %lu of %lu\n", m->cls, LU(s),
         LU(m->slots));
  }
  if (slot_fresh(m->slots, s) == UINT64_MAX) {
    FAIL("class %u: a take returned slot %lu, in another rank's share\n",
         m->cls, LU(s));
  }
  if (m->issued[s]) {
    FAIL("class %u: slot %lu issued twice\n", m->cls, LU(s));
  }
  m->issued[s] = 1;
  m->list[m->count++] = s;
  return s;
}

static uint64_t m_give_random(struct model_s *m) {
  uint64_t i = rnd() % m->count;
  uint64_t s = m->list[i];
  m->list[i] = m->list[--m->count];
  m->issued[s] = 0;
  arts_db_names_give_slot(m->cls, s);
  return s;
}

static void m_give(struct model_s *m, uint64_t s) {
  for (uint64_t i = 0; i < m->count; i++) {
    if (m->list[i] == s) {
      m->list[i] = m->list[--m->count];
      m->issued[s] = 0;
      arts_db_names_give_slot(m->cls, s);
      return;
    }
  }
  FAIL("the model holds no slot %lu\n", LU(s));
}

/* The count identity and conservation of the class at a quiescent point:
 * every name is issued, in a magazine, free (avail), or another rank's share,
 * handed out and not created (leased: every share, with no create arrived);
 * and avail is what the frontier, the depot and the bitmap show. */
static struct arts_db_names_census_s check_class(struct model_s *m,
                                                 const char *where) {
  struct arts_db_names_census_s c;
  char why[256];
  if (!arts_db_names_census(m->cls, &c, why, sizeof(why))) {
    FAIL("%s: class %u: census: %s\n", where, m->cls, why);
  }
  if (c.avail != c.fresh + c.entries + c.bits) {
    FAIL("%s: class %u: avail %lu != fresh %lu + entries %lu + bits %lu\n",
         where, m->cls, LU(c.avail), LU(c.fresh), LU(c.entries), LU(c.bits));
  }
  if (c.avail != arts_db_names_avail(m->cls)) {
    FAIL("%s: class %u: census avail %lu, query %lu\n", where, m->cls,
         LU(c.avail), LU(arts_db_names_avail(m->cls)));
  }
  uint64_t rings = 0;
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  rings = c.rings;
  if (c.issued != m->count) {
    FAIL("%s: class %u: the issued bits hold %lu names, the model %lu\n",
         where, m->cls, LU(c.issued), LU(m->count));
  }
#endif
  if (c.leased !=
      (uint64_t)(arts_global_rank_count - 1u) * share_of(m->slots)) {
    FAIL("%s: class %u: leased %lu, not the other ranks' shares %lu\n", where,
         m->cls, LU(c.leased),
         LU((uint64_t)(arts_global_rank_count - 1u) * share_of(m->slots)));
  }
  if (c.avail + c.magazines + rings + m->count + c.leased != m->slots) {
    FAIL("%s: class %u: avail %lu + magazines %lu + rings %lu + issued %lu + "
         "leased %lu != %lu slots\n",
         where, m->cls, LU(c.avail), LU(c.magazines), LU(rings), LU(m->count),
         LU(c.leased), LU(m->slots));
  }
  return c;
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

/* ── init ─────────────────────────────────────────────────────────────────── */

static void expect_shape(unsigned cls, uint64_t slots, unsigned mag,
                         const char *where) {
  struct arts_db_names_shape_s sh;
  arts_db_names_shape(cls, &sh);
  uint64_t chunks = (slots + 7) / 8;
  uint64_t segments = (chunks + 1) / 2;
  unsigned levels = chunks == 1 ? 1u : segments == 1 ? 2u : segments <= 8 ? 3u : 4u;
  if (sh.stride != ARTS_DB_STRIDE_OF_HINT(cls) || sh.slots != slots ||
      sh.chunks != chunks || sh.segments != segments || sh.magazine != mag ||
      sh.half != mag / 2 || sh.levels != levels ||
      sh.entries != (mag ? arts_db_names_depot_entries(g_threads) : 0u)) {
    FAIL("%s: class %u shape {stride %lu slots %lu chunks %lu segments %lu "
         "magazine %u half %u entries %u levels %u}, expected {stride %lu "
         "slots %lu chunks %lu segments %lu magazine %u levels %u}\n",
         where, cls, LU(sh.stride), LU(sh.slots), LU(sh.chunks),
         LU(sh.segments), sh.magazine, sh.half, sh.entries, sh.levels,
         LU(ARTS_DB_STRIDE_OF_HINT(cls)), LU(slots), LU(chunks), LU(segments),
         mag, levels);
  }
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  if (sh.ring != (cls == TCLS ? g_ring : arts_db_names_ring_size(
                                              sh.slots, g_threads))) {
    FAIL("%s: class %u opens with ring %u\n", where, cls, sh.ring);
  }
#endif
  if (arts_db_names_share(cls) != share_of(slots) ||
      arts_db_names_home_slots(cls) != home_slots(slots)) {
    FAIL("%s: class %u has share %lu and slots' %lu, expected %lu and %lu\n",
         where, cls, LU(arts_db_names_share(cls)),
         LU(arts_db_names_home_slots(cls)), LU(share_of(slots)),
         LU(home_slots(slots)));
  }
  if (arts_db_names_frontier(cls) != 0 ||
      arts_db_names_avail(cls) != home_slots(slots)) {
    FAIL("%s: class %u opens with next %lu avail %lu, expected 0 and slots' "
         "%lu\n",
         where, cls, LU(arts_db_names_frontier(cls)),
         LU(arts_db_names_avail(cls)), LU(home_slots(slots)));
  }
}

static int shape_init(void) {
  const uint64_t counts[] = {1, 2, 8, 9, 16, 17, 128, 129, 1000, 1024};
  for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
    for (unsigned t = 1; t <= 3; t += 2) {
      g_threads = t;
      unsigned mag = counts[i] >= 4 ? 2 + (unsigned)(counts[i] % 40) : 0;
      names_up(counts[i], mag, true);
      expect_shape(TCLS, counts[i], mag, "init");
      for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c++) {
        if (c == TCLS) {
          continue;
        }
        uint64_t s = arts_db_class_slots(c);
        s = s < SLOT_CAP ? s : SLOT_CAP;
        expect_shape(c, s, arts_db_names_magazine_size(s, g_threads),
                     "init (every class)");
      }
      names_down();
    }
  }
  g_threads = 1;
  return 0;
}

/* ── exact ────────────────────────────────────────────────────────────────── */

static unsigned g_child_mag;
static bool g_child_runtime;
static uint64_t g_child_slots;

static void child_full_take(void) {
  struct model_s m;
  names_up(g_child_slots, g_child_mag, g_child_runtime);
  model_init(&m, TCLS, g_child_slots);
  for (uint64_t i = 0; i < m.home; i++) {
    (void)m_take(&m);
  }
  (void)arts_db_names_take(TCLS);
  _exit(0);
}

static void child_full_issue(void) {
  /* The same through the length-keyed entry: the class of a length. */
  names_up(g_child_slots, g_child_mag, g_child_runtime);
  uint64_t len = ARTS_DB_BOUND_OF_HINT(TCLS);
  for (uint64_t i = 0; i < home_slots(g_child_slots); i++) {
    (void)arts_db_name_issue(len);
  }
  (void)arts_db_name_issue(len);
  _exit(0);
}

static void expect_refusal(child_fn fn, uint64_t slots, unsigned mag,
                           bool runtime_thread, const char *what) {
  char text[200];
  (void)snprintf(text, sizeof(text),
                 "arts_db_create: no name of size class %u (blocks of %lu..%lu "
                 "bytes, stride %lu) is free on rank %u",
                 TCLS, LU(ARTS_DB_BOUND_OF_HINT(TCLS - 1u) + 1u),
                 LU(ARTS_DB_BOUND_OF_HINT(TCLS)),
                 LU(ARTS_DB_STRIDE_OF_HINT(TCLS)), arts_global_rank_id);
  g_child_slots = slots;
  g_child_mag = mag;
  g_child_runtime = runtime_thread;
  expect_end(fn, what, text);
}

static void walk(struct model_s *m, uint64_t slots, unsigned phases,
                 const char *where) {
  uint64_t ops = 0;
  for (unsigned ph = 0; ph < phases; ph++) {
    uint64_t target;
    switch (ph % 4) {
    case 0:
      target = slots; /* to full */
      break;
    case 1:
      target = 0; /* to empty */
      break;
    default:
      target = rnd() % (slots + 1);
      break;
    }
    while (m->count < target) {
      (void)m_take(m);
      if ((++ops & 7) == 0) {
        (void)check_class(m, where);
      }
    }
    while (m->count > target) {
      (void)m_give_random(m);
      if ((++ops & 7) == 0) {
        (void)check_class(m, where);
      }
    }
    (void)check_class(m, where);
    /* Small churn around the level: a returned name is taken again. */
    for (unsigned i = 0; i < 20 && m->count > 0 && m->count < slots; i++) {
      if (rnd() & 1) {
        (void)m_give_random(m);
      } else {
        (void)m_take(m);
      }
    }
    (void)check_class(m, where);
  }
}

static int shape_exact(void) {
  const unsigned mags[] = {0, 2, 7, 64};
  const uint64_t slots = 200;
  for (unsigned v = 0; v < 5; v++) {
    bool runtime_thread = v < 4;
    unsigned mag = runtime_thread ? mags[v] : 0;
    char where[64];
    (void)snprintf(where, sizeof(where), "exact %s M=%u",
                   runtime_thread ? "runtime" : "foreign", mag);
    struct model_s m;
    names_up(slots, mag, runtime_thread);
    model_init(&m, TCLS, slots);
    walk(&m, m.home, 40, where);
    /* Full: every name of this rank's allocator issued, none free. */
    while (m.count < m.home) {
      (void)m_take(&m);
    }
    struct arts_db_names_census_s c = check_class(&m, where);
    if (c.avail != 0 || arts_db_names_avail(TCLS) != 0 || c.magazines != 0) {
      FAIL("%s: full class shows avail %lu, magazines %lu\n", where,
           LU(c.avail), LU(c.magazines));
    }
    /* One name back is the one name the next take returns. */
    uint64_t back = m.list[rnd() % m.count];
    m_give(&m, back);
    if (m_take(&m) != back) {
      FAIL("%s: the only free name %lu was not the next take\n", where,
           LU(back));
    }
    while (m.count > 0) {
      (void)m_give_random(&m);
    }
    (void)check_class(&m, where);
    model_free(&m);
    names_down();

    expect_refusal(child_full_take, slots, mag, runtime_thread, where);
    expect_refusal(child_full_issue, slots, mag, runtime_thread, where);
  }
  return 0;
}

/* ── order ────────────────────────────────────────────────────────────────── */

static int order_variant(unsigned mag, bool runtime_thread, unsigned ring) {
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  g_ring = ring;
#else
  (void)ring;
#endif
  const uint64_t slots = 400;
  const unsigned live = 100;
  const unsigned rounds = 1000;
  struct arts_db_names_shape_s sh;
  struct model_s m;
  names_up(slots, mag, runtime_thread);
  model_init(&m, TCLS, slots);
  arts_db_names_shape(TCLS, &sh);
  uint64_t bound = live;
  if (runtime_thread) {
    bound += (uint64_t)g_threads * sh.magazine + (uint64_t)sh.entries * sh.half;
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
    bound += (uint64_t)g_threads * sh.ring;
#endif
  }
  uint64_t high = 0;
  for (unsigned r = 0; r < rounds; r++) {
    uint64_t taken[100];
    for (unsigned i = 0; i < live; i++) {
      taken[i] = m_take(&m);
    }
    for (unsigned i = 0; i < live; i++) {
      m_give(&m, taken[(i * 37) % live]);
    }
    uint64_t next = arts_db_names_frontier(TCLS);
    if (next < high) {
      FAIL("order M=%u: the frontier fell from %lu to %lu\n", mag, LU(high),
           LU(next));
    }
    high = next;
    if (next > bound) {
      FAIL("order M=%u %s: round %u: frontier %lu above the high-water mark "
           "%u plus the magazines, the depot and the rings (%lu)\n",
           mag, runtime_thread ? "runtime" : "foreign", r, LU(next), live,
           LU(bound));
    }
    if ((r & 15) == 0) {
      (void)check_class(&m, "order");
    }
  }
  (void)check_class(&m, "order");
  model_free(&m);
  names_down();
  return 0;
}

/* A returned name is used before a fresh one whenever the taker sees it: with
 * no magazine each take returns a returned name while any is free; with one, a
 * refill takes every returned name it can see before it takes a fresh one, so
 * the frontier moves by at most the part of one refill the returned names
 * could not fill. */
static int order_returned_first(unsigned mag, bool runtime_thread) {
  const uint64_t slots = 400;
  struct model_s m;
  uint64_t pick[150];
  names_up(slots, mag, runtime_thread);
  model_init(&m, TCLS, slots);
  for (unsigned i = 0; i < 150; i++) {
    pick[i] = m_take(&m);
  }
  uint64_t next = arts_db_names_frontier(TCLS);
  unsigned back = 0;
  for (unsigned i = 0; i < 150; i += 2) {
    m_give(&m, pick[i]);
    back++;
  }
  struct arts_db_names_shape_s sh;
  arts_db_names_shape(TCLS, &sh);
  for (unsigned i = 0; i < back; i++) {
    uint64_t s = m_take(&m);
    if (mag == 0 && slot_fresh(slots, s) >= next) {
      FAIL("order: take %u of %u returned names was fresh slot %lu (frontier "
           "%lu)\n",
           i, back, LU(s), LU(next));
    }
  }
  if (arts_db_names_frontier(TCLS) > next + (mag == 0 ? 0 : sh.half)) {
    FAIL("order: the frontier moved from %lu to %lu while returned names were "
         "free (M=%u)\n",
         LU(next), LU(arts_db_names_frontier(TCLS)), mag);
  }
  while (m.count > 0) {
    (void)m_give_random(&m);
  }
  model_free(&m);
  names_down();
  return 0;
}

static int shape_order(void) {
  const unsigned mags[] = {0, 2, 7, 64};
  for (unsigned v = 0; v < 4; v++) {
    (void)order_variant(mags[v], true, 0);
    (void)order_returned_first(mags[v], true);
  }
  (void)order_variant(0, false, 0);
  (void)order_returned_first(0, false);
#ifdef ARTS_DEBUG_DB_NAME_QUARANTINE
  /* The rings keep returned names out of use, so the frontier may pass the
   * high-water mark by what the rings hold as well. */
  const unsigned rings[] = {1, 3, 8, 64};
  for (unsigned v = 0; v < 4; v++) {
    for (unsigned r = 0; r < 4; r++) {
      (void)order_variant(mags[v], true, rings[r]);
    }
  }
  (void)order_variant(0, false, 8);
#endif
  return 0;
}

/* ── frontier_end ─────────────────────────────────────────────────────────── */

static int end_variant(uint64_t slots, unsigned mag, bool runtime_thread) {
  struct model_s m;
  char where[64];
  (void)snprintf(where, sizeof(where), "frontier_end S=%lu M=%u %s", LU(slots),
                 mag, runtime_thread ? "runtime" : "foreign");
  names_up(slots, mag, runtime_thread);
  model_init(&m, TCLS, slots);
  for (uint64_t i = 0; i < m.home; i++) {
    uint64_t s = m_take(&m);
    if (mag == 0 && s != fresh_slot(slots, i)) {
      FAIL("%s: take %lu returned slot %lu, not %lu (the frontier hands out "
           "in its fresh order)\n",
           where, LU(i), LU(s), LU(fresh_slot(slots, i)));
    }
  }
  struct arts_db_names_census_s c = check_class(&m, where);
  if (c.avail != 0 || arts_db_names_frontier(TCLS) < m.home) {
    FAIL("%s: after the last name avail %lu next %lu\n", where, LU(c.avail),
         LU(arts_db_names_frontier(TCLS)));
  }
  /* Every name back, and the class is whole again: all slots, only them. */
  while (m.count > 0) {
    (void)m_give_random(&m);
  }
  c = check_class(&m, where);
  if (c.avail + c.magazines != m.home) {
    FAIL("%s: after every give avail %lu magazines %lu\n", where, LU(c.avail),
         LU(c.magazines));
  }
  for (uint64_t i = 0; i < m.home; i++) {
    (void)m_take(&m);
  }
  c = check_class(&m, where);
  if (c.avail != 0) {
    FAIL("%s: avail %lu after the whole class was taken again\n", where,
         LU(c.avail));
  }
  while (m.count > 0) {
    (void)m_give_random(&m);
  }
  model_free(&m);
  names_down();
  expect_refusal(child_full_take, slots, mag, runtime_thread, where);
  return 0;
}

static unsigned g_real_class;
static void child_real_full(void) {
  uint64_t slots = arts_db_class_slots(g_real_class);
  g_threads = 1;
  arts_node_info.total_thread_count = 1;
  arts_db_names_node_init();
  arts_db_names_thread_init();
  for (uint64_t i = 0; i < slots; i++) {
    (void)arts_db_names_take(g_real_class);
  }
  (void)arts_db_name_issue(ARTS_DB_BOUND_OF_HINT(g_real_class));
  _exit(0);
}

/* The real classes of one, two and three names (2 TiB and 1 TiB strides),
 * the last of them the largest class a length can have. */
static int end_real(unsigned cls, uint64_t slots) {
  g_threads = 1;
  names_up(200, 0, true);
  if (arts_db_class_slots(cls) != slots) {
    FAIL("class %u has %lu slots, the shape needs %lu\n", cls,
         LU(arts_db_class_slots(cls)), LU(slots));
  }
  uint64_t seen = 0;
  for (uint64_t i = 0; i < slots; i++) {
    arts_guid_t w = arts_db_name_issue(ARTS_DB_BOUND_OF_HINT(cls));
    uint64_t s = arts_db_name_slot(w);
    if (ARTS_GUID_DB_GET_SZHINT(w) != cls || s >= slots ||
        (seen & (1ull << s)) != 0 ||
        arts_db_name_make(arts_global_rank_id, cls, s) != w) {
      FAIL("class %u: issue %lu returned %lx\n", cls, LU(i), LU(w));
    }
    seen |= 1ull << s;
  }
  if (arts_db_names_avail(cls) != 0) {
    FAIL("class %u: avail %lu after its %lu names\n", cls,
         LU(arts_db_names_avail(cls)), LU(slots));
  }
  /* A name given back by its word is the next one issued. */
  arts_guid_t w = arts_db_name_make(arts_global_rank_id, cls, slots - 1);
  arts_db_name_give(w);
  if (arts_db_name_issue(ARTS_DB_BOUND_OF_HINT(cls)) != w) {
    FAIL("class %u: the name given back was not issued again\n", cls);
  }
  names_down();
  char text[200];
  (void)snprintf(text, sizeof(text),
                 "arts_db_create: no name of size class %u (blocks of %lu..%lu "
                 "bytes, stride %lu) is free on rank %u",
                 cls, LU(ARTS_DB_BOUND_OF_HINT(cls - 1u) + 1u),
                 LU(ARTS_DB_BOUND_OF_HINT(cls)),
                 LU(ARTS_DB_STRIDE_OF_HINT(cls)), arts_global_rank_id);
  g_real_class = cls;
  expect_end(child_real_full, "frontier_end real class", text);
  return 0;
}

static int shape_frontier_end(void) {
  const uint64_t counts[] = {1, 3, 5, 8, 9, 200, 397, 400};
  const unsigned mags[] = {0, 2, 64};
  for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
    for (unsigned v = 0; v < 3; v++) {
      unsigned mag = counts[i] >= 4 ? mags[v] : 0;
      (void)end_variant(counts[i], mag, true);
    }
    (void)end_variant(counts[i], 0, false);
  }
  (void)end_real(ARTS_DB_CLASS_COUNT - 1, 1);
  (void)end_real(992, 1);
  /* A class of three names: the first hint whose stride is 2^40. */
  unsigned three = 0;
  for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c++) {
    if (arts_db_class_slots(c) == 3) {
      three = c;
      break;
    }
  }
  if (three == 0) {
    FAIL("no class of three names\n");
  }
  (void)end_real(three, 3);
  return 0;
}

/* ── teardown ─────────────────────────────────────────────────────────────── */

static void child_teardown_violation(void) {
  /* A name reserved and never obtained leaves the identity short of the
   * names the frontier, the depot and the bitmap show. */
  names_up(200, 0, true);
  (void)arts_db_names_reserve(TCLS, 1);
  arts_db_names_teardown();
  _exit(0);
}

static void child_give_free(void) {
  /* The allocator's own give of a name that is already free ends the run
   * (Debug); the raw give is the allocator's, below the name quarantine. */
  names_up(200, 0, false);
  uint64_t s = arts_db_names_take(TCLS);
  names_give(TCLS, s);
  names_give(TCLS, s);
  _exit(0);
}

static int shape_teardown(void) {
  const unsigned mags[] = {0, 64};
  for (unsigned v = 0; v < 3; v++) {
    bool runtime_thread = v < 2;
    unsigned mag = runtime_thread ? mags[v] : 0;
    struct model_s m;
    names_up(300, mag, runtime_thread);
    model_init(&m, TCLS, 300);
    /* Real classes used too: their lines, depots and segments go with them. */
    for (unsigned c = 0; c < ARTS_DB_CLASS_COUNT; c += 7) {
      if (c == TCLS) {
        continue;
      }
      uint64_t s = arts_db_names_take(c);
      if (rnd() & 1) {
        arts_db_names_give_slot(c, s);
      }
    }
    walk(&m, m.home, 24, "teardown");
    struct arts_db_names_census_s c = check_class(&m, "teardown");
    if (c.next == 0) {
      FAIL("teardown: the walk left the frontier at 0\n");
    }
    model_free(&m);
    names_down();
    /* A node init follows a teardown in one process. */
    names_up(300, mag, runtime_thread);
    names_down();
  }

#ifndef NDEBUG
  char out[4096];
  int rc = run_child(child_give_free, out, sizeof(out));
  char text[128];
  (void)snprintf(text, sizeof(text),
                 "data block names: size class %u: slot ", TCLS);
  if (rc != 1 || strstr(out, text) == NULL ||
      strstr(out, "given while already free") == NULL) {
    FAIL("a give of a free name: status %d, output: %s\n", rc, out);
  }
#endif
  (void)snprintf(text, sizeof(text), "data block names: size class %u: ",
                 TCLS);
  expect_end(child_teardown_violation, "teardown violation", text);
  return 0;
}

/* ── main ─────────────────────────────────────────────────────────────────── */

struct shape_s {
  const char *name;
  int (*fn)(void);
};

int main(int argc, char **argv) {
  static const struct shape_s shapes[] = {
      {"init", shape_init},
      {"exact", shape_exact},
      {"order", shape_order},
      {"frontier_end", shape_frontier_end},
      {"teardown", shape_teardown},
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
  printf("PASS db_names_seq: %u shapes\n", ran);
  return 0;
}
