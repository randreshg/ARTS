/* SPDX-License-Identifier: Apache-2.0
 *
 * counter_helper_thread — only a worker or progress thread has a counter row,
 * and what any other thread does is counted nowhere.
 *
 * A thread the runtime did not create runs on rank 0 beside the runtime's own.
 * It notes, for every row, the counters it is about to touch, then
 *   - updates counters of each kind (a count, a byte count, a largest value, a
 *     timer) through the macros every counting site uses;
 *   - ends the run, so that on a run of several ranks it is the thread that
 *     sends the shutdown messages.
 * No row may name that thread's counters, and none of the noted counts may
 * have moved: checked after the updates, and by the exit-status hook, which
 * the end calls before it sends the messages and again after.
 *
 * Nothing else moves the noted counts once they are noted.  The main EDT
 * starts the thread and never returns, so every creation came before the
 * thread, no body ends after it, and rank 0 sends nothing but its answer to
 * the other rank's time-sync request, where a counter is captured
 * periodically, for which the thread waits.  The main EDT's worker therefore
 * never stops either, and the end frees no row a later call of the hook reads.
 */

#include "arts.h"
#include "arts/counter/Preamble.h"
#include "arts/runtime_state.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../counter_rows.h"

static const arts_counter_type_t g_touched[] = {
    NUM_EDT_CREATE, NUM_EDT_MAX_DEPTH, TIME_EDT_EXEC, NUM_REMOTE_SEND,
    BYTES_REMOTE_SENT};
#define TOUCHED (sizeof(g_touched) / sizeof(g_touched[0]))

/* One count a thread and touched counter.  Written by the helper before it
 * arms the hook. */
static uint64_t *g_noted;
static _Atomic(bool) g_armed;
static _Atomic(bool) g_failed;

static uint64_t count_at(unsigned int thread, size_t k) {
  return atomic_load_explicit(
      &arts_node_info.live_counters[thread][g_touched[k]].count,
      memory_order_relaxed);
}

static void check(const char *when) {
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    for (size_t k = 0; k < TOUCHED; k++) {
      uint64_t was = g_noted[(t * TOUCHED) + k];
      uint64_t v = count_at(t, k);
      if (v != was) {
        printf("FAIL counter_helper_thread: %s, %s of thread %u moved from "
               "%llu to %llu\n",
               when, arts_counter_names[g_touched[k]], t,
               (unsigned long long)was, (unsigned long long)v);
        atomic_store_explicit(&g_failed, true, memory_order_relaxed);
      }
    }
  }
}

int arts_app_exit_status(void) {
  if (atomic_load_explicit(&g_armed, memory_order_acquire)) {
    check("at the end");
  }
  return atomic_load_explicit(&g_failed, memory_order_relaxed) ? 1 : 0;
}

/* The answer to the other rank's time-sync request is this rank's one send,
 * and both counts of it are written once. */
static void wait_for_time_sync(void) {
  bool captured = false;
  for (unsigned int i = 0; i < NUM_COUNTER_TYPES; i++) {
    captured = captured || arts_counter_mode_array[i] == 2; /* PERIODIC */
  }
  const struct timespec nap = {.tv_nsec = 1000000L};
  while (captured && arts_get_total_ranks() > 1 &&
         (arts_test_counter_sum(NUM_REMOTE_SEND) == 0 ||
          arts_test_counter_sum(BYTES_REMOTE_SENT) == 0)) {
    (void)nanosleep(&nap, NULL);
  }
}

static void *helper(void *arg) {
  (void)arg;
  wait_for_time_sync();
  const unsigned int threads = arts_node_info.total_thread_count;
  g_noted = (uint64_t *)calloc(threads * TOUCHED, sizeof(*g_noted));
  for (unsigned int t = 0; t < threads; t++) {
    if (arts_node_info.live_counters[t] == arts_thread_local_counters) {
      printf("FAIL counter_helper_thread: row %u is the helper's\n", t);
      atomic_store_explicit(&g_failed, true, memory_order_relaxed);
    }
    for (size_t k = 0; k < TOUCHED; k++) {
      g_noted[(t * TOUCHED) + k] = count_at(t, k);
    }
  }
  INCREMENT_NUM_EDT_CREATE_BY(1000);
  INCREMENT_BYTES_REMOTE_SENT_BY(4096);
  DECREMENT_BYTES_REMOTE_SENT_BY(1024);
  RAISE_NUM_EDT_MAX_DEPTH_TO(1000);
  TIME_EDT_EXEC_START();
  TIME_EDT_EXEC_STOP();
  check("after the helper's updates");
  if (!atomic_load_explicit(&g_failed, memory_order_relaxed)) {
    printf("PASS counter_helper_thread\n");
  }
  atomic_store_explicit(&g_armed, true, memory_order_release);
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  pthread_t t;
  if (pthread_create(&t, NULL, helper, NULL) != 0) {
    printf("FAIL counter_helper_thread: no thread\n");
    atomic_store_explicit(&g_failed, true, memory_order_relaxed);
    arts_shutdown();
  }
  (void)pthread_join(t, NULL); /* the thread ends the run */
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
