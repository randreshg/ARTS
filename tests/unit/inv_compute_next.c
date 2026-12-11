/* SPDX-License-Identifier: Apache-2.0
 *
 * INV inv_cache_compute_next / inv_round_submit_next — the PURE
 * decisions over the packed reader word and the round word [entries|OPEN].
 *
 * Both deciders are identical under either read source (the read source
 * decides where bytes come FROM, never what a word does), so this one truth
 * table covers the whole protocol.  Expected values are hand-derived, not
 * produced by an oracle that re-implements the functions.  Covered:
 *
 *   cache (reader plane and the write request's axis):
 *   - a covering copy makes a read SELF_SERVE with the word UNCHANGED — the
 *     property that makes a read on a valid copy wait-free;
 *   - a read with no covering copy opens a fetch, or joins the one out,
 *     whatever the write axis holds, and that is the SAME decision CAS that
 *     links self_idx as the chain head, so a parked node cannot miss what it
 *     joined;
 *   - a landed reply grabs the whole chain in that same atom (head -> 0),
 *     whatever the write axis holds;
 *   - the kill mark (REQ -> REQ_KILL) still serves its cohort once, then owes
 *     the round an ack;
 *   - a grant's clear and a writer's commit and give-back touch the write
 *     axis only; the commit and the give-back act only from OPEN;
 *   - a reply or a grant for no request out, and a commit or give-back from
 *     a state other than OPEN, is LATE, leaving the word;
 *   - the destroy's notice records owed while a fetch is out, kill-marked or
 *     not, and changes nothing otherwise; a second one is LATE;
 *   - a reply on owed closes the fetch and its chain, serving nothing and
 *     leaving no copy valid, kill-marked or not; GONE closes them likewise,
 *     its act saying whether an answer is owed, and with no fetch out is
 *     LATE; owed survives a kill mark and the write axis's transitions;
 *   - the chain head carries the reader pool's full index width beside set
 *     request bits;
 *   - a write permission's cover (an operation only the HOME read source's
 *     install passes) takes the chain parked on a fetch out and leaves the
 *     fetch out with nobody parked on it, owed and the write axis as they
 *     were, whatever the write axis holds; on a kill-marked fetch, which no
 *     install meets (the round that marked it holds the right away from this
 *     rank until the fetch's reply acks it), it keeps the mark all the same;
 *     with nobody parked (no fetch, a valid copy, a covered fetch) it leaves
 *     the word as it is;
 *   - a covered fetch is joined by a later reader, answered by a reply that
 *     serves nobody (then purges, kill-marked), told of the destroy, closed
 *     on owed, closed quietly by GONE, kill-marked by a round, and its write
 *     axis moves as any other word's;
 *   - an exhaustive walk from the seed words over every operation: no
 *     reachable word has readers parked with no fetch out and no valid copy,
 *     or an answer owed with no fetch out to close it; only the cover leaves
 *     a fetch out with nobody parked on it where its pre-image had readers
 *     parked or no fetch out, and every cover takes exactly the chain and
 *     touches nothing else; the spare bits stay clear;
 *
 *   round word (invalidation round):
 *   - a release that reads an idle word claims it (OPEN, and it runs its own
 *     entry);
 *   - one that reads a held word, with or without entries waiting, pushes
 *     (e|OPEN), so a push never lands on an idle word and only a claim
 *     enters one;
 *   - the hold is bit 0 (an entry's address leaves it clear: arts_malloc's
 *     alignment, asserted at run time where a release submits its entry).
 *
 * There is deliberately NO writer-count coverage: write ownership is the
 * migrating sentinel grant, which lives in plain counters
 * (coherence/grant.c), not in either word.
 *
 * Built standalone by #including coherence/inv/arbiters.c.  Built and
 * registered only in an INV tree.
 */

#include <stdio.h>

#include "arts/coherence/inv/types.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── word-packing arithmetic (compile-time pins) ───────────────────────── */
_Static_assert(INV_CACHE_RO_SHIFT + INV_CACHE_ST_BITS == 64,
               "cache word must pack to exactly 64 bits");
_Static_assert(INV_CACHE_HEAD_RO_SHIFT == 0 && INV_CACHE_INFLIGHT_SHIFT == 61 &&
                   INV_CACHE_RO_SHIFT == 62,
               "cache word field shifts drifted");
_Static_assert(INV_ROUND_OPEN == 1u, "the round's hold is bit 0");
_Static_assert(INV_CACHE_HEAD_BITS == 29 &&
                   INV_CACHE_HEAD_BITS == ARTS_DB_READER_IDX_BITS &&
                   ARTS_DB_READER_IDX_MAX <= INV_CACHE_HEAD_MASK,
               "the chain head must hold every reader pool index");

#include "core/coherence/inv/arbiters.c"

static int g_fail;

/* The layout: [ro:2 (63..62) | inflight:1 (61) | rw:2 (60..59) |
 * owed:1 (58) | spare:29 (57..29) | head_ro:29 (28..0)]. */
#define W(ro, inf, hro, rw)                                                    \
  ((((uint64_t)(ro)) << 62) | (((uint64_t)(inf)) << 61) |                      \
   (((uint64_t)(rw)) << 59) | ((uint64_t)(hro)))
#define OWED ((uint64_t)1u << 58)
#define SPARE_BITS ((((uint64_t)1u << 29) - 1u) << 29)
#define I INV_RW_IDLE
#define O INV_RW_OPEN
#define S INV_RW_SENT
#define R_IDLE INV_RO_IDLE
#define R_REQ INV_RO_REQ
#define R_KILL INV_RO_REQ_KILL
#define R_VALID INV_RO_VALID

static void expect(const char *what, uint64_t cur, int op, uint32_t idx,
                   uint64_t want, uint32_t want_act) {
  uint32_t act = 0xFFFFFFFFu;
  uint64_t next = inv_cache_compute_next(cur, op, idx, &act);
  if (next != want || act != want_act) {
    (void)fprintf(stderr,
                  "FAIL inv_compute_next: %s -- got word %016llx act %u, "
                  "want word %016llx act %u\n",
                  what, (unsigned long long)next, act, (unsigned long long)want,
                  want_act);
    g_fail = 1;
  }
}

static void expect_submit(const char *what, uintptr_t cur, uintptr_t e,
                          uintptr_t want_next, bool want_claim) {
  bool claim = !want_claim;
  uintptr_t next = inv_round_submit_next(cur, e, &claim);
  if (next != want_next || claim != want_claim) {
    (void)fprintf(stderr,
                  "FAIL inv_compute_next: %s -- got word %llx claim %d, "
                  "want word %llx claim %d\n",
                  what, (unsigned long long)next, (int)claim,
                  (unsigned long long)want_next, (int)want_claim);
    g_fail = 1;
  }
}

/* The header's field accessors read the layout above. */
static void check_layout(void) {
  const uint64_t w = W(R_KILL, 1u, 300000000u, S);
  if (INV_CACHE_RO(w) != R_KILL || INV_CACHE_INFLIGHT(w) != 1u ||
      INV_CACHE_RW(w) != S || INV_CACHE_HEAD_RO(w) != 300000000u ||
      INV_CACHE_HEAD_RO(W(R_VALID, 0u, 0u, O)) != 0u ||
      INV_CACHE_OWED(w) != 0u || INV_CACHE_OWED(w | OWED) != 1u ||
      INV_CACHE_OWED_BIT != OWED || INV_CACHE_RW(w | OWED) != S ||
      INV_CACHE_HEAD_RO(w | OWED) != 300000000u) {
    (void)fprintf(stderr, "FAIL inv_compute_next: the header's layout is not "
                          "the word's\n");
    g_fail = 1;
  }
}

/* ---- the exhaustive walk ---------------------------------------------- */

#define MAX_WORDS 4096
static uint64_t g_seen[MAX_WORDS];
static int g_nseen;

static int seen(uint64_t w) {
  for (int i = 0; i < g_nseen; i++) {
    if (g_seen[i] == w) {
      return 1;
    }
  }
  return 0;
}

/* Each kind of bad word is reported once, at its first occurrence; the walk
 * goes on, so every kind a broken arbiter reaches is named. */
static void judge(uint64_t pre, int op, uint32_t idx, uint64_t post,
                  uint32_t act) {
  static const char *const kinds[] = {
      "a LATE step changed the word",
      "readers are parked with no fetch out and no valid copy",
      "a step other than the cover left a fetch out with nobody parked on it",
      "a spare bit is set",
      "the write axis left its three states",
      "a fetch is open while ro is neither REQ nor REQ_KILL",
      "a valid copy has readers parked on it",
      "an answer is owed with no fetch out to close it",
      "a cover did not take exactly the chain, or touched another field",
  };
  static unsigned int reported;
  uint32_t ro = INV_CACHE_RO(post);
  uint32_t inflight = INV_CACHE_INFLIGHT(post);
  uint32_t hro = INV_CACHE_HEAD_RO(post);
  bool covered_before =
      INV_CACHE_INFLIGHT(pre) != 0u && INV_CACHE_HEAD_RO(pre) == 0u;
  int kind = -1;
  if (act == INV_CACHE_ACT_LATE && post != pre) {
    kind = 0;
  } else if (op == INV_CACHE_OP_COVER &&
             (INV_CACHE_HEAD_RO(pre) != 0u
                  ? (post != (pre & ~INV_CACHE_HEAD_FIELD) ||
                     act != INV_CACHE_ACT_COVER)
                  : (post != pre || act != INV_CACHE_ACT_NONE))) {
    kind = 8;
  } else if (hro != 0u && inflight == 0u && ro != R_VALID) {
    kind = 1;
  } else if (inflight != 0u && hro == 0u && !covered_before &&
             op != INV_CACHE_OP_COVER) {
    kind = 2;
  } else if ((post & SPARE_BITS) != 0u) {
    kind = 3;
  } else if (INV_CACHE_RW(post) > S) {
    kind = 4;
  } else if ((inflight != 0u) != (ro == R_REQ || ro == R_KILL)) {
    kind = 5;
  } else if (ro == R_VALID && hro != 0u) {
    kind = 6;
  } else if ((post & OWED) != 0u && inflight == 0u) {
    kind = 7;
  }
  if (kind < 0) {
    return;
  }
  g_fail = 1;
  if ((reported & (1u << kind)) == 0u) {
    reported |= 1u << kind;
    (void)fprintf(stderr,
                  "FAIL inv_compute_next: %s (word %016llx, op %d, idx %u -> "
                  "word %016llx act %u)\n",
                  kinds[kind], (unsigned long long)pre, op, idx,
                  (unsigned long long)post, act);
  }
}

/* Every operation with every argument it is called with: a reader's pool
 * index (two distinct ones, so a chain head can be replaced).  The reserved
 * purge runs only on the valid copy its kill-marked reply just made (its
 * caller checks). */
static void walk(void) {
  static const struct {
    int op;
    uint32_t idx;
  } steps[] = {
      {INV_CACHE_OP_ACQ_RO, 1u},     {INV_CACHE_OP_ACQ_RO, 2u},
      {INV_CACHE_OP_DELIVER, 0u},    {INV_CACHE_OP_INVALIDATE, 0u},
      {INV_CACHE_OP_KILL_PURGE, 0u}, {INV_CACHE_OP_RW_CLEAR, 0u},
      {INV_CACHE_OP_RW_CLAIM, 0u},   {INV_CACHE_OP_RW_COMMIT, 0u},
      {INV_CACHE_OP_RW_GIVE, 0u},    {INV_CACHE_OP_NOTICE, 0u},
      {INV_CACHE_OP_GONE, 0u},       {INV_CACHE_OP_COVER, 0u},
  };
  g_nseen = 0;
  g_seen[g_nseen++] = W(R_IDLE, 0u, 0u, I);
  g_seen[g_nseen++] = W(R_VALID, 0u, 0u, I); /* a creator's copy */
  for (int at = 0; at < g_nseen; at++) {
    uint64_t pre = g_seen[at];
    for (size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
      if (steps[s].op == INV_CACHE_OP_KILL_PURGE &&
          INV_CACHE_RO(pre) != R_VALID) {
        continue;
      }
      uint32_t act = 0xFFFFFFFFu;
      uint64_t post =
          inv_cache_compute_next(pre, steps[s].op, steps[s].idx, &act);
      judge(pre, steps[s].op, steps[s].idx, post, act);
      if (!seen(post)) {
        if (g_nseen == MAX_WORDS) {
          (void)fprintf(stderr, "FAIL inv_compute_next: the walk outgrew "
                                "its table\n");
          g_fail = 1;
          return;
        }
        g_seen[g_nseen++] = post;
      }
    }
  }
}

int main(void) {
  const uint32_t ME = 7u;   /* this acquire's pool node */
  const uint32_t OTH = 12u; /* a node already on the chain */
  const uint32_t WIDE = (uint32_t)INV_CACHE_HEAD_MASK;
  static const uint32_t rws[3] = {I, O, S};

  check_layout();

  /* ---- reads: the read axis alone decides ------------------------------ */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    /* A covering copy is served with NO word change: the property that
     * makes a read on a valid copy wait-free. */
    expect("a valid copy's read is a no-op self-serve",
           W(R_VALID, 0u, 0u, rw), INV_CACHE_OP_ACQ_RO, ME,
           W(R_VALID, 0u, 0u, rw), INV_CACHE_ACT_SELF_SERVE);
    expect("a reader opens a fetch", W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_OP_ACQ_RO, ME, W(R_REQ, 1u, ME, rw),
           INV_CACHE_ACT_SEND_RO);
    expect("a reader joins the open fetch", W(R_REQ, 1u, OTH, rw),
           INV_CACHE_OP_ACQ_RO, ME, W(R_REQ, 1u, ME, rw),
           INV_CACHE_ACT_PARK);
    /* Its reply serves the cohort once before the reserved purge, so nobody
     * is stranded. */
    expect("a reader joins a kill-marked fetch", W(R_KILL, 1u, OTH, rw),
           INV_CACHE_OP_ACQ_RO, ME, W(R_KILL, 1u, ME, rw),
           INV_CACHE_ACT_PARK);
  }
  expect("a full-width index opens the fetch", W(R_IDLE, 0u, 0u, I),
         INV_CACHE_OP_ACQ_RO, WIDE, W(R_REQ, 1u, WIDE, I),
         INV_CACHE_ACT_SEND_RO);
  expect("a full-width index joins under a write request",
         W(R_REQ, 1u, OTH, S), INV_CACHE_OP_ACQ_RO, WIDE,
         W(R_REQ, 1u, WIDE, S), INV_CACHE_ACT_PARK);

  /* ---- replies: the cohort, whatever the write axis holds -------------- */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a reply publishes and grabs the chain", W(R_REQ, 1u, ME, rw),
           INV_CACHE_OP_DELIVER, 0u, W(R_VALID, 0u, 0u, rw),
           INV_CACHE_ACT_PUBLISH);
    expect("a kill-marked reply serves once, then purges",
           W(R_KILL, 1u, ME, rw), INV_CACHE_OP_DELIVER, 0u,
           W(R_VALID, 0u, 0u, rw), INV_CACHE_ACT_PUBLISH_KILL);
    expect("a reply with no fetch out is late", W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_OP_DELIVER, 0u, W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_ACT_LATE);
    expect("a reply on a valid copy is late", W(R_VALID, 0u, 0u, rw),
           INV_CACHE_OP_DELIVER, 0u, W(R_VALID, 0u, 0u, rw),
           INV_CACHE_ACT_LATE);
  }
  expect("a reply takes a full-width chain", W(R_KILL, 1u, WIDE, O),
         INV_CACHE_OP_DELIVER, 0u, W(R_VALID, 0u, 0u, O),
         INV_CACHE_ACT_PUBLISH_KILL);

  /* ---- invalidations: retire a copy, mark a fetch, or be idempotent ---- */
  expect("an invalidate retires a valid copy", W(R_VALID, 0u, 0u, I),
         INV_CACHE_OP_INVALIDATE, 0u, W(R_IDLE, 0u, 0u, I),
         INV_CACHE_ACT_PURGE_ACK);
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("an invalidate marks an open fetch", W(R_REQ, 1u, ME, rw),
           INV_CACHE_OP_INVALIDATE, 0u, W(R_KILL, 1u, ME, rw),
           INV_CACHE_ACT_KILL_MARKED);
  }
  expect("an invalidate on nothing is idempotent", W(R_IDLE, 0u, 0u, I),
         INV_CACHE_OP_INVALIDATE, 0u, W(R_IDLE, 0u, 0u, I),
         INV_CACHE_ACT_NOOP_ACK);
  expect("the reserved purge retires the served copy",
         W(R_VALID, 0u, 0u, S), INV_CACHE_OP_KILL_PURGE, 0u,
         W(R_IDLE, 0u, 0u, S), INV_CACHE_ACT_NONE);

  /* ---- a grant's take: the write axis, never the readers ---------------- */
  expect("a grant's take closes the write axis; the fetch keeps its cohort",
         W(R_REQ, 1u, ME, S), INV_CACHE_OP_RW_CLEAR, 0u,
         W(R_REQ, 1u, ME, I), INV_CACHE_ACT_NONE);
  expect("a grant's take beside a full-width chain", W(R_REQ, 1u, WIDE, S),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_REQ, 1u, WIDE, I),
         INV_CACHE_ACT_NONE);
  expect("a grant's take leaves a kill-marked fetch", W(R_KILL, 1u, ME, S),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_KILL, 1u, ME, I),
         INV_CACHE_ACT_NONE);
  expect("a grant's take leaves a valid copy", W(R_VALID, 0u, 0u, S),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_VALID, 0u, 0u, I),
         INV_CACHE_ACT_NONE);
  expect("a grant's take with no reader", W(R_IDLE, 0u, 0u, S),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_IDLE, 0u, 0u, I),
         INV_CACHE_ACT_NONE);
  expect("a grant with no write request out is late", W(R_REQ, 1u, ME, I),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_REQ, 1u, ME, I),
         INV_CACHE_ACT_LATE);
  expect("a grant under an OPEN is late", W(R_IDLE, 0u, 0u, O),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_IDLE, 0u, 0u, O),
         INV_CACHE_ACT_LATE);

  /* ---- the write axis: only the claim's winner moves an OPEN ------------ */
  expect("axis claim", W(R_REQ, 1u, OTH, I), INV_CACHE_OP_RW_CLAIM, 0u,
         W(R_REQ, 1u, OTH, O), INV_CACHE_ACT_WON);
  expect("axis claim while out", W(R_IDLE, 0u, 0u, S),
         INV_CACHE_OP_RW_CLAIM, 0u, W(R_IDLE, 0u, 0u, S),
         INV_CACHE_ACT_NONE);
  expect("axis claim while OPEN", W(R_VALID, 0u, 0u, O),
         INV_CACHE_OP_RW_CLAIM, 0u, W(R_VALID, 0u, 0u, O),
         INV_CACHE_ACT_NONE);
  expect("commit", W(R_REQ, 1u, OTH, O), INV_CACHE_OP_RW_COMMIT, 0u,
         W(R_REQ, 1u, OTH, S), INV_CACHE_ACT_NONE);
  expect("a commit with no OPEN is late", W(R_IDLE, 0u, 0u, I),
         INV_CACHE_OP_RW_COMMIT, 0u, W(R_IDLE, 0u, 0u, I),
         INV_CACHE_ACT_LATE);
  expect("a commit of a sent request is late", W(R_REQ, 1u, ME, S),
         INV_CACHE_OP_RW_COMMIT, 0u, W(R_REQ, 1u, ME, S),
         INV_CACHE_ACT_LATE);
  expect("give-back", W(R_IDLE, 0u, 0u, O), INV_CACHE_OP_RW_GIVE, 0u,
         W(R_IDLE, 0u, 0u, I), INV_CACHE_ACT_NONE);
  expect("give-back leaves the readers to their fetch", W(R_REQ, 1u, ME, O),
         INV_CACHE_OP_RW_GIVE, 0u, W(R_REQ, 1u, ME, I), INV_CACHE_ACT_NONE);
  expect("give-back leaves a valid copy", W(R_VALID, 0u, 0u, O),
         INV_CACHE_OP_RW_GIVE, 0u, W(R_VALID, 0u, 0u, I),
         INV_CACHE_ACT_NONE);
  expect("a give-back with no OPEN is late", W(R_REQ, 1u, ME, I),
         INV_CACHE_OP_RW_GIVE, 0u, W(R_REQ, 1u, ME, I), INV_CACHE_ACT_LATE);
  expect("a give-back of a sent request is late", W(R_REQ, 1u, ME, S),
         INV_CACHE_OP_RW_GIVE, 0u, W(R_REQ, 1u, ME, S), INV_CACHE_ACT_LATE);

  /* ---- the destroy's notice: owed while a fetch is out ------------------ */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a notice with a fetch out records owed", W(R_REQ, 1u, ME, rw),
           INV_CACHE_OP_NOTICE, 0u, W(R_REQ, 1u, ME, rw) | OWED,
           INV_CACHE_ACT_DEFER);
    expect("a notice with a kill-marked fetch out records owed",
           W(R_KILL, 1u, ME, rw), INV_CACHE_OP_NOTICE, 0u,
           W(R_KILL, 1u, ME, rw) | OWED, INV_CACHE_ACT_DEFER);
    expect("a notice with no fetch out changes nothing",
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_OP_NOTICE, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_NONE);
    expect("a notice on a valid copy changes nothing", W(R_VALID, 0u, 0u, rw),
           INV_CACHE_OP_NOTICE, 0u, W(R_VALID, 0u, 0u, rw),
           INV_CACHE_ACT_NONE);
    expect("a second notice is late", W(R_REQ, 1u, ME, rw) | OWED,
           INV_CACHE_OP_NOTICE, 0u, W(R_REQ, 1u, ME, rw) | OWED,
           INV_CACHE_ACT_LATE);
  }

  /* ---- the closers with the answer owed, and GONE ---------------------- */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a reply on owed closes the fetch, no copy valid",
           W(R_REQ, 1u, ME, rw) | OWED, INV_CACHE_OP_DELIVER, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_RETIRED);
    expect("a kill-marked reply on owed closes the fetch, no copy valid",
           W(R_KILL, 1u, ME, rw) | OWED, INV_CACHE_OP_DELIVER, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_RETIRED);
    expect("GONE on owed closes the fetch", W(R_REQ, 1u, ME, rw) | OWED,
           INV_CACHE_OP_GONE, 0u, W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_ACT_RETIRED);
    expect("GONE closes the fetch with no answer owed", W(R_REQ, 1u, ME, rw),
           INV_CACHE_OP_GONE, 0u, W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_GONE);
    expect("GONE closes a kill-marked fetch", W(R_KILL, 1u, ME, rw),
           INV_CACHE_OP_GONE, 0u, W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_GONE);
    expect("GONE closes a fetch whose readers were served",
           W(R_REQ, 1u, 0u, rw), INV_CACHE_OP_GONE, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_GONE);
    expect("GONE with no fetch out is late", W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_OP_GONE, 0u, W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_LATE);
    expect("GONE on a valid copy is late", W(R_VALID, 0u, 0u, rw),
           INV_CACHE_OP_GONE, 0u, W(R_VALID, 0u, 0u, rw), INV_CACHE_ACT_LATE);
  }
  /* owed is the read axis's: a joiner, a kill mark and the write axis keep
   * it */
  expect("a reader joins the fetch beside owed", W(R_REQ, 1u, OTH, I) | OWED,
         INV_CACHE_OP_ACQ_RO, ME, W(R_REQ, 1u, ME, I) | OWED,
         INV_CACHE_ACT_PARK);
  expect("an invalidate marks a fetch and keeps owed",
         W(R_REQ, 1u, ME, I) | OWED, INV_CACHE_OP_INVALIDATE, 0u,
         W(R_KILL, 1u, ME, I) | OWED, INV_CACHE_ACT_KILL_MARKED);
  expect("a grant's take keeps owed", W(R_REQ, 1u, ME, S) | OWED,
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_REQ, 1u, ME, I) | OWED,
         INV_CACHE_ACT_NONE);
  expect("axis claim keeps owed", W(R_REQ, 1u, ME, I) | OWED,
         INV_CACHE_OP_RW_CLAIM, 0u, W(R_REQ, 1u, ME, O) | OWED,
         INV_CACHE_ACT_WON);
  expect("commit keeps owed", W(R_REQ, 1u, ME, O) | OWED,
         INV_CACHE_OP_RW_COMMIT, 0u, W(R_REQ, 1u, ME, S) | OWED,
         INV_CACHE_ACT_NONE);
  expect("give-back keeps owed", W(R_REQ, 1u, ME, O) | OWED,
         INV_CACHE_OP_RW_GIVE, 0u, W(R_REQ, 1u, ME, I) | OWED,
         INV_CACHE_ACT_NONE);

  /* ---- the cover: a write permission installed on this rank ------------ */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    for (int o = 0; o < 2; o++) {
      uint64_t owed = o != 0 ? OWED : 0u;
      expect("a cover takes the chain and leaves the fetch out",
             W(R_REQ, 1u, ME, rw) | owed, INV_CACHE_OP_COVER, 0u,
             W(R_REQ, 1u, 0u, rw) | owed, INV_CACHE_ACT_COVER);
      expect("a cover takes a kill-marked fetch's chain and keeps the mark",
             W(R_KILL, 1u, ME, rw) | owed, INV_CACHE_OP_COVER, 0u,
             W(R_KILL, 1u, 0u, rw) | owed, INV_CACHE_ACT_COVER);
      expect("a cover finds nobody on a covered fetch",
             W(R_REQ, 1u, 0u, rw) | owed, INV_CACHE_OP_COVER, 0u,
             W(R_REQ, 1u, 0u, rw) | owed, INV_CACHE_ACT_NONE);
      expect("a cover finds nobody on a covered kill-marked fetch",
             W(R_KILL, 1u, 0u, rw) | owed, INV_CACHE_OP_COVER, 0u,
             W(R_KILL, 1u, 0u, rw) | owed, INV_CACHE_ACT_NONE);
    }
    expect("a cover with no fetch out writes nothing", W(R_IDLE, 0u, 0u, rw),
           INV_CACHE_OP_COVER, 0u, W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_NONE);
    expect("a cover on a valid copy writes nothing", W(R_VALID, 0u, 0u, rw),
           INV_CACHE_OP_COVER, 0u, W(R_VALID, 0u, 0u, rw),
           INV_CACHE_ACT_NONE);
  }
  expect("a cover takes a full-width chain", W(R_REQ, 1u, WIDE, S),
         INV_CACHE_OP_COVER, 0u, W(R_REQ, 1u, 0u, S), INV_CACHE_ACT_COVER);

  /* ---- a covered fetch: out with nobody parked on it ------------------- */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a reader joins a covered fetch", W(R_REQ, 1u, 0u, rw),
           INV_CACHE_OP_ACQ_RO, ME, W(R_REQ, 1u, ME, rw), INV_CACHE_ACT_PARK);
    expect("a reader joins a covered kill-marked fetch",
           W(R_KILL, 1u, 0u, rw), INV_CACHE_OP_ACQ_RO, ME,
           W(R_KILL, 1u, ME, rw), INV_CACHE_ACT_PARK);
    expect("a covered fetch's reply serves nobody and publishes",
           W(R_REQ, 1u, 0u, rw), INV_CACHE_OP_DELIVER, 0u,
           W(R_VALID, 0u, 0u, rw), INV_CACHE_ACT_PUBLISH);
    expect("a covered kill-marked fetch's reply serves nobody, then purges",
           W(R_KILL, 1u, 0u, rw), INV_CACHE_OP_DELIVER, 0u,
           W(R_VALID, 0u, 0u, rw), INV_CACHE_ACT_PUBLISH_KILL);
    expect("an invalidate marks a covered fetch", W(R_REQ, 1u, 0u, rw),
           INV_CACHE_OP_INVALIDATE, 0u, W(R_KILL, 1u, 0u, rw),
           INV_CACHE_ACT_KILL_MARKED);
    expect("a notice with a covered fetch out records owed",
           W(R_REQ, 1u, 0u, rw), INV_CACHE_OP_NOTICE, 0u,
           W(R_REQ, 1u, 0u, rw) | OWED, INV_CACHE_ACT_DEFER);
    expect("a covered fetch's reply on owed closes it",
           W(R_REQ, 1u, 0u, rw) | OWED, INV_CACHE_OP_DELIVER, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_RETIRED);
    expect("GONE on a covered fetch with owed closes it",
           W(R_REQ, 1u, 0u, rw) | OWED, INV_CACHE_OP_GONE, 0u,
           W(R_IDLE, 0u, 0u, rw), INV_CACHE_ACT_RETIRED);
  }
  expect("a grant's take beside a covered fetch", W(R_REQ, 1u, 0u, S),
         INV_CACHE_OP_RW_CLEAR, 0u, W(R_REQ, 1u, 0u, I), INV_CACHE_ACT_NONE);
  expect("axis claim beside a covered fetch", W(R_REQ, 1u, 0u, I),
         INV_CACHE_OP_RW_CLAIM, 0u, W(R_REQ, 1u, 0u, O), INV_CACHE_ACT_WON);
  expect("commit beside a covered fetch", W(R_REQ, 1u, 0u, O),
         INV_CACHE_OP_RW_COMMIT, 0u, W(R_REQ, 1u, 0u, S), INV_CACHE_ACT_NONE);
  expect("give-back beside a covered fetch", W(R_REQ, 1u, 0u, O),
         INV_CACHE_OP_RW_GIVE, 0u, W(R_REQ, 1u, 0u, I), INV_CACHE_ACT_NONE);

  /* ---- invalidation round ---------------------------------------------- */
  {
    /* Entry addresses as arts_malloc returns them: bit 0 clear. */
    const uintptr_t e1 = (uintptr_t)0x7f0012345670u;
    const uintptr_t e2 = (uintptr_t)0x7f00abcdef10u;
    expect_submit("an idle word is claimed", (uintptr_t)0, e1, INV_ROUND_OPEN,
                  true);
    expect_submit("a held word with nothing waiting takes a push",
                  INV_ROUND_OPEN, e1, e1 | INV_ROUND_OPEN, false);
    expect_submit("a held word with entries waiting takes a push",
                  e1 | INV_ROUND_OPEN, e2, e2 | INV_ROUND_OPEN, false);
  }

  walk();

  if (g_fail) {
    return 1;
  }
  printf("PASS inv_compute_next: reader word truth table, %d words walked, "
         "invalidation round\n",
         g_nseen);
  return 0;
}
