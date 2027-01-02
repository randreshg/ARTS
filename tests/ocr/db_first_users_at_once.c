/* SPDX-License-Identifier: Apache-2.0
 *
 * db_first_users_at_once <rank>: every worker of rank 0 is among the first
 * users of one large block homed on <rank>, all at once.
 *
 * The block is made with ARTS_DB_PROP_NO_ACQUIRE, so its bytes are first asked
 * for where it is first used.  One EDT on each worker of rank 0 waits until all
 * of them run and then creates an EDT that takes the block for writing: an EDT
 * with nothing to wait for is acquired by the thread that creates it.  All
 * writers of the rank find the same bytes, and the run's record shows that no
 * rank mapped memory for a second block (the registration's RECORD_CHECK).
 */
#include "arts.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "../test_failure_status.h"

#define BYTES (UINT64_C(128) << 20)

static _Atomic(unsigned int) g_here;
static _Atomic(void *) g_bytes;

static void fail(const char *what) {
  arts_printf("FAIL: db_first_users_at_once: %s\n", what);
  arts_test_fail();
}

static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  void *first = NULL;
  if (depv[0].ptr == NULL) {
    fail("a writer got no bytes");
  } else if (!atomic_compare_exchange_strong_explicit(
                 &g_bytes, &first, depv[0].ptr, memory_order_relaxed,
                 memory_order_relaxed) &&
             first != depv[0].ptr) {
    fail("two writers of a rank got different bytes");
  }
}

/* paramv: the block, the writers' latch. */
static void starter(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int all = arts_get_workers_per_rank();
  (void)atomic_fetch_add_explicit(&g_here, 1u, memory_order_relaxed);
  while (atomic_load_explicit(&g_here, memory_order_relaxed) < all) {
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0;
  h.worker = arts_get_current_worker();
  h.completion_event = (arts_guid_t)paramv[1];
  const arts_edt_dep_t d = {
      .guid = (arts_guid_t)paramv[0], .ptr = NULL, .mode = DB_MODE_RW};
  (void)arts_edt_create(writer, 0, NULL, 1, &d, &h);
}

static void last(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("PASS: db_first_users_at_once\n");
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const char *const *argv = (const char *const *)paramv[1];
  arts_db_hint_t home = ARTS_DB_HINT_DEFAULTS;
  home.rank = paramv[0] == 2u ? (unsigned int)atoi(argv[1]) : 0u;
  const unsigned int all = arts_get_workers_per_rank();
  void *none = NULL;
  const arts_guid_t db =
      arts_db_create(&none, BYTES, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &home);
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(all);
  const arts_guid_t written = arts_event_create(&eh);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0;
  h.worker = 0;
  const arts_guid_t end = arts_edt_create(last, 0, NULL, 1, NULL, &h);
  arts_add_dependence(written, end, 0, DB_MODE_SCALAR);
  const uint64_t params[2] = {(uint64_t)db, (uint64_t)written};
  for (unsigned int w = 0; w < all; w++) {
    h.worker = w;
    (void)arts_edt_create(starter, 2, params, 0, NULL, &h);
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
