/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_kinds — what the threads of a rank write about each kind of EDT,
 * by the id of the hint, and what a reader makes of it (arts/edt_steal.h),
 * whitebox.
 *
 * Usage: edt_steal_kinds <sums|queue|beyond|looks|pool|none|off>
 *
 * The key edt_steal is set but for off, and rank 1 has two workers.  Every
 * reading is made by a reader of the test's own, which only reads the threads'
 * tables.
 *   sums    bodies of three kinds, on both workers, those of one all naming
 *           their worker: their number and time, in the tables and in the
 *           reader after two sweeps;
 *   queue   EDTs queued by worker 0 while both workers are held, and taken by
 *           worker 1: their counts, before and after;
 *   beyond  the largest id that is kept, and larger ones, which are as none;
 *   looks   the reader's rules on bodies, busy times and halvings made up by
 *           the test, with exact values and no time: when the pool leaves, with
 *           how much, what keeps it and what brings it back;
 *   pool    a serial body leaves the long body once its kind has been quiet for
 *           long enough, and is back for good after another one like it.  The
 *           looks are made by the named thread, which runs no body;
 *   none    a program without ids writes no word of a table;
 *   off     the key unset: no table, and an EDT with an id runs.
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/edt_steal.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/utils/deque.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define US 1000ull
#define MS 1000000ull
#define WAIT_NS (10000ull * MS)

static const char *g_mode;

static void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: edt_steal_kinds %s: rank %u: %s: %llu, want %llu\n",
              g_mode, arts_get_current_rank(), what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}

static void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}

static void at_least(const char *what, uint64_t has, uint64_t least) {
  if (has < least) {
    fail(what, has, least);
  }
}

/* Once a wait has failed the later ones give up at once, so that a failure
 * ends the run. */
static bool gives_up(uint64_t begin) {
  return arts_test_status() != 0 || arts_get_time_stamp() - begin > WAIT_NS;
}

static uint64_t load(_Atomic(uint64_t) *word) {
  return atomic_load_explicit(word, memory_order_acquire);
}

static void reaches(_Atomic(uint64_t) *word, uint64_t least, const char *what) {
  const uint64_t begin = arts_get_time_stamp();
  while (load(word) < least) {
    if (gives_up(begin)) {
      fail(what, load(word), least);
      return;
    }
  }
}

static void pass_time(uint64_t ns) {
  const uint64_t begin = arts_get_time_stamp();
  while (arts_get_time_stamp() - begin < ns) {
  }
}

/* ---- the tables of this rank ---- */

static struct arts_steal_kind_table_s *table_of(unsigned int thread) {
  return arts_node_info.steal_rows[thread].kinds;
}

/* The bodies of a kind timed on this rank, and their time. */
static uint64_t timed_on(unsigned int worker, uint32_t id) {
  return atomic_load_explicit(&table_of(worker)->kind[id].timed,
                              memory_order_relaxed);
}

static uint64_t time_on(unsigned int worker, uint32_t id) {
  return atomic_load_explicit(&table_of(worker)->kind[id].time,
                              memory_order_acquire);
}

static uint64_t timed_here(uint32_t id) {
  return timed_on(0u, id) + timed_on(1u, id);
}

/* The time is what an end writes last. */
static void timed_reaches(uint32_t id, uint64_t least, uint64_t ns) {
  const uint64_t begin = arts_get_time_stamp();
  while (time_on(0u, id) + time_on(1u, id) < ns || timed_here(id) < least) {
    if (gives_up(begin)) {
      fail("bodies timed, of an id", timed_here(id), least);
      return;
    }
  }
}

/* Of every thread: no block is marked but those of `blocks`. */
static void marked(const uint64_t blocks[ARTS_STEAL_KIND_WORDS]) {
  uint64_t all[ARTS_STEAL_KIND_WORDS] = {0u};
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    for (unsigned int w = 0; w < ARTS_STEAL_KIND_WORDS; w++) {
      all[w] |=
          atomic_load_explicit(&table_of(t)->blocks[w], memory_order_relaxed);
    }
  }
  for (unsigned int w = 0; w < ARTS_STEAL_KIND_WORDS; w++) {
    expect("a word of the blocks used", all[w], blocks[w]);
  }
}

/* ---- the reader ---- */

/* Used by one thread of rank 1 at a time, one after another. */
static struct arts_steal_kinds_s g_kinds;
static struct arts_steal_long_s g_long;

static struct arts_steal_kinds_s *new_reader(void) {
  memset(&g_kinds, 0, sizeof(g_kinds));
  return &g_kinds;
}

/* Two sweeps end: the second one began after the call. */
static void sweep(struct arts_steal_kinds_s *k) {
  const uint64_t begin = arts_get_time_stamp();
  const uint64_t sweeps = k->sweeps;
  while (k->sweeps < sweeps + 2u) {
    if (gives_up(begin)) {
      fail("sweeps ended", k->sweeps, sweeps + 2u);
      return;
    }
    arts_steal_kinds_look(k, &g_long, 0u, false);
  }
}

/* ---- bodies ---- */

static _Atomic(uint64_t) g_ran;
static _Atomic(uint64_t) g_holding;
static _Atomic(uint64_t) g_let_go;

/* paramv: how long it lasts */
static void lasting(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  pass_time(paramv[0]);
  atomic_fetch_add_explicit(&g_ran, 1u, memory_order_acq_rel);
}

/* Holds its worker until it is let go. */
static void holding(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_holding, 1u, memory_order_release);
  reaches(&g_let_go, 1u, "a body was not let go");
}

static void edt_on(unsigned int rank, unsigned int worker, uint32_t id,
                   arts_edt_t body, uint64_t param, arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = worker;
  h.id = id;
  h.completion_event = completion;
  (void)arts_edt_create(body, 1, &param, 0, NULL, &h);
}

static void here(unsigned int worker, uint32_t id, arts_edt_t body,
                 uint64_t param) {
  edt_on(ARTS_HINT_CURRENT_RANK, worker, id, body, param, NULL_GUID);
}

static void hold_worker_1(uint32_t id) {
  here(1u, id, holding, 0u);
  reaches(&g_holding, 1u, "worker 1 began no body");
}

/* `body` runs on `rank`, worker 0, after `count` completions of the returned
 * event; `completion` is its own. */
static arts_guid_t then(unsigned int rank, arts_edt_t body, unsigned int count,
                        arts_guid_t completion) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH((int32_t)count);
  const arts_guid_t done = arts_event_create(&eh);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = 0u;
  h.completion_event = completion;
  const uint64_t none = 0u;
  const arts_guid_t next = arts_edt_create(body, 1, &none, 1, NULL, &h);
  arts_add_dependence(done, next, 0, DB_MODE_SCALAR);
  return done;
}

static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_steal_kinds %s\n", g_mode);
  }
  arts_shutdown();
}

/* ---- sums ---- */

#define SUMS_A 5u
#define SUMS_B 3000u
/* Of each kind: those that name no worker, and those that name each one. */
#define SUMS_FREE 10u
#define SUMS_NAMED 5u
#define SUMS_ALL (SUMS_FREE + (2u * SUMS_NAMED))
/* A kind whose every body names a worker, in a block of its own. */
#define SUMS_C 40u
#define SUMS_C_ALL (2u * SUMS_NAMED)
#define SUMS_A_NS (1u * MS)
#define SUMS_B_NS (200u * US)

static void sums_of(struct arts_steal_kinds_s *k, uint32_t id, uint64_t all,
                    uint64_t ns) {
  timed_reaches(id, all, all * ns);
  expect("bodies timed", timed_here(id), all);
  at_least("bodies of worker 0", timed_on(0u, id), SUMS_NAMED);
  at_least("bodies of worker 1", timed_on(1u, id), SUMS_NAMED);
  sweep(k);
  const struct arts_steal_kind_s *kind = &k->kind[id];
  expect("the reader's bodies", kind->timed_seen, all);
  expect("the reader's time", kind->time_seen,
         time_on(0u, id) + time_on(1u, id));
  at_least("the reader's squares", (uint64_t)kind->squares_seen, all * ns * ns);
}

static void check_sums(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  struct arts_steal_kinds_s *k = new_reader();
  sums_of(k, SUMS_A, SUMS_ALL, SUMS_A_NS);
  sums_of(k, SUMS_B, SUMS_ALL, SUMS_B_NS);
  sums_of(k, SUMS_C, SUMS_C_ALL, SUMS_B_NS);
  const uint64_t blocks[ARTS_STEAL_KIND_WORDS] = {
      (uint64_t)1 | (uint64_t)1 << (SUMS_C / ARTS_STEAL_KIND_BLOCK), 0u,
      (uint64_t)1 << 59, 0u};
  marked(blocks);
}

static void main_sums(void) {
  const arts_guid_t ended = then(0u, end, 1u, NULL_GUID);
  const arts_guid_t done =
      then(1u, check_sums, (2u * SUMS_ALL) + SUMS_C_ALL, ended);
  for (unsigned int i = 0; i < SUMS_ALL; i++) {
    const unsigned int worker =
        i < SUMS_FREE ? ARTS_HINT_ANY_WORKER : (i - SUMS_FREE) % 2u;
    edt_on(1u, worker, SUMS_A, lasting, SUMS_A_NS, done);
    edt_on(1u, worker, SUMS_B, lasting, SUMS_B_NS, done);
  }
  for (unsigned int i = 0; i < SUMS_C_ALL; i++) {
    edt_on(1u, i % 2u, SUMS_C, lasting, SUMS_B_NS, done);
  }
}

/* ---- queue ---- */

enum { QUEUE_A = 5, QUEUE_B, QUEUE_NAMED, QUEUE_HOLDER };

/* Over the rank's threads: one puts an EDT down and another takes it. */
static uint64_t queued_of(uint32_t id) {
  uint32_t n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    n += atomic_load_explicit(&table_of(t)->queued[id], memory_order_relaxed);
  }
  return n;
}

static uint64_t deques(void) {
  uint64_t waiting = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    waiting += arts_deque_length(arts_node_info.deque[t]);
  }
  return waiting;
}

/* On worker 0 of rank 1. */
static void check_queue(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  hold_worker_1(QUEUE_HOLDER);
  expect("the id of worker 1's body",
         atomic_load_explicit(&table_of(1u)->running, memory_order_relaxed),
         QUEUE_HOLDER);
  for (unsigned int i = 0; i < 7u; i++) {
    here(ARTS_HINT_ANY_WORKER, QUEUE_A, lasting, 0u);
  }
  for (unsigned int i = 0; i < 3u; i++) {
    here(ARTS_HINT_ANY_WORKER, QUEUE_B, lasting, 0u);
  }
  for (unsigned int i = 0; i < 2u; i++) {
    here(ARTS_HINT_ANY_WORKER, 0u, lasting, 0u);
  }
  here(1u, QUEUE_NAMED, lasting, 0u);

  expect("queued of the first kind", queued_of(QUEUE_A), 7u);
  expect("queued of the second kind", queued_of(QUEUE_B), 3u);
  expect("queued of the kind that names a worker", queued_of(QUEUE_NAMED), 0u);
  expect("queued of the running body's kind", queued_of(QUEUE_HOLDER), 0u);
  expect("EDTs in the deques", deques(), 12u);

  /* Worker 1 takes them all. */
  atomic_store_explicit(&g_let_go, 1u, memory_order_release);
  reaches(&g_ran, 13u, "bodies run");
  timed_reaches(QUEUE_NAMED, 1u, 0u);
  for (uint32_t id = 0; id < ARTS_STEAL_KINDS; id++) {
    expect("queued of a kind at the end", queued_of(id), 0u);
  }
  const uint64_t begin = arts_get_time_stamp();
  while (atomic_load_explicit(&table_of(1u)->running, memory_order_relaxed) !=
         0u) {
    if (gives_up(begin)) {
      fail("the id of an idle worker's body", 1u, 0u);
      return;
    }
  }
}

/* ---- beyond ---- */

#define BEYOND_LAST (ARTS_STEAL_KINDS - 1u)

/* A body whose id is not kept. */
static void unkept(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  expect("the id of a body beyond the ids",
         atomic_load_explicit(&arts_thread_info.steal_row->kinds->running,
                              memory_order_relaxed),
         0u);
  atomic_fetch_add_explicit(&g_ran, 1u, memory_order_acq_rel);
}

/* On worker 0 of rank 1. */
static void check_beyond(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  hold_worker_1(0u);
  here(ARTS_HINT_ANY_WORKER, BEYOND_LAST, lasting, 1u * US);
  here(ARTS_HINT_ANY_WORKER, ARTS_STEAL_KINDS, unkept, 0u);
  here(ARTS_HINT_ANY_WORKER, UINT32_MAX, unkept, 0u);
  expect("queued of the last id", queued_of(BEYOND_LAST), 1u);
  expect("EDTs in the deques", deques(), 3u);
  atomic_store_explicit(&g_let_go, 1u, memory_order_release);
  reaches(&g_ran, 3u, "bodies run");
  timed_reaches(BEYOND_LAST, 1u, 1u);

  const uint64_t blocks[ARTS_STEAL_KIND_WORDS] = {0u, 0u, 0u,
                                                  (uint64_t)1 << 63};
  marked(blocks);
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    const struct arts_steal_kind_table_s *table = table_of(t);
    for (uint32_t id = 0; id < BEYOND_LAST; id++) {
      expect("a count of another id",
             atomic_load_explicit(&table->queued[id], memory_order_relaxed),
             0u);
      expect("a body timed of another id",
             atomic_load_explicit(&table->kind[id].timed, memory_order_relaxed),
             0u);
    }
  }
  expect("bodies timed of the last id", timed_here(BEYOND_LAST), 1u);
  expect("queued of the last id at the end", queued_of(BEYOND_LAST), 0u);
}

/* ---- none, off ---- */

static void check_none(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t blocks[ARTS_STEAL_KIND_WORDS] = {0u};
  marked(blocks);
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    expect("the id of a body in course",
           atomic_load_explicit(&table_of(t)->running, memory_order_relaxed),
           0u);
  }
}

static void check_off(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  expect("rows with the key unset", arts_node_info.steal_rows != NULL, 0u);
  expect("a row with the key unset", arts_thread_info.steal_row != NULL, 0u);
  expect("bodies run", load(&g_ran), 20u);
}

/* Twenty bodies on each rank, then `check` there. */
static void main_plain(arts_edt_t check, uint32_t id) {
  const arts_guid_t ended = then(0u, end, 2u, NULL_GUID);
  for (unsigned int rank = 0; rank < 2u; rank++) {
    const arts_guid_t done = then(rank, check, 20u, ended);
    for (unsigned int i = 0; i < 20u; i++) {
      edt_on(rank, i < 15u ? ARTS_HINT_ANY_WORKER : 0u, id, lasting, 10u * US,
             done);
    }
  }
}

/* ---- looks ---- */

/* On worker 0 of rank 1, beside which nothing runs there: what it writes into
 * its own table is what bodies of these kinds would have left.  All ids lie in
 * one block, so a look is a whole sweep. */
enum { LOOKS_A = 1, LOOKS_B, LOOKS_C, LOOKS_KINDS };
#define LOOKS_NS (10u * MS)
#define LOOKS_SQUARES 1e14

static struct arts_steal_kind_table_s *own_table(void) {
  return arts_thread_info.steal_row->kinds;
}

static void ended(uint32_t id, uint64_t ns) {
  struct arts_steal_kind_row_s *kind = &own_table()->kind[id];
  atomic_store_explicit(
      &kind->timed,
      atomic_load_explicit(&kind->timed, memory_order_relaxed) + 1u,
      memory_order_relaxed);
  atomic_store_explicit(
      &kind->squares,
      atomic_load_explicit(&kind->squares, memory_order_relaxed) +
          ((double)ns * (double)ns),
      memory_order_relaxed);
  atomic_store_explicit(
      &kind->time, atomic_load_explicit(&kind->time, memory_order_relaxed) + ns,
      memory_order_release);
}

/* This worker writes that it begins a body of `id`, which names it. */
static void begins(uint32_t id) {
  struct arts_edt_s edt;
  memset(&edt, 0, sizeof(edt));
  edt.id = id;
  edt.worker = 1u;
  arts_steal_busy(&edt);
}

/* No body of any kind ended, a new reader, and one body of A, which its first
 * look finds. */
static void looks_begin(double s1, double s2) {
  for (uint32_t id = 0; id < LOOKS_KINDS; id++) {
    struct arts_steal_kind_row_s *kind = &own_table()->kind[id];
    atomic_store_explicit(&kind->timed, 0u, memory_order_relaxed);
    atomic_store_explicit(&kind->squares, 0.0, memory_order_relaxed);
    atomic_store_explicit(&kind->time, 0u, memory_order_relaxed);
  }
  (void)new_reader();
  g_long.s1 = s1;
  g_long.s2 = s2;
  ended(LOOKS_A, LOOKS_NS);
}

/* One look at a busy time of `busy`: the pool is then `pool`, the long body's
 * sums `s1` and `s2`. */
static void looks(const char *what, uint64_t busy, bool halved,
                  unsigned int pool, double s1, double s2) {
  const uint64_t sweeps = g_kinds.sweeps;
  if (halved) {
    g_long.s1 /= 2.0;
    g_long.s2 /= 2.0;
  }
  arts_steal_kinds_look(&g_kinds, &g_long, busy, halved);
  expect("sweeps of a look", g_kinds.sweeps - sweeps, 1u);
  expect(what, g_kinds.pool, pool);
  expect(what, (uint64_t)g_long.s1, (uint64_t)s1);
  expect(what, (uint64_t)g_long.s2, (uint64_t)s2);
}

/* The sums with one body of A in them, and without. */
#define WITH 5e7, 1.052e14
#define WITHOUT 4e7, 5.2e12

static void looks_quiet(void) {
  looks_begin(WITH);
  looks("just ended", 0u, false, ARTS_STEAL_POOL_IN, WITH);
  looks("quiet for 3.9 times", 39u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  looks("quiet for 4 times", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  looks("and at the next sweep", 40u * MS, false, ARTS_STEAL_POOL_OUT, WITHOUT);

  /* A body that weighs begins the quiet anew. */
  looks_begin(8e7, 2.052e14);
  looks("just ended, of two", 0u, false, ARTS_STEAL_POOL_IN, 8e7, 2.052e14);
  looks("quiet for 3.9 times, of two", 39u * MS, false, ARTS_STEAL_POOL_IN, 8e7,
        2.052e14);
  ended(LOOKS_B, LOOKS_NS);
  looks("a second ended", 49u * MS, false, ARTS_STEAL_POOL_IN, 8e7, 2.052e14);
  looks("quiet since the first alone", 88u * MS, false, ARTS_STEAL_POOL_IN, 8e7,
        2.052e14);
  looks("quiet since the second", 129u * MS, false, ARTS_STEAL_POOL_IN, 8e7,
        2.052e14);
  looks("and at the next sweep, of two", 129u * MS, false, ARTS_STEAL_POOL_OUT,
        6e7, 5.2e12);
}

static void looks_waits(void) {
  looks_begin(WITH);
  looks("just ended", 0u, false, ARTS_STEAL_POOL_IN, WITH);
  arts_steal_queued(0u, 0u, LOOKS_A);
  looks("one is queued", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  arts_steal_kind_gone(LOOKS_A);
  begins(LOOKS_A);
  g_kinds.scan_ns = 0u;
  looks("one runs", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  /* The first of its kind, which nobody has timed. */
  begins(LOOKS_B);
  g_kinds.scan_ns = 0u;
  looks("a new kind runs", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  begins(0u);
  g_kinds.scan_ns = 0u;
  looks("none waits", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  begins(LOOKS_B);
  g_kinds.scan_ns = 0u;
  looks("one runs between", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  begins(0u);
  g_kinds.scan_ns = 0u;
  looks("none waits again", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  g_kinds.scan_ns = 0u;
  looks("nor at the next sweep", 40u * MS, false, ARTS_STEAL_POOL_OUT, WITHOUT);
}

/* What leaves, and what comes back, was halved with the sums. */
static void looks_halved(void) {
  looks_begin(WITH);
  looks("just ended", 0u, false, ARTS_STEAL_POOL_IN, WITH);
  looks("halved within", 20u * MS, true, ARTS_STEAL_POOL_IN, 2.5e7, 5.26e13);
  looks("quiet for 4 times, halved", 40u * MS, false, ARTS_STEAL_POOL_IN, 2.5e7,
        5.26e13);
  looks("half leaves", 40u * MS, false, ARTS_STEAL_POOL_OUT, 2e7, 2.6e12);
  looks("halved without", 40u * MS, true, ARTS_STEAL_POOL_OUT, 1e7, 1.3e12);
  looks("halved again", 40u * MS, true, ARTS_STEAL_POOL_OUT, 5e6, 6.5e11);
  ended(LOOKS_B, LOOKS_NS);
  looks("a quarter of it is back", 40u * MS, false, ARTS_STEAL_POOL_DONE,
        5e6 + (LOOKS_NS / 8.0), 6.5e11 + (LOOKS_SQUARES / 8.0));
}

/* An eighth of the pool's time, the body's own in it. */
static void looks_weighs(void) {
  looks_begin(WITH);
  looks("just ended", 0u, false, ARTS_STEAL_POOL_IN, WITH);
  looks("quiet for 4 times", 40u * MS, false, ARTS_STEAL_POOL_IN, WITH);
  looks("and at the next sweep", 40u * MS, false, ARTS_STEAL_POOL_OUT, WITHOUT);
  ended(LOOKS_B, 1u * MS);
  looks("a body below an eighth", 41u * MS, false, ARTS_STEAL_POOL_OUT,
        WITHOUT);
  ended(LOOKS_C, 2u * MS);
  looks("a body above an eighth", 43u * MS, false, ARTS_STEAL_POOL_DONE, WITH);
}

static void check_looks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* The block's bit, with nothing queued. */
  arts_steal_queued(0u, 0u, LOOKS_A);
  arts_steal_kind_gone(LOOKS_A);
  looks_quiet();
  looks_waits();
  looks_halved();
  looks_weighs();
}

/* ---- pool ---- */

/* The bodies run one after another, each made by the one before it, in
 * stretches that the looking thread starts.  A flat step makes bodies until
 * their time in it is so many times the time of the pool, as the tables have
 * both, so that a body that lasts longer than asked for moves no verdict.  The
 * long bodies are long beside a stall that goes unnoticed.  The last stretch is
 * long enough for a second departure, were there one. */
#define POOL_FLAT 10u
#define POOL_FIRST 9u
#define POOL_SECOND 16u
#define POOL_LONG_NS (20u * MS)
static const struct pool_step_s {
  uint32_t id;
  unsigned int times; /* 0: one body */
  uint64_t ns;
  unsigned int stretch;
} pool_steps[] = {
    {11u, 0u, 0u, 0u},
    {12u, 0u, 0u, 0u},
    {13u, 0u, 0u, 0u},
    {14u, 0u, 0u, 0u},
    {15u, 0u, 0u, 0u},
    {POOL_FIRST, 0u, POOL_LONG_NS, 0u},
    {POOL_FLAT, 2u, 100u * US, 0u},
    {POOL_FLAT, 5u, 100u * US, 1u},
    {POOL_SECOND, 0u, POOL_LONG_NS, 2u},
    {POOL_FLAT, 5u, 100u * US, 3u},
};
#define POOL_STEPS ((unsigned int)(sizeof(pool_steps) / sizeof(pool_steps[0])))
#define POOL_STRETCHES 4u

static uint64_t time_here(uint32_t id) {
  return time_on(0u, id) + time_on(1u, id);
}

static uint64_t pool_time(void) {
  uint64_t sum = 0;
  for (uint32_t id = POOL_FIRST; id <= POOL_SECOND; id++) {
    sum += id != POOL_FLAT ? time_here(id) : 0u;
  }
  return sum;
}

/* Written before g_pool_set is, read after it. */
static arts_guid_t g_pool_head[POOL_STRETCHES];
static arts_guid_t g_pool_next; /* waits for the series' end */
static _Atomic(uint64_t) g_pool_set;
static _Atomic(uint64_t) g_pool_ended; /* the stretches whose bodies ran */
/* The series says nothing more: its bodies that have not begun do nothing. */
static _Atomic(uint64_t) g_pool_spoiled;
static void pool_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* `from`: the flat bodies' time as the step began. */
static arts_guid_t pool_edt(unsigned int step, uint64_t from, uint32_t depc) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = ARTS_HINT_CURRENT_RANK;
  h.id = pool_steps[step].id;
  const uint64_t p[2] = {step, from};
  return arts_edt_create(pool_body, 2, p, depc, NULL, &h);
}

/* paramv: its step, and `from`; 0: it is the first of the step */
static void pool_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int step = (unsigned int)paramv[0];
  const struct pool_step_s *s = &pool_steps[step];
  const uint64_t flat = time_here(POOL_FLAT);
  const uint64_t from = paramv[1] != 0u ? paramv[1] : flat + 1u;
  const bool spoiled = load(&g_pool_spoiled) != 0u;
  pass_time(spoiled ? 0u : s->ns);
  if (spoiled) {
    (void)atomic_fetch_add_explicit(&g_pool_ended, 1u, memory_order_release);
  } else if (flat + 1u < from + (s->times * pool_time())) {
    (void)pool_edt(step, from, 0u);
  } else if (step + 1u < POOL_STEPS &&
             pool_steps[step + 1u].stretch == s->stretch) {
    (void)pool_edt(step + 1u, 0u, 0u);
  } else {
    (void)atomic_fetch_add_explicit(&g_pool_ended, 1u, memory_order_release);
  }
}

#define POOL_WARM 100u

/* Bodies before any look, so that the first ones looked at are as short as they
 * can be.  paramv: how many follow */
static void pool_warm(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (paramv[0] != 0u) {
    here(ARTS_HINT_ANY_WORKER, 0u, pool_warm, paramv[0] - 1u);
  } else {
    atomic_store_explicit(&g_pool_set, 1u, memory_order_release);
  }
}

/* What this worker's bodies of the series left in its tables: another series
 * begins as the first did. */
static void pool_forget(void) {
  struct arts_steal_kind_table_s *kinds = arts_thread_info.steal_row->kinds;
  for (uint32_t id = POOL_FIRST; id <= POOL_SECOND; id++) {
    struct arts_steal_kind_row_s *kind = &kinds->kind[id];
    kind->begun = 0u;
    atomic_store_explicit(&kind->timed, 0u, memory_order_relaxed);
    atomic_store_explicit(&kind->squares, 0.0, memory_order_relaxed);
    atomic_store_explicit(&kind->time, 0u, memory_order_release);
  }
}

static void pool_set(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]);

/* On worker 1.  paramv: the end's latch */
static void pool_anew(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  pool_forget();
  atomic_store_explicit(&g_pool_ended, 0u, memory_order_release);
  atomic_store_explicit(&g_pool_spoiled, 0u, memory_order_release);
  pool_set(paramc, paramv, depc, depv);
}

/* On worker 0, the series over.  Slot 0: whether another one follows. */
static void pool_next(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid == NULL_GUID) {
    arts_event_satisfy_slot((arts_guid_t)paramv[0], NULL_GUID,
                            ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }
  pool_forget();
  here(1u, 0u, pool_anew, paramv[0]);
}

/* paramv: the end's latch */
static void pool_set(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  for (unsigned int step = 0; step < POOL_STEPS; step++) {
    const unsigned int stretch = pool_steps[step].stretch;
    if (step == 0u || stretch != pool_steps[step - 1u].stretch) {
      g_pool_head[stretch] = pool_edt(step, 0u, 1u);
    }
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = ARTS_HINT_CURRENT_RANK;
  h.worker = 0u;
  g_pool_next = arts_edt_create(pool_next, 1, paramv, 1, NULL, &h);
  here(ARTS_HINT_ANY_WORKER, 0u, pool_warm, POOL_WARM);
}

/* On rank 0.  paramv: the end's latch */
static void pool_timed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  edt_on(1u, 0u, 0u, pool_set, paramv[0], NULL_GUID);
}

#ifdef ARTS_DEBUG_INJECTION
/* A host that takes the worker off its CPU makes the body in course a long one,
 * and one that takes the looking thread off gives it a look at many bodies at
 * once: for this long such a stall moves no verdict.  A longer one ends the
 * series, which is made again until one was judged whole; the test fails if
 * none was in this time, so that load alone cannot spend its tries. */
#define POOL_STALL_NS (5u * MS)
#define POOL_BUDGET_NS (40000ull * MS)
static unsigned int g_pool_series = 1u;
static uint64_t g_pool_since; /* the first look */

/* The named thread's own. */
static struct {
  struct arts_steal_long_at_s at[2];
  uint64_t looked_ns;
  uint64_t begun_ns; /* the stretch */
  uint64_t sweeps;   /* to be ended before the stretch is judged; 0: it runs */
  unsigned int stretch;
  bool begun;
  bool over;
  bool stalled;
} g_pool;

static void pool_begin_stretch(void) {
  g_pool.begun_ns = arts_get_time_stamp();
  g_pool.sweeps = 0u;
  arts_edt_satisfy_slot(g_pool_head[g_pool.stretch], 0, NULL_GUID,
                        DB_MODE_SCALAR);
}

/* Every stretch that has not begun is let go, to end at once. */
static void pool_spoil(const char *what, uint64_t ns) {
  arts_printf("edt_steal_kinds pool: series %u ends in stretch %u: %s, %llu "
              "us\n",
              g_pool_series, g_pool.stretch, what,
              (unsigned long long)(ns / US));
  g_pool.stalled = true;
  atomic_store_explicit(&g_pool_spoiled, 1u, memory_order_release);
  for (unsigned int s = g_pool.stretch + 1u; s < POOL_STRETCHES; s++) {
    arts_edt_satisfy_slot(g_pool_head[s], 0, NULL_GUID, DB_MODE_SCALAR);
  }
}

static void pool_judge(void) {
  const uint64_t reads =
      g_long.s1 > 0.0 ? (uint64_t)(g_long.s2 / g_long.s1) : 0u;
  const uint64_t first = g_kinds.kind[POOL_FIRST].time_seen;
  switch (g_pool.stretch) {
  case 0:
    expect("the pool, not quiet long enough", g_kinds.pool, ARTS_STEAL_POOL_IN);
    at_least("the long body with the pool", reads, first / 5u);
    break;
  case 1:
    expect("the pool, quiet", g_kinds.pool, ARTS_STEAL_POOL_OUT);
    at_least("the most for a long body without the pool", first / 10u, reads);
    break;
  case 2:
    expect("the pool after a second long body", g_kinds.pool,
           ARTS_STEAL_POOL_DONE);
    at_least("the long body after a second one", reads,
             g_kinds.kind[POOL_SECOND].time_seen / 5u);
    break;
  default:
    expect("the pool at the end", g_kinds.pool, ARTS_STEAL_POOL_DONE);
    break;
  }
}

static void pool_over(void) {
  g_pool.over = true;
  const bool again = g_pool.stalled && arts_test_status() == 0 &&
                     arts_get_time_stamp() - g_pool_since < POOL_BUDGET_NS;
  if (arts_test_status() != 0) {
    /* It was said. */
  } else if (!g_pool.stalled) {
    arts_printf("edt_steal_kinds pool: series %u is judged\n", g_pool_series);
  } else if (!again) {
    fail("series judged", 0u, 1u);
  } else {
    g_pool_series++;
    atomic_store_explicit(&g_pool_set, 0u, memory_order_release);
    memset(&g_pool, 0, sizeof(g_pool));
  }
  arts_edt_satisfy_slot(g_pool_next, 0, again ? (arts_guid_t)2 : NULL_GUID,
                        DB_MODE_SCALAR);
}

static void pool_look(uint64_t now) {
  struct arts_steal_seen_s w[2];
  memset(w, 0, sizeof(w));
  arts_steal_look(w, now, true);
  const bool idle = w[0].idle_since != 0u && w[1].idle_since != 0u;
  if (!g_pool.begun) {
    /* What came before is in no sum. */
    if (idle) {
      for (unsigned int i = 0; i < 2u; i++) {
        g_pool.at[i].bodies = w[i].bodies;
        g_pool.at[i].busy = w[i].busy;
        g_pool.at[i].seen = w[i].busy;
      }
      (void)new_reader();
      memset(&g_long, 0, sizeof(g_long));
      g_kinds.busy_seen = w[0].busy + w[1].busy;
      g_pool.begun = true;
      pool_begin_stretch();
    }
    return;
  }
  if (g_pool.stalled) {
    if (load(&g_pool_ended) == POOL_STRETCHES && idle) {
      pool_over();
    } else if (gives_up(g_pool.begun_ns)) {
      fail("stretches let go", load(&g_pool_ended), POOL_STRETCHES);
      pool_over();
    }
    return;
  }
  bool halved = false;
  for (unsigned int i = 0; i < 2u; i++) {
    const uint32_t id = atomic_load_explicit(
        &arts_node_info.steal_rows[i].kinds->running, memory_order_relaxed);
    if (id != POOL_FIRST && id != POOL_SECOND &&
        w[i].bodies == g_pool.at[i].bodies &&
        w[i].busy > g_pool.at[i].busy + POOL_STALL_NS) {
      pool_spoil("in or behind a short body", w[i].busy - g_pool.at[i].busy);
      return;
    }
    halved = arts_steal_long_look(&g_long, &g_pool.at[i], w[i].bodies,
                                  w[i].busy, 2u) ||
             halved;
  }
  const struct arts_steal_long_s was = g_long;
  const unsigned int pool = g_kinds.pool;
  arts_steal_kinds_look(&g_kinds, &g_long, w[0].busy + w[1].busy, halved);
  if (g_kinds.pool != pool) {
    /* What leaves is what comes back. */
    const bool out = g_kinds.pool == ARTS_STEAL_POOL_OUT;
    expect("the pool's part of the sums is moved",
           g_kinds.out_time > 0.0 &&
               g_long.s1 == (out ? was.s1 - g_kinds.out_time
                                 : was.s1 + g_kinds.out_time) &&
               g_long.s2 == (out ? was.s2 - g_kinds.out_squares
                                 : was.s2 + g_kinds.out_squares),
           1u);
  }
  if (g_pool.sweeps == 0u) {
    if (load(&g_pool_ended) > g_pool.stretch && idle) {
      g_pool.sweeps = g_kinds.sweeps + 2u;
    } else if (gives_up(g_pool.begun_ns)) {
      fail("stretches ended", load(&g_pool_ended), g_pool.stretch + 1u);
      pool_over();
    }
  } else if (g_kinds.sweeps >= g_pool.sweeps) {
    pool_judge();
    if (++g_pool.stretch < POOL_STRETCHES) {
      pool_begin_stretch();
    } else {
      pool_over();
    }
  }
}

/* Asks for nothing. */
static bool ask_hook(unsigned int *victim, unsigned int *want) {
  (void)victim;
  (void)want;
  if (arts_global_rank_id != 1u || g_pool.over || load(&g_pool_set) == 0u) {
    return false;
  }
  const uint64_t now = arts_get_time_stamp();
  if (now - g_pool.looked_ns >= 32u * US) {
    if (g_pool_since == 0u) {
      g_pool_since = now;
    }
    const uint64_t apart = now - g_pool.looked_ns;
    g_pool.looked_ns = now;
    if (g_pool.begun && !g_pool.stalled && apart > POOL_STALL_NS) {
      pool_spoil("two looks apart", apart);
    }
    pool_look(now);
  }
  return false;
}
#endif

/* ------------------------------------------------------------------------- */

static void with_end(unsigned int rank, arts_edt_t body) {
  edt_on(rank, 0u, 0u, body, 0u, then(0u, end, 1u, NULL_GUID));
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const bool off = strcmp(g_mode, "off") == 0;
  if (paramv[0] != 2u || arts_get_total_ranks() != 2u ||
      (arts_node_info.steal_rows == NULL) != off) {
    fail("the ranks, or the rows", arts_get_total_ranks(), 2u);
    arts_shutdown();
  } else if (off) {
    main_plain(check_off, 5u);
  } else if (strcmp(g_mode, "none") == 0) {
    main_plain(check_none, 0u);
  } else if (strcmp(g_mode, "sums") == 0) {
    main_sums();
  } else if (strcmp(g_mode, "queue") == 0) {
    with_end(1u, check_queue);
  } else if (strcmp(g_mode, "beyond") == 0) {
    with_end(1u, check_beyond);
  } else if (strcmp(g_mode, "looks") == 0) {
    with_end(1u, check_looks);
  } else {
    edt_on(0u, 0u, 0u, pool_timed, (uint64_t)then(0u, end, 1u, NULL_GUID),
           NULL_GUID);
  }
}

int main(int argc, char **argv) {
  g_mode = argc == 2 ? argv[1] : "";
#ifdef ARTS_DEBUG_INJECTION
  arts_steal_ask_hook = ask_hook;
#endif
  return arts_rt(argc, argv);
}
