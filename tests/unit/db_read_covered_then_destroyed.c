/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_read_covered_then_destroyed -- a rank's read request, covered by the
 * write permission its rank received, is still out when the program, legally,
 * destroys the block.
 *
 * Rank 0 creates a block B homed there, fills it and releases it.  On rank 1
 * an opener E makes two pad EDTs runnable, then readies a reader R {B: RO}:
 * rank 1 holds no copy and no right, so R parks on a read request of its own,
 * which the run holds (ARTS_REQUEST_DELAY_MS=<n>:drain) until as many EDT
 * bodies have returned on rank 1 as were runnable there at the hold: E and
 * the pads, which keep running.  E then readies a writer W {B: RW}, whose
 * write request is never held: the permission it brings to rank 1 serves R at
 * its install, the cover, and leaves the read request out with nobody on it.
 * R runs while E and the pads still keep its request held, which no answer of
 * that request can have served; E then finds the request out and covered,
 * reading rank 1's request word through a pin of its descriptor.  Once R and
 * W have completed, rank 0 destroys B: its notice reaches rank 1 while the
 * request is still held, and E finds the destroy's answer deferred to the
 * request.
 *
 * Default mode: E and the pads return, the request leaves, finds no block at
 * the home (retired before its notice left) and is answered GONE, which closes
 * the covered request and sends the deferred answer.  A checker on rank 1
 * requires the request closed with no answer owed and, where the build counts
 * them, no landing left; the destroyer on rank 0 requires, where the build
 * counts them, the one round it started ended.  The end follows every EDT's
 * completion.
 *
 * end: E and the pads end the run instead, all three calling the end, which
 * returns to none of them, so the request is still held at the end: the end
 * overtakes the covered request's answer with the destroy's answer deferred,
 * and rank 1's teardown reports that answer as still deferred (information,
 * never a verdict).
 *
 * live: no destroy.  E and the pads end the run once R and W ran, so the
 * covered request is out at the end on a live descriptor, which rank 1's
 * teardown walk must accept.
 *
 * Arguments: [gone|end|live] [bound ms] (gone, 20000).  Needs two ranks.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/gas/route_table.h"
#include "../test_failure_status.h"

#define HOME_RANK 0u
#define REQ_RANK 1u
#define WORDS 32u
#define MARK 0xC0DE00u
#define PADS 2u

enum { MODE_GONE, MODE_END, MODE_LIVE };
static const char *const g_mode_names[] = {"gone", "end", "live"};
static int g_mode = MODE_GONE;
static long g_bound_ms = 20000L;

/* Rank 1: set by R and by W once they ran (release), read by E (acquire). */
static _Atomic(int) g_reader_ran;
static _Atomic(int) g_writer_ran;
/* Rank 1: E's word to the pads (release; the pads acquire). */
enum { STAGE_HOLD, STAGE_RETURN, STAGE_END };
static _Atomic(int) g_stage;
/* Rank 1: E's pin of this rank's descriptor of B, which the checker
 * releases. */
static arts_shared_ptr_t g_pin;
#ifdef ARTS_DEBUG_LANDING_BALANCE
/* Rank 0: the destroy rounds it started before B existed. */
static uint64_t g_rounds_before;
#endif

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
  return arts_edt_create(fn, paramc, paramv, depc, &h);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void nap(void) {
  const struct timespec t = {.tv_sec = 0, .tv_nsec = 1000000L};
  (void)nanosleep(&t, NULL);
}

static void failed(const char *what) {
  arts_printf("FAIL: db_read_covered_then_destroyed %s: %s\n",
              g_mode_names[g_mode], what);
  arts_test_fail();
}

/* Rank 1's word that holds B's read axis, through E's pin. */
static uint64_t read_word(void) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(g_pin);
  return atomic_load_explicit(&db->cache.req_state, memory_order_acquire);
}

/* Waits, bounded, for `done` to hold; false when the bound passed. */
static bool wait_within(bool (*done)(void), long bound_ms) {
  long start = now_ms();
  while (!done()) {
    if (now_ms() - start > bound_ms) {
      return false;
    }
    nap();
  }
  return true;
}
static bool wait_for(bool (*done)(void)) {
  return wait_within(done, g_bound_ms);
}

static bool reader_ran(void) {
  return atomic_load_explicit(&g_reader_ran, memory_order_acquire) != 0;
}
static bool both_ran(void) {
  return reader_ran() &&
         atomic_load_explicit(&g_writer_ran, memory_order_acquire) != 0;
}
static bool answer_owed(void) { return VREQ_OWED(read_word()) != 0u; }
static bool stage_set(void) {
  return atomic_load_explicit(&g_stage, memory_order_acquire) != STAGE_HOLD;
}
/* The read request closed, by GONE, with no answer owed; where the build
 * counts them, every landing this rank drew ended. */
static bool request_closed(void) {
  uint64_t w = read_word();
  if (VREQ_RO(w) || VREQ_OWED(w)) {
    return false;
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  return arts_db_landings_outstanding() == 0;
#else
  return true;
#endif
}
#ifdef ARTS_DEBUG_LANDING_BALANCE
static bool round_ended(void) {
  return arts_db_destroy_rounds_started() == g_rounds_before + 1u &&
         arts_db_destroy_rounds_outstanding() == 0;
}
#endif

/* Rank 1.  depv: B (RO) */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *p = (const uint64_t *)depv[0].ptr;
  if (p == NULL) {
    failed("the reader got no storage");
  } else {
    for (unsigned int i = 0; i < WORDS; i++) {
      if (p[i] != MARK + i) {
        failed("the reader did not read the creator's bytes");
        break;
      }
    }
  }
  atomic_store_explicit(&g_reader_ran, 1, memory_order_release);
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

/* Rank 1.  Runnable before the read request is held, it keeps the request
 * held until E's word, then returns or ends the run. */
static void pad(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* Longer than every wait of E's, so that E's own checks decide. */
  if (!wait_within(stage_set, 3 * g_bound_ms)) {
    failed("a pad was never told to go on");
    return;
  }
  if (atomic_load_explicit(&g_stage, memory_order_acquire) == STAGE_END) {
    arts_shutdown();
  }
}

/* Rank 1, after E: the covered request closed and its landing ended. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (!wait_for(request_closed)) {
    failed("the covered request was not closed by its answer with the "
           "destroy's answer sent, or a landing it drew was left");
  }
  arts_shared_release(&g_pin);
}

/* A check of E failed: E and the pads end the run. */
static void stop(const char *what) {
  failed(what);
  atomic_store_explicit(&g_stage, STAGE_END, memory_order_release);
  arts_shutdown();
}

/* Rank 1.  paramv: B, the latch of R's and W's completions, the end's latch
 * (default mode) */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t rw_done = (arts_guid_t)paramv[1];
  arts_guid_t fin = (arts_guid_t)paramv[2];
  for (unsigned int k = 0; k < PADS; k++) {
    (void)edt_on(pad, REQ_RANK, 0, NULL, 0, fin);
  }
  /* R's acquire runs inside this call: its read request opens and is held
   * behind this body and the pads. */
  arts_guid_t r = edt_on(reader, REQ_RANK, 0, NULL, 1, rw_done);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
  g_pin = arts_route_table_lookup_db(b);
  if (arts_shared_get(g_pin) == NULL) {
    stop("rank 1 has no descriptor of the block after its reader's acquire");
    return;
  }
  uint64_t w = read_word();
  if (!VREQ_RO(w) || VREQ_GROUP(w) == 0u) {
    stop("the reader did not park on a read request of its own");
    return;
  }
  /* W's write request leaves; the permission it brings covers R. */
  arts_guid_t wr = edt_on(writer, REQ_RANK, 0, NULL, 1, rw_done);
  arts_add_dependence(b, wr, 0, DB_MODE_RW);
  if (!wait_for(g_mode == MODE_LIVE ? both_ran : reader_ran)) {
    stop("the reader was not served while its read request was held");
    return;
  }
  /* The destroy may have reached this rank by now: the answer may be owed. */
  w = read_word();
  if (!VREQ_RO(w) || VREQ_GROUP(w) != 0u || VREQ_NEXT(w) != 0u ||
      (g_mode == MODE_LIVE && VREQ_OWED(w))) {
    stop("the served reader's request is not out with nobody on it");
    return;
  }
  if (g_mode != MODE_LIVE) {
    if (!wait_for(answer_owed)) {
      stop("the destroy's answer was not deferred to the covered request");
      return;
    }
    w = read_word();
    if (!VREQ_RO(w) || VREQ_GROUP(w) != 0u || VREQ_NEXT(w) != 0u) {
      stop("the deferred answer's request is not out with nobody on it");
      return;
    }
  }
  if (g_mode == MODE_GONE) {
    (void)edt_on(checker, REQ_RANK, 0, NULL, 0, fin);
    atomic_store_explicit(&g_stage, STAGE_RETURN, memory_order_release);
    return;
  }
  arts_printf("PASS: db_read_covered_then_destroyed %s: the reader was served "
              "by the cover with its request held\n",
              g_mode_names[g_mode]);
  atomic_store_explicit(&g_stage, STAGE_END, memory_order_release);
  arts_shutdown();
}

/* Rank 0, after R and W completed.  paramv: B */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (g_mode == MODE_GONE && !wait_for(round_ended)) {
    failed("the home's destroy round did not end once");
  }
#endif
}

/* Rank 0, once every other EDT completed. */
static void final_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_read_covered_then_destroyed gone: the reader was "
                "served by the cover with its request held, and GONE closed "
                "the request with the destroy's answer deferred to it\n");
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
    failed("needs two ranks");
    arts_shutdown();
    return;
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_rounds_before = arts_db_destroy_rounds_started();
#endif
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = HOME_RANK;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &h);
  if (p == NULL) {
    failed("the create gave no storage");
    arts_shutdown();
    return;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    ((uint64_t *)p)[i] = MARK + i;
  }
  arts_db_release(b);
  arts_guid_t rw_done = latch_on(HOME_RANK, 2);
  /* The end's latch: E, the pads, the checker and the destroyer. */
  arts_guid_t fin =
      g_mode == MODE_GONE ? latch_on(HOME_RANK, (int32_t)PADS + 3) : NULL_GUID;
  if (g_mode != MODE_LIVE) {
    uint64_t dpv[1] = {(uint64_t)b};
    arts_guid_t d = edt_on(destroyer, HOME_RANK, 1, dpv, 1, fin);
    arts_add_dependence(rw_done, d, 0, DB_MODE_NULL);
  }
  if (g_mode == MODE_GONE) {
    arts_guid_t f = edt_on(final_edt, HOME_RANK, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(fin, f, 0, DB_MODE_NULL);
  }
  uint64_t opv[3] = {(uint64_t)b, (uint64_t)rw_done, (uint64_t)fin};
  (void)edt_on(opener, REQ_RANK, 3, opv, 0, fin);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    int m = 0;
    while (m < 3 && strcmp(argv[1], g_mode_names[m]) != 0) {
      m++;
    }
    if (m == 3) {
      arts_printf("FAIL: db_read_covered_then_destroyed: unknown mode %s\n",
                  argv[1]);
      return 1;
    }
    g_mode = m;
  }
  if (argc > 2) {
    g_bound_ms = strtol(argv[2], NULL, 10);
  }
  return arts_rt(argc, argv);
}
