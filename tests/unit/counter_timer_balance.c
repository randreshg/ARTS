/******************************************************************************
** Copyright 2019 Battelle Memorial Institute
** Licensed under the Apache License, Version 2.0
******************************************************************************/

/// @file counter_timer_balance.c
/// @brief Pins the start/end balance contract of arts_counter_timer_start /
///        arts_counter_timer_end (counter.c).
///
/// Contract (counter.c):
///   - timer_start: counter->start 0 -> now; ERROR (abort) if already set
///     (double-start).
///   - timer_end:   counter->start -> 0; ERROR (abort) if it was already 0
///     (end-without-start); then (end-start) is added to counter->count.
///
/// The two unbalanced operations call ARTS_ERROR which always aborts
/// (arts_abort(1)).  We exercise both the legal balanced path (observable:
/// count grows, start resets to 0) and the two illegal paths in forked
/// children, each of which MUST die by abort (nonzero / signalled exit).  The
/// timer functions only touch atomics + arts_get_time_stamp + (on error)
/// arts_abort, so they are safe to call directly without arts_rt — keeping the
/// contract check runtime-free and deterministic.  A failed check fails the
/// run's status before arts_rt starts the runtime, which is still driven (a
/// trivial EDT in a group, and a continuation gated on it that prints the
/// pass line and ends the run) so this registers as a runtime single-node
/// test.
///
/// Config-agnostic: the timer functions behave identically under every
/// coherence and counter configuration.

#include "arts.h"
#include "arts/counter/counter.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../test_failure_status.h"

/* Spawn a child running fn; return true iff the child died abnormally
   (nonzero exit code or killed by a signal) — i.e. the abort fired. */
static bool child_aborts(void (*fn)(void)) {
  /* An exit in the child flushes what it inherited. */
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    fn();
    /* If we reach here the abort did NOT fire — report clean exit. */
    _exit(0);
  }
  int status = 0;
  (void)waitpid(pid, &status, 0);
  bool exited_nonzero = WIFEXITED(status) && WEXITSTATUS(status) != 0;
  bool signalled = WIFSIGNALED(status);
  return exited_nonzero || signalled;
}

static void do_double_start(void) {
  arts_counter_t c = {0};
  arts_counter_timer_start(&c); /* legal */
  arts_counter_timer_start(&c); /* double-start -> ERROR/abort */
}

static void do_end_without_start(void) {
  arts_counter_t c = {0};
  arts_counter_timer_end(&c); /* end-without-start -> ERROR/abort */
}

static bool check_timer_contract(void) {
  /* Legal balanced path: start then end -> start back to 0, count accumulated.
   */
  arts_counter_t c = {0};
  arts_counter_timer_start(&c);
  if (atomic_load_explicit(&c.start, memory_order_relaxed) == 0) {
    arts_printf(
        "FAIL counter_timer_balance: start not armed after timer_start\n");
    return false;
  }
  /* burn a little wall time so end-start is observable */
  for (volatile uint64_t spin = 0; spin < 100000; spin++) {
  }
  arts_counter_timer_end(&c);
  if (atomic_load_explicit(&c.start, memory_order_relaxed) != 0) {
    arts_printf(
        "FAIL counter_timer_balance: start not cleared after timer_end\n");
    return false;
  }
  /* A second balanced cycle must accumulate, not reset. */
  uint64_t after_first = atomic_load_explicit(&c.count, memory_order_relaxed);
  arts_counter_timer_start(&c);
  arts_counter_timer_end(&c);
  uint64_t after_second = atomic_load_explicit(&c.count, memory_order_relaxed);
  if (after_second < after_first) {
    arts_printf("FAIL counter_timer_balance: count went backwards across "
                "balanced cycles (%llu -> %llu)\n",
                (unsigned long long)after_first,
                (unsigned long long)after_second);
    return false;
  }

  /* Illegal paths must abort. */
  if (!child_aborts(do_double_start)) {
    arts_printf("FAIL counter_timer_balance: double-start did NOT abort\n");
    return false;
  }
  if (!child_aborts(do_end_without_start)) {
    arts_printf(
        "FAIL counter_timer_balance: end-without-start did NOT abort\n");
    return false;
  }
  return true;
}

void leaf_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    printf("PASS counter_timer_balance\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  arts_edt_create(leaf_edt, 0, NULL, 0, NULL,
                  &(arts_edt_hint_t){.rank = 0,
                                     .group = group,
                                     .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t f = arts_edt_create(
      finale, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  /* Validate the timer balance contract before bringing the runtime up so the
     forked children do not inherit a live runtime. */
  if (!check_timer_contract()) {
    arts_test_fail();
  }
  return arts_rt(argc, argv);
}
