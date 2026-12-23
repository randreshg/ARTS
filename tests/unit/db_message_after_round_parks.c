/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_message_after_round_parks -- a message for a data block whose destroy
 * round has ended, which only a program outside the destroy contract sends,
 * waits at the block's home, parked on the block's name, like a message that
 * precedes its block's create: the run does not end, and the node stays
 * parked until the name's next block is installed or the run ends.
 *
 * Rank 0 creates a block homed there, taking no hold, and destroys it; an EDT
 * on rank 0 re-creates itself until the round began and ended
 * (ARTS_DEBUG_LANDING_BALANCE), so the block has left its route slot and its
 * name was handed back.  Then, on rank 1, which never touched the block:
 *
 *   parks  a writer acquires the block (its write request leaves for the
 *          home) and another EDT destroys it a second time.  An EDT on rank 0
 *          reads the nodes parked on the name (arts_ooo_debug_parked),
 *          re-creating itself until the write request and the second DESTROY
 *          are parked, one each and nothing else, and records its verdict.
 *          Nothing creates a block of the class afterwards, so nothing
 *          drains them: the teardown counts them among the work the end left
 *          undone (its QUIESCENCE-DEBUG line, ooo=2 on rank 0).  The writer
 *          never runs.
 *   home   the same on the block's home rank: an EDT there acquires the
 *          block and another, holding nothing of it, destroys it a second
 *          time; the acquire and the destroy park, one each and nothing else
 *          (ooo=2 on rank 0, the acquiring EDT admitted and never run).
 *   d2     the block is of the 4 GiB class, whose names no thread keeps in a
 *          magazine or a ring, so a name handed back is the class's next
 *          name the home's own create takes.  Rank 1 destroys it a second
 *          time; once that DESTROY is seen parked, the EDT on rank 0 creates
 *          a block of the class, taking no hold, which the home issues the
 *          parked name: in a Debug build the create's install finds the name
 *          reserved by the parked message and ends the run naming the
 *          program's error, which is this mode's verdict.  A create that
 *          returns fails it.  A write request of so large a block would
 *          advertise a landing of its size, so the parked message here is
 *          the destroy.
 *
 * Every EDT that completes, but main_edt and the one that ends the run, is in
 * one group (what a member creates joins it), and in parks and home the run
 * ends from an EDT that waits for the group, so rank 0's count line is the
 * same on every schedule.  The writer, which never completes, is created
 * outside the group and is handed the block only once the round ended.
 *
 * A poll that sees no progress within the bound fails the run with "window
 * not reached".  Arguments: <parks|home|d2> [bound ms] (20000).  Needs two
 * ranks, the injection hooks and the landing count.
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
#include "arts/ooo.h"
#include "arts/transport/protocol.h"

#define HOME 0u
#define OTHER 1u
#define SMALL_BYTES 64u
#define LARGE_BYTES ((uint64_t)4 << 30)

enum { MODE_PARKS, MODE_HOME, MODE_D2, MODES };
static const char *const g_names[MODES] = {"parks", "home", "d2"};
static int g_mode = MODES;
static long g_bound_ms = 20000L;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* An EDT in `group` (NULL_GUID: the creator's current group). */
static arts_guid_t edt_in(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc) {
  return edt_in(fn, rank, paramc, paramv, depc, NULL_GUID);
}

/* Rank 0: set by the poll that saw the mode's nodes parked, read by the EDT
 * that ends the run once the group completed. */
static _Atomic(unsigned int) g_judged;

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

static unsigned int write_request_type(void) {
#if defined(ARTS_VALIDITY_EXCL)
  return MSG_DB_EXCL_REQUEST;
#elif defined(ARTS_VALIDITY_FLUSH)
  return MSG_DB_FETCH_REQUEST;
#else
  return MSG_DB_GRANT_REQUEST;
#endif
}

static uint64_t block_bytes(void) {
  return g_mode == MODE_D2 ? LARGE_BYTES : SMALL_BYTES;
}

/* Rank 1 (parks) or rank 0 (home).  depv[0]: the destroyed block, RW. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: db_message_after_round_parks %s: the write acquire of "
              "a block whose round ended was served\n",
              g_names[g_mode]);
  fail_and_end();
}

/* Rank 1, or rank 0 in home, holding nothing of the block.  paramv: the
 * block. */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

/* Rank 0: the home's next create of the class, issued the parked name. */
static void recreate(arts_guid_t g) {
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g2 =
      arts_db_create(&p, block_bytes(), ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  arts_printf("FAIL: db_message_after_round_parks d2: the home's next create "
              "of the class returned %lu (the parked name %lu) without "
              "ending the run\n",
              (unsigned long)g2, (unsigned long)g);
  fail_and_end();
}

/* Rank 0, re-creating itself until the mode's messages are parked on the
 * block's name.  paramv: the block, the clock at the first poll. */
static void poll_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  /* parks: a write request and a DESTROY packet; d2: a DESTROY packet;
   * home: an acquire and a destroy of the home rank. */
  unsigned int want_write = g_mode == MODE_PARKS ? 1u : 0u;
  unsigned int want_packet_destroy = g_mode == MODE_HOME ? 0u : 1u;
  unsigned int want_home = g_mode == MODE_HOME ? 1u : 0u;
  unsigned int pkts = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT);
  unsigned int wr =
      arts_ooo_debug_parked(g, OOO_DB_PACKET, write_request_type());
  unsigned int des = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_DB_DESTROY);
  unsigned int read = arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT);
  unsigned int acq = arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT);
  unsigned int hdes = arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  unsigned int want_pkts = want_write + want_packet_destroy;
  bool over = read != 0u || pkts > want_pkts || wr > want_write ||
              des > want_packet_destroy || acq > want_home || hdes > want_home;
  bool reached = pkts == want_pkts && wr == want_write &&
                 des == want_packet_destroy && acq == want_home &&
                 hdes == want_home;
  if (over || (!reached && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: db_message_after_round_parks %s: %s: parked on the "
                "name %u packet(s) (%u write request(s), %u DESTROY), %u "
                "read(s), %u acquire(s), %u home destroy(s); expected %u, "
                "(%u, %u), 0, %u, %u\n",
                g_names[g_mode],
                over ? "a node beyond the mode's" : "window not reached", pkts,
                wr, des, read, acq, hdes, want_pkts, want_write,
                want_packet_destroy, want_home, want_home);
    fail_and_end();
    return;
  }
  if (!reached) {
    uint64_t pv[2] = {paramv[0], since};
    (void)edt_on(poll_parked, HOME, 2, pv, 0);
    return;
  }
  if (g_mode == MODE_D2) {
    recreate(g);
    return;
  }
  atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
}

/* Rank 0, once every EDT of the group completed: the verdict and the end. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf("FAIL: db_message_after_round_parks %s: every EDT completed "
                "before the poll's verdict\n",
                g_names[g_mode]);
    fail_and_end();
    return;
  }
  arts_printf("PASS: db_message_after_round_parks %s: %s sent after the "
              "block's round ended are parked at its home\n",
              g_names[g_mode],
              g_mode == MODE_PARKS
                  ? "a write request and a second destroy"
                  : "an acquire and a second destroy of the home rank");
  arts_shutdown();
}

/* Rank 0, re-creating itself until the first destroy's round ended.
 * paramv: the block, the rounds started before it, the clock at the first
 * poll, the writer (NULL_GUID in d2). */
static void round_wait(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t base = paramv[1];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (!(started == base + 1u && open == 0)) {
    if (started > base + 1u || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_message_after_round_parks %s: window not "
                  "reached: the first destroy's round did not begin and end "
                  "once (%lu started, %lld outstanding)\n",
                  g_names[g_mode], (unsigned long)(started - base),
                  (long long)open);
      fail_and_end();
      return;
    }
    uint64_t pv[4] = {paramv[0], base, since, paramv[3]};
    (void)edt_on(round_wait, HOME, 4, pv, 0);
    return;
  }
  uint64_t gpv[1] = {(uint64_t)g};
  unsigned int from = g_mode == MODE_HOME ? HOME : OTHER;
  if (g_mode != MODE_D2) {
    arts_add_dependence(g, (arts_guid_t)paramv[3], 0, DB_MODE_RW);
  }
  (void)edt_on(destroyer, from, 1, gpv, 0);
  uint64_t ppv[2] = {(uint64_t)g, 0u};
  (void)edt_on(poll_parked, HOME, 2, ppv, 0);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (g_mode == MODES || arts_get_total_ranks() != 2u) {
    arts_printf("FAIL: db_message_after_round_parks: mode %s on %u rank(s); "
                "a mode of parks, home or d2 on two ranks\n",
                g_mode == MODES ? "unknown" : g_names[g_mode],
                arts_get_total_ranks());
    fail_and_end();
    return;
  }
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, block_bytes(), ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || arts_guid_get_rank(g) != HOME) {
    arts_printf("FAIL: db_message_after_round_parks %s: no block homed on "
                "rank 0\n",
                g_names[g_mode]);
    fail_and_end();
    return;
  }
  uint64_t base = arts_db_destroy_rounds_started();
  arts_db_destroy(g);
  /* Outside the group: its acquire parks and it never completes. */
  arts_guid_t w = NULL_GUID;
  if (g_mode != MODE_D2) {
    w = edt_on(writer, g_mode == MODE_HOME ? HOME : OTHER, 0, NULL, 1);
  }
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  uint64_t pv[4] = {(uint64_t)g, base, 0u, (uint64_t)w};
  (void)edt_in(round_wait, HOME, 4, pv, 0, group);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    for (int m = 0; m < MODES; m++) {
      if (strcmp(argv[1], g_names[m]) == 0) {
        g_mode = m;
      }
    }
  }
  if (argc > 2) {
    g_bound_ms = strtol(argv[2], NULL, 10);
  }
  return arts_rt(argc, argv);
}
