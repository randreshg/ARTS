/* SPDX-License-Identifier: Apache-2.0
 *
 * excl_self_home_no_landing — a request whose home is the requesting rank
 * advertises no rendezvous landing, while a request to another rank's home
 * still does, and a payload that must move to a home requester from a remote
 * holder still arrives.
 *
 * Observed through this rank's txid draw counter (every advertised landing
 * draws one) and through values.  A self-home request that drew a landing
 * moves the counter; one the home refused for want of a landing would end
 * the run with an error.
 *
 *   A  block homed here, written here K times   -> counter unchanged
 *   B  block homed on the last rank, written here -> counter advances
 *   C  block homed here, written here, then on the last rank, then taken
 *      here to write, then written on the last rank again, then taken here
 *      to read                                   -> each remote write is read
 *
 * Needs a second rank: a single rank brings up no fabric and draws nothing.
 */

#include <stdint.h>
#include <stdio.h>

#include "arts.h"
#include "arts/transport/net.h"

#include "../test_failure_status.h"

#define K 64u
#define SEED 7u
#define MAGIC 42u

static uint64_t g_base;
static unsigned int g_far;

static void check(int ok, const char *what) {
  if (!ok) {
    (void)fprintf(stderr, "FAIL excl_self_home_no_landing: %s\n", what);
    arts_test_fail();
    arts_abort(1);
  }
}

static void check_value(uint64_t seen, uint64_t expected, const char *what) {
  if (seen != expected) {
    (void)fprintf(stderr,
                  "FAIL excl_self_home_no_landing: %s (read %llu, expected "
                  "%llu)\n",
                  what, (unsigned long long)seen, (unsigned long long)expected);
    arts_test_fail();
    arts_abort(1);
  }
}

static arts_guid_t make_db(unsigned int home) {
  return arts_db_create(
      &(void *){NULL}, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE,
      &(arts_db_hint_t){.rank = home, .access_size = UINT64_MAX});
}

static void touch_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  ((uint64_t *)depv[0].ptr)[0] += 1u;
}

/* paramv[0]: the value to store. */
static void write_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  ((uint64_t *)depv[0].ptr)[0] = paramv[0];
}

/* paramv[0]: the value the last remote write stored. */
static void take_rw_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  check_value(((uint64_t *)depv[0].ptr)[0], paramv[0],
              "block written on a remote rank read back stale by a writer at "
              "its home");
}

static void take_ro_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  check_value(((const uint64_t *)depv[0].ptr)[0], paramv[0],
              "block written on a remote rank read back stale by a reader at "
              "its home");
  printf("PASS excl_self_home_no_landing\n");
  arts_shutdown();
}

/* An EDT on `rank` taking `db` in `mode`, after `prev` when there is one;
 * returns its group, which the caller DECRs once the next link is wired. */
static arts_guid_t chain(arts_guid_t db, arts_edt_t body, uint64_t value,
                         unsigned int rank, arts_guid_t prev,
                         arts_db_access_mode_t mode) {
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t e = arts_event_create(&gh);
  arts_guid_t w = arts_edt_create(
      body, 1, &value, prev == NULL_GUID ? 1 : 2, NULL,
      &(arts_edt_hint_t){
          .rank = rank, .group = e, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, w, 0, mode);
  if (prev != NULL_GUID) {
    arts_add_dependence(prev, w, 1, DB_MODE_SCALAR);
  }
  return e;
}

/* Each value a home take checks differs from every value the home's copy
 * held before it, so a payload that never arrives is read as a mismatch. */
static void phase_c(void) {
  arts_guid_t db = make_db(0);
  arts_guid_t e[5];
  e[0] = chain(db, write_edt, SEED, 0, NULL_GUID, DB_MODE_RW);
  e[1] = chain(db, write_edt, MAGIC, g_far, e[0], DB_MODE_RW);
  e[2] = chain(db, take_rw_edt, MAGIC, 0, e[1], DB_MODE_RW);
  e[3] = chain(db, write_edt, MAGIC + 1u, g_far, e[2], DB_MODE_RW);
  e[4] = chain(db, take_ro_edt, MAGIC + 1u, 0, e[3], DB_MODE_RO);
  /* Last link first: e[0]'s DECR, which every later link waits on, comes
   * last. */
  for (unsigned int i = 5u; i-- > 0u;) {
    arts_event_satisfy_slot(e[i], NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

static void phase_b_done(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t drew = arts_net_rdzv_txid_peek() - g_base;
  printf("excl_self_home_no_landing: remote-home phase drew %llu txids\n",
         (unsigned long long)drew);
  check(drew > 0, "a request to another rank's home advertised no landing");
  phase_c();
}

static void phase_a_done(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t drew = arts_net_rdzv_txid_peek() - g_base;
  printf("excl_self_home_no_landing: self-home phase drew %llu txids\n",
         (unsigned long long)drew);
  check(drew == 0, "a request to this rank's own home advertised a landing");
  g_base = arts_net_rdzv_txid_peek();
  arts_guid_t db = make_db(g_far);
  arts_guid_t links[K];
  arts_guid_t prev = NULL_GUID;
  for (unsigned int i = 0; i < K; i++) {
    prev = chain(db, touch_edt, 0u, 0, prev, DB_MODE_RW);
    links[i] = prev;
  }
  arts_guid_t d = arts_edt_create(
      phase_b_done, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(prev, d, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < K; i++) {
    arts_event_satisfy_slot(links[i], NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  check(arts_get_total_ranks() > 1u, "needs at least two ranks");
  g_far = arts_get_total_ranks() - 1u;
  arts_guid_t db = make_db(0);
  g_base = arts_net_rdzv_txid_peek();
  arts_guid_t links[K];
  arts_guid_t prev = NULL_GUID;
  for (unsigned int i = 0; i < K; i++) {
    prev = chain(db, touch_edt, 0u, 0, prev, DB_MODE_RW);
    links[i] = prev;
  }
  arts_guid_t d = arts_edt_create(
      phase_a_done, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(prev, d, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < K; i++) {
    arts_event_satisfy_slot(links[i], NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
