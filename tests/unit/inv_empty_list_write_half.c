/* SPDX-License-Identifier: Apache-2.0
 *
 * A write half of a rank whose list names no copy is complete at its call only
 * when no round of the block is under way and no record of its EDT is open
 * (whitebox, through the INVALIDATE handler's hook; INV with the OWNER read
 * source).  Two shapes in which the list is empty and one of the two others
 * is not, the INVALIDATE of an earlier write half held at its target:
 *
 * armed_release, armed_publish, armed_downgrade: a writer on rank 1 takes X's
 *   grant and a reader on rank 0 then holds a valid copy.  E on rank 1 writes
 *   half of X and releases it: its round takes rank 0's bit, and the
 *   INVALIDATE is held on rank 0.  F on rank 1, started only once the hold
 *   began, writes the other half and lets it out by the shape's operation,
 *   its rank's list now empty, then satisfies G on rank 0, which reads X.  A
 *   write half that ended on the empty list alone would let G run on rank 0's
 *   old copy.
 * record: E on rank 1 publishes X, whose INVALIDATE is held on rank 0, stores
 *   a flag in Y, publishes Y, whose list is empty and has no round, and
 *   releases Y, which W on rank 0 waits to write.  W reads the flag and
 *   satisfies G, which reads X.  A publish of Y that left no record behind
 *   X's open one would let the release run at its call and Y leave.
 *
 * After its operations the EDT on rank 1 looks at its own queue, and an
 * observer on rank 1 tells rank 0 what it saw.  Parked as it must be: the
 * hold ends at once.  Not: the hold waits for G to run, so G reads what the
 * old copy holds.  A hold that ends by its bound fails the run.  Pass: the
 * operations were parked, G had not run when the hold ended, and G read the
 * new words.
 *
 * Every EDT is a member of one group, which the check follows with the
 * set-up's completion, so the end follows every EDT's completion.
 *
 * Arguments: the shape, the hold's bound in ms.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_OWNER) ||         \
    !defined(ARTS_DEBUG_INJECTION)
#error "the invalidation round at the write grant's holder, with its hook"
#endif

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/edt_queue.h"

#define HNAME "inv_empty_list_write_half"
#define WORDS 8u
#define E_WORDS 4u

enum shape { ARMED_RELEASE, ARMED_PUBLISH, ARMED_DOWNGRADE, RECORD, NSHAPES };
static const char *const shape_name[NSHAPES] = {
    "armed_release", "armed_publish", "armed_downgrade", "record"};
static enum shape g_shape;
static long g_hold_ms = 2000L;

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

static uint64_t tag(unsigned int gen, unsigned int word) {
  return 0xE500000000000000ull | ((uint64_t)gen << 8) | word;
}

static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}

static bool wait_set(_Atomic(int) *w, long bound) {
  long deadline = now_ms() + bound;
  while (ldi(w) == 0) {
    if (now_ms() > deadline) {
      return false;
    }
    nap();
  }
  return true;
}

static void bad(const char *what) {
  printf("FAIL: " HNAME " %s: %s\n", shape_name[g_shape], what);
  arts_test_fail();
}

/* What rank 1's EDT saw of its operations, as the observer hands it on. */
enum { SEEN_PARKED = 1, SEEN_AT_CALL = 2 };

/* Rank 0's process words. */
static _Atomic(arts_guid_t) g_x;
static _Atomic(int) g_armed;   /* the reader holds the valid copy */
static _Atomic(int) g_holding; /* the INVALIDATE is held */
static _Atomic(int) g_seen;    /* rank 1's verdict */
static _Atomic(int) g_g_ran;
static _Atomic(int) g_g_ok;
static _Atomic(int) g_hold_end; /* 1: opened on its condition, G not run;
                                   2: G ran inside it; 3: by its bound */
/* Rank 1's. */
static _Atomic(int) g_go;     /* the hold began */
static _Atomic(int) g_issued; /* the EDT issued its operations: SEEN_* */

static void invalidate_hook(arts_guid_t db) {
  if (db != atomic_load_explicit(&g_x, memory_order_acquire) ||
      ldi(&g_armed) == 0 ||
      atomic_exchange_explicit(&g_holding, 1, memory_order_acq_rel) != 0) {
    return;
  }
  int end = 1;
  if (!wait_set(&g_seen, 4L * g_hold_ms) ||
      (ldi(&g_seen) == SEEN_AT_CALL && !wait_set(&g_g_ran, g_hold_ms))) {
    end = 3;
  } else if (ldi(&g_g_ran) != 0) {
    end = 2;
  }
  atomic_store_explicit(&g_hold_end, end, memory_order_release);
}

/* Rank 0, after the group.  depv: the group's latch, the set-up's
 * completion. */
static void check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (ldi(&g_seen) != SEEN_PARKED) {
    bad("the operations after the write half were not parked behind the open "
        "round or record");
  }
  int end = ldi(&g_hold_end);
  if (end != 1) {
    bad(end == 0   ? "the INVALIDATE never reached rank 0's copy"
        : end == 2 ? "G ran while the INVALIDATE was held"
                   : "the hold ended by its bound");
  }
  if (ldi(&g_g_ok) == 0) {
    bad("G did not read the new words");
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME " %s\n", shape_name[g_shape]);
  }
  arts_shutdown();
}

/* G, on rank 0.  depv[0]: X, read; depv[1]: what makes it runnable. */
static void g_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  bool ok = x != NULL;
  for (unsigned int j = 0; ok && j < WORDS; j++) {
    ok = x[j] == tag(2u, j);
  }
  if (!ok) {
    bad("G read a copy older than the write it is ordered after");
  }
  atomic_store_explicit(&g_g_ok, ok, memory_order_relaxed);
  atomic_store_explicit(&g_g_ran, 1, memory_order_release);
}

/* The verdict on rank 0.  depv[0]: rank 1's SEEN_*. */
static void told(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  atomic_store_explicit(&g_seen, (int)depv[0].guid, memory_order_release);
}

/* Rank 1's observer, on a worker of its own: the issuing EDT's own satisfies
 * are what is parked.  paramv: told.  depv[0]: the hold began. */
static void observer1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_go, 1, memory_order_release);
  if (!wait_set(&g_issued, 4L * g_hold_ms)) {
    bad("rank 1's EDT never issued its operations");
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 0, (arts_guid_t)ldi(&g_issued),
                        DB_MODE_SCALAR);
}

/* Rank 0's observer: F and rank 1's observer start once the hold began.
 * paramv: F (NULL_GUID: none), rank 1's observer. */
static void observer0(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (!wait_set(&g_holding, 4L * g_hold_ms)) {
    bad("the INVALIDATE of rank 0's copy never reached its hook");
  }
  if ((arts_guid_t)paramv[0] != NULL_GUID) {
    arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, NULL_GUID, DB_MODE_SCALAR);
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[1], 0, NULL_GUID, DB_MODE_SCALAR);
}

/* Whether what this EDT issued last waits in its queue. */
static int issued_state(void) {
  struct arts_edt_queue_s *q = arts_current_edt->q;
  return q != NULL && atomic_load_explicit(&q->retired, memory_order_acquire) !=
                          q->appended
             ? SEEN_PARKED
             : SEEN_AT_CALL;
}

/* F, on rank 1.  paramv: G.  depv[0]: X, written; depv[1]: the hold began. */
static void f_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t x = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  for (unsigned int j = E_WORDS; w != NULL && j < WORDS; j++) {
    w[j] = tag(2u, j);
  }
  switch (g_shape) {
  case ARMED_PUBLISH:
    arts_db_publish(x);
    break;
  case ARMED_DOWNGRADE:
    arts_db_downgrade_release(x);
    break;
  default:
    arts_db_release(x);
    break;
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, NULL_GUID, DB_MODE_SCALAR);
  atomic_store_explicit(&g_issued, issued_state(), memory_order_release);
}

/* W, on rank 0.  paramv: G.  depv[0]: Y, written. */
static void w_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint64_t *y = (const uint64_t *)depv[0].ptr;
  if (y == NULL || y[0] != 1u) {
    bad("Y's next writer did not read the flag");
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, NULL_GUID, DB_MODE_SCALAR);
}

/* E, on rank 1.  paramv: W (record).  depv[0]: X, written; depv[1]: the
 * reader's completion. */
static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t x = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  unsigned int upto = g_shape == RECORD ? WORDS : E_WORDS;
  void *yp = NULL;
  arts_guid_t y = NULL_GUID;
  if (g_shape == RECORD) {
    y = arts_db_create(&yp, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                       &(arts_db_hint_t){.rank = 1});
    *(uint64_t *)yp = 0u;
    arts_add_dependence(y, (arts_guid_t)paramv[0], 0, DB_MODE_RW);
  }
  for (unsigned int j = 0; w != NULL && j < upto; j++) {
    w[j] = tag(2u, j);
  }
  if (g_shape != RECORD) {
    arts_db_release(x);
    return;
  }
  arts_db_publish(x);
  if (!wait_set(&g_go, 4L * g_hold_ms)) {
    bad("the hold never began");
  }
  *(uint64_t *)yp = 1u;
  arts_db_publish(y);
  bool named = !arts_edt_queue_at_call(
      arts_current_edt->q, ARTS_EDT_QUEUE_DATA_OP, arts_db_start(y));
  arts_db_release(y);
  atomic_store_explicit(&g_issued, named ? SEEN_PARKED : SEEN_AT_CALL,
                        memory_order_release);
}

/* The reader on rank 0; arms the hook once it holds the valid copy.
 * paramv: F, rank 1's observer, the group.  depv[0]: X, read; depv[1]: the
 * first writer's completion. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint64_t *x = (const uint64_t *)depv[0].ptr;
  if (x == NULL || x[0] != tag(1u, 0u)) {
    bad("rank 0's reader did not read the first writer's words");
  }
  atomic_store_explicit(&g_armed, 1, memory_order_release);
  arts_edt_create(observer0, 2, paramv, 0u, NULL,
                  &(arts_edt_hint_t){.rank = 0,
                                     .group = (arts_guid_t)paramv[2],
                                     .worker = ARTS_HINT_ANY_WORKER});
}

/* The first writer on rank 1: takes X's grant.  depv[0]: X, written. */
static void writer1(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; w != NULL && j < WORDS; j++) {
    w[j] = tag(1u, j);
  }
}

static arts_guid_t latch1(void) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
}

/* The set-up, on rank 0.  paramv: its own completion event. */
static void setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_guid_t x =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(x);
  atomic_store_explicit(&g_x, x, memory_order_release);

  arts_guid_t group = latch1();
  arts_guid_t w1_done = latch1();
  arts_guid_t rd_done = latch1();
  arts_edt_hint_t on0 = {
      .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER};
  arts_edt_hint_t on1 = {
      .rank = 1, .group = group, .worker = ARTS_HINT_ANY_WORKER};
  arts_edt_hint_t w1h = on1, rdh = on0;
  w1h.completion_event = w1_done;
  rdh.completion_event = rd_done;
  arts_guid_t chk = arts_edt_create(
      check, 0, NULL, 2u, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t g = arts_edt_create(g_body, 0, NULL, 2u, NULL, &on0);
  uint64_t gp = (uint64_t)g;
  arts_guid_t f = NULL_GUID, w = NULL_GUID;
  if (g_shape == RECORD) {
    w = arts_edt_create(w_body, 1, &gp, 1u, NULL, &on0);
  } else {
    f = arts_edt_create(f_body, 1, &gp, 2u, NULL, &on1);
  }
  uint64_t tp = (uint64_t)arts_edt_create(told, 0, NULL, 1u, NULL, &on0);
  arts_guid_t o1 = arts_edt_create(observer1, 1, &tp, 1u, NULL, &on1);
  uint64_t ep = (uint64_t)w;
  arts_guid_t e = arts_edt_create(e_body, 1, &ep, 2u, NULL, &on1);
  uint64_t rp[3] = {(uint64_t)f, (uint64_t)o1, (uint64_t)group};
  arts_guid_t rd = arts_edt_create(reader, 3, rp, 2u, NULL, &rdh);
  arts_guid_t w1 = arts_edt_create(writer1, 0, NULL, 1u, NULL, &w1h);
  arts_add_dependence(group, chk, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[0], chk, 1, DB_MODE_SCALAR);
  arts_add_dependence(x, w1, 0, DB_MODE_RW);
  arts_add_dependence(x, rd, 0, DB_MODE_RO);
  arts_add_dependence(w1_done, rd, 1, DB_MODE_SCALAR);
  arts_add_dependence(x, e, 0, DB_MODE_RW);
  arts_add_dependence(rd_done, e, 1, DB_MODE_SCALAR);
  arts_add_dependence(x, g, 0, DB_MODE_RO);
  if (f != NULL_GUID) {
    arts_add_dependence(x, f, 0, DB_MODE_RW);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != 0u) {
    printf("FAIL: " HNAME ": needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t sd = (uint64_t)latch1();
  arts_edt_create(setup, 1, &sd, 0u, NULL,
                  &(arts_edt_hint_t){.rank = 0,
                                     .completion_event = (arts_guid_t)sd,
                                     .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) {
  int s = NSHAPES;
  for (int k = 0; argc > 1 && k < NSHAPES; k++) {
    if (strcmp(argv[1], shape_name[k]) == 0) {
      s = k;
    }
  }
  if (argc > 2) {
    g_hold_ms = strtol(argv[2], NULL, 10);
  }
  if (s == NSHAPES || g_hold_ms <= 0L) {
    printf("FAIL: " HNAME ": give <shape> <hold ms>\n");
    return 1;
  }
  g_shape = (enum shape)s;
  arts_db_inv_invalidate_hook = invalidate_hook;
  return arts_rt(argc, argv);
}
