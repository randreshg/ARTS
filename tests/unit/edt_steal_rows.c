/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_rows — what a runtime thread writes about itself for EDT stealing
 * and what the rank reads from it (arts/edt_steal.h), whitebox.
 *
 * Usage: edt_steal_rows <on|off>
 *
 * on: the key edt_steal set, two ranks, one worker on rank 0 and two on rank
 * 1.  On rank 0 main_edt's body counts in no sum.  On rank 1 a conductor, a
 * body on worker 0, drives worker 1 and reads its row:
 *   states       idle, in a body, over many bodies with no idle pass between,
 *                over a delivery an idle worker makes;
 *   the HARM     the conductor plays the body of a gift.  EDTs that rank 0 made
 *                for rank 1 wait for one satisfaction each, which the
 *                conductor makes: so it is the thread that queues them, at a
 *                moment of its choice.  Worker 1 is in a body, or held by the
 *                hook just after it marked itself idle: it is free then, and
 *                takes nothing.  In one case it takes an EDT while the
 *                conductor judges the next, held between the workers' marks
 *                and the deques' lengths;
 *   begin_order  worker 1 held between the marks of a gift and its count.
 * off: the key unset: no thread of either rank has a row.
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/edt.h"
#include "arts/edt_steal.h"
#include "arts/event.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/utils/malloc.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MS 1000000ull
#define WAIT_NS (10000ull * MS)
#define TIGHT 1000u
#define SOME 5u
/* The bodies that hold worker 1 before the first of idle_worker_1. */
#define HOLDS_BEFORE_IDLE 2u

static void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: edt_steal_rows: rank %u: %s: %llu, want %llu\n",
              arts_get_current_rank(), what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}

static void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}

/* The word reaches `least`.  Once a wait has failed the later ones give up at
 * once, so that a failure ends the run. */
static bool reaches(_Atomic(uint64_t) *word, uint64_t least, const char *what) {
  const uint64_t begin = arts_get_time_stamp();
  while (atomic_load_explicit(word, memory_order_acquire) < least) {
    if (arts_test_status() != 0 || arts_get_time_stamp() - begin > WAIT_NS) {
      fail(what, atomic_load_explicit(word, memory_order_relaxed), least);
      return false;
    }
  }
  return true;
}

static void pass_time(uint64_t ns) {
  const uint64_t begin = arts_get_time_stamp();
  while (arts_get_time_stamp() - begin < ns) {
  }
}

static uint64_t load(_Atomic(uint64_t) *word) {
  return atomic_load_explicit(word, memory_order_relaxed);
}

static void add_one(_Atomic(uint64_t) *word) {
  atomic_fetch_add_explicit(word, 1u, memory_order_acq_rel);
}

/* The row of a thread of this rank. */
static struct arts_steal_row_s *row_of(unsigned int thread) {
  return arts_thread_info.steal_row - arts_thread_info.thread_id + thread;
}

/* The calling worker, in a body, writes what it writes as another one with
 * these bits begins, which has no kind and names no worker. */
static void begin_as(uint8_t move) {
  struct arts_edt_s edt;
  memset(&edt, 0, sizeof(edt));
  edt.move = move;
  arts_steal_busy(&edt);
}

static uint64_t harms(void) {
  uint64_t sum = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    sum += load(&row_of(t)->harms);
  }
  return sum;
}

/* ---- the hook: worker 1 of rank 1 ---- */

/* Held at its n-th idle mark from the arming of n until n is let go. */
static _Atomic(uint64_t) g_idle_armed;
static _Atomic(uint64_t) g_idle_held;
static _Atomic(uint64_t) g_idle_let_go;
static _Atomic(uint64_t) g_mark_armed;
static _Atomic(uint64_t) g_mark_held;
static _Atomic(uint64_t) g_mark_let_go;
/* The number of the idle hold that worker 0 ends as it next judges an EDT, the
 * marks read and the lengths not; 0: none. */
static _Atomic(uint64_t) g_judge_lets_go;
static _Atomic(uint64_t) g_taken;

#ifdef ARTS_DEBUG_INJECTION
static void hold(_Atomic(uint64_t) *armed, _Atomic(uint64_t) *held,
                 _Atomic(uint64_t) *let_go) {
  const uint64_t n = atomic_load_explicit(armed, memory_order_acquire);
  if (n > load(let_go)) {
    atomic_store_explicit(held, n, memory_order_release);
    (void)reaches(let_go, n, "a held worker was not let go");
  }
}

static void row_hook(unsigned int point) {
  if (arts_global_rank_id != 1u) {
    return;
  }
  const unsigned int me = arts_thread_info.thread_id;
  if (point == ARTS_STEAL_ROW_JUDGED) {
    const uint64_t n = me == 0u ? load(&g_judge_lets_go) : 0u;
    if (n != 0u) {
      atomic_store_explicit(&g_judge_lets_go, 0u, memory_order_relaxed);
      atomic_store_explicit(&g_idle_let_go, n, memory_order_release);
      (void)reaches(&g_taken, 1u, "worker 1 took no EDT");
    }
  } else if (me == 1u && point == ARTS_STEAL_ROW_IDLE) {
    hold(&g_idle_armed, &g_idle_held, &g_idle_let_go);
  } else if (me == 1u) {
    hold(&g_mark_armed, &g_mark_held, &g_mark_let_go);
  }
}
#endif

/* ---- bodies of rank 1 ---- */

enum {
  AWAY_CLOSED,
  AWAY_BUSY,
  AWAY_FREE,
  AWAY_TWO_A,
  AWAY_TWO_B,
  AWAY_TAKEN,
  AWAY_BEHIND,
  AWAY_NAMES_GIFT,
  AWAY_NAMES_IDLE,
  AWAY_COUNT
};

static _Atomic(uint64_t) g_ran;

/* An EDT that only runs, once. */
static void counted(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  add_one(&g_ran);
}

static _Atomic(uint64_t) g_holding;
static _Atomic(uint64_t) g_let_go;
static uint64_t g_first_word; /* published by g_holding */

/* A body on worker 1 that lasts until it is let go. */
static void holding(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  g_first_word = load(&arts_thread_info.steal_row->busy);
  atomic_store_explicit(&g_holding, paramv[0], memory_order_release);
  (void)reaches(&g_let_go, paramv[0], "a body was not let go");
}

static _Atomic(uint64_t) g_taken_let_go;

/* The EDT that worker 1 takes under the conductor's judgement of another. */
static void taken(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_taken, 1u, memory_order_release);
  (void)reaches(&g_taken_let_go, 1u, "a taken EDT was not let go");
  add_one(&g_ran);
}

/* One of many bodies with no idle pass between them. */
static void tight(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (load(&arts_thread_info.steal_row->busy) != g_first_word) {
    fail("the busy word moved between bodies", 1u, 0u);
  }
  add_one(&g_ran);
}

static void timed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  expect("idle since, in a body", load(&row->idle_since), 0u);
  expect("marked, in a body", arts_steal_busy_marked(load(&row->busy)), 1u);
  const uint64_t begin = arts_get_time_stamp();
  const uint64_t before = arts_steal_busy_at(load(&row->busy), begin);
  pass_time(5u * MS);
  const uint64_t end = arts_get_time_stamp();
  const uint64_t grown = arts_steal_busy_at(load(&row->busy), end) - before;
  if (grown + MS < end - begin || grown > end - begin + MS) {
    fail("the busy time over a stretch of a body", grown, end - begin);
  }
  add_one(&g_ran);
}

static arts_guid_t here(arts_edt_t body, unsigned int worker, uint32_t depc,
                        uint64_t param, arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = ARTS_HINT_CURRENT_RANK;
  h.completion_event = completion;
  if (worker != UINT32_MAX) {
    h.worker = worker;
  }
  return arts_edt_create(body, 1, &param, depc, NULL, &h);
}

static void satisfy(arts_guid_t edt) {
  arts_edt_satisfy_slot(edt, 0, NULL_GUID, DB_MODE_SCALAR);
}

/* Worker 1 has run what it was given after `from` and found nothing more. */
static uint64_t idle_after(uint64_t from) {
  _Atomic(uint64_t) *since = &row_of(1)->idle_since;
  (void)reaches(since, from, "worker 1 is not idle");
  return load(since);
}

static void hold_worker_1(uint64_t n) {
  (void)here(holding, 1u, 0, n, NULL_GUID);
  (void)reaches(&g_holding, n, "worker 1 began no body");
}

static void let_worker_1_go(uint64_t n) {
  atomic_store_explicit(&g_let_go, n, memory_order_release);
}

/* Worker 1, let go, runs all that waits, until g_ran is `ran`, and is then held
 * at an idle mark, its n-th hold.  A pass looks into one other deque alone, so
 * an idle mark by itself does not say that nothing waits: the deques are empty
 * first, and a body comes before the mark. */
static void idle_worker_1(uint64_t n, uint64_t ran) {
  atomic_store_explicit(&g_idle_let_go, n - 1u, memory_order_release);
  (void)reaches(&g_ran, ran, "bodies run");
  hold_worker_1(HOLDS_BEFORE_IDLE + n);
  atomic_store_explicit(&g_idle_armed, n, memory_order_release);
  let_worker_1_go(HOLDS_BEFORE_IDLE + n);
  (void)reaches(&g_idle_held, n, "worker 1 did not become idle");
}

/* ---- the conductor's cases ---- */

static void states(arts_guid_t done) {
  struct arts_steal_row_s *row = row_of(1);
  (void)idle_after(1u);
  const uint64_t still = load(&row->busy);
  expect("marked, without work", arts_steal_busy_marked(still), 0u);
  pass_time(2u * MS);
  expect("the busy word, without work", load(&row->busy), still);

  uint64_t from = arts_get_time_stamp();
  (void)here(timed, 1u, 0, 0, NULL_GUID);
  (void)reaches(&g_ran, 1u, "worker 1 ran no body");
  (void)idle_after(from);

  const uint64_t bodies = load(&row->bodies);
  from = arts_get_time_stamp();
  for (unsigned int i = 0; i < SOME; i++) {
    (void)here(counted, 1u, 0, 0, NULL_GUID);
  }
  (void)reaches(&row->bodies, bodies + SOME, "bodies ended");
  (void)reaches(&g_ran, 1u + SOME, "bodies run");
  (void)idle_after(from);
  expect("bodies ended", load(&row->bodies), bodies + SOME);

  from = arts_get_time_stamp();
  hold_worker_1(1u);
  for (unsigned int i = 0; i < TIGHT; i++) {
    (void)here(tight, 1u, 0, 0, NULL_GUID);
  }
  let_worker_1_go(1u);
  (void)reaches(&g_ran, 1u + SOME + TIGHT, "bodies run back to back");
  const uint64_t idle = idle_after(from);

  /* A delivery on this thread's offer, as a fire in progress leaves it, to an
   * EDT that worker 1 may not run: it ends its idle time and starts another. */
  const uint64_t busy = load(&row->busy);
  struct arts_event_dep_s *d =
      (struct arts_event_dep_s *)arts_malloc(sizeof(*d));
  d->data = NULL_GUID;
  d->target = here(counted, 0u, 1, 0, done);
  d->slot = 0u;
  d->mode = DB_MODE_SCALAR;
  arts_gated_mpsc_push(&arts_node_info.offer[arts_thread_info.thread_id],
                       &d->link);
  atomic_fetch_add_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
  (void)idle_after(idle + 1u);
  atomic_fetch_sub_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
  const uint64_t after = load(&row->busy);
  expect("marked, after a delivery", arts_steal_busy_marked(after), 0u);
  if (after <= busy) {
    fail("the busy time of a delivery", after, busy + 2u);
  }
}

static void harm_cases(const uint64_t *away) {
  /* This body plays a gift's. */
  begin_as(ARTS_EDT_MOVE_GIVEN);
  struct arts_steal_row_s *own = arts_thread_info.steal_row;
  const uint64_t number = load(&own->gift_number);
  expect("the number of the worker's gift", number, load(&own->gifts_begun));
  hold_worker_1(2u);
  const uint64_t ran = load(&g_ran);

  uint64_t h = harms();
  satisfy(away[AWAY_CLOSED]);
  expect("closed: HARMs", harms() - h, 0u);

  arts_steal_gift_opens();
  h = harms();
  satisfy(away[AWAY_BUSY]);
  expect("busy: HARMs", harms() - h, 1u);

  h = harms();
  (void)here(counted, UINT32_MAX, 0, 0, NULL_GUID);
  expect("own: HARMs", harms() - h, 0u);

  let_worker_1_go(2u);
  idle_worker_1(1u, ran + 3u);
  h = harms();
  satisfy(away[AWAY_FREE]);
  expect("free: HARMs", harms() - h, 0u);

  idle_worker_1(2u, ran + 4u);
  h = harms();
  satisfy(away[AWAY_TWO_A]);
  satisfy(away[AWAY_TWO_B]);
  expect("two_for_one: HARMs", harms() - h, 1u);

  /* The marks still say that worker 1 is idle as it takes the first EDT; the
   * lengths then hold the second alone. */
  idle_worker_1(3u, ran + 6u);
  h = harms();
  satisfy(away[AWAY_TAKEN]);
  expect("taken_between, the first: HARMs", harms() - h, 0u);
  atomic_store_explicit(&g_judge_lets_go, 3u, memory_order_relaxed);
  satisfy(away[AWAY_BEHIND]);
  expect("taken_between: HARMs", harms() - h, 1u);
  atomic_store_explicit(&g_taken_let_go, 1u, memory_order_release);

  idle_worker_1(4u, ran + 8u);
  h = harms();
  satisfy(away[AWAY_NAMES_GIFT]);
  expect("named, the gift's worker: HARMs", harms() - h, 1u);
  h = harms();
  satisfy(away[AWAY_NAMES_IDLE]);
  expect("named, the idle worker: HARMs", harms() - h, 0u);

  const uint64_t from = arts_get_time_stamp();
  atomic_store_explicit(&g_idle_let_go, 4u, memory_order_release);
  (void)reaches(&g_ran, ran + 9u, "the EDT that names worker 1");
  (void)idle_after(from);
}

static void begin_order(void) {
  struct arts_steal_seen_s w[2];
  memset(w, 0, sizeof(w));
  arts_steal_look(w, arts_get_time_stamp(), true);
  const uint64_t begun = w[1].begun;
  expect("this worker's gifts begun", w[0].begun, 1u);
  expect("this worker's gift runs", arts_steal_gift_runs(&w[0]), 1u);
  expect("worker 1's gift runs, before any", arts_steal_gift_runs(&w[1]), 0u);
  expect("worker 1's bodies as a look reads them", w[1].bodies,
         load(&row_of(1)->bodies));

  /* An EDT made here carries no mark of a gift, so one that waits is given it.
   * Its second slot makes the room that a given EDT has behind its slots, and
   * is then no slot any more.  Worker 1 alone is free for it. */
  const uint64_t ran = load(&g_ran);
  const arts_guid_t given = here(counted, UINT32_MAX, 2, 0, NULL_GUID);
  arts_edt_satisfy_slot(given, 1, NULL_GUID, DB_MODE_SCALAR);
  arts_shared_ptr_t pin = arts_route_table_lookup_edt(given);
  struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(pin);
#if ARTS_STEAL_STAMPED
  static_assert(sizeof(arts_edt_dep_t) >= ARTS_STEAL_STAMPS_SIZE,
                "a slot holds what lies behind a given EDT's");
#endif
  edt->depc = 1u;
  edt->move |= ARTS_EDT_MOVE_GIVEN;
  arts_steal_gift_arrives(edt);
  arts_shared_release(&pin);

  atomic_store_explicit(&g_mark_armed, 1u, memory_order_release);
  const uint64_t from = arts_get_time_stamp();
  satisfy(given);
  (void)reaches(&g_mark_held, 1u, "worker 1 began no gift");
  arts_steal_look(w, arts_get_time_stamp(), false);
  expect("begin_order: a gift runs at the marks", arts_steal_gift_runs(&w[1]),
         1u);
  expect("begin_order: gifts begun at the marks", w[1].begun, begun);
  expect("begin_order: the gift named at the marks", w[1].number, begun + 1u);
  atomic_store_explicit(&g_mark_let_go, 1u, memory_order_release);
  (void)reaches(&g_ran, ran + 1u, "the gift's body");
  (void)idle_after(from);
  arts_steal_look(w, arts_get_time_stamp(), false);
  expect("begin_order: gifts begun after", w[1].begun, begun + 1u);
  expect("begin_order: a gift runs after it ended", arts_steal_gift_runs(&w[1]),
         0u);
  expect("begin_order: the last body was a gift", w[1].last_gift, 1u);
}

/* On worker 0 of rank 1.  paramv: the EDTs rank 0 made, the end's latch. */
static void conductor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  for (unsigned int i = 0; i < AWAY_COUNT; i++) {
    arts_shared_ptr_t e = NULL;
    while ((e = arts_route_table_lookup_edt((arts_guid_t)paramv[i])) == NULL) {
      if (arts_get_time_stamp() - begin > WAIT_NS) {
        fail("an EDT of rank 0 did not arrive", i, AWAY_COUNT);
        arts_shutdown();
        return;
      }
    }
    arts_shared_release(&e);
  }
  states((arts_guid_t)paramv[AWAY_COUNT]);
  harm_cases(paramv);
  begin_order();
  arts_steal_gift_closes();
  if (arts_test_status() != 0) {
    /* A case cut short may have left an EDT the end waits for unready. */
    arts_shutdown();
  }
}

/* ---- rank 0 ---- */

/* The two bodies after main_edt's.  paramv: whether it is the second. */
static void after_main(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  expect("bodies ended after main_edt", load(&row->bodies), paramv[0]);
  if (paramv[0] != 0u) {
    return;
  }
  /* main_edt's begin after a delivery marked the word. */
  const uint64_t marked = load(&row->busy);
  expect("marked, in a body", arts_steal_busy_marked(marked), 1u);
  pass_time(MS);
  const uint64_t least = arts_steal_busy_at(marked, arts_get_time_stamp());
  begin_as(ARTS_EDT_MOVE_MAIN);
  const uint64_t most = arts_steal_busy_at(marked, arts_get_time_stamp());
  const uint64_t word = load(&row->busy);
  expect("marked, as main_edt begins", arts_steal_busy_marked(word), 0u);
  const uint64_t sum = arts_steal_busy_at(word, 0u);
  if (sum < least || sum > most) {
    fail("the busy time kept as main_edt begins", sum, least);
  }
  begin_as(0u);
}

/* ---- off ---- */

static _Atomic(uint64_t) g_progress_seen;

static void no_row(void) {
  if (arts_thread_info.steal_row != NULL) {
    fail("a row with the key unset, thread", arts_thread_info.thread_id,
         UINT64_MAX);
  }
}

#ifdef ARTS_DEBUG_INJECTION
static void installed(struct arts_edt_s *edt) {
  (void)edt;
  if (arts_thread_info.role == ARTS_ROLE_PROGRESS) {
    no_row();
    add_one(&g_progress_seen);
  }
}
#endif

/* paramv: whether another rank made it; the end's latch, or NULL_GUID */
static void rowless(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  no_row();
  if (paramv[0] != 0u && load(&g_progress_seen) == 0u) {
    fail("creations a progress thread took in", 0u, 1u);
  }
  if ((arts_guid_t)paramv[1] != NULL_GUID) {
    const uint64_t p[2] = {1u, (uint64_t)NULL_GUID};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 0u;
    h.completion_event = (arts_guid_t)paramv[1];
    (void)arts_edt_create(rowless, 2, p, 0, NULL, &h);
  }
}

/* ------------------------------------------------------------------------- */

/* paramv: whether the key is set */
static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_steal_rows %s\n", paramv[0] != 0u ? "on" : "off");
  }
  arts_shutdown();
}

static arts_guid_t end_after(unsigned int count, uint64_t on) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH((int32_t)count);
  const arts_guid_t done = arts_event_create(&eh);
  const arts_edt_hint_t h = {.rank = ARTS_HINT_CURRENT_RANK,
                             .worker = ARTS_HINT_ANY_WORKER};
  const arts_guid_t last = arts_edt_create(end, 1, &on, 1, NULL, &h);
  arts_add_dependence(done, last, 0, DB_MODE_SCALAR);
  return done;
}

static void main_on(void) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (row == NULL || arts_node_info.worker_thread_count != 1u) {
    fail("a row and one worker on rank 0", row != NULL, 1u);
    arts_shutdown();
    return;
  }
  expect("marked, in main_edt", arts_steal_busy_marked(load(&row->busy)), 0u);
  expect("idle since, in main_edt", load(&row->idle_since), 0u);
  expect("bodies ended, in main_edt", load(&row->bodies), 0u);

  /* The second body here, the conductor, the EDTs it readies, the one a
   * delivery readies. */
  const arts_guid_t done = end_after(1u + 1u + AWAY_COUNT + 1u, 1u);
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  const arts_guid_t first_done = arts_event_create(&eh);
  const arts_guid_t second = here(after_main, UINT32_MAX, 1, 1u, done);
  arts_add_dependence(first_done, second, 0, DB_MODE_SCALAR);
  (void)here(after_main, UINT32_MAX, 0, 0u, first_done);

  uint64_t p[AWAY_COUNT + 1];
  for (unsigned int i = 0; i < AWAY_COUNT; i++) {
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 1u;
    h.completion_event = done;
    if (i == AWAY_NAMES_GIFT || i == AWAY_NAMES_IDLE) {
      h.worker = i == AWAY_NAMES_GIFT ? 0u : 1u;
    }
    const uint64_t none = 0u;
    p[i] = (uint64_t)arts_edt_create(i == AWAY_TAKEN ? taken : counted, 1,
                                     &none, 1, NULL, &h);
  }
  p[AWAY_COUNT] = (uint64_t)done;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 1u;
  h.completion_event = done;
  h.worker = 0u;
  (void)arts_edt_create(conductor, AWAY_COUNT + 1u, p, 0, NULL, &h);
}

static void main_off(void) {
  no_row();
  const unsigned int workers = arts_get_workers_per_rank();
  /* Every worker of both ranks, and one more EDT that comes back from each of
   * rank 1's. */
  const arts_guid_t done = end_after(3u * workers, 0u);
  for (unsigned int i = 0; i < 2u * workers; i++) {
    const uint64_t rank = i / workers;
    const uint64_t p[2] = {rank,
                           rank != 0u ? (uint64_t)done : (uint64_t)NULL_GUID};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = (unsigned int)rank;
    h.completion_event = done;
    h.worker = i % workers;
    (void)arts_edt_create(rowless, 2, p, 0, NULL, &h);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  char **argv = (char **)paramv[1];
  if (paramv[0] != 2u || arts_get_total_ranks() != 2u) {
    fail("usage, or the ranks", arts_get_total_ranks(), 2u);
    arts_shutdown();
  } else if (strcmp(argv[1], "on") == 0) {
    main_on();
  } else {
    main_off();
  }
}

#ifdef ARTS_DEBUG_INJECTION
/* A rank with no EDT would ask for some. */
static bool never_asks(unsigned int *victim, unsigned int *want) {
  (void)victim;
  (void)want;
  return false;
}
#endif

int main(int argc, char **argv) {
#ifdef ARTS_DEBUG_INJECTION
  arts_steal_ask_hook = never_asks;
  if (argc == 2 && strcmp(argv[1], "on") == 0) {
    arts_steal_row_hook = row_hook;
  } else {
    arts_edt_installed_hook = installed;
  }
#endif
  return arts_rt(argc, argv);
}
