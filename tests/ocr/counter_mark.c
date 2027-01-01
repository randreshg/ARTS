/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* counter_mark — arts_counter_mark at the ends of two phases, for the
 * registration's record check of the marks' counter values.
 *
 * Each phase is one chain, every step ordered after the one before by its
 * completion event:
 *   reader  on rank 0: reads the phase's blocks
 *   reader  on the last rank: reads them
 *   mark    on rank 0: arts_counter_mark(<phase>)
 *   mark    on the last rank: arts_counter_mark(<phase>)
 * and then what the phase's creator made to follow it.  Phase 1's blocks are
 * one block that main_edt creates on rank 0, with its five EDTs (the four
 * above and phase 2's creator); phase 2's are three more that its creator
 * creates on rank 0, with its five EDTs (the four above and the creator of
 * the pair).  A creator creates the chain's EDTs last step first, so every
 * one of them exists before the first can run, and creates the blocks before
 * them.  Phase 2's mark on rank 0 spins for 50 ms in its body before the
 * call.
 *
 * The pair: two EDTs on rank 0, made runnable by one event, each of which
 * waits for the other to have started, so that two workers run them, and then
 * calls arts_counter_mark(3); the run ends once both have.  Their creator
 * creates four EDTs: the one that ends the run, the two, and the one whose
 * completion makes the two runnable.
 *
 * So each mark's entry is ordered after everything its phase created and
 * acquired and before anything of the next: rank 0 created one block and five
 * EDTs more at phase 1's marks than before main_edt, and three blocks and
 * five EDTs more at phase 2's marks than at phase 1's; the last rank, when it
 * is another rank, acquired one block from another rank at phase 1's mark and
 * three more at phase 2's.  On one rank both marks of a phase are rank 0's,
 * the second one EDT's completion after the first.  The entry of phase 2's
 * mark on rank 0 is at least the spin later than the entry before it and
 * holds at least the spin more of TIME_EDT_EXEC, from the timer of the body
 * that makes the call.  Both entries of the pair are in the record, each four
 * creations after phase 2's.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define PHASE2_BLOCKS 3u
#define BLOCK_BYTES 256u
#define MARK_SPIN_NS 50000000ull

/* paramv: the byte each block holds; slots: the blocks, then the step
 * before */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  for (uint32_t b = 0; b + 1u < depc; b++) {
    const unsigned char *p = (const unsigned char *)depv[b].ptr;
    if (p == NULL || p[0] != (unsigned char)paramv[0]) {
      arts_printf("FAIL: counter_mark: a reader's block %u does not hold %u\n",
                  b, (unsigned)paramv[0]);
      arts_test_fail();
    }
  }
}

/* paramv: the mark, the nanoseconds to spin before the call */
static void marker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t until = arts_get_time_stamp() + paramv[1];
  while (arts_get_time_stamp() < until) {
  }
  arts_counter_mark((uint32_t)paramv[0]);
}

/* The pair's EDTs that have started */
static _Atomic(unsigned int) g_paired;

static void pair_marker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  atomic_fetch_add_explicit(&g_paired, 1u, memory_order_relaxed);
  while (atomic_load_explicit(&g_paired, memory_order_relaxed) < 2u) {
  }
  marker(paramc, paramv, depc, depv);
}

static void end_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: counter_mark\n");
  }
  arts_shutdown();
}

static arts_guid_t latch(void) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  return arts_event_create(&h);
}

/* The record counts by rank, so each EDT names a worker of its rank. */
static arts_guid_t edt_on_worker(arts_edt_t fn, unsigned int rank,
                                 unsigned int worker, uint64_t p0, uint64_t p1,
                                 uint32_t depc, arts_guid_t done) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = worker;
  h.completion_event = done;
  uint64_t pv[2] = {p0, p1};
  return arts_edt_create(fn, 2, pv, depc, NULL, &h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint64_t p0,
                          uint64_t p1, uint32_t depc, arts_guid_t done) {
  return edt_on_worker(fn, rank, 0u, p0, p1, depc, done);
}

/* Creates `after` behind one phase: its two readers of `blocks` and its two
 * marks, last step first; the mark on rank 0 spins for `spin` first. */
static void phase(uint64_t mark, const arts_guid_t *blocks, uint32_t count,
                  uint64_t byte, uint64_t spin, arts_edt_t after) {
  const unsigned int far = arts_get_total_ranks() - 1u;
  const unsigned int rank_of[2] = {0u, far};
  arts_guid_t done[4];
  for (unsigned int s = 0; s < 4u; s++) {
    done[s] = latch();
  }
  arts_guid_t e = edt_on(after, 0u, mark, 0u, 1, NULL_GUID);
  arts_add_dependence(done[3], e, 0, DB_MODE_SCALAR);
  for (unsigned int s = 2; s-- > 0u;) {
    e = edt_on(marker, rank_of[s], mark, s == 0u ? spin : 0u, 1, done[2u + s]);
    arts_add_dependence(done[1u + s], e, 0, DB_MODE_SCALAR);
  }
  for (unsigned int s = 2; s-- > 0u;) {
    e = edt_on(reader, rank_of[s], byte, 0u, count + 1u, done[s]);
    arts_add_dependence(s == 0u ? NULL_GUID : done[0], e, count,
                        DB_MODE_SCALAR);
    for (uint32_t b = 0; b < count; b++) {
      arts_add_dependence(blocks[b], e, b, DB_MODE_RO);
    }
  }
}

static void create_blocks(arts_guid_t *blocks, uint32_t count, int byte) {
  arts_db_hint_t home0 = {.rank = 0u};
  for (uint32_t b = 0; b < count; b++) {
    void *p = NULL;
    blocks[b] =
        arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
    memset(p, byte, BLOCK_BYTES);
    arts_db_release(blocks[b]);
  }
}

static void nothing(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static arts_guid_t latch_of(int32_t count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  return arts_event_create(&h);
}

static void pair(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t go = latch();
  arts_guid_t both = latch_of(2);
  arts_guid_t e = edt_on(end_step, 0u, 0u, 0u, 1, NULL_GUID);
  arts_add_dependence(both, e, 0, DB_MODE_SCALAR);
  for (unsigned int m = 0; m < 2u; m++) {
    /* The pair's bodies wait for each other: two workers. */
    e = edt_on_worker(pair_marker, 0u, m, 3u, 0u, 1, both);
    arts_add_dependence(go, e, 0, DB_MODE_SCALAR);
  }
  (void)edt_on(nothing, 0u, 0u, 0u, 0, go);
}

static void phase2(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t blocks[PHASE2_BLOCKS];
  create_blocks(blocks, PHASE2_BLOCKS, 2);
  phase(2u, blocks, PHASE2_BLOCKS, 2u, MARK_SPIN_NS, pair);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t block;
  create_blocks(&block, 1u, 1);
  phase(1u, &block, 1u, 1u, 0u, phase2);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
