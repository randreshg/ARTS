/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_destroy_reaches_cachers — a block's destroy retires the block on every
 * rank that holds a descriptor of it, whatever right that rank kept.
 *
 * Rounds of blocks, each homed on a rank H, are written in turn by every other
 * rank (each write turn ordered after the previous one) and then read by every
 * other rank at once, so the last writer keeps the write right and the others
 * keep a read copy or nothing; one block in four has size zero, a block whose
 * caches the home's version bookkeeping never records.  H destroys each block
 * once every hold is released.  A round's latch counts its makers'
 * completions as well as its destroys, so the next round, and the end after
 * the last, follow every operation a maker issued after its release.  After
 * the last round every rank polls its
 * route table for each block it ever held until none is installed and, where
 * the build counts rendezvous landings (ARTS_DEBUG_LANDING_BALANCE), until it
 * has none outstanding; a rank still holding one after 20 s fails the run.  A
 * descriptor a destroy did not reach stays installed whatever it holds, so no
 * label is reused to see it.  Each reader also checks that it sees every
 * write.  Every write turn is ordered, so the program is CDAG-valid.
 *
 * Where the build counts destroy rounds (ARTS_DEBUG_LANDING_BALANCE) each
 * block's home started one round, so a rank is expected to have started one
 * per block it is home of, which each maker reads from the name it created
 * (a NULL hint leaves the home to the build's policy) and a one-shot task on
 * that rank adds to the rank's total before the destroy.  A rank's poll reads
 * its count of started rounds until it reaches that total, then its count of
 * outstanding ones until zero, and at the end the started count must still
 * equal the total: a larger one is a round counted twice.
 *
 * Where the build counts the descriptors a rank ended
 * (ARTS_DEBUG_DB_QUARANTINE) a rank's poll also waits until it ended exactly
 * one descriptor per block it noted (the creator's, the home's, a user's; one
 * rank can note a block more than once).  A block is its (round, index), never
 * its name: a destroyed block's name can be handed out again for a later
 * round's block, so the names of two blocks can be one.  The count takes in
 * every coherent descriptor that ends, a discarded one included (a
 * first-touch stub that lost its install, a create's descriptor whose
 * install failed); it is exact here because a rank readies its writer and
 * its reader of a block one after the other, so its first touch races no
 * other install of the block, and none ends before the first block exists.
 * So a count left on a home or a cache, or a descriptor ended twice, fails
 * the run.  Where the build also counts the names issued and not handed back
 * (ARTS_DEBUG_DB_NAME_QUARANTINE) that count is, once the rounds ended, the
 * count the rank had before the first block.
 *
 * With `miss` the notice finds nothing to retire: before each destroy every
 * rank but the block's home, the rank its name says, retires its own
 * descriptor of the block by identity, after every reader released, so the
 * home's roster still names it and its notice meets an empty slot, which must
 * be answered all the same.
 *
 * Arguments: [miss] [rounds [blocks]] (8, 24).  Needs two ranks.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/db_names.h"
#include "arts/gas/route_table.h"

#ifdef ARTS_DEBUG_LANDING_BALANCE
#define LANDINGS_OUT() arts_db_landings_outstanding()
#else
#define LANDINGS_OUT() ((int64_t)0)
#endif

#define SETTLE_MS 20000L

static unsigned int g_rounds = 8, g_blocks = 24;
static bool g_miss;

/* The destroy rounds this rank is home for; added to by tasks that run here,
 * each ordered before the destroy of its block. */
static _Atomic(uint64_t) g_expected;

#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
static _Atomic(uint64_t) g_base_issued;
#endif

/* The blocks this rank held a descriptor of, recorded by the EDT that ran
 * here with the block: its name and its identity, the (round, index) the maker
 * gave it. */
#define MAX_SEEN 65536u
static arts_guid_t g_seen[MAX_SEEN];
static uint64_t g_seen_id[MAX_SEEN];
static _Atomic(unsigned int) g_nseen;

static void note_seen(arts_guid_t g, uint64_t id) {
  unsigned int i =
      atomic_fetch_add_explicit(&g_nseen, 1u, memory_order_relaxed);
  if (i >= MAX_SEEN) {
    arts_printf("FAIL: db_destroy_reaches_cachers registry full\n");
    arts_test_fail();
    return;
  }
  g_seen[i] = g;
  g_seen_id[i] = id;
}

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

/* An EDT that reads or writes its rank's memory, or whose rank's descriptors
 * the run judges: it names a worker, which keeps its body on `rank`. */
static arts_guid_t edt_kept(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                            const uint64_t *paramv, uint32_t depc,
                            arts_guid_t completion_event) {
  static _Atomic(unsigned int) turn;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = atomic_fetch_add_explicit(&turn, 1u, memory_order_relaxed) %
             (arts_get_first_worker(rank + 1u) - arts_get_first_worker(rank));
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* paramv: g, size, id */
static void user(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  note_seen((arts_guid_t)paramv[0], paramv[2]);
  if (paramv[1] == 0u) {
    return;
  }
  uint32_t *p = (uint32_t *)depv[0].ptr;
  if (p == NULL) {
    arts_printf("FAIL: db_destroy_reaches_cachers user got no storage\n");
    arts_test_fail();
    return;
  }
  if (depv[0].mode == DB_MODE_RW) {
    *p += 1u;
  } else if (*p != arts_get_total_ranks() - 1u) {
    /* Every other rank wrote once before any reader runs. */
    arts_printf("FAIL: db_destroy_reaches_cachers read %u, expected %u\n", *p,
                arts_get_total_ranks() - 1u);
    arts_test_fail();
  }
}

/* Runs on the block's home.  paramv: g, id */
static void count_home(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_fetch_add_explicit(&g_expected, 1u, memory_order_relaxed);
  note_seen((arts_guid_t)paramv[0], paramv[1]);
}

/* Runs on a rank that is not the home, after every reader released.  paramv:
 * g */
static void retire_own(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  arts_shared_ptr_t h = arts_route_table_lookup_db(g);
  if (arts_shared_get(h) == NULL || !arts_route_table_set_destroyed_if(g, h)) {
    arts_printf("FAIL: db_destroy_reaches_cachers rank %u had no descriptor of "
                "block %lu to retire\n",
                arts_get_current_rank(), (unsigned long)g);
    arts_test_fail();
  }
  arts_shared_release(&h);
}

/* paramv: g, round latch */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
}

/* runs on H, its completion counting the round latch down. paramv: round
 * latch, size, miss, id */
static void maker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t size = paramv[1];
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, size, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  if (size != 0u) {
    *(uint32_t *)p = 0u;
  }
  arts_db_release(g);
  uint64_t id = paramv[3];
  note_seen(g, id);
  unsigned int n = arts_get_total_ranks();
  unsigned int here = arts_get_current_rank();
  uint64_t upv[3] = {(uint64_t)g, size, id};

  arts_guid_t readers = latch_on(here, (int32_t)(n - 1u));
  uint64_t dpv[2] = {(uint64_t)g, paramv[0]};
  arts_guid_t d = edt_on(destroyer, here, 2, dpv, 2, NULL_GUID);
  /* The block's home is the rank its name says, which may not be this one:
   * this rank then holds the creator's descriptor, as every other rank holds
   * its users'. */
  unsigned int home = arts_guid_get_rank(g);
  arts_guid_t gate = readers;
  if (paramv[2] != 0u) {
    gate = latch_on(here, (int32_t)(n - 1u));
    for (unsigned int r = 0; r < n; r++) {
      if (r == home) {
        continue;
      }
      uint64_t rpv[1] = {(uint64_t)g};
      arts_guid_t rt = edt_kept(retire_own, r, 1, rpv, 1, gate);
      arts_add_dependence(readers, rt, 0, DB_MODE_SCALAR);
    }
  }
  arts_add_dependence(gate, d, 0, DB_MODE_SCALAR);
  arts_guid_t counted = latch_on(here, 1);
  uint64_t cpv[2] = {(uint64_t)g, id};
  (void)edt_kept(count_home, home, 2, cpv, 0, counted);
  arts_add_dependence(counted, d, 1, DB_MODE_SCALAR);

  arts_guid_t prev = NULL_GUID;
  for (unsigned int k = 1; k < n; k++) {
    unsigned int r = (here + k) % n;
    arts_guid_t done = latch_on(r, 1);
    arts_guid_t w =
        edt_kept(user, r, 3, upv, prev == NULL_GUID ? 1u : 2u, done);
    arts_add_dependence(g, w, 0, DB_MODE_RW);
    if (prev != NULL_GUID) {
      arts_add_dependence(prev, w, 1, DB_MODE_SCALAR);
    }
    prev = done;
  }
  for (unsigned int k = 1; k < n; k++) {
    unsigned int r = (here + k) % n;
    arts_guid_t rd = edt_kept(user, r, 3, upv, 2, readers);
    arts_add_dependence(g, rd, 0, DB_MODE_RO);
    arts_add_dependence(prev, rd, 1, DB_MODE_SCALAR);
  }
}

static int id_order(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a;
  uint64_t y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

/* The number of distinct blocks (identities) among the n first noted. */
static uint64_t distinct_seen(unsigned int n) {
  if (n > MAX_SEEN) {
    n = MAX_SEEN;
  }
  if (n == 0u) {
    return 0u;
  }
  uint64_t *v = (uint64_t *)malloc(n * sizeof(uint64_t));
  if (v == NULL) {
    arts_printf("FAIL: db_destroy_reaches_cachers no memory to count the "
                "blocks noted\n");
    arts_test_fail();
    return 0u;
  }
  memcpy(v, g_seen_id, n * sizeof(uint64_t));
  qsort(v, n, sizeof(uint64_t), id_order);
  uint64_t d = 1u;
  for (unsigned int i = 1; i < n; i++) {
    d += (v[i] != v[i - 1u]) ? 1u : 0u;
  }
  free(v);
  return d;
}

/* paramv: started_ms, done latch, 1 + the distinct blocks noted here (0
 * before the first poll counts them) */
static void poller(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int n = atomic_load_explicit(&g_nseen, memory_order_relaxed);
  uint64_t pv[3] = {paramv[0], paramv[1],
                    paramv[2] != 0u ? paramv[2] : distinct_seen(n) + 1u};
  uint64_t blocks = pv[2] - 1u;
  unsigned int live = 0;
  arts_guid_t first_live = NULL_GUID;
  for (unsigned int i = 0; i < n && i < MAX_SEEN; i++) {
    arts_shared_ptr_t h = arts_route_table_lookup_db(g_seen[i]);
    if (arts_shared_get(h) != NULL) {
      if (live++ == 0u) {
        first_live = g_seen[i];
      }
    }
    arts_shared_release(&h);
  }
  int64_t out = LANDINGS_OUT();
#ifdef ARTS_DEBUG_LANDING_BALANCE
  /* started, then outstanding: a zero read after started reached the total is
   * the rounds' end, not a zero from before they began. */
  uint64_t expected = atomic_load_explicit(&g_expected, memory_order_relaxed);
  uint64_t started = arts_db_destroy_rounds_started();
  if (started > expected) {
    arts_printf("FAIL: db_destroy_reaches_cachers rank %u started %lu destroy "
                "rounds, expected %lu\n",
                arts_get_current_rank(), (unsigned long)started,
                (unsigned long)expected);
    arts_test_fail();
    arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
    return;
  }
  int64_t open =
      (started < expected) ? 1 : arts_db_destroy_rounds_outstanding();
  if (live == 0u && out == 0 && open == 0 &&
      arts_db_destroy_rounds_started() != expected) {
    arts_printf("FAIL: db_destroy_reaches_cachers rank %u started more destroy "
                "rounds than the %lu blocks it is home of\n",
                arts_get_current_rank(), (unsigned long)expected);
    arts_test_fail();
    arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
    return;
  }
#else
  int64_t open = 0;
#endif
  /* Each descriptor ends at its last count's drop, which can trail its
   * uninstall. */
  uint64_t ended = blocks;
#ifdef ARTS_DEBUG_DB_QUARANTINE
  ended = arts_db_descriptors_ended();
  if (ended > blocks) {
    arts_printf("FAIL: db_destroy_reaches_cachers rank %u ended %lu "
                "descriptors, expected %lu\n",
                arts_get_current_rank(), (unsigned long)ended,
                (unsigned long)blocks);
    arts_test_fail();
    arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
    return;
  }
#endif
  if (live == 0u && out == 0 && open == 0 && ended == blocks) {
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
    /* Every round ended, and each handed its name back before it ended. */
    uint64_t issued = arts_db_names_issued();
    uint64_t base = atomic_load_explicit(&g_base_issued, memory_order_relaxed);
    if (issued != base) {
      arts_printf("FAIL: db_destroy_reaches_cachers rank %u counts %lu names "
                  "issued and not handed back after every block was "
                  "destroyed, %lu before the first\n",
                  arts_get_current_rank(), (unsigned long)issued,
                  (unsigned long)base);
      arts_test_fail();
    }
#endif
    arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
    return;
  }
  if (now_ms() - (long)paramv[0] > SETTLE_MS) {
    arts_printf("FAIL: db_destroy_reaches_cachers rank %u: %u destroyed "
                "block(s) still installed (first %lu), %lld landing(s) never "
                "ended, %lld destroy round(s) not ended, %lu of %lu "
                "descriptors ended\n",
                arts_get_current_rank(), live, (unsigned long)first_live,
                (long long)out, (long long)open, (unsigned long)ended,
                (unsigned long)blocks);
    arts_test_fail();
    arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
    return;
  }
  (void)edt_kept(poller, arts_get_current_rank(), 3, pv, 0, NULL_GUID);
}

#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
/* runs on every rank, before any block */
static void baseline(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_base_issued, arts_db_names_issued(),
                        memory_order_relaxed);
}
#endif

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_destroy_reaches_cachers%s %u rounds x %u blocks\n",
                g_miss ? " miss" : "", g_rounds, g_blocks);
  }
  arts_shutdown();
}

static void settle(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  arts_guid_t done = latch_on(0u, (int32_t)n);
  arts_guid_t f = edt_kept(finish, 0u, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(done, f, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < n; r++) {
    uint64_t pv[3] = {(uint64_t)now_ms(), (uint64_t)done, 0u};
    (void)edt_kept(poller, r, 3, pv, 0, NULL_GUID);
  }
}

/* paramv: round */
static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int round = (unsigned int)paramv[0];
  unsigned int n = arts_get_total_ranks();
  arts_guid_t all = latch_on(0u, (int32_t)(2u * g_blocks));
  if (round + 1u < g_rounds) {
    uint64_t npv[1] = {round + 1u};
    arts_guid_t nx = edt_kept(round_edt, 0u, 1, npv, 1, NULL_GUID);
    arts_add_dependence(all, nx, 0, DB_MODE_SCALAR);
  } else {
    arts_guid_t t = edt_kept(settle, 0u, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(all, t, 0, DB_MODE_SCALAR);
  }
  for (unsigned int b = 0; b < g_blocks; b++) {
    unsigned int h = (b + round) % n;
    uint64_t mpv[4] = {(uint64_t)all, (b % 4u == 0u) ? 0u : 64u,
                       g_miss ? 1u : 0u, (uint64_t)round * g_blocks + b};
    (void)edt_on(maker, h, 4, mpv, 0, all);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  int a = 1;
  if (argc > a && strcmp(argv[a], "miss") == 0) {
    g_miss = true;
    a++;
  }
  if (argc > a) {
    g_rounds = (unsigned int)strtoul(argv[a], NULL, 10);
  }
  if (argc > a + 1) {
    g_blocks = (unsigned int)strtoul(argv[a + 1], NULL, 10);
  }
  if (arts_get_total_ranks() < 2u) {
    arts_printf("FAIL: db_destroy_reaches_cachers needs two ranks\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t pv[1] = {0u};
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
  /* Each rank reads its count of names issued before the first block. */
  unsigned int n = arts_get_total_ranks();
  arts_guid_t start = latch_on(0u, (int32_t)n);
  arts_guid_t first = edt_kept(round_edt, 0u, 1, pv, 1, NULL_GUID);
  arts_add_dependence(start, first, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < n; r++) {
    (void)edt_kept(baseline, r, 0, NULL, 0, start);
  }
#else
  (void)edt_kept(round_edt, 0u, 1, pv, 0, NULL_GUID);
#endif
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
