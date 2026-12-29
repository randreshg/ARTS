/* SPDX-License-Identifier: Apache-2.0
 *
 * The list of an EDT's created blocks (libs/src/core/edt_created.c): every
 * hold is found by its block's GUID, in any order of releases.
 *
 *   window     the oldest of three holds released as new ones are made: the
 *              list stays a few entries long and never gets an index
 *   threshold  the index appears with the 17th hold, stays down to the last
 *              one and is gone with it
 *   small      the next EDT's three holds have none
 *   collide    names chosen to share home slots, a run that wraps the table's
 *              end: removals from its middle leave every other one findable
 *   absent     a release of a block that is not held, or held through a
 *              dependence, leaves the list as it is, at 0, 3, 17 and 5000 holds
 *   downgrade  read holds keep their record as entries move
 *   newest     5000 holds, one released from the middle, the rest newest first
 *   oldest     the same released oldest first
 *   random     the same in a fixed pseudo-random order, destroys among them,
 *              the last hundred left to the epilogue
 *
 * Every release and miss also bounds the names its search compared, so a
 * search that scans a long list fails.
 *
 * The last three print how many entries a scan from the back would have read
 * for their releases.  The legs are one chain of EDTs on one worker, so each
 * runs after the epilogue of the one before and on the same list, which it
 * finds empty.
 */
#include "../test_failure_status.h"
#include "arts.h"
#include "arts/utils/shared.h"
#include "arts/utils/vector.h"

#include "arts/db.h"
#include "arts/edt_context.h" /* the created-block list */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define N 5000u
#define CHECK_EVERY 500u
#define WINDOW 3u
#define WINDOW_ROUNDS 50000u
#define FILLERS 17u
#define RUN_NAMES 12u
#define DOWNGRADE_N 64u

static arts_guid_t g_all[N];
static bool g_released[N];
static bool g_failed;
/* The argument "collide" runs that leg alone. */
static bool g_collide_only;

static void fail(const char *leg, const char *what, uint64_t at) {
  if (!g_failed) {
    arts_printf("FAIL: db_created_list_index: %s: %s (step %llu)\n", leg, what,
                (unsigned long long)at);
  }
  g_failed = true;
  arts_test_fail();
}

static uint64_t held_count(void) {
  return arts_vector_count(arts_get_created_db_list());
}

static const struct arts_created_db_s *entry_at(uint64_t i) {
  return (const struct arts_created_db_s *)arts_vector_at(
      arts_get_created_db_list(), i);
}

/* The most names one search may compare in this test: the entries while at
 * most 16 are held; else a bound far above the run expected of a table at most
 * half full, which has no fixed maximum, and far below the thousands a scan of
 * the list would read. */
#define SCAN_BOUND 16u
#define RUN_BOUND 64u

/* The names the search just made compared, of a list that held `count`; 0
 * where the runtime keeps no count. */
static uint64_t expect_compared(const char *leg, uint64_t count, uint64_t at) {
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  uint64_t compared = arts_created_compared();
  if (compared > (count <= SCAN_BOUND ? SCAN_BOUND : RUN_BOUND)) {
    fail(leg, "a search compared more names than its bound", at);
  }
  return compared;
#else
  (void)leg;
  (void)count;
  (void)at;
  return 0;
#endif
}

/* The index is as the leg expects: in use or not, where the runtime has the
 * check that reads it. */
static void expect_index(const char *leg, bool in_use, uint64_t at) {
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  uint64_t slots = 0;
  uint64_t held = 0;
  if (!arts_created_check(&slots, &held)) {
    fail(leg, "the list and its index disagree", at);
  } else if ((slots != 0) != in_use) {
    fail(leg, in_use ? "no index" : "an index in use", at);
  } else if (held_count() == 0 && held > 1024u) {
    fail(leg, "an emptied list left a large table behind", at);
  }
#else
  (void)leg;
  (void)in_use;
  (void)at;
#endif
}

/* Every entry is found by its name at its own position, and carries the name
 * of the block whose descriptor it holds. */
static void check_list(const char *leg, uint64_t at) {
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  if (!arts_created_check(NULL, NULL)) {
    fail(leg, "the list and its index disagree", at);
    return;
  }
#endif
  for (uint64_t i = 0; i < held_count(); i++) {
    const struct arts_created_db_s *e = entry_at(i);
    if (arts_created_find(e->guid) != e) {
      fail(leg, "an entry is not found at its own position", at);
      return;
    }
    if (e->db != NULL &&
        ((const struct arts_db_s *)arts_shared_get(e->db))->cache.db_guid !=
            e->guid) {
      fail(leg, "an entry's GUID is not its block's", at);
      return;
    }
  }
}

static arts_guid_t create(void) {
  void *p = NULL;
  return arts_db_create(&p, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE, NULL);
}

/* Releases `g`, which the EDT holds from a create; the names its search
 * compared. */
static uint64_t release_held(const char *leg, arts_guid_t g, uint64_t at) {
  uint64_t before = held_count();
  const struct arts_created_db_s *e = arts_created_find(g);
  if (e == NULL || e->guid != g) {
    fail(leg, "a release would not find its block", at);
    return 0;
  }
  arts_db_release(g);
  uint64_t compared = expect_compared(leg, before, at);
  if (held_count() != before - 1u || arts_created_find(g) != NULL) {
    fail(leg, "a release did not take exactly its own entry", at);
  }
  return compared;
}

typedef void (*leg_t)(uint32_t, const uint64_t *, uint32_t, arts_edt_dep_t *);

static arts_guid_t chain_dep(leg_t next, uint32_t depc) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  h.worker = arts_get_current_worker();
  return arts_edt_create(next, 0, NULL, depc, NULL, &h);
}

static void chain(leg_t next) { (void)chain_dep(next, 0); }

/* What every leg finds: the predecessor left nothing. */
static void begin(const char *leg) {
  arts_printf("db_created_list_index: leg %s\n", leg);
  if (held_count() != 0) {
    fail(leg, "the list is not empty when the EDT starts", 0);
  }
  expect_index(leg, false, 0);
}

static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  begin("end");
  if (!g_failed) {
    arts_printf("PASS: db_created_list_index\n");
  }
  arts_shutdown();
}

/* xorshift32 from a fixed seed. */
static uint32_t g_random = 0x2545f491u;
static uint32_t next_random(uint32_t bound) {
  g_random ^= g_random << 13;
  g_random ^= g_random >> 17;
  g_random ^= g_random << 5;
  return g_random % bound;
}

/* Creates N blocks and releases the first `releases` of `order`; with
 * `destroys`, one in eight by a destroy. */
static void run_order(const char *leg, const uint32_t *order, uint32_t releases,
                      bool destroys) {
  for (uint32_t i = 0; i < N; i++) {
    g_all[i] = create();
    g_released[i] = false;
  }
  check_list(leg, 0);
  expect_index(leg, true, 0);
  uint64_t scanned = 0;
  uint64_t compared = 0;
  uint64_t released_by_call = 0;
  for (uint32_t r = 0; r < releases && !g_failed; r++) {
    arts_guid_t g = g_all[order[r]];
    const struct arts_created_db_s *e = arts_created_find(g);
    if (e == NULL) {
      fail(leg, "a release would not find its block", r);
      return;
    }
    scanned += held_count() - (uint64_t)(e - entry_at(0));
    if (destroys && next_random(8u) == 0u) {
      arts_db_destroy(g);
      if (arts_created_find(g) != NULL) {
        fail(leg, "a destroy left its entry", r);
      }
    } else {
      compared += release_held(leg, g, r);
      released_by_call++;
    }
    g_released[order[r]] = true;
    if ((r + 1u) % CHECK_EVERY == 0u || r + 1u == releases) {
      check_list(leg, r);
      if (held_count() != N - (r + 1u)) {
        fail(leg, "the holds are not the creates less the releases", r);
      }
      for (uint32_t i = 0; i < N; i++) {
        if ((arts_created_find(g_all[i]) != NULL) == g_released[i]) {
          fail(leg, "a block is held after its release or lost before it", r);
          return;
        }
      }
    }
  }
  /* A table at most half full is a probe or two a hit on the mean. */
  if (compared > 4u * released_by_call) {
    fail(leg, "the searches compared more than four names on the mean",
         releases);
  }
  arts_printf("db_created_list_index: %s: a scan from the back reads %llu "
              "entries for these releases\n",
              leg, (unsigned long long)scanned);
}

static uint32_t g_order[N];

static void random_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  begin("random");
  for (uint32_t i = 0; i < N; i++) {
    g_order[i] = i;
  }
  for (uint32_t i = N - 1u; i > 0; i--) {
    uint32_t j = next_random(i + 1u);
    uint32_t t = g_order[i];
    g_order[i] = g_order[j];
    g_order[j] = t;
  }
  run_order("random", g_order, N - 100u, true);
  chain(end_edt);
}

static void oldest_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  begin("oldest");
  for (uint32_t i = 0; i < N; i++) {
    g_order[i] = i;
  }
  run_order("oldest", g_order, N, false);
  expect_index("oldest", false, N);
  chain(random_edt);
}

static void newest_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  begin("newest");
  uint32_t n = 0;
  g_order[n++] = N / 2u;
  for (uint32_t i = N; i > 0; i--) {
    if (i - 1u != N / 2u) {
      g_order[n++] = i - 1u;
    }
  }
  run_order("newest", g_order, N, false);
  expect_index("newest", false, N);
  chain(oldest_edt);
}

static void downgrade_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const char *leg = "downgrade";
  begin(leg);
  arts_guid_t all[DOWNGRADE_N];
  for (uint32_t i = 0; i < DOWNGRADE_N; i++) {
    all[i] = create();
  }
  for (uint32_t i = 0; i < DOWNGRADE_N; i += 4u) {
    arts_db_downgrade_release(all[i]);
  }
  check_list(leg, 0);
  for (uint32_t i = 0; i < DOWNGRADE_N; i++) {
    if (i % 4u != 0u) {
      release_held(leg, all[i], i);
    }
  }
  check_list(leg, 1);
  for (uint32_t i = 0; i < DOWNGRADE_N; i += 4u) {
    const struct arts_created_db_s *e = arts_created_find(all[i]);
    if (e == NULL || !e->read_only || e->read == NULL) {
      fail(leg, "a read hold lost its record", i);
    }
  }
  arts_db_publish(all[0]);
  arts_db_downgrade_release(all[0]);
  arts_db_downgrade_release(all[1]); /* released: nothing to downgrade */
  if (held_count() != DOWNGRADE_N / 4u) {
    fail(leg, "a publish or a downgrade changed the list", 2);
  }
  /* A read hold released mid-body, the others left to the epilogue. */
  release_held(leg, all[4], 3);
  check_list(leg, 3);
  chain(newest_edt);
}

/* Releases of blocks the EDT does not hold leave the list as it is. */
static void expect_miss(const char *leg, arts_guid_t never,
                        arts_guid_t released, uint64_t at) {
  uint64_t count = held_count();
  arts_guid_t first = count != 0 ? entry_at(0)->guid : NULL_GUID;
  arts_guid_t last = count != 0 ? entry_at(count - 1u)->guid : NULL_GUID;
  if (arts_created_find(never) != NULL) {
    fail(leg, "a block that was never held is found", at);
  }
  (void)expect_compared(leg, count, at);
  arts_db_release(never);
  (void)expect_compared(leg, count, at);
  arts_db_release(released);
  (void)expect_compared(leg, count, at);
  arts_db_release(NULL_GUID);
  if (held_count() != count ||
      (count != 0 &&
       (entry_at(0)->guid != first || entry_at(count - 1u)->guid != last))) {
    fail(leg, "a release of a block not held changed the list", at);
  }
  check_list(leg, at);
}

static void absent_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const char *leg = "absent";
  begin(leg);
  void *p = NULL;
  arts_guid_t dep = depv[0].guid;
  arts_guid_t never = arts_db_create(&p, sizeof(uint64_t), ARTS_DB,
                                     ARTS_DB_PROP_NO_ACQUIRE, NULL);
  expect_miss(leg, never, never, 0);
  for (uint32_t i = 0; i < 3u; i++) {
    g_all[i] = create();
  }
  expect_miss(leg, never, never, 3);
  arts_guid_t gone = g_all[1];
  release_held(leg, gone, 3);
  expect_miss(leg, never, gone, 3);
  g_all[1] = create();
  for (uint32_t i = 3; i < 17u; i++) {
    g_all[i] = create();
  }
  expect_index(leg, true, 17);
  /* The block held through the dependence: not on the list, then the slot. */
  arts_db_release(dep);
  if (depv[0].mode != DB_MODE_NULL || depv[0].ptr != NULL ||
      held_count() != 17u) {
    fail(leg, "the release of a dependence's block", 17);
  }
  expect_miss(leg, never, dep, 17);
  for (uint32_t i = 17; i < N; i++) {
    g_all[i] = create();
  }
  expect_miss(leg, never, gone, N);
  for (uint32_t i = 0; i < N && !g_failed; i++) {
    release_held(leg, g_all[i], i);
  }
  expect_index(leg, false, N);
  chain(downgrade_edt);
}

/* The `n`-th name whose home in a table of 64 slots is `home`: a block's GUID
 * in form, of no block. */
static arts_guid_t name_at(uint64_t home, uint32_t n) {
  for (uint64_t k = 1;; k++) {
    arts_guid_t g =
        (arts_guid_t)((UINT64_C(1) << ARTS_WORD_RANK_SHIFT) | (k << 6));
    if (arts_created_home(g, 6) == home && n-- == 0) {
      return g;
    }
  }
}

static void collide_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const char *leg = "collide";
  begin(leg);
  /* The fillers make the table of 64; their homes are away from the run. */
  arts_guid_t names[FILLERS + RUN_NAMES];
  for (uint32_t i = 0; i < FILLERS; i++) {
    names[i] = name_at(20u + i, 0);
  }
  /* Homes 62, 63 and 0: one run across the table's end. */
  for (uint32_t i = 0; i < RUN_NAMES; i++) {
    uint64_t home = i < 6u ? 62u : i < 9u ? 63u : 0u;
    names[FILLERS + i] = name_at(home, i < 6u ? i : i < 9u ? i - 6u : i - 9u);
  }
  for (uint32_t i = 0; i < FILLERS + RUN_NAMES; i++) {
    arts_created_track(NULL, names[i]);
  }
  check_list(leg, 0);
  expect_index(leg, true, 0);
  /* The run's names first, from its middle out, then the fillers. */
  static const uint32_t run_order_of[RUN_NAMES] = {2, 0, 7, 5,  1, 10,
                                                   3, 6, 4, 11, 8, 9};
  bool gone[FILLERS + RUN_NAMES] = {false};
  for (uint32_t r = 0; r < FILLERS + RUN_NAMES && !g_failed; r++) {
    uint32_t which = r < RUN_NAMES ? FILLERS + run_order_of[r] : r - RUN_NAMES;
    struct arts_created_db_s taken;
    if (!arts_created_take(names[which], &taken) ||
        taken.guid != names[which]) {
      fail(leg, "a name was not taken", r);
      break;
    }
    gone[which] = true;
    check_list(leg, r);
    for (uint32_t i = 0; i < FILLERS + RUN_NAMES; i++) {
      const struct arts_created_db_s *e = arts_created_find(names[i]);
      if (gone[i] ? e != NULL : (e == NULL || e->guid != names[i])) {
        fail(leg, "a name is lost or still found", r);
        break;
      }
    }
  }
  /* None of these entries holds a handle: none may reach the epilogue. */
  struct arts_created_db_s taken;
  while (arts_created_take_last(&taken)) {
  }
  if (g_collide_only) {
    chain(end_edt);
    return;
  }
  arts_guid_t dep = create();
  arts_db_release(dep);
  arts_add_dependence(dep, chain_dep(absent_edt, 1), 0, DB_MODE_RO);
}

static void small_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  begin("small");
  for (uint32_t i = 0; i < 3u; i++) {
    (void)create();
  }
  expect_index("small", false, 3);
  chain(collide_edt);
}

static void threshold_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const char *leg = "threshold";
  begin(leg);
  for (uint32_t i = 0; i < 16u; i++) {
    g_all[i] = create();
  }
  expect_index(leg, false, 16);
  g_all[16] = create();
  expect_index(leg, true, 17);
  check_list(leg, 17);
  for (uint32_t i = 0; i < 16u; i++) {
    release_held(leg, g_all[i], i);
    expect_index(leg, true, i);
  }
  (void)release_held(leg, g_all[16], 16);
  expect_index(leg, false, 17);
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  uint64_t kept = 0;
  (void)arts_created_check(NULL, &kept);
  if (kept != 64u) {
    fail(leg, "a small table was not kept past its list", kept);
  }
#endif
  chain(small_edt);
}

static void window_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const char *leg = "window";
  begin(leg);
  arts_guid_t held[WINDOW];
  for (uint32_t i = 0; i < WINDOW; i++) {
    held[i] = create();
  }
  uint64_t capacity = arts_get_created_db_list()->capacity;
  for (uint32_t r = 0; r < WINDOW_ROUNDS && !g_failed; r++) {
    arts_guid_t g = create();
    release_held(leg, held[r % WINDOW], r);
    held[r % WINDOW] = g;
    if (held_count() != WINDOW ||
        arts_get_created_db_list()->capacity != capacity || capacity > 16u) {
      fail(leg, "the list grew with the number of blocks made", r);
    }
    if (r % CHECK_EVERY == 0u) {
      expect_index(leg, false, r);
      check_list(leg, r);
    }
  }
  chain(threshold_edt);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  chain(g_collide_only ? collide_edt : window_edt);
}

int main(int argc, char **argv) {
  g_collide_only = argc > 1 && strcmp(argv[1], "collide") == 0;
  return arts_rt(argc, argv);
}
