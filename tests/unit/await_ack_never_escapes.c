/* SPDX-License-Identifier: Apache-2.0
 *
 * await_ack_never_escapes — a remote create's wait for its answer, the one
 * wait of a worker that remains, returns only once the answer's unit has taken
 * the record's count to zero, whatever the rank's end does.
 *
 * The main thread takes the rank's shutdown point (steps 1-2 of the end, with
 * nothing else of it run), then a thread blocks in arts_db_await_ack on a
 * record whose one charged answer has not come.  The wait must still be
 * blocked well after the point was taken, and must return promptly once the
 * answer's unit is taken.
 *
 * Links the runtime library and starts no runtime.
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "arts/coherence/coherence.h"
#include "arts/system/shutdown.h"

static struct arts_cut_s g_cut;
/* Release store after the wait returned, acquire loads by the main thread. */
static _Atomic(bool) g_returned;

static _Noreturn void finish(int status, const char *line) {
  (void)puts(line);
  (void)fflush(stdout);
  _exit(status);
}

static void sleep_ms(long ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
  }
}

static void *waiter(void *arg) {
  (void)arg;
  arts_db_await_ack(&g_cut);
  atomic_store_explicit(&g_returned, true, memory_order_release);
  return NULL;
}

int main(void) {
  arts_exit_process_init();
  if (!arts_exit_take(0, ARTS_EXIT_WIRE)) {
    finish(1, "FAIL await_ack_never_escapes: the shutdown point could not be "
              "taken");
  }
  arts_cut_open(&g_cut, ARTS_CUT_CREATE, false);
  arts_cut_charge(&g_cut, 1u);
  if (arts_cut_frame_drop(&g_cut)) {
    finish(1, "FAIL await_ack_never_escapes: the frame's drop found no answer "
              "owed");
  }
  atomic_init(&g_returned, false);
  pthread_t t;
  if (pthread_create(&t, NULL, waiter, NULL) != 0) {
    finish(1, "FAIL await_ack_never_escapes: pthread_create");
  }
  sleep_ms(2500);
  if (atomic_load_explicit(&g_returned, memory_order_acquire)) {
    finish(1, "FAIL await_ack_never_escapes: the wait returned with no "
              "answer posted");
  }
  if (!arts_cut_unit(&g_cut)) {
    finish(1, "FAIL await_ack_never_escapes: the answer's unit did not take "
              "the count to zero");
  }
  for (int i = 0; i < 100; i++) {
    if (atomic_load_explicit(&g_returned, memory_order_acquire)) {
      (void)pthread_join(t, NULL);
      arts_cut_close(&g_cut);
      finish(0, "PASS await_ack_never_escapes");
    }
    sleep_ms(10);
  }
  finish(1, "FAIL await_ack_never_escapes: the posted wait did not return "
            "within 1 s");
}
