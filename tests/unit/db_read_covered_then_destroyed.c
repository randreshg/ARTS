/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_read_covered_then_destroyed -- a rank's read request, covered by the
 * write permission its rank received, is still out when the program, legally,
 * destroys the block.  The program runs on VAL, INV and EXCL, whose write
 * permission serves the readers parked on its rank's read request (on EXCL as
 * holders of the write turn, under RETAIN of the ownership the migration
 * brings) and leaves the request out.
 *
 * Rank 0 creates a block B homed there, fills it and releases it.  On rank 1
 * an opener E makes pad EDTs runnable (two; more in three of the modes
 * below), then readies a reader R {B: RO}:
 * rank 1 holds no copy and no right, so R parks on a read request of its own,
 * which the run holds (ARTS_REQUEST_DELAY_MS=<n>:drain) until as many EDT
 * bodies have returned on rank 1 as were runnable there at the hold: E and
 * the pads, which keep running.  E then readies a writer W {B: RW}, whose
 * write request is never held: the permission it brings to rank 1 serves R at
 * its install, the cover, and leaves the read request out with nobody on it
 * (on EXCL·PURGE R is a holder of rank 1's write turn, which ends with the
 * last of R and W; on EXCL·RETAIN a holder under the owner bit).  R runs
 * while E and the pads still keep its request held, which no answer of that
 * request can have served; E then finds the request
 * out and covered, reading the word that holds rank 1's read axis through a
 * pin of its descriptor.  Once R and W have completed, rank 0 destroys B: its
 * notice reaches rank 1 while the request is still held, and E finds the
 * destroy's answer deferred to the request.
 *
 * Default mode: E and the pads return, the request leaves, finds no block at
 * the home (retired by the destroy, which counted nothing there) and is
 * answered GONE, which closes the covered request and sends the deferred
 * answer.  A checker on rank 1
 * requires the request closed with no answer owed and, where the build counts
 * them, no landing left; the destroyer on rank 0 requires, where the build
 * counts them, the one round it started ended.  The end follows every EDT's
 * completion.
 *
 * answer: no destroy.  Once R and W ran, and W's completion readied a watcher
 * on rank 1 (under the HOME read source W's release lands its publication in
 * place in the home's buffer, which the answer reads, and the completion
 * follows that release's acknowledgement, except on EXCL·PURGE, where the
 * hand-back lands the turn's bytes there and nothing acknowledges it, the
 * home granting the read only once the commit arrived and the payload
 * landed; under OWNER the release lands nothing there; the wait is the
 * same), E and the pads return, the request leaves and the home answers it: the
 * answer finds the request covered, serves nobody and closes it (EXCL·PURGE: a
 * read grant, in the read phase after rank 1's turn, that goes back at once;
 * EXCL·RETAIN: the forward of the request to rank 1, its owner, which answers
 * it in place),
 * and a checker on rank 1 requires the request closed (INV: the copy valid), R
 * run once and, where the build counts them, no landing left.  The end follows
 * every EDT's completion.
 *
 * rejoin: no destroy.  Once R and W ran the write right leaves rank 1: under
 * PURGE W's release, rank 1's last hold, hands it back (EXCL·PURGE: the last
 * of R's and W's releases); under RETAIN a writer X0 {B: RW} on rank 0, which
 * writes nothing, takes it.  E then readies a reader R2 {B: RO} on rank 1,
 * which finds neither the right nor a copy and joins the covered request
 * (VAL: its next window; INV: the covered fetch; EXCL: the request),
 * opening no request: nothing serves it while the request is held.  Once the
 * watcher saw W's completion, E and the pads return, the request leaves, and
 * its answer serves R2 (VAL: the answer opens the next window, whose answer
 * serves it; INV: the fetch's reply, which under RETAIN X0's round may have
 * kill-marked, serves it once; EXCL: the read grant).
 * A checker on rank 1, which follows R2's completion, requires the request
 * closed, R and R2 each run once and, where the build counts them, no landing
 * left.  The end follows every EDT's completion.
 *
 * recover: as rejoin, then E readies a writer W2 {B: RW} on rank 1, whose
 * write right comes back to rank 1 while the request is still held: its
 * install covers R2, which runs while the request is still held, and leaves
 * the request out with nobody on it again; once the watcher saw W's and
 * W2's completions (W2's release publishes too), its answer serves nobody.
 * Registered where the right comes back with no round that kill-marks the
 * covered request: every VAL cell, INV under PURGE, and EXCL.  (Under
 * INV·RETAIN X0's release round kill-marks rank 1's covered fetch and X0's
 * ship waits for that fetch's reply, so W2's write right arrives only after
 * it.)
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
 * remote: gone on a block whose home installed it at the arrival of another
 * rank's create.  Rank 1 creates B homed on rank 0, taking no hold, so rank 1
 * holds nothing of it; a writer X {B: RW} on rank 0 fills it, and B's name
 * reaches the rest of the mode through X's completion.  Then as gone, with
 * the creating EDT and the EDT X's completion readies counted by the end's
 * latch too.
 *
 * park: a read request that reaches B's home before B's create waits there,
 * parked on B's name, and the create's arrival runs it on the block it
 * installs.  Run with ARTS_DB_CREATE_HOLD=1 instead of the request hold:
 * rank 1 creates B homed on rank 0, taking no hold, in the run's only create
 * homed on another rank, and its MSG_DB_CREATE is held at rank 1.  R on rank
 * 1, which holds nothing of B, opens a read request that parks at the home.
 * An EDT on rank 0 re-creates itself until that request is the one node
 * parked on B's name (arts_ooo_debug_parked), failing the run at once on any
 * other node, or with "window not reached" at the bound, and then satisfies
 * an event whose dependent EDT, on rank 1, opens the hold and satisfies the
 * event W and the destroyer wait for, so nothing else of B parks first.  R is
 * served once, by its request's answer or by W's permission, whichever
 * reaches rank 1 first (its bytes are unspecified: B takes no hold and no
 * writer precedes R); once R and W completed, rank 0 destroys B, and a
 * checker on rank 1 requires the request closed and, with the landing count,
 * no landing left, and the destroyer, with the landing count, its one round
 * ended.  The end follows every EDT's completion.
 *
 * Arguments: [gone|answer|rejoin|recover|end|live|remote|park] [bound ms]
 * (gone, 20000).  Needs two ranks.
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
#include "arts/ooo.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "../test_failure_status.h"

#define HOME_RANK 0u
#define REQ_RANK 1u
#define WORDS 32u
#define MARK 0xC0DE00u
enum {
  MODE_GONE,
  MODE_ANSWER,
  MODE_REJOIN,
  MODE_RECOVER,
  MODE_END,
  MODE_LIVE,
  MODE_REMOTE,
  MODE_PARK,
  MODES
};
static const char *const g_mode_names[MODES] = {
    "gone", "answer", "rejoin", "recover", "end", "live", "remote", "park"};
static int g_mode = MODE_GONE;
static long g_bound_ms = 20000L;

/* Rank 1: counted by R and R2 and set by W once they ran, and set by the
 * watcher once W's completion (and W2's) satisfied its dependence (release),
 * read by E and the checker (acquire). */
static _Atomic(int) g_reader_ran;
static _Atomic(int) g_reader2_ran;
static _Atomic(int) g_writer_ran;
static _Atomic(int) g_writes_done;
/* The modes whose held request the home answers after W's release (and W2's):
 * under the HOME read source its publication lands in place in the home's
 * buffer, which the answer reads, so the request may leave only once those
 * writers completed; under OWNER a release lands nothing at the home, and the
 * wait is the same. */
static bool watches(void) {
  return g_mode == MODE_ANSWER || g_mode == MODE_REJOIN ||
         g_mode == MODE_RECOVER;
}
/* The pad EDTs that keep rank 1's read request held: each body that returns
 * on rank 1 while it is held counts toward its release, so a mode keeps as
 * many pads as the bodies that return before E lets the request go (R, W;
 * the watcher; R2 and W2 in recover): with E itself, one body more than
 * those returns.  Every rank derives it from the mode, which every rank reads
 * from its arguments. */
static unsigned int pads(void) {
  return g_mode == MODE_RECOVER ? 5u : watches() ? 3u : 2u;
}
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
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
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

/* Rank 1's word that holds B's read axis, through E's pin, and what it says
 * of the read request: out, readers parked on it, the destroy's answer owed
 * to it.  On EXCL the cache word counts readers as parked on the read request
 * only while nothing here serves a read (no write grant held and, under
 * RETAIN, not the owner), as holders under one. */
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
static bool answer_owed(void) { return answer_owed_in(read_word()); }
static bool writes_done(void) {
  return atomic_load_explicit(&g_writes_done, memory_order_acquire) != 0;
}
static bool reader2_ran(void) {
  return atomic_load_explicit(&g_reader2_ran, memory_order_acquire) != 0;
}
/* Rank 1 holds no write right (EXCL·PURGE: its turn ended with its last
 * holder; EXCL·RETAIN: the bytes left with the ownership). */
static bool right_left(void) {
#ifdef ARTS_VALIDITY_EXCL
  uint64_t w = read_word();
  return CACHE_RW_ST(w) == CACHE_ST_IDLE && CACHE_RW_CNT(w) == 0u;
#else
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(g_pin);
  return atomic_load_explicit(&db->cache.writer_count, memory_order_acquire) ==
         0u;
#endif
}
/* A reader parked on the request out, as a reader that joined it after the
 * cover: VAL, for its next window; INV, on the fetch; EXCL, on the
 * request. */
static bool joiner_parked(uint64_t w) {
#if defined(ARTS_VALIDITY_VAL)
  return VREQ_RO(w) != 0u && VREQ_NEXT(w) != 0u;
#elif defined(ARTS_VALIDITY_INV)
  return INV_CACHE_INFLIGHT(w) != 0u && INV_CACHE_HEAD_RO(w) != 0u;
#else
  return readers_parked(w);
#endif
}
static bool stage_set(void) {
  return atomic_load_explicit(&g_stage, memory_order_acquire) != STAGE_HOLD;
}
/* The read request closed, by its answer or GONE, with no answer owed (INV,
 * by an answer: the copy it made valid); where the build counts them, every
 * landing this rank drew ended. */
static bool request_closed(void) {
  uint64_t w = read_word();
  if (request_out(w) || answer_owed_in(w)) {
    return false;
  }
#ifdef ARTS_VALIDITY_INV
  if (g_mode == MODE_ANSWER && INV_CACHE_RO(w) != INV_RO_VALID) {
    return false;
  }
#endif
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

/* The modes that destroy B once R and W completed. */
static bool destroys_block(void) {
  return g_mode == MODE_GONE || g_mode == MODE_END || g_mode == MODE_REMOTE ||
         g_mode == MODE_PARK;
}

/* The creator's bytes, which no EDT of the program overwrites (park: no
 * writer precedes R, whose bytes are unspecified). */
static void reads_creator_bytes(const arts_edt_dep_t *dep, const char *who) {
  const uint64_t *p = (const uint64_t *)dep->ptr;
  if (p == NULL) {
    arts_printf("FAIL: db_read_covered_then_destroyed %s: %s got no storage\n",
                g_mode_names[g_mode], who);
    arts_test_fail();
    return;
  }
  if (g_mode == MODE_PARK) {
    return;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    if (p[i] != MARK + i) {
      arts_printf("FAIL: db_read_covered_then_destroyed %s: %s did not read "
                  "the creator's bytes\n",
                  g_mode_names[g_mode], who);
      arts_test_fail();
      return;
    }
  }
}

/* Rank 1.  depv: B (RO) */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  reads_creator_bytes(&depv[0], "the reader");
  (void)atomic_fetch_add_explicit(&g_reader_ran, 1, memory_order_release);
}

/* Rank 1, R2.  depv: B (RO) */
static void reader2(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  reads_creator_bytes(&depv[0], "the reader that joined the covered request");
  (void)atomic_fetch_add_explicit(&g_reader2_ran, 1, memory_order_release);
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

/* Rank 1, once W (and W2) completed.  depv: their completions' latch */
static void watcher(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_writes_done, 1, memory_order_release);
}

/* X0 on rank 0 and W2 on rank 1.  depv: B (RW).  Each holds the write turn
 * and writes nothing. */
static void quiet_writer(uint32_t paramc, const uint64_t *paramv,
                         uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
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

/* Rank 1, after E: the covered request closed and its landing ended; the
 * reader the cover served was served once. */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (!wait_for(request_closed)) {
    failed(g_mode == MODE_ANSWER
               ? "the covered request was not closed by its answer, or a "
                 "landing it drew was left"
               : "the covered request was not closed by its answer with the "
                 "destroy's answer sent, or a landing it drew was left");
  }
  if (atomic_load_explicit(&g_reader_ran, memory_order_acquire) != 1) {
    failed("the reader the cover served ran more than once");
  }
  if ((g_mode == MODE_REJOIN || g_mode == MODE_RECOVER) &&
      atomic_load_explicit(&g_reader2_ran, memory_order_acquire) != 1) {
    failed("the reader that joined the covered request did not run exactly "
           "once");
  }
  arts_shared_release(&g_pin);
}

/* A check of E failed: E and the pads end the run. */
static void stop(const char *what) {
  failed(what);
  atomic_store_explicit(&g_stage, STAGE_END, memory_order_release);
  arts_shutdown();
}

/* Rank 1.  paramv: B, the event R's completion satisfies (and W's, where no
 * watcher follows W), the end's latch (all but end and live) */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_guid_t rw_done = (arts_guid_t)paramv[1];
  arts_guid_t fin = (arts_guid_t)paramv[2];
  arts_guid_t r2_done = NULL_GUID;
  for (unsigned int k = 0; k < pads(); k++) {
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
  if (!request_out(w) || !readers_parked(w)) {
    stop("the reader did not park on a read request of its own");
    return;
  }
  /* W's write request leaves; the permission it brings covers R.  Where the
   * home answers the held request after W's release, W's completion (and
   * W2's) readies the watcher instead of joining the end's latch. */
  arts_guid_t w_done = NULL_GUID;
  if (watches()) {
    w_done = latch_on(REQ_RANK, g_mode == MODE_RECOVER ? 2 : 1);
  }
  arts_guid_t wr = edt_on(writer, REQ_RANK, 0, NULL, 1,
                          w_done != NULL_GUID ? w_done : rw_done);
  arts_add_dependence(b, wr, 0, DB_MODE_RW);
  if (w_done != NULL_GUID) {
    arts_guid_t wa = edt_on(watcher, REQ_RANK, 0, NULL, 1, fin);
    arts_add_dependence(w_done, wa, 0, DB_MODE_SCALAR);
  }
  bool destroys = destroys_block();
  if (!wait_for(destroys ? reader_ran : both_ran)) {
    stop("the reader was not served while its read request was held");
    return;
  }
  /* The destroy may have reached this rank by now: the answer may be owed. */
  w = read_word();
  if (!request_out(w) || readers_parked(w) ||
      (!destroys && answer_owed_in(w))) {
    stop("the served reader's request is not out with nobody on it");
    return;
  }
  if (destroys) {
    if (!wait_for(answer_owed)) {
      stop("the destroy's answer was not deferred to the covered request");
      return;
    }
    w = read_word();
    if (!request_out(w) || readers_parked(w)) {
      stop("the deferred answer's request is not out with nobody on it");
      return;
    }
  }
  if (g_mode == MODE_REJOIN || g_mode == MODE_RECOVER) {
#ifdef ARTS_RETENTION_RETAIN
    arts_guid_t x0 = edt_on(quiet_writer, HOME_RANK, 0, NULL, 1, fin);
    arts_add_dependence(b, x0, 0, DB_MODE_RW);
#endif
    if (!wait_for(right_left)) {
      stop("the write right did not leave rank 1");
      return;
    }
    /* The checker follows R2's completion: a body runnable on rank 1 and not
     * returned would keep a read request rank 1 sends meanwhile (VAL's next
     * window) held. */
    r2_done = latch_on(REQ_RANK, 1);
    arts_guid_t r2 = edt_on(reader2, REQ_RANK, 0, NULL, 1, r2_done);
    arts_add_dependence(b, r2, 0, DB_MODE_RO);
    w = read_word();
    if (reader2_ran() || !joiner_parked(w)) {
      stop("the reader that came after the right left did not join the "
           "covered request");
      return;
    }
    if (g_mode == MODE_RECOVER) {
      arts_guid_t w2 = edt_on(quiet_writer, REQ_RANK, 0, NULL, 1, w_done);
      arts_add_dependence(b, w2, 0, DB_MODE_RW);
      if (!wait_for(reader2_ran)) {
        stop("the reader that joined the covered request was not served by "
             "the second write permission while the request was held");
        return;
      }
      w = read_word();
      if (!request_out(w) || readers_parked(w)) {
        stop("the second permission did not leave the request out with "
             "nobody on it");
        return;
      }
    }
  }
  if (g_mode != MODE_END && g_mode != MODE_LIVE) {
    /* The home's answer reads its buffer, in which W's publication (and
     * W2's) lands in place: the request leaves only once their completions,
     * which follow their acknowledgements, reached this rank. */
    if (watches() && !wait_for(writes_done)) {
      stop("the writers' completions did not reach rank 1");
      return;
    }
    if (r2_done != NULL_GUID) {
      arts_guid_t c = edt_on(checker, REQ_RANK, 0, NULL, 1, fin);
      arts_add_dependence(r2_done, c, 0, DB_MODE_SCALAR);
    } else {
      (void)edt_on(checker, REQ_RANK, 0, NULL, 0, fin);
    }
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
  if (g_mode != MODE_END && !wait_for(round_ended)) {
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
  if (arts_test_status() == 0 && g_mode == MODE_PARK) {
    arts_printf("PASS: db_read_covered_then_destroyed park: the read request "
                "parked at the home before the create ran on the installed "
                "block, the reader was served once, and the round ended\n");
  } else if (arts_test_status() == 0) {
    static const char *const how[MODES] = {
        [MODE_GONE] = "GONE closed the request with the destroy's answer "
                      "deferred to it",
        [MODE_ANSWER] = "the request's answer closed it serving nobody",
        [MODE_REJOIN] = "the reader that joined the covered request after "
                        "the right left was served by the request's answer",
        [MODE_RECOVER] = "a second write permission served the reader that "
                         "joined the covered request with its request held",
        [MODE_REMOTE] = "GONE closed the request on a block another rank "
                        "created, with the destroy's answer deferred to it",
    };
    arts_printf("PASS: db_read_covered_then_destroyed %s: the reader was "
                "served by the cover with its request held, and %s\n",
                g_mode_names[g_mode], how[g_mode]);
  }
  arts_shutdown();
}

/* ---- park ----------------------------------------------------------------
 */

/* Rank 1, after R's and W's completions, re-creating itself until R's read
 * request is closed, then satisfying the event the destroyer waits for.
 * paramv: B, that event, the clock at the first poll. */
static void park_checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  g_pin = arts_route_table_lookup_db((arts_guid_t)paramv[0]);
  if (arts_shared_get(g_pin) == NULL) {
    failed("rank 1 has no descriptor of the block after its reader ran");
    arts_shutdown();
    return;
  }
  bool closed = request_closed();
  arts_shared_release(&g_pin);
  if (!closed) {
    if (now_ms() - (long)since > g_bound_ms) {
      failed("the parked read request was not closed once the create "
             "arrived, or a landing it drew was left");
      arts_shutdown();
      return;
    }
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = REQ_RANK;
    (void)arts_edt_create(park_checker, 3, pv, 0, NULL, &h);
    return;
  }
  if (atomic_load_explicit(&g_reader_ran, memory_order_acquire) != 1) {
    failed("the reader whose request parked did not run exactly once");
  }
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
}

/* Rank 1, once the home saw the read request parked.  paramv: the event W
 * and the destroyer wait for. */
static void park_opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t held = arts_net_db_creates_held();
  if (held != 1u) {
    arts_printf("FAIL: db_read_covered_then_destroyed park: rank 1 held %lu "
                "creates, expected its one\n",
                (unsigned long)held);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_net_db_create_hold_open();
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

/* Rank 0, re-creating itself until R's read request is the one node parked
 * on B's name.  paramv: B, the opener's event, the clock at the first
 * poll. */
static void park_poll(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  unsigned int read = arts_ooo_debug_parked(g, OOO_DB_READ, MSG_COUNT);
  unsigned int others = arts_ooo_debug_parked(g, OOO_DB_PACKET, MSG_COUNT) +
                        arts_ooo_debug_parked(g, OOO_DB_ACQUIRE, MSG_COUNT) +
                        arts_ooo_debug_parked(g, OOO_DB_DESTROY, MSG_COUNT);
  if (read > 1u || others != 0u ||
      (read == 0u && now_ms() - (long)since > g_bound_ms)) {
    arts_printf("FAIL: db_read_covered_then_destroyed park: %s: parked on "
                "the block's name %u read(s) and %u other node(s), expected "
                "the one read request\n",
                read == 0u && others == 0u ? "window not reached"
                                           : "a node beyond the read",
                read, others);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (read == 0u) {
    uint64_t pv[3] = {paramv[0], paramv[1], since};
    (void)edt_on(park_poll, HOME_RANK, 3, pv, 0, NULL_GUID);
    return;
  }
  arts_event_satisfy((arts_guid_t)paramv[1], NULL_GUID);
}

/* Rank 1: creates B homed on rank 0, its create held, and the EDTs around
 * the parked read request. */
static void park_creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = HOME_RANK;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NO_ACQUIRE, &h);
  if (b == NULL_GUID || arts_guid_get_rank(b) != HOME_RANK || p != NULL ||
      arts_net_db_creates_held() != 1u) {
    failed("the create homed on rank 0 did not return its name at once "
           "with its message held");
    arts_shutdown();
    return;
  }
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t go = arts_event_create(&eh);
  arts_guid_t opened = arts_event_create(&eh);
  arts_guid_t checked = arts_event_create(&eh);
  eh.latch = 2;
  arts_guid_t rw_done = arts_event_create(&eh);
  uint64_t opv[1] = {(uint64_t)opened};
  arts_guid_t o = edt_on(park_opener, REQ_RANK, 1, opv, 1, NULL_GUID);
  arts_add_dependence(go, o, 0, DB_MODE_SCALAR);
  uint64_t ppv[3] = {(uint64_t)b, (uint64_t)go, 0u};
  (void)edt_on(park_poll, HOME_RANK, 3, ppv, 0, NULL_GUID);
  /* The checker pins rank 1's descriptor before the destroy can retire it. */
  uint64_t cpv[3] = {(uint64_t)b, (uint64_t)checked, 0u};
  arts_guid_t c = edt_on(park_checker, REQ_RANK, 3, cpv, 1, NULL_GUID);
  arts_add_dependence(rw_done, c, 0, DB_MODE_SCALAR);
  uint64_t dpv[1] = {(uint64_t)b};
  arts_guid_t d = edt_on(destroyer, HOME_RANK, 1, dpv, 2, NULL_GUID);
  arts_add_dependence(checked, d, 0, DB_MODE_SCALAR);
  arts_add_dependence(opened, d, 1, DB_MODE_SCALAR);
  arts_guid_t wr = edt_on(writer, REQ_RANK, 0, NULL, 2, rw_done);
  arts_add_dependence(b, wr, 0, DB_MODE_RW);
  arts_add_dependence(opened, wr, 1, DB_MODE_SCALAR);
  /* R's read request leaves for the home, where it parks. */
  arts_guid_t r = edt_on(reader, REQ_RANK, 0, NULL, 1, rw_done);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
}

/* ---- remote ----------------------------------------------------------------
 */

/* Rank 0.  paramv: B.  depv[0]: B (RW).  Fills B; its completion carries
 * B's name. */
static void remote_filler(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t *p = (uint64_t *)depv[0].ptr;
  if (p == NULL) {
    failed("the writer on the home got no storage");
  } else {
    for (unsigned int i = 0; i < WORDS; i++) {
      p[i] = MARK + i;
    }
  }
  arts_edt_set_result((arts_guid_t)paramv[0]);
}

/* Rank 1: creates B homed on rank 0, holding nothing of it.  paramv: the
 * event the filler's completion satisfies.  Its completion counts toward the
 * end's latch. */
static void remote_creator(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = HOME_RANK;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NO_ACQUIRE, &h);
  if (b == NULL_GUID || arts_guid_get_rank(b) != HOME_RANK || p != NULL) {
    failed("the create homed on rank 0 returned no name");
    arts_shutdown();
    return;
  }
  uint64_t fpv[1] = {(uint64_t)b};
  arts_guid_t x =
      edt_on(remote_filler, HOME_RANK, 1, fpv, 1, (arts_guid_t)paramv[0]);
  arts_add_dependence(b, x, 0, DB_MODE_RW);
}

static arts_guid_t end_latch(int32_t before);
static void start(arts_guid_t b, arts_guid_t fin);

/* Rank 0, remote: once the filler completed.  paramv: the end's latch, which
 * its completion counts toward.  depv[0]: the filler's result, B. */
static void start_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  start(depv[0].guid, (arts_guid_t)paramv[0]);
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
  if (g_mode == MODE_PARK) {
    arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
    arts_guid_t group = arts_event_create(&gh);
    arts_edt_hint_t ch = ARTS_EDT_HINT_DEFAULTS;
    ch.rank = REQ_RANK;
    ch.group = group;
    (void)arts_edt_create(park_creator, 0, NULL, 0, NULL, &ch);
    arts_guid_t f = edt_on(final_edt, HOME_RANK, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
    arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }
  if (g_mode == MODE_REMOTE) {
    arts_guid_t fin = end_latch(2);
    arts_guid_t filled = latch_on(HOME_RANK, 1);
    uint64_t spv[1] = {(uint64_t)fin};
    arts_guid_t s = edt_on(start_edt, HOME_RANK, 1, spv, 1, fin);
    arts_add_dependence(filled, s, 0, DB_MODE_SCALAR);
    uint64_t rpv[1] = {(uint64_t)filled};
    (void)edt_on(remote_creator, REQ_RANK, 1, rpv, 0, fin);
    return;
  }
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
  start(b, end_latch(0));
}

/* The end's latch, on rank 0 (NULL_GUID in end and live, which the opener
 * and the pads end): E, the pads, the checker, and the destroyer, which
 * follows R's and W's completions, or with no destroy R, the watcher, which
 * follows W's completion (and W2's), and under RETAIN in rejoin and recover
 * X0; the checker follows R2's completion.  `before`: how many EDTs created
 * before `start` count toward it too. */
static arts_guid_t end_latch(int32_t before) {
  if (g_mode == MODE_GONE || g_mode == MODE_REMOTE) {
    return latch_on(HOME_RANK, (int32_t)pads() + 3 + before);
  }
  if (watches()) {
    int32_t later = 0;
#ifdef ARTS_RETENTION_RETAIN
    later = g_mode == MODE_ANSWER ? 0 : 1;
#endif
    return latch_on(HOME_RANK, (int32_t)pads() + 4 + later + before);
  }
  return NULL_GUID;
}

/* B filled and released, the modes but park go on from here, on rank 0.
 * fin: the end's latch. */
static void start(arts_guid_t b, arts_guid_t fin) {
  bool destroys = destroys_block();
  arts_guid_t rw_done = watches() ? fin : NULL_GUID;
  if (rw_done == NULL_GUID) {
    rw_done = latch_on(HOME_RANK, 2);
  }
  if (destroys) {
    uint64_t dpv[1] = {(uint64_t)b};
    arts_guid_t d = edt_on(destroyer, HOME_RANK, 1, dpv, 1, fin);
    arts_add_dependence(rw_done, d, 0, DB_MODE_SCALAR);
  }
  if (fin != NULL_GUID) {
    arts_guid_t f = edt_on(final_edt, HOME_RANK, 0, NULL, 1, NULL_GUID);
    arts_add_dependence(fin, f, 0, DB_MODE_SCALAR);
  }
  uint64_t opv[3] = {(uint64_t)b, (uint64_t)rw_done, (uint64_t)fin};
  (void)edt_on(opener, REQ_RANK, 3, opv, 0, fin);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    int m = 0;
    while (m < MODES && strcmp(argv[1], g_mode_names[m]) != 0) {
      m++;
    }
    if (m == MODES) {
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
