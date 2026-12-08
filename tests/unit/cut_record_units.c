/* SPDX-License-Identifier: Apache-2.0
 *
 * cut_record_units — the cut record's counters under two and three threads.
 *
 * A frame opens a record, charges one unit for each answer before that answer
 * can exist (an answer thread starts taking its unit only after the frame
 * published the charge), drops its own unit last, and sleeps only when its
 * drop did not take the counter to zero.  Over many rounds, each of the
 * record's two counters (the answers' and the CTS's), alone and together:
 *   - exactly one of the frame's drop and the answers' units reports zero;
 *   - the frame's drop reporting zero means every answer already wrote what it
 *     brings and took its unit, and nothing posted;
 *   - otherwise the unit that took the counter to zero posted once, the
 *     frame's sleep returned only after it, and every answer's writes are
 *     visible after the sleep;
 *   - the counters end at zero and the semaphore at zero.
 * A record opened again after a use that set its header (its edge, what it
 * owes the write right, its landing, a queued record's held counts) opens as
 * a fresh one, in either form.
 * A unit or a drop that finds a counter already at zero is an assertion, and
 * so is a unit of the wrong form: a record takes the unit of its form, the
 * answers of a record its frame sleeps on take arts_cut_unit and
 * arts_cut_cts_unit, those of a record in an EDT's queue take
 * arts_edt_queue_unit and, on its CTS counter, arts_edt_queue_cts_unit, and a
 * unit of the other form aborts whether or not it is the record's last, as a
 * queued record's CTS unit does on a counter already at zero (checked in
 * forked children where the runtime library
 * keeps its assertions: this directory compiles every test with NDEBUG unset,
 * so the program learns the library's flags from its registration).
 *
 * Links the runtime library and starts no runtime.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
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
#define MAX_ANSWERS 2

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

enum answer_kind { ANSWER_DUE, ANSWER_CTS };

struct answer_s {
  struct arts_cut_s *cut;
  enum answer_kind kind;
  /* Release store by the frame after the charge, acquire loads here. */
  _Atomic(bool) exposed;
  /* What the answer brings: written before its unit, read by the frame only
   * after the frame's drop or sleep ordered it. */
  uint64_t brought;
  bool zero;
  unsigned int seed;
  pthread_t tid;
};

static void *answer_main(void *arg) {
  struct answer_s *a = (struct answer_s *)arg;
  while (!atomic_load_explicit(&a->exposed, memory_order_acquire)) {
    sched_yield();
  }
  if ((rand_r(&a->seed) & 3u) == 0u) {
    sched_yield();
  }
  a->brought = 1u;
  a->zero =
      a->kind == ANSWER_DUE ? arts_cut_unit(a->cut) : arts_cut_cts_unit(a->cut);
  return NULL;
}

static void maybe_yield(unsigned int *seed) {
  if ((rand_r(seed) & 3u) == 0u) {
    sched_yield();
  }
}

static bool all_brought(const struct answer_s *a, int n) {
  for (int i = 0; i < n; i++) {
    if (a[i].brought != 1u) {
      return false;
    }
  }
  return true;
}

static bool sem_is_zero(struct arts_cut_s *cut) {
  return sem_trywait(&cut->sem) != 0 && errno == EAGAIN;
}

/* One counter: `n` answers of `kind`, the frame's drop, its sleep when the
 * drop did not take the counter to zero.  The other counter is held by the
 * caller. */
static void one_counter(struct arts_cut_s *cut, enum answer_kind kind, int n,
                        unsigned int *seed, int round) {
  struct answer_s a[MAX_ANSWERS];
  for (int i = 0; i < n; i++) {
    a[i].cut = cut;
    a[i].kind = kind;
    atomic_init(&a[i].exposed, false);
    a[i].brought = 0u;
    a[i].zero = false;
    a[i].seed = (unsigned int)rand_r(seed);
    if (pthread_create(&a[i].tid, NULL, answer_main, &a[i]) != 0) {
      fail("pthread_create", round);
    }
  }
  for (int i = 0; i < n; i++) {
    if (kind == ANSWER_DUE) {
      arts_cut_charge(cut, 1u);
    } else if (i == 0) {
      arts_cut_cts_charge(cut);
    } else {
      fail("the CTS counter takes one answer", round);
    }
    atomic_store_explicit(&a[i].exposed, true, memory_order_release);
    maybe_yield(seed);
  }
  bool frame_zero = kind == ANSWER_DUE ? arts_cut_frame_drop(cut)
                                       : arts_cut_cts_frame_drop(cut);
  if (frame_zero) {
    if (!all_brought(a, n)) {
      fail("the frame's drop took the counter to zero before every answer "
           "wrote what it brings",
           round);
    }
  } else {
    arts_db_await_ack(cut);
    if (!all_brought(a, n)) {
      fail("the frame's sleep returned before every answer wrote what it "
           "brings",
           round);
    }
  }
  int zeros = frame_zero ? 1 : 0;
  for (int i = 0; i < n; i++) {
    (void)pthread_join(a[i].tid, NULL);
    zeros += a[i].zero ? 1 : 0;
  }
  if (zeros != 1) {
    fail("the counter did not report zero exactly once", round);
  }
  if (!sem_is_zero(cut)) {
    fail("the semaphore held a post the frame did not sleep for", round);
  }
}

static uint32_t due_of(struct arts_cut_s *cut) {
  return atomic_load_explicit(&cut->due, memory_order_acquire);
}

static uint32_t cts_of(struct arts_cut_s *cut) {
  return atomic_load_explicit(&cut->cts, memory_order_acquire);
}

/* The answers' counter alone: two threads (one answer) and three (two). */
static void answers_only(unsigned int *seed, int round, int n) {
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH, false);
  if (due_of(&cut) != 1u || cts_of(&cut) != 0u) {
    fail("a record opens with due 1 and the CTS counter 0", round);
  }
  one_counter(&cut, ANSWER_DUE, n, seed, round);
  if (due_of(&cut) != 0u) {
    fail("the answers' counter did not end at zero", round);
  }
  arts_cut_close(&cut);
  if (atomic_load_explicit(&cut.done, memory_order_acquire) != 1u) {
    fail("a closed record's done is not 1", round);
  }
}

/* The CTS counter, then the answers' counter on the same record: the frame
 * holds its unit on the answers' counter while it sleeps on the CTS, so that
 * counter cannot reach zero first. */
static void cts_then_answers(unsigned int *seed, int round, int n) {
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH, false);
  one_counter(&cut, ANSWER_CTS, 1, seed, round);
  if (cts_of(&cut) != 0u || due_of(&cut) != 1u) {
    fail("the CTS counter ended at zero with the frame's unit still held",
         round);
  }
  one_counter(&cut, ANSWER_DUE, n, seed, round);
  if (due_of(&cut) != 0u) {
    fail("the answers' counter did not end at zero after the CTS", round);
  }
  arts_cut_close(&cut);
}

/* A record opened again after a use that wrote its header, and that ran to
 * its close: the open leaves nothing of that use, in either form, whatever
 * the use left in `edge` and `hand_back`. */
static void reopen_resets_header(int round) {
  static const uint8_t left[] = {(uint8_t)ARTS_CUT_HAND_BACK_OWED,
                                 (uint8_t)ARTS_CUT_HAND_BACK_CARRIED};
  for (int queued = 0; queued < 2; queued++) {
    for (unsigned int k = 0; k < sizeof(left); k++) {
      struct arts_cut_s cut;
      arts_cut_open(&cut, ARTS_CUT_PUBLISH, queued != 0);
      cut.edge = true;
      cut.hand_back = left[k];
      cut.landing.addr = 1u;
      cut.landing.key = 2u;
      cut.landing.txid = 3u;
      cut.landing.cookie = 4u;
      if (queued) {
        /* Values the open must forget, never released through. */
        cut.q.held.pin = (arts_shared_ptr_t)&cut;
        cut.q.held.source = (arts_shared_ptr_t)&cut;
      }
      if (!arts_cut_frame_drop(&cut)) {
        fail("a record with no answer charged did not end at its frame's "
             "drop",
             round);
      }
      arts_cut_close(&cut);
      arts_cut_open(&cut, ARTS_CUT_GRANT_RETURN, queued != 0);
      if (cut.edge || cut.hand_back != (uint8_t)ARTS_CUT_HAND_BACK_NONE) {
        fail("a record opened again kept its edge or what it owed", round);
      }
      if (due_of(&cut) != 1u || cts_of(&cut) != 0u ||
          atomic_load_explicit(&cut.done, memory_order_acquire) != 0u ||
          cut.site != (uint8_t)ARTS_CUT_GRANT_RETURN ||
          cut.queued != (queued ? 1u : 0u) || cut.landing.addr != 0u ||
          cut.landing.key != 0u || cut.landing.txid != 0u ||
          cut.landing.cookie != 0u) {
        fail("a record opened again kept its counters, site, form or landing",
             round);
      }
      if (queued && (cut.q.held.pin != NULL || cut.q.held.source != NULL)) {
        fail("a queued record opened again kept its held counts", round);
      }
      if (!queued && !sem_is_zero(&cut)) {
        fail("a record opened again has a post on its semaphore", round);
      }
      (void)arts_cut_frame_drop(&cut);
      arts_cut_close(&cut);
    }
  }
}

/* A unit or a drop on a counter that is already zero. */
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
enum second_zero {
  SECOND_UNIT,
  SECOND_DROP,
  SECOND_CTS_UNIT,
  SECOND_CTS_DROP,
  SECOND_COUNT
};

static void second_zero_child(enum second_zero how) {
  struct arts_cut_s cut;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH, false);
  bool first;
  switch (how) {
  case SECOND_UNIT:
  case SECOND_DROP:
    first = arts_cut_frame_drop(&cut);
    break;
  default:
    arts_cut_cts_charge(&cut);
    (void)arts_cut_cts_frame_drop(&cut);
    first = arts_cut_cts_unit(&cut);
    break;
  }
  if (!first) {
    _exit(3);
  }
  switch (how) {
  case SECOND_UNIT:
    (void)arts_cut_unit(&cut);
    break;
  case SECOND_DROP:
    (void)arts_cut_frame_drop(&cut);
    break;
  case SECOND_CTS_UNIT:
    (void)arts_cut_cts_unit(&cut);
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

/* A record takes the unit of its form.  A child opens a queued record by
 * hand, since no queue is involved in the check. */
enum form_case {
  FORM_UNIT_ON_QUEUED,
  FORM_CTS_UNIT_ON_QUEUED,
  FORM_QUEUE_UNIT_ON_PLAIN,
  FORM_UNIT_ON_QUEUED_NOT_LAST,
  FORM_QUEUE_UNIT_ON_PLAIN_NOT_LAST,
  FORM_QUEUE_CTS_UNIT_ON_PLAIN,
  FORM_QUEUE_CTS_UNIT_AT_ZERO,
  FORM_QUEUE_UNIT_ON_QUEUED_NOT_LAST,
  FORM_UNIT_ON_PLAIN_NOT_LAST,
  FORM_QUEUE_CTS_UNIT_ON_QUEUED,
  FORM_COUNT
};

/* The first seven abort; the last three are the controls: the right unit of
 * each form, not the record's last, runs clean, and a queued record's CTS
 * counter reports its zero to its last unit alone. */
static bool form_case_aborts(enum form_case how) {
  return how < FORM_QUEUE_UNIT_ON_QUEUED_NOT_LAST;
}

static void form_child(enum form_case how) {
  struct arts_cut_s cut;
  bool queued = how == FORM_UNIT_ON_QUEUED || how == FORM_CTS_UNIT_ON_QUEUED ||
                how == FORM_UNIT_ON_QUEUED_NOT_LAST ||
                how == FORM_QUEUE_UNIT_ON_QUEUED_NOT_LAST ||
                how == FORM_QUEUE_CTS_UNIT_AT_ZERO ||
                how == FORM_QUEUE_CTS_UNIT_ON_QUEUED;
  arts_cut_open(&cut, ARTS_CUT_PUBLISH, queued);
  switch (how) {
  case FORM_UNIT_ON_QUEUED:
    (void)arts_cut_unit(&cut);
    break;
  case FORM_CTS_UNIT_ON_QUEUED:
    arts_cut_cts_charge(&cut);
    (void)arts_cut_cts_unit(&cut);
    break;
  case FORM_QUEUE_UNIT_ON_PLAIN:
    (void)arts_edt_queue_unit(&cut);
    break;
  case FORM_UNIT_ON_QUEUED_NOT_LAST:
    arts_cut_charge(&cut, 2u);
    (void)arts_cut_unit(&cut);
    break;
  case FORM_QUEUE_UNIT_ON_PLAIN_NOT_LAST:
    arts_cut_charge(&cut, 2u);
    (void)arts_edt_queue_unit(&cut);
    break;
  case FORM_QUEUE_CTS_UNIT_ON_PLAIN:
    /* Charged, so only the form is wrong. */
    arts_cut_cts_charge(&cut);
    (void)arts_edt_queue_cts_unit(&cut);
    break;
  case FORM_QUEUE_CTS_UNIT_AT_ZERO:
    (void)arts_edt_queue_cts_unit(&cut);
    break;
  case FORM_QUEUE_UNIT_ON_QUEUED_NOT_LAST:
    arts_cut_charge(&cut, 2u);
    if (arts_edt_queue_unit(&cut)) {
      _exit(3);
    }
    break;
  case FORM_QUEUE_CTS_UNIT_ON_QUEUED:
    arts_cut_cts_charge(&cut);
    if (arts_edt_queue_cts_unit(&cut) || !arts_edt_queue_cts_unit(&cut)) {
      _exit(3);
    }
    break;
  default:
    arts_cut_charge(&cut, 2u);
    if (arts_cut_unit(&cut)) {
      _exit(3);
    }
    break;
  }
  _exit(0);
}

static void form_is_an_assertion(void) {
  (void)fflush(stdout);
  for (int how = 0; how < FORM_COUNT; how++) {
    pid_t pid = fork();
    if (pid < 0) {
      fail("fork", how);
    }
    if (pid == 0) {
      int null = open("/dev/null", O_WRONLY);
      if (null >= 0) {
        (void)dup2(null, STDERR_FILENO);
      }
      form_child((enum form_case)how);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) {
      fail("waitpid", how);
    }
    bool aborted = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    if (form_case_aborts((enum form_case)how)
            ? !aborted
            : !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
      fail("a unit of the wrong form was not an assertion, or a unit of the "
           "right form was (child index in the round field)",
           how);
    }
  }
}
#endif

int main(void) {
  unsigned int seed = 0x5eedu;
  for (int round = 0; round < ROUNDS; round++) {
    answers_only(&seed, round, 1);
    answers_only(&seed, round, 2);
    cts_then_answers(&seed, round, 1);
  }
  reopen_resets_header(ROUNDS);
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  second_zero_is_an_assertion();
  form_is_an_assertion();
#endif
  finish(0, "PASS cut_record_units");
}
