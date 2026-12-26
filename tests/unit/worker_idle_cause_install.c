/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* worker_idle_cause_install — an acquisition parked at its block's home until
 * the block's create arrives there is a wait on that rank: the idle span its
 * EDT ends is in TIME_WORKER_IDLE_ACQUIRE_LOCAL.  And of several acquisitions
 * the last one resolved decides.  Which slot is last is forced (below); which
 * threads resolve the slots is not: with one progress thread it resolves them
 * all, with two either may take any.
 *
 * Run with ARTS_DB_CREATE_HOLD=1 on two ranks.  Rank 0 is measured: an EDT
 * there makes mark 1, and its completion starts an EDT on rank 1, which makes
 * four blocks: P and Q homed on rank 0 with no hold, whose MSG_DB_CREATEs stay
 * held at rank 1, and R and S homed on rank 1, R released and S still held for
 * writing.  It creates the probes, EDTs on rank 0 that owe no satisfaction:
 *   read        P, for reading
 *   write       Q, for writing, on the serialized walk of every cell that has
 *               one, which the read is on under EXCL alone
 *   local_last  R and P, for reading.  R comes from rank 1 at once and P waits
 *               for its create, but under EXCL, whose walk takes the blocks in
 *               the names' order and asks for R only once it has P
 *   far_last    P, for reading, and S, for writing, which rank 1 releases
 *               only after P's create went out.  Not under FLUSH, where no
 *               acquisition waits for a writer
 * After HOLD_NS rank 1 opens the hold, and the installs run the parked
 * acquires again on their blocks, whose write right the home holds; after
 * HOLD_NS more it releases S.  Each probe checks the cause its EDT was given
 * and waits in its body for the last one, which makes mark 2, so between the
 * marks one idle span a probe ends, each about as long as the hold or longer.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/edt_context.h"
#include "arts/idle_cause.h"
#include "arts/runtime_types.h"
#include "arts/transport/net.h"

#define HOLD_NS 200000000ull
#define B_BYTES 4096u

#ifdef ARTS_VALIDITY_EXCL
#define LOCAL_LAST ARTS_IDLE_ACQUIRE_REMOTE
#else
#define LOCAL_LAST ARTS_IDLE_ACQUIRE_LOCAL
#endif
#ifdef ARTS_VALIDITY_FLUSH
#define PROBES 3u
#else
#define PROBES 4u
#endif

static _Atomic(unsigned int) g_in;
static _Atomic(unsigned int) g_marked;

static void hold(uint64_t ns) {
  const uint64_t until = arts_get_time_stamp() + ns;
  while (arts_get_time_stamp() < until) {
  }
}

/* paramv: the cause its EDT is to have */
static void probe(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  for (uint32_t s = 0; s < depc; s++) {
    if (depv[s].ptr == NULL) {
      arts_printf("FAIL: worker_idle_cause_install: slot %u has no block\n", s);
      arts_test_fail();
    }
  }
#if ARTS_IDLE_CAUSED
  if (arts_current_edt->idle_cause != paramv[0]) {
    arts_printf("FAIL: worker_idle_cause_install: a probe of %u slot(s) in "
                "mode %u has cause %u, not %u\n",
                depc, (unsigned int)depv[depc - 1u].mode,
                (unsigned int)arts_current_edt->idle_cause,
                (unsigned int)paramv[0]);
    arts_test_fail();
  }
#else
  (void)paramv;
#endif
  if (atomic_fetch_add_explicit(&g_in, 1u, memory_order_acq_rel) ==
      PROBES - 1u) {
    arts_counter_mark(2u);
    atomic_store_explicit(&g_marked, 1u, memory_order_release);
  }
  while (atomic_load_explicit(&g_marked, memory_order_acquire) == 0u) {
  }
}

static arts_guid_t block(unsigned int home, uint32_t flags) {
  void *p = NULL;
  arts_db_hint_t h = {.rank = home};
  arts_guid_t g = arts_db_create(&p, B_BYTES, ARTS_DB, flags, &h);
  if (flags == ARTS_DB_PROP_NONE) {
    memset(p, 1, B_BYTES);
  }
  return g;
}

/* On rank 1.  paramv: the end's latch */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_guid_t p = block(0u, ARTS_DB_PROP_NO_ACQUIRE);
  const arts_guid_t q = block(0u, ARTS_DB_PROP_NO_ACQUIRE);
  const arts_guid_t r = block(1u, ARTS_DB_PROP_NONE);
  const arts_guid_t s = block(1u, ARTS_DB_PROP_NONE);
  arts_db_release(r);
  const arts_edt_dep_t slots[4][2] = {
      {{.guid = p, .mode = DB_MODE_RO}},
      {{.guid = q, .mode = DB_MODE_RW}},
      {{.guid = r, .mode = DB_MODE_RO}, {.guid = p, .mode = DB_MODE_RO}},
      {{.guid = p, .mode = DB_MODE_RO}, {.guid = s, .mode = DB_MODE_RW}}};
  const uint64_t cause[4] = {ARTS_IDLE_ACQUIRE_LOCAL, ARTS_IDLE_ACQUIRE_LOCAL,
                             LOCAL_LAST, ARTS_IDLE_ACQUIRE_REMOTE};
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.completion_event = (arts_guid_t)paramv[0];
  for (unsigned int i = 0; i < PROBES; i++) {
    (void)arts_edt_create(probe, 1, &cause[i], i < 2u ? 1u : 2u, slots[i], &h);
  }
  hold(HOLD_NS);
  if (arts_net_db_creates_held() != 2u) {
    arts_printf("FAIL: worker_idle_cause_install: %lu creates held, not 2\n",
                (unsigned long)arts_net_db_creates_held());
    arts_test_fail();
  }
  arts_net_db_create_hold_open();
  hold(HOLD_NS);
  arts_db_release(s);
}

static void first_mark(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_counter_mark(1u);
}

static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: worker_idle_cause_install\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_event_hint_t all = ARTS_EVENT_HINT_LATCH(PROBES + 1);
  arts_event_hint_t one = ARTS_EVENT_HINT_LATCH(1);
  const arts_guid_t done = arts_event_create(&all);
  const arts_guid_t marked = arts_event_create(&one);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  arts_add_dependence(done, arts_edt_create(end, 0, NULL, 1, NULL, &h), 0,
                      DB_MODE_SCALAR);
  const uint64_t pv = (uint64_t)done;
  h.rank = 1u;
  h.completion_event = done;
  arts_add_dependence(marked, arts_edt_create(creator, 1, &pv, 1, NULL, &h), 0,
                      DB_MODE_SCALAR);
  h.rank = 0u;
  h.completion_event = marked;
  (void)arts_edt_create(first_mark, 0, NULL, 0, NULL, &h);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
