/* SPDX-License-Identifier: Apache-2.0
 *
 * A closed grant word on a real block (whitebox: the block's cache, the grant
 * plane's own calls and arts_db_grant_step_hook).  An EDT's write hold whose
 * word is closed is in transit: a writer that comes parks and asks nobody,
 * and whoever opens or empties the word looks at the parked writers.  The
 * runtime closes no word by itself here, so the EDT that holds the block does
 * it by hand, in its body.
 *
 *   rows           the word, by its exact value, after the create, a first
 *                  and a second hold, a close refused (two holds; not
 *                  confirmed; closed already), a close (the right staying, and
 *                  under RETAIN promised), a reopen and the last release, and
 *                  after it a publish and a release by an EDT with no hold,
 *                  which change neither the word nor the version
 *   closed_parks   two writers of the rank meet the closed word: both parked,
 *                  no request, the write axis idle; the reopen wakes both,
 *                  each once
 *   opens_between  a writer is held after its re-test met the closed word and
 *                  before it gives the write axis back; the word is opened
 *                  meanwhile, so the opener finds the axis taken, and the
 *                  writer itself finds the word open
 *   emptied        two writers parked on the closed word; the right goes to
 *                  the block's home by hand and the word is emptied: exactly
 *                  one request leaves for the two, and both run, once
 *   tail_holds     (PURGE) the home's tail is held between its look at the
 *                  possession and its hold for the home's own request; an EDT
 *                  of the home takes the block and closes the word: the tail's
 *                  hold is refused, the request stays queued and the baton
 *                  goes down; after the reopen and that EDT's release the
 *                  home's writer runs, once
 *
 * The block is homed on rank 0; the EDTs that close, park and open run on the
 * last rank, but for tail_holds, whose subject is the home.  Every order is
 * forced by the steps it waits for; GRANT_CLOSED_WORD_HOLD_MS bounds a wait
 * only to end a broken run.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/gas/route_table.h"

#define NAME "grant_closed_word"
#define MARKER 0x636c6f7365642121ull

static long g_hold_ms;
static const char *g_mode = "";

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}
static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

/* A failure is flushed at once, and ends the run: a writer left parked would
 * keep it from ending by itself. */
static void failed(const char *what) {
  static _Atomic(int) once;
  printf("FAIL: " NAME " %s rank %u: %s\n", g_mode, arts_get_current_rank(),
         what);
  fflush(stdout);
  arts_test_fail();
  if (atomic_exchange_explicit(&once, 1, memory_order_relaxed) == 0) {
    arts_shutdown();
  }
}
static bool expect(bool ok, const char *what) {
  if (!ok) {
    failed(what);
  }
  return ok;
}

#define WAIT_FOR(cond, what)                                                   \
  do {                                                                         \
    long _end = now_ms() + g_hold_ms;                                          \
    while (!(cond)) {                                                          \
      if (now_ms() > _end) {                                                   \
        failed("the wait for " what " ended by its bound");                    \
        return;                                                                \
      }                                                                        \
      nap();                                                                   \
    }                                                                          \
  } while (0)

static bool set(_Atomic(int) *f) {
  return atomic_load_explicit(f, memory_order_acquire) != 0;
}
static void raise_flag(_Atomic(int) *f) {
  atomic_store_explicit(f, 1, memory_order_release);
}

/* ---- this rank's descriptor of the block ---- */

static _Atomic(arts_guid_t) g_x;

/* The caller holds the block, or the block outlives the run's checks. */
static struct arts_db_s *desc(arts_guid_t db) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(db);
  struct arts_db_s *d = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  return d;
}
static unsigned int word_of(arts_guid_t db) {
  struct arts_db_s *d = desc(db);
  return d == NULL ? 0u
                   : atomic_load_explicit(&d->cache.writer_count,
                                          memory_order_acquire);
}
static unsigned int parked(struct arts_db_s *d) {
  return arts_pending_rw_chain_count(
      atomic_load_explicit(&d->cache.pending_rw.head, memory_order_acquire));
}
static bool axis_idle(struct arts_db_s *d) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_RW(atomic_load_explicit(&d->cache.req_state,
                                      memory_order_acquire)) == VREQ_RW_IDLE;
#else
  return INV_CACHE_RW(atomic_load_explicit(
             &d->cache.cache_state, memory_order_acquire)) == INV_RW_IDLE;
#endif
}
static bool word_is(arts_guid_t db, unsigned int want, const char *what) {
  unsigned int w = word_of(db);
  if (w != want) {
    char m[160];
    (void)snprintf(m, sizeof(m), "%s: the word is %#x, expected %#x", what, w,
                   want);
    failed(m);
  }
  return w == want;
}

#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))

/* ---- the hook: how often each step came on this rank for the block ---- */

#define STEPS 8u
static _Atomic(unsigned int) g_steps[STEPS];
static _Atomic(int) g_hold_closed, g_at_closed, g_opened;
static _Atomic(int) g_hold_front, g_at_front, g_front_go;

static unsigned int steps(unsigned int s) {
  return atomic_load_explicit(&g_steps[s], memory_order_acquire);
}
/* The subject starts here: the steps of its own hold's way are over. */
static void count_steps_from_here(void) {
  for (unsigned int k = 0; k < STEPS; k++) {
    atomic_store_explicit(&g_steps[k], 0u, memory_order_release);
  }
}
static void hold_until(_Atomic(int) *go, const char *what) {
  long end = now_ms() + g_hold_ms;
  while (!set(go)) {
    if (now_ms() > end) {
      failed(what);
      return;
    }
    nap();
  }
}
static void step_hook(arts_guid_t db, unsigned int step, uint64_t value) {
  (void)value;
  if (db != atomic_load_explicit(&g_x, memory_order_acquire) || step >= STEPS) {
    return;
  }
  atomic_fetch_add_explicit(&g_steps[step], 1u, memory_order_acq_rel);
  if (step == ARTS_DB_GRANT_STEP_CLOSED &&
      atomic_exchange_explicit(&g_hold_closed, 0, memory_order_acq_rel)) {
    raise_flag(&g_at_closed);
    hold_until(&g_opened, "a writer's hold at the closed word was not ended");
  }
  if (step == ARTS_DB_GRANT_STEP_OWN_FRONT &&
      atomic_exchange_explicit(&g_hold_front, 0, memory_order_acq_rel)) {
    raise_flag(&g_at_front);
    hold_until(&g_front_go, "the tail's hold at its own front was not ended");
  }
}

/* ---- the EDTs ---- */

#define EDT_ARGS                                                               \
  uint32_t paramc, const uint64_t *paramv, uint32_t depc, arts_edt_dep_t depv[]
#define UNUSED_ARGS                                                            \
  (void)paramc;                                                                \
  (void)paramv;                                                                \
  (void)depc;                                                                  \
  (void)depv

static arts_guid_t spawn(arts_edt_t f, unsigned int rank, arts_guid_t db,
                         arts_guid_t completion) {
  uint64_t p[1] = {(uint64_t)db};
  return arts_edt_create(f, 1, p, 0, NULL,
                         &(arts_edt_hint_t){.rank = rank,
                                            .worker = ARTS_HINT_ANY_WORKER,
                                            .completion_event = completion});
}
/* An EDT that holds `db` for writing. */
static void spawn_writer(arts_edt_t f, unsigned int rank, arts_guid_t db,
                         arts_guid_t completion) {
  uint64_t p[1] = {(uint64_t)db};
  arts_guid_t e =
      arts_edt_create(f, 1, p, 1, NULL,
                      &(arts_edt_hint_t){.rank = rank,
                                         .worker = ARTS_HINT_ANY_WORKER,
                                         .completion_event = completion});
  arts_add_dependence(db, e, 0, DB_MODE_RW);
}

/* The parked writers: each adds one to the block's count. */
static _Atomic(unsigned int) g_runs;
static void waiter_edt(EDT_ARGS) {
  UNUSED_ARGS;
  uint64_t *v = (uint64_t *)depv[0].ptr;
  if (expect(v != NULL && v[0] == MARKER, "a parked writer got no bytes, or "
                                          "not the block's")) {
    /* Writers of one rank share the turn. */
    (void)atomic_fetch_add_explicit((_Atomic(uint64_t) *)&v[1], 1u,
                                    memory_order_relaxed);
  }
  atomic_fetch_add_explicit(&g_runs, 1u, memory_order_acq_rel);
}
static unsigned int runs(void) {
  return atomic_load_explicit(&g_runs, memory_order_acquire);
}
static void two_waiters_edt(EDT_ARGS) {
  UNUSED_ARGS;
  spawn_writer(waiter_edt, arts_get_current_rank(), (arts_guid_t)paramv[0],
               NULL_GUID);
  spawn_writer(waiter_edt, arts_get_current_rank(), (arts_guid_t)paramv[0],
               NULL_GUID);
}
static void one_waiter_edt(EDT_ARGS) {
  UNUSED_ARGS;
  spawn_writer(waiter_edt, arts_get_current_rank(), (arts_guid_t)paramv[0],
               NULL_GUID);
}

/* A writer refused by the closed word is parked, asked nobody, and holds
 * nothing. */
static bool parked_and_quiet(struct arts_db_s *d, unsigned int n) {
  return expect(parked(d) == n && axis_idle(d) && runs() == 0u,
                "the closed word's writers are not parked with the write axis "
                "idle") &&
         expect(steps(ARTS_DB_GRANT_STEP_ASKED) == 0u &&
                    steps(ARTS_DB_GRANT_STEP_UNSERVED) == 0u,
                "a writer that met a closed word asked");
}

/* rows */
static _Atomic(int) g_second_in, g_second_go;
static void second_edt(EDT_ARGS) {
  UNUSED_ARGS;
  raise_flag(&g_second_in);
  hold_until(&g_second_go, "the second hold was not ended");
}
static void spawn_second_edt(EDT_ARGS) {
  UNUSED_ARGS;
  spawn_writer(second_edt, arts_get_current_rank(), (arts_guid_t)paramv[0],
               NULL_GUID);
}
static void rows_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_cache_s *c = &desc(x)->cache;
  bool ok = word_is(x, HELD(1), "a first hold");
  (void)spawn(spawn_second_edt, arts_get_current_rank(), x, NULL_GUID);
  WAIT_FOR(set(&g_second_in), "the second hold");
  ok = ok && word_is(x, HELD(2), "a second hold") &&
       expect(!arts_db_grant_close(c), "a word with two holds was closed") &&
       word_is(x, HELD(2), "a close refused by two holds");
  raise_flag(&g_second_go);
  WAIT_FOR(word_of(x) == HELD(1), "the second hold's release");
  atomic_fetch_add_explicit(&c->writer_count, ARTS_GRANT_UNCONFIRMED,
                            memory_order_acq_rel);
  ok = ok &&
       expect(!arts_db_grant_close(c), "an unconfirmed word was closed") &&
       word_is(x, HELD(1) + ARTS_GRANT_UNCONFIRMED,
               "a close refused by an unconfirmed word");
  atomic_fetch_sub_explicit(&c->writer_count, ARTS_GRANT_UNCONFIRMED,
                            memory_order_acq_rel);
  ok = ok && expect(arts_db_grant_close(c), "a sole hold was not closed") &&
       word_is(x, HELD(1) | ARTS_GRANT_CLOSED, "a close") &&
       expect((int)word_of(x) > 0, "a closed word does not read as held") &&
       expect(!arts_db_grant_close(c), "a closed word was closed again") &&
       word_is(x, HELD(1) | ARTS_GRANT_CLOSED,
               "a close refused by a closed "
               "word");
  if (!ok) {
    return;
  }
  arts_db_grant_reopen(c);
  (void)word_is(x, HELD(1), "a reopen");
#ifndef ARTS_RETENTION_PURGE
  /* The right promised to a next owner: the one hold is sole as before. */
  atomic_fetch_sub_explicit(&c->writer_count, ARTS_GRANT_OWN,
                            memory_order_acq_rel);
  if (!expect(arts_db_grant_close(c), "a sole hold whose right is promised "
                                      "was not closed") ||
      !word_is(x, 1u | ARTS_GRANT_CLOSED, "a close under a promised right")) {
    return;
  }
  arts_db_grant_reopen(c);
  (void)word_is(x, 1u, "a reopen under a promised right");
  atomic_fetch_add_explicit(&c->writer_count, ARTS_GRANT_OWN,
                            memory_order_acq_rel);
#endif
}
/* After the last release: the right stays where the home revokes, and on the
 * home; else it went back. */
static void rows_last_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
#ifdef ARTS_RETENTION_PURGE
  bool stays = arts_guid_get_rank(x) == arts_get_current_rank();
#else
  bool stays = true;
#endif
  unsigned int rest = stays ? HELD(0) : 0u;
  if (!word_is(x, rest, "the last release")) {
    return;
  }
  struct arts_db_cache_s *c = &desc(x)->cache;
  arts_shared_ptr_t h = arts_shared_slot_load(&c->buffer);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (!expect(b != NULL, "a rank that wrote the block has no bytes of it")) {
    return;
  }
  uint64_t version = atomic_load_explicit(&b->version, memory_order_acquire);
  arts_db_publish_rw(c, b->data);
  (void)expect(atomic_load_explicit(&b->version, memory_order_acquire) ==
                   version,
               "a publish with no hold published");
  arts_db_release_rw(c, b->data);
  (void)expect(atomic_load_explicit(&b->version, memory_order_acquire) ==
                   version,
               "a release with no hold published");
  (void)word_is(x, rest, "a release with no hold");
  arts_shared_release(&h);
}
static void rows_start_edt(EDT_ARGS) {
  UNUSED_ARGS;
  unsigned int me = arts_get_current_rank();
  void *addr = NULL;
  arts_guid_t y =
      arts_db_create(&addr, 2u * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  (void)word_is(y, HELD(1), "a create");
  ((uint64_t *)addr)[0] = MARKER;
  ((uint64_t *)addr)[1] = 0u;
  arts_db_release(y);
  arts_event_hint_t oh = ARTS_EVENT_HINT_LATCH(1);
  oh.auto_destroy = true;
  arts_guid_t over = arts_event_create(&oh);
  uint64_t p[1] = {(uint64_t)y};
  arts_guid_t last = arts_edt_create(
      rows_last_edt, 1, p, 1, NULL,
      &(arts_edt_hint_t){.rank = me, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(over, last, 0, DB_MODE_SCALAR);
  spawn_writer(rows_edt, me, y, over);
}

/* closed_parks */
static void closed_parks_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  /* The grant that woke this EDT can still count its own hold. */
  WAIT_FOR(arts_grant_sole(word_of(x)), "this EDT's hold to be the only one");
  if (!expect(arts_db_grant_close(&d->cache), "a sole hold was not closed")) {
    return;
  }
  count_steps_from_here();
  (void)spawn(two_waiters_edt, arts_get_current_rank(), x, NULL_GUID);
  WAIT_FOR(parked(d) == 2u && axis_idle(d), "two writers parked");
  if (!parked_and_quiet(d, 2u) ||
      !word_is(x, HELD(1) | ARTS_GRANT_CLOSED, "two writers refused")) {
    return;
  }
  arts_db_grant_reopen(&d->cache);
  WAIT_FOR(runs() == 2u, "the writers the reopen woke");
}

/* opens_between */
static void opens_between_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  /* The grant that woke this EDT can still count its own hold. */
  WAIT_FOR(arts_grant_sole(word_of(x)), "this EDT's hold to be the only one");
  if (!expect(arts_db_grant_close(&d->cache), "a sole hold was not closed")) {
    return;
  }
  count_steps_from_here();
  raise_flag(&g_hold_closed);
  (void)spawn(one_waiter_edt, arts_get_current_rank(), x, NULL_GUID);
  WAIT_FOR(set(&g_at_closed), "a writer at the closed word");
  (void)expect(!axis_idle(d), "the held writer does not have the write axis");
  arts_db_grant_reopen(&d->cache);
  (void)expect(parked(d) == 1u && runs() == 0u,
               "the opener served a writer without the write axis");
  raise_flag(&g_opened);
  WAIT_FOR(runs() == 1u, "the writer that found the word open");
}

/* emptied: the home becomes the holder by hand, as an EDT's move would make
 * the rank that takes it. */
static _Atomic(int) g_moved;
static void moved_edt(EDT_ARGS) {
  UNUSED_ARGS;
  raise_flag(&g_moved);
}
static void home_takes_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  if (!word_is(x, 0u, "the home's word while another rank holds the right")) {
    return;
  }
  atomic_fetch_add_explicit(&d->cache.writer_count, ARTS_GRANT_OWN,
                            memory_order_acq_rel);
#ifndef ARTS_RETENTION_PURGE
  unsigned int number = arts_db_holder_number(atomic_load_explicit(
                            &d->rw_holder, memory_order_acquire)) +
                        1u;
  atomic_store_explicit(&d->cache.tenure, number | ARTS_DB_TENURE_MOVED,
                        memory_order_relaxed);
  (void)expect(arts_db_holder_advance(d, arts_get_current_rank(), number),
               "the home refused a newer name");
#endif
  (void)spawn(moved_edt, arts_get_total_ranks() - 1u, x, NULL_GUID);
}
static void emptied_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  /* The grant that woke this EDT can still count its own hold. */
  WAIT_FOR(arts_grant_sole(word_of(x)), "this EDT's hold to be the only one");
  if (!expect(arts_db_grant_close(&d->cache), "a sole hold was not closed")) {
    return;
  }
  count_steps_from_here();
  (void)spawn(two_waiters_edt, arts_get_current_rank(), x, NULL_GUID);
  WAIT_FOR(parked(d) == 2u && axis_idle(d), "two writers parked");
  if (!parked_and_quiet(d, 2u)) {
    return;
  }
  (void)spawn(home_takes_edt, 0, x, NULL_GUID);
  WAIT_FOR(set(&g_moved), "the home to take the right");
  unsigned int was = atomic_exchange_explicit(&d->cache.writer_count, 0u,
                                              memory_order_acq_rel);
  (void)expect(was == (HELD(1) | ARTS_GRANT_CLOSED),
               "the closed word changed while its hold was in transit");
  atomic_thread_fence(memory_order_seq_cst);
  arts_db_grant_drive(&d->cache);
  (void)expect(steps(ARTS_DB_GRANT_STEP_ASKED) == 1u,
               "the emptied word did not send one request for its two "
               "writers");
  /* This EDT's own release finds no hold of its own to drop: it waits until
   * the word counts none, so that it drops no other's. */
  WAIT_FOR(runs() == 2u && ARTS_GRANT_COUNT_OF(word_of(x)) == 0u,
           "the writers the one grant woke");
  (void)expect(steps(ARTS_DB_GRANT_STEP_ASKED) == 1u &&
                   steps(ARTS_DB_GRANT_STEP_TAKEN) == 1u,
               "the two parked writers took more than one grant");
}

#ifdef ARTS_RETENTION_PURGE
/* tail_holds, on the home, with rank 1 as the holder that hands back. */
static _Atomic(int) g_let_go;
static void let_go_edt(EDT_ARGS) {
  UNUSED_ARGS;
  raise_flag(&g_let_go);
}
static void home_closer_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  if (!expect(arts_db_grant_close(&d->cache),
              "the home's sole hold was not closed")) {
    return;
  }
  raise_flag(&g_front_go);
  WAIT_FOR(atomic_load_explicit(&d->grant_baton, memory_order_acquire) == 0u,
           "the tail to put the baton down");
  (void)expect(arts_home_grantreq_queue_pending(&d->pending_rw) &&
                   parked(d) == 1u && runs() == 0u &&
                   steps(ARTS_DB_GRANT_STEP_TAKEN) == 0u,
               "the tail took its own front although its hold was refused");
  (void)word_is(x, HELD(1) | ARTS_GRANT_CLOSED, "the tail's refused hold");
  arts_db_grant_reopen(&d->cache);
  (void)expect(runs() == 0u && steps(ARTS_DB_GRANT_STEP_ASKED) == 1u,
               "the reopen served or asked for a writer whose request is "
               "queued");
}
static void observer_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  struct arts_db_s *d = desc(x);
  WAIT_FOR(arts_home_grantreq_queue_pending(&d->pending_rw),
           "the home's own request");
  (void)spawn(let_go_edt, 1u, x, NULL_GUID);
  WAIT_FOR(set(&g_at_front), "the tail at its own front");
  /* The possession is back and idle: this EDT's hold is the first. */
  spawn_writer(home_closer_edt, 0, x, NULL_GUID);
}
static void home_side_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  raise_flag(&g_hold_front);
  (void)spawn(one_waiter_edt, 0, x, NULL_GUID);
  (void)spawn(observer_edt, 0, x, NULL_GUID);
}
static void far_holder_edt(EDT_ARGS) {
  UNUSED_ARGS;
  (void)spawn(home_side_edt, 0, (arts_guid_t)paramv[0], NULL_GUID);
  WAIT_FOR(set(&g_let_go), "the home's own request");
}
#endif

/* ---- the run ---- */

/* On rank 0 once every EDT above completed: the count the writers left. */
static void verify_edt(EDT_ARGS) {
  UNUSED_ARGS;
  const uint64_t *v = (const uint64_t *)depv[1].ptr;
  uint64_t want = paramv[0];
  if (expect(v != NULL && v[0] == MARKER && v[1] == want,
             "the block does not hold one step a writer") &&
      arts_test_status() == 0) {
    printf("PASS: " NAME " %s\n", g_mode);
  }
}
static void shutdown_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_shutdown();
}

/* On every rank before the subject starts: the block's name for the hook. */
static void name_edt(EDT_ARGS) {
  UNUSED_ARGS;
  atomic_store_explicit(&g_x, (arts_guid_t)paramv[0], memory_order_release);
}

static bool mode_is(const char *m) { return strcmp(g_mode, m) == 0; }

static void subject_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  unsigned int last = arts_get_total_ranks() - 1u;
  if (mode_is("rows")) {
    (void)spawn(rows_start_edt, last, x, NULL_GUID);
  } else if (mode_is("closed_parks")) {
    spawn_writer(closed_parks_edt, last, x, NULL_GUID);
  } else if (mode_is("opens_between")) {
    spawn_writer(opens_between_edt, last, x, NULL_GUID);
  } else if (mode_is("emptied")) {
    spawn_writer(emptied_edt, last, x, NULL_GUID);
#ifdef ARTS_RETENTION_PURGE
  } else if (mode_is("tail_holds")) {
    spawn_writer(far_holder_edt, last, x, NULL_GUID);
#endif
  } else {
    failed("no such mode in this cell");
  }
}

void main_edt(EDT_ARGS) {
  UNUSED_ARGS;
  void *addr = NULL;
  arts_guid_t x =
      arts_db_create(&addr, 2u * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  ((uint64_t *)addr)[0] = MARKER;
  ((uint64_t *)addr)[1] = 0u;
  arts_db_release(x);

  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  h.auto_destroy = true;
  arts_guid_t named = arts_event_create(&h);
  arts_guid_t over = arts_event_create(&h);
  arts_guid_t verified = arts_event_create(&h);

  arts_guid_t shut = arts_edt_create(
      shutdown_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(verified, shut, 0, DB_MODE_SCALAR);
  uint64_t want[1] = {mode_is("rows")                                 ? 0u
                      : mode_is("closed_parks") || mode_is("emptied") ? 2u
                                                                      : 1u};
  arts_guid_t ver = arts_edt_create(
      verify_edt, 1, want, 2, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = verified, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(over, ver, 0, DB_MODE_SCALAR);
  arts_add_dependence(x, ver, 1, DB_MODE_RO);
  uint64_t p[1] = {(uint64_t)x};
  arts_guid_t sub = arts_edt_create(
      subject_edt, 1, p, 1, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = over, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(named, sub, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
    (void)arts_edt_create(name_edt, 1, p, 0, NULL,
                          &(arts_edt_hint_t){.rank = r,
                                             .group = named,
                                             .worker = ARTS_HINT_ANY_WORKER});
  }
  arts_event_satisfy_slot(named, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(over, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(verified, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  const char *h = getenv("GRANT_CLOSED_WORD_HOLD_MS");
  g_hold_ms = h != NULL ? strtol(h, NULL, 10) : 0L;
  if (g_hold_ms <= 0L || argc < 2) {
    printf("FAIL: " NAME " <mode>, with GRANT_CLOSED_WORD_HOLD_MS=<ms>\n");
    return 1;
  }
  g_mode = argv[1];
  arts_db_grant_step_hook = step_hook;
  return arts_rt(argc, argv);
}
