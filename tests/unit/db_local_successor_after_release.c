/* SPDX-License-Identifier: Apache-2.0
 *
 * A satisfy an EDT issues after a write release waits for the release's
 * round, also when the satisfied EDT is on the releaser's own rank
 * (whitebox, through the INVALIDATE handler's hook).  Under INV with the OWNER
 * read source a write release joins the round of the rank that holds the
 * write grant, which retires every copy that rank's list names, and the
 * EDT's later synchronizing operations take effect only once that round has
 * ended: a local successor made runnable before the round retired a copy
 * could hand the block to an EDT on the copy's rank, which would read the
 * retired copy's old bytes through a local hit.
 *
 * A is homed on rank 0.  A writer on rank 1 takes A's grant; a reader on rank
 * 0 then reads A, so rank 0 holds a valid copy and is in rank 1's list.  E on
 * rank 1 writes new words into A, releases it and satisfies F on rank 1; F
 * hands A's name to G on rank 0, which reads A.  The INVALIDATE of E's round
 * that reaches rank 0's copy is held on one of rank 0's two progress threads
 * (legal: a message is only late), so the round, and E's record with it, stay
 * open.  F also waits for a satisfy from a test EDT of rank 0 that issues it
 * once it sees the hook's step word (it re-creates itself while the word is
 * unset): F's hand-off to G leaves rank 1 only after the hold began, and
 * reaches rank 0 as a completion of its own, which the other progress thread
 * dispatches.  The hold returns when G's body sets a flag of rank 0's
 * process, or after its bound.
 *
 * Pass: the hold ended by its bound with G's flag clear (G did not run while
 * the INVALIDATE was held: the correct code makes nothing that the hold could
 * wait for, since F's satisfy waits for the round the hold keeps open), and
 * G then read E's words.  This test alone passes by its hold's bound.
 *
 * Every EDT is a member of one group, which the check follows, so the end
 * follows every EDT's completion.
 *
 * Arguments: hold bound in ms.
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

#define HNAME "db_local_successor_after_release"
#define WORDS 8u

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
  return 0xCE00000000000000ull | ((uint64_t)gen << 8) | word;
}

/* Rank 0's process words. */
static _Atomic(arts_guid_t) g_a;
static _Atomic(int) g_armed;        /* the reader holds the valid copy */
static _Atomic(unsigned int) g_step; /* the held INVALIDATE's entry */
static _Atomic(int) g_g_ran;        /* G's flag */
static _Atomic(int) g_held;         /* 1 hold ended by its bound, 2 by G */
static _Atomic(int) g_g_ok;
static _Atomic(int) g_g_flag_at_hold_end;
static _Atomic(int) g_reader_ok;

static int ldi(_Atomic(int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}

static void bad(const char *what) {
  printf("FAIL: " HNAME ": %s\n", what);
  arts_test_fail();
}

static void invalidate_hook(arts_guid_t db) {
  if (db != atomic_load_explicit(&g_a, memory_order_acquire) ||
      ldi(&g_armed) == 0 ||
      atomic_fetch_add_explicit(&g_step, 1u, memory_order_acq_rel) != 0u) {
    return;
  }
  long deadline = now_ms() + g_hold_ms;
  while (ldi(&g_g_ran) == 0 && now_ms() <= deadline) {
    nap();
  }
  int by_g = ldi(&g_g_ran);
  atomic_store_explicit(&g_g_flag_at_hold_end, by_g, memory_order_relaxed);
  atomic_store_explicit(&g_held, by_g ? 2 : 1, memory_order_release);
}

/* The check, on rank 0, after the group and the set-up's completion.
 * depv[0]: the group's latch; depv[1]: the set-up's completion. */
static void check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  int held = ldi(&g_held);
  if (ldi(&g_reader_ok) == 0) {
    bad("rank 0's reader did not read the first writer's words");
  }
  if (held == 0) {
    bad("the round's INVALIDATE never reached rank 0's copy");
  } else if (held == 2 || ldi(&g_g_flag_at_hold_end) != 0) {
    bad("G ran while E's round was open: F's satisfy did not wait for E's "
        "release's round");
  }
  if (ldi(&g_g_ok) == 0) {
    bad("G did not read E's words");
  }
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME ": the hold ended by its bound with G unrun, and G "
           "then read the release's bytes\n");
  }
  arts_shutdown();
}

/* G, on rank 0.  depv[0]: A, read, handed over by F. */
static void g_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  atomic_store_explicit(&g_g_ran, 1, memory_order_release);
  const uint64_t *a = (const uint64_t *)depv[0].ptr;
  bool ok = a != NULL;
  for (unsigned int j = 0; ok && j < WORDS; j++) {
    ok = a[j] == tag(2u, j);
  }
  atomic_store_explicit(&g_g_ok, ok, memory_order_release);
}

/* F, on rank 1.  paramv: G, A.  depv[0]: E's satisfy; depv[1]: rank 0's
 * observer's satisfy. */
static void f_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 0, (arts_guid_t)paramv[1],
                        DB_MODE_RO);
}

/* E, on rank 1.  paramv: F.  depv[0]: A, written; depv[1]: the reader's
 * completion. */
static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t a = depv[0].guid;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; w != NULL && j < WORDS; j++) {
    w[j] = tag(2u, j);
  }
  arts_db_release(a);
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 0, NULL_GUID, DB_MODE_SCALAR);
}

/* Rank 0's observer.  paramv: F, the deadline (this rank's clock, ms).  It
 * satisfies F's second slot once the hook's step word is set, re-creating
 * itself while it is not; past the deadline it satisfies anyway and the run
 * fails. */
static void observer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  bool late = now_ms() > (long)paramv[1];
  if (atomic_load_explicit(&g_step, memory_order_acquire) == 0u && !late) {
    arts_edt_create(
        observer, 2, paramv, 0u, NULL,
        &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
    return;
  }
  if (late) {
    bad("the round's INVALIDATE of rank 0's copy never reached its hook");
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, NULL_GUID, DB_MODE_SCALAR);
}

/* The reader on rank 0; arms the hook once it holds the valid copy.
 * paramv: F.  depv[0]: A, read; depv[1]: the first writer's completion. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint64_t *a = (const uint64_t *)depv[0].ptr;
  bool ok = a != NULL;
  for (unsigned int j = 0; ok && j < WORDS; j++) {
    ok = a[j] == tag(1u, j);
  }
  atomic_store_explicit(&g_reader_ok, ok, memory_order_release);
  atomic_store_explicit(&g_armed, 1, memory_order_release);
  uint64_t p[2] = {paramv[0], (uint64_t)(now_ms() + 4L * g_hold_ms)};
  arts_edt_create(
      observer, 2, p, 0u, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
}

/* The first writer on rank 1: takes A's grant.  depv[0]: A, written. */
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

/* The set-up, on rank 0: its release of A is the home's, before any other
 * rank holds a copy.  paramv: its own completion event. */
static void setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *p = NULL;
  arts_guid_t a =
      arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  memset(p, 0, WORDS * sizeof(uint64_t));
  arts_db_release(a);
  atomic_store_explicit(&g_a, a, memory_order_release);

  arts_guid_t group = latch1();
  arts_guid_t w1_done = latch1();
  arts_guid_t rd_done = latch1();
  arts_edt_hint_t on0 = {
      .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER};
  arts_edt_hint_t on1 = {
      .rank = 1, .group = group, .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t chk = arts_edt_create(
      check, 0, NULL, 2u, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t g = arts_edt_create(g_body, 0, NULL, 1u, NULL, &on0);
  uint64_t fp[2] = {(uint64_t)g, (uint64_t)a};
  arts_guid_t f = arts_edt_create(f_body, 2, fp, 2u, NULL, &on1);
  uint64_t ep = (uint64_t)f;
  arts_guid_t e = arts_edt_create(e_body, 1, &ep, 2u, NULL, &on1);
  arts_guid_t rd =
      arts_edt_create(reader, 1, &ep, 2u, NULL,
                      &(arts_edt_hint_t){.rank = 0,
                                         .group = group,
                                         .completion_event = rd_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t w1 =
      arts_edt_create(writer1, 0, NULL, 1u, NULL,
                      &(arts_edt_hint_t){.rank = 1,
                                         .group = group,
                                         .completion_event = w1_done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, chk, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[0], chk, 1, DB_MODE_SCALAR);
  arts_add_dependence(a, w1, 0, DB_MODE_RW);
  arts_add_dependence(a, rd, 0, DB_MODE_RO);
  arts_add_dependence(w1_done, rd, 1, DB_MODE_SCALAR);
  arts_add_dependence(a, e, 0, DB_MODE_RW);
  arts_add_dependence(rd_done, e, 1, DB_MODE_SCALAR);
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
  if (argc > 1) {
    g_hold_ms = strtol(argv[1], NULL, 10);
  }
  if (g_hold_ms <= 0L) {
    printf("FAIL: " HNAME ": give <hold ms>\n");
    return 1;
  }
  arts_db_inv_invalidate_hook = invalidate_hook;
  return arts_rt(argc, argv);
}
