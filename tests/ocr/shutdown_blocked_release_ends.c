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

/// @file shutdown_blocked_release_ends.c
/// @brief A release that awaits an answer never gets it when the shutdown
///        overtakes that answer, and every rank still ends.
///
/// A release that publishes, writes back or retires copies awaits an answer,
/// and no release puts its worker to sleep for it: it opens a cut in its EDT's
/// queue (FLUSH's write-back; the publish of VAL and INV under the HOME read
/// source, and under PURGE its hand-back of the write right; under INV with
/// the OWNER read source the round of the rank that holds the write grant,
/// whose INVALIDATEs the copies that rank's list names acknowledge), the call
/// returns, and the EDT's later synchronizing operations and its later
/// operations on the block are held until the answer comes.  A publish flight's
/// acknowledgement completes the flight and answers every waiter whose
/// version it covers; the clear-to-send that
/// names a landing in the home's copy to a releasing rank that holds none,
/// FLUSH's acknowledgement and a PURGE grant return name what awaits them by
/// pointer; under EXCL·PURGE·HOME in rank memory the clear-to-send names the
/// releaser's descriptor, on which the release, which returned at once, left
/// its PUT and its commit.  Once a rank's shutdown begins, that answer may
/// never arrive (its sender has ended, or the answer is dropped at the closed
/// send gate): the operations held behind a cut never run, and a PUT and
/// commit left on a descriptor are never sent, the teardown releasing what
/// they hold.  Nothing
/// on the way out waits for any of them, so every rank still ends, with the
/// status the shutdown gives it.
///
/// First a warmup of completed cross-rank write hand-offs of one block, every
/// hop gated on the previous hop's completion event, in which each release off
/// the home that waits for the home's answer gets it.  Then, waited for by
/// nothing, while an EDT on the home starts the shutdown:
///   - a burst of blocks homed on rank 0, each written once on another rank
///     that has already written it once.  Under the HOME read source's
///     publishing ({VAL,INV}·HOME, either retention) its release flies on the
///     landing the earlier write's acknowledgement left; under FLUSH the burst
///     write's own fetch brings one; under EXCL·PURGE·HOME the grant carries it
///     and nothing acknowledges the release; under INV·OWNER the release
///     moves no bytes and asks for no landing: it joins its rank's round,
///     whose INVALIDATEs the copies its list names acknowledge;
///   - a burst of blocks homed on rank 0 that no rank has written, each first
///     written on another rank.  That rank holds no landing for the block, so
///     under {VAL,INV}·HOME its first payload flight asks the home for one and
///     waits for the clear-to-send, which the shutdown may overtake;
///   - creators on the other ranks, each creating a block homed on rank 0,
///     writing it and releasing it: where the home answers the create with the
///     creator's first credit ({VAL,INV}·HOME, FLUSH, EXCL·PURGE·HOME in rank
///     memory) a release that finds the credit flies on it, and one that comes
///     before the answer asks the home for a landing and returns, its PUT and
///     commit then waiting for the clear-to-send, which the shutdown may
///     overtake; under INV·OWNER, where the home holds no buffer and answers
///     no create, the release moves no bytes and joins its rank's round.
/// Every write is ordered before the next write of its block, so the program
/// is valid under CDAG as well.
///
/// With the argument "contended" the burst is instead every writer of the
/// warmup's block at once, several on each rank, so a release finds its
/// rank's publish of the block already in flight and joins it (under
/// INV·OWNER, its rank's round held, and pushes its entry on it).  Writers of
/// one block with no order among them are outside CDAG; that form runs only
/// where the OCR model holds.
///
/// With the argument "nocreate" the burst leaves the away creators out, so
/// the end leaves no create homed on another rank waiting for a name, the one
/// runtime call a worker still sleeps in: no thread of any rank is still in a
/// runtime call when the end stops it.
///
/// Correct behavior is every rank ending with status 0, a release still
/// unanswered when the shutdown comes included.

#include "arts.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WARMUP 100u
#define BURST 64u

/* A payload word is viewed as an atomic object, which needs a lock-free
 * atomic of the plain type's size. */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2 &&
                   sizeof(_Atomic(unsigned int)) == sizeof(unsigned int),
               "the payload view needs a lock-free unsigned int atomic");

static void rw_bump_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  /* The contended form's writers of one rank overlap. */
  _Atomic(unsigned int) *d = (_Atomic(unsigned int) *)depv[0].ptr;
  if (d != NULL) {
    atomic_fetch_add_explicit(d, 1u, memory_order_relaxed);
  }
}

/* Creates a block homed on rank 0 from the rank it runs on, writes it under
 * the create's hold and releases it. */
static void away_creator_edt(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *ptr = NULL;
  arts_guid_t db =
      arts_db_create(&ptr, sizeof(unsigned int), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  atomic_init((_Atomic(unsigned int) *)ptr, 1u);
  arts_db_release(db);
}

static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* Releases of the burst may still be waiting for their answers; each
   * leaves its record open in its EDT's queue (under EXCL·PURGE·HOME in rank
   * memory, its PUT and commit on its descriptor) until its answer posts or
   * the process ends. */
  arts_printf("PASS: shutdown_blocked_release_ends reached shutdown\n");
  arts_shutdown();
}

static arts_guid_t create_counter(void) {
  void *ptr = NULL;
  arts_guid_t db =
      arts_db_create(&ptr, sizeof(unsigned int), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  atomic_init((_Atomic(unsigned int) *)ptr, 0u);
  arts_db_release(db);
  return db;
}

/* The ranks other than the home, in turn (the home itself on one rank). */
static unsigned int away_rank(unsigned int h, unsigned int nranks) {
  return (nranks > 1u) ? 1u + h % (nranks - 1u) : 0u;
}

static void write_once(arts_guid_t db, unsigned int rank, arts_guid_t group) {
  arts_guid_t e = arts_edt_create(
      rw_bump_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){
          .rank = rank, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, e, 0, DB_MODE_RW);
}

/* The shutdown EDT runs on the home; by the time it is scheduled the
 * burst's releases are in flight. */
static void start_shutdown(void) {
  arts_edt_create(
      shutdown_edt, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
}

/* The program's forms, by argument. */
enum { FORM_PLAIN, FORM_CONTENDED, FORM_NOCREATE };

/* Gated on the pre-burst writes' group.  paramv = the BURST blocks written
 * ahead, then the BURST blocks nobody has written, then the form.  The burst:
 * one more write per written block and a first write per fresh block, off
 * their home, interleaved with the away creators but in the form without
 * them, so every kind of release is in flight when the shutdown comes.  No
 * group: shutdown_edt is its own. */
static void burst_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int nranks = arts_get_total_ranks();
  bool creators = paramv[2u * BURST] != FORM_NOCREATE;
  for (unsigned int h = 0; h < BURST; h++) {
    write_once((arts_guid_t)paramv[h], away_rank(h, nranks), NULL_GUID);
    write_once((arts_guid_t)paramv[BURST + h], away_rank(h, nranks), NULL_GUID);
    if (creators) {
      arts_edt_create(away_creator_edt, 0, NULL, 0, NULL,
                      &(arts_edt_hint_t){.rank = away_rank(h, nranks),
                                         .worker = ARTS_HINT_ANY_WORKER});
    }
  }
  start_shutdown();
}

/* paramv of a warmup round: the round, the warmup's block, the form. */
enum { P_ROUND, P_DB, P_FORM, P_COUNT };

static void warmup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]);

/* Warmup: completed write hand-offs around the ranks, one round at a time,
 * each in a group of its own and the next round gated on it.  A
 * release off the home that waits for the home's answer gets it here, before
 * the shutdown, and where an acknowledgement leaves a landing every rank
 * keeps the one its last acknowledgement left.  After the last round, the
 * burst. */
static void warmup(const uint64_t *paramv) {
  unsigned int nranks = arts_get_total_ranks();
  arts_guid_t db = (arts_guid_t)paramv[P_DB];
  if (paramv[P_ROUND] < WARMUP) {
    arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
    gh.auto_destroy = true;
    arts_guid_t group = arts_event_create(&gh);
    arts_guid_t prev = NULL_GUID;
    for (unsigned int h = 0; h < 2u * nranks; h++) {
      arts_guid_t oe = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
      arts_guid_t e = arts_edt_create(
          rw_bump_edt, 0, NULL, (prev == NULL_GUID) ? 1u : 2u, NULL,
          &(arts_edt_hint_t){.rank = h % nranks,
                             .group = group,
                             .completion_event = oe,
                             .worker = ARTS_HINT_ANY_WORKER});
      arts_add_dependence(db, e, 0, DB_MODE_RW);
      if (prev != NULL_GUID) {
        arts_add_dependence(prev, e, 1, DB_MODE_SCALAR);
      }
      prev = oe;
    }
    uint64_t next[P_COUNT] = {paramv[P_ROUND] + 1u, paramv[P_DB],
                              paramv[P_FORM]};
    arts_guid_t n = arts_edt_create(
        warmup_edt, P_COUNT, next, 1, NULL,
        &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
    arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }

  if (paramv[P_FORM] == FORM_CONTENDED) {
    /* Every writer of the warmup's block at once, several per rank.  No
     * group: shutdown_edt is its own. */
    for (unsigned int h = 0; h < BURST; h++) {
      write_once(db, h % nranks, NULL_GUID);
    }
    start_shutdown();
    return;
  }
  /* Each burst block is written once, ahead of the burst, on the rank that
   * writes it again in the burst; the fresh blocks are written by no rank
   * until the burst. */
  uint64_t blocks[2u * BURST + 1u];
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  for (unsigned int h = 0; h < BURST; h++) {
    arts_guid_t b = create_counter();
    blocks[h] = (uint64_t)b;
    write_once(b, away_rank(h, nranks), group);
    blocks[BURST + h] = (uint64_t)create_counter();
  }
  blocks[2u * BURST] = paramv[P_FORM];
  arts_guid_t n = arts_edt_create(
      burst_edt, 2u * BURST + 1u, blocks, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void warmup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  warmup(paramv);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;

  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  uint64_t form = FORM_PLAIN;
  if (argc > 1 && strcmp(argv[1], "contended") == 0) {
    form = FORM_CONTENDED;
  } else if (argc > 1 && strcmp(argv[1], "nocreate") == 0) {
    form = FORM_NOCREATE;
  }

  arts_printf("=== shutdown_blocked_release_ends%s ===\n",
              form == FORM_CONTENDED  ? " contended"
              : form == FORM_NOCREATE ? " nocreate"
                                      : "");

  uint64_t pv[P_COUNT] = {0u, (uint64_t)create_counter(), form};
  warmup(pv);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
