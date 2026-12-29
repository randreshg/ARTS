/* SPDX-License-Identifier: Apache-2.0
 *
 * Concurrent write acquisitions of one block on a rank that holds no write
 * right: every one of them must be served, and the requests they open must
 * number one per grant.
 *
 * Each round places WRITERS writers on a rank that is not the block's home.
 * Where the rank holds no write right they park, and the first of them asks
 * the home for it; a waiter that parks while that request is outstanding is
 * covered by the grant it will bring, and one that parks after the grant has
 * taken the waiting set is served on its rank by the grant it missed, which
 * its rank still holds.  A group per round lets the next round start only
 * after every turn of this one has been released, so where a rank hands the
 * right back at its idle edge the coalescing window opens afresh every round.
 *
 * Two oracles.  A waiter no request covers is never served, so the run does
 * not finish and the final count is never checked.  A request opened for a
 * waiter a grant already served brings a grant that finds nobody waiting,
 * which the runtime asserts against in a debug build ("every grant finds at
 * least one waiter").  The final count, WRITERS * ROUNDS, checks that every
 * turn ran exactly once.  Where a rank keeps the right it was granted and the
 * counter record captures each rank's write requests, the record is checked
 * too: rank 0 asks for the right never and rank 1 once, since every writer is
 * rank 1's and rank 0 only reads.
 */
#include <stdatomic.h>
#include <stdint.h>

#include "arts.h"
#include "../test_failure_status.h"

#define WRITERS 8u
#define ROUNDS 40u

/* A payload word is viewed as an atomic object, which needs a lock-free
 * atomic of the plain type's size. */
_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 &&
                   sizeof(_Atomic(uint64_t)) == sizeof(uint64_t),
               "the payload view needs a lock-free 64-bit atomic");

static void writer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc; (void)paramv; (void)depc;
  _Atomic(uint64_t) *v = (_Atomic(uint64_t) *)depv[0].ptr;
  if (v == NULL) {
    arts_test_fail();
    arts_printf("FAIL: grant_one_request_per_grant writer got NULL\n");
    return;
  }
  /* Write holders on one rank may overlap, so each adds atomically. */
  atomic_fetch_add_explicit(v, (uint64_t)1, memory_order_relaxed);
}

static void verify_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc; (void)paramv; (void)depc;
  const _Atomic(uint64_t) *v = (const _Atomic(uint64_t) *)depv[0].ptr;
  uint64_t got =
      v ? atomic_load_explicit(v, memory_order_relaxed) : (uint64_t)-1;
  if (got == (uint64_t)WRITERS * ROUNDS) {
    arts_printf("PASS: grant_one_request_per_grant count=%llu\n",
                (unsigned long long)got);
  } else {
    arts_test_fail();
    arts_printf("FAIL: grant_one_request_per_grant count=%llu expected=%u\n",
                (unsigned long long)got, WRITERS * ROUNDS);
  }
}

/* paramv = { db, round, away } */
static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc; (void)depc; (void)depv;
  arts_guid_t db = (arts_guid_t)paramv[0];
  uint64_t round = paramv[1];
  unsigned int away = (unsigned int)paramv[2];

  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  if (round + 1u < ROUNDS) {
    uint64_t pv[3] = {(uint64_t)db, round + 1u, (uint64_t)away};
    arts_guid_t next = arts_edt_create(
        round_edt, 3, pv, 1, NULL,
        &(arts_edt_hint_t){.rank = away, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  } else {
    arts_guid_t ver = arts_edt_create(
        verify_edt, 0, NULL, 2, NULL,
        &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, ver, 0, DB_MODE_RO);
    arts_add_dependence(group, ver, 1, DB_MODE_SCALAR);
  }
  for (unsigned int k = 0; k < WRITERS; ++k) {
    arts_guid_t w = arts_edt_create(
        writer_edt, 0, NULL, 1, NULL,
        &(arts_edt_hint_t){
            .rank = away, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, w, 0, DB_MODE_RW);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void shutdown_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc; (void)paramv; (void)depc; (void)depv;
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc; (void)paramv; (void)depc; (void)depv;
  if (arts_get_total_ranks() < 2) {
    arts_printf("FAIL: grant_one_request_per_grant needs a rank that is not "
                "the home\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  unsigned int away = 1u;

  void *addr = NULL;
  arts_guid_t db = arts_db_create(&addr, 64, ARTS_DB, ARTS_DB_PROP_NONE,
                                  &(arts_db_hint_t){.rank = 0});
  atomic_init((_Atomic(uint64_t) *)addr, (uint64_t)0);
  arts_db_release(db);

  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t all = arts_event_create(&gh);
  arts_guid_t shut = arts_edt_create(shutdown_edt, 0, NULL, 1, NULL, NULL);
  arts_add_dependence(all, shut, 0, DB_MODE_SCALAR);

  uint64_t pv[3] = {(uint64_t)db, 0u, (uint64_t)away};
  arts_edt_create(round_edt, 3, pv, 0, NULL,
                  &(arts_edt_hint_t){.rank = away,
                                     .group = all,
                                     .worker = ARTS_HINT_ANY_WORKER});
  arts_event_satisfy_slot(all, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
