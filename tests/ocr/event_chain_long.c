/* SPDX-License-Identifier: Apache-2.0
 *
 * A chain of events linked by event-to-event dependences is delivered with a
 * bounded stack, whatever its length.  Every mode but `order` makes one
 * delivery reach the end of LINKS links: with a stack level per link, the
 * thread that delivers it runs off its stack.
 *
 * The chain lives on the last rank, where an EDT builds it; its head is
 * triggered from rank 0 once the builder completed, so with several ranks the
 * home's progress thread delivers it.  Every link but the head already holds
 * all it waits for but its predecessor's delivery.
 *   simple   latches of count 2 that destroy themselves at their fire
 *   channel  channels, each with one waiting dependence
 *   mixed    a latch and a channel in turn
 *   late     latches whose head has fired, with nothing registered on it: the
 *            trigger registers the second link on it
 *   wide     LINKS rows of WIDTH latches, each latch waiting for the whole row
 *            before it, so that a delivery finds others still to be made
 *   group    LINKS task groups, each opened inside the one before and waited
 *            for by it; the innermost member runs once every other completed
 *   order    ROUNDS words satisfied one after another on the head of a chain
 *            of channels reach the dependents of its last one in that order
 *
 * The end runs on rank 0 from the chain's last event, and the run leaves
 * nothing undone.  A chain that is cut short leaves the run waiting until the
 * test's timeout.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <string.h>

#define LINKS 50000u
#define WIDTH 2u
#define ORDER_LINKS 1000u
#define ROUNDS 8u
#define WORD(g) ((arts_guid_t)(0x2000u + 2u * (g)))

enum mode { SIMPLE, CHANNEL, MIXED, LATE, WIDE, GROUP, ORDER, MODES };
static const char *const mode_names[MODES] = {
    "simple", "channel", "mixed", "late", "wide", "group", "order"};

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

/* Rank 0, from the chain's last event: paramv the mode. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  if (paramv[0] == ORDER) {
    for (uint32_t g = 0; g < depc; g++) {
      if (depv[g].guid != WORD(g)) {
        arts_printf("FAIL: event_chain_long order: dependent %u got %lu, want "
                    "%lu\n",
                    g, (unsigned long)depv[g].guid, (unsigned long)WORD(g));
        arts_test_fail();
      }
    }
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: event_chain_long %s\n", mode_names[paramv[0]]);
  }
  arts_shutdown();
}

static bool is_channel(enum mode m, uint32_t k) {
  return m == CHANNEL || m == ORDER || (m == MIXED && k % 2u == 1u);
}

/* The chain's home: paramv the mode, the head's GUID, the finish's and the
 * trigger's. */
static void build(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  enum mode m = (enum mode)paramv[0];
  arts_guid_t prev = (arts_guid_t)paramv[1];
  arts_guid_t last = (arts_guid_t)paramv[2];
  uint32_t links = m == ORDER ? ORDER_LINKS : LINKS;
  uint32_t rounds = m == ORDER ? ROUNDS : 1u;
  for (uint32_t k = 0; k < links; k++) {
    arts_event_hint_t latch = ARTS_EVENT_HINT_LATCH(k == 0 ? 1 : 2);
    arts_event_hint_t channel = ARTS_EVENT_HINT_CHANNEL;
    arts_event_hint_t h = is_channel(m, k) ? channel : latch;
    h.auto_destroy = m == SIMPLE;
    h.guid = k == 0 ? prev : NULL_GUID;
    arts_guid_t e = arts_event_create(&h);
    if (k > 0) {
      if (m == LATE && k == 1u) {
        /* The trigger's registration is the one link left out. */
        arts_event_satisfy_slot(prev, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
        arts_edt_satisfy_slot((arts_guid_t)paramv[3], 0, e, DB_MODE_SCALAR);
      } else {
        for (uint32_t g = 0; g < rounds; g++) {
          arts_event_add_dependence_to_event(prev, e,
                                             ARTS_EVENT_LATCH_DECR_SLOT);
        }
      }
      if (!is_channel(m, k)) {
        arts_event_satisfy_slot(e, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
      }
    }
    prev = e;
  }
  for (uint32_t g = 0; g < rounds; g++) {
    arts_event_add_dependence_to_edt(prev, last, g, DB_MODE_SCALAR);
  }
}

/* As build, rows of latches: the head feeds the first row, the last row
 * feeds one latch. */
static void build_wide(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  h.guid = (arts_guid_t)paramv[1];
  arts_guid_t before[WIDTH] = {arts_event_create(&h)};
  uint32_t feeders = 1;
  for (uint32_t r = 0; r <= LINKS; r++) {
    uint32_t width = r < LINKS ? WIDTH : 1u;
    arts_guid_t row[WIDTH];
    for (uint32_t i = 0; i < width; i++) {
      arts_event_hint_t latch = ARTS_EVENT_HINT_LATCH(feeders);
      row[i] = arts_event_create(&latch);
      for (uint32_t f = 0; f < feeders; f++) {
        arts_event_add_dependence_to_event(before[f], row[i],
                                           ARTS_EVENT_LATCH_DECR_SLOT);
      }
    }
    for (uint32_t i = 0; i < width; i++) {
      before[i] = row[i];
    }
    feeders = width;
  }
  arts_event_add_dependence_to_edt(before[0], (arts_guid_t)paramv[2], 0,
                                   DB_MODE_SCALAR);
}

/* Rank 0, once the builder completed: paramv the mode and the head's GUID;
 * depv[0] the second link in `late`, depv[1] the builder's completion. */
static void trigger(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t head = (arts_guid_t)paramv[1];
  if (paramv[0] == LATE) {
    arts_event_add_dependence_to_event(head, depv[0].guid,
                                       ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }
  uint32_t rounds = paramv[0] == ORDER ? ROUNDS : 1u;
  for (uint32_t g = 0; g < rounds; g++) {
    arts_event_satisfy_slot(head, WORD(g), ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

/* Opens a group inside its own and creates the next opener in it.  paramv the
 * number of groups open, and a latch every opener counts down at its
 * completion, which the innermost member waits for. */
static void nest(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t next[2] = {paramv[0] + 1u, paramv[1]};
  if (next[0] > LINKS) {
    return;
  }
  arts_guid_t outer = arts_current_group();
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(1);
  lh.auto_destroy = true;
  arts_guid_t inner = arts_event_create(&lh);
  arts_event_satisfy_slot(outer, NULL_GUID, ARTS_EVENT_LATCH_INCR_SLOT);
  arts_event_add_dependence_to_event(inner, outer, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.group = inner;
  if (next[0] < LINKS) {
    h.completion_event = (arts_guid_t)next[1];
    (void)arts_edt_create(nest, 2, next, 0, NULL, &h);
  } else {
    arts_guid_t innermost = arts_edt_create(nest, 2, next, 1, NULL, &h);
    arts_event_add_dependence_to_edt((arts_guid_t)next[1], innermost, 0,
                                     DB_MODE_SCALAR);
  }
  arts_event_satisfy_slot(inner, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)(uintptr_t)paramv[1];
  uint64_t m = 0;
  while (m < MODES && (argc < 2 || strcmp(argv[1], mode_names[m]) != 0)) {
    m++;
  }
  if (m == MODES) {
    arts_printf("FAIL: event_chain_long: no such mode\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_guid_t last =
      edt_on(finish, 0, 1, &m, m == ORDER ? ROUNDS : 1u, NULL_GUID);
  if (m == GROUP) {
    arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(1);
    arts_guid_t outermost = arts_event_create(&lh);
    arts_event_add_dependence_to_edt(outermost, last, 0, DB_MODE_SCALAR);
    arts_event_hint_t openers = ARTS_EVENT_HINT_LATCH(LINKS);
    uint64_t first[2] = {0, (uint64_t)arts_event_create(&openers)};
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.group = outermost;
    h.completion_event = (arts_guid_t)first[1];
    (void)arts_edt_create(nest, 2, first, 0, NULL, &h);
    arts_event_satisfy_slot(outermost, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
    return;
  }
  unsigned int home = arts_get_total_ranks() - 1u;
  uint64_t head = (uint64_t)arts_guid_reserve(ARTS_GUID_EVENT, home);
  uint64_t tv[2] = {m, head};
  arts_guid_t go = edt_on(trigger, 0, 2, tv, 2, NULL_GUID);
  if (m != LATE) {
    arts_edt_satisfy_slot(go, 0, NULL_GUID, DB_MODE_SCALAR);
  }
  arts_guid_t built = arts_event_create(NULL);
  arts_event_add_dependence_to_edt(built, go, 1, DB_MODE_SCALAR);
  uint64_t bv[4] = {m, head, (uint64_t)last, (uint64_t)go};
  (void)edt_on(m == WIDE ? build_wide : build, home, 4, bv, 0, built);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
