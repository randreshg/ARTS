/* SPDX-License-Identifier: Apache-2.0
 *
 * The first tests of the two calls around a synchronizing atomic, as arts.h
 * compiles them into a program: which calls enter the library.  The link wraps
 * the two entries, so the program counts its own calls of them; the unit is
 * compiled with inlining in every build type, so its tests are its own text
 * and not the library's.
 *
 *   quiet      an EDT of a rank on which nothing is announced makes the pair
 *              many times: no load-side call enters the library, and no
 *              store-side one unless the runtime checks each of them, where
 *              all do.
 *   announced  in each round X, on rank 0, publishes D, of which rank 1 holds a
 *              copy, and stores F's word behind the store-side call, while Y,
 *              on another worker, waits for the word and makes the load-side
 *              call.  The program must see what the library wrote: X's calls
 *              enter, as do Y's wherever the publication is still open, which
 *              some round must show.  The reader Y starts on rank 1 finds the
 *              round's words.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"

#define HNAME "db_sync_inline"
#define WORDS 64u
#define PAIRS 1000u
#define ROUNDS 64u

#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
#define CHECKED_CALLS PAIRS
#else
#define CHECKED_CALLS 0u
#endif

static bool g_announced;
static _Atomic(uint64_t) g_store_calls;
static _Atomic(uint64_t) g_load_calls;

void __real_arts_db_sync_before_store_call(arts_guid_t db);
void __real_arts_db_sync_after_load_call(void);
void __wrap_arts_db_sync_before_store_call(arts_guid_t db);
void __wrap_arts_db_sync_after_load_call(void);

void __wrap_arts_db_sync_before_store_call(arts_guid_t db) {
  (void)atomic_fetch_add_explicit(&g_store_calls, 1u, memory_order_relaxed);
  __real_arts_db_sync_before_store_call(db);
}
void __wrap_arts_db_sync_after_load_call(void) {
  (void)atomic_fetch_add_explicit(&g_load_calls, 1u, memory_order_relaxed);
  __real_arts_db_sync_after_load_call();
}

#define EDT(name)                                                              \
  static void name(uint32_t paramc, const uint64_t *paramv, uint32_t depc,     \
                   arts_edt_dep_t depv[])
#define UNUSED()                                                               \
  do {                                                                         \
    (void)paramc;                                                              \
    (void)paramv;                                                              \
    (void)depc;                                                                \
    (void)depv;                                                                \
  } while (0)

static void bad(const char *what) {
  printf("FAIL: " HNAME ": %s\n", what);
  arts_test_fail();
}

static uint64_t entered(_Atomic(uint64_t) *calls) {
  return atomic_load_explicit(calls, memory_order_relaxed);
}

static arts_guid_t latch(int32_t count) {
  return arts_event_create(&ARTS_EVENT_HINT_LATCH(count));
}

static arts_edt_hint_t on(unsigned int rank, arts_guid_t completion) {
  return (arts_edt_hint_t){.rank = rank,
                           .worker = ARTS_HINT_ANY_WORKER,
                           .completion_event = completion};
}

EDT(done) {
  UNUSED();
  uint64_t store = entered(&g_store_calls);
  uint64_t load = entered(&g_load_calls);
  if (!g_announced && (store != CHECKED_CALLS || load != 0u)) {
    bad("a pair with nothing announced entered the library");
  }
  if (g_announced && (store == 0u || load == 0u)) {
    bad("no call saw what the library announced");
  }
  printf("entered: store %llu, load %llu\n", (unsigned long long)store,
         (unsigned long long)load);
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME " %s\n", g_announced ? "announced" : "quiet");
  }
  arts_shutdown();
}

/* depv[0]: F, written. */
EDT(quiet) {
  UNUSED();
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[0].ptr;
  for (uint64_t i = 0; i < PAIRS; i++) {
    arts_db_sync_before_store(depv[0].guid);
    if (atomic_fetch_add_explicit(f, 1u, memory_order_acq_rel) != i) {
      bad("the word lost an update");
    }
    arts_db_sync_after_load();
  }
}

/* paramv: the round.  depv[0]: D, written; depv[1]: F, written. */
EDT(storer) {
  UNUSED();
  uint64_t *d = (uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    d[j] = paramv[0];
  }
  arts_db_publish(depv[0].guid);
  arts_db_sync_before_store(depv[1].guid);
  atomic_store_explicit((_Atomic(uint64_t) *)depv[1].ptr, paramv[0],
                        memory_order_release);
}

/* On rank 1.  paramv: the round.  depv[0]: D, read. */
EDT(reader) {
  UNUSED();
  const uint64_t *d = (const uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    if (d == NULL || d[j] != paramv[0]) {
      bad("a reader started behind the announcement read other words");
      return;
    }
  }
}

/* paramv: the round, D, the round's latch.  depv[0]: F, written. */
EDT(observer) {
  UNUSED();
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[0].ptr;
  time_t end = time(NULL) + 30;
  while (atomic_load_explicit(f, memory_order_acquire) != paramv[0]) {
    if (time(NULL) > end) {
      bad("the storer never ran beside the observer");
      break;
    }
  }
  arts_db_sync_after_load();
  arts_edt_hint_t h = on(1u, (arts_guid_t)paramv[2]);
  arts_guid_t r = arts_edt_create(reader, 1, paramv, 1u, NULL, &h);
  arts_add_dependence((arts_guid_t)paramv[1], r, 0, DB_MODE_RO);
}

/* paramv: the round, D, F.  depv[0]: the round before it is over. */
EDT(rounds) {
  UNUSED();
  arts_guid_t over = latch(3);
  arts_edt_hint_t h = on(0u, NULL_GUID);
  arts_guid_t next;
  if (paramv[0] == ROUNDS) {
    next = arts_edt_create(done, 0, NULL, 1u, NULL, &h);
  } else {
    uint64_t p[3] = {paramv[0] + 1u, paramv[1], paramv[2]};
    next = arts_edt_create(rounds, 3, p, 1u, NULL, &h);
  }
  arts_add_dependence(over, next, 0, DB_MODE_SCALAR);
  h = on(0u, over);
  uint64_t p[3] = {paramv[0], paramv[1], (uint64_t)over};
  arts_guid_t y = arts_edt_create(observer, 3, p, 1u, NULL, &h);
  arts_guid_t x = arts_edt_create(storer, 1, p, 2u, NULL, &h);
  arts_add_dependence((arts_guid_t)paramv[2], y, 0, DB_MODE_RW);
  arts_add_dependence((arts_guid_t)paramv[1], x, 0, DB_MODE_RW);
  arts_add_dependence((arts_guid_t)paramv[2], x, 1, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  UNUSED();
  arts_guid_t b[2];
  for (unsigned int i = 0; i < 2u; i++) {
    void *p = NULL;
    b[i] = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                          ARTS_DB_PROP_NONE, &(arts_db_hint_t){.rank = 0});
    memset(p, 0, WORDS * sizeof(uint64_t));
    arts_db_release(b[i]);
  }
  arts_edt_hint_t h = on(0u, NULL_GUID);
  arts_guid_t start = latch(1);
  if (g_announced) {
    uint64_t p[3] = {1u, (uint64_t)b[0], (uint64_t)b[1]};
    arts_guid_t r = arts_edt_create(rounds, 3, p, 1u, NULL, &h);
    arts_add_dependence(start, r, 0, DB_MODE_SCALAR);
    arts_event_satisfy_slot(start, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }
  arts_guid_t end = arts_edt_create(done, 0, NULL, 1u, NULL, &h);
  arts_add_dependence(start, end, 0, DB_MODE_SCALAR);
  h = on(0u, start);
  arts_guid_t q = arts_edt_create(quiet, 0, NULL, 1u, NULL, &h);
  arts_add_dependence(b[1], q, 0, DB_MODE_RW);
}

int main(int argc, char **argv) {
  g_announced = argc > 1 && strcmp(argv[1], "announced") == 0;
  return arts_rt(argc, argv);
}
