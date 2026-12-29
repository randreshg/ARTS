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

/// @file excl_announce_at_mark.c
/// @brief Blocks created on another rank than their home, written under the
///        create's hold and released, against the destroy and the accesses
///        that follow the release.
///
/// Round after round, EDTs on the ranks other than rank 0 each create a block
/// homed on rank 0, write every word of it under the create's hold and
/// release it.  A hold a create seeded on another rank than the home has no
/// landing in the home's copy, so where a release carries its bytes to the
/// home (the exclusion arm's PURGE retention in rank memory) it announces
/// them, the home names a landing, and the PUT and the release's commit follow
/// the creator's EDT, which has gone on.  Right after its release each creator
/// starts, by creating it, one of three successors:
///   - a destroyer, on rank 0 or on the creator's rank, which destroys the
///     block at once: its destroy can reach the home before the creator's
///     announce, marking the home while the creator's turn is still counted,
///     so the commit that follows the announce is what tears the home down;
///   - a reader, on rank 0 or on the creator's rank, which requires every word
///     the creator wrote, then releases the block and destroys it;
///   - a writer on the creator's rank, which requires the creator's words and
///     writes others, and a reader after the writer's completion, on rank 0
///     or on the creator's rank, which requires the writer's words, then
///     releases the block and destroys it.
/// Every access is ordered after the release before it, so a reader or writer
/// served before the home committed the creator's turn reads the home's copy
/// as it was before the creator's bytes landed, and fails.  The last round's
/// end may overtake commits still in flight.  Whether a destroy reaches the
/// home first, and whether the end overtakes a commit, is the schedule's: the
/// program is a soak of the orders the runtime and the transport reach.
///
/// Correct behavior is every word as its writer left it, the run ending with
/// status 0 on every rank, and, where the teardown runs, no skip line and no
/// violation from its walk.

#include "arts.h"

#include "../test_failure_status.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#define ROUNDS 12u
#define PER_ROUND 24u
#define WORDS 32u

enum { SHAPE_DESTROY, SHAPE_READ, SHAPE_WRITE, SHAPES };

static uint64_t creator_word(uint64_t round, uint64_t idx, unsigned int k) {
  return 0x1000000000000000ULL | (round << 40) | (idx << 24) | (uint64_t)k;
}

static uint64_t writer_word(uint64_t round, uint64_t idx, unsigned int k) {
  return creator_word(round, idx, k) ^ 0x00ff00ff00ff00ffULL;
}

/* The ranks other than rank 0, in turn. */
static unsigned int away_rank(uint64_t i, unsigned int nranks) {
  return 1u + (unsigned int)(i % (nranks - 1u));
}

/* paramv of the successors: the round, the block's index, the word set the
 * block must hold (0 the creator's, 1 the writer's). */
enum { S_ROUND, S_IDX, S_SET, S_COUNT };

static void check_words(const uint64_t *d, const uint64_t *paramv,
                        const char *who) {
  for (unsigned int k = 0; k < WORDS; k++) {
    uint64_t want =
        paramv[S_SET] ? writer_word(paramv[S_ROUND], paramv[S_IDX], k)
                      : creator_word(paramv[S_ROUND], paramv[S_IDX], k);
    if (d[k] != want) {
      arts_printf("FAIL: excl_announce_at_mark: %s of round %" PRIu64
                  " block %" PRIu64 " read word %u = %" PRIx64
                  ", expected %" PRIx64 "\n",
                  who, paramv[S_ROUND], paramv[S_IDX], k, d[k], want);
      arts_test_fail();
      return;
    }
  }
}

static void destroyer_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

/* Reads the block in slot 0, then releases and destroys it. */
static void reader_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t db = depv[0].guid;
  check_words((const uint64_t *)depv[0].ptr, paramv, "a reader");
  arts_db_release(db);
  arts_db_destroy(db);
}

static void writer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t *d = (uint64_t *)depv[0].ptr;
  check_words(d, paramv, "a writer");
  for (unsigned int k = 0; k < WORDS; k++) {
    d[k] = writer_word(paramv[S_ROUND], paramv[S_IDX], k);
  }
}

/* paramv: the round, the block's index. */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t round = paramv[0];
  uint64_t idx = paramv[1];
  unsigned int self = arts_get_current_rank();
  void *ptr = NULL;
  arts_guid_t db = arts_db_create(&ptr, WORDS * sizeof(uint64_t), ARTS_DB,
                                  ARTS_DB_PROP_NONE,
                                  &(arts_db_hint_t){.rank = 0});
  uint64_t *d = (uint64_t *)ptr;
  for (unsigned int k = 0; k < WORDS; k++) {
    d[k] = creator_word(round, idx, k);
  }
  arts_db_release(db);
  /* Every successor is created after the release, so it is ordered after
   * it; each joins this EDT's group. */
  unsigned int there = ((round + idx / SHAPES) % 2u == 0u) ? 0u : self;
  uint64_t pv[S_COUNT] = {round, idx, 0u};
  switch (idx % SHAPES) {
  case SHAPE_DESTROY: {
    uint64_t name = (uint64_t)db;
    arts_edt_create(
        destroyer_edt, 1, &name, 0, NULL,
        &(arts_edt_hint_t){.rank = there, .worker = ARTS_HINT_ANY_WORKER});
    break;
  }
  case SHAPE_READ: {
    arts_guid_t r = arts_edt_create(
        reader_edt, S_COUNT, pv, 1, NULL,
        &(arts_edt_hint_t){.rank = there, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, r, 0, DB_MODE_RO);
    break;
  }
  default: {
    arts_guid_t done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
    arts_guid_t w =
        arts_edt_create(writer_edt, S_COUNT, pv, 1, NULL,
                        &(arts_edt_hint_t){.rank = self,
                                           .completion_event = done,
                                           .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, w, 0, DB_MODE_RW);
    pv[S_SET] = 1u;
    arts_guid_t r = arts_edt_create(
        reader_edt, S_COUNT, pv, 2, NULL,
        &(arts_edt_hint_t){.rank = there, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, r, 0, DB_MODE_RO);
    arts_add_dependence(done, r, 1, DB_MODE_SCALAR);
    break;
  }
  }
}

static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* Opens round `round` on rank 0, its next step gated on the round's group;
 * after the last round, the end. */
static void open_round(uint64_t round) {
  if (round == ROUNDS) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: excl_announce_at_mark\n");
    }
    arts_shutdown();
    return;
  }
  unsigned int nranks = arts_get_total_ranks();
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  for (uint64_t i = 0; i < PER_ROUND; i++) {
    uint64_t pv[2] = {round, i};
    arts_edt_create(creator_edt, 2, pv, 0, NULL,
                    &(arts_edt_hint_t){.rank = away_rank(i, nranks),
                                       .group = group,
                                       .worker = ARTS_HINT_ANY_WORKER});
  }
  uint64_t next = round + 1u;
  arts_guid_t n = arts_edt_create(
      round_edt, 1, &next, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  open_round(paramv[0]);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("=== excl_announce_at_mark ===\n");
  if (arts_get_total_ranks() < 2u) {
    arts_printf("FAIL: excl_announce_at_mark needs a rank other than the "
                "home\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  open_round(0u);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
