/* SPDX-License-Identifier: Apache-2.0
 *
 * On a run of one rank, the creation of an EDT that names no rank does not
 * move the node's rotation over the ranks.
 *
 * main_edt reads the rotation's word, then creates a tree of EDTs with no rank
 * named, each inner one creating FANOUT more, by a NULL hint and by
 * ARTS_HINT_ANY_RANK in turn, so creations are made at every depth below
 * LEVELS and from several workers at once.  Every EDT counts down one latch
 * after its own creations, and the EDT that latch starts finds the word as
 * main_edt read it.  Every body runs on rank 0.
 *
 * The run must have one rank and leave nohint_edt_spread_depth unset, so that
 * every creation here is below the bound.
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/runtime_state.h"

#include <stdatomic.h>
#include <stdint.h>

enum { FANOUT = 4, LEVELS = 7, NODES = 5461 /* 1 + 4 + ... + 4^6 */ };

static void create_node(uint64_t level, unsigned int which, arts_guid_t done);

static void fail(const char *what, uint64_t a, uint64_t b) {
  arts_printf("FAIL: edt_rotation_one_rank: %s (%llu, %llu)\n", what,
              (unsigned long long)a, (unsigned long long)b);
  arts_test_fail();
}

static unsigned int rotation_word(void) {
  return atomic_load_explicit(&arts_node_info.edt_rr_route,
                              memory_order_relaxed);
}

/* paramv: the node's level, the latch it counts down */
static void node(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 0u) {
    fail("a body ran off rank 0", arts_get_current_rank(), 0u);
  }
  if (paramv[0] + 1u < LEVELS) {
    for (unsigned int i = 0; i < FANOUT; i++) {
      create_node(paramv[0] + 1u, i, (arts_guid_t)paramv[1]);
    }
  }
  arts_event_satisfy_slot((arts_guid_t)paramv[1], NULL_GUID,
                          ARTS_EVENT_LATCH_DECR_SLOT);
}

static void create_node(uint64_t level, unsigned int which, arts_guid_t done) {
  const uint64_t p[2] = {level, (uint64_t)done};
  const arts_edt_hint_t any = {.rank = ARTS_HINT_ANY_RANK,
                               .worker = ARTS_HINT_ANY_WORKER};
  (void)arts_edt_create(node, 2, p, 0, NULL, which % 2u == 0u ? NULL : &any);
}

/* paramv: the word as main_edt read it */
static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 0u) {
    fail("the last EDT ran off rank 0", arts_get_current_rank(), 0u);
  }
  if (rotation_word() != (unsigned int)paramv[0]) {
    fail("the rotation moved", paramv[0], rotation_word());
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_rotation_one_rank\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 1u ||
      arts_node_info.nohint_edt_spread_depth <= LEVELS) {
    fail("needs one rank and no spread bound", arts_get_total_ranks(),
         arts_node_info.nohint_edt_spread_depth);
    arts_shutdown();
    return;
  }
  const uint64_t read = rotation_word();

  const arts_event_hint_t latch = ARTS_EVENT_HINT_LATCH(NODES);
  const arts_guid_t done = arts_event_create(&latch);
  const arts_edt_hint_t plain = ARTS_EDT_HINT_DEFAULTS;
  const arts_guid_t last = arts_edt_create(end, 1, &read, 1, NULL, &plain);
  arts_add_dependence(done, last, 0, DB_MODE_SCALAR);

  create_node(0u, 0u, done);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
