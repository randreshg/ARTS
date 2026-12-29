/* SPDX-License-Identifier: Apache-2.0
 *
 * The two calls around a synchronizing atomic, in a program every memory model
 * and every coherence protocol takes: no two write acquisitions of a block are
 * unordered.
 *
 * D and F are homed on rank 0.  A writer on the last rank holds both for
 * writing: it writes D, publishes it, stores F's word and updates it, with the
 * calls around each, looks at it again, and starts a reader of D on rank 0.  A
 * second writer, ordered after the first, finds F's word, calls
 * arts_db_sync_after_load(), and starts a reader of D on every rank.  Every
 * reader must find the published words.  Before the runtime starts, on a thread
 * that runs no EDT, both calls return at once.
 *
 *   calls     the program above.
 *   refused   an EDT that holds F for reading calls
 * arts_db_sync_before_store(), which ends the run in a Debug build.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define HNAME "db_sync_calls"
#define WORDS 16u

static bool g_refused;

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

static arts_edt_hint_t on(unsigned int rank, arts_guid_t group) {
  return (arts_edt_hint_t){
      .rank = rank, .worker = ARTS_HINT_ANY_WORKER, .group = group};
}

/* depv[0]: D, read. */
EDT(reader) {
  UNUSED();
  const uint64_t *d = (const uint64_t *)depv[0].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    if (d == NULL || d[j] != 100u + j) {
      bad("a reader started behind a publication read other words");
      return;
    }
  }
}

static void start_reader(arts_guid_t d, unsigned int rank) {
  arts_edt_hint_t h = on(rank, arts_current_group());
  arts_guid_t r = arts_edt_create(reader, 0, NULL, 1u, NULL, &h);
  arts_add_dependence(d, r, 0, DB_MODE_RO);
}

/* depv: D and F, written. */
EDT(writer) {
  UNUSED();
  uint64_t *d = (uint64_t *)depv[0].ptr;
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[1].ptr;
  for (unsigned int j = 0; j < WORDS; j++) {
    d[j] = 100u + j;
  }
  arts_db_publish(depv[0].guid);
  arts_db_sync_before_store(depv[1].guid);
  atomic_store_explicit(f, 1u, memory_order_release);
  arts_db_sync_before_store(depv[1].guid + sizeof(uint64_t));
  uint64_t was = atomic_fetch_add_explicit(f, 1u, memory_order_acq_rel);
  arts_db_sync_after_load();
  uint64_t is = atomic_load_explicit(f, memory_order_acquire);
  arts_db_sync_after_load();
  if (was != 1u || is != 2u) {
    bad("the writer read another value of its own word");
  }
  start_reader(depv[0].guid, 0u);
}

/* paramv: D.  depv[0]: F, written; depv[1]: the first writer's completion. */
EDT(second) {
  UNUSED();
  _Atomic(uint64_t) *f = (_Atomic(uint64_t) *)depv[0].ptr;
  uint64_t v = atomic_load_explicit(f, memory_order_acquire);
  arts_db_sync_after_load();
  if (v != 2u) {
    bad("the second writer did not find the first one's word");
  }
  for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
    start_reader((arts_guid_t)paramv[0], r);
  }
}

/* depv[0]: F, read. */
EDT(refused) {
  UNUSED();
  arts_db_sync_before_store(depv[0].guid);
  printf("FAIL: " HNAME ": a store call under a read hold returned\n");
  arts_test_fail();
}

EDT(done) {
  UNUSED();
  if (arts_test_status() == 0) {
    printf("PASS: " HNAME "\n");
  }
  arts_shutdown();
}

/* paramv: this EDT's completion. */
EDT(setup) {
  UNUSED();
  arts_guid_t b[2];
  for (unsigned int i = 0; i < 2u; i++) {
    void *p = NULL;
    b[i] = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                          ARTS_DB_PROP_NONE, &(arts_db_hint_t){.rank = 0});
    memset(p, 0, WORDS * sizeof(uint64_t));
    arts_db_release(b[i]);
  }
  arts_guid_t group = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  arts_edt_hint_t h = on(0u, NULL_GUID);
  arts_guid_t end = arts_edt_create(done, 0, NULL, 2u, NULL, &h);
  arts_add_dependence(group, end, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[0], end, 1, DB_MODE_SCALAR);
  h = on(arts_get_total_ranks() - 1u, group);
  if (g_refused) {
    arts_guid_t r = arts_edt_create(refused, 0, NULL, 1u, NULL, &h);
    arts_add_dependence(b[1], r, 0, DB_MODE_RO);
  } else {
    arts_guid_t first_done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
    uint64_t dp = (uint64_t)b[0];
    arts_edt_hint_t h2 = on(0u, group);
    arts_guid_t s = arts_edt_create(second, 1, &dp, 2u, NULL, &h2);
    /* F is acquired behind the first writer's completion. */
    arts_add_dependence(first_done, s, 1, DB_MODE_SCALAR);
    arts_add_dependence(b[1], s, 0, DB_MODE_RW);
    h.completion_event = first_done;
    arts_guid_t w = arts_edt_create(writer, 0, NULL, 2u, NULL, &h);
    arts_add_dependence(b[0], w, 0, DB_MODE_RW);
    arts_add_dependence(b[1], w, 1, DB_MODE_RW);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  UNUSED();
  arts_guid_t set = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t sp = (uint64_t)set;
  arts_edt_hint_t h = on(0u, NULL_GUID);
  h.completion_event = set;
  arts_edt_create(setup, 1, &sp, 0u, NULL, &h);
}

int main(int argc, char **argv) {
  g_refused = argc > 1 && strcmp(argv[1], "refused") == 0;
  arts_db_sync_before_store(NULL_GUID);
  arts_db_sync_after_load();
  return arts_rt(argc, argv);
}
