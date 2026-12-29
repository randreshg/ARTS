/* SPDX-License-Identifier: Apache-2.0
 *
 * The destroy round's word through the round's own source (coherence.h):
 * due is [begun:1 | units:31] and reads 0 until a begin.  One begin opens the
 * round: a CAS that sets begun with the units its frame owes from the start
 * (its own, and the home's retire where the retire is a unit of the round),
 * taking the round's count of the descriptor, listing the home and counting
 * the round started.  A begin that finds begun set, the round open or ended,
 * fails and takes nothing: the word, the descriptor's counts, the lists and
 * the settle counts stay as they were.  The retire is a step of its own: it
 * marks the home with its window tag, says whether the home was live, and
 * leaves the home in its route slot with the install's count.  A charge adds
 * one unit and returns the home's token; an answer and each of the frame's
 * finishes consume one; the step that reads begun with one unit ends the round:
 * it takes the home out of its route slot (the install's count goes with it),
 * then drops the round's count and gives the name once, and leaves begun
 * set; no other step ends it, and a slot that no longer holds the home ends
 * the run.  A finish that finds no unit owed, the round ended or never begun,
 * ends the run, and so does a begin that finds a unit charged before it.  The
 * retired-home sweep reads the units: it takes an open round's home out of
 * its slot and cuts the round (its units, the install's and the round's
 * counts, the round counted ended), keeping begun, ends the run when the slot
 * no longer holds the home, and leaves an ended round alone.
 *
 * The begin's hold point, between its load and its CAS, holds a begin that
 * read a word without begun: two begins held there, released one after the
 * other in either order or together, leave one winner, whose frame alone
 * retires and charges its notices; a begin held there while another begins
 * and ends the whole round fails once released.
 *
 * The round's own source is compiled in with the control block's; the route
 * table's removal and the sweep's take are stubs that check the order they
 * are called in, and the round's end has a hold point between the removal and
 * the give.  A home's deleter does what a full home's destructor does for the
 * registry, then fills the descriptor and frees it.
 *
 * PURE test: no arts_rt, no ports.
 */
#include <stdint.h>

struct arts_db_s;
static void round_point(int site, struct arts_db_s *db);
#define ARTS_DB_DESTROY_POINT(site, db) round_point((int)(site), (db))

/* The retire's calls are counted at its entry. */
#define arts_db_destroy_retire arts_db_destroy_retire_body
#include "coherence/destroy.c"
#undef arts_db_destroy_retire
#include "utils/shared.c"
bool arts_db_destroy_retire(struct arts_db_s *db);

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0u;
unsigned int arts_global_rank_count = 4u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"

/* The threads: the test's own, and two frames. */
#define MAIN 0u
#define FRAME_A 1u
#define FRAME_B 2u
#define THREADS 3u

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL destroy_round_units: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

/* Set in a child a scenario forks to see a fatal check fire. */
static bool g_expect_abort;
#define EXPECTED_ABORT 42

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_expect_abort) {
    _exit(rc == 1 ? EXPECTED_ABORT : 1);
  }
  printf("FAIL destroy_round_units: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* A waiting thread sleeps between looks. */
static void nap(void) {
  struct timespec ts = {0, 30000};
  nanosleep(&ts, NULL);
}

#define WAIT_NS (60ull * 1000000000ull)

/* ---- the homes ---- */

#define HOMES 32u
struct home_s {
  struct arts_db_s *db;
  arts_guid_t guid;
  /* The gives of its name, the runs of its deleter, its removals from its
   * route slot and the sweep's takes of it. */
  _Atomic(int) gives;
  _Atomic(int) deleted;
  _Atomic(int) left;
  _Atomic(int) taken;
};
static struct home_s g_homes[HOMES];
static unsigned int g_nhomes;

static struct home_s *home_named(arts_guid_t guid) {
  for (unsigned int i = 0; i < g_nhomes; i++) {
    if (g_homes[i].guid == guid) {
      return &g_homes[i];
    }
  }
  fail("a name no scenario made");
  return NULL;
}

void arts_db_name_give(arts_guid_t start) {
  struct home_s *h = home_named(start);
  if (atomic_load_explicit(&h->left, memory_order_relaxed) != 1) {
    fail("the name was given before its home left its route slot");
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_outstanding() < 1) {
    fail("a name was given after its round was counted ended");
  }
#endif
  (void)atomic_fetch_add_explicit(&h->gives, 1, memory_order_relaxed);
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
  if (posix_memalign(&p, a, n * s) != 0) {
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

#if !defined(ARTS_VALIDITY_FLUSH)
/* The homes here start no round but the destroy's. */
unsigned int arts_db_home_open_rows(struct arts_db_s *db) {
  (void)db;
  return 0u;
}
#endif

static _Atomic(int) g_retires;
bool arts_db_destroy_retire(struct arts_db_s *db) {
  (void)atomic_fetch_add_explicit(&g_retires, 1, memory_order_relaxed);
  return arts_db_destroy_retire_body(db);
}

/* Where false, the route slot no longer holds the home it is asked for. */
static bool g_slot_holds = true;

/* The route slot's removal: only the round's end, once, on a home its retire
 * left in the slot (its window tag), the round begun with no unit left and
 * its name not yet given; the install's reference, which the test's stands
 * for, leaves with it. */
bool arts_route_table_set_destroyed_if(arts_guid_t key, arts_shared_ptr_t cb) {
  struct home_s *h = home_named(key);
  if (cb != h->db->self_cb) {
    fail("a removal of another object than the home its name names");
  }
  uint32_t w =
      atomic_load_explicit(&h->db->destroy_round.due, memory_order_relaxed);
  if ((w & ARTS_DB_ROUND_BEGUN) == 0u || (w & ARTS_DB_ROUND_UNITS) != 0u) {
    fail("the home left its route slot before its round's end");
  }
  if (arts_shared_tag(cb) != arts_route_window_tag(key)) {
    fail("the home left its route slot before its retire");
  }
  if (atomic_load_explicit(&h->gives, memory_order_relaxed) != 0 ||
      atomic_fetch_add_explicit(&h->left, 1, memory_order_relaxed) != 0) {
    fail("the home left its route slot twice, or after its name was given");
  }
  if (!g_slot_holds) {
    return false;
  }
  arts_shared_ptr_t r = cb;
  arts_shared_release(&r);
  return true;
}

/* The teardown's take of an open round's home from its slot, every other
 * thread stopped: it hands the install's reference to the caller. */
bool arts_route_table_sweep_take(arts_shared_ptr_t cb) {
  const struct arts_db_s *db = (const struct arts_db_s *)arts_shared_get(cb);
  if (db == NULL) {
    fail("the sweep took no object");
  }
  struct home_s *h = home_named(db->cache.db_guid);
  if (atomic_load_explicit(&h->left, memory_order_relaxed) != 0) {
    fail("the sweep took a home that had left its slot");
  }
  (void)atomic_fetch_add_explicit(&h->taken, 1, memory_order_relaxed);
  return g_slot_holds;
}

#define FILL 0xA5

static void home_deleter(void *p) {
  struct arts_db_s *db = (struct arts_db_s *)p;
  struct home_s *h = home_named(db->cache.db_guid);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_clear(db);
#endif
  (void)atomic_fetch_add_explicit(&h->deleted, 1, memory_order_relaxed);
  memset(db, FILL, sizeof(*db));
  free(db);
}

/* A home as its install leaves it: the control block's first reference is the
 * install's, which the retire drops, and *pin is the count the frames that
 * destroy it run under. */
static struct home_s *home_make(arts_shared_ptr_t *pin) {
  if (g_nhomes == HOMES) {
    fail("too many homes");
  }
  struct home_s *h = &g_homes[g_nhomes];
  void *mem = NULL;
  if (posix_memalign(&mem, 64, sizeof(struct arts_db_s)) != 0) {
    fail("no memory for a descriptor");
  }
  struct arts_db_s *db = (struct arts_db_s *)mem;
  memset(db, 0, sizeof(*db));
  db->db_type = ARTS_DB;
  h->guid = arts_db_name_make(0u, 1u, (uint64_t)g_nhomes + 1u);
  db->cache.db_guid = h->guid;
  arts_db_destroy_round_init(db);
  arts_shared_ptr_t cb = arts_shared_make(db, home_deleter);
  arts_shared_set_tag(cb, (uint64_t)h->guid);
  db->self_cb = cb;
  h->db = db;
  atomic_init(&h->gives, 0);
  atomic_init(&h->deleted, 0);
  atomic_init(&h->left, 0);
  atomic_init(&h->taken, 0);
  g_nhomes++;
  *pin = arts_shared_copy(cb);
  return h;
}

/* ---- the checks ---- */

static void check_word(const struct home_s *h, bool begun, uint32_t units,
                       const char *what) {
  uint32_t w =
      atomic_load_explicit(&h->db->destroy_round.due, memory_order_relaxed);
  if (((w & ARTS_DB_ROUND_BEGUN) != 0u) != begun ||
      (w & ARTS_DB_ROUND_UNITS) != units) {
    char m[256];
    snprintf(m, sizeof(m),
             "%s: the round's word reads begun %u with %u unit(s), expected "
             "begun %u with %u",
             what, (w & ARTS_DB_ROUND_BEGUN) != 0u,
             (unsigned)(w & ARTS_DB_ROUND_UNITS), begun, units);
    fail(m);
  }
}

/* The references the descriptor's control block carries (a Debug build's
 * count; a Release build checks the deleter's runs alone). */
static void check_refs(const struct home_s *h, int64_t refs, const char *what) {
#ifndef NDEBUG
  int64_t n = arts_shared_debug_refs(h->db->self_cb);
  if (n != refs) {
    char m[256];
    snprintf(m, sizeof(m),
             "%s: the descriptor carries %lld reference(s), "
             "expected %lld",
             what, (long long)n, (long long)refs);
    fail(m);
  }
#else
  (void)h;
  (void)refs;
  (void)what;
#endif
}

static void check_gives(const struct home_s *h, int gives, const char *what) {
  if (atomic_load_explicit(&h->gives, memory_order_relaxed) != gives ||
      atomic_load_explicit(&h->deleted, memory_order_relaxed) != 0) {
    fail(what);
  }
}

static void check_tag(const struct home_s *h, bool in_slot, const char *what) {
  if ((arts_shared_tag(h->db->self_cb) == (uint64_t)h->guid) != in_slot) {
    fail(what);
  }
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
static uint64_t g_started0;
static int64_t g_open0;
#endif
static int g_retires0;

static void baseline(const char *name) {
  g_scenario = name;
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_started0 = arts_db_destroy_rounds_started();
  g_open0 = arts_db_destroy_rounds_outstanding();
#endif
  g_retires0 = atomic_load_explicit(&g_retires, memory_order_relaxed);
}

/* The rounds the scenario started and those not yet ended, and its retires. */
static void check_counts(uint64_t started, int64_t open, int retires,
                         const char *what) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_started() != g_started0 + started ||
      arts_db_destroy_rounds_outstanding() != g_open0 + open) {
    char m[256];
    snprintf(
        m, sizeof(m),
        "%s: %llu round(s) started and %lld outstanding "
        "since the scenario began, expected %llu and %lld",
        what,
        (unsigned long long)(arts_db_destroy_rounds_started() - g_started0),
        (long long)(arts_db_destroy_rounds_outstanding() - g_open0),
        (unsigned long long)started, (long long)open);
    fail(m);
  }
#else
  (void)started;
  (void)open;
#endif
  if (atomic_load_explicit(&g_retires, memory_order_relaxed) - g_retires0 !=
      retires) {
    char m[200];
    snprintf(m, sizeof(m),
             "%s: %d retire(s) since the scenario began, "
             "expected %d",
             what,
             atomic_load_explicit(&g_retires, memory_order_relaxed) -
                 g_retires0,
             retires);
    fail(m);
  }
}

/* Thread `t`'s list names the home `named` times. */
static void check_listed(unsigned int t, const struct home_s *h,
                         unsigned int named, const char *what) {
#ifdef ARTS_RETIRED_HOME_REGISTRY
  struct arts_db_retired_home_probe_s p =
      arts_db_retired_home_probe(t, h->guid);
  if (p.named != named) {
    fail(what);
  }
#else
  (void)t;
  (void)h;
  (void)named;
  (void)what;
#endif
}

/* The scenario's homes are gone: each list's entries read cleared and its
 * prune, run in its thread's place, frees them. */
static void lists_pruned(void) {
#ifdef ARTS_RETIRED_HOME_REGISTRY
  for (unsigned int t = 0; t < THREADS; t++) {
    struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(t, 0u);
    if (p.nodes != p.cleared) {
      fail("a gone home's list entry does not read cleared");
    }
    arts_thread_info.thread_id = t;
    arts_db_retired_home_prune();
    if (arts_db_retired_home_probe(t, 0u).nodes != 0u) {
      fail("the prune left a cleared entry on a list");
    }
  }
  arts_thread_info.thread_id = MAIN;
#endif
}

/* The frames let go: the deleter runs once, then, and gives nothing. */
static void let_go(struct home_s *h, arts_shared_ptr_t *pin, int gives) {
  arts_shared_release(pin);
  if (atomic_load_explicit(&h->deleted, memory_order_relaxed) != 1 ||
      atomic_load_explicit(&h->gives, memory_order_relaxed) != gives) {
    fail("the deleter did not run once with the frames' last count, or the "
         "name was given again");
  }
  lists_pruned();
  printf("ok   %s\n", g_scenario);
}

/* A roster rank's answer to a notice: it echoes the home's token. */
static void answer(struct home_s *h, uint64_t token) {
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = h->guid, .home_token = token, .sender = 1u, .cancelled = 0u};
  arts_handler_db_cache_destroy_ack(&a);
}

/* ---- the begin's hold point ---- */

/* Armed per thread: that thread's next arrival is held until let go. */
static _Atomic(int) g_hold[THREADS];
static _Atomic(int) g_held[THREADS];
static _Atomic(int) g_go[THREADS];
/* The round's ends that passed their hold point. */
static _Atomic(int) g_end_points;

static void round_point(int site, struct arts_db_s *db) {
  if (site == (int)ARTS_DB_DESTROY_END_BETWEEN) {
    /* Between the removal and the give. */
    struct home_s *h = home_named(db->cache.db_guid);
    if (atomic_load_explicit(&h->left, memory_order_relaxed) != 1 ||
        atomic_load_explicit(&h->gives, memory_order_relaxed) != 0) {
      fail("the round's end did not take the home out of its slot before it "
           "gave the name");
    }
    (void)atomic_fetch_add_explicit(&g_end_points, 1, memory_order_relaxed);
    return;
  }
  if (site != (int)ARTS_DB_DESTROY_BEGIN_CAS) {
    fail("a hold point of a site the round does not have");
  }
  unsigned int t = arts_thread_info.thread_id;
  if (t >= THREADS) {
    fail("a begin on a thread the test did not start");
  }
  if (atomic_exchange_explicit(&g_hold[t], 0, memory_order_acq_rel) == 0) {
    return;
  }
  atomic_store_explicit(&g_held[t], 1, memory_order_release);
  uint64_t t0 = now_ns();
  while (atomic_load_explicit(&g_go[t], memory_order_acquire) == 0) {
    if (now_ns() - t0 > WAIT_NS) {
      fail("a begin held at its hold point was never let go");
    }
    nap();
  }
  atomic_store_explicit(&g_go[t], 0, memory_order_relaxed);
}

static void hold_arm(unsigned int t) {
  atomic_store_explicit(&g_held[t], 0, memory_order_relaxed);
  atomic_store_explicit(&g_hold[t], 1, memory_order_release);
}

static void hold_reached(unsigned int t) {
  uint64_t t0 = now_ns();
  while (atomic_load_explicit(&g_held[t], memory_order_acquire) == 0) {
    if (now_ns() - t0 > WAIT_NS) {
      fail("a begin never reached its hold point");
    }
    nap();
  }
}

static void hold_open(unsigned int t) {
  atomic_store_explicit(&g_go[t], 1, memory_order_release);
}

/* A destroy frame on another thread, under the test's count of the home: its
 * begin and, only when that begin won, its retire and the charges of its
 * notices, whose tokens it keeps for their answers. */
#define MAX_NOTICES 4u
struct frame_s {
  struct home_s *h;
  uint32_t units;
  unsigned int notices;
  unsigned int tid;
  bool won;
  uint64_t tokens[MAX_NOTICES];
  pthread_t th;
};

static void *frame_run(void *arg) {
  struct frame_s *f = (struct frame_s *)arg;
  arts_thread_info.thread_id = f->tid;
  struct arts_db_s *db = f->h->db;
  f->won = arts_db_destroy_begin(db, f->units);
  if (f->won) {
    if (!arts_db_destroy_retire(db)) {
      fail("the winning frame's retire did not detach the home");
    }
    for (unsigned int i = 0; i < f->notices; i++) {
      f->tokens[i] = arts_db_destroy_charge(db);
    }
  }
  return NULL;
}

static void frame_start(struct frame_s *f) {
  if (pthread_create(&f->th, NULL, frame_run, f) != 0) {
    fail("no frame thread");
  }
}

static void frame_join(struct frame_s *f) { (void)pthread_join(f->th, NULL); }

/* ---- the scenarios ---- */

/* A round of `units` from the begin and `notices` charged, consumed answers
 * first or the frame's units first.  The begin sets begun with its units,
 * takes the round's count, lists the home and leaves it in its slot; the
 * retire alone detaches it, once; each step but the last leaves begun and the
 * units still owed, and the last ends the round. */
static void units_and_end(uint32_t units, unsigned int notices,
                          bool answers_first, const char *name) {
  baseline(name);
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, units)) {
    fail("the only begin lost");
  }
  check_word(h, true, units, "the begin");
  check_tag(h, true, "the begin took the home out of its slot");
  check_listed(MAIN, h, 1u, "the begin did not list the home");
  check_counts(1u, 1, 0, "the begin");
  check_refs(h, 3, "the begin did not take the round's count");
  if (!arts_db_destroy_retire(h->db)) {
    fail("the retire after the begin did not detach the home");
  }
  if (arts_shared_tag(h->db->self_cb) != arts_route_window_tag(h->guid)) {
    fail("the retire did not mark the home with its window tag");
  }
  check_word(h, true, units, "the retire moved the round's word");
  check_refs(h, 3,
             "the retire dropped the install's count, which the slot "
             "keeps to the round's end");
  if (atomic_load_explicit(&h->left, memory_order_relaxed) != 0) {
    fail("the retire took the home out of its route slot");
  }
  if (arts_db_destroy_retire(h->db)) {
    fail("a second retire found the home live again");
  }
  check_refs(h, 3, "a retire of a home already retired dropped a count");
  check_counts(1u, 1, 2, "the retires");
  uint64_t tokens[MAX_NOTICES];
  for (unsigned int i = 0; i < notices; i++) {
    tokens[i] = arts_db_destroy_charge(h->db);
    if (tokens[i] != arts_db_token(h->db)) {
      fail("a charge returned another token than the home's");
    }
    check_word(h, true, units + i + 1u, "a charge");
  }
  uint32_t owed = units + notices;
  unsigned int answered = 0u;
  uint32_t finished = 0u;
  while (owed != 0u) {
    bool by_answer = answered < notices && (answers_first || finished == units);
    if (by_answer) {
      answer(h, tokens[answered++]);
    } else {
      arts_db_destroy_finish(h->db);
      finished++;
    }
    owed--;
    check_word(h, true, owed, "a consumed unit");
    if (owed != 0u) {
      check_gives(h, 0, "a step that left units owed ended the round");
      check_counts(1u, 1, 2, "a step that left units owed");
      check_refs(h, 3, "a step that left units owed dropped a count");
      if (atomic_load_explicit(&h->left, memory_order_relaxed) != 0) {
        fail("a step that left units owed took the home out of its slot");
      }
    }
  }
  check_gives(h, 1,
              "the step that took the units from one to none did not "
              "end the round, once");
  check_counts(1u, 0, 2, "the round's end");
  check_refs(h, 1,
             "the round's end did not drop the install's and the round's "
             "counts");
  if (atomic_load_explicit(&h->left, memory_order_relaxed) != 1 ||
      atomic_load_explicit(&h->taken, memory_order_relaxed) != 0) {
    fail("the round's end did not take the home out of its slot, once");
  }
  let_go(h, &pin, 1);
}

/* The home's retire is a unit of the round: the frame's finish leaves the
 * retire's unit owed, and the round ends only with the finish that follows
 * the retire. */
static void retire_unit(void) {
  baseline("two units from the begin: the round ends after the retire");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 2u)) {
    fail("the only begin lost");
  }
  check_word(h, true, 2u, "the begin");
  uint64_t token = arts_db_destroy_charge(h->db);
  arts_db_destroy_finish(h->db);
  answer(h, token);
  check_word(h, true, 1u, "the frame's unit and the answer");
  check_gives(h, 0, "the round ended with the retire's unit owed");
  check_tag(h, true, "the home left its slot before its retire");
  if (!arts_db_destroy_retire(h->db)) {
    fail("the retire inside the round did not detach the home");
  }
  check_gives(h, 0, "the retire ended the round");
  arts_db_destroy_finish(h->db);
  check_word(h, true, 0u, "the retire's unit");
  check_gives(h, 1, "the retire's unit did not end the round, once");
  check_counts(1u, 0, 1, "the round's end");
  check_refs(h, 1, "the round's end did not drop the round's count");
  let_go(h, &pin, 1);
}

/* A begin while the round is open fails and takes nothing, whatever its
 * units. */
static void begin_while_open(void) {
  baseline("a begin while the round is open takes nothing");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u)) {
    fail("the only begin lost");
  }
  uint64_t t1 = arts_db_destroy_charge(h->db);
  uint64_t t2 = arts_db_destroy_charge(h->db);
  for (uint32_t u = 1u; u <= 2u; u++) {
    if (arts_db_destroy_begin(h->db, u)) {
      fail("a begin while the round is open won");
    }
    check_word(h, true, 3u, "a begin while the round is open");
    check_counts(1u, 1, 0, "a begin while the round is open");
    check_listed(MAIN, h, 1u,
                 "a begin while the round is open listed the "
                 "home again");
    check_refs(h, 3, "a begin while the round is open took a count");
    check_tag(h, true, "a begin while the round is open retired the home");
  }
  if (!arts_db_destroy_retire(h->db)) {
    fail("the retire did not detach the home");
  }
  answer(h, t1);
  arts_db_destroy_finish(h->db);
  answer(h, t2);
  check_word(h, true, 0u, "the round's end");
  check_gives(h, 1, "the round did not end once");
  let_go(h, &pin, 1);
}

/* A begin after the round's end, the descriptor still held, finds begun and
 * opens no second round. */
static void begin_after_end(void) {
  baseline("a begin after the round's end takes nothing");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u) || !arts_db_destroy_retire(h->db)) {
    fail("the only frame's begin or retire lost");
  }
  arts_db_destroy_finish(h->db);
  check_word(h, true, 0u, "the round's end");
  check_gives(h, 1, "the round did not end once");
  for (uint32_t u = 1u; u <= 2u; u++) {
    if (arts_db_destroy_begin(h->db, u)) {
      fail("a begin after the round's end opened another round");
    }
    check_word(h, true, 0u, "a begin after the round's end");
    check_gives(h, 1, "a begin after the round's end gave the name");
    check_counts(1u, 0, 1, "a begin after the round's end");
    check_listed(MAIN, h, 1u,
                 "a begin after the round's end listed the "
                 "home again");
    check_refs(h, 1, "a begin after the round's end took a count");
  }
  let_go(h, &pin, 1);
}

/* The retired-home sweep, every other thread stopped: an open round is cut
 * (its units, the round's count, the round counted ended, no name given) with
 * begun kept, so no begin opens another; an ended round is left alone. */
static void sweep_open_round(void) {
  baseline("the sweep cuts an open round's units and keeps begun");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 2u) || !arts_db_destroy_retire(h->db)) {
    fail("the only frame's begin or retire lost");
  }
  (void)arts_db_destroy_charge(h->db);
  arts_db_destroy_finish(h->db);
  check_word(h, true, 2u, "the open round");
  struct arts_db_retired_sweep_s s = {0u, 0u, 0u};
  arts_db_retired_home_sweep(h->db, &s);
  if (s.rounds != 1u || s.cut_units != 2u || s.tenure_pins != 0u) {
    char m[160];
    snprintf(m, sizeof(m),
             "the sweep read rounds %u, cut units %llu, tenure "
             "pins %u; expected 1, 2, 0",
             s.rounds, (unsigned long long)s.cut_units, s.tenure_pins);
    fail(m);
  }
  check_word(h, true, 0u, "the sweep's cut");
  check_gives(h, 0, "the sweep's cut gave the name");
  check_counts(1u, 0, 1, "the sweep's cut");
  check_refs(h, 1,
             "the sweep did not drop the install's and the round's "
             "counts");
  if (atomic_load_explicit(&h->taken, memory_order_relaxed) != 1 ||
      atomic_load_explicit(&h->left, memory_order_relaxed) != 0) {
    fail("the sweep did not take the open round's home from its slot, once");
  }
  if (arts_db_destroy_begin(h->db, 1u)) {
    fail("a begin after the sweep's cut opened another round");
  }
  check_word(h, true, 0u, "a begin after the sweep's cut");
  let_go(h, &pin, 0);
}

static void sweep_ended_round(void) {
  baseline("the sweep leaves an ended round alone");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u) || !arts_db_destroy_retire(h->db)) {
    fail("the only frame's begin or retire lost");
  }
  arts_db_destroy_finish(h->db);
  struct arts_db_retired_sweep_s s = {0u, 0u, 0u};
  arts_db_retired_home_sweep(h->db, &s);
  if (s.rounds != 0u || s.cut_units != 0u || s.tenure_pins != 0u) {
    char m[160];
    snprintf(m, sizeof(m),
             "the sweep read rounds %u, cut units %llu, tenure "
             "pins %u on an ended round; expected none",
             s.rounds, (unsigned long long)s.cut_units, s.tenure_pins);
    fail(m);
  }
  check_word(h, true, 0u, "the sweep of an ended round");
  check_gives(h, 1, "the sweep of an ended round gave the name again");
  check_counts(1u, 0, 1, "the sweep of an ended round");
  check_refs(h, 1, "the sweep of an ended round dropped a count");
  if (atomic_load_explicit(&h->taken, memory_order_relaxed) != 0) {
    fail("the sweep took an ended round's home");
  }
  let_go(h, &pin, 1);
}

/* In a child: `body` must end the run through arts_exit with status 1, and
 * `line` must be among what it printed. */
static void expect_fatal_line(void (*body)(void), const char *line,
                              const char *what) {
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe for the child's report");
  }
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    (void)dup2(fds[1], STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[0]);
    g_expect_abort = true;
    body();
    _exit(0);
  }
  (void)close(fds[1]);
  char out[2048];
  size_t n = 0;
  ssize_t r;
  while (n < sizeof(out) - 1u &&
         (r = read(fds[0], out + n, sizeof(out) - 1u - n)) > 0) {
    n += (size_t)r;
  }
  out[n] = '\0';
  (void)close(fds[0]);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT || strstr(out, line) == NULL) {
    fail(what);
  }
}

static void finish_after_end(void) {
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u) || !arts_db_destroy_retire(h->db)) {
    _exit(1);
  }
  arts_db_destroy_finish(h->db);
  arts_db_destroy_finish(h->db);
}

static void finish_never_begun(void) {
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  arts_db_destroy_finish(h->db);
}

static void end_finds_slot_gone(void) {
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u) || !arts_db_destroy_retire(h->db)) {
    _exit(1);
  }
  g_slot_holds = false;
  arts_db_destroy_finish(h->db);
}

static void sweep_finds_slot_gone(void) {
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  if (!arts_db_destroy_begin(h->db, 1u) || !arts_db_destroy_retire(h->db)) {
    _exit(1);
  }
  (void)arts_db_destroy_charge(h->db);
  g_slot_holds = false;
  struct arts_db_retired_sweep_s acc = {0u, 0u, 0u};
  arts_db_retired_home_sweep(h->db, &acc);
}

/* A round's end, or the sweep's take of an open round, that finds the route
 * slot no longer holding the home ends the run naming the block. */
static void slot_gone_ends_run(void) {
  baseline("a slot that no longer holds the home ends the run at the round's "
           "end and at the sweep");
  expect_fatal_line(end_finds_slot_gone,
                    "left its route slot before its "
                    "round's end",
                    "the round's end on a slot that lost its home did not end "
                    "the run");
  expect_fatal_line(sweep_finds_slot_gone,
                    "found its destroy round open and its route slot not "
                    "holding it",
                    "the sweep's take of a slot that lost its home did not "
                    "end the run");
  printf("ok   %s\n", g_scenario);
}

/* A finish that finds no unit owed, the round ended or never begun, ends the
 * run. */
static void finish_owes_nothing(void) {
  baseline("a finish that finds no unit owed ends the run");
  expect_fatal_line(finish_after_end, "consumed a unit it did not owe",
                    "a finish after the round's end did not end the run");
  expect_fatal_line(finish_never_begun, "consumed a unit it did not owe",
                    "a finish on a round never begun did not end the run");
  printf("ok   %s\n", g_scenario);
}

#ifndef NDEBUG
static void charge_then_begin(void) {
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  (void)arts_db_destroy_charge(h->db);
  (void)arts_db_destroy_begin(h->db, 1u);
}

/* No unit is charged before the round begins: a begin that finds one ends
 * the run (an assertion). */
static void charge_before_begin(void) {
  baseline("a begin that finds a unit charged before it ends the run");
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDERR_FILENO);
    charge_then_begin();
    _exit(0);
  }
  int st = 0;
  if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st) ||
      WTERMSIG(st) != SIGABRT) {
    fail("a begin after a charge did not end the run at its assertion");
  }
  printf("ok   %s\n", g_scenario);
}
#endif

/* Two begins held at the hold point after both read a word without begun,
 * then let go A first, B first, or together: one wins, and only its frame
 * retires and charges.  The loser leaves the word, the counts, the lists and
 * the retire as they were.  The round then ends as the winner's units and
 * notices are consumed. */
enum release_order { A_FIRST, B_FIRST, TOGETHER };
static void two_begins_held(enum release_order order, const char *name) {
  baseline(name);
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  struct frame_s a = {.h = h, .units = 1u, .notices = 1u, .tid = FRAME_A};
  struct frame_s b = {.h = h, .units = 2u, .notices = 2u, .tid = FRAME_B};
  hold_arm(FRAME_A);
  hold_arm(FRAME_B);
  frame_start(&a);
  frame_start(&b);
  hold_reached(FRAME_A);
  hold_reached(FRAME_B);
  check_word(h, false, 0u, "two begins held at their hold point");
  check_counts(0u, 0, 0, "two begins held at their hold point");
  check_refs(h, 2, "a held begin took a count");
  if (order == B_FIRST) {
    hold_open(FRAME_B);
    frame_join(&b);
    hold_open(FRAME_A);
    frame_join(&a);
  } else {
    hold_open(FRAME_A);
    if (order == A_FIRST) {
      frame_join(&a);
    }
    hold_open(FRAME_B);
    frame_join(&b);
    if (order == TOGETHER) {
      frame_join(&a);
    }
  }
  if (a.won == b.won) {
    fail(a.won ? "both begins won one round" : "neither begin won the round");
  }
  if ((order == A_FIRST && !a.won) || (order == B_FIRST && !b.won)) {
    fail("the begin let go first did not win");
  }
  struct frame_s *w = a.won ? &a : &b;
  struct frame_s *l = a.won ? &b : &a;
  check_word(h, true, w->units + w->notices,
             "the round holds the winner's units and its notices' alone");
  check_counts(1u, 1, 1, "the winner's frame alone retired the home");
  check_listed(w->tid, h, 1u, "the winner's thread did not list the home");
  check_listed(l->tid, h, 0u, "the loser's thread listed the home");
  check_refs(h, 3, "the round's count was not taken once");
  if (arts_shared_tag(h->db->self_cb) != arts_route_window_tag(h->guid)) {
    fail("the winner's retire did not mark the home with its window tag");
  }
  for (unsigned int i = 0; i < w->notices; i++) {
    if (w->tokens[i] != arts_db_token(h->db)) {
      fail("a charge returned another token than the home's");
    }
    answer(h, w->tokens[i]);
  }
  for (uint32_t u = 0; u < w->units; u++) {
    check_gives(h, 0, "the round ended with the winner's units owed");
    arts_db_destroy_finish(h->db);
  }
  check_word(h, true, 0u, "the round's end");
  check_gives(h, 1, "the round did not end once");
  check_counts(1u, 0, 1, "the round's end");
  check_refs(h, 1, "the round's end did not drop the round's count");
  let_go(h, &pin, 1);
}

/* A begin held at the hold point after it read a word without begun, while
 * the test's frame begins, retires and ends the whole round: let go, it
 * fails, opening no second round and giving no name. */
static void begin_held_across_round(void) {
  baseline("a begin held across a whole round fails once let go");
  arts_shared_ptr_t pin;
  struct home_s *h = home_make(&pin);
  struct frame_s a = {.h = h, .units = 1u, .notices = 1u, .tid = FRAME_A};
  hold_arm(FRAME_A);
  frame_start(&a);
  hold_reached(FRAME_A);
  if (!arts_db_destroy_begin(h->db, 1u)) {
    fail("the begin beside a held one lost");
  }
  if (!arts_db_destroy_retire(h->db)) {
    fail("the retire beside a held begin did not detach the home");
  }
  arts_db_destroy_finish(h->db);
  check_word(h, true, 0u, "the round's end beside a held begin");
  check_gives(h, 1, "the round beside a held begin did not end once");
  hold_open(FRAME_A);
  frame_join(&a);
  if (a.won) {
    fail("a begin held across the round's end opened another round");
  }
  check_word(h, true, 0u, "the held begin let go after the round's end");
  check_gives(h, 1, "the held begin gave the name again");
  check_counts(1u, 0, 1, "the held begin let go after the round's end");
  check_listed(FRAME_A, h, 0u, "the held begin listed the home");
  check_refs(h, 1, "the held begin took a count");
  let_go(h, &pin, 1);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  arts_thread_info.thread_id = MAIN;
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(THREADS);
#endif
  units_and_end(1u, 0u, true, "one unit from the begin, no notice");
  units_and_end(1u, 2u, true,
                "one unit from the begin, two notices "
                "answered first");
  units_and_end(1u, 2u, false,
                "one unit from the begin, two notices "
                "answered after the frame's finish");
  units_and_end(2u, 1u, false, "two units from the begin, one notice");
  retire_unit();
  begin_while_open();
  begin_after_end();
  sweep_open_round();
  sweep_ended_round();
  finish_owes_nothing();
  slot_gone_ends_run();
#ifndef NDEBUG
  charge_before_begin();
#endif
  two_begins_held(A_FIRST, "two begins held at the hold point, A let go "
                           "first");
  two_begins_held(B_FIRST, "two begins held at the hold point, B let go "
                           "first");
  two_begins_held(TOGETHER, "two begins held at the hold point, let go "
                            "together");
  begin_held_across_round();
  g_scenario = "end";
  if (atomic_load_explicit(&g_end_points, memory_order_relaxed) < 1) {
    fail("no round's end passed its hold point between the removal and the "
         "give");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_reclaim();
#endif
  long live = atomic_load_explicit(&g_live_allocs, memory_order_relaxed);
  if (live != 0) {
    char m[96];
    snprintf(m, sizeof(m), "%ld runtime allocation(s) left", live);
    fail(m);
  }
  printf("PASS destroy_round_units\n");
  return 0;
}
