/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_read_in_destroy_window -- a covered read request that reaches a block's
 * home after the block's destroy retired it finds the block, kept in its route
 * slot until its destroy round ends, and is answered GONE, which closes the
 * request and lets the round end.
 *
 * A read request is still out at a legal destroy only when nothing waits on
 * it: the rank's write permission served its readers (the cover) and the
 * request stayed out with nobody parked on it.  The destroy's notice then
 * finds the request out and defers the rank's answer to it, so the home's
 * round cannot end before the request is closed.
 *
 * Run with ARTS_REQUEST_DELAY_MS=60000:drain.  Rank 0 creates a block B homed
 * there, fills it and releases it.  On rank 1 an opener E makes pad EDTs
 * runnable, then readies a reader R {B: RO}: rank 1 holds nothing of B, so R
 * parks on a read request of its own, which the run holds until as many EDT
 * bodies returned on rank 1 as were runnable there at the hold (E and the
 * pads, which keep running, one more than the bodies that return on rank 1
 * before E lets the request go: R, the writer and, in window, the watcher
 * below).  E then
 * readies a writer W {B: RW}, whose write permission serves R while the
 * request is held and leaves the request out with nobody on it.  Once R and W
 * completed, rank 0 destroys B; E waits until rank 1's answer to the
 * destroy's notice is deferred to the request.  An EDT on rank 0 re-creates
 * itself until the home's round has begun and is the one outstanding
 * (ARTS_DEBUG_LANDING_BALANCE) and B's route slot holds what the mode names:
 *
 *   window  the home retired, its slot still holding it under its window tag
 *           (arts_route_window_tag): VAL and INV at the destroy itself, EXCL
 *           at the step that finds its home word with no count (EXCL·PURGE's
 *           teardown at the zero edge, EXCL·RETAIN's zero-count retire).
 *           Two ranks; every VAL, INV and EXCL cell.
 *   mark    EXCL·RETAIN, four ranks, ARTS_CACHE_DESTROY_ACK_HOLD=1 as well: a
 *           reader on rank 2, ordered after R's and W's completions, takes a
 *           read grant, which rank 2 retains; the destroy's notice cancels it
 *           and rank 2's answer, which reports it, is held, so the home's
 *           marked word keeps a count and the home is not retired: its slot
 *           holds it under its own tag.  The request then reaches the home at
 *           the mark and is answered GONE there.
 *
 * It then satisfies an event.  In window, that event's dependent EDT on rank
 * 1, the watcher, tells E to let the request go: on EXCL·RETAIN the notice
 * reaches rank 1 before the step that retires the home.  In mark, E lets the
 * request go once the notice's answer is deferred, which the home sends after
 * its round's begin and its mark (rank 1's four workers leave no room for the
 * watcher's body beside E, the pads, R and W), and the checker below waits
 * for the event, so the home's state is seen before the request can close.
 * E and the pads return and the request leaves.  A checker on rank 1
 * re-creates itself until the request is closed with no answer owed
 * and, with the landing count, no landing left: GONE, the answer a destroyed
 * home sends, or served, if its thread read the tag before the retire's
 * store, closed it and sent the deferred answer (in mark, held
 * by rank 1's hold: rank 1 has held exactly one answer, and the checker then
 * opens rank 1's hold and an EDT on rank 2 opens rank 2's, so the marked word
 * reaches no count and the home retires).  An EDT on rank 0 re-creates itself
 * until the round ended, none outstanding, and B's slot no longer holds the
 * home.  Every wait and poll fails the run at its bound ("window not
 * reached" for the home's check), so no verdict rests on the test's timeout;
 * the end follows every EDT's completion.
 *
 * Arguments: <window|mark> [bound ms] (20000).  Needs the injection hooks and
 * the landing count.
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
#include "arts/gas/route_table.h"
#include "arts/transport/net.h"
#include "arts/utils/shared.h"

#define HOME 0u
#define REQ_RANK 1u
#define RETAINER 2u
#define WORDS 32u
#define MARK 0xD1E00u

enum { MODE_WINDOW, MODE_MARK, MODES };
static const char *const g_names[MODES] = {"window", "mark"};
static int g_mode = MODES;
static long g_bound_ms = 20000L;

/* The pads: as many as the bodies that return on rank 1 while the request is
 * held, R, W and in window the watcher, so that with E one more body is
 * runnable at the hold than returns before E lets the request go. */
static unsigned int pads(void) { return g_mode == MODE_WINDOW ? 3u : 2u; }

/* Rank 1: set by R and W once they ran, and by the watcher once the home's
 * state was seen (release); read by E (acquire). */
static _Atomic(int) g_reader_ran;
static _Atomic(int) g_writer_ran;
static _Atomic(int) g_home_seen;
/* Rank 2: set by its reader (release), read by its tally (acquire). */
static _Atomic(int) g_retainer_ran;
/* Rank 1: E's word to the pads (release; the pads acquire). */
enum { STAGE_HOLD, STAGE_RETURN };
static _Atomic(int) g_stage;
/* Rank 1: E's pin of this rank's descriptor of B, which the checker
 * releases. */
static arts_shared_ptr_t g_pin;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void nap(void) {
  const struct timespec t = {.tv_sec = 0, .tv_nsec = 1000000L};
  (void)nanosleep(&t, NULL);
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

static void failed(const char *what) {
  arts_printf("FAIL: db_read_in_destroy_window %s: %s\n", g_names[g_mode],
              what);
  arts_test_fail();
}

static void fail_and_end(const char *what) {
  failed(what);
  arts_shutdown();
}

/* Rank 1's word that holds B's read axis, through E's pin. */
static uint64_t read_word(void) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(g_pin);
#ifdef ARTS_VALIDITY_VAL
  return atomic_load_explicit(&db->cache.req_state, memory_order_acquire);
#else
  return atomic_load_explicit(&db->cache.cache_state, memory_order_acquire);
#endif
}
static bool request_out(uint64_t w) {
#if defined(ARTS_VALIDITY_VAL)
  return VREQ_RO(w) != 0u;
#elif defined(ARTS_VALIDITY_INV)
  return INV_CACHE_INFLIGHT(w) != 0u;
#else
  return CACHE_RO_ST(w) == CACHE_ST_REQ;
#endif
}
static bool readers_parked(uint64_t w) {
#if defined(ARTS_VALIDITY_VAL)
  return VREQ_GROUP(w) != 0u || VREQ_NEXT(w) != 0u;
#elif defined(ARTS_VALIDITY_INV)
  return INV_CACHE_HEAD_RO(w) != 0u;
#else
  return CACHE_RO_ST(w) == CACHE_ST_REQ && CACHE_RW_ST(w) != CACHE_ST_GRANT &&
#ifdef ARTS_RETENTION_RETAIN
         CACHE_OWNER(w) == 0u &&
#endif
         CACHE_RO_CNT(w) != 0u;
#endif
}
static bool answer_owed_in(uint64_t w) {
#if defined(ARTS_VALIDITY_VAL)
  return VREQ_OWED(w) != 0u;
#elif defined(ARTS_VALIDITY_INV)
  return INV_CACHE_OWED(w) != 0u;
#else
  return CACHE_OWED(w) != 0u;
#endif
}

/* Waits, bounded, for `done` to hold; false when the bound passed. */
static bool wait_for(bool (*done)(void)) {
  long start = now_ms();
  while (!done()) {
    if (now_ms() - start > g_bound_ms) {
      return false;
    }
    nap();
  }
  return true;
}
static bool reader_ran(void) {
  return atomic_load_explicit(&g_reader_ran, memory_order_acquire) != 0;
}
static bool both_ran(void) {
  return reader_ran() &&
         atomic_load_explicit(&g_writer_ran, memory_order_acquire) != 0;
}
static bool answer_owed(void) { return answer_owed_in(read_word()); }
static bool home_seen(void) {
  return atomic_load_explicit(&g_home_seen, memory_order_acquire) != 0;
}
static bool stage_set(void) {
  return atomic_load_explicit(&g_stage, memory_order_acquire) != STAGE_HOLD;
}

static void reads_mark(const arts_edt_dep_t *dep, const char *who) {
  const uint64_t *p = (const uint64_t *)dep->ptr;
  for (unsigned int i = 0; p != NULL && i < WORDS; i++) {
    if (p[i] != MARK + i) {
      p = NULL;
    }
  }
  if (p == NULL) {
    arts_printf("FAIL: db_read_in_destroy_window %s: %s did not read the "
                "creator's bytes\n",
                g_names[g_mode], who);
    arts_test_fail();
  }
}

/* Rank 1.  depv: B (RO) */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  reads_mark(&depv[0], "the covered reader");
  (void)atomic_fetch_add_explicit(&g_reader_ran, 1, memory_order_release);
}

/* Rank 1.  depv: B (RW).  It holds the write turn and writes nothing. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_writer_ran, 1, memory_order_release);
}

/* Rank 2 (mark).  depv: B (RO), R's and W's completions. */
static void retainer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  reads_mark(&depv[0], "the reader on rank 2");
  (void)atomic_fetch_add_explicit(&g_retainer_ran, 1, memory_order_release);
}

/* Rank 1, once the home's state was seen.  depv: that event. */
static void watcher(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_home_seen, 1, memory_order_release);
}

/* Rank 1.  Runnable before the read request is held, it keeps the request
 * held until E's word. */
static void pad(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  long start = now_ms();
  while (!stage_set()) {
    if (now_ms() - start > 4 * g_bound_ms) {
      failed("a pad was never told to go on");
      return;
    }
    nap();
  }
}

/* Rank 2 (mark): opens rank 2's hold of destroy answers. */
static void open_acks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_destroy_acks_held();
  arts_net_destroy_ack_hold_open();
  if (held != 1u) {
    arts_printf("FAIL: db_read_in_destroy_window mark: rank %u held %lu "
                "destroy answers, expected 1\n",
                arts_get_current_rank(), (unsigned long)held);
    arts_test_fail();
  }
}

/* Rank 1, after E let the request go, re-creating itself until the request
 * is closed.  paramv: the clock at the first poll. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[0] != 0u ? paramv[0] : (uint64_t)now_ms();
  uint64_t w = read_word();
  bool closed = !request_out(w) && !answer_owed_in(w);
#ifdef ARTS_DEBUG_LANDING_BALANCE
  closed = closed && arts_db_landings_outstanding() == 0;
#endif
  if (closed && g_mode == MODE_MARK) {
    closed = arts_net_destroy_acks_held() == 1u;
  }
  if (!closed) {
    if (now_ms() - (long)since > g_bound_ms) {
      fail_and_end("the covered request was not closed by GONE with the "
                   "destroy's answer sent, or a landing it drew was left");
      return;
    }
    (void)edt_on(checker, REQ_RANK, 1, &since, 0, NULL_GUID);
    return;
  }
  if (atomic_load_explicit(&g_reader_ran, memory_order_acquire) != 1) {
    failed("the covered reader did not run exactly once");
  }
  arts_shared_release(&g_pin);
  if (g_mode == MODE_MARK) {
    arts_net_destroy_ack_hold_open();
    (void)edt_on(open_acks, RETAINER, 0, NULL, 0, NULL_GUID);
  }
}

/* Rank 1.  paramv: B, the event R's and W's completions satisfy, the event
 * the home's check satisfies. */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t rw_done = (arts_guid_t)paramv[1];
  arts_guid_t seen = (arts_guid_t)paramv[2];
  for (unsigned int k = 0; k < pads(); k++) {
    (void)edt_on(pad, REQ_RANK, 0, NULL, 0, NULL_GUID);
  }
  /* R's acquire runs inside this call: its read request opens and is held
   * behind this body and the pads. */
  arts_guid_t r = edt_on(reader, REQ_RANK, 0, NULL, 1, rw_done);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
  g_pin = arts_route_table_lookup_db(b);
  if (arts_shared_get(g_pin) == NULL) {
    atomic_store_explicit(&g_stage, STAGE_RETURN, memory_order_release);
    fail_and_end("rank 1 has no descriptor of the block after its reader's "
                 "acquire");
    return;
  }
  uint64_t w = read_word();
  if (!request_out(w) || !readers_parked(w)) {
    atomic_store_explicit(&g_stage, STAGE_RETURN, memory_order_release);
    fail_and_end("the reader did not park on a read request of its own");
    return;
  }
  if (g_mode == MODE_WINDOW) {
    arts_guid_t wa = edt_on(watcher, REQ_RANK, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(seen, wa, 0, DB_MODE_SCALAR);
  }
  arts_guid_t wr = edt_on(writer, REQ_RANK, 0, NULL, 1, rw_done);
  arts_add_dependence(b, wr, 0, DB_MODE_RW);
  const char *why = NULL;
  if (!wait_for(both_ran)) {
    why = "the reader was not served while its read request was held";
  } else if (w = read_word(), !request_out(w) || readers_parked(w)) {
    why = "the served reader's request is not out with nobody on it";
  } else if (!wait_for(answer_owed)) {
    why = "the destroy's answer was not deferred to the covered request";
  } else if (g_mode == MODE_WINDOW && !wait_for(home_seen)) {
    why = "the home's check was not seen on rank 1";
  } else if (w = read_word(), !request_out(w) || readers_parked(w)) {
    why = "the deferred answer's request is not out with nobody on it";
  }
  if (why != NULL) {
    atomic_store_explicit(&g_stage, STAGE_RETURN, memory_order_release);
    fail_and_end(why);
    return;
  }
  uint64_t zero = 0u;
  arts_guid_t c = edt_on(checker, REQ_RANK, 1, &zero, 1, NULL_GUID);
  arts_add_dependence(seen, c, 0, DB_MODE_SCALAR);
  atomic_store_explicit(&g_stage, STAGE_RETURN, memory_order_release);
}

/* Rank 0, after the GONE: re-creates itself until the round ended and B's
 * slot no longer holds the home.  paramv: B, the rounds started before the
 * destroy, the clock at the first poll. */
static void round_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started() - paramv[1];
  int64_t open = arts_db_destroy_rounds_outstanding();
  bool left = true;
  arts_route_item_t *slot = arts_route_table_debug_slot(b);
  if (slot != NULL) {
    arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
    left = h == NULL;
    arts_shared_release(&h);
  }
  if (started == 1u && open == 0 && left) {
    return;
  }
  if (started > 1u || now_ms() - (long)since > g_bound_ms) {
    arts_printf("FAIL: db_read_in_destroy_window %s: the home's round did not "
                "end once after the GONE (%lu begun, %lld outstanding, the "
                "slot %s)\n",
                g_names[g_mode], (unsigned long)started, (long long)open,
                left ? "left" : "still holding the home");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  uint64_t pv[3] = {paramv[0], paramv[1], since};
  (void)edt_on(round_check, HOME, 3, pv, 0, NULL_GUID);
}

/* Rank 0, after the destroy: re-creates itself until the home is in the
 * state the mode names.  paramv: B, the rounds started before the destroy,
 * the event the watcher waits for, the clock at the first poll. */
static void home_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  uint64_t since = paramv[3] != 0u ? paramv[3] : (uint64_t)now_ms();
  uint64_t started = arts_db_destroy_rounds_started() - paramv[1];
  int64_t open = arts_db_destroy_rounds_outstanding();
  uint64_t want =
      g_mode == MODE_WINDOW ? arts_route_window_tag(b) : (uint64_t)b;
  uint64_t tag = 0u;
  bool held = false;
  arts_route_item_t *slot = arts_route_table_debug_slot(b);
  if (slot != NULL) {
    arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
    held = h != NULL;
    tag = held ? arts_shared_tag(h) : 0u;
    arts_shared_release(&h);
  }
  bool reached = started == 1u && open == 1 && held && tag == want;
  if (!reached) {
    if (started > 1u || open > 1 || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_read_in_destroy_window %s: window not reached: "
                  "%lu round(s) begun, %lld outstanding, the slot %s with tag "
                  "%lu (expected %lu)\n",
                  g_names[g_mode], (unsigned long)started, (long long)open,
                  held ? "holding a block" : "empty", (unsigned long)tag,
                  (unsigned long)want);
      fail_and_end("the home was not seen in the state the request must "
                   "meet");
      return;
    }
    uint64_t pv[4] = {paramv[0], paramv[1], paramv[2], since};
    (void)edt_on(home_check, HOME, 4, pv, 0, NULL_GUID);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[2], NULL_GUID);
  uint64_t pv[3] = {paramv[0], paramv[1], 0u};
  (void)edt_on(round_check, HOME, 3, pv, 0, NULL_GUID);
}

/* Rank 0, after R and W (and, in mark, rank 2's reader) completed.  paramv:
 * B, the event the home's check satisfies. */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t base = arts_db_destroy_rounds_started();
  arts_db_destroy((arts_guid_t)paramv[0]);
  uint64_t pv[4] = {paramv[0], base, paramv[1], 0u};
  (void)edt_on(home_check, HOME, 4, pv, 0, NULL_GUID);
}

/* Every rank, once every EDT of the group completed. */
static void tally(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() == RETAINER && g_mode == MODE_MARK &&
      atomic_load_explicit(&g_retainer_ran, memory_order_acquire) != 1) {
    failed("the reader on rank 2 did not run exactly once");
  }
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_read_in_destroy_window %s: the covered read request "
                "met the destroyed home %s and was answered GONE, and the "
                "round ended\n",
                g_names[g_mode],
                g_mode == MODE_WINDOW ? "in its window" : "at its mark");
  }
  arts_shutdown();
}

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
  unsigned int ranks = g_mode == MODE_MARK ? 4u : 2u;
  bool cell_ok = true;
#if !(defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN))
  cell_ok = g_mode != MODE_MARK;
#endif
  if (g_mode == MODES || arts_get_total_ranks() != ranks || !cell_ok) {
    arts_printf("FAIL: db_read_in_destroy_window: mode %s on %u rank(s); "
                "window on two ranks, or mark on four under EXCL·RETAIN\n",
                g_mode == MODES ? "unknown" : g_names[g_mode],
                arts_get_total_ranks());
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = HOME;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &h);
  if (p == NULL) {
    fail_and_end("the create gave no storage");
    return;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    ((uint64_t *)p)[i] = MARK + i;
  }
  arts_db_release(b);
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_guid_t rw_done = latch_here(2);
  arts_guid_t seen = latch_here(1);
  arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
  eh.group = group;
  uint64_t dpv[2] = {(uint64_t)b, (uint64_t)seen};
  eh.rank = HOME;
  arts_guid_t d = arts_edt_create(destroyer, 2, dpv, 1, NULL, &eh);
  if (g_mode == MODE_MARK) {
    arts_guid_t r2_done = latch_here(1);
    eh.rank = RETAINER;
    eh.completion_event = r2_done;
    arts_guid_t r2 = arts_edt_create(retainer, 0, NULL, 2, NULL, &eh);
    eh.completion_event = NULL_GUID;
    arts_add_dependence(b, r2, 0, DB_MODE_RO);
    arts_add_dependence(rw_done, r2, 1, DB_MODE_SCALAR);
    arts_add_dependence(r2_done, d, 0, DB_MODE_SCALAR);
  } else {
    arts_add_dependence(rw_done, d, 0, DB_MODE_SCALAR);
  }
  uint64_t opv[3] = {(uint64_t)b, (uint64_t)rw_done, (uint64_t)seen};
  eh.rank = REQ_RANK;
  (void)arts_edt_create(opener, 3, opv, 0, NULL, &eh);
  arts_guid_t a = edt_on(after_group, HOME, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(group, a, 0, DB_MODE_SCALAR);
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
