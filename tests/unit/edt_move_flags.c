/* SPDX-License-Identifier: Apache-2.0
 *
 * What an EDT's create writes into it from its hint: the byte that says
 * whether it may change its rank, and the id.
 *
 * Usage: edt_move_flags <on|off|refuse> <ranks>
 *        (the value of the key edt_steal; the run's ranks, 1 or 2)
 *
 * With the key set, on two ranks:
 *   - main_edt is pinned and marked as the main one;
 *   - an EDT that names no worker carries nothing on its creator's rank,
 *     whether it names that rank or none;
 *   - one that names a worker, and one created under a reserved GUID, are
 *     pinned;
 *   - one created for another rank is marked as come from away, and is pinned
 *     as well when it names a worker.
 * With the key unset, or on one rank, every EDT carries nothing; one rank has
 * no creation for another rank.  With the key either way an EDT holds the id
 * its hint gave, on its creator's rank and on another, and 0 without one.  A
 * reserved GUID names the rank, so a worker goes with it whatever the hint's
 * rank holds.
 *
 * With `refuse`, a creation that names a worker and no rank ends the run.
 *
 * The run must place no hintless EDT on another rank
 * (nohint_edt_spread_depth=0).
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/edt_context.h"
#include "arts/edt_steal.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void fail(const char *who, unsigned int want, unsigned int has) {
  arts_printf("FAIL: edt_move_flags: %s on rank %u carries %#x, want %#x\n",
              who, arts_get_current_rank(), has, want);
  arts_test_fail();
}

static void judge(const char *who, uint64_t want) {
  if (arts_current_edt->move != want) {
    fail(who, (unsigned int)want, arts_current_edt->move);
  }
}

static const char *const child_names[] = {
    "a child with no hint",
    "a child that names a worker",
    "a child under a reserved GUID",
    "a child of another rank",
    "a child of another rank that names a worker",
    "a child of the current rank",
    "a child of its rank by number",
    "a child of any rank",
    "a child with a worker under a reserved GUID and no rank"};

/* The id a child of this number is given; the child with no hint has none. */
static uint32_t id_of(uint64_t which) {
  return which == 0 ? 0u : UINT32_MAX - (uint32_t)which;
}

/* paramv: which child, its byte, the latch it counts down */
static void child(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge(child_names[paramv[0]], paramv[1]);
  if (arts_current_edt->id != id_of(paramv[0])) {
    fail(child_names[paramv[0]], id_of(paramv[0]), arts_current_edt->id);
  }
  arts_event_satisfy_slot((arts_guid_t)paramv[2], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

/* paramv: whether the key is set, the run's ranks */
static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_move_flags %s %u\n", paramv[0] != 0 ? "on" : "off",
                (unsigned int)paramv[1]);
  }
  arts_shutdown();
}

static void create_child(uint64_t which, uint64_t byte, arts_guid_t done,
                         const arts_edt_hint_t *hint) {
  const uint64_t p[3] = {which, byte, (uint64_t)done};
  arts_edt_hint_t h;
  if (hint != NULL) {
    h = *hint;
    h.id = id_of(which);
    hint = &h;
  }
  (void)arts_edt_create(child, 3, p, 0, NULL, hint);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  char **argv = (char **)paramv[1];
  const unsigned int ranks = arts_get_total_ranks();
  if (paramv[0] != 3 || ranks > 2 || strtoul(argv[2], NULL, 10) != ranks) {
    arts_printf("FAIL: edt_move_flags: usage, or %u rank(s) not as named\n",
                ranks);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (strcmp(argv[1], "refuse") == 0) {
    arts_edt_hint_t nowhere = ARTS_EDT_HINT_DEFAULTS;
    nowhere.rank = ARTS_HINT_ANY_RANK;
    nowhere.worker = 0u;
    create_child(0, 0u, NULL_GUID, &nowhere);
    arts_printf("FAIL: edt_move_flags: a worker with no rank was accepted\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  const bool on = strcmp(argv[1], "on") == 0;
  const bool moves = on && ranks > 1;
  const unsigned int pinned = moves ? ARTS_EDT_MOVE_PINNED : 0u;
  const unsigned int away = moves ? ARTS_EDT_MOVE_FROM_AWAY : 0u;
  judge("main_edt", moves ? ARTS_EDT_MOVE_PINNED | ARTS_EDT_MOVE_MAIN : 0u);

  const int32_t children = ranks > 1 ? 9 : 7;
  const arts_event_hint_t latch = ARTS_EVENT_HINT_LATCH(children);
  const arts_guid_t done = arts_event_create(&latch);
  const uint64_t said[2] = {on ? 1u : 0u, ranks};
  const arts_edt_hint_t plain = ARTS_EDT_HINT_DEFAULTS;
  const arts_guid_t last = arts_edt_create(end, 2, said, 1, NULL, &plain);
  arts_add_dependence(done, last, 0, DB_MODE_SCALAR);

  create_child(0, 0u, done, NULL);

  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.worker = 0u;
  create_child(1, pinned, done, &h);

  h = ARTS_EDT_HINT_DEFAULTS;
  h.guid = arts_guid_reserve(ARTS_GUID_EDT, ARTS_HINT_CURRENT_RANK);
  create_child(2, pinned, done, &h);

  h = ARTS_EDT_HINT_DEFAULTS;
  create_child(5, 0u, done, &h);
  h.rank = arts_get_current_rank();
  create_child(6, 0u, done, &h);
  h.rank = ARTS_HINT_ANY_RANK;
  create_child(7, 0u, done, &h);
  h.worker = 0u;
  h.guid = arts_guid_reserve(ARTS_GUID_EDT, ARTS_HINT_CURRENT_RANK);
  create_child(8, pinned, done, &h);

  if (ranks == 1) {
    return;
  }

  h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 1u - arts_get_current_rank();
  create_child(3, away, done, &h);

  h.worker = 0u;
  create_child(4, pinned | away, done, &h);
}

#ifdef ARTS_DEBUG_INJECTION
/* A rank with no EDT would ask for some. */
static bool never_asks(unsigned int *victim, unsigned int *want) {
  (void)victim;
  (void)want;
  return false;
}
#endif

int main(int argc, char **argv) {
#ifdef ARTS_DEBUG_INJECTION
  arts_steal_ask_hook = never_asks;
#endif
  return arts_rt(argc, argv);
}
