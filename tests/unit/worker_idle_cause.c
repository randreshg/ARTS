/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* worker_idle_cause — the four parts of TIME_WORKER_IDLE, each made to hold
 * idle spans of a known least length, for the registration's record check.
 *
 * Usage: worker_idle_cause [turn]
 *   turn  adds the case of a writer that waits for a reader of its own rank,
 *         for a protocol under which one does
 *
 * The rank measured is the last one, whose workers have nothing to run but
 * what a case gives them.  A case is a preparing EDT there, whose body makes
 * the first of the case's two marks; a hold of HOLD_NS, during which every
 * worker of the rank is idle but one that may itself be holding; and then the
 * one thing that makes the case's probes runnable.  A probe's body makes the
 * second mark while nothing else of the rank can start, so between the two
 * marks the only idle spans that end are those the probes ended, each at
 * least about as long as the hold.  A holder on the measured rank waits in its
 * body for the second mark, so that another worker has to take the probe.
 *
 *   satisfy      a body of the rank satisfies the probe's last slot
 *   create       a body of the rank creates the probe, owing nothing
 *   fire         a body of the rank fires an event with FAN dependents; as
 *                many as the rank has idle workers are in their bodies at
 *                once, so each of those workers' spans has ended, with a
 *                dependent or with a delivery made for the firing thread
 * and with a second rank, whose body holds and then acts:
 *   satisfy_far, create_far, fire_far
 *   read_far     as satisfy_far, but the probe reads a block it finds only on
 *                the other rank, so it waits for the block after the satisfy
 *   write_far    the same for a write
 *   named_far    as satisfy_far, but the probe's hint names a worker, so no
 *                deque carries it: it is on that worker's own queue
 *   replay       the other rank satisfied the probe before it existed, so the
 *                satisfy is parked on this rank when the hold begins; a body of
 *                the rank then creates the probe, whose install replays it
 * and with `turn`, last:
 *   write_turn   a body of the rank creates the probe, owing nothing, which
 *                writes a block that body holds for reading, and releases the
 *                block after the hold
 *
 * Marks are numbered from 1 in the order of the cases, two a case.  Rank 0
 * makes mark 0 in main_edt first, which no idle time of a class precedes.
 *
 * Every probe, and main_edt, also reads its own EDT's cause: an EDT that a
 * worker readied by a delivery and ran at once ended no idle span of its own,
 * so no timer shows what it was given.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/edt_context.h"
#include "arts/idle_cause.h"
#include "arts/ooo.h"
#include "arts/runtime_types.h"
#include "arts/transport/protocol.h"

#define HOLD_NS 200000000ull
#define FAN 1000u
#define B_BYTES 4096u
#define NAMED_WORKER 0u

enum {
  SATISFY,
  CREATE,
  FIRE,
  SATISFY_FAR,
  CREATE_FAR,
  FIRE_FAR,
  READ_FAR,
  WRITE_FAR,
  NAMED_FAR,
  REPLAY,
  WRITE_TURN,
  CASES
};

static bool g_turn; /* set before the runtime starts */

/* On the measured rank: how many probes of the case are to be in their bodies
 * before the last of them marks, and how many are; the second mark is made
 * once `g_marked` holds the case's number plus one.  A case starts after the
 * one before it has ended. */
static _Atomic(unsigned int) g_need;
static _Atomic(unsigned int) g_in;
static _Atomic(unsigned int) g_marked;

static void hold(void) {
  const uint64_t until = arts_get_time_stamp() + HOLD_NS;
  while (arts_get_time_stamp() < until) {
  }
}

static void await_mark(unsigned int c) {
  while (atomic_load_explicit(&g_marked, memory_order_acquire) != c + 1u) {
  }
}

static void check_cause(const char *who, unsigned int c, uint8_t want) {
#if ARTS_IDLE_CAUSED
  const uint8_t got = arts_current_edt->idle_cause;
  if (got != want) {
    arts_printf("FAIL: worker_idle_cause: %s of case %u has cause %u, not %u\n",
                who, c, (unsigned int)got, (unsigned int)want);
    arts_test_fail();
  }
#else
  (void)who;
  (void)c;
  (void)want;
#endif
}

static uint8_t cause_of(unsigned int c) {
  switch (c) {
  case SATISFY:
  case CREATE:
  case FIRE:
  case REPLAY:
    return ARTS_IDLE_SIGNAL_LOCAL;
  case READ_FAR:
  case WRITE_FAR:
    return ARTS_IDLE_ACQUIRE_REMOTE;
  case WRITE_TURN:
    return ARTS_IDLE_ACQUIRE_LOCAL;
  default:
    return ARTS_IDLE_SIGNAL_REMOTE;
  }
}

static bool has_case(unsigned int c) {
  if (c >= SATISFY_FAR && c <= REPLAY) {
    return arts_get_total_ranks() > 1u;
  }
  return c != WRITE_TURN || g_turn;
}

static arts_guid_t latch_on(unsigned int rank, int32_t count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  h.rank = rank;
  return arts_event_create(&h);
}

static arts_edt_hint_t on(unsigned int rank, arts_guid_t done) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = done;
  return h;
}

/* paramv: the case, its second mark */
static void probe(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  const unsigned int c = (unsigned int)paramv[0];
  if (depc == 2u && depv[1].ptr == NULL) {
    arts_printf("FAIL: worker_idle_cause: case %u ran without its block\n", c);
    arts_test_fail();
  }
  if (c == NAMED_FAR && arts_get_current_worker() != NAMED_WORKER) {
    arts_printf("FAIL: worker_idle_cause: the named probe ran on worker %u\n",
                arts_get_current_worker());
    arts_test_fail();
  }
  check_cause("a probe", c, cause_of(c));
  const unsigned int need = atomic_load_explicit(&g_need, memory_order_acquire);
  const unsigned int at =
      atomic_fetch_add_explicit(&g_in, 1u, memory_order_acq_rel) + 1u;
  if (at == need) {
    arts_counter_mark((uint32_t)paramv[1]);
    atomic_store_explicit(&g_marked, c + 1u, memory_order_release);
  } else if (at < need) {
    await_mark(c);
  }
}

static void satisfy(arts_guid_t edt) {
  arts_edt_satisfy_slot(edt, 0, NULL_GUID, DB_MODE_SCALAR);
}

/* The act of a case, from a body on either rank.  `on_what` is the probe to
 * satisfy or to create, or the event to fire. */
static void act(unsigned int c, uint64_t mark, arts_guid_t on_what,
                arts_guid_t done) {
  const unsigned int far = arts_get_total_ranks() - 1u;
  const uint64_t pv[2] = {c, mark};
  arts_edt_hint_t h = on(far, done);
  switch (c) {
  case CREATE:
  case CREATE_FAR:
    (void)arts_edt_create(probe, 2, pv, 0, NULL, &h);
    break;
  case REPLAY:
    h.guid = on_what;
    (void)arts_edt_create(probe, 2, pv, 1, NULL, &h);
    break;
  case FIRE:
  case FIRE_FAR:
    arts_event_satisfy_slot(on_what, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    break;
  default:
    satisfy(on_what);
    break;
  }
}

/* On rank 0, behind the preparing EDT of a case it acts in.
 * paramv: the case, its second mark, the act's object, the case's latch */
static void far_holder(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  hold();
  act((unsigned int)paramv[0], paramv[1], (arts_guid_t)paramv[2],
      (arts_guid_t)paramv[3]);
}

/* On the measured rank.  paramv: as far_holder's; depv[0], for write_turn
 * alone: the block, held for reading */
static void prepare(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const unsigned int c = (unsigned int)paramv[0];
  const unsigned int far = arts_get_current_rank();
  const unsigned int workers = arts_get_workers_per_rank();
  const arts_guid_t done = (arts_guid_t)paramv[3];
  atomic_store_explicit(&g_in, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_need,
                        c == FIRE       ? workers - 1u
                        : c == FIRE_FAR ? workers
                                        : 1u,
                        memory_order_release);
  if (c == WRITE_TURN) {
    const arts_guid_t b = depv[0].guid;
    arts_counter_mark((uint32_t)paramv[1] - 1u);
    const uint64_t pv[2] = {c, paramv[1]};
    arts_edt_hint_t h = on(far, done);
    const arts_edt_dep_t given[2] = {
        {.guid = NULL_GUID, .mode = DB_MODE_SCALAR},
        {.guid = b, .mode = DB_MODE_RW}};
    (void)arts_edt_create(probe, 2, pv, 2, given, &h);
    hold();
    arts_db_release(b);
    await_mark(c);
    return;
  }
  arts_counter_mark((uint32_t)paramv[1] - 1u);
  if (c <= FIRE || c == REPLAY) {
#ifdef ARTS_DEBUG_INJECTION
    if (c == REPLAY &&
        arts_ooo_debug_parked((arts_guid_t)paramv[2], OOO_EDT_SATISFY_SLOT,
                              MSG_COUNT) != 1u) {
      arts_printf("FAIL: worker_idle_cause: the satisfy is not parked\n");
      arts_test_fail();
    }
#endif
    hold();
    act(c, paramv[1], (arts_guid_t)paramv[2], done);
    await_mark(c);
  }
}

/* On rank 0: sets up case paramv[0], whose first mark is paramv[1], once the
 * one before has ended; past the last case, ends the run. */
static void next_case(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int c = (unsigned int)paramv[0];
  while (c < CASES && !has_case(c)) {
    c++;
  }
  if (c == CASES) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: worker_idle_cause\n");
    }
    arts_shutdown();
    return;
  }
  const unsigned int far = arts_get_total_ranks() - 1u;
  const uint64_t mark = paramv[1] + 1u;
  const bool fires = c == FIRE || c == FIRE_FAR;
  const bool acts_far = c >= SATISFY_FAR && c <= NAMED_FAR;
  const unsigned int probes = fires ? FAN : 1u;

  /* Every EDT of the case: its probes, the preparing one, a far holder. */
  arts_guid_t done =
      latch_on(0u, (int32_t)(probes + 1u + (acts_far ? 1u : 0u)));
  arts_edt_hint_t h = on(0u, NULL_GUID);
  const uint64_t after[2] = {c + 1u, mark + 1u};
  arts_guid_t next = arts_edt_create(next_case, 2, after, 1, NULL, &h);
  arts_add_dependence(done, next, 0, DB_MODE_SCALAR);

  const uint64_t pv[2] = {c, mark};
  arts_guid_t object = NULL_GUID;
  h = on(far, done);
  if (fires) {
    object = latch_on(far, 1);
    for (uint32_t i = 0; i < FAN; i++) {
      arts_guid_t e = arts_edt_create(probe, 2, pv, 1, NULL, &h);
      arts_add_dependence(object, e, 0, DB_MODE_SCALAR);
    }
  } else if (c == READ_FAR || c == WRITE_FAR) {
    void *p = NULL;
    arts_db_hint_t home0 = {.rank = 0u};
    arts_guid_t b =
        arts_db_create(&p, B_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
    memset(p, 1, B_BYTES);
    arts_db_release(b);
    const arts_edt_dep_t given[2] = {
        {.guid = NULL_GUID, .mode = DB_MODE_NULL},
        {.guid = b, .mode = c == READ_FAR ? DB_MODE_RO : DB_MODE_RW}};
    object = arts_edt_create(probe, 2, pv, 2, given, &h);
  } else if (c == SATISFY || c == SATISFY_FAR || c == NAMED_FAR) {
    if (c == NAMED_FAR) {
      h.flags = ARTS_EDT_FLAG_WORKER;
      h.worker = NAMED_WORKER;
    }
    object = arts_edt_create(probe, 2, pv, 1, NULL, &h);
  } else if (c == REPLAY) {
    /* Its message leaves before the preparing EDT's creation, and one progress
     * thread there dispatches the two in order. */
    object = arts_guid_reserve(ARTS_GUID_EDT, far);
    satisfy(object);
  }

  const uint64_t role[4] = {c, mark, (uint64_t)object, (uint64_t)done};
  arts_guid_t prepared = NULL_GUID;
  if (acts_far) {
    prepared = latch_on(0u, 1);
    h = on(0u, done);
    arts_guid_t holder = arts_edt_create(far_holder, 4, role, 1, NULL, &h);
    arts_add_dependence(prepared, holder, 0, DB_MODE_SCALAR);
    arts_add_dependence(prepared, done, ARTS_EVENT_LATCH_DECR_SLOT,
                        DB_MODE_NULL);
  }
  arts_edt_dep_t held = {.guid = NULL_GUID, .mode = DB_MODE_SCALAR};
  if (c == WRITE_TURN) {
    void *none = NULL;
    arts_db_hint_t home = {.rank = far};
    held.guid =
        arts_db_create(&none, B_BYTES, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &home);
    held.mode = DB_MODE_RO;
  }
  h = on(far, acts_far ? prepared : done);
  (void)arts_edt_create(prepare, 4, role, 1, &held, &h);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_counter_mark(0u);
  check_cause("main_edt", 0u, ARTS_IDLE_NONE);
  arts_edt_hint_t h = on(0u, NULL_GUID);
  const uint64_t first[2] = {0u, 1u};
  (void)arts_edt_create(next_case, 2, first, 0, NULL, &h);
}

int main(int argc, char **argv) {
  g_turn = argc > 1 && strcmp(argv[1], "turn") == 0;
  return arts_rt(argc, argv);
}
