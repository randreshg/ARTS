/* SPDX-License-Identifier: Apache-2.0
 *
 * A channel as a lock: the one satisfy on it is the token, a set is a
 * dependence (arts_event_add_dependence_to_edt), an unset is a satisfy, and a
 * test is a try (arts_event_try_dependence_to_edt).  The token's word counts
 * the critical sections: every holder, a setter's continuation or a tester
 * that took the token, adds one to it and unsets with the sum.
 *
 * SETTERS tasks each set the lock SETS times, the next set made by the
 * holder's continuation; TESTERS tasks each try until they have taken the
 * token TAKES times, a taker unsetting and every answer of NULL_GUID being
 * followed by another try.  The tasks run on ranks that rotate over the run.
 * The finale takes the token by a dependence once every task has finished,
 * checks that its word is 1 + SETTERS * SETS + TESTERS * TAKES, then tries
 * once more, which must find no second token, and destroys the channel.
 *
 * Every task is a member of one group, so the finale runs only when each has
 * finished; a token lost or a try never answered leaves the run waiting until
 * the test's timeout.  The run's end leaves nothing undone, so the test
 * refuses every marker of the teardown's walk.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>

#define SETTERS 16u
#define SETS 8u
#define TESTERS 8u
#define TAKES 4u
#define FINAL_WORD (1u + SETTERS * SETS + TESTERS * TAKES)

/* A holder's continuation.  paramv = {channel, sets left including this one}.
 */
enum { S_CHANNEL, S_LEFT, S_COUNT };

/* An EDT of one slot on this rank, for a set or a try to deliver to. */
static arts_guid_t take(arts_edt_t fn, uint32_t paramc,
                        const uint64_t *paramv) {
  return arts_edt_create(fn, paramc, paramv, 1, NULL,
                         &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                            .worker = ARTS_HINT_ANY_WORKER});
}

static void set_holder(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  if (depv[0].mode != DB_MODE_SCALAR || depv[0].guid == NULL_GUID) {
    arts_printf("FAIL: event_channel_lock: a set was answered %lu mode %u\n",
                (unsigned long)depv[0].guid, (unsigned)depv[0].mode);
    arts_test_fail();
    return;
  }
  arts_event_satisfy(channel, depv[0].guid + 1u);
  if (paramv[S_LEFT] > 1u) {
    uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], paramv[S_LEFT] - 1u};
    arts_event_add_dependence_to_edt(channel, take(set_holder, S_COUNT, pv), 0,
                                     DB_MODE_SCALAR);
  }
}

/* A setter task: makes its first set.  paramv = {channel}. */
static void setter(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], SETS};
  arts_event_add_dependence_to_edt(channel, take(set_holder, S_COUNT, pv), 0,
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
    if (depv[0].mode != DB_MODE_SCALAR) {
      arts_printf("FAIL: event_channel_lock: a try took the token in mode "
                  "%u\n",
                  (unsigned)depv[0].mode);
      arts_test_fail();
      return;
    }
    arts_event_satisfy(channel, depv[0].guid + 1u);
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
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  uint64_t pv[S_COUNT] = {paramv[S_CHANNEL], TAKES};
  arts_event_try_dependence_to_edt(channel, take(test_answer, S_COUNT, pv), 0,
                                   DB_MODE_SCALAR);
}

/* The one try after the last token was taken.  paramv = {channel}. */
static void last_try(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid != NULL_GUID || depv[0].mode != DB_MODE_SCALAR ||
      depv[0].ptr != NULL) {
    arts_printf("FAIL: event_channel_lock: a second token: %lu mode %u\n",
                (unsigned long)depv[0].guid, (unsigned)depv[0].mode);
    arts_test_fail();
  }
  arts_event_destroy((arts_guid_t)paramv[S_CHANNEL]);
  if (arts_test_status() == 0) {
    arts_printf("PASS: event_channel_lock\n");
  }
  arts_shutdown();
}

/* The token, taken by a dependence.  paramv = {channel}. */
static void final_take(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (depv[0].guid != (arts_guid_t)FINAL_WORD ||
      depv[0].mode != DB_MODE_SCALAR) {
    arts_printf("FAIL: event_channel_lock: the token's word is %lu mode %u, "
                "want %u\n",
                (unsigned long)depv[0].guid, (unsigned)depv[0].mode,
                FINAL_WORD);
    arts_test_fail();
  }
  arts_guid_t channel = (arts_guid_t)paramv[S_CHANNEL];
  uint64_t pv[1] = {paramv[S_CHANNEL]};
  arts_guid_t last =
      arts_edt_create(last_try, 1, pv, 1, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_event_try_dependence_to_edt(channel, last, 0, DB_MODE_SCALAR);
}

/* Runs once the group fired.  paramv = {channel}. */
static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t channel = (arts_guid_t)paramv[0];
  arts_guid_t f =
      arts_edt_create(final_take, 1, paramv, 1, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(channel, f, 0, DB_MODE_SCALAR);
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
  arts_event_satisfy(channel, (arts_guid_t)1);

  uint64_t pv[1] = {(uint64_t)channel};
  for (unsigned int i = 0; i < SETTERS; i++) {
    (void)arts_edt_create(setter, 1, pv, 0, NULL,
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
