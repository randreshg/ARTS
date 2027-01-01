/* SPDX-License-Identifier: Apache-2.0
 *
 * Two threads that race one round at a time: the caller's half and the second
 * thread's start together, each after a short delay that varies from round to
 * round, so that every offset of a few hundred nanoseconds comes up.  How often
 * a window is met depends on the CPUs the two run on, by a hundred times and
 * more, and near ones meet it oftenest.  So the second thread takes a CPU near
 * the first one's, another for each tenth of the rounds, in a program and in
 * its control alike.  For the pure units that drive two sides of a
 * store-to-load pair.
 */
#ifndef ARTS_TEST_RACE_ROUNDS_H
#define ARTS_TEST_RACE_ROUNDS_H

#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static _Atomic(uint64_t) race_go, race_done;
static uint64_t race_count;
static void (*race_side)(void);

static void race_spin(unsigned int n) {
  for (volatile unsigned int i = 0; i < n; i++) {
  }
}
/* The CPU of the second thread; -1: the system's choice, where the process may
 * use no other than the first's. */
static int race_cpu = -1;
/* The `nth` nearest by number to the first's of those the process may use. */
static void race_near_cpu(unsigned int nth) {
  cpu_set_t may;
  const int here = sched_getcpu();
  race_cpu = -1;
  if (here < 0 || sched_getaffinity(0, sizeof(may), &may) != 0) {
    return;
  }
  for (int d = 1; d < CPU_SETSIZE; d++) {
    for (int side = -1; side <= 1; side += 2) {
      const int cpu = here + (side * d);
      if (cpu < 0 || cpu >= CPU_SETSIZE || !CPU_ISSET(cpu, &may)) {
        continue;
      }
      race_cpu = cpu;
      if (nth-- == 0u) {
        return;
      }
    }
  }
}

static void *race_second(void *arg) {
  (void)arg;
  if (race_cpu >= 0) {
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(race_cpu, &one);
    (void)pthread_setaffinity_np(pthread_self(), sizeof(one), &one);
  }
  for (uint64_t r = 1; r <= race_count; r++) {
    while (atomic_load_explicit(&race_go, memory_order_acquire) != r) {
    }
    race_spin((unsigned int)(r % 61u));
    race_side();
    atomic_store_explicit(&race_done, r, memory_order_release);
  }
  return NULL;
}

static uint64_t race_on_one_cpu(uint64_t rounds, void (*mine)(void),
                                void (*side)(void), void (*prepare)(void),
                                bool (*settle)(void)) {
  pthread_t t;
  uint64_t hits = 0u;
  race_count = rounds;
  race_side = side;
  atomic_store_explicit(&race_go, 0u, memory_order_relaxed);
  atomic_store_explicit(&race_done, 0u, memory_order_relaxed);
  if (pthread_create(&t, NULL, race_second, NULL) != 0) {
    printf("FAIL: no second thread\n");
    exit(1);
  }
  for (uint64_t r = 1; r <= rounds; r++) {
    prepare();
    atomic_store_explicit(&race_go, r, memory_order_release);
    race_spin((unsigned int)((r / 61u) % 61u));
    mine();
    while (atomic_load_explicit(&race_done, memory_order_acquire) != r) {
    }
    hits += settle();
  }
  pthread_join(t, NULL);
  return hits;
}

/* Runs `rounds` rounds of {mine | side}: `prepare` sets each one up and
 * `settle` judges it, both with no other thread at work; returns how many
 * `settle` returned true for. */
static uint64_t race_rounds(uint64_t rounds, void (*mine)(void),
                            void (*side)(void), void (*prepare)(void),
                            bool (*settle)(void)) {
  uint64_t hits = 0u;
  for (unsigned int part = 0u; part < 10u; part++) {
    race_near_cpu(part);
    hits += race_on_one_cpu((rounds / 10u) + (part < rounds % 10u ? 1u : 0u),
                            mine, side, prepare, settle);
  }
  return hits;
}

#endif /* ARTS_TEST_RACE_ROUNDS_H */
