/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* home_acquire_before_create -- an acquire on a block's home rank that names
 * the block before the block's create arrived there waits, parked on the
 * block's name, and runs once on the block the create's arrival installs.
 *
 * Run with ARTS_DB_CREATE_HOLD=1 on two ranks.  Rank 1 creates the block,
 * homed on rank 0, in the run's only create homed on another rank: the create
 * returns at once and its MSG_DB_CREATE is held at rank 1.  Two EDTs on rank
 * 0 name the block, one reading it (RO) and one writing it (RW, which writes
 * nothing): the RW acquire is the one the acquire walk takes in its
 * serialized order on every cell that has one, and the RO acquire is that
 * walk's too where the cell serializes reads (EXCL) and off it elsewhere.  An
 * EDT on rank 0 reads the nodes parked on the name (arts_ooo_debug_parked),
 * re-creating itself until it finds the two acquires parked and, beside them,
 * exactly what the form below parks, and fails the run at once on a node
 * beyond those, or with "window not reached" at the bound; it then satisfies
 * an event whose dependent EDT, on rank 1, opens the hold.  The arrival's
 * install runs each parked acquire on the block it installed.
 *
 * Two forms, by cell.  Where a release opens a record in its EDT's queue that
 * the home's answer closes (VAL and INV under the HOME read source, and
 * FLUSH), the create takes no hold: rank 1 hands the name to the two EDTs,
 * whose acquires are the only nodes parked, and each EDT runs once on the
 * installed block, whose length is the one created (its bytes unspecified).
 * Elsewhere the create acquires: rank 1 writes a pattern, releases, and then
 * readies the two EDTs, so a release that holds nothing of its EDT parks
 * beside their acquires what it sends the home: nothing under the OWNER read
 * source, the EXCL_RELEASE of EXCL·PURGE (landing-less in rank memory,
 * data-less with the CXL store).  Each EDT runs once and reads the pattern.
 * A body that does not run within the bound after the open fails the run.
 *
 * With `given` the block is given to the acquirers' creations and not by a
 * dependence added after them, and everything goes the same way.
 *
 * Arguments: [bound ms] (20000) [given].  Needs the injection hooks.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"

#define HOME 0u
#define CREATOR 1u
#define WORDS 8u
#define BYTES (WORDS * sizeof(uint64_t))
#define MARK 0xACC0000u

#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
        defined(ARTS_READ_SOURCE_HOME) ||                                      \
    defined(ARTS_VALIDITY_FLUSH)
/* A release opens a record in its EDT's queue that the home's answer closes:
 * the create takes no hold. */
#define CREATE_ACQUIRES 0
#else
#define CREATE_ACQUIRES 1
#endif
#if CREATE_ACQUIRES && defined(ARTS_VALIDITY_EXCL) &&                          \
    defined(ARTS_RETENTION_PURGE)
#define RELEASE_PARKS 1u
#else
#define RELEASE_PARKS 0u
#endif

enum { ACQUIRERS = 2 };

static long g_bound_ms = 20000L;
static bool g_given;
/* Rank 0: the acquiring EDTs' runs, incremented by each (release), read by
 * the watch and the tally (acquire). */
static _Atomic(unsigned int) g_runs;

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

static arts_guid_t latch_here(int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  return arts_event_create(&h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

/* Rank 0.  paramv: the block, its mode name.  depv[0]: the block. */
static void acquirer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)paramv[0];
  const char *how = paramv[1] != 0u ? "RW" : "RO";
  const uint64_t *p = (const uint64_t *)depv[0].ptr;
  /* The block the arrival installed is the one rank 1 created. */
  arts_shared_ptr_t h = arts_route_table_lookup_db(g);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  uint64_t len = db != NULL ? atomic_load_explicit(&db->cache.db_size,
                                                   memory_order_relaxed)
                            : 0u;
  arts_shared_release(&h);
  if (p == NULL || db == NULL || len != BYTES) {
    arts_printf("FAIL: home_acquire_before_create: the %s acquire ran with %s "
                "storage on a block of %lu bytes, expected the installed "
                "block of %lu\n",
                how, p == NULL ? "no" : "its", (unsigned long)len,
                (unsigned long)BYTES);
    arts_test_fail();
  } else if (CREATE_ACQUIRES) {
    for (unsigned int i = 0; i < WORDS; i++) {
      if (p[i] != MARK + i) {
        arts_printf("FAIL: home_acquire_before_create: the %s acquire did not "
                    "read the pattern rank 1 wrote\n",
                    how);
        arts_test_fail();
        break;
      }
    }
  }
  (void)atomic_fetch_add_explicit(&g_runs, 1u, memory_order_release);
}

/* Rank 0, after the open: re-creates itself until both acquirers ran.
 * paramv: the clock at the first poll. */
static void watch_runs(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  if (atomic_load_explicit(&g_runs, memory_order_acquire) >= ACQUIRERS) {
    return;
  }
  if (now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: home_acquire_before_create: %u of the %u parked "
                "acquires ran after the open\n",
                atomic_load_explicit(&g_runs, memory_order_acquire),
                (unsigned int)ACQUIRERS);
    fail_and_end();
    return;
  }
  (void)edt_on(watch_runs, HOME, 1, &since, 0, NULL_GUID);
}

/* Rank 1, once the home saw the acquires parked. */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_db_creates_held();
  if (held != 1u) {
    arts_printf("FAIL: home_acquire_before_create: rank 1 held %lu creates, "
                "expected its one\n",
                (unsigned long)held);
    fail_and_end();
    return;
  }
  arts_net_db_create_hold_open();
  uint64_t zero = 0u;
  (void)edt_on(watch_runs, HOME, 1, &zero, 0, NULL_GUID);
}

/* Rank 0, re-creating itself until the acquires (and the form's release
 * message) are parked on the block's name.  paramv: the block, the opener's
 * event, the clock at the first poll. */
static void poll_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  unsigned int acq = arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT);
  unsigned int read = arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT);
  unsigned int pkts = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT);
  unsigned int rel =
      arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_DB_EXCL_RELEASE);
  unsigned int des = arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  bool over = acq > ACQUIRERS || read != 0u || pkts > RELEASE_PARKS ||
              rel > RELEASE_PARKS || des != 0u;
  bool reached =
      acq == ACQUIRERS && pkts == RELEASE_PARKS && rel == RELEASE_PARKS;
  if (over || (!reached && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: home_acquire_before_create: %s: parked on the block's "
                "name %u acquire(s), %u read(s), %u packet(s) (%u "
                "EXCL_RELEASE), %u destroy(s); expected %u acquires and %u "
                "release packet(s)\n",
                over ? "a node beyond the form's" : "window not reached", acq,
                read, pkts, rel, des, (unsigned int)ACQUIRERS,
                (unsigned int)RELEASE_PARKS);
    fail_and_end();
    return;
  }
  if (!reached) {
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(poll_parked, HOME, 3, pv, 0, NULL_GUID);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
}

/* Rank 1. */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g = arts_db_create(
      &p, BYTES, ARTS_DB,
      CREATE_ACQUIRES ? ARTS_DB_PROP_NONE : ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || arts_guid_get_rank(g) != HOME ||
      (CREATE_ACQUIRES && p == NULL) || (!CREATE_ACQUIRES && p != NULL) ||
      arts_net_db_creates_held() != 1u) {
    arts_printf("FAIL: home_acquire_before_create: the create homed on rank 0 "
                "did not return its name at once with its message held\n");
    fail_and_end();
    return;
  }
  arts_guid_t go = latch_here(1);
  arts_guid_t o = edt_on(opener, CREATOR, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(go, o, 0, DB_MODE_SCALAR);
  uint64_t ppv[3] = {(uint64_t)g, (uint64_t)go, 0u};
  (void)edt_on(poll_parked, HOME, 3, ppv, 0, NULL_GUID);

  arts_guid_t released = NULL_GUID;
  if (CREATE_ACQUIRES) {
    for (unsigned int i = 0; i < WORDS; i++) {
      ((uint64_t *)p)[i] = MARK + i;
    }
    released = latch_here(1);
  }
  arts_guid_t a[ACQUIRERS];
  for (unsigned int k = 0; k < ACQUIRERS; k++) {
    uint64_t apv[2] = {(uint64_t)g, k};
    const arts_db_access_mode_t mode = k != 0u ? DB_MODE_RW : DB_MODE_RO;
    const arts_edt_dep_t dep[2] = {{.guid = g, .mode = mode}};
    a[k] = arts_edt_create(
        acquirer, 2, apv, CREATE_ACQUIRES ? 2u : 1u, g_given ? dep : NULL,
        &(arts_edt_hint_t){.rank = HOME, .worker = ARTS_HINT_ANY_WORKER});
    if (!g_given) {
      arts_add_dependence(g, a[k], 0, mode);
    }
    if (CREATE_ACQUIRES) {
      arts_add_dependence(released, a[k], 1, DB_MODE_SCALAR);
    }
  }
  if (CREATE_ACQUIRES) {
    arts_db_release(g);
    arts_event_satisfy(released, NULL_GUID);
  }
}

/* Rank 0, once every EDT of the run's group completed: each acquirer ran
 * once. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int runs = atomic_load_explicit(&g_runs, memory_order_acquire);
  if (runs != ACQUIRERS) {
    arts_printf("FAIL: home_acquire_before_create: the parked acquires ran "
                "%u times, expected %u\n",
                runs, (unsigned int)ACQUIRERS);
    arts_test_fail();
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: home_acquire_before_create: %u acquires on the home "
                "parked before the create and each ran once on the installed "
                "block%s\n",
                (unsigned int)ACQUIRERS,
                CREATE_ACQUIRES ? ", reading the creator's pattern" : "");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u) {
    arts_printf("FAIL: home_acquire_before_create needs two ranks\n");
    fail_and_end();
    return;
  }
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
  ch.rank = CREATOR;
  ch.group = group;
  (void)arts_edt_create(creator, 0, NULL, 0, NULL, &ch);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_bound_ms = strtol(argv[1], NULL, 10);
  }
  g_given = argc > 2 && strcmp(argv[2], "given") == 0;
  return arts_rt(argc, argv);
}
