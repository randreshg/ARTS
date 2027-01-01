/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal — the messages of EDT stealing (arts/edt_steal.h) on several
 * ranks, driven through the hooks of the named thread, whitebox.
 *
 * Usage: edt_steal <mode>
 *
 * ask: rank 1, and on four ranks rank 2, asks rank 0 once, while rank 0's named
 *   thread is held between two passes.  It then answers one a pass, NONE each.
 *   The asker asks nobody again before its answer.
 * kept: a gift that its rank keeps on the list to the end is counted among the
 *   EDTs the end abandons.
 * differs: the key edt_steal unset on rank 1 alone: rank 1 ends the run at the
 *   first message.
 * The answer to an ask, under forced times.  A body on rank 0's one worker
 * makes the EDTs, has rank 1 ask once they are queued and ends once the answer
 * is given, so nothing else takes them.  Each runs once, on the rank it should.
 *   give: of four EDTs the two oldest go in one gift, then the next in another;
 *     the last stays.
 *   reason_<what>: the NONE of an ask says what was missing, and no EDT was
 *     taken: the time of a move, at a rank's first ask; the mean body with
 *     seven ended; an EDT; a stay long enough.
 *   refuse_<which>: where only EDTs wait that may not leave, none is taken: one
 *     under a reserved GUID, or given once already; one that names a worker is
 *     in no deque, and what decides on it is asked by hand.  One whose flags do
 *     not say it, of 257 slots, is taken, and is back in a deque before
 *     anything else is done and not taken again.  One that stays hides those
 *     behind it in its deque (refuse_masked).
 *   never_idle: a rank whose worker went busy once has a true mean body.
 *   kinds_back: an EDT that names a kind is counted while it is queued, on the
 *     rank that gives it no more than on the one that gets it once it has run.
 *   factor_<which>: one EDT waits.  With a factor of 2 it goes where it stays
 *     for twice as long as the move takes (factor_goes), and stays where that
 *     is a little less, though longer than the move once (factor_stays).
 *   default_<which>, once_goes: one EDT waits.  With the key left out it goes
 *     where it stays for twice as long as the move takes (default_goes), and
 *     stays where that is one and a half times (default_stays); with a factor of
 *     1 that one goes (once_goes).
 *   ends_untaken: a gift ends at an EDT not worth its move in its turn, without
 *     taking it.
 *   half, grows, grows_block: a gift is at most half of what waits; larger than
 *     the ask while its bodies are short; and an EDT with a block that nobody
 *     asked for stays.
 *   late, late_none: of two EDTs of one gift the one that runs second waits for
 *     the one worker for 20 ms, which is longer than a long body of 5 ms, and
 *     not than one of 100 s; the counters say so.
 *   stay_seen: how long an EDT stays is what was seen of the end it lies at:
 *     at least half of the time in which no worker took there, for the one
 *     behind an EDT that was given too.
 *   full, full_bytes: an EDT that only finds no room in the gift ends it, and
 *     goes with the next one: no room for its blocks' number, or for their
 *     bytes.
 *   mean_unknown: a rank none of whose bodies is known gives what was asked for
 *     and no more.
 *   probe_clears: moves that took longer than an EDT stays let none move.  Once
 *     the rank was idle for long enough one goes, though more were asked for,
 *     and as its move was quick the next ask gets what it asks for.
 *   probe_joins: the move of that one was longer: the next ask gets nothing.
 *   probe_out: no ask is made before that EDT is ready.
 *   probe_early: nor while an EDT of an earlier gift becomes ready meanwhile.
 *   probe_none: moves with blocks were slow, and no EDT stayed for it: however
 *     long the rank is idle, those without blocks go as they are asked for.
 *   probe_other: one did: the one that is to check it may be of either kind.
 *     Its gift settles that: once the rank was idle for as long again, with
 *     none refused since, the next ask is no probe.
 *
 * A rank asks of itself, everything measured.
 *   own, own_wide: an idle rank asks one with 200 EDTs behind one worker: one
 *     ask at a time, the first refused, whole gifts between; with three workers
 *     for several EDTs at once, and again after such a gift.
 *   idle_even: ranks that all have nothing ask no more than the pauses let
 *     them.
 *   zero_pause: nor do they with the key edt_steal_patience 0, where they ask
 *     at once though a long body lasts 100 s.
 *   idle_broken: nor do they where a short body of their own runs every
 *     millisecond: only a gift shortens the pauses.
 *   own_after_serial: a long serial start is out of a rank's long body once it
 *     has worked on short bodies for long enough.
 *   late_looks: nor is all that a thread missed while it stood still one body.
 *   to_zero: after a clean gift a rank of long bodies of 100 s asks again as
 *     soon as a worker is dry.
 *   nones: many NONEs leave the patience as it was.
 *
 * A HARM, asks as in the answers' modes.  An EDT that another rank made becomes
 * ready on rank 1 while the gift is the one thing its workers run.
 *   harm: one HARM a gift, though three such EDTs wait.
 *   harm_zero: the same with the key edt_steal_patience 0: it counts, and the
 *     patience stays 0.
 *   harm_own: none for an EDT of the rank's own.
 *   harm_named: one for an EDT that names the gift's worker, another idle.
 *   harm_short: the gift began and ended between two looks.
 *   harm_late: the HARM is counted after the gift was judged clean.
 *   harm_early: the HARM is counted before the gift is.
 *   harm_walk: a gift runs all along; another one ends after a queueing thread
 *     saw it run and before that thread adds the HARM: it is not judged clean
 *     between.
 *   halved: a later gift that ends with nothing behind it takes it back.
 *
 * Between the messages of a gift, asks as above.
 *   offer_out: an OFFER is no answer: no ask leaves before its GIVE.
 *   received_waits: an EDT whose bytes are to come is received and not begun:
 *     the rank knows that a gift is here, and a HARM met before its begin is
 *     not kept for it.  The time its bytes take is no part of the time it waits
 *     for a worker.
 *   ask_crosses (ARTS_EDT_STEAL_ASK_HOLD=1): an ask that is on its way as its
 *     rank gives the other one an EDT: both get one, and neither goes back.
 */

#include "arts.h"

#define STEAL_TEST "edt_steal"
#include "arts/coherence/move.h"
#include "arts/edt.h"
#include "arts/edt_steal.h"
#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
#include "edt_steal_steps.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ASKERS_MAX 2u
#define KEPT 3u
#define MIB ((uint64_t)1 << 20)

static void edt_on(unsigned int rank, arts_edt_t body, uint64_t param,
                   arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion;
  (void)arts_edt_create(body, 1, &param, 0, NULL, &h);
}

/* `body` runs on rank 0 after `count` completions of the returned event. */
static arts_guid_t then(arts_edt_t body, unsigned int count) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH((int32_t)count);
  const arts_guid_t done = arts_event_create(&eh);
  const arts_edt_hint_t h = {.rank = 0u, .worker = ARTS_HINT_ANY_WORKER};
  const uint64_t none = 0u;
  const arts_guid_t next = arts_edt_create(body, 1, &none, 1, NULL, &h);
  arts_add_dependence(done, next, 0, DB_MODE_SCALAR);
  return done;
}

static void end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_steal %s\n", g_mode);
  }
  arts_shutdown();
}

/* ---- ask ---- */

/* Rank 0.  The passes of the named thread, counted at the end of each; the
 * hold: asked for, begun, at which pass. */
static _Atomic(uint64_t) g_passes;
static _Atomic(uint64_t) g_hold;
static _Atomic(uint64_t) g_held;
static uint64_t g_held_pass;
static _Atomic(uint64_t) g_asks_in;
static _Atomic(uint64_t) g_nones;
static uint64_t g_ask_pass[ASKERS_MAX];

/* An asker: to ask, asked, answered. */
static _Atomic(uint64_t) g_go;
static _Atomic(uint64_t) g_asked;
static _Atomic(uint64_t) g_nones_in;
static _Atomic(uint64_t) g_answered;

static unsigned int askers(void) {
  return arts_global_rank_count > 2u ? 2u : 1u;
}

#ifdef ARTS_DEBUG_INJECTION
/* A lone progress thread that is held takes messages in itself. */
static void take_in(void) {
  if (arts_node_info.progress_thread_count == 1u) {
    (void)arts_net_progress();
  }
}

static void hold_named_thread(void) {
  g_held_pass = load(&g_passes);
  store(&g_held, 1u);
  const uint64_t begin = arts_get_time_stamp();
  while (load(&g_listed[MSG_EDT_STEAL_ASK]) < askers()) {
    take_in();
    if (gives_up(begin)) {
      fail("asks listed", load(&g_listed[MSG_EDT_STEAL_ASK]), askers());
      return;
    }
  }
}

/* A rank with no EDT would ask for some. */
static bool never_asks(unsigned int *victim, unsigned int *want) {
  (void)victim;
  (void)want;
  return false;
}

static bool ask_hook(unsigned int *victim, unsigned int *want) {
  if (arts_global_rank_id == 0u) {
    store(&g_passes, load(&g_passes) + 1u);
    if (load(&g_hold) != 0u && load(&g_held) == 0u) {
      hold_named_thread();
    }
    return false;
  }
  if (load(&g_asked) != 0u) {
    expect("answers taken as an ask may be made", load(&g_nones_in), 1u);
    store(&g_answered, 1u);
    return false;
  }
  if (load(&g_go) == 0u) {
    return false;
  }
  *victim = 0u;
  *want = arts_global_rank_id + 1u;
  return true;
}

static void step_hook(unsigned int step, arts_guid_t edt, uint64_t value) {
  (void)edt;
  if (count_listed(step, value)) {
    return;
  }
  if (arts_thread_info.role != ARTS_ROLE_PROGRESS ||
      arts_thread_info.group_pos != 0u) {
    fail("the thread of a step, not the named one", arts_thread_info.thread_id,
         arts_node_info.worker_thread_count);
  }
  const uint64_t in = load(&g_asks_in);
  switch (step) {
  case ARTS_STEAL_STEP_ASKED:
    expect("EDTs asked for", value, arts_global_rank_id + 1u);
    expect("asks before this one", load(&g_asked), 0u);
    store(&g_asked, 1u);
    break;
  case ARTS_STEAL_STEP_ASK_IN:
    expect("answers sent as an ask is taken", load(&g_nones), in);
    if (in < ASKERS_MAX) {
      g_ask_pass[in] = load(&g_passes);
    }
    store(&g_asks_in, in + 1u);
    break;
  case ARTS_STEAL_STEP_NONE_SENT:
    expect("the reason of a NONE", value, ARTS_STEAL_NONE_EMPTY);
    store(&g_nones, load(&g_nones) + 1u);
    expect("asks taken as an answer is sent", in, load(&g_nones));
    break;
  case ARTS_STEAL_STEP_NONE_IN:
    store(&g_nones_in, load(&g_nones_in) + 1u);
    break;
  default:
    fail("a step nothing here leads to", step, 0u);
    break;
  }
}
#endif

/* On an asker. */
static void asker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  store(&g_go, 1u);
  reaches(&g_answered, 1u, "answers taken");
}

static void asks_answered(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  expect("asks taken", load(&g_asks_in), askers());
  expect("NONEs sent", load(&g_nones), askers());
  /* Both were listed as the hold ended: two passes, one after the other. */
  if (askers() == 2u) {
    expect("the pass of the first ask", g_ask_pass[0], g_held_pass);
    expect("the pass of the second ask", g_ask_pass[1], g_held_pass + 1u);
  }
  end(paramc, paramv, depc, depv);
}

static void main_ask(void) {
  store(&g_hold, 1u);
  reaches(&g_held, 1u, "rank 0's named thread held");
  const arts_guid_t done = then(asks_answered, askers());
  for (unsigned int r = 1; r <= askers(); r++) {
    edt_on(r, asker, 0u, done);
  }
}

/* ---- kept ---- */

/* An EDT that holds no block, as a gift carries it: no thread installs it here.
 */
static uint64_t *gift_of(unsigned int edts, uint64_t *size) {
  const uint64_t image = sizeof(struct arts_edt_s);
  *size = sizeof(struct arts_msg_edt_steal_give_packet_s) +
          (edts * (sizeof(uint64_t) + image));
  uint64_t *m = (uint64_t *)arts_calloc(1, *size);
  struct arts_msg_edt_steal_give_packet_s *give =
      (struct arts_msg_edt_steal_give_packet_s *)(void *)m;
  arts_fill_packet_header(&give->header, *size, MSG_EDT_STEAL_GIVE);
  give->header.rank = 0u;
  give->edts = edts;
  char *at = (char *)(give + 1);
  for (unsigned int i = 0; i < edts; i++) {
    memcpy(at, &image, sizeof(image));
    at += sizeof(image) + image;
  }
  return m;
}

/* On rank 1, which so knows that the gift is listed before the run ends. */
static void keeps(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  uint64_t size = 0;
  uint64_t *m = gift_of(KEPT, &size);
  arts_steal_receive((const struct arts_msg_header_s *)(const void *)m);
  arts_free(m);
  end(paramc, paramv, depc, depv);
}

static void main_kept(void) { edt_on(1u, keeps, 0u, NULL_GUID); }

/* ---- the answer to an ask ---- */

static bool mode_begins(const char *with);
static bool bytes_late(const struct arts_msg_header_s *packet);
static void bytes_go(unsigned int gift);

/* The named thread's: the asks rank 1 made. */
static unsigned int g_probe_asks;

#ifdef ARTS_DEBUG_INJECTION

static bool mode_is(const char *mode) { return strcmp(g_mode, mode) == 0; }

/* The EDTs an ask is about: on rank 0, and those that went on rank 1. */
static arts_guid_t g_edt[EDTS_MAX];
/* Where the steps of this rank that no check has read begin. */
static uint64_t g_at;

/* paramv: the EDT's number */
static void work(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  report_run(paramv[0]);
}

/* An EDT any worker may run, first queued on this rank. */
static arts_guid_t loose(arts_edt_t body, uint64_t i, uint32_t id,
                         arts_guid_t guid, uint32_t depc,
                         const arts_edt_dep_t *depv) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.id = id;
  h.guid = guid;
  return arts_edt_create(body, 1, &i, depc, depv, &h);
}

static void works(unsigned int n, uint32_t id) {
  for (unsigned int i = 0; i < n; i++) {
    g_edt[i] = loose(work, i, id, NULL_GUID, 0, NULL);
  }
  queued_reaches(n);
}

/* On rank 1. */
static void names(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 0; i < paramc; i++) {
    g_edt[i] = (arts_guid_t)paramv[i];
  }
}

static void names_there(unsigned int n) {
  uint64_t p[EDTS_MAX];
  for (unsigned int i = 0; i < n; i++) {
    p[i] = (uint64_t)g_edt[i];
  }
  (void)pinned(1u, names, n, p, 0, 0u, NULL_GUID);
}

/* paramv: how long */
static void lasts(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  pass_time(paramv[0]);
}

static void gives(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  works(4u, 0u);
  names_there(3u);
  tell(1u, 0u, 2u);
  (void)answered(0u, 2u);
  takes_ask(&g_at);
  joins(&g_at, g_edt[0], FORCED_MEAN_NS);
  joins(&g_at, g_edt[1], FORCED_MEAN_NS);
  given(&g_at, g_edt, 2u);
  expect("EDTs queued after a gift of two", queued(), 2u);
  tell(1u, 0u, 1u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[2], FORCED_MEAN_NS);
}

/* late, late_none.  paramv: the EDT's number.  The first that runs on rank 1
 * keeps the one worker until the other has waited for it. */
static _Atomic(uint64_t) g_first_runs;
static void keeps_worker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  if (arts_get_current_rank() == 1u && load(&g_first_runs) == 0u) {
    store(&g_first_runs, 1u);
    step_reaches(ARTS_STEAL_STEP_INSTALLED, 1u);
    pass_time(20u * MS);
  }
  work(paramc, paramv, depc, depv);
}

static void gives_two(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int i = 0; i < 4u; i++) {
    g_edt[i] = loose(keeps_worker, i, 0u, NULL_GUID, 0, NULL);
  }
  queued_reaches(4u);
  tell(1u, 0u, 2u);
  (void)answered(0u, 2u);
  takes_ask(&g_at);
  joins(&g_at, g_edt[0], FORCED_MEAN_NS);
  joins(&g_at, g_edt[1], FORCED_MEAN_NS);
  given(&g_at, g_edt, 2u);
}

/* paramv: the reason, the EDTs queued, their id */
static void refuses(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  works((unsigned int)paramv[1], (uint32_t)paramv[2]);
  /* What has ended before this body is known to the thread that answers. */
  looks_pass(64u);
  tell(1u, 0u, 1u);
  (void)answered(0u, 1u);
  takes_ask(&g_at);
  none_sent(&g_at, (unsigned int)paramv[0]);
  queued_reaches(paramv[1]);
  expect("EDTs queued after the NONE", queued(), paramv[1]);
}

/* How long the last moves to rank 1 took. */
#define SLOW_MOVE_NS (100u * MS)

/* On rank 1: its first ask made, which knows no trip, the moves before it were
 * slow, and in probe_early before the second; in probe_joins that of the third
 * ask is so too. */
static void moves_were_slow(const struct step *s) {
  if (s->step != ARTS_STEAL_STEP_ASKED) {
    return;
  }
  const unsigned int asks = ++g_probe_asks;
  /* Those with blocks are the second half. */
  const bool early = mode_is("probe_early");
  const unsigned int from =
      early || mode_is("probe_none") || mode_is("probe_other") ? ARTS_STEAL_LAST
                                                               : 0u;
  const unsigned int at = early ? 2u : 1u;
  for (unsigned int i = from; asks == at && i < 2u * ARTS_STEAL_LAST; i++) {
    atomic_store_explicit(
        &arts_node_info.steal_rows[0].ready[i],
        arts_steal_ready_word(arts_get_time_stamp(),
                              SLOW_MOVE_NS / ARTS_STEAL_TICK_NS),
        memory_order_relaxed);
  }
  if (asks == 3u && mode_is("probe_joins")) {
    arts_steal_forced.asked_less =
        (uint32_t)((6u * SLOW_MOVE_NS / 5u) / ARTS_STEAL_TICK_NS);
  }
}

/* Each ask is made a while after its body said so, when the named thread has
 * looked at the worker that ran it.  The third, in probe_early the fourth, and
 * in probe_other the fifth too, waits for longer than sixteen of the slow
 * moves, with nothing for the worker to do. */
static bool asks_when_idle(unsigned int *victim, unsigned int *want) {
  static uint64_t told;
  static uint64_t told_ns;
  const uint64_t now = arts_get_time_stamp();
  if (load(&g_told) != told) {
    told = load(&g_told);
    told_ns = now;
  }
  const bool idles = g_probe_asks == (mode_is("probe_early") ? 3u : 2u) ||
                     (g_probe_asks == 4u && mode_is("probe_other"));
  const uint64_t waits = idles ? 17u * SLOW_MOVE_NS : MS;
  return now - told_ns >= waits && ask_when_told(victim, want);
}

static bool first_is_late(const struct arts_msg_header_s *packet) {
  /* The first gift's bytes alone are late. */
  static bool one_was;
  if (!one_was) {
    one_was = packet->message_type == MSG_EDT_STEAL_TAKE ||
              packet->message_type == MSG_EDT_STEAL_GIVE;
    return bytes_late(packet);
  }
  return false;
}

/* paramv: how many the ask after the probe gets */
static void probed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int then = (unsigned int)paramv[0];
  works(6u, 0u);
  names_there(3u);
  static const unsigned int why[2] = {ARTS_STEAL_NONE_MOVE,
                                      ARTS_STEAL_NONE_SHORT};
  for (unsigned int i = 0; i < 2u; i++) {
    tell(1u, 0u, 2u);
    (void)answered(g_at, 2u);
    takes_ask(&g_at);
    none_sent(&g_at, why[i]);
  }
  tell(1u, 0u, 2u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[0], FORCED_MEAN_NS);
  tell(1u, 0u, 2u);
  (void)answered(g_at, then != 0u ? then : 2u);
  takes_ask(&g_at);
  if (then == 0u) {
    none_sent(&g_at, ARTS_STEAL_NONE_SHORT);
    return;
  }
  for (unsigned int i = 0; i < then; i++) {
    joins(&g_at, g_edt[1u + i], FORCED_MEAN_NS);
  }
  given(&g_at, &g_edt[1], then);
}

/* The two oldest of four read a block, whose bytes do not come with the first
 * of them before rank 1 was told to ask again. */
static void probed_late(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *bytes = NULL;
  const arts_guid_t block =
      arts_db_create(&bytes, MIB, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(bytes, 0, MIB);
  arts_db_release(block);
  const arts_edt_dep_t d = {.guid = block, .mode = DB_MODE_RO};
  for (unsigned int i = 0; i < 4u; i++) {
    g_edt[i] = loose(work, i, 0u, NULL_GUID, i < 2u ? 1u : 0u, &d);
  }
  queued_reaches(4u);
  static const unsigned int why[2] = {ARTS_STEAL_NONE_MOVE,
                                      ARTS_STEAL_NONE_SHORT};
  for (unsigned int i = 0; i < 2u; i++) {
    tell(1u, 0u, 1u);
    (void)answered(g_at, 1u);
    takes_ask(&g_at);
    none_sent(&g_at, why[i]);
  }
  tell(1u, 0u, 1u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[0], FORCED_MEAN_NS);
  tell(1u, 0u, 1u);
  pass_time(20u * MS);
  expect("asks while the probe is out", load(&g_listed[MSG_EDT_STEAL_ASK]), 3u);
  bytes_go(0u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[1], FORCED_MEAN_NS);
}

/* The two oldest of four read a block, whose bytes come late with each of them:
 * the first is asked for before a move was slow, the second as a probe. */
static void probed_early(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *bytes = NULL;
  const arts_guid_t block =
      arts_db_create(&bytes, MIB, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(bytes, 0, MIB);
  arts_db_release(block);
  const arts_edt_dep_t d = {.guid = block, .mode = DB_MODE_RO};
  for (unsigned int i = 0; i < 4u; i++) {
    g_edt[i] = loose(work, i, 0u, NULL_GUID, i < 2u ? 1u : 0u, &d);
  }
  queued_reaches(4u);
  for (unsigned int ask = 0; ask < 4u; ask++) {
    tell(1u, 0u, 1u);
    (void)answered(g_at, 1u);
    takes_ask(&g_at);
    if (ask == 1u || ask == 3u) {
      given_away(&g_at, g_edt[ask / 2u], FORCED_MEAN_NS);
    } else {
      none_sent(&g_at,
                ask == 0u ? ARTS_STEAL_NONE_MOVE : ARTS_STEAL_NONE_SHORT);
    }
  }
  tell(1u, 0u, 1u);
  bytes_go(0u);
  pass_time(20u * MS);
  expect("asks while the probe is out", load(&g_listed[MSG_EDT_STEAL_ASK]), 4u);
  bytes_go(1u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[2], FORCED_MEAN_NS);
}

/* One ask of rank 1 for two EDTs: it gets `n`, from number `at` on, or for 0 a
 * NONE for the reason `why`. */
static void ask_gets(unsigned int at, unsigned int n, unsigned int why) {
  tell(1u, 0u, 2u);
  (void)answered(g_at, n != 0u ? n : 1u);
  takes_ask(&g_at);
  if (n == 0u) {
    none_sent(&g_at, why);
    return;
  }
  for (unsigned int i = 0; i < n; i++) {
    joins(&g_at, g_edt[at + i], arts_steal_forced.mean_ns);
  }
  given(&g_at, &g_edt[at], n);
}

static arts_guid_t made_block(uint64_t size) {
  void *bytes = NULL;
  const arts_guid_t block =
      arts_db_create(&bytes, size, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(bytes, 0, size);
  arts_db_release(block);
  return block;
}

static void other_kind(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (mode_is("probe_none")) {
    works(7u, 0u);
    ask_gets(0u, 0u, ARTS_STEAL_NONE_MOVE);
    ask_gets(0u, 2u, 0u);
    ask_gets(2u, 2u, 0u);
    return;
  }
  /* The oldest one alone has a block. */
  const arts_edt_dep_t d = {.guid = made_block(64u), .mode = DB_MODE_RO};
  g_edt[6] = loose(work, 6u, 0u, NULL_GUID, 1u, &d);
  for (unsigned int i = 0; i < 6u; i++) {
    g_edt[i] = loose(work, i, 0u, NULL_GUID, 0, NULL);
  }
  queued_reaches(7u);
  ask_gets(0u, 0u, ARTS_STEAL_NONE_MOVE);
  ask_gets(0u, 0u, ARTS_STEAL_NONE_SHORT);
  /* It is the youngest now. */
  struct arts_edt_s *edt =
      (struct arts_edt_s *)arts_deque_pop_back(arts_thread_info.my_deque);
  expect("the oldest EDT is the one with a block", edt->guid == g_edt[6], 1u);
  arts_deque_push_front_noted(arts_thread_info.my_deque, edt,
                              arts_steal_note(edt));
  ask_gets(0u, 1u, 0u);
  ask_gets(1u, 2u, 0u);
  ask_gets(3u, 2u, 0u);
}

/* As many EDTs as a gift has room for, and one more; and as many again that may
 * not go, since half of what waits stays.  Each reads as many blocks as one
 * that goes may have, or in full_bytes one large block, which they share: a
 * gift is bounded by what its EDTs hold, whatever goes only once. */
static void fills(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const bool bytes = mode_is("full_bytes");
  const unsigned int fit =
      bytes ? 2u : ARTS_MOVE_BLOCKS_MAX / ARTS_EDT_GIFT_SLOTS_MAX;
  const unsigned int slots = bytes ? 1u : ARTS_EDT_GIFT_SLOTS_MAX;
  arts_edt_dep_t d[ARTS_EDT_GIFT_SLOTS_MAX + 1u];
  memset(d, 0, sizeof(d));
  for (unsigned int s = 0; s < slots; s++) {
    /* Twice this is below the bound, and three times above it. */
    d[s].guid = made_block(bytes ? 3u * (ARTS_MOVE_BYTES_MAX / 8u) : 64u);
    d[s].mode = DB_MODE_RO;
  }
  for (unsigned int i = 0; i <= fit; i++) {
    g_edt[i] = loose(work, i, 0u, NULL_GUID, slots, d);
  }
  queued_reaches(fit + 1u);
  memset(d, 0, sizeof(d));
  for (unsigned int s = 0; s <= ARTS_EDT_GIFT_SLOTS_MAX; s++) {
    d[s].mode = DB_MODE_SCALAR;
  }
  for (unsigned int i = fit + 1u; i < 2u * (fit + 1u); i++) {
    g_edt[i] = loose(work, i, 0u, NULL_GUID, ARTS_EDT_GIFT_SLOTS_MAX + 1u, d);
  }
  queued_reaches(2u * (fit + 1u));
  tell(1u, 0u, fit + 1u);
  (void)answered(0u, fit);
  takes_ask(&g_at);
  for (unsigned int i = 0; i < fit; i++) {
    joins(&g_at, g_edt[i], FORCED_MEAN_NS);
  }
  step_put_back(&g_at, g_edt[fit]);
  given(&g_at, g_edt, fit);
  tell(1u, 0u, 1u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[fit], FORCED_MEAN_NS);
}

static void gives_unknown(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  works(6u, 0u);
  looks_pass(64u);
  tell(1u, 0u, 1u);
  (void)answered(0u, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[0], UINT64_MAX);
  expect("EDTs queued after the gift", queued(), 5u);
}

/* An EDT that names a worker is in no deque, where alone the answer would meet
 * it. */
static void refused_by_hand(void) {
  static const struct {
    const char *what;
    uint16_t worker;
    uint8_t move;
    bool goes;
  } of[] = {
      {"an EDT of no mark may go", 0u, 0u, true},
      {"one that another rank made may go", 0u, ARTS_EDT_MOVE_FROM_AWAY, true},
      {"one that names a worker may go", 1u, 0u, false},
      {"one that is pinned may go", 0u, ARTS_EDT_MOVE_PINNED, false},
      {"one that was given may go", 0u, ARTS_EDT_MOVE_GIVEN, false}};
  for (unsigned int i = 0; i < sizeof(of) / sizeof(of[0]); i++) {
    struct arts_edt_s edt;
    memset((void *)&edt, 0, sizeof(edt));
    edt.edt_type = ARTS_EDT_CPU;
    edt.worker = of[i].worker;
    edt.move = of[i].move;
    expect(of[i].what, arts_move_may_go(&edt, ARTS_NET_MSG_MAX), of[i].goes);
  }
}

static void puts_back(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const bool named = mode_is("refuse_named");
  const bool masked = mode_is("refuse_masked");
  if (named) {
    const uint64_t i = 0u;
    g_edt[0] = pinned(0u, work, 1, &i, 0, 0u, NULL_GUID);
    refused_by_hand();
  } else if (masked || mode_is("refuse_reserved")) {
    g_edt[0] =
        loose(work, 0u, 0u, arts_guid_reserve(ARTS_GUID_EDT, 0u), 0, NULL);
    if (masked) {
      g_edt[1] = loose(work, 1u, 0u, NULL_GUID, 0, NULL);
    }
  } else {
    arts_edt_dep_t d[ARTS_EDT_GIFT_SLOTS_MAX + 1u];
    memset(d, 0, sizeof(d));
    for (unsigned int s = 0; s <= ARTS_EDT_GIFT_SLOTS_MAX; s++) {
      d[s].mode = DB_MODE_SCALAR;
    }
    g_edt[0] = loose(work, 0u, 0u, NULL_GUID, ARTS_EDT_GIFT_SLOTS_MAX + 1u, d);
  }
  const uint64_t n = named ? 0u : masked ? 2u : 1u;
  queued_reaches(n);
  tell(1u, 0u, 1u);
  (void)answered(0u, 1u);
  takes_ask(&g_at);
  none_sent(&g_at, named ? ARTS_STEAL_NONE_EMPTY : ARTS_STEAL_NONE_HELD);
  expect("EDTs queued after the NONE", queued(), n);
}

/* On rank 1's one worker: takes the gift in, and has rank 0 ask for it.
 * paramv: the EDT */
static void gets(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  g_edt[0] = (arts_guid_t)paramv[0];
  ask_here(0u, 1u);
  reaches(&g_taken_in, 1u, "answers taken in");
  asked_and_got(&g_at, 1u, 1u);
  expect("EDTs queued on the rank that got one", queued(), 1u);
  tell(0u, 1u, 1u);
  (void)answered(g_at, 1u);
  takes_ask(&g_at);
  none_sent(&g_at, ARTS_STEAL_NONE_HELD);
  expect("EDTs queued after the NONE", queued(), 1u);
}

/* Leaves rank 0's worker to the ask that `gets` sends for. */
static void gives_one(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  works(1u, 0u);
  const uint64_t p[1] = {(uint64_t)g_edt[0]};
  (void)pinned(1u, gets, 1, p, 0, 0u, NULL_GUID);
  (void)answered(0u, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[0], FORCED_MEAN_NS);
}

/* How long the two EDTs have been queued as the first is asked for. */
#define SEEN_NS (40u * MS)

/* Everything but the stay is forced.  The end is watched from the named
 * thread's first look at it after the push, at whatever time that thread comes
 * to make it: after `begin`, and no later than `watched`.  The stay is half of
 * the time from there to the moment the ask is judged, so these two bound it.
 */
static void stays_seen(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  works(3u, 0u);
  names_there(2u);
  looks_pass(1u);
  const uint64_t watched = arts_get_time_stamp();
  pass_time(SEEN_NS);
  for (unsigned int i = 0; i < 2u; i++) {
    const uint64_t before = arts_get_time_stamp();
    tell(1u, 0u, 1u);
    (void)answered(g_at, 1u);
    takes_ask(&g_at);
    given_away(&g_at, g_edt[i], FORCED_MEAN_NS);
    if (arts_test_status() != 0) {
      return;
    }
    const uint64_t most = (arts_get_time_stamp() - begin) / 2u;
    const uint64_t stay = g_wait_ns[i];
    if (stay > most || stay < (before - watched) / 2u) {
      fail("the stay of an EDT where no worker takes, ns", stay, most);
    }
  }
  expect("EDTs judged", load(&g_waits), 2u);
}

#define TICK_NS 100000u
#define TICKS 100u
static uint64_t g_ticks;
static uint64_t g_ticks_from;
static uint64_t g_ticks_passes; /* of the named thread, at the last of them */
static uint64_t g_ticks_seen;   /* those between which it passed */
static bool g_ticks_told;
static _Atomic(uint64_t) g_idles;
static uint64_t g_idles_before;
static bool g_ticks_judged;

static void count_idles(unsigned int point) {
  if (point == ARTS_STEAL_ROW_IDLE) {
    store(&g_idles, load(&g_idles) + 1u);
  }
}

static void judge_ticks(void) {
  g_ticks_judged = true;
  expect("times the worker went idle", load(&g_idles), g_idles_before);
  takes_ask(&g_at);
  if (arts_test_status() != 0 || load(&g_steps) == g_at) {
    return;
  }
  const uint64_t taken = g_at;
  g_edt[0] = g_step[g_at].edt;
  given_away(&g_at, g_edt[0], ANY);
  if (arts_test_status() == 0) {
    const uint64_t mean = g_step[taken].value;
    /* Bodies that lasted longer, one that opened a connection or lost its CPU,
     * count in full: at most four times as much among those the mean keeps as
     * among all. */
    const uint64_t all = (arts_get_time_stamp() - g_ticks_from) / g_ticks;
    if (mean < 90000u || (mean > 200000u && mean > 4u * all)) {
      fail("the mean of bodies of 100 us, ns", mean, TICK_NS);
    }
  }
  names_there(1u);
}

/* Follows itself on rank 0 until the ask is answered, so that its worker always
 * has a next one and the eldest stay queued. */
static void tick(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 0u) {
    report_run(paramv[0]);
    return;
  }
  if (g_ticks_judged) {
    return;
  }
  if (steps_of(ARTS_STEAL_STEP_GIVEN, 0u) +
          steps_of(ARTS_STEAL_STEP_NONE_SENT, 0u) !=
      0u) {
    judge_ticks();
    return;
  }
  /* The ask is worth its answer once the thread that gives it has looked at
   * enough of these bodies. */
  g_ticks++;
  const uint64_t passes = load(&g_free_passes);
  g_ticks_seen += passes >= g_ticks_passes + 2u ? 1u : 0u;
  g_ticks_passes = passes;
  if (!g_ticks_told && g_ticks >= TICKS && g_ticks_seen >= TICKS / 2u) {
    g_ticks_told = true;
    tell(1u, 0u, 1u);
  }
  if (g_ticks * TICK_NS > WAIT_NS) {
    fail("no answer to an ask; bodies", g_ticks, TICKS);
    g_ticks_judged = true;
    return;
  }
  pass_time(TICK_NS);
  (void)loose(tick, 0u, 0u, NULL_GUID, 0, NULL);
}

static void ticks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  g_idles_before = load(&g_idles);
  g_ticks_from = arts_get_time_stamp();
  for (unsigned int i = 0; i < 8u; i++) {
    (void)loose(tick, 0u, 0u, NULL_GUID, 0, NULL);
  }
}

/* paramv: their id */
static void gives_by_kind(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  works(4u, (uint32_t)paramv[0]);
  names_there(1u);
  looks_pass(64u);
  tell(1u, 0u, 1u);
  (void)answered(0u, 1u);
  takes_ask(&g_at);
  given_away(&g_at, g_edt[0], arts_steal_forced.mean_ns);
  expect("EDTs queued after the gift", queued(), 3u);
}

/* paramv: the EDTs queued, and how many go in the one gift */
static void sizes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);

static void probed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]);
static void probed_late(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]);
static void probed_early(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]);
static void other_kind(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]);
static void fills(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);
static void gives_unknown(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]);

/* One of the modes that ask rank 0.  A time of 0 is measured. */
struct giver {
  const char *mode;
  arts_edt_t body; /* on rank 0's one worker */
  uint64_t param[3];
  uint64_t mean_ns, move_ns, stay_ns;
  unsigned int before; /* bodies of param[2]'s kind that end before it, */
  uint64_t before_ns;  /* and how long they last */
  unsigned int edts;   /* numbered from 0, of which */
  unsigned int gone;   /* the first so many run on rank 1 */
  unsigned int want;   /* of the one ask; 0: 1, or the body's own asks */
};
#define USUAL                                                                  \
  .mean_ns = FORCED_MEAN_NS, .move_ns = FORCED_MOVE_NS,                        \
  .stay_ns = FORCED_STAY_NS
static const struct giver giver[] = {
    {"give", gives, USUAL, .edts = 4u, .gone = 3u},
    {"late", gives_two, USUAL, .edts = 4u, .gone = 2u, .want = 2u},
    {"late_none", gives_two, USUAL, .edts = 4u, .gone = 2u, .want = 2u},
    {"reason_move", refuses, .param = {ARTS_STEAL_NONE_MOVE, 2u, 0u},
     .mean_ns = FORCED_MEAN_NS, .stay_ns = FORCED_STAY_NS, .edts = 2u},
    /* A rank knows its mean body from the eighth on. */
    {"mean_unknown", gives_unknown, .move_ns = FORCED_MOVE_NS,
     .stay_ns = FORCED_STAY_NS, .before = 7u, .before_ns = 1000u, .edts = 6u,
     .gone = 1u},
    {"full", fills, USUAL, .edts = 10u, .gone = 5u, .want = 5u},
    {"full_bytes", fills, USUAL, .edts = 6u, .gone = 3u, .want = 3u},
    {"reason_empty", refuses, .param = {ARTS_STEAL_NONE_EMPTY, 0u, 0u}, USUAL},
    {"reason_short", refuses, .param = {ARTS_STEAL_NONE_SHORT, 2u, 0u},
     .mean_ns = FORCED_MEAN_NS, .move_ns = FORCED_MOVE_NS,
     .stay_ns = FORCED_MOVE_NS - 1u, .edts = 2u},
    {"refuse_named", puts_back, USUAL, .edts = 1u},
    {"refuse_reserved", puts_back, USUAL, .edts = 1u},
    {"refuse_slots", puts_back, USUAL, .edts = 1u},
    {"refuse_masked", puts_back, USUAL, .edts = 2u},
    {"refuse_given", gives_one, USUAL, .edts = 1u, .gone = 1u},
    {"never_idle", ticks, .move_ns = FORCED_MOVE_NS, .stay_ns = FORCED_STAY_NS,
     .edts = 1u, .gone = 1u},
    {"stay_seen", stays_seen, .mean_ns = FORCED_MEAN_NS,
     .move_ns = FORCED_MOVE_NS, .edts = 3u, .gone = 2u},
    {"probe_clears", probed, .param = {2u}, .mean_ns = FORCED_MEAN_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 6u, .gone = 3u, .want = 2u},
    {"probe_joins", probed, .param = {0u}, .mean_ns = FORCED_MEAN_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 6u, .gone = 1u, .want = 2u},
    {"probe_out", probed_late, .mean_ns = FORCED_MEAN_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 4u, .gone = 2u},
    {"probe_early", probed_early, .mean_ns = FORCED_MEAN_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 4u, .gone = 3u},
    /* A body longer than the stay: no EDT goes but those asked for. */
    {"probe_none", other_kind, .mean_ns = SLOW_MOVE_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 7u, .gone = 4u, .want = 2u},
    {"probe_other", other_kind, .mean_ns = SLOW_MOVE_NS,
     .stay_ns = SLOW_MOVE_NS / 2u, .edts = 7u, .gone = 5u, .want = 2u},
    {"kinds_back", gives_by_kind, .param = {2u, 0u, 2u}, USUAL, .edts = 4u,
     .gone = 1u},
    /* One EDT waits half as long as a body lasts. */
    {"factor_goes", sizes, .param = {1u, 1u}, .mean_ns = MS, .move_ns = MS / 4u,
     .stay_ns = MS / 2u, .edts = 1u, .gone = 1u, .want = 1u},
    {"ends_untaken", sizes, .param = {4u, 1u}, .mean_ns = 1000u,
     .move_ns = FORCED_MOVE_NS, .stay_ns = FORCED_MOVE_NS, .edts = 4u,
     .gone = 1u, .want = 1u},
    {"factor_stays", sizes, .param = {1u, 0u}, .mean_ns = MS,
     .move_ns = (MS / 4u) + 1u, .stay_ns = MS / 2u, .edts = 1u, .want = 1u},
    {"default_goes", sizes, .param = {1u, 1u}, .mean_ns = MS,
     .move_ns = MS / 4u, .stay_ns = MS / 2u, .edts = 1u, .gone = 1u,
     .want = 1u},
    {"default_stays", sizes, .param = {1u, 0u}, .mean_ns = MS,
     .move_ns = MS / 4u, .stay_ns = 3u * (MS / 8u), .edts = 1u, .want = 1u},
    {"once_goes", sizes, .param = {1u, 1u}, .mean_ns = MS, .move_ns = MS / 4u,
     .stay_ns = 3u * (MS / 8u), .edts = 1u, .gone = 1u, .want = 1u},
    /* Half of what waits at most, and more than was asked for while the bodies
     * together are shorter than four times the move. */
    {"half", sizes, .param = {10u, 5u}, USUAL, .edts = 10u, .gone = 5u,
     .want = 8u},
    {"grows", sizes, .param = {100u, 8u}, .mean_ns = FORCED_MOVE_NS / 2u,
     .move_ns = FORCED_MOVE_NS, .stay_ns = FORCED_STAY_NS, .edts = 100u,
     .gone = 8u, .want = 1u},
    {"grows_block", sizes, .param = {40u, 2u}, .mean_ns = FORCED_MOVE_NS / 2u,
     .move_ns = FORCED_MOVE_NS, .stay_ns = FORCED_STAY_NS, .edts = 40u,
     .gone = 2u, .want = 1u},
};

/* The entry of this run's mode, or NULL. */
static const struct giver *giver_mode(void) {
  for (size_t i = 0; i < sizeof(giver) / sizeof(giver[0]); i++) {
    if (mode_is(giver[i].mode)) {
      return &giver[i];
    }
  }
  return NULL;
}

static void sizes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int n = (unsigned int)paramv[0];
  const unsigned int go = (unsigned int)paramv[1];
  const bool blocks = mode_is("grows_block");
  if (blocks) {
    void *bytes = NULL;
    const arts_guid_t block =
        arts_db_create(&bytes, 64u, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
    memset(bytes, 0, 64u);
    arts_db_release(block);
    const arts_edt_dep_t d = {.guid = block, .mode = DB_MODE_RO};
    for (unsigned int i = 0; i < n; i++) {
      g_edt[i] = loose(work, i, 0u, NULL_GUID, i == go ? 1u : 0u, &d);
    }
    queued_reaches(n);
  } else {
    works(n, 0u);
  }
  tell(1u, 0u, giver_mode()->want);
  (void)answered(0u, go);
  takes_ask(&g_at);
  for (unsigned int i = 0; i < go; i++) {
    joins(&g_at, g_edt[i], arts_steal_forced.mean_ns);
  }
  if (go == 0u) {
    none_sent(&g_at, ARTS_STEAL_NONE_SHORT);
  } else {
    given(&g_at, g_edt, go);
  }
  expect("EDTs queued after the answer", queued(), n - go);
}

/* On rank 1.  paramv: the event each completes */
static void makes_three(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t none = 0u;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.id = 2u;
  h.completion_event = (arts_guid_t)paramv[0];
  for (unsigned int i = 0; i < 3u; i++) {
    (void)arts_edt_create(lasts, 1, &none, 0, NULL, &h);
  }
}

/* On rank 0, after every EDT of the test.  paramv: the event the end waits
 * for */
static void giver_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const struct giver *m = giver_mode();
  answers_in();
  for (unsigned int i = 0; i < m->edts; i++) {
    ran_once_on(i, i >= m->gone ? 0u : 1u);
  }
  if (mode_is("refuse_given")) {
    asked_and_got(&g_at, 1u, 0u);
  }
  steps_end("the rank asked", g_at);
  counts_are_the_steps();
  if (mode_is("kinds_back")) {
    expect("EDTs of the kind counted on the giver, all ended", kind_queued(2u),
           0u);
    (void)pinned(1u, makes_three, 1, paramv, 0, 0u, (arts_guid_t)paramv[0]);
    queued_reaches(3u);
    kind_reaches(2u, 3u);
  }
}

/* On rank 1, then too. */
static void asker_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  answers_in();
  if (mode_is("give")) {
    asked_and_got(&g_at, 2u, 2u);
    asked_and_got(&g_at, 1u, 1u);
  } else if (mode_is("stay_seen")) {
    asked_and_got(&g_at, 1u, 1u);
    asked_and_got(&g_at, 1u, 1u);
  } else if (mode_is("probe_out")) {
    for (unsigned int i = 0; i < 4u; i++) {
      asked_and_got(&g_at, 1u, i >= 2u ? 1u : 0u);
    }
  } else if (mode_is("probe_early")) {
    asked_and_got(&g_at, 1u, 0u);
    asked_and_got(&g_at, 1u, 1u);
    asked_and_got(&g_at, 1u, 0u);
    asked_and_got(&g_at, 1u, 1u);
    asked_and_got(&g_at, 1u, 1u);
  } else if (mode_is("probe_none")) {
    asked_and_got(&g_at, 2u, 0u);
    asked_and_got(&g_at, 2u, 2u);
    asked_and_got(&g_at, 2u, 2u);
  } else if (mode_is("probe_other")) {
    asked_and_got(&g_at, 2u, 0u);
    asked_and_got(&g_at, 2u, 0u);
    asked_and_got(&g_at, 2u, 1u);
    asked_and_got(&g_at, 2u, 2u);
    asked_and_got(&g_at, 2u, 2u);
  } else if (mode_begins("full")) {
    asked_and_got(&g_at, giver_mode()->want, giver_mode()->want - 1u);
    asked_and_got(&g_at, 1u, 1u);
  } else if (mode_begins("probe_")) {
    asked_and_got(&g_at, 2u, 0u);
    asked_and_got(&g_at, 2u, 0u);
    asked_and_got(&g_at, 2u, 1u);
    asked_and_got(&g_at, 2u, mode_is("probe_clears") ? 2u : 0u);
  } else if (!mode_is("refuse_given")) {
    asked_and_got(&g_at, giver_mode()->want == 0u ? 1u : giver_mode()->want,
                  giver_mode()->gone);
  }
  steps_end("the asker", g_at);
  counts_are_the_steps();
  if (mode_is("kinds_back")) {
    expect("EDTs of the kind counted on the asker, all ended", kind_queued(2u),
           0u);
  }
}

static void main_giver(const struct giver *m) {
  if (arts_get_workers_per_rank() != 1u) {
    fail("the workers of a rank", arts_get_workers_per_rank(), 1u);
    arts_shutdown();
    return;
  }
  const arts_guid_t group = after(1u);
  /* kinds_back: three EDTs more, and the one that makes them. */
  const arts_guid_t judged = then(end, mode_is("kinds_back") ? 6u : 2u);
  const uint64_t p[1] = {(uint64_t)judged};
  arts_add_dependence(group, pinned(0u, giver_judged, 1, p, 1, 0u, judged), 0,
                      DB_MODE_SCALAR);
  arts_add_dependence(group, pinned(1u, asker_judged, 0, NULL, 1, 0u, judged),
                      0, DB_MODE_SCALAR);
  /* Behind this body on the same worker, in this order. */
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  h.worker = 0u;
  h.group = group;
  h.id = (uint32_t)m->param[2];
  for (unsigned int i = 0; i < m->before; i++) {
    (void)arts_edt_create(lasts, 1, &m->before_ns, 0, NULL, &h);
  }
  (void)arts_edt_create(m->body, 3, m->param, 0, NULL, &h);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void force_mode(const struct giver *m) {
  force_and_record();
  arts_steal_forced.mean_ns = m->mean_ns;
  arts_steal_forced.move_ns = m->move_ns;
  arts_steal_forced.stay_ns = m->stay_ns;
  const bool asks = rank_to_be() == 1u;
  if (mode_is("probe_out")) {
    arts_dispatch_aside_hook = first_is_late;
  } else if (mode_is("probe_early")) {
    arts_dispatch_aside_hook = bytes_late;
  }
  if (mode_is("never_idle")) {
    arts_steal_row_hook = count_idles;
  } else if (mode_begins("probe_") && asks) {
    g_at_step = moves_were_slow;
    arts_steal_ask_hook = asks_when_idle;
  } else if (mode_begins("late")) {
    arts_steal_forced.long_ns = mode_is("late") ? 5u * MS : 100000u * MS;
  }
}

/* ---- the frame of the modes below ---- */

/* An EDT any worker of `rank` may run. */
static arts_guid_t loose_on(unsigned int rank, arts_edt_t body, uint32_t paramc,
                            const uint64_t *paramv, uint32_t depc,
                            const arts_edt_dep_t *depv, uint32_t id) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.id = id;
  return arts_edt_create(body, paramc, paramv, depc, depv, &h);
}

/* On one worker of a rank, by number. */
static arts_guid_t pinned_to(unsigned int rank, unsigned int worker,
                             arts_edt_t body, uint32_t paramc,
                             const uint64_t *paramv, arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.worker = worker;
  h.group = group;
  return arts_edt_create(body, paramc, paramv, 0, NULL, &h);
}

static void ends_of_group(arts_guid_t group) {
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* A group; when it has ended, `judges[r]` on each of the first `n` ranks, NULL
 * for none; and then the end of the run. */
static arts_guid_t judged_group(const arts_edt_t *judges, unsigned int n) {
  unsigned int count = 0;
  for (unsigned int r = 0; r < n; r++) {
    count += judges[r] != NULL ? 1u : 0u;
  }
  const arts_guid_t group = after(1u);
  const arts_guid_t judged = then(end, count);
  for (unsigned int r = 0; r < n; r++) {
    if (judges[r] != NULL) {
      arts_add_dependence(group, pinned(r, judges[r], 0, NULL, 1, 0u, judged),
                          0, DB_MODE_SCALAR);
    }
  }
  return group;
}

/* ---- a rank that asks of itself ---- */

#define OWN_EDTS 200u
#define OWN_NS 200000u

/* paramv: the EDT's number */
static void lasts_and_reports(uint32_t paramc, const uint64_t *paramv,
                              uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  pass_time(OWN_NS);
  if (paramv[0] == OWN_EDTS / 2u && arts_get_current_rank() == 0u) {
    /* The newest run first: the older half still waits. */
    step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
  }
  report_run(paramv[0]);
}

/* On rank 0. */
static void spreads(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (uint64_t i = 0; i < OWN_EDTS; i++) {
    (void)loose(lasts_and_reports, i, 0u, NULL_GUID, 0, NULL);
  }
}

static void own_ran(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t away = 0;
  for (unsigned int i = 0; i < OWN_EDTS; i++) {
    expect("times an EDT ran", load(&g_runs[i]), 1u);
    away += load(&g_ran_on[i]) != 0u ? 1u : 0u;
  }
  arts_printf("edt_steal %s: %llu of %u EDTs ran on another rank\n", g_mode,
              (unsigned long long)away, OWN_EDTS);
  if (away == 0u) {
    fail("EDTs that ran on another rank", away, 1u);
  }
}

/* On rank 1: its asks and their answers, one after another. */
static void own_asked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t n = load(&g_steps);
  bool out = false;
  uint64_t asks = 0;
  uint64_t gifts = 0;
  uint64_t widest_ask = 0;
  uint64_t widest = 0;   /* the most EDTs of a gift, */
  uint64_t after_it = 0; /* and the asks after the first such gift */
  for (uint64_t i = 0; i < n; i++) {
    switch (g_step[i].step) {
    case ARTS_STEAL_STEP_ASKED:
      expect("an ask with an ask out", out, 0u);
      out = true;
      asks++;
      after_it++;
      widest_ask = g_step[i].value > widest_ask ? g_step[i].value : widest_ask;
      break;
    case ARTS_STEAL_STEP_NONE_IN:
    case ARTS_STEAL_STEP_GIFT_IN:
      expect("an answer with an ask out", out, 1u);
      out = false;
      if (g_step[i].step == ARTS_STEAL_STEP_GIFT_IN) {
        gifts++;
        expect("the first answer is a gift", asks == 1u, 0u);
        if (i + 1u < n) {
          expect("the step after a gift is taken in", g_step[i + 1u].step,
                 ARTS_STEAL_STEP_INSTALLED);
        }
      }
      break;
    case ARTS_STEAL_STEP_INSTALLED:
      if (g_step[i].value > widest) {
        widest = g_step[i].value;
        after_it = 0;
      }
      break;
    default:
      break;
    }
  }
  arts_printf("edt_steal %s: %llu asks, the widest for %llu; %llu gifts, the "
              "largest of %llu EDTs\n",
              g_mode, (unsigned long long)asks, (unsigned long long)widest_ask,
              (unsigned long long)gifts, (unsigned long long)widest);
  if (gifts == 0u) {
    fail("gifts", 0u, 1u);
  }
  if (mode_is("own_wide") &&
      (widest_ask < 2u || widest < 2u || after_it == 0u)) {
    fail("asks after the largest gift; its EDTs, want 2", after_it, widest);
  }
}

static void main_own(void) {
  static const arts_edt_t judges[2] = {own_ran, own_asked};
  const arts_guid_t group = judged_group(judges, 2u);
  (void)pinned_to(0u, 0u, spreads, 0, NULL, group);
  ends_of_group(group);
}

/* The asks of each rank that reached this one. */
static _Atomic(uint64_t) g_asks_of[4];
static bool note_asker(const struct arts_msg_header_s *packet) {
  if (packet->message_type == MSG_EDT_STEAL_ASK && packet->rank < 4u) {
    (void)atomic_fetch_add_explicit(&g_asks_of[packet->rank], 1u,
                                    memory_order_release);
  }
  return false;
}

static void brief(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

/* On rank 0: some time from which on every other rank asks. */
static void rests(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int r = 1; r < arts_global_rank_count; r++) {
    reaches(&g_asks_of[r], 2u, "asks of an idle rank");
  }
  /* Ten pauses lead to the longest one; the asks go on after it. */
  for (unsigned int r = 1; r < arts_global_rank_count; r++) {
    reaches(&g_asks_of[r], 2u + 10u + 3u, "asks of a rank idle for long");
  }
  for (unsigned int i = 0; i < 50u; i++) {
    for (unsigned int r = 1;
         mode_is("idle_broken") && r < arts_global_rank_count; r++) {
      (void)pinned_to(r, 0u, brief, 0, NULL, arts_current_group());
    }
    pass_time(MS);
  }
}

/* A rank with nothing to do: how many asks are due in the time they took.  The
 * first NONE of each peer is what teaches its trip. */
static void idle_asked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t peers = arts_global_rank_count - 1u;
  uint64_t asks = 0;
  uint64_t nones = 0;
  uint64_t first = 0;
  uint64_t last = 0;
  for (uint64_t i = 0; i < load(&g_steps); i++) {
    if (g_step[i].step == ARTS_STEAL_STEP_ASKED) {
      last = g_step_ns[i];
      first = asks++ == 0u ? last : first;
    } else if (g_step[i].step == ARTS_STEAL_STEP_NONE_IN) {
      expect("whether a NONE counts towards a pause", g_step[i].value,
             nones++ < peers ? 0u : 1u);
    }
  }
  /* One round that only teaches the trips, one before the first pause, and one
   * after each pause that has ended. */
  uint64_t rounds = 2u;
  uint64_t pause = 20000u;
  for (uint64_t t = pause; t <= last - first; t += pause) {
    pause = 2u * pause < 10u * MS ? 2u * pause : 10u * MS;
    rounds++;
  }
  arts_printf("edt_steal %s: rank %u: %llu asks in %llu us\n", g_mode,
              arts_global_rank_id, (unsigned long long)asks,
              (unsigned long long)((last - first) / 1000u));
  if (asks == 0u || asks > peers * rounds) {
    fail("asks of an idle rank", asks, peers * rounds);
  }
}

static void main_idle(void) {
  arts_edt_t judges[4] = {NULL, idle_asked, idle_asked, idle_asked};
  const arts_guid_t group = judged_group(
      judges, arts_global_rank_count < 4u ? arts_global_rank_count : 4u);
  (void)pinned_to(0u, 0u, rests, 0, NULL, group);
  ends_of_group(group);
}

/* ---- the long body as the asker reads it ---- */

/* On rank 1: a chain of bodies without a gap, then nothing.  The first ask
 * after it, and the time its worker went idle. */
static _Atomic(uint64_t) g_chain_ended;
static _Atomic(uint64_t) g_idle_at;
static _Atomic(uint64_t) g_asked_at;
static _Atomic(uint64_t) g_chain_holds;
static uint64_t g_chain_from;
static uint64_t g_serial_ns;

static void note_idle(unsigned int point) {
  if (point == ARTS_STEAL_ROW_IDLE && load(&g_chain_ended) != 0u &&
      load(&g_idle_at) == 0u) {
    store(&g_idle_at, arts_get_time_stamp());
  }
}

static void note_ask(const struct step *s) {
  if (arts_global_rank_id != 1u) {
    return;
  }
  if (s->step == ARTS_STEAL_STEP_ASKED && load(&g_idle_at) != 0u &&
      load(&g_asked_at) == 0u) {
    store(&g_asked_at, arts_get_time_stamp());
  }
  /* late_looks: rank 0, which has nothing to do, has asked. */
  if (s->step == ARTS_STEAL_STEP_ASK_IN && load(&g_chain_holds) == 1u) {
    store(&g_chain_holds, 2u);
    reaches(&g_chain_ended, 1u, "the chain's end");
  }
}

#define SERIAL_ID 1u
#define FLAT_ID 2u
#define SERIAL_NS (100u * MS)

/* paramv: how long each lasts, how long the chain */
static void flat(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  pass_time(paramv[0]);
  if (arts_get_time_stamp() - g_chain_from < paramv[1]) {
    (void)loose_on(1u, flat, paramc, paramv, 0, NULL, FLAT_ID);
    return;
  }
  if (mode_is("own_after_serial")) {
    /* Rank 0's worker waits for it to be queued there. */
    (void)loose_on(0u, lasts, 1, (const uint64_t[]){0u}, 0, NULL, 0u);
  }
  store(&g_chain_ended, 1u);
}

static void serial(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  pass_time(SERIAL_NS);
  g_chain_from = arts_get_time_stamp();
  g_serial_ns = g_chain_from - begin;
  const uint64_t p[2] = {100000u, 6u * g_serial_ns};
  (void)loose_on(1u, flat, 2, p, 0, NULL, FLAT_ID);
}

/* late_looks, on rank 1's second worker, whose one body it is until all is
 * over: the first worker runs the chain while the named thread stands still. */
static void unseen(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  store(&g_chain_holds, 1u);
  reaches(&g_chain_holds, 2u, "the named thread held");
  g_chain_from = arts_get_time_stamp();
  const uint64_t p[2] = {20000u, SERIAL_NS};
  (void)loose_on(1u, flat, 2, p, 0, NULL, FLAT_ID);
  reaches(&g_asked_at, 1u, "the ask after the chain");
}

/* Rank 0's worker is in a body until rank 1 has asked after its chain: neither
 * does rank 0 ask, nor has it a mean body to give by. */
static void outlasts_chain(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  while (queued() == 0u) {
    if (gives_up(begin)) {
      fail("the chain's end", 0u, 1u);
      return;
    }
  }
  step_reaches(ARTS_STEAL_STEP_ASK_IN,
               steps_of(ARTS_STEAL_STEP_ASK_IN, 0u) + 1u);
}

static void chain_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  reaches(&g_asked_at, 1u, "the ask after the chain");
  const uint64_t asked = load(&g_asked_at);
  const uint64_t idle = load(&g_idle_at);
  if (asked == 0u || idle == 0u) {
    fail("the ask after the chain", asked, 1u);
    return;
  }
  /* A long body of a seventh of the serial one, or of all that the looks
   * missed, would make it three times that. */
  const uint64_t most =
      mode_is("late_looks") ? SERIAL_NS / 2u : g_serial_ns / 5u;
  arts_printf("edt_steal %s: asked %llu us after going idle\n", g_mode,
              (unsigned long long)((asked - idle) / 1000u));
  if (asked - idle > most) {
    fail("the time from idle to the ask, ns", asked - idle, most);
  }
}

static void main_chain(void) {
  static const arts_edt_t judges[2] = {NULL, chain_judged};
  const arts_guid_t group = judged_group(judges, 2u);
  if (mode_is("late_looks")) {
    (void)pinned_to(1u, 1u, unseen, 0, NULL, group);
  } else {
    (void)pinned_to(0u, 0u, outlasts_chain, 0, NULL, group);
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 1u;
    h.worker = 0u;
    h.id = SERIAL_ID;
    h.group = group;
    (void)arts_edt_create(serial, 0, NULL, 0, NULL, &h);
  }
  ends_of_group(group);
}

/* ---- a HARM ---- */

/* On rank 1. */
static _Atomic(uint64_t) g_let_go;   /* a body of another worker may end */
static _Atomic(uint64_t) g_ran_here; /* the bodies of `work_here` */
static _Atomic(uint64_t) g_marked;   /* a gift's marks stand, uncounted */

/* paramv: the EDT's number */
static void work_here(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  work(paramc, paramv, depc, depv);
  store(&g_ran_here, load(&g_ran_here) + 1u);
}

/* On rank 0.  paramv: the first number, how many, the worker plus one that they
 * name, or 0 */
static void makes_there(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  for (uint64_t i = paramv[0]; i < paramv[0] + paramv[1]; i++) {
    if (paramv[2] != 0u) {
      (void)pinned_to(1u, (unsigned int)paramv[2] - 1u, work_here, 1, &i,
                      arts_current_group());
    } else {
      (void)loose_on(1u, work_here, 1, &i, 0, NULL, 0u);
    }
  }
}

static void make_there(uint64_t first, uint64_t n, uint64_t worker_plus_one) {
  const uint64_t p[3] = {first, n, worker_plus_one};
  (void)pinned(0u, makes_there, 3, p, 0, 0u, NULL_GUID);
}

static void harms_are(uint64_t n) {
  looks_pass(64u);
  expect("HARMs", steps_of(ARTS_STEAL_STEP_HARM, 0u), n);
}

/* As a thread that queues an EDT while a gift runs. */
static void counts_harm(void) {
  store(&arts_thread_info.steal_row->harms,
        load(&arts_thread_info.steal_row->harms) + 1u);
}

/* harm_late, on rank 1 behind the gift: a thread that queued an EDT while the
 * gift ran counts its HARM after all is over.  It is this one, in its own
 * row. */
static void counts_late(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  while (atomic_load_explicit(&arts_steal_shared.gift_open,
                              memory_order_acquire) != 0u) {
    if (gives_up(begin)) {
      fail("the word is still open", 1u, 0u);
      return;
    }
  }
  counts_harm();
  step_reaches(ARTS_STEAL_STEP_HARM, 1u);
}

/* The body of the EDT that goes to rank 1.  paramv: its number, an EDT there
 * that waits for it, or 0 */
static void harmed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 1u) {
    report_run(paramv[0]);
    return;
  }
  if (mode_is("harm") || mode_is("harm_zero")) {
    make_there(1u, 1u, 0u);
    step_reaches(ARTS_STEAL_STEP_HARM, 1u);
    make_there(2u, 2u, 0u);
    queued_reaches(3u);
    harms_are(1u);
  } else if (mode_is("harm_own")) {
    const uint64_t i = 1u;
    (void)loose_on(1u, work_here, 1, &i, 0, NULL, 0u);
    queued_reaches(1u);
    harms_are(0u);
  } else if (mode_is("harm_named")) {
    make_there(1u, 1u, (uint64_t)arts_get_current_worker() + 1u);
    step_reaches(ARTS_STEAL_STEP_HARM, 1u);
    harms_are(1u);
    store(&g_let_go, 1u);
  } else if (mode_is("harm_late")) {
    (void)pinned(1u, counts_late, 0, NULL, 0, 0u, NULL_GUID);
  } else if (mode_is("harm_short")) {
    arts_edt_satisfy_slot((arts_guid_t)paramv[1], 0, NULL_GUID, DB_MODE_SCALAR);
  } else if (mode_is("halved") && paramv[0] == 0u) {
    make_there(1u, 1u, 0u);
    step_reaches(ARTS_STEAL_STEP_HARM, 1u);
  }
  report_run(paramv[0]);
}

/* On rank 0.  paramv: the number of the EDT to give, one there that waits for
 * it, or 0 */
static void gives_harm(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  (void)loose_on(0u, harmed, paramc, paramv, 0, NULL, 0u);
  queued_reaches(1u);
  const uint64_t from = load(&g_steps);
  tell(1u, 0u, 1u);
  (void)answered(from, 1u);
}

static void stays(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  reaches(&g_let_go, 1u, "another worker's body let go");
}

/* On rank 1's second worker, which so is not idle, until all is seen. */
static void watches(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (mode_is("harm_early")) {
    reaches(&g_marked, 1u, "a gift's marks");
    make_there(1u, 1u, 0u);
    step_reaches(ARTS_STEAL_STEP_HARM, 1u);
    harms_are(1u);
    return;
  }
  /* halved: the first gift and its HARM are over. */
  reaches(&g_ran_here, 1u, "the EDT made during a gift ran");
  const uint64_t p[2] = {2u, 0u};
  (void)pinned(0u, gives_harm, 2, p, 0, 0u, NULL_GUID);
  step_reaches(ARTS_STEAL_STEP_HALVED, 1u);
}

/* harm_early, on rank 1's worker that begins the gift: its marks stand and its
 * count does not until a HARM was counted and looked at. */
static void hold_marked(unsigned int point) {
  if (point != ARTS_STEAL_ROW_MARKED || arts_global_rank_id != 1u) {
    return;
  }
  store(&g_marked, 1u);
  const uint64_t begin = arts_get_time_stamp();
  uint64_t harms = 0;
  while (harms == 0u) {
    for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
      harms += load(&arts_node_info.steal_rows[t].harms);
    }
    if (gives_up(begin)) {
      fail("HARMs counted", 0u, 1u);
      return;
    }
  }
  looks_pass(64u);
}

/* harm_short: no look between the gift's begin and its end,
 * after which the EDT that it made ready has run on the same worker. */
static void hold_installed(const struct step *s) {
  if (s->step == ARTS_STEAL_STEP_INSTALLED) {
    reaches(&g_ran_here, 1u, "the EDT that the gift made ready ran");
  }
}

static const struct harm {
  const char *mode;
  unsigned int edts;  /* all of them run on rank 1 */
  unsigned int seen;  /* the HARMs, */
  unsigned int harms; /* and those of them that count */
  unsigned int halved;
  uint64_t level;  /* after the HARM, */
  uint64_t halves; /* and after the clean gift */
} harm[] = {
    {"harm", 4u, 1u, 1u, 0u, 2u, 0u},
    {"harm_zero", 4u, 1u, 1u, 0u, 0u, 0u},
    {"harm_own", 2u, 0u, 0u, 0u, 0u, 0u},
    {"harm_named", 2u, 1u, 1u, 0u, 2u, 0u},
    {"harm_short", 2u, 1u, 1u, 0u, 2u, 0u},
    {"harm_early", 2u, 1u, 1u, 0u, 2u, 0u},
    {"halved", 3u, 1u, 1u, 1u, 2u, 1u},
    {"harm_late", 1u, 1u, 1u, 0u, 2u, 0u},
};

static const struct harm *harm_mode(void) {
  for (size_t i = 0; i < sizeof(harm) / sizeof(harm[0]); i++) {
    if (mode_is(harm[i].mode)) {
      return &harm[i];
    }
  }
  return NULL;
}

static void harm_ran(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int i = 0; i < harm_mode()->edts; i++) {
    ran_once_on(i, 1u);
  }
}

static void harm_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const struct harm *m = harm_mode();
  answers_in();
  looks_pass(64u);
  expect("HARMs seen at the end", steps_of(ARTS_STEAL_STEP_SEEN, 0u), m->seen);
  expect("HARMs at the end", steps_of(ARTS_STEAL_STEP_HARM, 0u), m->harms);
  expect("halvings at the end", steps_of(ARTS_STEAL_STEP_HALVED, 0u),
         m->halved);
  for (uint64_t i = 0; i < load(&g_steps); i++) {
    if (g_step[i].step == ARTS_STEAL_STEP_HARM) {
      expect("the level after the HARM", g_step[i].value, m->level);
    } else if (g_step[i].step == ARTS_STEAL_STEP_HALVED) {
      expect("the level after a clean gift", g_step[i].value, m->halves);
    }
  }
  counts_are_the_steps();
}

static void main_harm(void) {
  static const arts_edt_t judges[2] = {harm_ran, harm_judged};
  const arts_guid_t group = judged_group(judges, 2u);
  uint64_t p[2] = {0u, 0u};
  if (mode_is("harm_named")) {
    (void)pinned_to(1u, 1u, stays, 0, NULL, group);
  } else if (mode_is("harm_early") || mode_is("halved")) {
    (void)pinned_to(1u, 1u, watches, 0, NULL, group);
  } else if (mode_is("harm_short")) {
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 1u;
    h.group = group;
    const uint64_t i = 1u;
    p[1] = (uint64_t)arts_edt_create(work_here, 1, &i, 1, NULL, &h);
  }
  (void)pinned_to(0u, 0u, gives_harm, 2, p, group);
  ends_of_group(group);
}

/* ---- two gifts run ---- */

/* On rank 1, in a body, no other one of which asks: until a gift has come. */
static void ask_until_given(unsigned int victim) {
  const uint64_t had = steps_of(ARTS_STEAL_STEP_INSTALLED, 0u);
  const uint64_t begin = arts_get_time_stamp();
  while (steps_of(ARTS_STEAL_STEP_INSTALLED, 0u) == had) {
    if (gives_up(begin)) {
      fail("gifts", had, had + 1u);
      return;
    }
    ask_here(victim, 1u);
    answers_in();
  }
}

/* On rank 1: the body of the gift from rank 2 has ended. */
static _Atomic(uint64_t) g_second_ended;

/* The gift from rank 0 made an EDT ready that another rank made, and found it a
 * HARM: the other gift ends, and is looked at, before the HARM is added. */
static void hold_harm(unsigned int point) {
  if (point != ARTS_STEAL_ROW_HARM || arts_global_rank_id != 1u) {
    return;
  }
  store(&g_let_go, 1u);
  reaches(&g_second_ended, 1u, "the end of the second gift");
  looks_pass(64u);
  expect("HARMs seen before one is added", steps_of(ARTS_STEAL_STEP_SEEN, 0u),
         0u);
}

/* From rank 0.  It asks rank 2 for the second gift.  paramv: an EDT here that
 * rank 0 made and that waits */
static void open_gift(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 1u) {
    fail("the rank of the first gift's EDT", arts_get_current_rank(), 1u);
    return;
  }
  store(&g_marked, 1u);
  ask_until_given(2u);
  reaches(&g_marked, 2u, "the second gift runs");
  arts_edt_satisfy_slot((arts_guid_t)paramv[0], 0, NULL_GUID, DB_MODE_SCALAR);
  step_reaches(ARTS_STEAL_STEP_SEEN, 1u);
  harms_are(1u);
  expect("HARMs seen", steps_of(ARTS_STEAL_STEP_SEEN, 0u), 1u);
}

static void second_gift(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() != 1u) {
    return;
  }
  store(&g_marked, 2u);
  reaches(&g_let_go, 1u, "the HARM");
  store(&g_second_ended, 1u);
}

/* On rank 0. */
static void lends_first(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t i = 0u;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 1u;
  const uint64_t waits[1] = {
      (uint64_t)arts_edt_create(work_here, 1, &i, 1, NULL, &h)};
  (void)loose_on(0u, open_gift, 1, waits, 0, NULL, 0u);
  queued_reaches(1u);
  tell(1u, 0u, 1u);
  step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
}

/* On rank 2. */
static void lends_second(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (uint64_t i = 0; i < 4u; i++) {
    (void)loose_on(2u, second_gift, 0, NULL, 0, NULL, 0u);
  }
  step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
}

static void walk_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  answers_in();
  looks_pass(64u);
  expect("HARMs at the end", steps_of(ARTS_STEAL_STEP_HARM, 0u), 1u);
  expect("HARMs seen at the end", steps_of(ARTS_STEAL_STEP_SEEN, 0u), 1u);
  for (uint64_t i = 0; i < load(&g_steps); i++) {
    if (g_step[i].step == ARTS_STEAL_STEP_HARM) {
      expect("the level after the HARM", g_step[i].value, 2u);
    }
    expect("a halving", g_step[i].step == ARTS_STEAL_STEP_HALVED, 0u);
  }
  counts_are_the_steps();
}

static void main_walk(void) {
  static const arts_edt_t judges[2] = {NULL, walk_judged};
  const arts_guid_t group = judged_group(judges, 2u);
  (void)pinned_to(0u, 0u, lends_first, 0, NULL, group);
  (void)pinned_to(2u, 0u, lends_second, 0, NULL, group);
  ends_of_group(group);
}

/* ---- a worker that runs dry ---- */

/* On rank 1.  The times at which the worker went idle after `own_body`, and the
 * rank asked then; the asks made since. */
#define NONES_LONG_NS (50u * MS)
static _Atomic(uint64_t) g_own_ran;
static _Atomic(uint64_t) g_dry_at;
static _Atomic(uint64_t) g_dry_asks;

static void note_dry(unsigned int point) {
  if (point == ARTS_STEAL_ROW_IDLE && load(&g_own_ran) != 0u &&
      load(&g_dry_at) == 0u) {
    store(&g_dry_at, arts_get_time_stamp());
  }
}

static void dry_step(const struct step *s) {
  if (arts_global_rank_id != 1u) {
    return;
  }
  if (s->step == ARTS_STEAL_STEP_GIFT_IN) {
    /* From now on no ask is due for want of patience but at level 0. */
    arts_steal_forced.long_ns = 100000u * MS;
  } else if (s->step == ARTS_STEAL_STEP_ASKED && load(&g_dry_at) != 0u) {
    if (load(&g_dry_asks) == 0u) {
      store(&g_asked_at, arts_get_time_stamp());
    }
    store(&g_dry_asks, load(&g_dry_asks) + 1u);
  }
}

static void own_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* Longer than an ask that was due before it takes to leave. */
  pass_time(5u * MS);
  store(&g_own_ran, 1u);
}

/* to_zero, on rank 0: one EDT for rank 1, which asks for it. */
static void lends_one(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)loose(work, 0u, 0u, NULL_GUID, 0, NULL);
  step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
}

/* On rank 1's second worker, whose one body it is: the first is dry until the
 * patience was judged, then runs an EDT of the rank's own. */
static void lets_run_dry(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (mode_is("to_zero")) {
    /* Not before: the gift would come to this worker, and this EDT, which
     * another rank made, find it busy. */
    (void)pinned_to(0u, 0u, lends_one, 0, NULL, arts_current_group());
    step_reaches(ARTS_STEAL_STEP_HALVED, 1u);
  } else {
    step_reaches(ARTS_STEAL_STEP_NONE_IN, 40u);
  }
  (void)pinned_to(1u, 0u, own_body, 0, NULL, arts_current_group());
  reaches(&g_dry_asks, mode_is("to_zero") ? 5u : 1u, "asks of a dry worker");
}

static void dry_judged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t dry = load(&g_dry_at);
  const uint64_t asked = load(&g_asked_at);
  arts_printf("edt_steal %s: asked %llu us after going idle\n", g_mode,
              (unsigned long long)((asked - dry) / 1000u));
  /* The worker's own clock of its idleness is read a little before this one. */
  if (mode_is("nones") && asked - dry < NONES_LONG_NS - MS) {
    fail("the time from idle to the ask, ns", asked - dry, NONES_LONG_NS);
  }
  if (mode_is("to_zero")) {
    expect("halvings", steps_of(ARTS_STEAL_STEP_HALVED, 0u), 1u);
  }
}

static void main_dry(void) {
  static const arts_edt_t judges[2] = {NULL, dry_judged};
  const arts_guid_t group = judged_group(judges, 2u);
  (void)pinned_to(1u, 1u, lets_run_dry, 0, NULL, group);
  ends_of_group(group);
}

/* ---- between the messages of a gift ---- */

#define GIFT_LATE_NS (50u * MS)
static _Atomic(uint64_t) g_offers;
/* On rank 0, of the gifts with a block, the first and the second. */
static struct arts_msg_move_landing_s g_landing[2];
static unsigned int g_landings;

static void note_offer(const struct step *s) {
  if (s->step == ARTS_STEAL_STEP_OFFER_IN) {
    store(&g_offers, load(&g_offers) + 1u);
  }
}

/* The giver sees no landing, and the taker is told that the bytes come. */
static bool bytes_late(const struct arts_msg_header_s *packet) {
  if (packet->message_type == MSG_EDT_STEAL_TAKE) {
    const struct arts_msg_edt_steal_take_packet_s *take =
        (const struct arts_msg_edt_steal_take_packet_s *)packet;
    struct arts_msg_move_landing_s *to =
        (struct arts_msg_move_landing_s *)(uintptr_t)(take + 1);
    g_landing[g_landings++ % 2u] = *to;
    to->txid = 0;
  } else if (packet->message_type == MSG_EDT_STEAL_GIVE) {
    const struct arts_msg_edt_steal_give_packet_s *give =
        (const struct arts_msg_edt_steal_give_packet_s *)packet;
    if (give->blocks != 0u) {
      ((struct arts_msg_move_right_s *)(uintptr_t)(give + 1))->flags |=
          ARTS_MOVE_BYTES;
    }
  }
  return false;
}

/* To the landing that the taker offered. */
static void bytes_go(unsigned int gift) {
  void *src = arts_regpool_alloc_aligned(MIB, ARTS_CACHE_LINE_SIZE);
  memset(src, 0, MIB);
  arts_net_put_payload(1, g_landing[gift].addr, g_landing[gift].key,
                       g_landing[gift].txid, src, MIB, arts_regpool_free, src);
}

/* On rank 0. */
static void opens_hold(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (mode_is("offer_out")) {
    arts_net_edt_steal_gift_hold_open();
    return;
  }
  bytes_go(0u);
}

/* Both, on rank 1's second worker. */
static void between(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (mode_is("offer_out")) {
    reaches(&g_offers, 1u, "offers acted on");
    const uint64_t passes = load(&g_free_passes);
    const uint64_t asks = steps_of(ARTS_STEAL_STEP_ASKED, 0u);
    /* One more would leave at the first pass that finds no ask out. */
    ask_here(0u, 1u);
    pass_time(GIFT_LATE_NS);
    expect("passes with no ask out before the gift", load(&g_free_passes),
           passes);
    expect("asks before the gift", steps_of(ARTS_STEAL_STEP_ASKED, 0u), asks);
    (void)pinned(0u, opens_hold, 0, NULL, 0, 0u, NULL_GUID);
    step_reaches(ARTS_STEAL_STEP_ASKED, asks + 1u);
    expect("gifts before the next ask", steps_of(ARTS_STEAL_STEP_INSTALLED, 0u),
           1u);
    return;
  }
  step_reaches(ARTS_STEAL_STEP_INSTALLED, 1u);
  counts_harm();
  looks_pass(64u);
  expect("HARMs seen before the gift began", steps_of(ARTS_STEAL_STEP_SEEN, 0u),
         0u);
  expect(
      "a gift is here",
      atomic_load_explicit(&arts_steal_shared.gift_open, memory_order_acquire),
      1u);
  /* Twice what the EDT may wait for a worker. */
  pass_time(4u * GIFT_LATE_NS);
  (void)pinned(0u, opens_hold, 0, NULL, 0, 0u, NULL_GUID);
  reaches(&arts_node_info.steal_rows[0].gifts_begun, 1u, "gifts begun");
  looks_pass(64u);
  expect("HARMs seen after it", steps_of(ARTS_STEAL_STEP_SEEN, 0u), 0u);
}

/* On rank 0. */
static void lends_block(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  void *bytes = NULL;
  const arts_guid_t block =
      arts_db_create(&bytes, MIB, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(bytes, 0, MIB);
  arts_db_release(block);
  const arts_edt_dep_t d = {.guid = block, .mode = DB_MODE_RO};
  (void)loose(work, 0u, 0u, NULL_GUID, 1, &d);
  queued_reaches(1u);
  tell(1u, 0u, 1u);
  /* The hold is opened, or the bytes go, on this worker: it may end. */
  const uint64_t begin = arts_get_time_stamp();
  while (queued() != 0u) {
    if (gives_up(begin)) {
      fail("EDTs still queued", queued(), 0u);
      return;
    }
  }
}

static void between_judged(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  ran_once_on(0u, 1u);
  if (mode_is("offer_out")) {
    reaches(&g_asks_of[1], 2u, "asks that arrived");
  }
}

static void main_between(void) {
  static const arts_edt_t judges[1] = {between_judged};
  const arts_guid_t group = judged_group(judges, 1u);
  (void)pinned_to(1u, 1u, between, 0, NULL, group);
  (void)pinned_to(0u, 0u, lends_block, 0, NULL, group);
  ends_of_group(group);
}

/* ask_crosses, on both ranks, whose one worker each is.  EDT 1 waits on rank 1,
 * EDT 0 on rank 0.  Rank 1's ask is held as it gives; then rank 0, with that
 * EDT in a deque, is asked. */
static void crosses(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_current_rank() == 0u) {
    arts_net_edt_steal_ask_hold_open();
    (void)loose(work, 0u, 0u, NULL_GUID, 0, NULL);
    ask_until_given(1u);
    step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
    return;
  }
  ask_here(0u, 1u);
  const uint64_t begin = arts_get_time_stamp();
  while (arts_net_edt_steal_asks_held() != 1u) {
    if (gives_up(begin)) {
      fail("asks held", arts_net_edt_steal_asks_held(), 1u);
      return;
    }
  }
  (void)loose(work, 1u, 0u, NULL_GUID, 0, NULL);
  step_reaches(ARTS_STEAL_STEP_GIVEN, 1u);
  expect("asks held after the gift", arts_net_edt_steal_asks_held(), 1u);
  expect("gifts before the ask left", steps_of(ARTS_STEAL_STEP_INSTALLED, 0u),
         0u);
  arts_net_edt_steal_ask_hold_open();
  step_reaches(ARTS_STEAL_STEP_INSTALLED, 1u);
}

static void crosses_judged(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  ran_once_on(0u, 1u);
  ran_once_on(1u, 0u);
}

static void main_crosses(void) {
  static const arts_edt_t judges[1] = {crosses_judged};
  const arts_guid_t group = judged_group(judges, 1u);
  (void)pinned_to(0u, 0u, crosses, 0, NULL, group);
  (void)pinned_to(1u, 0u, crosses, 0, NULL, group);
  ends_of_group(group);
}

/* ---- the modes by name ---- */

static bool mode_begins(const char *with) {
  return strncmp(g_mode, with, strlen(with)) == 0;
}

/* Before any thread can take an EDT of a gift, a thread that queues another
 * finds that a gift is here. */
static void open_at_install(unsigned int step, arts_guid_t object,
                            uint64_t value) {
  (void)object;
  (void)value;
  if (step == ARTS_MOVE_STEP_INSTALLED) {
    expect("a gift is here as its EDT is installed",
           atomic_load_explicit(&arts_steal_shared.gift_open,
                                memory_order_acquire),
           1u);
  }
}

/* Whether the mode is one of these; the program begins with `begin`. */
static bool late_mode(void (**begin)(void)) {
  *begin =
      mode_is("own") || mode_is("own_wide") ? main_own
      : mode_is("idle_even") || mode_is("zero_pause") || mode_is("idle_broken")
          ? main_idle
      : mode_is("own_after_serial") || mode_is("late_looks") ? main_chain
      : mode_is("harm_walk")                                 ? main_walk
      : mode_is("to_zero") || mode_is("nones")               ? main_dry
      : mode_is("offer_out") || mode_is("received_waits")    ? main_between
      : mode_is("ask_crosses")                               ? main_crosses
      : harm_mode() != NULL                                  ? main_harm
                                                             : NULL;
  return *begin != NULL;
}

/* A rank asks when a body says so, under forced times; one of the first two
 * lines asks of itself, and everything is measured. */
static void force_late_mode(void) {
  force_and_record();
  if (mode_begins("own") || mode_begins("idle_") || mode_is("zero_pause") ||
      mode_is("late_looks")) {
    arts_steal_ask_hook = NULL;
    memset(&arts_steal_forced, 0, sizeof(arts_steal_forced));
  }
  if (mode_begins("idle_") || mode_is("zero_pause")) {
    arts_dispatch_aside_hook = note_asker;
    /* No ask is due but where none is waited for. */
    arts_steal_forced.long_ns = mode_is("zero_pause") ? 100000u * MS : 0u;
  } else if (mode_is("own_after_serial") || mode_is("late_looks")) {
    arts_steal_row_hook = note_idle;
    g_at_step = note_ask;
  } else if (mode_is("harm_early")) {
    arts_steal_row_hook = hold_marked;
  } else if (mode_is("harm_short")) {
    g_at_step = hold_installed;
  } else if (mode_is("harm_walk")) {
    arts_steal_row_hook = hold_harm;
  } else if (mode_is("to_zero") || mode_is("nones")) {
    arts_steal_ask_hook = NULL;
    arts_steal_row_hook = note_dry;
    g_at_step = dry_step;
    arts_steal_forced.long_ns = mode_is("nones") ? NONES_LONG_NS : 1u;
  } else if (mode_is("offer_out")) {
    g_at_step = note_offer;
    arts_dispatch_aside_hook = note_asker;
  } else if (mode_is("received_waits")) {
    arts_dispatch_aside_hook = bytes_late;
  }
}
#endif

/* ------------------------------------------------------------------------- */

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
#ifdef ARTS_DEBUG_INJECTION
  const struct giver *m = giver_mode();
  if (m != NULL) {
    main_giver(m);
    return;
  }
  void (*begin)(void) = NULL;
  if (late_mode(&begin)) {
    begin();
    return;
  }
#endif
  if (strcmp(g_mode, "ask") == 0) {
    main_ask();
  } else if (strcmp(g_mode, "kept") == 0) {
    main_kept();
  } else if (strcmp(g_mode, "differs") == 0) {
    /* Rank 1 ends the run. */
    ask_here(1u, 1u);
  } else {
    fail("usage: a mode", 0u, 1u);
    arts_shutdown();
  }
}

int main(int argc, char **argv) {
  if (argc == 2) {
    g_mode = argv[1];
  }
  const char *rank = getenv("ARTS_RANK");
  if (strcmp(g_mode, "differs") == 0 && rank != NULL &&
      strcmp(rank, "1") == 0) {
    (void)setenv("edt_steal", "0", 1);
  }
#ifdef ARTS_DEBUG_INJECTION
  arts_steal_step_hook = step_hook;
  arts_steal_ask_hook = never_asks;
  arts_move_step_hook = open_at_install;
  if (strcmp(g_mode, "ask") == 0) {
    arts_steal_ask_hook = ask_hook;
  } else if (strcmp(g_mode, "differs") == 0) {
    arts_steal_ask_hook = ask_when_told;
  }
  arts_steal_forced.keep_gifts = strcmp(g_mode, "kept") == 0;
  const struct giver *m = giver_mode();
  if (m != NULL) {
    force_mode(m);
  }
  void (*begin)(void) = NULL;
  if (late_mode(&begin)) {
    force_late_mode();
  }
#endif
  return arts_rt(argc, argv);
}
