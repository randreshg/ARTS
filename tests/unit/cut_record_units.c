/* SPDX-License-Identifier: Apache-2.0
 *
 * cut_record_units — the cut record's counters under two threads.
 *
 * A frame opens a record, charges one unit for each answer before that answer
 * can exist (an answer thread starts taking its unit only after the frame
 * published the charge) and drops its own unit last.  Over many rounds, the
 * CTS counter: exactly one of the frame's drop and the CTS's unit reports
 * zero, and the one that does sees what the other wrote before its own (the
 * landing the CTS brings, the gate's version the frame leaves for what
 * follows the zero).
 * A record opened again after a use that set its header (its edge, what it
 * owes the write right, its landing, its held counts) opens as a fresh one.
 * A unit or a drop that finds a counter already at zero is an assertion
 * (checked in forked children where the runtime library keeps its
 * assertions: this directory compiles every test with NDEBUG unset, so the
 * program learns the library's flags from its registration).
 *
 * Links the runtime library and starts no runtime.
 */
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "arts/coherence/coherence.h"
#include "arts/coherence/cut.h"
#include "arts/edt_queue.h"

#define ROUNDS 1000

static _Noreturn void finish(int status, const char *line) {
  (void)puts(line);
  (void)fflush(stdout);
  _exit(status);
}

static void fail(const char *what, int round) {
  (void)printf("FAIL cut_record_units: %s (round %d)\n", what, round);
  (void)fflush(stdout);
  _exit(1);
}

static void maybe_yield(unsigned int *seed) {
  if ((rand_r(seed) & 3u) == 0u) {
    sched_yield();
  }
}

static uint32_t due_of(struct arts_cut_s *cut) {
  return atomic_load_explicit(&cut->due, memory_order_acquire);
}

static uint32_t cts_of(struct arts_cut_s *cut) {
  return atomic_load_explicit(&cut->cts, memory_order_acquire);
}

/* The CTS of a queued record's claimer frame, on a thread of its own. */
struct cts_answer_s {
  struct arts_cut_s *cut;
  _Atomic(bool) exposed;
  bool zero;
  bool saw_frame; /* the zero-taker read the frame's gate version */
  unsigned int seed;
  pthread_t tid;
};

#define CTS_TXID 7u
#define GATE_VERSION 9u

static void *cts_main(void *arg) {
  struct cts_answer_s *a = (struct cts_answer_s *)arg;
  while (!atomic_load_explicit(&a->exposed, memory_order_acquire)) {
    sched_yield();
  }
  if ((rand_r(&a->seed) & 3u) == 0u) {
    sched_yield();
  }
  a->cut->landing.txid = CTS_TXID;
  a->zero = arts_edt_queue_cts_unit(a->cut);
  if (a->zero) {
    a->saw_frame = a->cut->q.gate.version == GATE_VERSION;
  }
  return NULL;
}

/* The CTS counter of a queued record: the frame charges it before the CTS
 * can exist, writes the gate's version, which what follows the zero reads,
 * and drops its own unit; the CTS writes the landing and takes its unit.
 * Nothing sleeps, and the one of the two that takes the counter to zero
 * reads what the other wrote before its own.  The frame's unit on due is
 * dropped last: no answer is charged there. */
static void cts_queued(unsigned int *seed, int round) {
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH);
  cut.q.gate.version = 0u;
  struct cts_answer_s a;
  a.cut = &cut;
  atomic_init(&a.exposed, false);
  a.zero = false;
  a.saw_frame = false;
  a.seed = (unsigned int)rand_r(seed);
  if (pthread_create(&a.tid, NULL, cts_main, &a) != 0) {
    fail("pthread_create", round);
  }
  arts_cut_cts_charge(&cut);
  atomic_store_explicit(&a.exposed, true, memory_order_release);
  maybe_yield(seed);
  cut.q.gate.version = GATE_VERSION;
  bool frame_zero = arts_cut_cts_frame_drop(&cut);
  bool frame_saw = frame_zero && cut.landing.txid == CTS_TXID;
  (void)pthread_join(a.tid, NULL);
  if ((frame_zero ? 1 : 0) + (a.zero ? 1 : 0) != 1) {
    fail("the CTS counter did not report zero exactly once", round);
  }
  if (frame_zero ? !frame_saw : !a.saw_frame) {
    fail("the CTS counter's zero-taker did not see the other's write", round);
  }
  if (cts_of(&cut) != 0u || due_of(&cut) != 1u) {
    fail("the CTS counter ended at zero with the frame's unit on due kept",
         round);
  }
  if (!arts_cut_frame_drop(&cut)) {
    fail("a queued record with no answer charged on due did not end at its "
         "frame's drop",
         round);
  }
  arts_cut_close(&cut);
}

/* A record opened again after a use that wrote its header, and that ran to
 * its close: the open leaves nothing of that use, whatever the use left in
 * `edge` and `hand_back`. */
static void reopen_resets_header(int round) {
  static const uint8_t left[] = {(uint8_t)ARTS_CUT_HAND_BACK_OWED,
                                 (uint8_t)ARTS_CUT_HAND_BACK_CARRIED};
  for (unsigned int k = 0; k < sizeof(left); k++) {
    struct arts_cut_s cut;
    arts_cut_open(&cut, ARTS_CUT_PUBLISH);
    cut.edge = true;
    cut.hand_back = left[k];
    cut.landing.addr = 1u;
    cut.landing.key = 2u;
    cut.landing.txid = 3u;
    cut.landing.cookie = 4u;
    /* Values the open must forget, never released through. */
    cut.q.held.pin = (arts_shared_ptr_t)&cut;
    cut.q.held.source = (arts_shared_ptr_t)&cut;
    if (!arts_cut_frame_drop(&cut)) {
      fail("a record with no answer charged did not end at its frame's drop",
           round);
    }
    arts_cut_close(&cut);
    arts_cut_open(&cut, ARTS_CUT_GRANT_RETURN);
    if (cut.edge || cut.hand_back != (uint8_t)ARTS_CUT_HAND_BACK_NONE) {
      fail("a record opened again kept its edge or what it owed", round);
    }
    if (due_of(&cut) != 1u || cts_of(&cut) != 0u ||
        atomic_load_explicit(&cut.done, memory_order_acquire) != 0u ||
        cut.site != (uint8_t)ARTS_CUT_GRANT_RETURN || cut.landing.addr != 0u ||
        cut.landing.key != 0u || cut.landing.txid != 0u ||
        cut.landing.cookie != 0u) {
      fail("a record opened again kept its counters, site or landing", round);
    }
    if (cut.q.held.pin != NULL || cut.q.held.source != NULL) {
      fail("a record opened again kept its held counts", round);
    }
    (void)arts_cut_frame_drop(&cut);
    arts_cut_close(&cut);
  }
}

/* A unit or a drop on a counter that is already zero. */
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
enum second_zero {
  SECOND_DROP,
  SECOND_CTS_UNIT,
  SECOND_CTS_DROP,
  SECOND_COUNT
};

/* The CTS forms: the second zero after the CTS's unit took the counter to
 * zero (SECOND_CTS_DROP) or after the frame's drop did (SECOND_CTS_UNIT). */
static void second_zero_child(enum second_zero how) {
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH);
  bool first;
  switch (how) {
  case SECOND_DROP:
    first = arts_cut_frame_drop(&cut);
    break;
  case SECOND_CTS_UNIT:
    arts_cut_cts_charge(&cut);
    (void)arts_edt_queue_cts_unit(&cut);
    first = arts_cut_cts_frame_drop(&cut);
    break;
  default:
    arts_cut_cts_charge(&cut);
    (void)arts_cut_cts_frame_drop(&cut);
    first = arts_edt_queue_cts_unit(&cut);
    break;
  }
  if (!first) {
    _exit(3);
  }
  switch (how) {
  case SECOND_DROP:
    (void)arts_cut_frame_drop(&cut);
    break;
  case SECOND_CTS_UNIT:
    (void)arts_edt_queue_cts_unit(&cut);
    break;
  default:
    (void)arts_cut_cts_frame_drop(&cut);
    break;
  }
  _exit(0);
}

static void second_zero_is_an_assertion(void) {
  (void)fflush(stdout);
  for (int how = 0; how < SECOND_COUNT; how++) {
    pid_t pid = fork();
    if (pid < 0) {
      fail("fork", how);
    }
    if (pid == 0) {
      int null = open("/dev/null", O_WRONLY);
      if (null >= 0) {
        (void)dup2(null, STDERR_FILENO);
      }
      second_zero_child((enum second_zero)how);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) {
      fail("waitpid", how);
    }
    if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT) {
      fail("a second zero on a counter was not an assertion (child index in "
           "the round field)",
           how);
    }
  }
}

#endif

int main(void) {
  unsigned int seed = 0x5eedu;
  for (int round = 0; round < ROUNDS; round++) {
    cts_queued(&seed, round);
  }
  reopen_resets_header(ROUNDS);
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  second_zero_is_an_assertion();
#endif
  finish(0, "PASS cut_record_units");
}
