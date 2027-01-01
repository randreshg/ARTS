/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* group_explicit_members — an explicit group fires after every member and
 * every descendant of a member, and a successor on another rank sees what
 * the opener released before its DECR.
 *
 * main_edt creates a block and writes it, opens a group and creates K members
 * of it on round-robin ranks.  Each member creates a marker and a grandchild
 * on the next rank, which creates a marker too.  A marker runs on rank 0 and
 * names no group, so it inherits its creator's and the group cannot fire
 * before it has run; it counts itself on rank 0.  main_edt wires a checker on
 * rank 0 to the group and a reader on the last rank to the group and,
 * read-only, to the block, releases the block and DECRs the group, then stays
 * in its body until the checker has given its verdict and for a while after.
 * The reader must read the value main_edt wrote, and the checker, which also
 * waits for the reader, must count 2K markers.
 *
 * The opener stays in its body past the checker's shutdown, so the run ends
 * while it is still running: without the release before the DECR it still
 * holds the block then, and its end releases it after the run's end began.
 * Under INV, every read source and retention, that release's round has a copy
 * to retire, the reader's on the last rank, whose acknowledgement never comes
 * once the run ended: the release's record stays open with the retire behind
 * it (the opener has no completion event and no group), and the teardown's
 * walk names both (admitted_edts=1 queued_ops=2), which the fail list
 * rejects.  Under EXCL the reader waits for the opener's write turn, which the
 * opener keeps while it waits for the checker, which waits for the reader: the
 * run never ends, and the time limit fails it.  Under VAL and FLUSH a release
 * at the block's home awaits nothing, and the test passes without it.
 *
 * The opener's stay is counted from the checker's verdict, not from its own
 * DECR: it must end after the other ranks have ended and well before the
 * end's owner stops waiting for the rank's threads, or the teardown's walk,
 * which judges the run, is skipped.  The checker runs on the opener's rank,
 * so one flag of the process carries the verdict.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"

#define K 64u
#define VALUE 0x5EEDF00Dull
#define OPENER_HOLD_NS 500000000L

static _Atomic(uint64_t) g_marks;
static _Atomic(bool) g_checked;

static void marker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_fetch_add_explicit(&g_marks, 1u, memory_order_release);
}

/* paramv, here and in member: main_edt's worker, which the markers' workers
 * avoid, and the member's index, which spreads them over the others. */
static unsigned int marker_worker(const uint64_t *paramv, unsigned int step) {
  unsigned int n = arts_get_workers_per_rank();
  return ((unsigned int)paramv[0] + 1u +
          ((unsigned int)paramv[1] + step) % (n - 1u)) %
         n;
}

static void grandchild(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  (void)arts_edt_create(
      marker, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = marker_worker(paramv, 1u)});
}

static void member(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int next = (arts_get_current_rank() + 1u) % arts_get_total_ranks();
  (void)arts_edt_create(
      marker, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = marker_worker(paramv, 0u)});
  (void)arts_edt_create(
      grandchild, 2, paramv, 0, NULL,
      &(arts_edt_hint_t){.rank = next, .worker = ARTS_HINT_ANY_WORKER});
}

static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *v = (const uint64_t *)depv[1].ptr;
  if (v == NULL || *v != VALUE) {
    arts_printf("FAIL: group_explicit_members: the reader read %llx, want the "
                "opener's %llx\n",
                v ? (unsigned long long)*v : 0ull, (unsigned long long)VALUE);
    arts_test_fail();
  }
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t marks = atomic_load_explicit(&g_marks, memory_order_acquire);
  if (marks != 2u * K) {
    arts_printf("FAIL: group_explicit_members: %llu markers ran before the "
                "group fired, want %u\n",
                (unsigned long long)marks, 2u * K);
    arts_test_fail();
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: group_explicit_members %u markers\n", 2u * K);
  }
  atomic_store_explicit(&g_checked, true, memory_order_release);
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  uint64_t *p = NULL;
  arts_guid_t b = arts_db_create((void **)&p, sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, NULL);
  *p = VALUE;

  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t g = arts_event_create(&gh);
  /* The markers and the checker use rank 0's memory while this body waits:
   * they name a worker of the rank other than this one. */
  uint64_t keep =
      (arts_get_current_worker() + 1u) % arts_get_workers_per_rank();
  uint64_t mine = arts_get_current_worker();
  for (unsigned int i = 0; i < K; i++) {
    uint64_t mp[2] = {mine, i};
    (void)arts_edt_create(member, 2, mp, 0, NULL,
                          &(arts_edt_hint_t){.rank = i % n,
                                             .group = g,
                                             .worker = ARTS_HINT_ANY_WORKER});
  }
  arts_guid_t read_done = arts_event_create(NULL);
  uint64_t rd = read_done;
  arts_guid_t chk = arts_edt_create(
      checker, 0, NULL, 2, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = (unsigned int)keep});
  arts_add_dependence(g, chk, 0, DB_MODE_SCALAR);
  arts_add_dependence(read_done, chk, 1, DB_MODE_SCALAR);
  arts_guid_t rdr = arts_edt_create(
      reader, 1, &rd, 2, NULL,
      &(arts_edt_hint_t){.rank = n - 1u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(g, rdr, 0, DB_MODE_SCALAR);
  arts_add_dependence(b, rdr, 1, DB_MODE_RO);
  arts_db_release(b);
  arts_event_satisfy_slot(g, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);

  while (!atomic_load_explicit(&g_checked, memory_order_acquire)) {
  }
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  do {
    clock_gettime(CLOCK_MONOTONIC, &t1);
  } while ((t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec) <
           OPENER_HOLD_NS);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
