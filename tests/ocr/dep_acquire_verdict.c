/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* dep_acquire_verdict — arts_edt_dep_acquire answers for each slot of the
 * running EDT with the verdict the acquire census counted the slot's
 * acquisition with.
 *
 * Usage: dep_acquire_verdict <census|none>
 *   census  the runtime keeps verdicts and waits: the answers below
 *   none    the runtime keeps neither: every answer is ARTS_ACQUIRE_UNKNOWN
 *           and 0
 *
 * One block B, homed on rank 0 and created there with the hold, which
 * main_edt releases.  Then, each step ordered after the release of the one
 * before:
 *   home    on rank 0: a read of B.  Rank 0 is B's home and holds its write
 *           right and its bytes, so the acquisition is a local hit.
 *   local   on rank 0: slot 0 names B for writing, slot 1 names it again for
 *           reading (the same acquisition), slot 2 is NULL_GUID and slot 3 a
 *           value, both in DB_MODE_SCALAR; a local hit again.  Slots 2 and 3,
 *           the slot of the step before and a slot past the last have no
 *           verdict.
 *   reader  on rank 1, with a second rank: rank 1 has never held B, so its
 *           copy comes from another rank.
 *   writer  on rank 1, with a second rank: B's write right has to move to
 *           rank 1.
 *   end     on rank 0: destroys B and ends the run.
 * The verdicts are the same under every validity, retention and read source:
 * the first two steps run on the home, which is also the creator, and each of
 * the other two needs what rank 1 cannot hold yet.  The registration's record
 * check holds the census counters of both ranks to the same acquisitions.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define B_BYTES 256u

static void fail(const char *step, uint32_t slot, arts_dep_acquire_t got,
                 arts_acquire_kind_t want) {
  arts_printf("FAIL: dep_acquire_verdict: %s slot %u is kind %u after %llu "
              "ns, want kind %u\n",
              step, slot, (unsigned)got.kind, (unsigned long long)got.wait_ns,
              (unsigned)want);
  arts_test_fail();
}

/* A slot with no verdict answers nothing at all. */
static void expect_unknown(const char *step, uint32_t slot) {
  arts_dep_acquire_t got = arts_edt_dep_acquire(slot);
  if (got.kind != ARTS_ACQUIRE_UNKNOWN || got.wait_ns != 0u) {
    fail(step, slot, got, ARTS_ACQUIRE_UNKNOWN);
  }
}

/* A slot that acquired its block answers `want` where the runtime keeps
 * verdicts; a wait that crossed ranks is never zero. */
static arts_dep_acquire_t expect(const char *step, uint32_t slot, bool census,
                                 arts_acquire_kind_t want) {
  if (!census) {
    expect_unknown(step, slot);
    return (arts_dep_acquire_t){.kind = ARTS_ACQUIRE_UNKNOWN};
  }
  arts_dep_acquire_t got = arts_edt_dep_acquire(slot);
  if (got.kind != want || (want == ARTS_ACQUIRE_REMOTE && got.wait_ns == 0u)) {
    fail(step, slot, got, want);
  }
  return got;
}

/* paramv: whether the runtime keeps verdicts */
static void local_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  bool census = paramv[0] != 0u;
  if (depv[0].ptr == NULL) {
    arts_printf("FAIL: dep_acquire_verdict: local got no storage\n");
    arts_test_fail();
  } else {
    memset(depv[0].ptr, 0x3c, B_BYTES);
  }
  arts_dep_acquire_t owner = expect("local", 0, census, ARTS_ACQUIRE_LOCAL);
  arts_dep_acquire_t alias = expect("local", 1, census, ARTS_ACQUIRE_LOCAL);
  if (alias.wait_ns != owner.wait_ns) {
    fail("local (the second slot of one acquisition)", 1, alias, owner.kind);
  }
  expect_unknown("local", 2);
  expect_unknown("local", 3);
  expect_unknown("local", 4);
  expect_unknown("local", depc);
  expect_unknown("local", UINT32_MAX);
}

/* paramv: whether the runtime keeps verdicts, the verdict wanted; slot 0 the
 * block, slot 1 the step before when there is one */
static void one_slot_step(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  arts_acquire_kind_t want = (arts_acquire_kind_t)paramv[1];
  bool write = depv[0].mode == DB_MODE_RW;
  const char *step = want == ARTS_ACQUIRE_LOCAL ? "home"
                     : write                    ? "writer"
                                                : "reader";
  if (depv[0].ptr == NULL) {
    arts_printf("FAIL: dep_acquire_verdict: %s got no storage\n", step);
    arts_test_fail();
  } else if (write) {
    memset(depv[0].ptr, 0x5a, B_BYTES);
  }
  (void)expect(step, 0, paramv[0] != 0u, want);
  if (depc > 1u) {
    expect_unknown(step, 1);
  }
}

/* paramv: the block */
static void end_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
  if (arts_test_status() == 0) {
    arts_printf("PASS: dep_acquire_verdict\n");
  }
  arts_shutdown();
}

static arts_guid_t latch(void) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  return arts_event_create(&h);
}

static arts_guid_t step_on(arts_edt_t fn, unsigned int rank, uint64_t p0,
                           uint64_t p1, uint32_t depc, arts_guid_t done) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = 0; /* the verdict wanted is that of this rank's acquisition */
  h.completion_event = done;
  uint64_t pv[2] = {p0, p1};
  return arts_edt_create(fn, 2, pv, depc, NULL, &h);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  const char *const *argv = (const char *const *)paramv[1];
  bool census = argc == 2 && strcmp(argv[1], "census") == 0;
  if (!census && !(argc == 2 && strcmp(argv[1], "none") == 0)) {
    arts_printf("FAIL: dep_acquire_verdict: usage: <census|none>\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  /* A slot index answers nothing for an EDT that has no slot. */
  expect_unknown("main", 0);

  arts_db_hint_t home0 = {.rank = 0u};
  void *p = NULL;
  arts_guid_t b =
      arts_db_create(&p, B_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
  memset(p, 0, B_BYTES);
  arts_db_release(b);

  arts_guid_t done = latch();
  arts_guid_t e =
      step_on(one_slot_step, 0u, census, ARTS_ACQUIRE_LOCAL, 1, done);
  arts_add_dependence(b, e, 0, DB_MODE_RO);

  arts_guid_t next = latch();
  e = step_on(local_step, 0u, census, 0u, 5, next);
  arts_add_dependence(b, e, 0, DB_MODE_RW);
  arts_add_dependence(b, e, 1, DB_MODE_RO);
  arts_add_dependence(NULL_GUID, e, 2, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)42, e, 3, DB_MODE_SCALAR);
  arts_add_dependence(done, e, 4, DB_MODE_SCALAR);
  done = next;

  if (arts_get_total_ranks() > 1u) {
    static const arts_db_access_mode_t mode_of[2] = {DB_MODE_RO, DB_MODE_RW};
    for (unsigned int s = 0; s < 2u; s++) {
      next = latch();
      e = step_on(one_slot_step, 1u, census, ARTS_ACQUIRE_REMOTE, 2, next);
      arts_add_dependence(b, e, 0, mode_of[s]);
      arts_add_dependence(done, e, 1, DB_MODE_SCALAR);
      done = next;
    }
  }

  e = step_on(end_step, 0u, (uint64_t)b, 0u, 1, NULL_GUID);
  arts_add_dependence(done, e, 0, DB_MODE_SCALAR);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
