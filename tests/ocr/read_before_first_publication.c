/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/

/// @file read_before_first_publication.c
/// @brief A read acquisition waits for no release: a reader's acquire of a
/// block whose creating EDT still holds it, and has published nothing, is
/// answered while that creator is still running.
///
/// One round, on a block B homed on rank 0 and created by C on rank 1:
///   C creates B (holding it), writes a first pattern, hands B's GUID to a
///   reader R by an RO dependence with no release or publication before it,
///   and then spins, bounded, on a flag of its own rank.  R runs on
///   READER_RANK, reads no byte of B (its bytes are unspecified), checks that
///   its slot names B with a pointer, and satisfies an event that readies a
///   notifier N on rank 1; N sets the flag.  C sees the flag, writes the final
///   pattern and ends, which is B's first publication.  If the bound expires
///   first, R's acquire waited for C's release: FAIL.
/// After C's end a second reader R2 on R's rank must read the final pattern
/// in every word (the first publication wins over what the early read left on
/// that rank), and then a writer W on another rank than C's takes B RW after
/// R2 and checks it again.  Every round uses a fresh block, destroyed after
/// the end of every EDT that held it, the early reader's included.
///
/// Arguments: READER_RANK (0 = the home, a home-local read; another rank = a
/// read request to the home), ROUNDS, and the bound in milliseconds.

#include "../test_failure_status.h"
#include "arts.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define NAME "read_before_first_publication"
#define N_WORDS 512u
#define MAX_ROUNDS 4096u
#define CREATOR_RANK 1u
#define HOME_RANK 0u
#define DEFAULT_ROUNDS 8u
#define DEFAULT_BOUND_MS 30000u

/* Every EDT's paramv starts with the program's settings, which only rank 0's
 * main_edt reads; the words after them are the EDT's own. */
enum { P_ROUND, P_READER, P_ROUNDS, P_BOUND, P_HEAD };

/* Set by N for each round, read by C: both run on the creator's rank. */
static _Atomic(uint32_t) g_flag[MAX_ROUNDS];

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static uint64_t word(uint64_t r, uint64_t stage, uint64_t j) {
  return 0xB100000000000000ull | (r << 32) | (stage << 24) | j;
}

static int check_final(const uint64_t *b, unsigned int r, const char *who) {
  if (b == NULL) {
    printf("FAIL: " NAME " round %u: %s has no pointer\n", r, who);
    arts_test_fail();
    return 0;
  }
  for (unsigned int j = 0; j < N_WORDS; j++) {
    if (b[j] != word(r, 2u, j)) {
      printf("FAIL: " NAME " round %u: %s word %u is 0x%llx, expected the "
             "final pattern 0x%llx\n",
             r, who, j, (unsigned long long)b[j],
             (unsigned long long)word(r, 2u, j));
      arts_test_fail();
      return 0;
    }
  }
  return 1;
}

/* An EDT's paramv: the settings of paramv's head, then up to four words. */
static void fill(uint64_t *p, const uint64_t *cfg, unsigned int r) {
  p[P_ROUND] = r;
  p[P_READER] = cfg[P_READER];
  p[P_ROUNDS] = cfg[P_ROUNDS];
  p[P_BOUND] = cfg[P_BOUND];
}

static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]);

/* paramv: head, the round's completion event of C. */
static void start_round(const uint64_t *cfg, unsigned int r) {
  arts_guid_t cdone = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t p[P_HEAD + 1];
  fill(p, cfg, r);
  p[P_HEAD] = (uint64_t)cdone;
  /* The creator waits for its rank's flag: it and the notifier that sets it
   * name two workers of that rank. */
  arts_edt_create(creator_edt, P_HEAD + 1u, p, 0, NULL,
                  &(arts_edt_hint_t){.rank = CREATOR_RANK,
                                     .completion_event = cdone,
                                     .worker = 0});
}

/* depv: the ends of W and of the early reader, so every hold of the block is
 * released.  paramv: head, block, the completion events of C, R2, W and R. */
static void finish_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int r = (unsigned int)paramv[P_ROUND];
  arts_db_destroy((arts_guid_t)paramv[P_HEAD]);
  for (unsigned int i = 1; i < 5; i++) {
    arts_event_destroy((arts_guid_t)paramv[P_HEAD + i]);
  }
  if (r + 1u < paramv[P_ROUNDS]) {
    start_round(paramv, r + 1u);
    return;
  }
  printf("PASS: " NAME " %u rounds, reader on rank %u\n",
         (unsigned int)paramv[P_ROUNDS], (unsigned int)paramv[P_READER]);
  arts_shutdown();
}

/* depv[0]: the block, RO.  paramv: head, block. */
static void reader2_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)check_final((const uint64_t *)depv[0].ptr,
                    (unsigned int)paramv[P_ROUND], "the second reader");
}

/* depv[0]: the block, RW.  paramv: head. */
static void writer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)check_final((const uint64_t *)depv[0].ptr,
                    (unsigned int)paramv[P_ROUND], "the writer");
}

/* Runs once C has ended, so after B's first publication.  paramv: head, block,
 * the completion events of C and of the early reader. */
static void after_creator_edt(uint32_t paramc, const uint64_t *paramv,
                              uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int r = (unsigned int)paramv[P_ROUND];
  unsigned int reader = (unsigned int)paramv[P_READER];
  arts_guid_t b = (arts_guid_t)paramv[P_HEAD];
  unsigned int writer_rank =
      (reader == 0u && arts_get_total_ranks() > 2u) ? 2u : HOME_RANK;

  arts_guid_t r2done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  arts_guid_t wdone = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t p[P_HEAD + 5];
  fill(p, paramv, r);
  p[P_HEAD] = (uint64_t)b;
  arts_guid_t r2 =
      arts_edt_create(reader2_edt, P_HEAD + 1u, p, 1, NULL,
                      &(arts_edt_hint_t){.rank = reader,
                                         .completion_event = r2done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(b, r2, 0, DB_MODE_RO);
  arts_guid_t w =
      arts_edt_create(writer_edt, P_HEAD, p, 2, NULL,
                      &(arts_edt_hint_t){.rank = writer_rank,
                                         .completion_event = wdone,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(b, w, 0, DB_MODE_RW);
  arts_add_dependence(r2done, w, 1, DB_MODE_SCALAR);

  p[P_HEAD + 1] = paramv[P_HEAD + 1];
  p[P_HEAD + 2] = (uint64_t)r2done;
  p[P_HEAD + 3] = (uint64_t)wdone;
  p[P_HEAD + 4] = paramv[P_HEAD + 2];
  arts_guid_t f = arts_edt_create(
      finish_edt, P_HEAD + 5u, p, 2, NULL,
      &(arts_edt_hint_t){.rank = HOME_RANK, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(wdone, f, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[P_HEAD + 2], f, 1, DB_MODE_SCALAR);
}

/* depv[0]: the block, RO.  paramv: head, block, notify event. */
static void reader_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid != (arts_guid_t)paramv[P_HEAD] || depv[0].ptr == NULL) {
    printf("FAIL: " NAME " round %u: the early reader's slot does not carry "
           "the block with a pointer\n",
           (unsigned int)paramv[P_ROUND]);
    arts_test_fail();
  }
  arts_event_satisfy((arts_guid_t)paramv[P_HEAD + 1], NULL_GUID);
}

/* paramv: head, notify event. */
static void notifier_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_flag[paramv[P_ROUND]], 1u, memory_order_release);
  arts_event_destroy((arts_guid_t)paramv[P_HEAD]);
}

/* paramv: head, completion event of C. */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int r = (unsigned int)paramv[P_ROUND];
  unsigned int reader = (unsigned int)paramv[P_READER];

  void *raw = NULL;
  arts_guid_t b =
      arts_db_create(&raw, N_WORDS * sizeof(uint64_t), ARTS_DB,
                     ARTS_DB_PROP_NONE, &(arts_db_hint_t){.rank = HOME_RANK});
  uint64_t *data = (uint64_t *)raw;
  for (unsigned int j = 0; j < N_WORDS; j++) {
    data[j] = word(r, 1u, j);
  }

  uint64_t p[P_HEAD + 3];
  fill(p, paramv, r);
  arts_guid_t notify = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  p[P_HEAD] = (uint64_t)notify;
  arts_guid_t n = arts_edt_create(
      notifier_edt, P_HEAD + 1u, p, 1, NULL,
      &(arts_edt_hint_t){.rank = CREATOR_RANK,
                         .worker = (arts_get_current_worker() + 1u) %
                                   arts_get_workers_per_rank()});
  arts_add_dependence(notify, n, 0, DB_MODE_SCALAR);

  /* The early reader's end: its hold is released there, and the block's
   * destroy follows it. */
  arts_guid_t rdone = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  p[P_HEAD] = (uint64_t)b;
  p[P_HEAD + 1] = paramv[P_HEAD];
  p[P_HEAD + 2] = (uint64_t)rdone;
  arts_guid_t k = arts_edt_create(
      after_creator_edt, P_HEAD + 3u, p, 1, NULL,
      &(arts_edt_hint_t){.rank = HOME_RANK, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[P_HEAD], k, 0, DB_MODE_SCALAR);

  p[P_HEAD + 1] = (uint64_t)notify;
  arts_guid_t rd =
      arts_edt_create(reader_edt, P_HEAD + 2u, p, 1, NULL,
                      &(arts_edt_hint_t){.rank = reader,
                                         .completion_event = rdone,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(b, rd, 0, DB_MODE_RO);

  long start = now_ms();
  while (atomic_load_explicit(&g_flag[r], memory_order_acquire) == 0u) {
    if (now_ms() - start > (long)paramv[P_BOUND]) {
      printf("FAIL: " NAME " round %u: the reader on rank %u did not run "
             "before the creator's release\n",
             r, reader);
      arts_test_fail();
      break;
    }
  }
  for (unsigned int j = 0; j < N_WORDS; j++) {
    data[j] = word(r, 2u, j);
  }
}

static uint64_t arg_uint(int argc, char **argv, int i, uint64_t dflt) {
  return argc > i ? (uint64_t)strtoull(argv[i], NULL, 10) : dflt;
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  uint64_t cfg[P_HEAD] = {0};
  cfg[P_READER] = arg_uint(argc, argv, 1, 0u);
  cfg[P_ROUNDS] = arg_uint(argc, argv, 2, DEFAULT_ROUNDS);
  cfg[P_BOUND] = arg_uint(argc, argv, 3, DEFAULT_BOUND_MS);
  if (arts_get_total_ranks() < 2u || cfg[P_READER] >= arts_get_total_ranks() ||
      cfg[P_ROUNDS] == 0u || cfg[P_ROUNDS] > MAX_ROUNDS) {
    printf("FAIL: " NAME " needs 2+ ranks, a reader rank of the run and 1 to "
           "%u rounds\n",
           MAX_ROUNDS);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  start_round(cfg, 0u);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
