/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_early_message_parks -- a data block's messages that reach its home before
 * the block's create wait there, each parked on the block's name, and run on
 * the block once its create arrives and installs it.
 *
 * Run with ARTS_DB_CREATE_HOLD=1.  Rank 1 creates the block, homed on rank 0,
 * in the run's only create homed on another rank: the create returns at once
 * with the name and its MSG_DB_CREATE is held at rank 1, so nothing installs
 * the block at its home until rank 1 opens its hold.  Each mode sends the home
 * the messages it names meanwhile.  An EDT on the home reads the nodes parked
 * on the name (arts_ooo_debug_parked) of every engine kind, and for the packet
 * kinds of the message types the mode names, re-creating itself until every
 * count is the mode's; a node beyond the mode's counts fails the run at once,
 * and the bound fails it with "window not reached".  It then satisfies an
 * event whose dependent EDT, on rank 1, opens the hold, and the create's
 * arrival installs the block and runs the parked nodes on it.  Every EDT that
 * could be readied while the create is held is counted by the mode, or waits
 * for the event the opener satisfies after the open.
 *
 * Modes (argument 1), with the ranks each needs:
 *   read                (4) a create that takes no hold; rank 1 hands the name
 *                       to a reader on rank 2, with no order to any release,
 *                       whose read request parks (FLUSH: its fetch request).
 *                       The reader runs once, with storage; its bytes are
 *                       unspecified.
 *   read_after_release  (4) an acquiring create: rank 1 writes a pattern,
 *                       releases, and then readies a reader on rank 2, whose
 *                       read request parks beside, under EXCL·PURGE, the
 *                       release's own EXCL_RELEASE (landing-less in rank
 *                       memory, data-less with the CXL store).  The reader
 *                       reads the pattern.  Only on the cells whose release
 *                       holds nothing of its EDT: elsewhere the readying
 *                       stays behind the release's answer, which the held
 *                       create keeps from coming.
 *   write               (4) no hold; a writer on rank 2, whose write request
 *                       parks, writes a pattern once, and a reader on rank 3
 *                       ordered after the writer's completion reads it.
 *   release_leg         (2) an acquiring create: rank 1 writes a pattern and
 *                       releases, and the release's one message to the home
 *                       parks (PUBLISH on VAL and INV under the HOME read
 *                       source, FLUSH_ANNOUNCE on FLUSH, EXCL_RELEASE on
 *                       EXCL·PURGE).  A reader on rank 0, ordered after rank
 *                       1's EDT's completion and after the open, reads the
 *                       pattern.  Not on the cells whose release sends the
 *                       home nothing (the OWNER read source).
 *   destroy             (2) no hold; rank 1 destroys the block at once, and
 *                       its DESTROY parks.  The home's destroy round begins
 *                       and ends once on the installed block.
 *   destroy_refill      (2) the destroy on a name the home handed rank 1 in a
 *                       refill: a block of the 32 GiB class, of which no rank
 *                       holds a share at two ranks, so the create asks the
 *                       home for one name; the home counts it handed out
 *                       until the create arrives.
 * A body each mode readies is required to run, within the bound, and, by the
 * tally that follows every EDT's completion, to have run once.
 *
 * Arguments: <mode> [bound ms] (20000).  Needs the injection hooks; the
 * destroy modes read the destroy rounds (ARTS_DEBUG_LANDING_BALANCE).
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
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/ooo.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"

#define HOME 0u
#define CREATOR 1u
#define THIRD 2u
#define FOURTH 3u
#define WORDS 8u
#define MARK 0x5EED0000u
#define REFILL_BYTES ((uint64_t)32 << 30)

enum mode {
  M_READ,
  M_READ_AFTER_RELEASE,
  M_WRITE,
  M_RELEASE_LEG,
  M_DESTROY,
  M_DESTROY_REFILL,
  M_COUNT
};
static const char *const g_names[M_COUNT] = {"read",    "read_after_release",
                                             "write",   "release_leg",
                                             "destroy", "destroy_refill"};
static int g_mode = M_COUNT;
static long g_bound_ms = 20000L;

#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
        defined(ARTS_READ_SOURCE_HOME) ||                                      \
    defined(ARTS_VALIDITY_FLUSH)
/* A release opens a record in its EDT's queue that the home's answer closes. */
#define RELEASE_HOLDS_EDT 1
#else
#define RELEASE_HOLDS_EDT 0
#endif
#if defined(ARTS_READ_SOURCE_OWNER)
/* A release sends the home nothing. */
#define RELEASE_SENDS_HOME 0
#else
#define RELEASE_SENDS_HOME 1
#endif

/* The bodies a mode requires to run once, on this rank: incremented by the
 * body (release), read by the watch and the tally (acquire). */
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

static unsigned int ranks_needed(void) { return g_mode <= M_WRITE ? 4u : 2u; }

/* What the mode parks on the name, by engine kind and message type. */
struct expect {
  unsigned int read;
  unsigned int pkt_type[2];
  unsigned int pkt_n[2];
  unsigned int acquire;
  unsigned int destroy;
};

static unsigned int write_request_type(void) {
#if defined(ARTS_VALIDITY_EXCL)
  return MSG_DB_EXCL_REQUEST;
#elif defined(ARTS_VALIDITY_FLUSH)
  return MSG_DB_FETCH_REQUEST;
#else
  return MSG_DB_GRANT_REQUEST;
#endif
}

static unsigned int release_leg_type(void) {
#if defined(ARTS_VALIDITY_EXCL)
  return MSG_DB_EXCL_RELEASE;
#elif defined(ARTS_VALIDITY_FLUSH)
  return MSG_DB_FLUSH_ANNOUNCE;
#else
  return MSG_DB_PUBLISH;
#endif
}

static struct expect expected(void) {
  struct expect e = {0u, {MSG_COUNT, MSG_COUNT}, {0u, 0u}, 0u, 0u};
  switch (g_mode) {
  case M_READ:
#ifdef ARTS_VALIDITY_FLUSH
    e.pkt_type[0] = MSG_DB_FETCH_REQUEST;
    e.pkt_n[0] = 1u;
#else
    e.read = 1u;
#endif
    break;
  case M_READ_AFTER_RELEASE:
    e.read = 1u;
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE)
    e.pkt_type[0] = MSG_DB_EXCL_RELEASE;
    e.pkt_n[0] = 1u;
#endif
    break;
  case M_WRITE:
    e.pkt_type[0] = write_request_type();
    e.pkt_n[0] = 1u;
    break;
  case M_RELEASE_LEG:
    e.pkt_type[0] = release_leg_type();
    e.pkt_n[0] = 1u;
    break;
  default:
    e.pkt_type[0] = MSG_DB_DESTROY;
    e.pkt_n[0] = 1u;
    break;
  }
  return e;
}

static bool is_destroy_mode(void) {
  return g_mode == M_DESTROY || g_mode == M_DESTROY_REFILL;
}

static bool acquires(void) {
  return g_mode == M_READ_AFTER_RELEASE || g_mode == M_RELEASE_LEG;
}

static unsigned int refill_class(void) {
  return (unsigned int)arts_db_szhint_encode(REFILL_BYTES);
}

/* The pattern of the modes that check values. */
static void write_pattern(uint64_t *p) {
  for (unsigned int i = 0; i < WORDS; i++) {
    p[i] = MARK + i;
  }
}
static bool holds_pattern(const uint64_t *p) {
  if (p == NULL) {
    return false;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    if (p[i] != MARK + i) {
      return false;
    }
  }
  return true;
}

/* ---- the bodies the modes ready ---------------------------------------- */

/* The reader of read, read_after_release (rank 2) and release_leg (rank 0),
 * and the reader of write (rank 3).  depv[0]: the block, RO. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  if (g_mode == M_READ) {
    if (depv[0].ptr == NULL) {
      arts_printf("FAIL: db_early_message_parks read: the reader of the "
                  "parked request got no storage\n");
      arts_test_fail();
    }
  } else if (!holds_pattern((const uint64_t *)depv[0].ptr)) {
    arts_printf("FAIL: db_early_message_parks %s: the reader on rank %u did "
                "not read the written pattern\n",
                g_names[g_mode], arts_get_current_rank());
    arts_test_fail();
  }
  (void)atomic_fetch_add_explicit(&g_runs, 1u, memory_order_release);
}

/* The writer of write (rank 2).  depv[0]: the block, RW. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  if (depv[0].ptr == NULL) {
    arts_printf("FAIL: db_early_message_parks write: the writer of the parked "
                "request got no storage\n");
    arts_test_fail();
  } else {
    write_pattern((uint64_t *)depv[0].ptr);
  }
  (void)atomic_fetch_add_explicit(&g_runs, 1u, memory_order_release);
}

/* ---- after the open ------------------------------------------------------ */

/* Runs on the rank of a body the mode readied, re-creating itself until that
 * body ran.  paramv: the clock at the first poll (0 before it). */
static void watch_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  if (atomic_load_explicit(&g_runs, memory_order_acquire) != 0u) {
    return;
  }
  if (now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: db_early_message_parks %s: the body on rank %u that "
                "the parked message serves did not run after the open\n",
                g_names[g_mode], arts_get_current_rank());
    fail_and_end();
    return;
  }
  (void)edt_on(watch_body, arts_get_current_rank(), 1, &since, 0, NULL_GUID);
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
/* Runs on the home after the open, re-creating itself until the destroy's
 * round began and ended once.  paramv: the rounds started before, the clock
 * at the first poll. */
static void round_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started > base + 1u) {
    arts_printf("FAIL: db_early_message_parks %s: %lu destroy rounds began "
                "for one destroy\n",
                g_names[g_mode], (unsigned long)(started - base));
    fail_and_end();
    return;
  }
  bool ended = started == base + 1u && open == 0;
  if (ended && g_mode == M_DESTROY_REFILL &&
      arts_db_names_debug_refill_out(refill_class(), CREATOR) != 0u) {
    arts_printf("FAIL: db_early_message_parks destroy_refill: the refill's "
                "name is still counted handed out after its create "
                "arrived\n");
    fail_and_end();
    return;
  }
  if (ended) {
    return;
  }
  if (now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: db_early_message_parks %s: the parked destroy's round "
                "did not begin and end once after the open (%lu started, "
                "%lld outstanding)\n",
                g_names[g_mode], (unsigned long)(started - base),
                (long long)open);
    fail_and_end();
    return;
  }
  uint64_t pv[2] = {base, since};
  (void)edt_on(round_check, HOME, 2, pv, 0, NULL_GUID);
}
#endif

/* Rank 1, once the home saw every node of the mode parked.  paramv: the event
 * that orders the modes' readers after the open. */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_db_creates_held();
  if (held != 1u) {
    arts_printf("FAIL: db_early_message_parks %s: rank 1 held %lu creates, "
                "expected its one\n",
                g_names[g_mode], (unsigned long)held);
    fail_and_end();
    return;
  }
  arts_net_db_create_hold_open();
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
  uint64_t zero = 0u;
  if (g_mode == M_READ || g_mode == M_READ_AFTER_RELEASE || g_mode == M_WRITE) {
    (void)edt_on(watch_body, THIRD, 1, &zero, 0, NULL_GUID);
  }
  if (g_mode == M_WRITE) {
    (void)edt_on(watch_body, FOURTH, 1, &zero, 0, NULL_GUID);
  }
  if (g_mode == M_RELEASE_LEG) {
    (void)edt_on(watch_body, HOME, 1, &zero, 0, NULL_GUID);
  }
}

/* ---- before the open ----------------------------------------------------- */

/* Runs on the home, re-creating itself until every node of the mode is
 * parked on the block's name.  paramv: the block, the opener's event, the
 * clock at the first poll. */
static void poll_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  struct expect e = expected();
  unsigned int read = arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT);
  unsigned int pkts = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT);
  unsigned int acq = arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT);
  unsigned int des = arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  unsigned int typed[2] = {0u, 0u};
  bool over = read > e.read || pkts > e.pkt_n[0] + e.pkt_n[1] ||
              acq > e.acquire || des > e.destroy;
  bool reached = read == e.read && pkts == e.pkt_n[0] + e.pkt_n[1] &&
                 acq == e.acquire && des == e.destroy;
  for (unsigned int k = 0; k < 2u; k++) {
    if (e.pkt_n[k] != 0u) {
      typed[k] = arts_ooo_debug_parked(g, OOO_DB_PACKET, e.pkt_type[k]);
      over = over || typed[k] > e.pkt_n[k];
      reached = reached && typed[k] == e.pkt_n[k];
    }
  }
  if (over || (!reached && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: db_early_message_parks %s: %s: parked on the block's "
                "name %u read(s), %u packet(s) (%u of type %u, %u of type "
                "%u), %u acquire(s), %u destroy(s); the mode parks %u, %u "
                "(%u, %u), %u, %u\n",
                g_names[g_mode],
                over ? "a node beyond the mode's" : "window not reached", read,
                pkts, typed[0], e.pkt_type[0], typed[1], e.pkt_type[1], acq,
                des, e.read, e.pkt_n[0] + e.pkt_n[1], e.pkt_n[0], e.pkt_n[1],
                e.acquire, e.destroy);
    fail_and_end();
    return;
  }
  if (!reached) {
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(poll_parked, HOME, 3, pv, 0, NULL_GUID);
    return;
  }
  if (g_mode == M_DESTROY_REFILL &&
      arts_db_names_debug_refill_out(refill_class(), CREATOR) != 1u) {
    arts_printf("FAIL: db_early_message_parks destroy_refill: the home counts "
                "%u names handed to rank 1 by refills, expected its one\n",
                arts_db_names_debug_refill_out(refill_class(), CREATOR));
    fail_and_end();
    return;
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  /* No round can begin while the one destroy is parked. */
  uint64_t base = arts_db_destroy_rounds_started();
#endif
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
  if (is_destroy_mode()) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
    uint64_t pv[2] = {base, 0u};
    (void)edt_on(round_check, HOME, 2, pv, 0, NULL_GUID);
#endif
  }
}

/* Rank 1.  paramv: the completion event of this EDT (release_leg's reader
 * waits for it). */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t done = (arts_guid_t)paramv[0];
  uint64_t size =
      g_mode == M_DESTROY_REFILL ? REFILL_BYTES : WORDS * sizeof(uint64_t);
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = HOME;
  void *p = NULL;
  arts_guid_t g = arts_db_create(
      &p, size, ARTS_DB,
      acquires() ? ARTS_DB_PROP_NONE : ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || arts_guid_get_rank(g) != HOME ||
      (acquires() && p == NULL) || (!acquires() && p != NULL) ||
      arts_net_db_creates_held() != 1u) {
    arts_printf("FAIL: db_early_message_parks %s: the create homed on rank 0 "
                "did not return its name at once with its message held\n",
                g_names[g_mode]);
    fail_and_end();
    return;
  }
  /* The opener waits for the home's poll; the readers that follow the open
   * wait for the opener's event. */
  arts_guid_t go = latch_here(1);
  arts_guid_t opened = latch_here(1);
  uint64_t opv[1] = {(uint64_t)opened};
  arts_guid_t o = edt_on(opener, CREATOR, 1, opv, 1, NULL_GUID);
  arts_add_dependence(go, o, 0, DB_MODE_SCALAR);
  uint64_t ppv[3] = {(uint64_t)g, (uint64_t)go, 0u};
  (void)edt_on(poll_parked, HOME, 3, ppv, 0, NULL_GUID);

  switch (g_mode) {
  case M_READ: {
    arts_guid_t r = edt_on(reader, THIRD, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(g, r, 0, DB_MODE_RO);
    break;
  }
  case M_READ_AFTER_RELEASE: {
    write_pattern((uint64_t *)p);
    arts_guid_t released = latch_here(1);
    arts_guid_t r = edt_on(reader, THIRD, 0, NULL, 2, NULL_GUID);
    arts_add_dependence(g, r, 0, DB_MODE_RO);
    arts_add_dependence(released, r, 1, DB_MODE_SCALAR);
    arts_db_release(g);
    arts_event_satisfy(released, NULL_GUID);
    break;
  }
  case M_WRITE: {
    arts_guid_t wrote = latch_here(1);
    arts_guid_t w = edt_on(writer, THIRD, 0, NULL, 1, wrote);
    arts_guid_t r = edt_on(reader, FOURTH, 0, NULL, 2, NULL_GUID);
    arts_add_dependence(g, r, 0, DB_MODE_RO);
    arts_add_dependence(wrote, r, 1, DB_MODE_SCALAR);
    arts_add_dependence(g, w, 0, DB_MODE_RW);
    break;
  }
  case M_RELEASE_LEG: {
    write_pattern((uint64_t *)p);
    arts_guid_t r = edt_on(reader, HOME, 0, NULL, 3, NULL_GUID);
    arts_add_dependence(g, r, 0, DB_MODE_RO);
    arts_add_dependence(done, r, 1, DB_MODE_SCALAR);
    arts_add_dependence(opened, r, 2, DB_MODE_SCALAR);
    arts_db_release(g);
    break;
  }
  default:
    arts_db_destroy(g);
    break;
  }
}

/* ---- the end --------------------------------------------------------------
 */

/* Runs on every rank once every EDT of the run completed: the bodies the mode
 * readied on this rank each ran once. */
static void tally(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int here = arts_get_current_rank();
  unsigned int want = 0u;
  if (here == THIRD && g_mode <= M_WRITE) {
    want = 1u;
  } else if (here == FOURTH && g_mode == M_WRITE) {
    want = 1u;
  } else if (here == HOME && g_mode == M_RELEASE_LEG) {
    want = 1u;
  }
  unsigned int runs = atomic_load_explicit(&g_runs, memory_order_acquire);
  if (runs != want) {
    arts_printf("FAIL: db_early_message_parks %s: rank %u ran %u of the "
                "mode's bodies, expected %u\n",
                g_names[g_mode], here, runs, want);
    arts_test_fail();
  }
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_early_message_parks %s: every message the mode sent "
                "parked at the home until the create arrived, and ran on the "
                "installed block\n",
                g_names[g_mode]);
  }
  arts_shutdown();
}

/* Rank 0, once every EDT of the run's group completed. */
static void after_group(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  arts_guid_t all = latch_here((int32_t)n);
  arts_guid_t f = edt_on(finish, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(all, f, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < n; r++) {
    (void)edt_on(tally, r, 0, NULL, 0, all);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (g_mode == M_COUNT || arts_get_total_ranks() != ranks_needed()) {
    arts_printf("FAIL: db_early_message_parks: mode %s on %u rank(s)\n",
                g_mode == M_COUNT ? "unknown" : g_names[g_mode],
                arts_get_total_ranks());
    fail_and_end();
    return;
  }
  if ((g_mode == M_READ_AFTER_RELEASE && RELEASE_HOLDS_EDT) ||
      (g_mode == M_RELEASE_LEG && !RELEASE_SENDS_HOME)) {
    arts_printf("FAIL: db_early_message_parks %s has no subject on this "
                "cell\n",
                g_names[g_mode]);
    fail_and_end();
    return;
  }
#ifndef ARTS_DEBUG_LANDING_BALANCE
  if (is_destroy_mode()) {
    arts_printf("FAIL: db_early_message_parks %s reads the destroy rounds "
                "(ARTS_DEBUG_LANDING_BALANCE)\n",
                g_names[g_mode]);
    fail_and_end();
    return;
  }
#endif
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_guid_t done = latch_here(1);
  uint64_t cpv[1] = {(uint64_t)done};
  arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
  ch.rank = CREATOR;
  ch.group = group;
  ch.completion_event = done;
  (void)arts_edt_create(creator, 1, cpv, 0, NULL, &ch);
  arts_guid_t a = edt_on(after_group, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(group, a, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    for (int m = 0; m < M_COUNT; m++) {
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
