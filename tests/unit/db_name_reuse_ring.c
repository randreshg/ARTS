/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_name_reuse_ring — a ring of data blocks, each created, read by every
 * rank, written, read again and destroyed, comes back to the names its
 * destroys gave back instead of spending a fresh one per block.
 *
 * Iteration i makes a 64-byte block homed on rank 0, created by rank i % 2
 * (rank 0 issues the name on a worker, rank 1 asks rank 0's progress thread
 * to), and fills it with a pattern of i.  Every rank then reads it, a rank
 * (i + 1) % n rewrites it, every rank reads it again and a destroyer on its
 * creator's rank, ordered after those reads and after the creator's
 * completion, destroys it, so the iterations it starts and the run's end
 * follow every operation the creator issued.  Each reader checks every word
 * against its iteration's pattern, so a
 * block that meets a name's earlier life, or an answer for one, reads wrong
 * bytes or ends the run.  The iterations run in lanes of LANES: the
 * iteration i + LANES starts when i's destroy was called, so at most LANES
 * blocks are live and as many destroy rounds are open at once.
 *
 * Arguments: [short].  The long form runs LONG_ITERATIONS iterations and then
 * judges the allocator on rank 0, the block's home: once every round has
 * settled (where the build counts destroy rounds, ARTS_DEBUG_LANDING_BALANCE)
 * the class's frontier is at most
 *     2 * LANES + T * M + E * floor(M / 2) + T * R,
 * T the runtime threads, M the magazine, E the depot entries and R the ring
 * (R = 0 without ARTS_DEBUG_DB_NAME_QUARANTINE), all as the class's geometry
 * has them; every name the program holds is in one of those places or in use,
 * so a runtime that does not give names back spends one per iteration and
 * passes it.  With the quarantine and the destroy-round counts, the rank's
 * count of names issued and not handed back is then the count it had before
 * the first iteration.  The short form runs SHORT_ITERATIONS iterations and
 * judges the values alone.
 *
 * Every access is ordered by happens-before, so every cell, FLUSH included,
 * runs it.  Every wait is bounded at 30 s.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/runtime_state.h"

#define LANES 8u
#define LONG_ITERATIONS 4096u
#define SHORT_ITERATIONS 256u
#define WORDS 8u
#define BLOCK_BYTES (WORDS * sizeof(uint64_t))
#define WAIT_MS 30000L

/* Set by main_edt, read on rank 0 only; the other ranks get the count in a
 * task's parameters. */
static unsigned int g_iterations = LONG_ITERATIONS;
static bool g_judge_names = true;

/* Rank 0's destroy rounds and issued names before the first iteration. */
#if defined(ARTS_DEBUG_LANDING_BALANCE)
static _Atomic(uint64_t) g_base_started;
#endif
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE)
static _Atomic(uint64_t) g_base_issued;
#endif

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static uint64_t pat(unsigned int iter, unsigned int stage, unsigned int w) {
  return ((uint64_t)(iter + 1u) * 0x9E3779B97F4A7C15ull) ^
         ((uint64_t)(stage + 1u) << 56) ^ (uint64_t)w;
}

static void fill(uint64_t *p, unsigned int iter, unsigned int stage) {
  for (unsigned int w = 0; w < WORDS; w++) {
    p[w] = pat(iter, stage, w);
  }
}

static bool holds(const uint64_t *p, unsigned int iter, unsigned int stage) {
  for (unsigned int w = 0; w < WORDS; w++) {
    if (p[w] != pat(iter, stage, w)) {
      return false;
    }
  }
  return true;
}

static unsigned int creator_rank(unsigned int iter) {
  return iter % 2u;
}

static void start_iteration(unsigned int iter, unsigned int total,
                            arts_guid_t lanes_done);

/* runs on every rank, RO.  depv: B, the ordering dependence.  paramv: i,
 * stage the block must hold */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int iter = (unsigned int)paramv[0];
  unsigned int stage = (unsigned int)paramv[1];
  if (depv[0].ptr == NULL ||
      !holds((const uint64_t *)depv[0].ptr, iter, stage)) {
    arts_printf("FAIL: db_name_reuse_ring iteration %u: rank %u read the wrong "
                "bytes at stage %u\n",
                iter, arts_get_current_rank(), stage);
    arts_test_fail();
  }
}

/* runs on a rank other than the home's turn: RW.  depv: B, the first reads.
 * paramv: i */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int iter = (unsigned int)paramv[0];
  if (depv[0].ptr == NULL || !holds((const uint64_t *)depv[0].ptr, iter, 0u)) {
    arts_printf("FAIL: db_name_reuse_ring iteration %u: the writer on rank %u "
                "read the wrong bytes\n",
                iter, arts_get_current_rank());
    arts_test_fail();
    return;
  }
  fill((uint64_t *)depv[0].ptr, iter, 1u);
}

/* runs on the creator's rank.  depv: the second reads, the creator's
 * completion.  paramv: i, B, the lanes' latch, the iteration count */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int iter = (unsigned int)paramv[0];
  unsigned int total = (unsigned int)paramv[3];
  arts_db_destroy((arts_guid_t)paramv[1]);
  if (iter + LANES < total) {
    start_iteration(iter + LANES, total, (arts_guid_t)paramv[2]);
  } else {
    arts_event_satisfy((arts_guid_t)paramv[2], NULL_GUID);
  }
}

/* runs on the creator's rank.  paramv: i, the lanes' latch, the iteration
 * count, this EDT's completion event */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  unsigned int iter = (unsigned int)paramv[0];
  arts_guid_t lanes_done = (arts_guid_t)paramv[1];
  uint64_t total = paramv[2];
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = 0u;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                                 &dh);
  if (g == NULL_GUID || p == NULL) {
    arts_printf("FAIL: db_name_reuse_ring iteration %u: the create returned no "
                "block\n",
                iter);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (arts_guid_get_rank(g) != 0u) {
    arts_printf("FAIL: db_name_reuse_ring iteration %u: the block is not homed "
                "on rank 0\n",
                iter);
    arts_test_fail();
  }
  fill((uint64_t *)p, iter, 0u);
  arts_db_release(g);

  uint64_t pv0[2] = {iter, 0u};
  uint64_t pv1[2] = {iter, 1u};
  arts_guid_t first_done = latch_on(arts_get_current_rank(), (int32_t)n);
  for (unsigned int r = 0; r < n; r++) {
    arts_guid_t rd = edt_on(reader, r, 2, pv0, 1, first_done);
    arts_add_dependence(g, rd, 0, DB_MODE_RO);
  }
  arts_guid_t write_done = latch_on(arts_get_current_rank(), 1);
  arts_guid_t w = edt_on(writer, (iter + 1u) % n, 1, pv0, 2, write_done);
  arts_add_dependence(g, w, 0, DB_MODE_RW);
  arts_add_dependence(first_done, w, 1, DB_MODE_SCALAR);
  arts_guid_t second_done = latch_on(arts_get_current_rank(), (int32_t)n);
  for (unsigned int r = 0; r < n; r++) {
    arts_guid_t rd = edt_on(reader, r, 2, pv1, 2, second_done);
    arts_add_dependence(g, rd, 0, DB_MODE_RO);
    arts_add_dependence(write_done, rd, 1, DB_MODE_SCALAR);
  }
  uint64_t dpv[4] = {iter, (uint64_t)g, (uint64_t)lanes_done, total};
  arts_guid_t d = edt_on(destroyer, arts_get_current_rank(), 4, dpv, 2,
                         NULL_GUID);
  arts_add_dependence(second_done, d, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[3], d, 1, DB_MODE_SCALAR);
}

static void start_iteration(unsigned int iter, unsigned int total,
                            arts_guid_t lanes_done) {
  unsigned int rank = creator_rank(iter);
  arts_guid_t made = latch_on(rank, 1);
  uint64_t pv[4] = {iter, (uint64_t)lanes_done, total, (uint64_t)made};
  (void)edt_on(creator, rank, 4, pv, 0, made);
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_name_reuse_ring %u iterations on %u ranks, "
                "%s\n",
                g_iterations, arts_get_total_ranks(),
                g_judge_names ? "names returned" : "values read");
  }
  arts_shutdown();
}

/* The names' judgement on rank 0.  paramv: the clock at the first poll (0
 * before it) */
static void judge(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] ? paramv[0] : (uint64_t)now_ms();
  bool pending = false;
#if defined(ARTS_DEBUG_LANDING_BALANCE)
  /* started, then outstanding: a zero read once started reached its expected
   * value is the rounds' end, not a zero from before their start. */
  uint64_t started = arts_db_destroy_rounds_started() -
                     atomic_load_explicit(&g_base_started,
                                          memory_order_relaxed);
  if (started > g_iterations) {
    arts_printf("FAIL: db_name_reuse_ring rank 0 started %lu destroy rounds "
                "for %u blocks\n",
                (unsigned long)started, g_iterations);
    arts_test_fail();
    (void)edt_on(finish, 0u, 0, NULL, 0, NULL_GUID);
    return;
  }
  pending = started < g_iterations || arts_db_destroy_rounds_outstanding() != 0;
#endif
  if (pending) {
    if (now_ms() - (long)since > WAIT_MS) {
      arts_printf("FAIL: db_name_reuse_ring rank 0: a destroy round did not "
                  "end\n");
      arts_test_fail();
      (void)edt_on(finish, 0u, 0, NULL, 0, NULL_GUID);
      return;
    }
    uint64_t pv[1] = {since};
    (void)edt_on(judge, 0u, 1, pv, 0, NULL_GUID);
    return;
  }

  unsigned int cls = (unsigned int)arts_db_szhint_encode(BLOCK_BYTES);
  struct arts_db_names_shape_s shape;
  arts_db_names_shape(cls, &shape);
  uint64_t threads = arts_node_info.total_thread_count;
  uint64_t ring = 0u;
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE)
  ring = shape.ring;
#endif
  uint64_t bound = 2u * LANES + threads * shape.magazine +
                   (uint64_t)shape.entries * shape.half + threads * ring;
  uint64_t frontier = arts_db_names_frontier(cls);
  if (frontier > bound) {
    arts_printf("FAIL: db_name_reuse_ring: class %u's frontier is %lu after "
                "%u blocks, above %lu: names did not return\n",
                cls, (unsigned long)frontier, g_iterations,
                (unsigned long)bound);
    arts_test_fail();
  }
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) && defined(ARTS_DEBUG_LANDING_BALANCE)
  uint64_t issued = arts_db_names_issued();
  uint64_t base = atomic_load_explicit(&g_base_issued, memory_order_relaxed);
  if (issued != base) {
    arts_printf("FAIL: db_name_reuse_ring: rank 0 counts %lu names issued and "
                "not handed back after every block was destroyed, %lu before "
                "the first\n",
                (unsigned long)issued, (unsigned long)base);
    arts_test_fail();
  }
#endif
  (void)edt_on(finish, 0u, 0, NULL, 0, NULL_GUID);
}

/* runs on rank 0, once every lane ended its last destroy */
static void after_lanes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (!g_judge_names) {
    (void)edt_on(finish, 0u, 0, NULL, 0, NULL_GUID);
    return;
  }
  uint64_t pv[1] = {0u};
  (void)edt_on(judge, 0u, 1, pv, 0, NULL_GUID);
}

/* runs on rank 0, before any create */
static void baseline(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
#if defined(ARTS_DEBUG_LANDING_BALANCE)
  atomic_store_explicit(&g_base_started, arts_db_destroy_rounds_started(),
                        memory_order_relaxed);
#endif
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE)
  atomic_store_explicit(&g_base_issued, arts_db_names_issued(),
                        memory_order_relaxed);
#endif
  arts_guid_t lanes_done = (arts_guid_t)paramv[0];
  for (unsigned int l = 0; l < LANES && l < g_iterations; l++) {
    start_iteration(l, g_iterations, lanes_done);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  if (argc > 1 && strcmp(argv[1], "short") == 0) {
    g_iterations = SHORT_ITERATIONS;
    g_judge_names = false;
  }
  if (arts_get_total_ranks() < 2u || arts_get_current_rank() != 0u) {
    arts_printf("FAIL: db_name_reuse_ring needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  unsigned int lanes = LANES < g_iterations ? LANES : g_iterations;
  arts_guid_t lanes_done = latch_on(0u, (int32_t)lanes);
  arts_guid_t after = edt_on(after_lanes, 0u, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(lanes_done, after, 0, DB_MODE_SCALAR);
  uint64_t pv[1] = {(uint64_t)lanes_done};
  (void)edt_on(baseline, 0u, 1, pv, 0, NULL_GUID);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
