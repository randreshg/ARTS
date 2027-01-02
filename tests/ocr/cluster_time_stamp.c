/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* cluster_time_stamp — arts_get_cluster_time_stamp under launcher=local, where
 * every rank reads one clock and the function equals arts_get_time_stamp().
 *
 * A reading holds when it lies between two of arts_get_time_stamp() around it
 * and is no less than the thread's reading before it.  Readings are made
 *   - in main, before arts_rt;
 *   - by a thread the program started before arts_rt, all through the rank's
 *     startup and the run;
 *   - by two EDTs a worker on every rank, many each.
 * Then an EDT walks the ranks three times: a stamp it carries from one rank to
 * the next is no larger than one taken there.
 */

#include <pthread.h>
#include <stdint.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"

#define READINGS 20000u
#define LAPS 3u

/* One reading, held to the clock around it and to the one before. */
static uint64_t reading(const char *where, uint64_t last) {
  const uint64_t before = arts_get_time_stamp();
  const uint64_t stamp = arts_get_cluster_time_stamp();
  const uint64_t after = arts_get_time_stamp();
  if (stamp < before || stamp > after || stamp < last) {
    arts_printf("FAIL: cluster_time_stamp: %s: %llu lies outside %llu..%llu, "
                "or below %llu\n",
                where, (unsigned long long)stamp, (unsigned long long)before,
                (unsigned long long)after, (unsigned long long)last);
    arts_test_fail();
  }
  return stamp;
}

static _Noreturn void *program_thread(void *arg) {
  (void)arg;
  const struct timespec nap = {.tv_nsec = 50000L};
  uint64_t last = 0;
  for (;;) {
    last = reading("a thread of the program", last);
    (void)nanosleep(&nap, NULL);
  }
}

static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t last = 0;
  for (unsigned int i = 0; i < READINGS; i++) {
    last = reading("an EDT", last);
  }
}

/* paramv: the hops left, the stamp of the rank before */
static void hop(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t stamp = reading("a walk over the ranks", paramv[1]);
  if (paramv[0] == 0u) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: cluster_time_stamp\n");
    }
    arts_shutdown();
  }
  const uint64_t next[2] = {paramv[0] - 1u, stamp};
  const unsigned int rank =
      (arts_get_current_rank() + 1u) % arts_get_total_ranks();
  (void)arts_edt_create(
      hop, 2, next, 0, NULL,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  arts_event_hint_t all =
      ARTS_EVENT_HINT_LATCH((int32_t)(2u * arts_get_total_workers()));
  const arts_guid_t read = arts_event_create(&all);
  const uint64_t walk[2] = {LAPS * ranks, 0u};
  const arts_guid_t first = arts_edt_create(
      hop, 2, walk, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(read, first, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < ranks; r++) {
    const unsigned int workers =
        arts_get_first_worker(r + 1u) - arts_get_first_worker(r);
    for (unsigned int i = 0; i < 2u * workers; i++) {
      arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
      h.rank = r;
      h.completion_event = read;
      (void)arts_edt_create(reader, 0, NULL, 0, NULL, &h);
    }
  }
}

int main(int argc, char **argv) {
  (void)reading("main, before arts_rt", 0);
  pthread_t t;
  if (pthread_create(&t, NULL, program_thread, NULL) != 0) {
    arts_printf("FAIL: cluster_time_stamp: pthread_create\n");
    return 1;
  }
  (void)pthread_detach(t);
  return arts_rt(argc, argv);
}
