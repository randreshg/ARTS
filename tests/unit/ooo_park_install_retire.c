/* SPDX-License-Identifier: Apache-2.0
 *
 * ooo_park_install_retire — an OoO park racing the real install and retire.
 *
 * A parker pushes its node onto the slot's ooo_list and then re-reads the
 * slot's value and key; an installer
 * (install_or_get on an empty slot, or a create body's
 * arts_route_table_install_handle_into on the slot the engine handed it) stores
 * the value and then drains the list on its own handle, and a retirer
 * (arts_route_table_set_destroyed_if) clears the value and returns the key and
 * then re-drives the list.  Of a parker and an installer or retirer, either the
 * drain takes the node or the parker's re-read sees the change and drains it
 * itself, so every message is dispatched exactly once and no node is left on
 * any slot.
 *
 * Scenarios, each over many rounds on a fresh GUID:
 *
 *   A. install vs non-create parkers: PARKERS threads send a non-create
 *      message to an empty GUID while one thread installs it.  Every message
 *      runs once, against the installed object.
 *
 *   B. retire vs a create parker: the GUID holds generation 1; one thread
 *      sends a create of the GUID (parks behind generation 1) while another
 *      retires generation 1.  The create body may run more than once (an
 *      install it loses to the retire re-enters by GUID) and installs
 *      generation 2 once, into the empty slot; it never meets generation 1.
 *
 *   C. both at once: B with PARKERS non-create messages also in flight.
 *      Every message runs once, against generation 1 or generation 2.
 *
 *   D. holders acting on a held handle while it is retired: C, but each
 *      parker holds a reference on generation 1 and sends its message with
 *      arts_ooo_dispatch_on.  A message whose handle is still live runs on
 *      generation 1 inline; one whose handle a retire has cleared takes its
 *      GUID's path and runs on generation 2.  Every message runs once.
 *
 * After each round no node is parked on any slot of any table, and each
 * generation's deleter runs once when it is retired.
 *
 * Each scenario has two outcomes: a parked node is run by the installer's or
 * retirer's drain or by a parker's own drain (A to C); a held message runs on
 * the held handle or by its GUID (D).  Free rounds release the racing threads
 * together, each delayed by a random spin, with a random spin between every
 * park and its re-read; which outcomes they meet depends on the scheduling,
 * and they judge whichever they meet.  Steered rounds, run first on one
 * thread, make each outcome happen: the other side acts just before the last
 * parker's push or just after it (D: before the retire or after it), and the
 * round requires exactly the outcome that order gives.  So a green run has
 * judged both outcomes of each pairing.
 *
 * No runtime: guid.c, route_table.c, shared.c and ooo.c are #include'd; the
 * handlers are counting stubs.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 1;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(rc ? rc : 70);
}
/* A steered round's action for the point between a parker's load of the slot
 * and its push: the engine allocates the node there.  One-shot, per thread. */
static __thread void (*t_before_push)(void);
/* And for the point between its push and its re-read. */
static __thread void (*t_after_push)(void);
static void run_once(void (**action)(void)) {
  void (*f)(void) = *action;
  if (f != NULL) {
    *action = NULL;
    f();
  }
}
void *arts_malloc(size_t s) {
  run_once(&t_before_push);
  return malloc(s);
}
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    abort();
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }
#ifdef ARTS_DEBUG_INJECTION
/* route_table.c's windows are scheduling-fuzz points in an injection tree. */
void arts_sched_fuzz_point(void) {}
#endif

/* Per-thread xorshift; each thread seeds its own. */
static __thread uint64_t t_rng;
static uint32_t rnd(void) {
  uint64_t x = t_rng;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  t_rng = x;
  return (uint32_t)(x >> 32);
}
static void spin(uint32_t n) {
  for (volatile uint32_t i = 0; i < n; i++) {
  }
}

/* Set by OOO_AFTER_PARK: this thread has parked a node this round. */
static __thread int t_parked;
static _Atomic(uint64_t) g_parks;
static void after_park(void) {
  t_parked = 1;
  atomic_fetch_add_explicit(&g_parks, 1, memory_order_relaxed);
  if (rnd() & 1u) {
    spin(rnd() & 255u);
  }
  run_once(&t_after_push);
}
#define OOO_AFTER_PARK(slot) ((void)(slot), after_park())

#include "../../libs/src/core/gas/guid.c"
#include "../../libs/src/core/gas/route_table.c"
#include "../../libs/src/core/ooo.c"
#include "../../libs/src/core/utils/shared.c"

/* The running EDT, read by the engine's Debug force-defer check: none. */
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;

#include "counter_stubs.h"
#include "route_install_test.h"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

/* ── Round state: written by main between the two barriers of a round ──── */
static arts_guid_t g_guid;
static int *g_gen1; /* the object installed before the round (B, C) */
static int *g_gen2; /* the object the round installs */
static _Atomic(int) g_errors;
static _Atomic(uint64_t) g_dispatched; /* non-create messages run */
static _Atomic(uint64_t) g_creates;    /* create bodies that installed */
static _Atomic(int) g_deletes;

/* Who ran a parker's message: the installing or retiring side's drain, or
 * a parker that had parked (its own rescue drain).  The parker's message is
 * the non-create one in A and C (whose create body installs, so its drain is
 * the installing side's) and the create in B. */
enum role { ROLE_PARKER, ROLE_INSTALLER, ROLE_RETIRER, ROLE_CREATOR };
enum scenario { SC_A, SC_B, SC_C, SC_D, SC_STOP };
static enum scenario g_scenario; /* written by main between barriers */
static __thread enum role t_role;
static _Atomic(uint64_t) g_by_drainer;
static _Atomic(uint64_t) g_by_rescue;
/* D: messages that ran on the held generation 1, and on generation 2 by
 * their GUID's path. */
static _Atomic(uint64_t) g_on_handle;
static _Atomic(uint64_t) g_by_guid;

static void error(const char *what) {
  if (atomic_fetch_add_explicit(&g_errors, 1, memory_order_relaxed) == 0) {
    (void)fprintf(stderr, "FAIL ooo_park_install_retire: %s\n", what);
  }
}

static void note_dispatcher(bool is_create) {
  bool parker_side =
      g_scenario == SC_B ? t_role == ROLE_CREATOR : t_role == ROLE_PARKER;
  if (is_create != (g_scenario == SC_B)) {
    return;
  }
  if (!parker_side) {
    atomic_fetch_add_explicit(&g_by_drainer, 1, memory_order_relaxed);
  } else if (t_parked) {
    atomic_fetch_add_explicit(&g_by_rescue, 1, memory_order_relaxed);
  }
}

static void test_deleter(void *obj) {
  atomic_fetch_add_explicit(&g_deletes, 1, memory_order_relaxed);
  free(obj);
}

static void noncreate(void *item, void *args) {
  (void)args;
  if (item == NULL || (item != g_gen1 && item != g_gen2)) {
    error("a message ran against an object that is not its GUID's");
  }
  if (g_scenario == SC_D) {
    atomic_fetch_add_explicit(item == g_gen1 ? &g_on_handle : &g_by_guid, 1,
                              memory_order_relaxed);
  }
  note_dispatcher(false);
  atomic_fetch_add_explicit(&g_dispatched, 1, memory_order_relaxed);
}

static void unexpected(void *item, void *args) {
  (void)item;
  (void)args;
  error("a handler of a kind the test never sends ran");
}

/* The create body: installs generation 2 into the slot the engine handed it,
 * as a real create's body does.  The engine saw the slot empty and keyed by
 * the GUID, but a retire can take the slot between its key check and its
 * value load, so the install can lose; the body then re-enters the engine by
 * GUID, which resolves the slot again. */
void arts_handler_event_create(void *item, void *args) {
  arts_route_item_t *slot = (arts_route_item_t *)item;
  if (slot == NULL) {
    error("a create body was handed no slot");
    return;
  }
  arts_shared_ptr_t cb =
      arts_route_table_make_handle(g_gen2, g_guid, ARTS_GUID_EVENT);
  arts_shared_ptr_t pin = arts_shared_copy(cb);
  bool installed = arts_route_table_install_handle_into(slot, cb, g_guid);
  arts_shared_release(&pin);
  if (!installed) {
    /* The engine hands the slot over only after generation 1's value
     * exchange, so a lost install never finds generation 1 there. */
    arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
    bool gen1 = h != NULL && g_gen1 != NULL && arts_shared_get(h) == g_gen1;
    arts_shared_release(&h);
    if (gen1) {
      error("a create body was handed a slot still holding generation 1");
    }
    arts_shared_abandon(&cb);
    arts_ooo_dispatch_or_defer_guid(g_guid, OOO_EVENT_CREATE, args,
                                    sizeof(uint64_t));
    return;
  }
  note_dispatcher(true);
  atomic_fetch_add_explicit(&g_creates, 1, memory_order_relaxed);
}

void arts_handler_event_satisfy_slot(void *i, void *a) { noncreate(i, a); }

void arts_handler_edt_create(void *i, void *a) { unexpected(i, a); }
void arts_handler_edt_satisfy_slot(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_add_dependence(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_try_dependence(void *i, void *a) { unexpected(i, a); }
void arts_handler_edt_destroy(void *i, void *a) { unexpected(i, a); }
void arts_handler_event_destroy(void *i, void *a) { unexpected(i, a); }
void arts_handler_db_packet(void *i, void *a) { unexpected(i, a); }
void arts_handler_db_read(void *i, void *a) { unexpected(i, a); }
void arts_db_acquire_refire(void *i, void *a) { unexpected(i, a); }
void arts_handler_db_destroy(void *i, void *a) { unexpected(i, a); }
void arts_handler_db_move_land(void *i, void *a) { unexpected(i, a); }
void arts_db_read_gone(const struct arts_msg_header_s *packet) {
  unexpected(NULL, (void *)packet);
}

#ifndef __has_feature
#define __has_feature(x) 0
#endif
/* ThreadSanitizer serializes the spinning threads' accesses, so a round there
 * costs far more; fewer rounds keep the test within its time budget. */
#if defined(__SANITIZE_THREAD__) || __has_feature(thread_sanitizer)
#define ROUND_SCALE 1
#else
#define ROUND_SCALE 10
#endif

/* ── Round barrier: main and every worker pass it twice per round ──────── */
#define PARKERS 6
#define WORKERS                                                                \
  (PARKERS + 2) /* parkers, then the installer/retirer, then                   \
                   the creator */
static _Atomic(unsigned) g_arrived;
static _Atomic(unsigned) g_phase;
/* A waiter spins, so the threads of a round leave it close together, and
 * yields once the wait outlasts that: on a host with fewer free CPUs than
 * threads the thread waited for needs one. */
#define BARRIER_SPINS 4096u
static void barrier(void) {
  unsigned phase = atomic_load_explicit(&g_phase, memory_order_acquire);
  if (atomic_fetch_add_explicit(&g_arrived, 1, memory_order_acq_rel) ==
      WORKERS) {
    atomic_store_explicit(&g_arrived, 0, memory_order_relaxed);
    atomic_store_explicit(&g_phase, phase + 1, memory_order_release);
    return;
  }
  for (unsigned int n = 0;
       atomic_load_explicit(&g_phase, memory_order_acquire) == phase; n++) {
    if (n >= BARRIER_SPINS) {
      (void)sched_yield();
    }
  }
}

/* D: each parker's reference on generation 1, taken before the round. */
static arts_shared_ptr_t g_held[PARKERS];

static void send_noncreate(int id) {
  uint64_t args = 0;
  if (g_scenario == SC_D) {
    arts_ooo_dispatch_on(g_held[id], OOO_EVENT_SATISFY_SLOT, g_guid, &args,
                         sizeof(args));
    return;
  }
  arts_ooo_dispatch_or_defer_guid(g_guid, OOO_EVENT_SATISFY_SLOT, &args,
                                  sizeof(args));
}

static void act_install(void) {
  t_role = ROLE_INSTALLER;
  arts_shared_ptr_t cb =
      arts_route_table_make_handle(g_gen2, g_guid, ARTS_GUID_EVENT);
  arts_shared_ptr_t pin = arts_shared_copy(cb);
  if (!install_if_absent(cb, g_guid)) {
    arts_shared_release(&pin);
    arts_shared_abandon(&cb);
    error("the install found the empty GUID occupied");
  }
  arts_shared_release(&pin);
}

static void act_retire(void) {
  t_role = ROLE_RETIRER;
  arts_shared_ptr_t h1 = arts_route_table_lookup(g_guid);
  if (h1 == NULL || arts_shared_get(h1) != g_gen1 ||
      !arts_route_table_set_destroyed_if(g_guid, h1)) {
    error("the retire of generation 1 did not take it");
  }
  arts_shared_release(&h1);
}

static void act_create(void) {
  t_role = ROLE_CREATOR;
  uint64_t args = 0;
  arts_ooo_dispatch_or_defer_guid(g_guid, OOO_EVENT_CREATE, &args,
                                  sizeof(args));
}

static void *worker(void *vp) {
  int id = (int)(intptr_t)vp;
  t_rng = 0x9E3779B97F4A7C15ull * (uint64_t)(id + 1);
  for (;;) {
    barrier();
    enum scenario sc = g_scenario;
    if (sc == SC_STOP) {
      return NULL;
    }
    t_parked = 0;
    spin(rnd() & 511u);
    if (id < PARKERS) {
      t_role = ROLE_PARKER;
      if (sc != SC_B) {
        send_noncreate(id);
      }
    } else if (id == PARKERS) {
      if (sc == SC_A) {
        act_install();
      } else {
        act_retire();
      }
    } else if (sc != SC_A) {
      act_create();
    }
    barrier();
  }
}

static unsigned int parked_anywhere(void) {
  return arts_route_table_parked_count(arts_node_info.route_table[0]);
}

/* Node init of a one-thread rank as the runtime runs it (only the main
 * thread mints), its key counters and its route tables. */
static void rt_init(void) {
  arts_thread_info.thread_id = 0;
  arts_node_info.total_thread_count = 1;
  arts_node_info.keys = (uint64_t **)calloc(1, sizeof(uint64_t *));
  arts_guid_node_geometry_init();
  arts_guid_key_generator_init();
  arts_route_table_node_init(1024, 10);
}

/* Retires whatever `g_guid` publishes and checks it is `want`. */
static int retire_current(const int *want) {
  arts_shared_ptr_t h = arts_route_table_lookup(g_guid);
  int ok = h != NULL && arts_shared_get(h) == want &&
           arts_route_table_set_destroyed_if(g_guid, h);
  arts_shared_release(&h);
  return ok;
}

typedef struct {
  uint64_t parks, by_drainer, by_rescue, on_handle, by_guid;
} tally_t;

/* A fresh GUID, generation 1 installed on it where the scenario has one. */
static int round_setup(enum scenario sc, const char *name) {
  g_guid = arts_guid_reserve(ARTS_GUID_EVENT, 0);
  g_gen1 = NULL;
  g_gen2 = (int *)malloc(sizeof(int));
  *g_gen2 = 2;
  atomic_store_explicit(&g_dispatched, 0, memory_order_relaxed);
  atomic_store_explicit(&g_creates, 0, memory_order_relaxed);
  atomic_store_explicit(&g_deletes, 0, memory_order_relaxed);
  if (sc != SC_A) {
    g_gen1 = (int *)malloc(sizeof(int));
    *g_gen1 = 1;
    arts_shared_ptr_t cb =
        arts_route_table_make_handle(g_gen1, g_guid, ARTS_GUID_EVENT);
    arts_shared_ptr_t pin = arts_shared_copy(cb);
    if (!install_if_absent(cb, g_guid)) {
      arts_shared_release(&pin);
      arts_shared_abandon(&cb);
      (void)fprintf(stderr, "FAIL %s: setup install\n", name);
      return 1;
    }
    if (sc == SC_D) {
      for (int i = 0; i < PARKERS; i++) {
        g_held[i] = arts_shared_copy(pin);
      }
    }
    arts_shared_release(&pin);
  }
  g_scenario = sc;
  return 0;
}

/* What a finished round must hold, whichever way it went. */
static int round_check(enum scenario sc, int r, const char *name) {
  uint64_t want_msgs = sc == SC_B ? 0u : (uint64_t)PARKERS;
  uint64_t want_creates = sc == SC_A ? 0u : 1u;
  uint64_t msgs = atomic_load_explicit(&g_dispatched, memory_order_relaxed);
  uint64_t creates = atomic_load_explicit(&g_creates, memory_order_relaxed);
  unsigned int parked = parked_anywhere();
  if (msgs != want_msgs || creates != want_creates || parked != 0u) {
    (void)fprintf(stderr,
                  "FAIL %s round %d: %" PRIu64 " messages run (want %" PRIu64
                  "), %" PRIu64 " creates installed (want %" PRIu64
                  "), %u nodes left parked\n",
                  name, r, msgs, want_msgs, creates, want_creates, parked);
    return 1;
  }
  if (atomic_load_explicit(&g_errors, memory_order_relaxed) != 0) {
    return 1;
  }
  if (sc == SC_D) {
    for (int i = 0; i < PARKERS; i++) {
      arts_shared_release(&g_held[i]);
    }
  }
  if (!retire_current(g_gen2)) {
    (void)fprintf(stderr, "FAIL %s round %d: generation 2 not installed\n",
                  name, r);
    return 1;
  }
  int want_deletes = sc == SC_A ? 1 : 2;
  if (atomic_load_explicit(&g_deletes, memory_order_relaxed) != want_deletes) {
    (void)fprintf(stderr, "FAIL %s round %d: %d deletes (want %d)\n", name, r,
                  atomic_load_explicit(&g_deletes, memory_order_relaxed),
                  want_deletes);
    return 1;
  }
  return 0;
}

typedef void (*action_t)(void);

static void steered_create(void) {
  act_create();
  t_role = ROLE_PARKER;
}

static void steered_install(void) {
  act_install();
  t_role = ROLE_PARKER;
}

static void steered_retire(void) {
  act_retire();
  t_role = ROLE_CREATOR;
}

static void steered_send(int id) {
  t_role = ROLE_PARKER;
  t_parked = 0;
  send_noncreate(id);
}

/* One round of `sc` on this thread alone, in the order that gives the outcome
 * `second`: false, the installer or retirer's drain runs the last parked node
 * (D: every message runs on the held handle); true, its parker's own drain
 * does (D: every message runs by its GUID). */
static void steer(enum scenario sc, bool second) {
  if (sc == SC_B) {
    t_role = ROLE_CREATOR;
    t_parked = 0;
    action_t *point = second ? &t_before_push : &t_after_push;
    *point = steered_retire;
    act_create(); /* parks behind generation 1 */
    return;
  }
  if (sc == SC_D) {
    if (second) {
      act_retire();
    }
    for (int i = 0; i < PARKERS; i++) {
      steered_send(i);
    }
    if (!second) {
      act_retire();
    }
    act_create();
    return;
  }
  if (sc == SC_C) {
    act_retire();
  }
  for (int i = 0; i < PARKERS; i++) {
    if (i == PARKERS - 1) {
      action_t *point = second ? &t_before_push : &t_after_push;
      *point = sc == SC_A ? steered_install : steered_create;
    }
    steered_send(i);
  }
}

/* The steered rounds of each outcome. */
#define STEERED_ROUNDS 100

/* Each steered round must give exactly its outcome. */
static int run_steered(enum scenario sc, const char *name) {
  for (int r = 0; r < 2 * STEERED_ROUNDS; r++) {
    bool second = (r & 1) != 0;
    if (round_setup(sc, name) != 0) {
      return 1;
    }
    _Atomic(uint64_t) *first_count = sc == SC_D ? &g_on_handle : &g_by_drainer;
    _Atomic(uint64_t) *second_count = sc == SC_D ? &g_by_guid : &g_by_rescue;
    uint64_t first0 = atomic_load_explicit(first_count, memory_order_relaxed);
    uint64_t second0 = atomic_load_explicit(second_count, memory_order_relaxed);
    steer(sc, second);
    bool unreached = t_before_push != NULL || t_after_push != NULL;
    t_before_push = NULL;
    t_after_push = NULL;
    uint64_t got1 =
        atomic_load_explicit(first_count, memory_order_relaxed) - first0;
    uint64_t got2 =
        atomic_load_explicit(second_count, memory_order_relaxed) - second0;
    uint64_t want1, want2;
    if (sc == SC_D) {
      want1 = second ? 0u : PARKERS;
      want2 = second ? PARKERS : 0u;
    } else {
      uint64_t nodes = sc == SC_B ? 1u : PARKERS;
      want2 = second ? 1u : 0u;
      want1 = nodes - want2;
    }
    if (round_check(sc, r, name) != 0) {
      (void)fprintf(stderr, "FAIL %s: that was a steered round\n", name);
      return 1;
    }
    if (unreached || got1 != want1 || got2 != want2) {
      (void)fprintf(stderr,
                    "FAIL %s steered round %d: outcomes %" PRIu64 "/%" PRIu64
                    " (want %" PRIu64 "/%" PRIu64 ")%s\n",
                    name, r, got1, got2, want1, want2,
                    unreached ? ", the parker never reached its point" : "");
      return 1;
    }
  }
  return 0;
}

static int run(enum scenario sc, int rounds, const char *name, tally_t *t) {
  atomic_store_explicit(&g_parks, 0, memory_order_relaxed);
  atomic_store_explicit(&g_by_drainer, 0, memory_order_relaxed);
  atomic_store_explicit(&g_by_rescue, 0, memory_order_relaxed);
  atomic_store_explicit(&g_on_handle, 0, memory_order_relaxed);
  atomic_store_explicit(&g_by_guid, 0, memory_order_relaxed);
  if (run_steered(sc, name) != 0) {
    return 1;
  }
  for (int r = 0; r < rounds; r++) {
    if (round_setup(sc, name) != 0) {
      return 1;
    }
    barrier(); /* start */
    barrier(); /* every worker done */
    if (round_check(sc, r, name) != 0) {
      return 1;
    }
  }
  t->parks = atomic_load_explicit(&g_parks, memory_order_relaxed);
  t->by_drainer = atomic_load_explicit(&g_by_drainer, memory_order_relaxed);
  t->by_rescue = atomic_load_explicit(&g_by_rescue, memory_order_relaxed);
  t->on_handle = atomic_load_explicit(&g_on_handle, memory_order_relaxed);
  t->by_guid = atomic_load_explicit(&g_by_guid, memory_order_relaxed);
  if (sc == SC_D) {
    if (t->on_handle == 0u || t->by_guid == 0u) {
      (void)fprintf(stderr,
                    "FAIL %s: not both outcomes exercised (%" PRIu64
                    " on the held handle, %" PRIu64 " by the GUID)\n",
                    name, t->on_handle, t->by_guid);
      return 1;
    }
    return 0;
  }
  if (t->by_drainer == 0u || t->by_rescue == 0u) {
    (void)fprintf(stderr,
                  "FAIL %s: not both outcomes exercised (%" PRIu64
                  " parks, %" PRIu64 " run by the drain, %" PRIu64
                  " by a parker's own drain)\n",
                  name, t->parks, t->by_drainer, t->by_rescue);
    return 1;
  }
  return 0;
}

int main(void) {
  rt_init();
  arts_route_table_register_deleter(ARTS_GUID_EVENT, test_deleter);
  pthread_t tid[WORKERS];
  for (int i = 0; i < WORKERS; i++) {
    if (pthread_create(&tid[i], NULL, worker, (void *)(intptr_t)i) != 0) {
      (void)fprintf(stderr, "FAIL: pthread_create %d\n", i);
      return 1;
    }
  }
  tally_t a, b, c, d;
  int rc = run(SC_A, 2000 * ROUND_SCALE, "A install-vs-park", &a) ||
           run(SC_B, 4000 * ROUND_SCALE, "B retire-vs-create-park", &b) ||
           run(SC_C, 2000 * ROUND_SCALE, "C retire-create-vs-parks", &c) ||
           run(SC_D, 2000 * ROUND_SCALE, "D dispatch-on-vs-retire", &d);
  if (rc != 0) {
    _exit(1); /* workers wait at a barrier main never reaches */
  }
  g_scenario = SC_STOP;
  barrier();
  for (int i = 0; i < WORKERS; i++) {
    pthread_join(tid[i], NULL);
  }
  free(arts_node_info.keys[0]);
  free(arts_node_info.keys);
  arts_node_info.keys = NULL;
  printf("PASS ooo_park_install_retire: A %" PRIu64 " parks (%" PRIu64
         " by the install's drain, %" PRIu64 " by a rescue), B %" PRIu64
         " (%" PRIu64 " by the retire's re-drive, %" PRIu64
         " by a rescue), C %" PRIu64 " (%" PRIu64 ", %" PRIu64 "), D %" PRIu64
         " on the held handle, %" PRIu64 " by the GUID\n",
         a.parks, a.by_drainer, a.by_rescue, b.parks, b.by_drainer, b.by_rescue,
         c.parks, c.by_drainer, c.by_rescue, d.on_handle, d.by_guid);
  return 0;
}
