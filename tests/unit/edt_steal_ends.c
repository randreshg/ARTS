/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_ends — a run ends while an EDT is on its way to another rank, or
 * after many went: what the end finds left is what the message in course says,
 * and nothing of the move is left behind, whitebox.
 *
 * Usage: edt_steal_ends <mode>.  Rank 0 is asked, by its own giver, and rank 1
 * asks.  The rank's one worker on rank 0 is held by a body until the EDTs that
 * go are out of its deques; whoever ends the run begins after that.  The mode
 * names what the run ends with:
 *
 *   ask         (ARTS_EDT_STEAL_ASK_HOLD=1) an ask that was not posted
 *   offer       an OFFER that the asker has and did not read
 *   take        a TAKE that the giver has and did not read
 *   mixed       the same for a gift of three: an EDT that holds nothing, one
 *               that reads a block and one that writes one
 *   refused     a TAKE that takes nothing
 *   gift        (ARTS_EDT_STEAL_GIFT_HOLD=1) a gift that left its giver's
 *               tables and was not posted
 *   listed      a gift on the asker's list
 *   moved       an installed EDT whose block's home has not read who has it now
 *   inside      nothing: the EDT that went ends the run itself, and holds a
 * block it reads group       nothing: of a group's four EDTs three went, one of
 * which made a fifth; the group ended once, after all five, and was destroyed
 *   group_auto  the same where the group's event destroys itself
 *   blocks      nothing: 50 EDTs went one after another, each with a block it
 *               writes; where the giver keeps such an EDT with a block it
 *               reads, and where it keeps that one with none
 *
 * offer to moved: the EDT writes a block.
 */

#include "arts.h"

#define STEAL_TEST "edt_steal_ends"
#include "arts/coherence/move.h"
#include "arts/edt.h"
#include "arts/edt_steal.h"
#include "arts/event.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "edt_steal_steps.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Without the steps' hooks this program registers nowhere. */
#ifdef ARTS_DEBUG_INJECTION

#define WORDS 512u
#define KIND 5u
#define MOVES 50u
#define MEMBERS 4u
#define GO_MAX 4u
#define MAY_NS (2000ull * MS)

static bool is(const char *mode) { return strcmp(g_mode, mode) == 0; }
static bool grouped(void) { return is("group") || is("group_auto"); }

/* ---- the messages the run ends with ---- */

static _Atomic(uint64_t) g_aside;

static bool aside(const struct arts_msg_header_s *packet) {
  const unsigned int type = packet->message_type;
  const bool holds = (is("offer") && type == MSG_EDT_STEAL_OFFER) ||
                     ((is("take") || is("mixed") || is("refused")) &&
                      type == MSG_EDT_STEAL_TAKE) ||
                     (is("moved") && type == MSG_DB_MOVED);
  if (holds) {
    (void)atomic_fetch_add_explicit(&g_aside, 1u, memory_order_release);
  }
  return holds;
}

static bool refuse(arts_guid_t db, uint64_t size) {
  (void)db;
  (void)size;
  return true;
}

static uint64_t in_course(void) {
  if (is("ask")) {
    return arts_net_edt_steal_asks_held();
  }
  if (is("gift")) {
    return arts_net_edt_steal_gifts_held();
  }
  if (is("listed")) {
    return load(&g_listed[MSG_EDT_STEAL_GIVE]);
  }
  return load(&g_aside);
}

/* Counts the latch down now, whatever the running EDT's queue holds. */
static void tell_now(arts_guid_t latch) {
  arts_event_satisfy_slot_on(NULL, latch, NULL_GUID,
                             ARTS_EVENT_LATCH_DECR_SLOT);
}

static void passes(void) {
  if (arts_test_status() == 0) {
    arts_printf("PASS: " STEAL_TEST " %s\n", g_mode);
  }
  arts_shutdown();
}

/* On the rank that has the message.  paramv: a latch to count down where
 * another rank ends the run, or NULL_GUID */
static void ends(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  if (is("ask")) {
    ask_here(0u, 1u);
  }
  while (in_course() == 0u) {
    if (gives_up(begin)) {
      fail("messages the run ends with", 0u, 1u);
      break;
    }
  }
  if (paramv[0] == 0u) {
    passes();
  } else {
    tell_now((arts_guid_t)paramv[0]);
  }
}

static void ends_now(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  passes();
}

/* ---- the EDTs that go ---- */

static uint64_t pattern(uint64_t edt, uint64_t i) {
  return (edt << 32) + i + 1u;
}

enum {
  P_EDT,    /* its number */
  P_BEGAN,  /* the latch it counts down at its begin, or NULL_GUID */
  P_MEMBER, /* it is one of a group's */
  P_COUNT
};

static void child(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  report_run(paramv[0]);
}

static void goes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  for (uint32_t s = 0; s < depc; s++) {
    uint64_t *w = (uint64_t *)depv[s].ptr;
    for (uint64_t i = 0; i < WORDS; i++) {
      if (w == NULL || w[i] != pattern(paramv[P_EDT], i)) {
        fail("a word of a moved block", w == NULL ? 0u : w[i],
             pattern(paramv[P_EDT], i));
        break;
      }
    }
    for (uint64_t i = 0; depv[s].mode == DB_MODE_RW && w != NULL && i < WORDS;
         i++) {
      w[i] = ~w[i];
    }
  }
  if (is("inside")) {
    expect("the rank the EDT ran on", arts_get_current_rank(), 1u);
    passes();
    return;
  }
  if (paramv[P_BEGAN] != 0u) {
    tell_now((arts_guid_t)paramv[P_BEGAN]);
  }
  report_run(paramv[P_EDT]);
  if (paramv[P_MEMBER] != 0u && arts_get_current_rank() == 1u &&
      paramv[P_EDT] == 0u) {
    const uint64_t p[1] = {MEMBERS};
    (void)pinned(1u, child, 1, p, 0, 0u, NULL_GUID);
  }
}

static void filler(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  expect("the rank of an EDT that nobody took", arts_get_current_rank(), 0u);
}

/* EDTs with more slots than one that goes has, so that half of what waits is
 * the gift. */
static void make_fillers(unsigned int n, arts_guid_t completion) {
  arts_edt_dep_t d[ARTS_EDT_GIFT_SLOTS_MAX + 1u];
  memset(d, 0, sizeof(d));
  for (unsigned int s = 0; s <= ARTS_EDT_GIFT_SLOTS_MAX; s++) {
    d[s].mode = DB_MODE_SCALAR;
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.completion_event = completion;
  for (unsigned int i = 0; i < n; i++) {
    (void)arts_edt_create(filler, 0, NULL, ARTS_EDT_GIFT_SLOTS_MAX + 1u, d, &h);
  }
}

enum holds { WRITES, READS, NOTHING };

/* NULL_GUID: in its creator's group. */
static arts_guid_t make_edt(uint64_t edt, enum holds what, arts_guid_t began,
                            arts_guid_t group, arts_guid_t *block) {
  arts_edt_dep_t d = {.guid = NULL_GUID, .mode = DB_MODE_NULL};
  if (what != NOTHING) {
    void *ptr = NULL;
    arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
    dh.rank = 0u;
    d.guid = arts_db_create(&ptr, WORDS * sizeof(uint64_t), ARTS_DB,
                            ARTS_DB_PROP_NONE, &dh);
    d.mode = what == WRITES ? DB_MODE_RW : DB_MODE_RO;
    for (uint64_t i = 0; i < WORDS; i++) {
      ((uint64_t *)ptr)[i] = pattern(edt, i);
    }
    arts_db_release(d.guid);
  }
  if (block != NULL) {
    *block = d.guid;
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.id = KIND;
  h.group = group;
  const uint64_t p[P_COUNT] = {edt, (uint64_t)began, grouped() ? 1u : 0u};
  return arts_edt_create(goes, P_COUNT, p, what != NOTHING ? 1u : 0u, &d, &h);
}

/* Whether the EDT, once it waits with nobody else at its block, may go. */
static bool may_go(arts_guid_t edt, uint64_t within_ns) {
  arts_shared_ptr_t h = arts_route_table_lookup_edt(edt);
  if (h == NULL) {
    fail("a queued EDT is not on its rank", 0u, 1u);
    return false;
  }
  const uint64_t begin = arts_get_time_stamp();
  bool may = false;
  do {
    may = arts_move_may_go((const struct arts_edt_s *)arts_shared_get(h),
                           ARTS_NET_MSG_MAX);
  } while (!may && arts_get_time_stamp() - begin < within_ns);
  arts_shared_release(&h);
  return may;
}

/* ---- the first body, for the modes that end within a move ---- */

/* `n` EDTs are out of the deques, and none comes back. */
static void out(unsigned int n) {
  const uint64_t begin = arts_get_time_stamp();
  while (steps_of(ARTS_STEAL_STEP_TAKEN, 0u) < n) {
    if (gives_up(begin)) {
      fail("EDTs that joined the gift", steps_of(ARTS_STEAL_STEP_TAKEN, 0u), n);
      return;
    }
  }
}

/* paramv: the latch before the end */
static void first(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_guid_t before = (arts_guid_t)paramv[0];
  static const enum holds three[3] = {NOTHING, READS, WRITES};
  const unsigned int n = is("mixed") ? 3u : 1u;
  /* Where the begin waits for the home the EDT does not begin at all. */
  const arts_guid_t began =
      is("moved") && !STEAL_BEGIN_WAITS ? before : NULL_GUID;
  for (unsigned int i = 0; i < n; i++) {
    const arts_guid_t e = make_edt(i,
                                   n == 3u        ? three[i]
                                   : is("inside") ? READS
                                                  : WRITES,
                                   began, NULL_GUID, NULL);
    queued_reaches(i + 1u);
    expect("an EDT that waits may go", may_go(e, WAIT_NS), 1u);
  }
  const unsigned int stay = n > 1u ? n : 0u;
  make_fillers(stay, before);
  queued_reaches(n + stay);
  tell(1u, 0u, n);
  out(n);
}

static void main_inside(void) {
  const uint64_t none[1] = {0u};
  (void)pinned(0u, first, 1, none, 0, 0u, NULL_GUID);
}

static void main_within(void) {
  const bool there = is("offer") || is("listed");
  const unsigned int fillers = is("mixed") ? 3u : 0u;
  const bool begins = is("moved") && !STEAL_BEGIN_WAITS;
  const arts_guid_t before = after(1u + fillers + (begins ? 1u : 0u));
  const uint64_t none[1] = {0u};
  arts_add_dependence(before,
                      pinned(there ? 1u : 0u, ends, 1, none, 1, 0u, NULL_GUID),
                      0, DB_MODE_SCALAR);
  const uint64_t p[1] = {(uint64_t)before};
  (void)pinned(0u, first, 1, p, 0, 0u, before);
}

/* ---- ask ---- */

static void main_not_posted(void) {
  const arts_guid_t held = after(1u);
  arts_add_dependence(held, pinned(0u, ends_now, 0, NULL, 1, 0u, NULL_GUID), 0,
                      DB_MODE_SCALAR);
  const uint64_t p[1] = {(uint64_t)held};
  (void)pinned(1u, ends, 1, p, 0, 0u, NULL_GUID);
}

/* ---- group ---- */

/* On rank 0, the group's event fired.  paramv: the event */
static void successor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  static unsigned int fired;
  expect("times the group ended", ++fired, 1u);
  unsigned int there = 0;
  for (unsigned int i = 0; i <= MEMBERS; i++) {
    expect("times an EDT of the group ran", load(&g_runs[i]), 1u);
    there += load(&g_ran_on[i]) == 1u ? 1u : 0u;
  }
  expect("EDTs of the group that ran on rank 1", there, MEMBERS);
  if (is("group")) {
    arts_event_destroy((arts_guid_t)paramv[0]);
  }
  passes();
}

/* In the group, on rank 0. */
static void members(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int i = 0; i < MEMBERS; i++) {
    (void)make_edt(i, NOTHING, NULL_GUID, NULL_GUID, NULL);
    queued_reaches(i + 1u);
  }
  make_fillers(MEMBERS, NULL_GUID);
  queued_reaches(2u * MEMBERS);
  tell(1u, 0u, MEMBERS - 1u);
  (void)answered(0u, MEMBERS - 1u);
}

static void main_group(void) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.auto_destroy = is("group_auto");
  const arts_guid_t group = arts_event_create(&eh);
  const uint64_t p[1] = {(uint64_t)group};
  arts_add_dependence(group, pinned(0u, successor, 1, p, 1, 0u, NULL_GUID), 0,
                      DB_MODE_SCALAR);
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.worker = 0u;
  h.group = group;
  (void)arts_edt_create(members, 0, NULL, 0, NULL, &h);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* ---- blocks ---- */

static unsigned int g_moved;
static unsigned int g_written; /* of these */

static void round_begins(enum holds what);

/* Behind the round's EDT.  paramv: its number, what it holds, whether it was
 * given.  Slot 1: its block */
static void round_ends(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  const uint64_t edt = paramv[0];
  enum holds what = (enum holds)paramv[1];
  const bool went = g_moved > edt;
  expect("the rank a round's EDT ran on", load(&g_ran_on[edt]), went ? 1u : 0u);
  const uint64_t *w = depc > 1u ? (const uint64_t *)depv[1].ptr : NULL;
  for (uint64_t i = 0; w != NULL && i < WORDS; i++) {
    const uint64_t want = pattern(edt, i);
    if (w[i] != (what == WRITES ? ~want : want)) {
      fail("a word after the EDT", w[i], want);
      break;
    }
  }
  if (depc > 1u) {
    arts_db_destroy(depv[1].guid);
  }
  if (arts_test_status() != 0 || g_moved == MOVES) {
    arts_printf(STEAL_TEST " blocks: %u EDTs went, %u of them with a block "
                           "they write\n",
                g_moved, g_written);
    passes();
    return;
  }
  if (!went) {
    expect("an EDT stayed behind one that went", g_moved, 0u);
    if (what == NOTHING) {
      fail("an EDT that holds nothing stayed", 0u, 1u);
    }
    what = (enum holds)(what + 1);
  }
  round_begins(what);
}

/* paramv: what the EDT holds */
static void round_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const enum holds what = (enum holds)paramv[0];
  const uint64_t edt = g_moved;
  store(&g_runs[edt], 0u);
  arts_guid_t block = NULL_GUID;
  const arts_guid_t done = after(1u);
  const arts_guid_t e = make_edt(edt, what, NULL_GUID, done, &block);
  const uint64_t p[2] = {edt, (uint64_t)what};
  const arts_guid_t next =
      pinned(0u, round_ends, 2, p, what != NOTHING ? 2u : 1u, 0u, NULL_GUID);
  if (what != NOTHING) {
    arts_edt_satisfy_slot(next, 1, block, DB_MODE_RO);
  }
  arts_add_dependence(done, next, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(done, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  queued_reaches(1u);
  /* Once one of its sort went every later one must be able to. */
  if (!may_go(e, g_moved != 0u ? WAIT_NS : MAY_NS) && g_moved != 0u) {
    fail("an EDT that waits may go", 0u, 1u);
  }
  const uint64_t from = load(&g_steps);
  tell(1u, 0u, 1u);
  const uint64_t at = answered(from, 1u);
  if (at > from && g_step[at - 1u].step == ARTS_STEAL_STEP_GIVEN) {
    g_moved++;
    g_written += what == WRITES ? 1u : 0u;
  } else if (at > from) {
    expect("why an EDT stays", g_step[at - 1u].value, ARTS_STEAL_NONE_HELD);
  }
}

static void round_begins(enum holds what) {
  const uint64_t p[1] = {(uint64_t)what};
  (void)pinned(0u, round_body, 1, p, 0, 0u, NULL_GUID);
}

/* ---- */

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u) {
    fail("ranks", arts_get_total_ranks(), 2u);
    arts_shutdown();
  } else if (is("ask")) {
    main_not_posted();
  } else if (is("inside")) {
    main_inside();
  } else if (grouped()) {
    main_group();
  } else if (is("blocks")) {
    round_begins(WRITES);
  } else {
    main_within();
  }
}

int main(int argc, char **argv) {
  if (argc != 2) {
    return 2;
  }
  g_mode = argv[1];
  force_and_record();
  arts_dispatch_aside_hook = aside;
  arts_steal_forced.keep_gifts = is("listed");
  if (is("refused")) {
    arts_move_refuse_hook = refuse;
  }
  return arts_rt(argc, argv);
}

#endif /* ARTS_DEBUG_INJECTION */
