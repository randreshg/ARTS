/* SPDX-License-Identifier: Apache-2.0
 *
 * A channel as a counting semaphore: each of its TOKENS satisfies is a permit
 * carrying a distinct word, an acquire is a dependence
 * (arts_event_add_dependence_to_edt), a release is a satisfy with the word the
 * holder got, and a test is a try (arts_event_try_dependence_to_edt), which
 * takes a permit exactly when one is free in arrival order.
 *
 * ACQUIRERS tasks each acquire a permit ACQUIRES times, the next acquire made
 * by the holder's continuation after it released the word it got; TESTERS
 * tasks each try until they have taken a permit TAKES times, releasing what
 * they took and following every answer of NULL_GUID by another try.  The tasks
 * run on ranks that rotate over the run.  The finale then takes every permit
 * with one EDT of TOKENS slots filled by TOKENS dependences, checks that its
 * words are the TOKENS distinct ones, tries once more, which must find no
 * permit, and destroys the channel.
 *
 * Every task is a member of one group, so the finale runs only when each has
 * finished; a permit lost or a try never answered leaves the run waiting until
 * the test's timeout.  The run's end leaves nothing undone, so the test
 * refuses every marker of the teardown's walk.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>

#define TOKENS 3u
#define ACQUIRERS 16u
#define ACQUIRES 8u
#define TESTERS 8u
#define TAKES 4u

/* A permit's word is 1 .. TOKENS; no permit's word is NULL_GUID. */
#define WORD(n) ((arts_guid_t)(n))

enum { S_CHANNEL, S_LEFT, S_COUNT };

/* An EDT of one slot on this rank, for an acquire or a try to deliver to. */
static arts_guid_t take(arts_edt_t fn, uint32_t paramc,
                        const uint64_t *paramv) {
  return arts_edt_create(fn, paramc, paramv, 1, NULL,
                         &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                            .worker = ARTS_HINT_ANY_WORKER});
}

static bool is_permit(const arts_edt_dep_t *d) {
  return d->guid >= WORD(1) && d->guid <= WORD(TOKENS) &&
         d->mode == DB_MODE_SCALAR && d->ptr == NULL;
}

/* A holder's continuation.  paramv = {channel, acquires left including this
 * one}. */
static void acquire_holder(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  if (!is_permit(&depv[0])) {
    arts_printf("FAIL: event_channel_semaphore: an acquire was answered %lu "
                "mode %u\n",
                (unsigned long)depv[0].guid, (unsigned)depv[0].mode);
    arts_test_fail();
    return;
  }
  arts_event_satisfy(channel, depv[0].guid);
  if (paramv[S_LEFT] > 1u) {
    uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], paramv[S_LEFT] - 1u};
    arts_event_add_dependence_to_edt(channel, take(acquire_holder, S_COUNT, pv),
                                     0, DB_MODE_SCALAR);
  }
}

/* An acquirer task: makes its first acquire.  paramv = {channel}. */
static void acquirer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], ACQUIRES};
  arts_event_add_dependence_to_edt((arts_guid_t)paramv[S_CHANNEL],
                                   take(acquire_holder, S_COUNT, pv), 0,
                                   DB_MODE_SCALAR);
}

/* The answer of a try.  paramv = {channel, takes left}. */
static void test_answer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  uint64_t left = paramv[S_LEFT];
  if (depv[0].guid != NULL_GUID) {
    if (!is_permit(&depv[0])) {
      arts_printf("FAIL: event_channel_semaphore: a try took %lu mode %u\n",
                  (unsigned long)depv[0].guid, (unsigned)depv[0].mode);
      arts_test_fail();
      return;
    }
    arts_event_satisfy(channel, depv[0].guid);
    left--;
  }
  if (left > 0u) {
    uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], left};
    arts_event_try_dependence_to_edt(channel, take(test_answer, S_COUNT, pv), 0,
                                     DB_MODE_SCALAR);
  }
}

/* A tester task: makes its first try.  paramv = {channel}. */
static void tester(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], TAKES};
  arts_event_try_dependence_to_edt((arts_guid_t)paramv[S_CHANNEL],
                                   take(test_answer, S_COUNT, pv), 0,
                                   DB_MODE_SCALAR);
}

/* The one try after every permit was taken.  paramv = {channel}. */
static void last_try(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid != NULL_GUID || depv[0].mode != DB_MODE_SCALAR ||
      depv[0].ptr != NULL) {
    arts_printf("FAIL: event_channel_semaphore: a permit beyond the %u: %lu "
                "mode %u\n",
                TOKENS, (unsigned long)depv[0].guid, (unsigned)depv[0].mode);
    arts_test_fail();
  }
  arts_event_destroy((arts_guid_t)paramv[S_CHANNEL]);
  if (arts_test_status() == 0) {
    arts_printf("PASS: event_channel_semaphore\n");
  }
  arts_shutdown();
}

/* Every permit, taken by a dependence each.  paramv = {channel}. */
static void final_take(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int seen = 0;
  for (uint32_t s = 0; s < TOKENS; s++) {
    if (is_permit(&depv[s])) {
      seen |= 1u << (unsigned int)depv[s].guid;
    }
  }
  if (seen != ((1u << (TOKENS + 1u)) - 2u)) {
    arts_printf("FAIL: event_channel_semaphore: the %u permits are %lu, %lu, "
                "%lu, want 1 .. %u each once\n",
                TOKENS, (unsigned long)depv[0].guid,
                (unsigned long)depv[1].guid, (unsigned long)depv[2].guid,
                TOKENS);
    arts_test_fail();
  }
  uint64_t pv[1] = {paramv[S_CHANNEL]};
  arts_guid_t last = take(last_try, 1, pv);
  arts_event_try_dependence_to_edt((arts_guid_t)paramv[S_CHANNEL], last, 0,
                                   DB_MODE_SCALAR);
}

/* Runs once the group fired.  paramv = {channel}. */
static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  arts_guid_t f =
      arts_edt_create(final_take, 1, paramv, TOKENS, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  for (uint32_t s = 0; s < TOKENS; s++) {
    arts_event_add_dependence_to_edt(channel, f, s, DB_MODE_SCALAR);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int ranks = arts_get_total_ranks();
  unsigned int self = arts_get_current_rank();
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);

  arts_event_hint_t ch = ARTS_EVENT_HINT_CHANNEL;
  ch.rank = self;
  arts_guid_t channel = arts_event_create(&ch);
  for (unsigned int k = 1; k <= TOKENS; k++) {
    arts_event_satisfy(channel, WORD(k));
  }

  uint64_t pv[1] = {(uint64_t)channel};
  for (unsigned int i = 0; i < ACQUIRERS; i++) {
    (void)arts_edt_create(acquirer, 1, pv, 0, NULL,
                          &(arts_edt_hint_t){.rank = i % ranks,
                                             .group = group,
                                             .worker = ARTS_HINT_ANY_WORKER});
  }
  for (unsigned int j = 0; j < TESTERS; j++) {
    (void)arts_edt_create(tester, 1, pv, 0, NULL,
                          &(arts_edt_hint_t){.rank = j % ranks,
                                             .group = group,
                                             .worker = ARTS_HINT_ANY_WORKER});
  }

  arts_guid_t f = arts_edt_create(
      finale, 1, pv, 1, NULL,
      &(arts_edt_hint_t){.rank = self, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
