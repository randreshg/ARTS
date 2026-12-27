/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* rank_threads — every rank knows how many threads every rank runs.
 *
 * Usage: rank_threads <counts>
 *        rank_threads above
 *        rank_threads refused_<how>
 *
 * <counts> names each rank's workers and progress threads, "9+1,3+1,1+2": a
 * rank sets its own two in its environment before the runtime reads them.  A
 * run of one rank takes its configuration as it is, and <counts> says what it
 * must come to.  In each run
 *
 *   counts    every rank gives the same answers, those of <counts>:
 *             arts_get_first_worker for each rank and for the number of ranks,
 *             and arts_get_total_workers; arts_get_workers_per_rank is the
 *             rank's own count;
 *   place     a rank's CPUs begin after as many as the ranks below it run
 *             threads; each worker and progress thread of the run is bound to
 *             one CPU, and no two of them to the same;
 *   rotation  each rank creates two rounds of EDTs with no placement
 *             preference in one body, so they are consecutive steps of its
 *             rotation.  They run on the ranks of the round of <counts>, in
 *             order, from the entry r L / N on (rank r of N, a round of L):
 *             r, r + 1, .. modulo N where the counts are equal.
 *
 * `above` asks for a rank above the number of ranks, which ends the run.
 *
 * refused_<how>: a run of two ranks whose threads do not fit the C CPUs this
 * process may run on, so no main_edt runs.  `alike`: C / 2 + 1 threads each;
 * `sum`: two threads and C - 1, so that the lower rank would fit whatever the
 * other runs; `own`: one rank would fit, and the other alone runs C + 1.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/system/config.h"
#include "arts/system/threads.h"

#define MAX_RANKS 8u
#define MAX_THREADS 64u
#define MAX_ROUND 64u

/* <counts>, read by every rank from the same argument. */
static unsigned int g_ranks;
static unsigned int g_workers[MAX_RANKS];
static unsigned int g_progress[MAX_RANKS];

/* A run that must not start. */
static bool g_refused;

/* Rank 0 alone, whose EDTs write each entry once before the end's latch. */
static unsigned int g_cpu_of[MAX_RANKS][MAX_THREADS];
static unsigned int g_ran_on[MAX_RANKS][2u * MAX_ROUND];
static arts_guid_t g_end;

static void fail(const char *what, uint64_t a, uint64_t b, uint64_t c) {
  arts_printf("FAIL: rank_threads: %s (%llu, %llu, %llu)\n", what,
              (unsigned long long)a, (unsigned long long)b,
              (unsigned long long)c);
  arts_test_fail();
}

static bool read_counts(const char *text) {
  for (g_ranks = 0; g_ranks < MAX_RANKS; text++) {
    char *end = NULL;
    g_workers[g_ranks] = (unsigned int)strtoul(text, &end, 10);
    if (end == text || *end != '+') {
      return false;
    }
    text = end + 1;
    g_progress[g_ranks] = (unsigned int)strtoul(text, &end, 10);
    if (end == text || g_workers[g_ranks] + g_progress[g_ranks] > MAX_THREADS) {
      return false;
    }
    g_ranks++;
    if (*end != ',') {
      return *end == '\0';
    }
    text = end;
  }
  return false;
}

static unsigned int common_divisor(unsigned int a, unsigned int b) {
  return b == 0u ? a : common_divisor(b, a % b);
}

/* The round of g_workers, found turn by turn: of the ranks' next turns whose
 * windows have begun, the one whose window ends first, and of those that end
 * together the lowest rank's. */
static unsigned int make_round(unsigned int *round) {
  unsigned int divisor = 0;
  unsigned int sum = 0;
  for (unsigned int r = 0; r < g_ranks; r++) {
    divisor = common_divisor(g_workers[r], divisor);
    sum += g_workers[r];
  }
  unsigned int had[MAX_RANKS] = {0};
  const unsigned int length = sum / divisor;
  for (unsigned int t = 0; t < length && t < MAX_ROUND; t++) {
    unsigned int best = g_ranks;
    unsigned int best_end = 0;
    for (unsigned int r = 0; r < g_ranks; r++) {
      const unsigned int w = g_workers[r] / divisor;
      const unsigned int begin = had[r] * length / w;
      const unsigned int end = ((had[r] + 1u) * length + w - 1u) / w;
      if (had[r] < w && begin <= t && (best == g_ranks || end < best_end)) {
        best = r;
        best_end = end;
      }
    }
    round[t] = best;
    had[best]++;
  }
  return length;
}

static void ended(void) {
  arts_event_satisfy_slot(g_end, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* On rank 0: [rank, a CPU for each of the rank's threads]. */
static void take_cpus(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 1; i < paramc; i++) {
    g_cpu_of[paramv[0]][i - 1u] = (unsigned int)paramv[i];
  }
  ended();
}

/* On rank 0: [creating rank, step, rank it ran on]. */
static void take_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  g_ran_on[paramv[0]][paramv[1]] = (unsigned int)paramv[2];
  ended();
}

/* One step of a rotation: [creating rank, step]. */
static void step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t p[3] = {paramv[0], paramv[1], arts_get_current_rank()};
  (void)arts_edt_create(take_step, 3, p, 0, NULL,
                        &(arts_edt_hint_t){.rank = 0u});
}

static void check_answers(void) {
  const unsigned int me = arts_get_current_rank();
  unsigned int below = 0;
  for (unsigned int r = 0; r <= g_ranks; r++) {
    if (arts_get_first_worker(r) != below) {
      fail("arts_get_first_worker on a rank (rank, of rank, answer)", me, r,
           arts_get_first_worker(r));
    }
    below += r < g_ranks ? g_workers[r] : 0u;
  }
  if (arts_get_total_workers() != below) {
    fail("arts_get_total_workers on a rank (rank, answer, workers)", me,
         arts_get_total_workers(), below);
  }
  if (arts_get_workers_per_rank() != g_workers[me]) {
    fail("arts_get_workers_per_rank on a rank (rank, answer, workers)", me,
         arts_get_workers_per_rank(), g_workers[me]);
  }
}

/* On every rank: [the length of a round]. */
static void on_rank(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int me = arts_get_current_rank();
  check_answers();

  /* The startup barriers order the thread table's writes before any EDT, and
   * every thread it names runs until the shutdown. */
  const unsigned int threads = g_workers[me] + g_progress[me];
  if (arts_thread_config->thread_count != threads) {
    fail("a rank runs another number of threads (rank, threads, wanted)", me,
         arts_thread_config->thread_count, threads);
    arts_shutdown();
    return;
  }
  unsigned int below = 0;
  for (unsigned int r = 0; r < me; r++) {
    below += g_workers[r] + g_progress[r];
  }
  if (arts_thread_config->pu_offset != below) {
    fail("a rank's CPUs begin elsewhere (rank, offset, threads below)", me,
         arts_thread_config->pu_offset, below);
  }
  uint64_t p[1u + MAX_THREADS] = {me};
  for (unsigned int i = 0; i < threads; i++) {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (pthread_getaffinity_np(arts_thread_handles[i], sizeof(set), &set) !=
            0 ||
        CPU_COUNT(&set) != 1) {
      fail("a thread is not bound to one CPU (rank, thread, CPUs)", me, i,
           (uint64_t)CPU_COUNT(&set));
    }
    while (p[1u + i] < CPU_SETSIZE && !CPU_ISSET(p[1u + i], &set)) {
      p[1u + i]++;
    }
  }
  (void)arts_edt_create(take_cpus, 1u + threads, p, 0, NULL,
                        &(arts_edt_hint_t){.rank = 0u});

  for (uint64_t s = 0; s < 2u * paramv[0]; s++) {
    const uint64_t q[2] = {me, s};
    if (s % 2u == 0u) {
      (void)arts_edt_create(step, 2, q, 0, NULL, NULL);
    } else {
      (void)arts_edt_create(step, 2, q, 0, NULL,
                            &(arts_edt_hint_t){.rank = ARTS_HINT_ANY_RANK});
    }
  }
}

static void check_places(void) {
  static bool taken[CPU_SETSIZE];
  for (unsigned int r = 0; r < g_ranks; r++) {
    for (unsigned int i = 0; i < g_workers[r] + g_progress[r]; i++) {
      const unsigned int cpu = g_cpu_of[r][i];
      if (cpu >= CPU_SETSIZE || taken[cpu]) {
        fail("two threads are bound to one CPU (rank, thread, CPU)", r, i, cpu);
      } else {
        taken[cpu] = true;
      }
    }
  }
}

static void check_rotation(void) {
  unsigned int round[MAX_ROUND];
  const unsigned int length = make_round(round);
  bool equal = true;
  for (unsigned int r = 1; r < g_ranks; r++) {
    equal = equal && g_workers[r] == g_workers[0];
  }
  for (unsigned int r = 0; r < g_ranks; r++) {
    for (unsigned int s = 0; s < 2u * length; s++) {
      const unsigned int want =
          equal ? (r + s) % g_ranks
                : round[((r * length / g_ranks) + s) % length];
      if (g_ran_on[r][s] != want) {
        fail("a step of a rotation ran elsewhere (creator, step, ran on)", r, s,
             g_ran_on[r][s]);
        return;
      }
    }
  }
}

static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  check_places();
  check_rotation();
  if (arts_test_status() == 0) {
    arts_printf("PASS: rank_threads: %u ranks, %u workers\n", g_ranks,
                arts_get_total_workers());
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  if (g_refused) {
    fail("a run whose threads do not fit the CPUs started", ranks,
         arts_get_total_workers(), 0);
    arts_shutdown();
    return;
  }
  if (g_ranks == 0u) {
    const unsigned int answer = arts_get_first_worker(ranks + 1u);
    fail("arts_get_first_worker answered for a rank above the ranks", ranks,
         answer, 0);
    arts_shutdown();
    return;
  }
  unsigned int round[MAX_ROUND];
  const uint64_t length = make_round(round);
  if (ranks != g_ranks || length > MAX_ROUND) {
    fail("the run is not that of the argument (ranks, argument's, round)",
         ranks, g_ranks, length);
    arts_shutdown();
    return;
  }
  arts_event_hint_t h =
      ARTS_EVENT_HINT_LATCH((int32_t)(ranks * (1u + 2u * length)));
  h.rank = 0u;
  g_end = arts_event_create(&h);
  const arts_guid_t end = arts_edt_create(end_edt, 0, NULL, 1, NULL,
                                          &(arts_edt_hint_t){.rank = 0u});
  arts_add_dependence(g_end, end, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < ranks; r++) {
    (void)arts_edt_create(on_rank, 1, &length, 0, NULL,
                          &(arts_edt_hint_t){.rank = r});
  }
}

/* The counts of refused_<how>, with one progress thread a rank. */
static bool refused_counts(const char *how) {
  cpu_set_t set;
  CPU_ZERO(&set);
  if (sched_getaffinity(0, sizeof(set), &set) != 0) {
    return false;
  }
  const unsigned int cpus = (unsigned int)CPU_COUNT(&set);
  g_refused = true;
  g_ranks = 2u;
  g_progress[0] = g_progress[1] = 1u;
  if (strcmp(how, "alike") == 0) {
    g_workers[0] = g_workers[1] = cpus / 2u;
  } else if (strcmp(how, "sum") == 0) {
    g_workers[0] = 1u;
    g_workers[1] = cpus - 2u;
  } else if (strcmp(how, "own") == 0) {
    g_workers[0] = 1u;
    g_workers[1] = cpus;
  } else {
    return false;
  }
  return cpus >= 4u;
}

static bool read_argument(const char *arg) {
  static const char refused[] = "refused_";
  if (strncmp(arg, refused, sizeof(refused) - 1u) == 0) {
    return refused_counts(arg + sizeof(refused) - 1u);
  }
  return strcmp(arg, "above") == 0 || read_counts(arg);
}

int main(int argc, char **argv) {
  if (argc != 2 || !read_argument(argv[1])) {
    (void)fprintf(stderr, "FAIL: rank_threads <workers>+<progress>,...\n");
    return 1;
  }
  const char *rank = getenv("ARTS_RANK");
  const unsigned long me = rank != NULL ? strtoul(rank, NULL, 10) : MAX_RANKS;
  if (me < g_ranks) {
    char text[16];
    (void)snprintf(text, sizeof(text), "%u", g_workers[me]);
    (void)setenv("worker_threads", text, 1);
    (void)snprintf(text, sizeof(text), "%u", g_progress[me]);
    (void)setenv("progress_threads", text, 1);
  }
  return arts_rt(argc, argv);
}
