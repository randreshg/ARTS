/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_create_depv_order — a creation that gives some of its EDT's slots,
 * met by another thread or another generation at each point where the order
 * decides who readies the EDT and what it sees.
 *
 * Usage: edt_create_depv_order <mode>.  H is the last rank, where the EDTs
 * under test live in the modes that name it; the others run on rank 0.
 *   overwrite  the array of entries lies in a block the created EDT writes.
 *              The create is held right after the install; a helper gives the
 *              one open slot, the EDT runs and overwrites every entry, and
 *              only then does the create go on: it must not look at them.
 *   parked     the open slots' satisfies wait under a reserved GUID on H
 *              before the create, so the install itself brings the count of
 *              open slots to zero: the EDT runs once.
 *   thief      a helper on H satisfies the open slot while the create body is
 *              held between its install and its own test: the EDT runs once.
 *   fired      two slots are not given and wait for events: a helper fires one
 *              while the create is held after its install, before the event's
 *              registration, and the other while the registrations are made.
 *   label      a create waits behind the live EDT of its GUID, on H: the
 *              words it gives are its own EDT's, not the live one's.
 *   queued     the creator has released a block whose release is still open:
 *              the creates wait behind it, on this rank and to H, and so do
 *              the registrations on an event made after them; their EDTs
 *              read what was released.  The answer the release waits for
 *              cannot be handled before the creator is done, because the rank's
 *              one progress thread is held in another create's body.
 *   verdict    arts_edt_dep_acquire of a given slot: local where the block
 *              was written, remote on H.
 *   third      a third rank's satisfy of the slot not given has parked on H
 *              under the reserved GUID before rank 0 creates the EDT there:
 *              the EDT runs once, with the given words and that one.
 *   size       more slots than an EDT can have: the create ends the run.
 *   message    an EDT for H with more slots than one control message
 *              carries, created with an array: the bound is judged from the
 *              counts, before the array is read, and the create ends the run.
 *
 * Whitebox: the hook is compiled only where ARTS_DEBUG_INJECTION is. */

#include "arts.h"

#include "arts/edt.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_types.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/shared.h"

#include "../test_failure_status.h"

#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WAIT_NS (20ull * 1000000000ull)
#define SETTLE_NS (20ull * 1000000ull)
#define ROUNDS 32u
#define SLOTS 8u
#define NO_MODE ((arts_db_access_mode_t)9) /* a creation that reads it ends */
#define BYTE(k) ((unsigned char)(0x31u + (k)))

static const char *g_mode = "?";
static arts_edt_t g_held_fn; /* the hook holds this function's creates */

static _Atomic(arts_guid_t) g_installed; /* the held EDT, once installed */
static _Atomic(bool) g_go;               /* the hook may return */
static _Atomic(bool) g_ran; /* the EDT under test ran; queued: may run */
static _Atomic(unsigned int) g_runs[ROUNDS];
static _Atomic(arts_guid_t) g_event[2];

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void fail(const char *what) {
  arts_printf("FAIL: edt_create_depv_order %s: %s\n", g_mode, what);
  arts_test_fail();
}

static bool wait_flag(_Atomic(bool) *flag, const char *what) {
  const uint64_t deadline = now_ns() + WAIT_NS;
  while (!atomic_load_explicit(flag, memory_order_acquire)) {
    if (now_ns() > deadline) {
      fail(what);
      return false;
    }
    sched_yield();
  }
  return true;
}

/* Takes the EDT the hook announced. */
static arts_guid_t wait_installed(void) {
  const uint64_t deadline = now_ns() + WAIT_NS;
  arts_guid_t g;
  while ((g = atomic_exchange_explicit(&g_installed, NULL_GUID,
                                       memory_order_acq_rel)) == NULL_GUID) {
    if (now_ns() > deadline) {
      fail("no create was held");
      return NULL_GUID;
    }
    sched_yield();
  }
  return g;
}

static void installed_hook(struct arts_edt_s *edt) {
  if (g_held_fn == NULL || edt->func_ptr != g_held_fn) {
    return;
  }
  atomic_store_explicit(&g_installed, edt->guid, memory_order_release);
  (void)wait_flag(&g_go, "a held create was never let go");
  atomic_store_explicit(&g_go, false, memory_order_relaxed);
}

static arts_guid_t latch(int32_t count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  return arts_event_create(&h);
}

static arts_guid_t block(unsigned char byte) {
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, 256u, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(p, byte, 256u);
  arts_db_release(b);
  return b;
}

static void want_word(const arts_edt_dep_t *d, uint32_t slot, uint64_t word) {
  if (d[slot].guid != (arts_guid_t)word || d[slot].ptr != NULL) {
    arts_printf("FAIL: edt_create_depv_order %s: slot %u holds %lx, want %lx\n",
                g_mode, slot, (unsigned long)d[slot].guid, (unsigned long)word);
    arts_test_fail();
  }
}

static void want_byte(const arts_edt_dep_t *d, uint32_t slot,
                      unsigned char byte) {
  if (d[slot].ptr == NULL || *(const unsigned char *)d[slot].ptr != byte) {
    arts_printf("FAIL: edt_create_depv_order %s: slot %u's block does not hold "
                "%u\n",
                g_mode, slot, byte);
    arts_test_fail();
  }
}

/* paramv: nanoseconds to wait, then the rounds to check on this rank */
static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t until = now_ns() + paramv[0];
  while (now_ns() < until) {
    sched_yield();
  }
  for (uint64_t r = 0; r < paramv[1]; r++) {
    const unsigned int n =
        atomic_load_explicit(&g_runs[r], memory_order_relaxed);
    if (n != 1u) {
      arts_printf("FAIL: edt_create_depv_order %s: round %lu ran %u times\n",
                  g_mode, (unsigned long)r, n);
      arts_test_fail();
    }
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_create_depv_order %s\n", g_mode);
  }
  arts_shutdown();
}

/* The run ends on `rank` once `count` completions have lowered the latch. */
static arts_guid_t ends_after(int32_t count, unsigned int rank, uint64_t settle,
                              uint64_t rounds) {
  const uint64_t pv[2] = {settle, rounds};
  arts_guid_t l = latch(count);
  arts_guid_t f = arts_edt_create(
      finale, 2, pv, 1, NULL,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(l, f, 0, DB_MODE_SCALAR);
  return l;
}

/* Runs `fn` (one slot more than `block`, when it is given) on rank 0 once
 * `after` fires. */
static void creator_after(arts_edt_t fn, uint32_t paramc,
                          const uint64_t *paramv, arts_guid_t db,
                          arts_guid_t after, arts_guid_t completion) {
  const arts_edt_dep_t dep[2] = {[1] = {.guid = db, .mode = DB_MODE_RW}};
  arts_guid_t e =
      arts_edt_create(fn, paramc, paramv, db != NULL_GUID ? 2u : 1u, dep,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .completion_event = completion,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(after, e, 0, DB_MODE_SCALAR);
}

/* ---- overwrite ---------------------------------------------------------- */

static void overwriter(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  for (uint32_t i = 1; i < depc; i++) {
    want_word(depv, i, 2u * i);
  }
  arts_edt_dep_t *entry = (arts_edt_dep_t *)depv[0].ptr;
  for (uint32_t i = 0; i < SLOTS; i++) {
    entry[i].mode = NO_MODE; /* fatal if looked at */
  }
  atomic_store_explicit(&g_ran, true, memory_order_release);
}

static void overwrite_helper(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
  arts_edt_satisfy_slot(wait_installed(), 1, (arts_guid_t)2, DB_MODE_SCALAR);
  (void)wait_flag(&g_ran, "the EDT did not run while its create was held");
  atomic_store_explicit(&g_go, true, memory_order_release);
}

/* depv[1]: the block that holds the entries, for writing */
static void overwrite_creator(uint32_t paramc, const uint64_t *paramv,
                              uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_edt_dep_t *entry = (arts_edt_dep_t *)depv[1].ptr;
  entry[0] = (arts_edt_dep_t){.guid = depv[1].guid, .mode = DB_MODE_RW};
  entry[1] = (arts_edt_dep_t){.mode = DB_MODE_NULL};
  for (uint32_t i = 2; i < SLOTS; i++) {
    entry[i] =
        (arts_edt_dep_t){.guid = (arts_guid_t)(2u * i), .mode = DB_MODE_SCALAR};
  }
  (void)arts_edt_create(
      overwriter, 0, NULL, SLOTS, entry,
      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                         .completion_event = (arts_guid_t)paramv[0],
                         .worker = ARTS_HINT_ANY_WORKER});
}

/* ---- parked and thief --------------------------------------------------- */

/* paramv: the round.  Slots: 4 given, 6 later, 8 given, 10 later */
static void counted(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  atomic_fetch_add_explicit(&g_runs[paramv[0]], 1u, memory_order_relaxed);
  for (uint32_t i = 0; i < depc; i++) {
    want_word(depv, i, 4u + 2u * i);
  }
}

static void counted_create(uint64_t round, uint32_t depc, arts_guid_t guid,
                           unsigned int home, arts_guid_t done) {
  const arts_edt_dep_t dep[4] = {
      {.guid = (arts_guid_t)4, .mode = DB_MODE_SCALAR},
      {.mode = DB_MODE_NULL},
      {.guid = (arts_guid_t)8, .mode = DB_MODE_SCALAR},
      {.mode = DB_MODE_NULL}};
  (void)arts_edt_create(counted, 1, &round, depc, dep,
                        &(arts_edt_hint_t){.rank = home,
                                           .guid = guid,
                                           .completion_event = done,
                                           .worker = ARTS_HINT_ANY_WORKER});
}

static void run_parked(unsigned int home) {
  arts_guid_t done = ends_after((int32_t)ROUNDS, home, SETTLE_NS, ROUNDS);
  for (uint32_t r = 0; r < ROUNDS; r++) {
    arts_guid_t g = arts_guid_reserve(ARTS_GUID_EDT, home);
    arts_edt_satisfy_slot(g, 1, (arts_guid_t)6, DB_MODE_SCALAR);
    arts_edt_satisfy_slot(g, 3, (arts_guid_t)10, DB_MODE_SCALAR);
    counted_create(r, 4, g, home, done);
  }
}

static void thief(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
  for (uint32_t r = 0; r < ROUNDS; r++) {
    arts_edt_satisfy_slot(wait_installed(), 1, (arts_guid_t)6, DB_MODE_SCALAR);
    atomic_store_explicit(&g_go, true, memory_order_release);
  }
}

/* paramv: the latch, the home */
static void thief_creator(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  for (uint32_t r = 0; r < ROUNDS; r++) {
    counted_create(r, 3, NULL_GUID, (unsigned int)paramv[1],
                   (arts_guid_t)paramv[0]);
  }
}

/* ---- fired -------------------------------------------------------------- */

static void fired_target(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  atomic_fetch_add_explicit(&g_runs[paramv[0]], 1u, memory_order_relaxed);
  want_word(depv, 0, 4u);
  want_word(depv, 1, 101u);
  want_byte(depv, 2, BYTE(3));
  if (depc != 3u || depv[2].mode != DB_MODE_RO) {
    fail("the second event's slot is not a read slot");
  }
}

/* paramv: the started event, the block */
static void firer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
  for (uint32_t r = 0; r < ROUNDS; r++) {
    (void)wait_installed();
    arts_guid_t second =
        atomic_load_explicit(&g_event[1], memory_order_relaxed);
    arts_event_satisfy(atomic_load_explicit(&g_event[0], memory_order_relaxed),
                       (arts_guid_t)101);
    atomic_store_explicit(&g_go, true, memory_order_release);
    arts_event_satisfy(second, (arts_guid_t)paramv[1]);
  }
}

static void fired_creator(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  for (uint64_t r = 0; r < ROUNDS; r++) {
    arts_guid_t a = latch(1);
    arts_guid_t b = latch(1);
    /* Read by the firer after the hook's release store. */
    atomic_store_explicit(&g_event[0], a, memory_order_relaxed);
    atomic_store_explicit(&g_event[1], b, memory_order_relaxed);
    const arts_edt_dep_t dep[3] = {
        {.guid = (arts_guid_t)4, .mode = DB_MODE_SCALAR}};
    arts_guid_t e = arts_edt_create(
        fired_target, 1, &r, 3, dep,
        &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                           .completion_event = (arts_guid_t)paramv[0],
                           .worker = ARTS_HINT_ANY_WORKER});
    arts_event_add_dependence_to_edt(a, e, 1, DB_MODE_SCALAR);
    arts_event_add_dependence_to_edt(b, e, 2, DB_MODE_RO);
  }
}

/* ---- label -------------------------------------------------------------- */

static void occupant(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  want_word(depv, 0, 10u);
  want_word(depv, 1, 14u);
}

static void next_generation(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  want_byte(depv, 0, BYTE(1));
  want_word(depv, 1, 12u);
}

static void run_label(unsigned int home) {
  const unsigned int self = arts_get_current_rank();
  arts_guid_t done = ends_after(2, self, 0, 0);
  arts_guid_t b = block(BYTE(1));
  const arts_edt_hint_t h = {.guid = arts_guid_reserve(ARTS_GUID_EDT, home),
                             .completion_event = done,
                             .worker = ARTS_HINT_ANY_WORKER};
  const arts_edt_dep_t first[2] = {
      {.guid = (arts_guid_t)10, .mode = DB_MODE_SCALAR},
      {.mode = DB_MODE_NULL}};
  const arts_edt_dep_t second[2] = {
      {.guid = b, .mode = DB_MODE_RO},
      {.guid = (arts_guid_t)12, .mode = DB_MODE_SCALAR}};
  (void)arts_edt_create(occupant, 0, NULL, 2, first, &h);
  (void)arts_edt_create(next_generation, 0, NULL, 2, second, &h);
  arts_edt_satisfy_slot(h.guid, 1, (arts_guid_t)14, DB_MODE_SCALAR);
}

/* ---- third -------------------------------------------------------------- */

static void third_satisfier(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 1, (arts_guid_t)6,
                        DB_MODE_SCALAR);
}

/* On the EDT's home, until the satisfy is parked there: nothing drains the
 * GUID's slot before the create, which waits for this EDT. */
static void third_watch(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t deadline = now_ns() + WAIT_NS;
  while (arts_ooo_debug_parked((arts_guid_t)paramv[0], OOO_EDT_SATISFY_SLOT,
                               MSG_COUNT) != 1u) {
    if (now_ns() > deadline) {
      fail("the third rank's satisfy did not park");
      return;
    }
    sched_yield();
  }
}

/* paramv: the GUID, the home, the end's latch */
static void third_creator(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  counted_create(0, 3, (arts_guid_t)paramv[0], (unsigned int)paramv[1],
                 (arts_guid_t)paramv[2]);
}

static void run_third(unsigned int home) {
  if (home < 2u) {
    fail("needs three ranks");
    arts_shutdown();
    return;
  }
  const uint64_t pv[3] = {(uint64_t)arts_guid_reserve(ARTS_GUID_EDT, home),
                          home, (uint64_t)ends_after(1, home, SETTLE_NS, 1)};
  arts_guid_t parked = latch(1);
  creator_after(third_creator, 3, pv, NULL_GUID, parked, NULL_GUID);
  (void)arts_edt_create(third_watch, 1, pv, 0, NULL,
                        &(arts_edt_hint_t){.rank = home,
                                           .completion_event = parked,
                                           .worker = ARTS_HINT_ANY_WORKER});
  (void)arts_edt_create(
      third_satisfier, 1, pv, 0, NULL,
      &(arts_edt_hint_t){.rank = 1u, .worker = ARTS_HINT_ANY_WORKER});
}

/* ---- queued ------------------------------------------------------------- */

/* On rank 0, its create body held on the rank's one progress thread. */
static void stopper(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static void stopper_creator(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)arts_edt_create(
      stopper, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
}

static void old_reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  want_byte(depv, 0, BYTE(4));
}

/* paramv: whether it runs on the creator's rank, whose release cannot be
 * answered before the creator raised g_ran */
static void new_reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (paramv[0] != 0u && !atomic_load_explicit(&g_ran, memory_order_acquire)) {
    fail("an EDT ran before its creator's open release was answered");
  }
  want_byte(depv, 0, BYTE(5));
  want_word(depv, 1, 12u);
  want_word(depv, 2, 101u);
}

/* depv[1]: the block another rank has read, for writing */
static void queued_creator(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const unsigned int last = arts_get_total_ranks() - 1u;
  const arts_guid_t b = depv[1].guid;
  (void)arts_edt_create(
      stopper_creator, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = last, .worker = ARTS_HINT_ANY_WORKER});
  (void)wait_installed();
  memset(depv[1].ptr, BYTE(5), 256u);
  arts_db_release(b);
  const arts_guid_t event = latch(1);
  arts_edt_dep_t dep[3] = {{.guid = b, .mode = DB_MODE_RO},
                           {.guid = (arts_guid_t)12, .mode = DB_MODE_SCALAR},
                           {.mode = DB_MODE_NULL}};
  arts_edt_hint_t h = {.rank = arts_get_current_rank(),
                       .completion_event = (arts_guid_t)paramv[0],
                       .worker = ARTS_HINT_ANY_WORKER};
  uint64_t own = 1u;
  arts_guid_t here = arts_edt_create(new_reader, 1, &own, 3, dep, &h);
  h.rank = last;
  own = 0u;
  arts_guid_t there = arts_edt_create(new_reader, 1, &own, 3, dep, &h);
  for (uint32_t i = 0; i < 3u; i++) {
    dep[i].mode = NO_MODE;
  }
  arts_event_add_dependence_to_edt(event, here, 2, DB_MODE_SCALAR);
  arts_event_add_dependence_to_edt(event, there, 2, DB_MODE_SCALAR);
  arts_event_satisfy(event, (arts_guid_t)101);
  arts_shared_ptr_t e = arts_route_table_lookup_edt(here);
  if (arts_shared_get(e) != NULL) {
    fail("a create did not wait for its creator's open release");
  }
  arts_shared_release(&e);
  e = arts_route_table_lookup_event(event);
  const struct arts_event_s *ev =
      (const struct arts_event_s *)arts_shared_get(e);
  if (ev == NULL || atomic_load_explicit(&ev->simple.deps_stack.head,
                                         memory_order_acquire) != NULL) {
    fail("a registration did not wait for its creator's open release");
  }
  arts_shared_release(&e);
  atomic_store_explicit(&g_ran, true, memory_order_release);
  atomic_store_explicit(&g_go, true, memory_order_release);
}

static void run_queued(void) {
  const unsigned int last = arts_get_total_ranks() - 1u;
  if (last == 0u) {
    fail("needs two ranks");
    arts_shutdown();
    return;
  }
  const uint64_t done = (uint64_t)ends_after(2, arts_get_current_rank(), 0, 0);
  const arts_edt_dep_t dep = {.guid = block(BYTE(4)), .mode = DB_MODE_RO};
  arts_guid_t read = latch(1);
  creator_after(queued_creator, 1, &done, dep.guid, read, NULL_GUID);
  (void)arts_edt_create(old_reader, 0, NULL, 1, &dep,
                        &(arts_edt_hint_t){.rank = last,
                                           .completion_event = read,
                                           .worker = ARTS_HINT_ANY_WORKER});
}

/* ---- verdict ------------------------------------------------------------ */

static void verdict_reader(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  want_byte(depv, 0, BYTE(6));
  if (arts_edt_dep_acquire(0).kind != (arts_acquire_kind_t)paramv[0]) {
    fail("a given block's verdict is not that of its acquisition");
  }
  if (arts_edt_dep_acquire(1).kind != ARTS_ACQUIRE_UNKNOWN) {
    fail("a given slot with no block has a verdict");
  }
}

static void run_verdict(void) {
  const unsigned int self = arts_get_current_rank();
  const unsigned int last = arts_get_total_ranks() - 1u;
  arts_guid_t done = ends_after(2, self, 0, 0);
  const arts_edt_dep_t dep[2] = {{.guid = block(BYTE(6)), .mode = DB_MODE_RO},
                                 {.guid = NULL_GUID, .mode = DB_MODE_SCALAR}};
  for (unsigned int i = 0; i < 2u; i++) {
    const unsigned int rank = i == 0u ? self : last;
    const uint64_t want =
        rank == self ? ARTS_ACQUIRE_LOCAL : ARTS_ACQUIRE_REMOTE;
    (void)arts_edt_create(verdict_reader, 1, &want, 2, dep,
                          &(arts_edt_hint_t){.rank = rank,
                                             .completion_event = done,
                                             .worker = ARTS_HINT_ANY_WORKER});
  }
}

/* ------------------------------------------------------------------------- */

/* A helper that holds a worker of `rank`, seen running before `creator`. */
static void with_helper(arts_edt_t helper, unsigned int rank, uint64_t extra,
                        arts_edt_t creator, uint64_t p1, arts_guid_t db,
                        arts_guid_t done) {
  arts_guid_t started = latch(1);
  const uint64_t pv[2] = {(uint64_t)done, p1};
  creator_after(creator, 2, pv, db, started, NULL_GUID);
  const uint64_t hv[2] = {(uint64_t)started, extra};
  (void)arts_edt_create(
      helper, 2, hv, 0, NULL,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int self = arts_get_current_rank();
  const unsigned int home = arts_get_total_ranks() - 1u;
  if (strcmp(g_mode, "overwrite") == 0) {
    with_helper(overwrite_helper, self, 0, overwrite_creator, 0, block(0),
                ends_after(1, self, 0, 0));
  } else if (strcmp(g_mode, "parked") == 0) {
    run_parked(home);
  } else if (strcmp(g_mode, "thief") == 0) {
    with_helper(thief, home, 0, thief_creator, home, NULL_GUID,
                ends_after((int32_t)ROUNDS, home, SETTLE_NS, ROUNDS));
  } else if (strcmp(g_mode, "fired") == 0) {
    with_helper(firer, self, (uint64_t)block(BYTE(3)), fired_creator, 0,
                NULL_GUID,
                ends_after((int32_t)ROUNDS, self, SETTLE_NS, ROUNDS));
  } else if (strcmp(g_mode, "label") == 0) {
    run_label(home);
  } else if (strcmp(g_mode, "queued") == 0) {
    run_queued();
  } else if (strcmp(g_mode, "verdict") == 0) {
    run_verdict();
  } else if (strcmp(g_mode, "third") == 0) {
    run_third(home);
  } else if (strcmp(g_mode, "message") == 0) {
    const uint32_t n = (uint32_t)(ARTS_NET_MSG_MAX / sizeof(arts_edt_dep_t));
    arts_edt_dep_t *dep = (arts_edt_dep_t *)calloc(n, sizeof(*dep));
    for (uint32_t i = 0; i < n; i++) {
      dep[i].mode = DB_MODE_SCALAR;
    }
    (void)arts_edt_create(
        stopper, 0, NULL, n, dep,
        &(arts_edt_hint_t){.rank = home, .worker = ARTS_HINT_ANY_WORKER});
    fail("an EDT past the message bound was created");
    free(dep);
    arts_shutdown();
  } else {
    /* 24 bytes a slot: one slot past 2^32 bytes. */
    (void)arts_edt_create(
        stopper, 0, NULL, (uint32_t)(UINT32_MAX / sizeof(arts_edt_dep_t)) + 1u,
        NULL, &(arts_edt_hint_t){.rank = self, .worker = ARTS_HINT_ANY_WORKER});
    fail("an EDT past the size bound was created");
    arts_shutdown();
  }
}

int main(int argc, char **argv) {
  g_mode = argc > 1 ? argv[1] : "?";
  g_held_fn = strcmp(g_mode, "overwrite") == 0 ? overwriter
              : strcmp(g_mode, "thief") == 0   ? counted
              : strcmp(g_mode, "fired") == 0   ? fired_target
              : strcmp(g_mode, "queued") == 0  ? stopper
                                               : NULL;
  arts_edt_installed_hook = installed_hook;
  return arts_rt(argc, argv);
}
