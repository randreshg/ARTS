/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_destroy_ack_hold — a destroy round whose one answer is held: the
 * destroying EDT goes on, the home keeps its round open until the answer
 * arrives, and an end that cuts the round leaves it to the teardown.
 *
 * Run with ARTS_CACHE_DESTROY_ACK_HOLD=1, which makes each rank hold the
 * answers it would send to a destroy notice until its hold is opened.
 *
 * A round has a home H and a peer P.  A task on H creates a block homed
 * there, writes it and releases it; a task on P reads it and returns; H's
 * destroyer, ordered after that read's release, destroys the block and
 * creates a successor, which records that it ran.  P polls until it has held
 * exactly one answer and no longer has the block installed: the notice
 * reached it, retired its descriptor and its answer is held; it then
 * satisfies an event on H.  The task on H that this event fires waits for
 * the successor's record (a destroy that waited for its round would never
 * let the successor run, and the run fails 20 s later) and then checks the
 * block's home and, where the build counts destroy rounds
 * (ARTS_DEBUG_LANDING_BALANCE), that H started one round and that it is the
 * one outstanding.  The home is retired, no lookup finds it, and it stays the
 * value of its route slot, under its window tag (arts_route_window_tag),
 * until its round ends; but under EXCL·RETAIN: there P's read grant, which
 * its notice cancelled, keeps a count on the marked word until P's held
 * answer reports it, and the marked home stays live in its slot until that
 * answer takes its last count and retires it.  One chain of tasks carries a
 * round, so none is left running when a round, or the run, ends; no task pins
 * the descriptor to watch it.
 *
 *   release  two rounds, (H, P) = (0, 1) then (1, 0).  After H's checks a
 *            task on P opens P's hold; where the build counts destroy rounds,
 *            H then polls until its round ended, having started exactly one,
 *            and requires its home no longer found and its slot left.
 *            Where the build counts the descriptors a rank ended
 *            (ARTS_DEBUG_DB_QUARANTINE), P's poll also waits until P ended
 *            exactly one descriptor since its reader began, its descriptor of
 *            the block, which its last count's drop ends after the retire;
 *            and H's poll, once its round ended, until H ended exactly one
 *            since its checks, its home's: a count left on either descriptor
 *            keeps it.  Each rank opens its hold once and has held exactly
 *            one answer at the end.
 *   cut      one round, (0, 1).  After H's checks the same DB-free task ends
 *            the run, the hold never opened: the round is the teardown's,
 *            and its home, still in its slot, the retired-home walk's.
 *   rdzv     the cut, ended by ARTS_NET_RDZV_CUT=1 instead: the block is
 *            empty, so its read moves no payload, and after H's checks a
 *            second block's read on P is the payload whose arrival the hook
 *            withholds, which ends the run from P.
 *
 * A poll that sees no progress for 20 s fails the run.  Needs two ranks and
 * the injection hooks.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/db.h"
#include "arts/gas/route_table.h"
#include "arts/transport/net.h"
#include "arts/utils/shared.h"
#include "../test_failure_status.h"

#define SETTLE_MS 20000L
#define BYTES 64u
#define ROUNDS 2u

enum { MODE_RELEASE = 0, MODE_CUT = 1, MODE_RDZV = 2 };

static const char *const g_mode_name[] = {"release", "cut", "rdzv"};

/* Per round, on its home: the destroyer's successor ran.  Stored with release
 * by the successor, loaded with acquire by the task that waits for it. */
static _Atomic(bool) g_successor_ran[ROUNDS];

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

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static bool installed(arts_guid_t g) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(g);
  bool live = arts_shared_get(h) != NULL;
  arts_shared_release(&h);
  return live;
}

/* Whether the route slot that names `g` holds an object, and its tag. */
static bool slot_holds(arts_guid_t g, uint64_t *tag) {
  arts_route_item_t *slot = arts_route_table_debug_slot(g);
  *tag = 0u;
  if (slot == NULL) {
    return false;
  }
  arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
  bool held = h != NULL;
  if (held) {
    *tag = arts_shared_tag(h);
  }
  arts_shared_release(&h);
  return held;
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* Parameters every task of a round carries. */
enum {
  P_MODE = 0,
  P_ROUND,
  P_HOME,
  P_PEER,
  P_BLOCK,
  P_HELD_EVENT, /* on the home: the peer holds the answer */
  P_SINCE,
  P_PEER_ENDED, /* the peer's descriptors ended when its reader began */
  P_HOME_ENDED, /* the home's descriptors ended at its checks */
  P_COUNT
};

/* ---- the end of the release mode --------------------------------------- */

/* runs on every rank; its completion counts down the finish's latch */
static void final_count(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_destroy_acks_held();
  if (held != 1u) {
    arts_printf("FAIL: db_destroy_ack_hold rank %u held %lu answer(s) over "
                "the run, expected 1\n",
                arts_get_current_rank(), (unsigned long)held);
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
    arts_printf("PASS: db_destroy_ack_hold release %u rounds, each answer "
                "held and then sent once\n",
                ROUNDS);
  }
  arts_shutdown();
}

static void after_round(const uint64_t *paramv) {
  unsigned int round = (unsigned int)paramv[P_ROUND];
  if (round + 1u < ROUNDS) {
    uint64_t pv[2] = {paramv[P_MODE], round + 1u};
    (void)edt_on(round_edt, 0u, 2, pv, 0, NULL_GUID);
    return;
  }
  unsigned int n = arts_get_total_ranks();
  arts_guid_t all = latch_on(0u, (int32_t)n);
  arts_guid_t f = edt_on(finish, 0u, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(all, f, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < n; r++) {
    (void)edt_on(final_count, r, 0, NULL, 0, all);
  }
}

/* runs on the home, after the peer opened its hold */
static void settle(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
#if defined(ARTS_DEBUG_LANDING_BALANCE) || defined(ARTS_DEBUG_DB_QUARANTINE)
  uint64_t pv[P_COUNT];
  memcpy(pv, paramv, sizeof(pv));
  if (pv[P_SINCE] == 0u) {
    pv[P_SINCE] = (uint64_t)now_ms();
  }
  bool late = now_ms() - (long)pv[P_SINCE] > SETTLE_MS;
#ifdef ARTS_DEBUG_LANDING_BALANCE
  /* started, then outstanding: a zero read after the start was counted is
   * the round's end. */
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started != 1u) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: home %u started %lu "
                "destroy rounds, expected 1\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)started);
    fail_and_end();
    return;
  }
  if (open != 0) {
    if (late) {
      arts_printf("FAIL: db_destroy_ack_hold round %lu: %lld destroy round(s) "
                  "still outstanding on home %u after its peer opened its "
                  "hold: the held answer never arrived\n",
                  (unsigned long)paramv[P_ROUND], (long long)open,
                  arts_get_current_rank());
      fail_and_end();
      return;
    }
    (void)edt_on(settle, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
    return;
  }
  /* The round ended after the home's retire: the home is gone, and its end
   * took it out of its slot. */
  uint64_t tag = 0u;
  if (installed((arts_guid_t)paramv[P_BLOCK]) ||
      slot_holds((arts_guid_t)paramv[P_BLOCK], &tag)) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: home %u's round ended "
                "with the block still in its route slot (tag %lu)\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)tag);
    fail_and_end();
    return;
  }
#endif
#ifdef ARTS_DEBUG_DB_QUARANTINE
  /* The home's descriptor is the one this rank ends after its checks: it
   * ends at its last count's drop, which can trail the round's end. */
  uint64_t ended = arts_db_descriptors_ended() - pv[P_HOME_ENDED];
  if (ended > 1u) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: home %u ended %lu "
                "descriptors after its checks, expected 1\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)ended);
    fail_and_end();
    return;
  }
  if (ended == 0u) {
    if (late) {
      arts_printf("FAIL: db_destroy_ack_hold round %lu: home %u's descriptor "
                  "of the destroyed block did not end after its peer opened "
                  "its hold: a count is left on it\n",
                  (unsigned long)paramv[P_ROUND], arts_get_current_rank());
      fail_and_end();
      return;
    }
    (void)edt_on(settle, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
    return;
  }
#endif
#endif
  after_round(paramv);
}

/* runs on the peer, the rank that holds the answer */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_net_destroy_ack_hold_open();
  uint64_t held = arts_net_destroy_acks_held();
  if (held != 1u) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u has held %lu "
                "answer(s) at its open, expected 1\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)held);
    fail_and_end();
    return;
  }
  uint64_t pv[P_COUNT];
  memcpy(pv, paramv, sizeof(pv));
  pv[P_SINCE] = 0u;
  (void)edt_on(settle, (unsigned int)paramv[P_HOME], P_COUNT, pv, 0,
               NULL_GUID);
}

/* ---- the rdzv mode's second block --------------------------------------- */

static void must_not_run(uint32_t paramc, const uint64_t *paramv,
                         uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: db_destroy_ack_hold rdzv: the task whose payload was "
              "withheld ran\n");
  fail_and_end();
}

/* ---- the round ----------------------------------------------------------- */

/* runs on the home, fired by the peer's event (the answer is held, after the
 * peer's retire); waits for the destroyer's successor, then checks the home */
static void check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[P_COUNT];
  memcpy(pv, paramv, sizeof(pv));
  if (pv[P_SINCE] == 0u) {
    pv[P_SINCE] = (uint64_t)now_ms();
  }
  unsigned int mode = (unsigned int)paramv[P_MODE];
  unsigned int round = (unsigned int)paramv[P_ROUND];
  arts_guid_t g = (arts_guid_t)paramv[P_BLOCK];
  if (!atomic_load_explicit(&g_successor_ran[round], memory_order_acquire)) {
    if (now_ms() - (long)pv[P_SINCE] > SETTLE_MS) {
      arts_printf("FAIL: db_destroy_ack_hold %s round %u: the destroyer's "
                  "successor did not run while the answer is held: the "
                  "destroy waited for its round\n",
                  g_mode_name[mode], round);
      fail_and_end();
      return;
    }
    (void)edt_on(check, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
    return;
  }
  bool ok = true;
  uint64_t tag = 0u;
  bool held = slot_holds(g, &tag);
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  /* The peer's cancelled grant, which its held answer reports, is still a
   * count on the marked word, so the home is not retired: live in its
   * slot. */
  if (!installed(g) || !held || tag != (uint64_t)g) {
    arts_printf("FAIL: db_destroy_ack_hold %s round %u: the marked home is "
                "not live in its slot while its peer's cancelled grant is "
                "still counted\n",
                g_mode_name[mode], round);
    ok = false;
  }
#else
  /* Retired, so no lookup finds it, and kept in its slot under its window
   * tag while its round is open. */
  if (installed(g) || !held || tag != arts_route_window_tag(g)) {
    arts_printf("FAIL: db_destroy_ack_hold %s round %u: the destroyed home is "
                "%s, its slot %s with tag %lu, while its round is open\n",
                g_mode_name[mode], round,
                installed(g) ? "still found" : "not found",
                held ? "holding an object" : "empty", (unsigned long)tag);
    ok = false;
  }
#endif
#ifdef ARTS_DEBUG_LANDING_BALANCE
  uint64_t started = arts_db_destroy_rounds_started();
  int64_t open = arts_db_destroy_rounds_outstanding();
  if (started != 1u || open != 1) {
    arts_printf("FAIL: db_destroy_ack_hold %s round %u: home %u started %lu "
                "destroy round(s) with %lld outstanding while its one answer "
                "is held, expected 1 and 1\n",
                g_mode_name[mode], round, arts_get_current_rank(),
                (unsigned long)started, (long long)open);
    ok = false;
  }
#endif
  if (!ok) {
    fail_and_end();
    return;
  }
  if (mode == MODE_RELEASE) {
#ifdef ARTS_DEBUG_DB_QUARANTINE
    /* The held answer keeps the round, and so the home's descriptor, open. */
    pv[P_HOME_ENDED] = arts_db_descriptors_ended();
#endif
    (void)edt_on(opener, (unsigned int)paramv[P_PEER], P_COUNT, pv, 0,
                 NULL_GUID);
    return;
  }
  arts_printf("PASS: db_destroy_ack_hold %s: the answer is held and its round "
              "open before the end\n",
              g_mode_name[mode]);
  if (mode == MODE_CUT) {
    arts_shutdown();
    return;
  }
  /* A payload for the peer, whose arrival the rendezvous hook withholds. */
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = arts_get_current_rank();
  void *p = NULL;
  arts_guid_t g2 = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  if (g2 == NULL_GUID || p == NULL) {
    arts_printf("FAIL: db_destroy_ack_hold rdzv: create refused\n");
    fail_and_end();
    return;
  }
  memset(p, 0x77, BYTES);
  arts_db_release(g2);
  arts_guid_t rd = edt_on(must_not_run, (unsigned int)paramv[P_PEER], 0, NULL,
                          1, NULL_GUID);
  arts_add_dependence(g2, rd, 0, DB_MODE_RO);
}

/* runs on the peer; polls until its one answer is held and its descriptor of
 * the block gone */
static void probe(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[P_COUNT];
  memcpy(pv, paramv, sizeof(pv));
  if (pv[P_SINCE] == 0u) {
    pv[P_SINCE] = (uint64_t)now_ms();
  }
  /* The count first: an answer counted held was sent after its notice's
   * retire, so the lookup that follows sees that retire. */
  uint64_t held = arts_net_destroy_acks_held();
  bool live = installed((arts_guid_t)paramv[P_BLOCK]);
  if (held > 1u) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u held %lu "
                "answers, expected 1\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)held);
    fail_and_end();
    return;
  }
  bool ended = true;
#ifdef ARTS_DEBUG_DB_QUARANTINE
  if (paramv[P_MODE] == MODE_RELEASE) {
    /* The descriptor ends at its last count's drop, which can trail the
     * answer's hold: the notice's dispatch holds a count across it. */
    uint64_t n = arts_db_descriptors_ended() - pv[P_PEER_ENDED];
    if (n > 1u) {
      arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u ended %lu "
                  "descriptors since its reader began, expected 1\n",
                  (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                  (unsigned long)n);
      fail_and_end();
      return;
    }
    ended = n == 1u;
  }
#endif
  if (held == 1u && !live) {
    if (ended) {
      arts_event_satisfy((arts_guid_t)paramv[P_HELD_EVENT], NULL_GUID);
      return;
    }
    if (now_ms() - (long)pv[P_SINCE] > SETTLE_MS) {
      arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u's descriptor "
                  "of the block, retired by its notice, did not end: a count "
                  "is left on it\n",
                  (unsigned long)paramv[P_ROUND], arts_get_current_rank());
      fail_and_end();
      return;
    }
    (void)edt_on(probe, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
    return;
  }
  if (held == 1u || now_ms() - (long)pv[P_SINCE] > SETTLE_MS) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u has held %lu "
                "answer(s) with the block %s: no answer to the block's notice "
                "is held after its retire\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank(),
                (unsigned long)held, live ? "still installed" : "gone");
    fail_and_end();
    return;
  }
  (void)edt_on(probe, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
}

/* runs on the home, next after the destroyer. paramv: the round */
static void successor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_successor_ran[paramv[0]], true,
                        memory_order_release);
}

/* runs on the home, after the reader's release. paramv: the block, the
 * round */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
  (void)edt_on(successor, arts_get_current_rank(), 1, &paramv[1], 0,
               NULL_GUID);
}

/* runs on the peer with the block; depv[0]: the block, read */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t pv[P_COUNT];
  memcpy(pv, paramv, sizeof(pv));
#ifdef ARTS_DEBUG_DB_QUARANTINE
  pv[P_PEER_ENDED] = arts_db_descriptors_ended();
#endif
  if (paramv[P_MODE] != MODE_RDZV) {
    const unsigned char *p = (const unsigned char *)depv[0].ptr;
    unsigned char want = (unsigned char)(0x40u + paramv[P_ROUND]);
    if (p == NULL || p[0] != want || p[BYTES - 1u] != want) {
      arts_printf("FAIL: db_destroy_ack_hold round %lu: the reader did not "
                  "read what the home wrote\n",
                  (unsigned long)paramv[P_ROUND]);
      arts_test_fail();
    }
  }
  if (arts_net_destroy_acks_held() != 0u) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: rank %u held an answer "
                "before any notice reached it\n",
                (unsigned long)paramv[P_ROUND], arts_get_current_rank());
    arts_test_fail();
  }
  (void)edt_on(probe, arts_get_current_rank(), P_COUNT, pv, 0, NULL_GUID);
}

/* runs on the home. paramv: mode, round, home, peer */
static void maker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int here = arts_get_current_rank();
  uint64_t size = (paramv[P_MODE] == MODE_RDZV) ? 0u : BYTES;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = here;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, size, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  if (g == NULL_GUID || (size != 0u && p == NULL) ||
      arts_guid_get_rank(g) != here) {
    arts_printf("FAIL: db_destroy_ack_hold round %lu: no block homed on rank "
                "%u\n",
                (unsigned long)paramv[P_ROUND], here);
    fail_and_end();
    return;
  }
  if (size != 0u) {
    memset(p, (int)(0x40u + paramv[P_ROUND]), size);
  }
  arts_db_release(g);
  arts_guid_t held = latch_on(here, 1);
  arts_guid_t read_done = latch_on(here, 1);
  uint64_t pv[P_COUNT] = {paramv[P_MODE], paramv[P_ROUND], paramv[P_HOME],
                          paramv[P_PEER], (uint64_t)g,     (uint64_t)held,
                          0u,             0u,              0u};
  arts_guid_t c = edt_on(check, here, P_COUNT, pv, 1, NULL_GUID);
  arts_add_dependence(held, c, 0, DB_MODE_SCALAR);
  uint64_t dpv[2] = {(uint64_t)g, paramv[P_ROUND]};
  arts_guid_t d = edt_on(destroyer, here, 2, dpv, 1, NULL_GUID);
  arts_add_dependence(read_done, d, 0, DB_MODE_SCALAR);
  arts_guid_t rd = edt_on(reader, (unsigned int)paramv[P_PEER], P_COUNT, pv, 1,
                          read_done);
  arts_add_dependence(g, rd, 0, DB_MODE_RO);
}

/* paramv: mode, round */
static void round_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int home = (unsigned int)paramv[1] % 2u;
  uint64_t pv[4] = {paramv[0], paramv[1], home, 1u - home};
  (void)edt_on(maker, home, 4, pv, 0, NULL_GUID);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  uint64_t mode = MODE_RELEASE;
  if (argc > 1) {
    mode = 3u;
    for (uint64_t m = 0; m < 3u; m++) {
      if (strcmp(argv[1], g_mode_name[m]) == 0) {
        mode = m;
      }
    }
  }
  if (mode > MODE_RDZV || arts_get_total_ranks() != 2u) {
    arts_printf("FAIL: db_destroy_ack_hold needs two ranks and a mode of "
                "release, cut or rdzv\n");
    fail_and_end();
    return;
  }
  uint64_t pv[2] = {mode, 0u};
  (void)edt_on(round_edt, 0u, 2, pv, 0, NULL_GUID);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
