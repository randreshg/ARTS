/* SPDX-License-Identifier: Apache-2.0
 *
 * What the tests of an ask and its answer share (edt_steal, edt_steal_blocks):
 * asks made when a body says so, the steps of each rank's named thread as they
 * came, and which rank ran each EDT.
 *
 * Every other EDT of such a test names a worker, so it is in no deque: the
 * deques of the rank that is asked hold what the test put there and no more.
 *
 * The includer defines STEAL_TEST, its name in every report, and includes this
 * once.
 */
#ifndef EDT_STEAL_STEPS_H
#define EDT_STEAL_STEPS_H

#include "arts.h"

#include "../counter_rows.h"
#include "../test_failure_status.h"
#include "arts/counter/Preamble.h"
#include "arts/edt_steal.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/transport/protocol.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define MS 1000000ull

/* Whether an EDT that writes a block and moved begins only once the block's
 * home has answered. */
#if !defined(ARTS_VALIDITY_EXCL) && defined(ARTS_READ_SOURCE_OWNER)
#define STEAL_BEGIN_WAITS true
#else
#define STEAL_BEGIN_WAITS false
#endif
#define WAIT_NS (10000ull * MS)

static const char *g_mode = "";

static inline void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: " STEAL_TEST " %s: rank %u: %s: %llu, want %llu\n", g_mode,
              arts_global_rank_id, what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}

static inline void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}

static inline uint64_t load(_Atomic(uint64_t) *word) {
  return atomic_load_explicit(word, memory_order_acquire);
}

static inline void store(_Atomic(uint64_t) *word, uint64_t value) {
  atomic_store_explicit(word, value, memory_order_release);
}

/* Once a wait has failed the later ones give up at once, so that a failure
 * ends the run. */
static inline bool gives_up(uint64_t begin) {
  return arts_test_status() != 0 || arts_get_time_stamp() - begin > WAIT_NS;
}

static inline void reaches(_Atomic(uint64_t) *word, uint64_t least,
                           const char *what) {
  const uint64_t begin = arts_get_time_stamp();
  while (load(word) < least) {
    if (gives_up(begin)) {
      fail(what, load(word), least);
      return;
    }
  }
}

static inline void pass_time(uint64_t ns) {
  const uint64_t begin = arts_get_time_stamp();
  while (arts_get_time_stamp() - begin < ns) {
  }
}

#ifdef ARTS_DEBUG_INJECTION

/* ---- the steps ---- */

struct step {
  unsigned int step;
  arts_guid_t edt;
  uint64_t value;
};
#define STEPS_MAX 16384u
/* Written by this rank's named thread; an entry is read below the count. */
static struct step g_step[STEPS_MAX];
static uint64_t g_step_ns[STEPS_MAX]; /* when it came */
static _Atomic(uint64_t) g_steps;
/* How long each EDT that was judged stays where it is, by the same thread. */
static uint64_t g_wait_ns[STEPS_MAX];
static _Atomic(uint64_t) g_waits;
/* The stay that an EDT was judged by, at the step that took it. */
static uint64_t g_taken_stay_ns[STEPS_MAX];

/* The messages of each type listed on this rank, by whichever progress thread.
 */
static _Atomic(uint64_t) g_listed[MSG_COUNT];

static inline bool count_listed(unsigned int step, uint64_t type) {
  if (step != ARTS_STEAL_STEP_LISTED) {
    return false;
  }
  (void)atomic_fetch_add_explicit(&g_listed[type], 1u, memory_order_release);
  return true;
}

/* On the named thread, after a step is in g_step; NULL: nothing.  Set before
 * the run. */
static void (*g_at_step)(const struct step *s);

static inline const char *step_name(unsigned int step) {
  switch (step) {
  case ARTS_STEAL_STEP_ASKED:
    return "ASKED";
  case ARTS_STEAL_STEP_ASK_IN:
    return "ASK_IN";
  case ARTS_STEAL_STEP_TAKEN:
    return "TAKEN";
  case ARTS_STEAL_STEP_JUDGED:
    return "JUDGED";
  case ARTS_STEAL_STEP_PUT_BACK:
    return "PUT_BACK";
  case ARTS_STEAL_STEP_GIVEN:
    return "GIVEN";
  case ARTS_STEAL_STEP_NONE_SENT:
    return "NONE_SENT";
  case ARTS_STEAL_STEP_NONE_IN:
    return "NONE_IN";
  case ARTS_STEAL_STEP_SEEN:
    return "SEEN";
  case ARTS_STEAL_STEP_HARM:
    return "HARM";
  case ARTS_STEAL_STEP_HALVED:
    return "HALVED";
  case ARTS_STEAL_STEP_GIFT_IN:
    return "GIFT_IN";
  case ARTS_STEAL_STEP_INSTALLED:
    return "INSTALLED";
  default:
    return "another step";
  }
}

/* OFFER_IN is a point to be held at alone. */
static inline void record_step(unsigned int step, arts_guid_t edt,
                               uint64_t value) {
  if (count_listed(step, value)) {
    return;
  }
  if (arts_thread_info.role != ARTS_ROLE_PROGRESS ||
      arts_thread_info.group_pos != 0u) {
    fail("the thread of a step, not the named one", arts_thread_info.thread_id,
         arts_node_info.worker_thread_count);
  }
  const uint64_t n = load(&g_steps);
  if (n == STEPS_MAX) {
    fail("too many steps", n, n);
    return;
  }
  const struct step s = {step, edt, value};
  if (step == ARTS_STEAL_STEP_JUDGED) {
    const uint64_t w = load(&g_waits);
    g_wait_ns[w % STEPS_MAX] = value;
    store(&g_waits, w + 1u);
    return;
  }
  if (step != ARTS_STEAL_STEP_OFFER_IN) {
    g_step[n] = s;
    const uint64_t w = load(&g_waits);
    g_taken_stay_ns[n] = w != 0u ? g_wait_ns[(w - 1u) % STEPS_MAX] : 0u;
    g_step_ns[n] = arts_get_time_stamp();
    store(&g_steps, n + 1u);
  }
  if (g_at_step != NULL) {
    g_at_step(&s);
  }
}

static inline uint64_t steps_of(unsigned int step, uint64_t from) {
  uint64_t n = 0;
  for (uint64_t i = from; i < load(&g_steps); i++) {
    n += g_step[i].step == step ? 1u : 0u;
  }
  return n;
}

#define ANY UINT64_MAX

/* What a rank learned of its gifts at a look stands between the steps of its
 * asks, and is no part of them: an EDT that this test sends there may be a
 * HARM. */
static inline void pass_looks(uint64_t *at) {
  while (*at < load(&g_steps) && (g_step[*at].step == ARTS_STEAL_STEP_SEEN ||
                                  g_step[*at].step == ARTS_STEAL_STEP_HARM ||
                                  g_step[*at].step == ARTS_STEAL_STEP_HALVED)) {
    (*at)++;
  }
}

/* The steps from *at on begin with `want`; *at is moved behind them.  Of a
 * wanted step ANY stands for whatever value came. */
static inline void steps_are(const char *what, uint64_t *at,
                             const struct step *want, unsigned int n) {
  for (unsigned int i = 0; i < n && arts_test_status() == 0; i++, (*at)++) {
    pass_looks(at);
    if (*at >= load(&g_steps)) {
      arts_printf("%s: no step %llu, want %s\n", what, (unsigned long long)*at,
                  step_name(want[i].step));
      fail(what, load(&g_steps), *at + 1u);
      return;
    }
    const struct step *has = &g_step[*at];
    if (has->step != want[i].step || has->edt != want[i].edt ||
        (want[i].value != ANY && has->value != want[i].value)) {
      arts_printf("FAIL: " STEAL_TEST " %s: rank %u: %s: step %llu is %s, EDT "
                  "%#llx, value %llu, want %s, EDT %#llx, value %lld\n",
                  g_mode, arts_global_rank_id, what, (unsigned long long)*at,
                  step_name(has->step), (unsigned long long)has->edt,
                  (unsigned long long)has->value, step_name(want[i].step),
                  (unsigned long long)want[i].edt, (long long)want[i].value);
      arts_test_fail();
    }
  }
}

/* No step from `at` on. */
static inline void steps_end(const char *what, uint64_t at) {
  pass_looks(&at);
  if (arts_test_status() == 0 && load(&g_steps) != at) {
    arts_printf("%s: step %llu is %s\n", what, (unsigned long long)at,
                step_name(g_step[at].step));
    fail(what, load(&g_steps), at);
  }
}

/* An EDT that was taken and may not go: back before anything else is done, and
 * not taken again. */
static inline void step_put_back(uint64_t *at, arts_guid_t edt) {
  const struct step want[2] = {{ARTS_STEAL_STEP_TAKEN, edt, ANY},
                               {ARTS_STEAL_STEP_PUT_BACK, edt, ANY}};
  steps_are("an EDT that may not go", at, want, 2);
}

/* `n` steps of a kind have come on this rank. */
static inline void step_reaches(unsigned int step, uint64_t n) {
  const uint64_t begin = arts_get_time_stamp();
  while (steps_of(step, 0u) < n) {
    if (gives_up(begin)) {
      fail(step_name(step), steps_of(step, 0u), n);
      return;
    }
  }
}

/* Of the rank that is asked: until the answer that begins at `from` has given
 * `given` EDTs or is a NONE.  Returns where the steps after it begin. */
static inline uint64_t answered(uint64_t from, unsigned int given) {
  const uint64_t begin = arts_get_time_stamp();
  uint64_t at = from;
  unsigned int gave = 0;
  for (;;) {
    for (; at < load(&g_steps); at++) {
      if (g_step[at].step == ARTS_STEAL_STEP_NONE_SENT ||
          (g_step[at].step == ARTS_STEAL_STEP_GIVEN && ++gave == given)) {
        return at + 1u;
      }
    }
    if (gives_up(begin)) {
      fail("no answer to an ask; steps", at, ANY);
      return at;
    }
  }
}

/* ---- asking ---- */

/* The asks this rank's bodies told it to make, and whom and for how many EDTs
 * the last one is; the asks whose answer was taken in whole. */
static _Atomic(uint64_t) g_told;
static _Atomic(uint64_t) g_victim;
static _Atomic(uint64_t) g_want;
static _Atomic(uint64_t) g_taken_in;
static uint64_t g_made;
/* The passes of this rank's named thread that found no ask and no probe out. */
static _Atomic(uint64_t) g_free_passes;

static inline bool ask_when_told(unsigned int *victim, unsigned int *want) {
  store(&g_free_passes, load(&g_free_passes) + 1u);
  store(&g_taken_in, g_made);
  if (load(&g_told) == g_made) {
    return false;
  }
  g_made++;
  *victim = (unsigned int)load(&g_victim);
  *want = (unsigned int)load(&g_want);
  return true;
}

/* From one body of the rank at a time, the last ask answered. */
static inline void ask_here(unsigned int victim, unsigned int want) {
  store(&g_victim, victim);
  store(&g_want, want);
  store(&g_told, load(&g_told) + 1u);
}

/* Every ask that this rank's bodies told it to make is answered. */
static inline void answers_in(void) {
  reaches(&g_taken_in, load(&g_told), "answers taken in");
}

/* So many looks of this rank's named thread at its workers, which it makes at
 * least 32 us apart and in no other thread's place.  It must have no ask
 * out. */
static inline void looks_pass(unsigned int looks) {
  for (unsigned int i = 0; i < looks && arts_test_status() == 0; i++) {
    pass_time(40000u);
    reaches(&g_free_passes, load(&g_free_passes) + 2u, "passes");
  }
}

/* ---- EDTs ---- */

/* On the rank's first worker.  The EDT's group is its creator's. */
static inline arts_guid_t pinned(unsigned int rank, arts_edt_t body,
                                 uint32_t paramc, const uint64_t *paramv,
                                 uint32_t depc, uint32_t id,
                                 arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = 0u;
  h.id = id;
  h.completion_event = completion;
  return arts_edt_create(body, paramc, paramv, depc, NULL, &h);
}

/* paramv: whom, how many */
static inline void ask_now(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  ask_here((unsigned int)paramv[0], (unsigned int)paramv[1]);
}

/* `rank`, whose first worker is free, asks `victim` once. */
static inline void tell(unsigned int rank, unsigned int victim,
                        unsigned int want) {
  const uint64_t p[2] = {victim, want};
  (void)pinned(rank, ask_now, 2, p, 0, 0u, NULL_GUID);
}

/* What the deques of the rank hold together.  Exact while no EDT enters or
 * leaves one. */
static inline uint64_t queued(void) {
  uint64_t n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    n += arts_deque_length(arts_node_info.deque[t]);
  }
  return n;
}

static inline void queued_reaches(uint64_t n) {
  const uint64_t begin = arts_get_time_stamp();
  while (queued() < n) {
    if (gives_up(begin)) {
      fail("EDTs queued", queued(), n);
      return;
    }
  }
}

/* The EDTs of a kind that this rank's threads count as queued. */
static inline uint32_t kind_queued(uint32_t id) {
  uint32_t n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    n += atomic_load_explicit(&arts_node_info.steal_rows[t].kinds->queued[id],
                              memory_order_relaxed);
  }
  return n;
}

/* A thread counts an EDT only after its push, by which it is queued. */
static inline void kind_reaches(uint32_t id, uint32_t n) {
  const uint64_t begin = arts_get_time_stamp();
  while (kind_queued(id) != n) {
    if (gives_up(begin)) {
      fail("EDTs of the kind queued", kind_queued(id), n);
      return;
    }
  }
}

/* ---- where an EDT ran ---- */

#define EDTS_MAX 256u
/* On rank 0. */
static _Atomic(uint64_t) g_runs[EDTS_MAX];
static _Atomic(uint64_t) g_ran_on[EDTS_MAX];

/* paramv: the EDT's number, the rank */
static inline void ran(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  store(&g_ran_on[paramv[0]], paramv[1]);
  store(&g_runs[paramv[0]], load(&g_runs[paramv[0]]) + 1u);
}

/* From the body of EDT number `i`. */
static inline void report_run(uint64_t i) {
  const uint64_t p[2] = {i, arts_get_current_rank()};
  (void)pinned(0u, ran, 2, p, 0, 0u, NULL_GUID);
}

/* On rank 0, the EDTs' group ended. */
static inline void ran_once_on(uint64_t i, unsigned int rank) {
  arts_printf(STEAL_TEST " %s: EDT %llu ran %llu time(s), on rank %llu\n",
              g_mode, (unsigned long long)i,
              (unsigned long long)load(&g_runs[i]),
              (unsigned long long)load(&g_ran_on[i]));
  expect("times an EDT ran", load(&g_runs[i]), 1u);
  expect("the rank an EDT ran on", load(&g_ran_on[i]), rank);
}

/* What the asks are judged by unless a mode says otherwise. */
#define FORCED_MEAN_NS 1000000u
#define FORCED_MOVE_NS 10000u
#define FORCED_STAY_NS (10u * MS)

/* The rank this process is to be, before the run. */
static inline unsigned int rank_to_be(void) {
  const char *rank = getenv("ARTS_RANK");
  return rank != NULL ? (unsigned int)strtoul(rank, NULL, 10) : 0u;
}

static inline void force_and_record(void) {
  arts_steal_step_hook = record_step;
  arts_steal_ask_hook = ask_when_told;
  arts_steal_forced.mean_ns = FORCED_MEAN_NS;
  arts_steal_forced.move_ns = FORCED_MOVE_NS;
  arts_steal_forced.stay_ns = FORCED_STAY_NS;
}

/* The steps of the rank that asked for `want` EDTs and got `n`. */
static inline void asked_and_got(uint64_t *at, unsigned int want,
                                 unsigned int n) {
  const struct step asked = {ARTS_STEAL_STEP_ASKED, NULL_GUID, want};
  steps_are("the asker", at, &asked, 1);
  const struct step none = {ARTS_STEAL_STEP_NONE_IN, NULL_GUID, ANY};
  const struct step gift[2] = {{ARTS_STEAL_STEP_GIFT_IN, NULL_GUID, n},
                               {ARTS_STEAL_STEP_INSTALLED, NULL_GUID, n}};
  steps_are("the asker", at, n == 0u ? &none : gift, n == 0u ? 1u : 2u);
}

/* The steps of an EDT that joins a gift, judged by a mean body of `mean`. */
static inline void joins(uint64_t *at, arts_guid_t edt, uint64_t mean) {
  const struct step want = {ARTS_STEAL_STEP_TAKEN, edt, mean};
  steps_are("an EDT that joins", at, &want, 1);
}

/* The gift has left. */
static inline void given(uint64_t *at, const arts_guid_t *edt, unsigned int n) {
  for (unsigned int i = 0; i < n; i++) {
    const struct step want = {ARTS_STEAL_STEP_GIVEN, edt[i], ANY};
    steps_are("an EDT that went", at, &want, 1);
  }
}

/* The steps of a gift of one EDT. */
static inline void given_away(uint64_t *at, arts_guid_t edt, uint64_t mean) {
  joins(at, edt, mean);
  given(at, &edt, 1u);
}

static inline void takes_ask(uint64_t *at) {
  const struct step want = {ARTS_STEAL_STEP_ASK_IN, NULL_GUID, ANY};
  steps_are("the rank asked", at, &want, 1);
}

static inline void none_sent(uint64_t *at, unsigned int reason) {
  const struct step want = {ARTS_STEAL_STEP_NONE_SENT, NULL_GUID, reason};
  steps_are("the rank asked", at, &want, 1);
}

/* ---- what the counters say of the steps ---- */

/* A counter that the build leaves out says nothing. */
#define COUNT_IS(name, want)                                                   \
  do {                                                                         \
    if (ENABLE_##name) {                                                       \
      expect(#name, arts_test_counter_sum(name), (want));                      \
    }                                                                          \
  } while (0)

/* This rank's counters are the sum of its steps, every ask of this rank and to
 * it answered: so each ask answered is one gift or one NONE, and what a gift
 * was judged by is of the take after which it left, not of one whose offer was
 * refused.  Where the move's time is not forced the steps do not say it. */
static inline void counts_are_the_steps(void) {
  const uint64_t n = load(&g_steps);
  uint64_t nones[ARTS_STEAL_NONE_SHORT + 1u] = {0};
  uint64_t none = 0;
  uint64_t seen = 0;
  uint64_t stay = 0;
  for (uint64_t i = 0; i < n; i++) {
    const struct step *s = &g_step[i];
    if (s->step == ARTS_STEAL_STEP_NONE_SENT) {
      none++;
      nones[s->value]++;
    } else if (s->step == ARTS_STEAL_STEP_SEEN) {
      seen += s->value;
    } else if (s->step == ARTS_STEAL_STEP_GIVEN) {
      uint64_t k = i;
      while (k != 0u && (g_step[k].step != ARTS_STEAL_STEP_TAKEN ||
                         g_step[k].edt != s->edt)) {
        k--;
      }
      stay += g_taken_stay_ns[k];
    }
  }
  const uint64_t given_edts = steps_of(ARTS_STEAL_STEP_GIVEN, 0u);
  COUNT_IS(NUM_EDT_STEAL_ASK, steps_of(ARTS_STEAL_STEP_ASKED, 0u));
  COUNT_IS(NUM_EDT_STEAL_GIFT, steps_of(ARTS_STEAL_STEP_ASK_IN, 0u) - none);
  COUNT_IS(NUM_EDT_STEAL_GIVEN, given_edts);
  COUNT_IS(NUM_EDT_STEAL_NONE_UNMEASURED, nones[ARTS_STEAL_NONE_MOVE]);
  COUNT_IS(NUM_EDT_STEAL_NONE_EMPTY, nones[ARTS_STEAL_NONE_EMPTY]);
  COUNT_IS(NUM_EDT_STEAL_NONE_HELD, nones[ARTS_STEAL_NONE_HELD]);
  COUNT_IS(NUM_EDT_STEAL_NONE_SHORT, nones[ARTS_STEAL_NONE_SHORT]);
  COUNT_IS(NUM_EDT_STEAL_HARM, seen);
  COUNT_IS(TIME_EDT_STEAL_EXPECT_STAY, stay);
  if (arts_steal_forced.move_ns != 0u) {
    COUNT_IS(TIME_EDT_STEAL_EXPECT_MOVE,
             given_edts * arts_steal_forced.move_ns);
  }
}

#endif /* ARTS_DEBUG_INJECTION */

/* ---- the frame of a run ---- */

/* An event that fires once `count` EDTs that name it have ended. */
static inline arts_guid_t after(unsigned int count) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH((int32_t)count);
  return arts_event_create(&eh);
}

#endif /* EDT_STEAL_STEPS_H */
