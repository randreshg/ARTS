/* SPDX-License-Identifier: Apache-2.0
 *
 * The try of a channel (arts_event_try_dependence_to_edt): at the channel's
 * home, in the one arrival order of its satisfies, dependences and tries, the
 * oldest satisfy no dependence or try has taken is delivered to the EDT's slot
 * with the try's mode, and when none is left the slot is satisfied with
 * NULL_GUID in DB_MODE_SCALAR and the try leaves nothing on the channel.
 *
 * Every lane is one scenario on its own channel, and its EDTs run on the
 * channel's home (rank 0, where main_edt runs) unless the lane says otherwise;
 * a checking EDT states the guid and the mode its slot must hold.  The lanes:
 *   1  a try on an empty channel is answered NULL_GUID in DB_MODE_SCALAR;
 *   2  three satisfies, then four chained tries: the three words in arrival
 *      order, then NULL_GUID;
 *   3  a dependence waiting, then a try: the try takes nothing, and the next
 *      satisfy reaches the dependence;
 *   4  a channel satisfied with NULL_GUID: a try in DB_MODE_RO takes it and
 *      keeps the mode, the next one finds nothing;
 *   5  the lock idiom: a holder unsets the token and tries in the same body,
 *      a thousand times in a chain, and every try takes the token;
 *   6  a try that reaches a reserved GUID before its create waits for the
 *      create and is decided against the empty channel; a satisfy after the
 *      create stays for a later try, which takes it;
 *   7  the wire: the channel is created, and satisfied with NULL_GUID, on the
 *      last rank, and a try from rank 0 crosses the fabric to it; an EDT
 *      holding two direct satisfies and the try finds the try's answer in the
 *      slot the try named, in the mode it named; a second try of the empty
 *      channel is answered in DB_MODE_SCALAR whatever mode it named (one rank
 *      runs the lane inline);
 *   8  a channel registered three times as a dependent of itself, one satisfy
 *      of word 31: the cascade leaves one satisfy, which a try takes, and the
 *      next try finds nothing.
 *
 * Every lane's EDTs are members of one group, so the finale runs only when
 * every answer was checked; a try that is never answered leaves the run
 * waiting until the test's timeout.  The run's end leaves nothing undone, so
 * the test refuses every marker of the teardown's walk.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>

#define LOOP_TRIES 1000u
#define LANES 8u
#define MAX_STEPS 4u

#define TOKEN ((arts_guid_t)0x1000)
#define WORD(n) ((arts_guid_t)(0x2000u + (n)))

static void fail(unsigned int lane, const char *what, arts_guid_t got_guid,
                 arts_db_access_mode_t got_mode, arts_guid_t want_guid,
                 arts_db_access_mode_t want_mode) {
  arts_printf("FAIL: event_channel_try: lane %u, %s holds %lu mode %u, want "
              "%lu mode %u\n",
              lane, what, (unsigned long)got_guid, (unsigned)got_mode,
              (unsigned long)want_guid, (unsigned)want_mode);
  arts_test_fail();
}

static bool slot_is(unsigned int lane, const char *what,
                    const arts_edt_dep_t *d, arts_guid_t guid,
                    arts_db_access_mode_t mode) {
  if (d->guid == guid && d->mode == mode && d->ptr == NULL) {
    return true;
  }
  fail(lane, what, d->guid, d->mode, guid, mode);
  return false;
}

static arts_guid_t make_channel(unsigned int rank) {
  arts_event_hint_t h = ARTS_EVENT_HINT_CHANNEL;
  h.rank = rank;
  return arts_event_create(&h);
}

/* `group` is NULL_GUID in a body, which joins its creator's group. */
static arts_guid_t make_edt(arts_edt_t fn, uint32_t paramc,
                            const uint64_t *paramv, uint32_t depc,
                            unsigned int rank, arts_guid_t group) {
  return arts_edt_create(fn, paramc, paramv, depc, NULL,
                         &(arts_edt_hint_t){.rank = rank,
                                            .group = group,
                                            .worker = ARTS_HINT_ANY_WORKER});
}

/* One answer: paramv = {lane, want guid, want mode}; slot 0 is the answer. */
enum { P_LANE, P_GUID, P_MODE, P_COUNT };

static void probe(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)slot_is((unsigned int)paramv[P_LANE], "the answer", &depv[0],
                (arts_guid_t)paramv[P_GUID],
                (arts_db_access_mode_t)paramv[P_MODE]);
}

static void try_probe(arts_guid_t channel, unsigned int lane, arts_guid_t guid,
                      arts_db_access_mode_t want, arts_db_access_mode_t tried) {
  uint64_t pv[P_COUNT] = {lane, (uint64_t)guid, (uint64_t)want};
  arts_guid_t p = make_edt(probe, P_COUNT, pv, 1, 0, NULL_GUID);
  arts_event_try_dependence_to_edt(channel, p, 0, tried);
}

/* A chain of tries, each issued by the previous answer's EDT.
 * paramv = {lane, channel, index, count, then per step: the mode tried, the
 * guid and the mode wanted}. */
enum { C_LANE, C_CHANNEL, C_INDEX, C_COUNT_STEPS, C_STEPS };
#define STEP_FIELDS 3u

static void chain_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]);

static void chain_try(uint64_t *pv, uint32_t paramc, arts_guid_t group) {
  const uint64_t *step = &pv[C_STEPS + STEP_FIELDS * pv[C_INDEX]];
  arts_guid_t next = make_edt(chain_step, paramc, pv, 1, 0, group);
  arts_event_try_dependence_to_edt((arts_guid_t)pv[C_CHANNEL], next, 0,
                                   (arts_db_access_mode_t)step[0]);
}

static void chain_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)depc;
  const uint64_t *step = &paramv[C_STEPS + STEP_FIELDS * paramv[C_INDEX]];
  (void)slot_is((unsigned int)paramv[C_LANE], "a chained answer", &depv[0],
                (arts_guid_t)step[1], (arts_db_access_mode_t)step[2]);
  if (paramv[C_INDEX] + 1u < paramv[C_COUNT_STEPS]) {
    uint64_t pv[C_STEPS + STEP_FIELDS * MAX_STEPS];
    for (uint32_t i = 0; i < paramc; i++) {
      pv[i] = paramv[i];
    }
    pv[C_INDEX]++;
    chain_try(pv, paramc, NULL_GUID);
  }
}

static void start_chain(unsigned int lane, arts_guid_t channel, uint32_t count,
                        const uint64_t (*steps)[STEP_FIELDS],
                        arts_guid_t group) {
  uint64_t pv[C_STEPS + STEP_FIELDS * MAX_STEPS] = {lane, (uint64_t)channel, 0,
                                                    count};
  for (uint32_t i = 0; i < count; i++) {
    for (uint32_t f = 0; f < STEP_FIELDS; f++) {
      pv[C_STEPS + STEP_FIELDS * i + f] = steps[i][f];
    }
  }
  chain_try(pv, C_STEPS + STEP_FIELDS * count, group);
}

/* Lane 3: the dependence that the next satisfy must reach. */
static void waiter(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)slot_is(3, "the dependence", &depv[0], (arts_guid_t)paramv[0],
                DB_MODE_SCALAR);
}

/* Lane 5: a holder of the token unsets it and tries in the same body.
 * paramv = {channel, index}. */
enum { L_CHANNEL, L_INDEX, L_COUNT };

static void holder(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (!slot_is(5, "the token", &depv[0], TOKEN, DB_MODE_SCALAR)) {
    return;
  }
  arts_guid_t channel = (arts_guid_t)paramv[L_CHANNEL];
  arts_event_satisfy(channel, TOKEN);
  if (paramv[L_INDEX] + 1u < LOOP_TRIES) {
    uint64_t pv[L_COUNT] = {paramv[L_CHANNEL], paramv[L_INDEX] + 1u};
    arts_guid_t next = make_edt(holder, L_COUNT, pv, 1, 0, NULL_GUID);
    arts_event_try_dependence_to_edt(channel, next, 0, DB_MODE_SCALAR);
  }
}

/* Lane 6: the answer of the try that preceded the create, and the go signal
 * that orders the second try after the satisfy.  paramv = {channel}. */
static void reserved_first(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  if (!slot_is(6, "the try before the create", &depv[0], NULL_GUID,
               DB_MODE_SCALAR)) {
    return;
  }
  try_probe((arts_guid_t)paramv[0], 6, WORD(21), DB_MODE_SCALAR,
            DB_MODE_SCALAR);
}

/* Lane 7: the checker holds two direct satisfies and the try's answer.
 * paramv = {channel, slot the try named, second round}. */
enum { K_CHANNEL, K_SLOT, K_ROUND, K_COUNT };
#define K_DEPC 3u

static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]);

static void try_checker(arts_guid_t channel, uint64_t round) {
  uint64_t pv[K_COUNT] = {(uint64_t)channel, round == 0 ? 2u : 1u, round};
  arts_guid_t c = make_edt(checker, K_COUNT, pv, K_DEPC, 0, NULL_GUID);
  for (uint32_t s = 0; s < K_DEPC; s++) {
    if (s != pv[K_SLOT]) {
      arts_edt_satisfy_slot(c, s, WORD(50u + 10u * (unsigned int)round + s),
                            DB_MODE_SCALAR);
    }
  }
  arts_event_try_dependence_to_edt(channel, c, (uint32_t)pv[K_SLOT],
                                   DB_MODE_RO);
}

static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint32_t slot = (uint32_t)paramv[K_SLOT];
  uint64_t round = paramv[K_ROUND];
  for (uint32_t s = 0; s < K_DEPC; s++) {
    if (s == slot) {
      (void)slot_is(7, "the slot the try named", &depv[s], NULL_GUID,
                    round == 0 ? DB_MODE_RO : DB_MODE_SCALAR);
    } else {
      (void)slot_is(7, "a direct slot", &depv[s],
                    WORD(50u + 10u * (unsigned int)round + s), DB_MODE_SCALAR);
    }
  }
  if (round == 0) {
    try_checker((arts_guid_t)paramv[K_CHANNEL], 1);
  } else {
    arts_event_destroy((arts_guid_t)paramv[K_CHANNEL]);
  }
}

/* Runs on rank 0, once the channel has been satisfied on its home. */
static void wire_user(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  try_checker((arts_guid_t)paramv[0], 0);
}

/* Creates the channel on the last rank, satisfies it with NULL_GUID there,
 * and only then creates the EDT on rank 0 that tries it. */
static void wire_maker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_guid_t channel = make_channel(arts_get_current_rank());
  arts_event_satisfy(channel, NULL_GUID);
  uint64_t pv[1] = {(uint64_t)channel};
  (void)make_edt(wire_user, 1, pv, 0, 0, NULL_GUID);
}

/* Runs once the group fired.  paramv: the channels to destroy. */
static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 0; i < paramc; i++) {
    arts_event_destroy((arts_guid_t)paramv[i]);
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: event_channel_try\n");
  }
  arts_shutdown();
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

  uint64_t channels[LANES];
  uint32_t channel_count = 0;

  /* The group is named in this body's creates and inherited by the EDTs they
   * create in turn. */
  arts_edt_hint_t in_group = {
      .rank = self, .group = group, .worker = ARTS_HINT_ANY_WORKER};

  /* Lane 1. */
  arts_guid_t c1 = make_channel(self);
  channels[channel_count++] = (uint64_t)c1;
  {
    uint64_t pv[P_COUNT] = {1, (uint64_t)NULL_GUID, (uint64_t)DB_MODE_SCALAR};
    arts_guid_t p = arts_edt_create(probe, P_COUNT, pv, 1, NULL, &in_group);
    arts_event_try_dependence_to_edt(c1, p, 0, DB_MODE_SCALAR);
  }

  /* Lane 2. */
  arts_guid_t c2 = make_channel(self);
  channels[channel_count++] = (uint64_t)c2;
  arts_event_satisfy(c2, WORD(11));
  arts_event_satisfy(c2, WORD(12));
  arts_event_satisfy(c2, WORD(13));
  {
    static const uint64_t steps[4][STEP_FIELDS] = {
        {DB_MODE_SCALAR, 0x200b, DB_MODE_SCALAR},
        {DB_MODE_SCALAR, 0x200c, DB_MODE_SCALAR},
        {DB_MODE_SCALAR, 0x200d, DB_MODE_SCALAR},
        {DB_MODE_SCALAR, 0, DB_MODE_SCALAR}};
    start_chain(2, c2, 4, steps, group);
  }

  /* Lane 3. */
  arts_guid_t c3 = make_channel(self);
  channels[channel_count++] = (uint64_t)c3;
  {
    uint64_t wv[1] = {(uint64_t)WORD(41)};
    arts_guid_t w = arts_edt_create(waiter, 1, wv, 1, NULL, &in_group);
    arts_event_add_dependence_to_edt(c3, w, 0, DB_MODE_SCALAR);
    uint64_t pv[P_COUNT] = {3, (uint64_t)NULL_GUID, (uint64_t)DB_MODE_SCALAR};
    arts_guid_t p = arts_edt_create(probe, P_COUNT, pv, 1, NULL, &in_group);
    arts_event_try_dependence_to_edt(c3, p, 0, DB_MODE_SCALAR);
    arts_event_satisfy(c3, WORD(41));
  }

  /* Lane 4. */
  arts_guid_t c4 = make_channel(self);
  channels[channel_count++] = (uint64_t)c4;
  arts_event_satisfy(c4, NULL_GUID);
  {
    static const uint64_t steps[2][STEP_FIELDS] = {
        {DB_MODE_RO, 0, DB_MODE_RO}, {DB_MODE_SCALAR, 0, DB_MODE_SCALAR}};
    start_chain(4, c4, 2, steps, group);
  }

  /* Lane 5. */
  arts_guid_t c5 = make_channel(self);
  channels[channel_count++] = (uint64_t)c5;
  arts_event_satisfy(c5, TOKEN);
  {
    uint64_t pv[L_COUNT] = {(uint64_t)c5, 0};
    arts_guid_t h = arts_edt_create(holder, L_COUNT, pv, 1, NULL, &in_group);
    arts_event_try_dependence_to_edt(c5, h, 0, DB_MODE_SCALAR);
  }

  /* Lane 6. */
  {
    arts_guid_t c6 = arts_guid_reserve(ARTS_GUID_EVENT, self);
    channels[channel_count++] = (uint64_t)c6;
    uint64_t pv[1] = {(uint64_t)c6};
    arts_guid_t first =
        arts_edt_create(reserved_first, 1, pv, 2, NULL, &in_group);
    arts_event_try_dependence_to_edt(c6, first, 0, DB_MODE_SCALAR);
    arts_event_hint_t ch = ARTS_EVENT_HINT_CHANNEL;
    ch.guid = c6;
    (void)arts_event_create(&ch);
    arts_event_satisfy(c6, WORD(21));
    arts_edt_satisfy_slot(first, 1, NULL_GUID, DB_MODE_SCALAR);
  }

  /* Lane 7. */
  (void)arts_edt_create(wire_maker, 0, NULL, 0, NULL,
                        &(arts_edt_hint_t){.rank = ranks - 1u,
                                           .group = group,
                                           .worker = ARTS_HINT_ANY_WORKER});

  /* Lane 8. */
  arts_guid_t c8 = make_channel(self);
  channels[channel_count++] = (uint64_t)c8;
  for (unsigned int i = 0; i < 3; i++) {
    arts_event_add_dependence_to_event(c8, c8, ARTS_EVENT_LATCH_DECR_SLOT);
  }
  arts_event_satisfy(c8, WORD(31));
  {
    static const uint64_t steps[2][STEP_FIELDS] = {
        {DB_MODE_SCALAR, 0x201f, DB_MODE_SCALAR},
        {DB_MODE_SCALAR, 0, DB_MODE_SCALAR}};
    start_chain(8, c8, 2, steps, group);
  }

  arts_guid_t f = arts_edt_create(
      finale, channel_count, channels, 1, NULL,
      &(arts_edt_hint_t){.rank = self, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
