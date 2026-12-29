/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_named_worker — an EDT whose hint names a worker runs on that worker.
 *
 * Usage: edt_named_worker <mode>
 *   ways    every rank creates EDTs that name each worker of each rank: by the
 *           hint's rank, under a reserved GUID and by
 *           ARTS_HINT_CURRENT_RANK;
 *           and each is made ready in every way there is: at its creation,
 *           with no slot or with every slot given, one of them a block to
 *           acquire; by a later satisfy, of a value or of a block to write; by
 *           the fire of an event with one dependent a worker; by the end of
 *           the EDT whose GUID the creation waits for.  Off the creating rank
 *           each of these reaches the EDT's rank in a message.
 *   held    on every rank an EDT stays in its body on one worker.  EDTs that
 *           name this worker, made there and by the next rank, do not run
 *           while it stays, though every other worker is idle; EDTs whose
 *           hints name no worker are all run by the others.  Then the named
 *           ones run there, in the order made.
 *   order   one worker: the EDTs that name it come before those of its deque,
 *           oldest first, whenever made; the deque's come newest first.  A
 *           destroy of a named EDT that is ready is ignored.
 *   contended  where a block's home opens a write turn only once every read
 *           grant is back, its own rank's included: an EDT asks to write a
 *           block of this rank that an EDT on another worker is reading, so
 *           that one's release, on that worker, makes it ready.
 *   stress  every worker of a rank, held until all are there, names one worker
 *           and all workers, on this rank and others.  A worker counts the
 *           bodies it runs in a plain word of its own.
 *   uneven  rank 0 has fewer workers than rank 1 and names each of rank 1's.
 *   range_<how>  a worker out of range ends the run: with `here` on the rank
 *           that creates, the last one, for an EDT of its own; else on rank 0,
 *           for an EDT the last rank creates there, by the hint's rank
 *           (`rank`), under a reserved GUID (`guid`), where the last rank has
 *           such a worker (`uneven`), and where the creation meets a live EDT
 *           of its GUID (`parked`), which never ends: it is refused as it
 *           arrives.  The smallest number no rank can have (`max`) is refused
 *           where it is named.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"

#define WAIT_NS (20ull * 1000000000ull)
#define SETTLE_NS (20ull * 1000000ull)
#define NOWHERE UINT32_MAX
#define MAX_WORKERS 64u

static const char *g_mode = "?";

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((uint64_t)ts.tv_sec * 1000000000ull) + (uint64_t)ts.tv_nsec;
}

static void fail(const char *what, uint64_t a, uint64_t b) {
  arts_printf("FAIL: edt_named_worker %s: %s (%llu, %llu)\n", g_mode, what,
              (unsigned long long)a, (unsigned long long)b);
  arts_test_fail();
}

static void pass_and_end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_named_worker %s\n", g_mode);
  }
  arts_shutdown();
}

static arts_guid_t latch(unsigned int count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH((int32_t)count);
  h.rank = arts_get_current_rank();
  return arts_event_create(&h);
}

static arts_edt_hint_t named(unsigned int rank, unsigned int worker,
                             arts_guid_t completion) {
  return (arts_edt_hint_t){
      .rank = rank, .completion_event = completion, .worker = worker};
}

static arts_guid_t block_of(uint64_t word) {
  void *ptr = NULL;
  const arts_db_hint_t h = {.rank = ARTS_HINT_CURRENT_RANK};
  arts_guid_t db = arts_db_create(&ptr, sizeof(uint64_t), ARTS_DB, 0, &h);
  *(uint64_t *)ptr = word;
  arts_db_release(db);
  return db;
}

static void judge_place(uint64_t rank, uint64_t worker) {
  if (arts_get_current_worker() != worker) {
    fail("an EDT ran on another worker than it named (named, ran on)", worker,
         arts_get_current_worker());
  }
  if (rank != NOWHERE && arts_get_current_rank() != rank) {
    fail("an EDT ran on another rank (wanted, ran on)", rank,
         arts_get_current_rank());
  }
}

/* ---- ways ---------------------------------------------------------------- */

enum way { READY, GIVEN, SATISFIED, WRITER, FIRED, WAYS };

/* paramv: the rank or NOWHERE, the worker, the word its slot 0 brings. */
static void placed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  judge_place(paramv[0], paramv[1]);
  if (depc != 0u) {
    const uint64_t got = depv[0].mode == DB_MODE_SCALAR
                             ? (uint64_t)depv[0].guid
                             : *(const uint64_t *)depv[0].ptr;
    if (got != paramv[2]) {
      fail("a slot holds another word (wanted, has)", paramv[2], got);
    }
    if (depv[0].mode == DB_MODE_RW) {
      *(uint64_t *)depv[0].ptr = 0u;
    }
  }
}

static void occupant(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

/* One EDT a worker, on the rank the target names: the ranks by number, then the
 * ranks by a reserved GUID, then the calling rank by its sentinel. */
static void name_every_worker(unsigned int target, enum way way,
                              arts_guid_t done) {
  const unsigned int ranks = arts_get_total_ranks();
  const unsigned int workers = arts_get_workers_per_rank();
  const unsigned int rank =
      target < 2u * ranks ? target % ranks : arts_get_current_rank();
  const arts_guid_t fire = way == FIRED ? latch(1) : NULL_GUID;
  for (unsigned int w = 0; w < workers; w++) {
    arts_edt_hint_t h =
        named(target < 2u * ranks ? rank : ARTS_HINT_CURRENT_RANK, w, done);
    if (target < 2u * ranks && target >= ranks) {
      h.guid = arts_guid_reserve(ARTS_GUID_EDT, rank);
      h.rank = ARTS_HINT_CURRENT_RANK;
    }
    uint64_t p[3] = {rank, w, 2u * (w + 1u)};
    arts_edt_dep_t dep = {.mode = DB_MODE_NULL};
    if (way == GIVEN) {
      dep = (arts_edt_dep_t){.guid = block_of(p[2]), .mode = DB_MODE_RO};
    } else if (way == FIRED) {
      p[2] = (uint64_t)NULL_GUID;
    }
    const arts_guid_t e =
        arts_edt_create(placed, 3, p, way == READY ? 0u : 1u, &dep, &h);
    if (way == SATISFIED) {
      arts_edt_satisfy_slot(e, 0, (arts_guid_t)p[2], DB_MODE_SCALAR);
    } else if (way == WRITER) {
      arts_edt_satisfy_slot(e, 0, block_of(p[2]), DB_MODE_RW);
    } else if (way == FIRED) {
      arts_add_dependence(fire, e, 0, DB_MODE_SCALAR);
    }
  }
  if (way == FIRED) {
    arts_event_satisfy_slot(fire, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

/* A create waits behind the live EDT of its GUID, and is installed and made
 * ready by the thread on which that one ends. */
static void name_behind_occupant(arts_guid_t done) {
  const unsigned int here = arts_get_current_rank();
  for (unsigned int w = 0; w < arts_get_workers_per_rank(); w++) {
    const arts_guid_t g = arts_guid_reserve(ARTS_GUID_EDT, here);
    (void)arts_edt_create(
        occupant, 0, NULL, 1, NULL,
        &(arts_edt_hint_t){.guid = g, .worker = ARTS_HINT_ANY_WORKER});
    arts_edt_hint_t h = named(ARTS_HINT_CURRENT_RANK, w, done);
    h.guid = g;
    const uint64_t p[3] = {here, w, 0u};
    (void)arts_edt_create(placed, 3, p, 0, NULL, &h);
    arts_edt_satisfy_slot(g, 0, NULL_GUID, DB_MODE_SCALAR);
  }
}

/* paramv: the latch of every judged EDT. */
static void ways_of_rank(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_guid_t done = (arts_guid_t)paramv[0];
  for (unsigned int t = 0; t <= 2u * arts_get_total_ranks(); t++) {
    for (unsigned int way = 0; way < WAYS; way++) {
      name_every_worker(t, (enum way)way, done);
    }
  }
  name_behind_occupant(done);
}

/* Creates `fn` on every rank with one parameter, a latch on this rank that
 * `last` waits for. */
static void on_every_rank(arts_edt_t fn, unsigned int count, arts_edt_t last) {
  const arts_guid_t done = latch(count);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  const arts_guid_t end = arts_edt_create(last, 0, NULL, 1, NULL, &h);
  arts_add_dependence(done, end, 0, DB_MODE_SCALAR);
  const uint64_t p = (uint64_t)done;
  for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
    h.rank = r;
    (void)arts_edt_create(fn, 1, &p, 0, NULL, &h);
  }
}

/* ---- held ---------------------------------------------------------------- */

#define HELD_NAMED 16u
#define UNNAMED 256u

static _Atomic(bool) g_holding;
static _Atomic(unsigned int) g_named_ran;
static _Atomic(unsigned int) g_unnamed_ran;
static _Atomic(bool) g_sent;
static unsigned int g_next; /* the holder's worker's own */

/* paramv: the rank, the worker, its place among the holder's own or NOWHERE */
static void waits_for_holder(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_place(paramv[0], paramv[1]);
  if (atomic_load_explicit(&g_holding, memory_order_acquire)) {
    fail("a named EDT ran while its worker was in another body", paramv[1],
         arts_get_current_worker());
  }
  if (paramv[2] != NOWHERE && g_next++ != paramv[2]) {
    fail("named EDTs ran in another order than made (place, ran as)", paramv[2],
         g_next - 1u);
  }
  atomic_fetch_add_explicit(&g_named_ran, 1u, memory_order_relaxed);
}

/* paramv: the holder's worker */
static void not_named(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_worker() == paramv[0]) {
    fail("an EDT ran on a worker that was in another body", paramv[0], 0);
  }
  atomic_fetch_add_explicit(&g_unnamed_ran, 1u, memory_order_release);
}

static void all_sent(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_sent, true, memory_order_release);
}

/* paramv: the holder's rank, its worker, the end's latch */
static void sender(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t p[3] = {paramv[0], paramv[1], NOWHERE};
  const arts_edt_hint_t h = named(
      (unsigned int)paramv[0], (unsigned int)paramv[1], (arts_guid_t)paramv[2]);
  for (unsigned int i = 0; i < HELD_NAMED; i++) {
    (void)arts_edt_create(waits_for_holder, 3, p, 0, NULL, &h);
  }
  (void)arts_edt_create(all_sent, 0, NULL, 0, NULL,
                        &(arts_edt_hint_t){.rank = (unsigned int)paramv[0],
                                           .worker = ARTS_HINT_ANY_WORKER});
}

/* paramv: the end's latch */
static void holder(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int here = arts_get_current_rank();
  const unsigned int me = arts_get_current_worker();
  const unsigned int ranks = arts_get_total_ranks();
  atomic_store_explicit(&g_holding, true, memory_order_relaxed);
  const arts_edt_hint_t h =
      named(ARTS_HINT_CURRENT_RANK, me, (arts_guid_t)paramv[0]);
  for (unsigned int i = 0; i < HELD_NAMED; i++) {
    const uint64_t p[3] = {here, me, i};
    (void)arts_edt_create(waits_for_holder, 3, p, 0, NULL, &h);
  }
  const uint64_t to_sender[3] = {here, me, paramv[0]};
  (void)arts_edt_create(sender, 3, to_sender, 0, NULL,
                        &(arts_edt_hint_t){.rank = (here + 1u) % ranks,
                                           .worker = ARTS_HINT_ANY_WORKER});
  /* The hints that name no worker.  The last two leave the rank to the
   * runtime as well: on one rank they stay here. */
  const arts_edt_hint_t defaults = ARTS_EDT_HINT_DEFAULTS;
  const arts_edt_hint_t here_any = {.rank = ARTS_HINT_CURRENT_RANK,
                                    .worker = ARTS_HINT_ANY_WORKER};
  const arts_edt_hint_t here_same_depth = {.rank = ARTS_HINT_CURRENT_RANK,
                                           .worker = ARTS_HINT_ANY_WORKER,
                                           .same_depth = true};
  const arts_edt_hint_t nowhere = {.rank = ARTS_HINT_ANY_RANK,
                                   .worker = ARTS_HINT_ANY_WORKER};
  const arts_edt_hint_t *const hints[] = {&defaults, &here_any,
                                          &here_same_depth, &nowhere, NULL};
  const uint64_t mine = me;
  for (unsigned int i = 0; i < UNNAMED; i++) {
    (void)arts_edt_create(not_named, 1, &mine, 0, NULL,
                          hints[i % (ranks == 1u ? 5u : 3u)]);
  }
  const uint64_t deadline = now_ns() + WAIT_NS;
  while (atomic_load_explicit(&g_unnamed_ran, memory_order_acquire) !=
             UNNAMED ||
         !atomic_load_explicit(&g_sent, memory_order_acquire)) {
    if (now_ns() > deadline) {
      fail("EDTs that name no worker waited for one",
           atomic_load_explicit(&g_unnamed_ran, memory_order_relaxed), UNNAMED);
      break;
    }
  }
  const uint64_t settle = now_ns() + SETTLE_NS;
  while (now_ns() < settle) {
  }
  if (atomic_load_explicit(&g_named_ran, memory_order_relaxed) != 0u) {
    fail("named EDTs ran while their worker was in another body",
         atomic_load_explicit(&g_named_ran, memory_order_relaxed), 0);
  }
  atomic_store_explicit(&g_holding, false, memory_order_release);
}

/* paramv: the end's latch.  The holder's worker is 0 on even ranks, the value
 * a zero-initialised hint holds, and the last on odd ones. */
static void hold_on_rank(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_edt_hint_t h = named(ARTS_HINT_CURRENT_RANK,
                                  arts_get_current_rank() % 2u == 0u
                                      ? 0u
                                      : arts_get_workers_per_rank() - 1u,
                                  NULL_GUID);
  (void)arts_edt_create(holder, 1, paramv, 0, NULL, &h);
}

/* ---- order --------------------------------------------------------------- */

enum { N0, N1, N2, N3, D3, D2, D1, D0, ORDERED };
static unsigned int g_ran; /* the one worker's own */

static void create_ordered(unsigned int place);

/* paramv: its place in the order. */
static void ordered(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  if (g_ran++ != paramv[0]) {
    fail("an EDT ran out of order (its place, ran as)", paramv[0], g_ran - 1u);
  }
  if (paramv[0] == N0) {
    create_ordered(D3);
    create_ordered(N3);
  }
  if (g_ran == ORDERED) {
    pass_and_end(paramc, paramv, depc, depv);
  }
}

static void create_ordered(unsigned int place) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  if (place <= N3) {
    h = named(ARTS_HINT_CURRENT_RANK, 0u, NULL_GUID);
  }
  const uint64_t p = place;
  const arts_guid_t e = arts_edt_create(ordered, 1, &p, 0, NULL, &h);
  if (place == N2) {
    arts_edt_destroy(e);
  }
}

/* ---- contended ----------------------------------------------------------- */

/* [the waiter's worker]: the reader has come to the end of its body. */
static _Atomic(bool) g_read[MAX_WORKERS];

/* paramv: the rank, the worker; slot: the block, for writing */
static void waits_for_reader(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_place(paramv[0], paramv[1]);
  if (!atomic_load_explicit(&g_read[paramv[1]], memory_order_relaxed)) {
    fail("a writer did not wait for the block's reader", paramv[1], 0);
  }
}

/* paramv: the worker its waiter names, the end's latch; slot: the block, for
 * reading */
static void reads_block(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const unsigned int here = arts_get_current_rank();
  if (arts_get_current_worker() == paramv[0]) {
    fail("the reader is on its waiter's worker", paramv[0], 0);
  }
  const uint64_t p[2] = {here, paramv[0]};
  const arts_edt_dep_t dep = {.guid = depv[0].guid, .mode = DB_MODE_RW};
  const arts_edt_hint_t h =
      named(here, (unsigned int)paramv[0], (arts_guid_t)paramv[1]);
  (void)arts_edt_create(waits_for_reader, 2, p, 1, &dep, &h);
  const uint64_t settle = now_ns() + (SETTLE_NS / 20u);
  while (now_ns() < settle) {
  }
  atomic_store_explicit(&g_read[paramv[0]], true, memory_order_relaxed);
}

static void contend_on_rank(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int workers = arts_get_workers_per_rank();
  for (unsigned int w = 0; w < workers; w++) {
    const uint64_t p[2] = {w, paramv[0]};
    const arts_edt_dep_t dep = {.guid = block_of(0u), .mode = DB_MODE_RO};
    const arts_edt_hint_t h =
        named(ARTS_HINT_CURRENT_RANK, (w + 1u) % workers, NULL_GUID);
    (void)arts_edt_create(reads_block, 2, p, 1, &dep, &h);
  }
}

/* ---- uneven -------------------------------------------------------------- */

#define FEW_WORKERS "7"

/* On rank 0.  paramv: the workers of rank 1 */
static void name_far_workers(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int far = (unsigned int)paramv[0];
  if (far <= arts_get_workers_per_rank()) {
    fail("rank 1 has no worker that rank 0 lacks", far,
         arts_get_workers_per_rank());
  }
  const arts_guid_t done = latch(2u * far);
  const arts_edt_hint_t here = ARTS_EDT_HINT_DEFAULTS;
  const arts_guid_t end =
      arts_edt_create(pass_and_end, 0, NULL, 1, NULL, &here);
  arts_add_dependence(done, end, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < 2u * far; i++) {
    arts_edt_hint_t h = named(1u, i / 2u, done);
    if (i % 2u != 0u) {
      h.guid = arts_guid_reserve(ARTS_GUID_EDT, 1u);
    }
    const uint64_t p[3] = {1u, i / 2u, 0u};
    (void)arts_edt_create(placed, 3, p, 0, NULL, &h);
  }
}

static void tell_workers(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t p = arts_get_workers_per_rank();
  (void)arts_edt_create(
      name_far_workers, 1, &p, 0, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
}

/* ---- stress -------------------------------------------------------------- */

#define STEPS 100u
#define FAN 4u
#define PRODUCERS_PER_WORKER 2u

/* [worker]: the bodies it ran, written by that worker alone. */
static struct {
  _Alignas(64) uint64_t ran;
} g_row[MAX_WORKERS];

/* The producers of the first wave that have started, one a worker. */
static _Atomic(unsigned int) g_at_gate;

static uint64_t stress_total(void) {
  return (uint64_t)arts_get_total_workers() * PRODUCERS_PER_WORKER * STEPS;
}

/* paramv: the worker */
static void counted(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_place(NOWHERE, paramv[0]);
  g_row[arts_get_current_worker()].ran++;
}

/* Half of its EDTs name worker 0, half every worker in turn; half of them are
 * this rank's.  paramv: the end's latch, its number on its rank */
static void producer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int here = arts_get_current_rank();
  const unsigned int ranks = arts_get_total_ranks();
  const unsigned int workers = arts_get_workers_per_rank();
  const arts_guid_t db = block_of(1u);
  arts_guid_t fire = NULL_GUID;
  if (paramv[1] < workers) {
    const uint64_t deadline = now_ns() + WAIT_NS;
    atomic_fetch_add_explicit(&g_at_gate, 1u, memory_order_relaxed);
    while (atomic_load_explicit(&g_at_gate, memory_order_relaxed) < workers) {
      if (now_ns() > deadline) {
        fail("the workers did not start together",
             atomic_load_explicit(&g_at_gate, memory_order_relaxed), workers);
        break;
      }
    }
  }
  for (unsigned int i = 0; i < STEPS; i++) {
    const unsigned int kind = (i / FAN) % 4u;
    const uint64_t w =
        i % 2u == 0u ? 0u : ((unsigned int)paramv[1] + i / 2u) % workers;
    const arts_edt_hint_t h =
        named((i / 2u) % 2u == 0u ? here : (here + 1u + i % ranks) % ranks,
              (unsigned int)w, (arts_guid_t)paramv[0]);
    if (kind == 3u && i % FAN == 0u) {
      fire = latch(1);
    }
    const arts_edt_dep_t dep = {.guid = db,
                                .mode = kind == 1u ? DB_MODE_RO : DB_MODE_NULL};
    const arts_guid_t e =
        arts_edt_create(counted, 1, &w, kind == 0u ? 0u : 1u, &dep, &h);
    if (kind == 2u) {
      arts_edt_satisfy_slot(e, 0, NULL_GUID, DB_MODE_SCALAR);
    } else if (kind == 3u) {
      arts_add_dependence(fire, e, 0, DB_MODE_SCALAR);
      if (i % FAN == FAN - 1u) {
        arts_event_satisfy_slot(fire, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
      }
    }
  }
}

static void stress_rank(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int workers = arts_get_workers_per_rank();
  for (unsigned int i = 0; i < workers * PRODUCERS_PER_WORKER; i++) {
    const uint64_t p[2] = {paramv[0], i};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    if (i < workers) {
      h = named(ARTS_HINT_CURRENT_RANK, i, NULL_GUID);
    }
    (void)arts_edt_create(producer, 2, p, 0, NULL, &h);
  }
}

/* paramv: the EDT that takes the sum, its slot */
static void sum_rows(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t sum = 0;
  for (unsigned int w = 0; w < arts_get_workers_per_rank(); w++) {
    if (g_row[w].ran == 0u) {
      fail("a worker ran none of the EDTs that named it", w, 0);
    }
    sum += g_row[w].ran;
  }
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], (uint32_t)paramv[1],
                        (arts_guid_t)sum, DB_MODE_SCALAR);
}

static void judge_sum(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  uint64_t sum = 0;
  for (uint32_t i = 0; i < depc; i++) {
    sum += (uint64_t)depv[i].guid;
  }
  if (sum != stress_total()) {
    fail("the workers ran another number of EDTs (ran, made)", sum,
         stress_total());
  }
  pass_and_end(paramc, paramv, depc, depv);
}

static void stress_end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  uint64_t p[2] = {
      (uint64_t)arts_edt_create(judge_sum, 0, NULL, ranks, NULL, &h), 0u};
  for (unsigned int r = 0; r < ranks; r++) {
    h.rank = r;
    p[1] = r;
    (void)arts_edt_create(sum_rows, 2, p, 0, NULL, &h);
  }
}

/* ---- range --------------------------------------------------------------- */

static void never_runs(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  fail("an EDT that names no worker of a rank ran", 0, 0);
}

/* On rank 0, behind a creation it should have refused. */
static void not_refused(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t settle = now_ns() + (10u * SETTLE_NS);
  while (now_ns() < settle) {
  }
  fail("a creation that parked was not refused", 0, 0);
  arts_shutdown();
}

/* paramv: the GUID of a live EDT of rank 0, or none */
static void out_of_range(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_hint_t h = named(0u, arts_get_workers_per_rank(), NULL_GUID);
  if (strcmp(g_mode, "range_here") == 0) {
    h.rank = ARTS_HINT_CURRENT_RANK;
  } else if (strcmp(g_mode, "range_uneven") == 0) {
    h.worker--;
  } else if (strcmp(g_mode, "range_max") == 0) {
    /* The first number no rank can have: one more is 0 in the EDT's 16 bits,
     * which names no worker. */
    h.worker = 65535u;
  } else if (strcmp(g_mode, "range_parked") == 0) {
    h.guid = (arts_guid_t)paramv[0];
  } else if (strcmp(g_mode, "range_guid") == 0) {
    h.guid = arts_guid_reserve(ARTS_GUID_EDT, 0u);
  }
  (void)arts_edt_create(never_runs, 0, NULL, 0, NULL, &h);
  if (strcmp(g_mode, "range_parked") == 0) {
    (void)arts_edt_create(
        not_refused, 0, NULL, 0, NULL,
        &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  }
  /* Another rank judges its own workers, and ends the run there. */
  if (strcmp(g_mode, "range_here") == 0) {
    fail("a create that names a worker out of range returned", 0, 0);
    arts_shutdown();
  }
}

/* -------------------------------------------------------------------------- */

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  const unsigned int workers = arts_get_workers_per_rank();
  if (strcmp(g_mode, "ways") == 0) {
    on_every_rank(ways_of_rank,
                  ranks * workers * (((2u * ranks) + 1u) * WAYS + 1u),
                  pass_and_end);
  } else if (strcmp(g_mode, "held") == 0) {
    on_every_rank(hold_on_rank, ranks * 2u * HELD_NAMED, pass_and_end);
  } else if (strcmp(g_mode, "order") == 0) {
    static const unsigned int made[] = {D0, N0, D1, N1, N2, D2};
    for (unsigned int i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
      create_ordered(made[i]);
    }
  } else if (strcmp(g_mode, "contended") == 0 && workers <= MAX_WORKERS) {
    on_every_rank(contend_on_rank, ranks * workers, pass_and_end);
  } else if (strcmp(g_mode, "uneven") == 0 && ranks == 2u) {
    (void)arts_edt_create(
        tell_workers, 0, NULL, 0, NULL,
        &(arts_edt_hint_t){.rank = 1u, .worker = ARTS_HINT_ANY_WORKER});
  } else if (strcmp(g_mode, "stress") == 0 && workers <= MAX_WORKERS) {
    on_every_rank(stress_rank, (unsigned int)stress_total(), stress_end);
  } else if (strncmp(g_mode, "range_", 6) == 0) {
    uint64_t live = (uint64_t)NULL_GUID;
    if (strcmp(g_mode, "range_parked") == 0) {
      const arts_guid_t g = arts_guid_reserve(ARTS_GUID_EDT, 0u);
      live = (uint64_t)arts_edt_create(
          occupant, 0, NULL, 1, NULL,
          &(arts_edt_hint_t){.guid = g, .worker = ARTS_HINT_ANY_WORKER});
    }
    (void)arts_edt_create(
        out_of_range, 1, &live, 0, NULL,
        &(arts_edt_hint_t){.rank = ranks - 1u, .worker = ARTS_HINT_ANY_WORKER});
  } else {
    fail("no such mode, or too many workers for it", workers, 0);
    arts_shutdown();
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_mode = argv[1];
  }
  /* A rank reads its worker count from its own environment. */
  const char *rank = getenv("ARTS_RANK");
  if (strstr(g_mode, "uneven") != NULL && rank != NULL &&
      strcmp(rank, "0") == 0) {
    (void)setenv("worker_threads", FEW_WORKERS, 1);
  }
  return arts_rt(argc, argv);
}
