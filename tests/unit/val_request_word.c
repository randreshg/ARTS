/* SPDX-License-Identifier: Apache-2.0
 *
 * Truth table of VAL's request word (val_req_compute_next): both request
 * axes, the two reader chains and the destroy's owed answer in one word.  The
 * axes are independent: a reader opens a window or joins the next one
 * whatever the write axis holds, an answer serves only its window's cohort
 * and opens the next window for the readers parked since, and a grant's clear
 * touches the write axis only.  The write axis's commit and give-back act
 * only from OPEN; from any other state they, like an answer or grant for no
 * request out, are LATE and leave the word unchanged.  The destroy's notice
 * records owed while the window is out and changes nothing otherwise; a
 * second one is LATE.  The window's closers decide from owed: an answer
 * serves and reopens as above with none owed, and with owed closes the window
 * and both chains, serving nothing and opening no next window; GONE closes
 * them likewise, its act saying whether an answer is owed, and with no
 * window out is LATE.  The cover, run where a write permission is installed,
 * takes both chains of a window out and leaves the window out, the write axis
 * and owed as they are; with nobody on the chains, or no window out, it
 * writes nothing.  A covered window (out with nobody in its group) is joined
 * on its next window, answered by serving nobody, and closed by GONE.  An
 * exhaustive walk from the idle word over every operation checks that no
 * reachable word has a reader parked with no window out (next != 0, ro
 * clear) or an answer owed with no window out to close it, that only the
 * cover empties the group of a window it leaves out, that every cover takes
 * exactly the chains of a window out and touches nothing else, and that the
 * two spare bits stay clear.
 */

#include <stdbool.h>
#include <stdio.h>

#include "arts/coherence/val/types.h"

#include <stdint.h>

/* The arbiter is static to the unit that includes it; this file includes it
 * at its end. */
static uint64_t val_req_compute_next(uint64_t cur, int op, uint32_t idx,
                                     uint32_t *out_act);

static int g_fail = 0;

/* The layout: [rw:2 (63..62) | ro:1 (61) | owed:1 (60) | spare:2 (59..58) |
 * group:29 (57..29) | next:29 (28..0)]. */
#define W(rw, ro, group, next)                                                 \
  ((((uint64_t)(rw)) << 62) | (((uint64_t)(ro)) << 61) |                       \
   (((uint64_t)(group)) << 29) | ((uint64_t)(next)))
#define OWED ((uint64_t)1u << 60)
#define SPARE_BITS ((uint64_t)3u << 58)
#define CHAINS (VREQ_GROUP_FIELD | VREQ_NEXT_FIELD)
#define I VREQ_RW_IDLE
#define O VREQ_RW_OPEN
#define S VREQ_RW_SENT

static void expect(const char *what, uint64_t cur, int op, uint32_t idx,
                   uint64_t want, uint32_t want_act) {
  uint32_t act = 0xffffffffu;
  uint64_t next = val_req_compute_next(cur, op, idx, &act);
  if (next != want || act != want_act) {
    (void)fprintf(stderr,
                  "FAIL val_request_word: %s -- got word %016llx act %u, want "
                  "word %016llx act %u\n",
                  what, (unsigned long long)next, act, (unsigned long long)want,
                  want_act);
    g_fail = 1;
  }
}

/* The header's field accessors read the layout above. */
static void check_layout(void) {
  const uint64_t w = W(S, 1, 300000000u, 7u);
  if (VREQ_RW(w) != S || VREQ_RO(w) != 1u || VREQ_GROUP(w) != 300000000u ||
      VREQ_NEXT(w) != 7u || VREQ_HEAD_BITS != 29 || VREQ_OWED(w) != 0u ||
      VREQ_OWED(w | OWED) != 1u || VREQ_OWED_BIT != OWED ||
      VREQ_RO(w | OWED) != 1u || VREQ_GROUP(w | OWED) != 300000000u) {
    (void)fprintf(stderr, "FAIL val_request_word: the header's layout is not "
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
static bool covered(uint64_t w) { return VREQ_RO(w) && VREQ_GROUP(w) == 0u; }

static void judge(uint64_t pre, int op, uint32_t idx, uint64_t post,
                  uint32_t act) {
  static const char *const kinds[] = {
      "a LATE step changed the word",
      "a reader is parked with no window out",
      "a step other than the cover left a window out with nobody in its "
      "group",
      "a spare bit is set",
      "the write axis left its three states",
      "an answer is owed with no window out to close it",
      "a cover did not take exactly the chains of a window out, or touched "
      "the window, the write axis or owed",
  };
  static unsigned int reported;
  int kind = -1;
  bool takes = VREQ_RO(pre) && (pre & CHAINS) != 0u;
  if (act == VREQ_ACT_LATE && post != pre) {
    kind = 0;
  } else if (VREQ_NEXT(post) != 0u && !VREQ_RO(post)) {
    kind = 1;
  } else if (op != VREQ_OP_COVER && covered(post) && !covered(pre)) {
    kind = 2;
  } else if (op == VREQ_OP_COVER &&
             (takes ? (act != VREQ_ACT_COVER || post != (pre & ~CHAINS))
                    : (act != VREQ_ACT_NONE || post != pre))) {
    kind = 6;
  } else if ((post & SPARE_BITS) != 0u) {
    kind = 3;
  } else if (VREQ_RW(post) > VREQ_RW_SENT) {
    kind = 4;
  } else if ((post & OWED) != 0u && !VREQ_RO(post)) {
    kind = 5;
  }
  if (kind < 0) {
    return;
  }
  g_fail = 1;
  if ((reported & (1u << kind)) == 0u) {
    reported |= 1u << kind;
    (void)fprintf(stderr,
                  "FAIL val_request_word: %s (word %016llx, op %d, idx %u -> "
                  "word %016llx act %u)\n",
                  kinds[kind], (unsigned long long)pre, op, idx,
                  (unsigned long long)post, act);
  }
}

/* Every operation with every argument it is called with: a reader's pool
 * index (two distinct ones, so a chain head can be replaced). */
static void walk(void) {
  static const struct {
    int op;
    uint32_t idx;
  } steps[] = {
      {VREQ_OP_ACQ_RO, 1u},   {VREQ_OP_ACQ_RO, 2u},    {VREQ_OP_ANSWER, 0u},
      {VREQ_OP_RW_CLEAR, 0u}, {VREQ_OP_RW_CLAIM, 0u},  {VREQ_OP_RW_COMMIT, 0u},
      {VREQ_OP_RW_GIVE, 0u},  {VREQ_OP_NOTICE, 0u},    {VREQ_OP_GONE, 0u},
      {VREQ_OP_COVER, 0u},
  };
  g_nseen = 0;
  g_seen[g_nseen++] = W(I, 0, 0, 0);
  for (int at = 0; at < g_nseen; at++) {
    uint64_t pre = g_seen[at];
    for (size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
      uint32_t act = 0xffffffffu;
      uint64_t post =
          val_req_compute_next(pre, steps[s].op, steps[s].idx, &act);
      judge(pre, steps[s].op, steps[s].idx, post, act);
      if (!seen(post)) {
        if (g_nseen == MAX_WORDS) {
          (void)fprintf(stderr, "FAIL val_request_word: the walk outgrew "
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
  const uint32_t ME = 7u, G = 12u, N = 300000000u; /* N: a 29-bit index */
  static const uint32_t rws[3] = {I, O, S};

  check_layout();

  /* readers: a window opens whatever the write axis holds */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a reader opens a window", W(rw, 0, 0, 0), VREQ_OP_ACQ_RO, ME,
           W(rw, 1, ME, 0), VREQ_ACT_SEND_RO);
    expect("a reader with the widest index opens a window", W(rw, 0, 0, 0),
           VREQ_OP_ACQ_RO, N, W(rw, 1, N, 0), VREQ_ACT_SEND_RO);
    expect("a reader parks for the next window", W(rw, 1, G, 0),
           VREQ_OP_ACQ_RO, ME, W(rw, 1, G, ME), VREQ_ACT_PARK);
    expect("a reader joins the readers parked for the next window",
           W(rw, 1, G, N), VREQ_OP_ACQ_RO, ME, W(rw, 1, G, ME),
           VREQ_ACT_PARK);
  }

  /* answers: the window's cohort, then the next window, whatever the write
   * axis holds */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("an answer serves its cohort", W(rw, 1, G, 0), VREQ_OP_ANSWER, 0,
           W(rw, 0, 0, 0), VREQ_ACT_SERVE);
    expect("an answer opens the next window", W(rw, 1, G, N),
           VREQ_OP_ANSWER, 0, W(rw, 1, N, 0), VREQ_ACT_SERVE_SEND);
    expect("an answer with no window is late", W(rw, 0, 0, 0),
           VREQ_OP_ANSWER, 0, W(rw, 0, 0, 0), VREQ_ACT_LATE);
  }

  /* a grant's take: the write axis, never the readers */
  expect("a grant's take closes the write axis", W(S, 1, G, N),
         VREQ_OP_RW_CLEAR, 0, W(I, 1, G, N), VREQ_ACT_NONE);
  expect("a grant's take with no reader", W(S, 0, 0, 0), VREQ_OP_RW_CLEAR, 0,
         W(I, 0, 0, 0), VREQ_ACT_NONE);
  expect("a grant with no write request out is late", W(I, 1, G, ME),
         VREQ_OP_RW_CLEAR, 0, W(I, 1, G, ME), VREQ_ACT_LATE);
  expect("a grant under an OPEN is late", W(O, 0, 0, 0), VREQ_OP_RW_CLEAR, 0,
         W(O, 0, 0, 0), VREQ_ACT_LATE);

  /* the write axis: only the claim's winner moves an OPEN */
  expect("axis claim", W(I, 1, G, 0), VREQ_OP_RW_CLAIM, 0, W(O, 1, G, 0),
         VREQ_ACT_WON);
  expect("axis claim while out", W(S, 0, 0, 0), VREQ_OP_RW_CLAIM, 0,
         W(S, 0, 0, 0), VREQ_ACT_NONE);
  expect("axis claim while OPEN", W(O, 1, G, N), VREQ_OP_RW_CLAIM, 0,
         W(O, 1, G, N), VREQ_ACT_NONE);
  expect("commit", W(O, 1, G, 0), VREQ_OP_RW_COMMIT, 0, W(S, 1, G, 0),
         VREQ_ACT_NONE);
  expect("commit leaves the readers to their window", W(O, 1, G, N),
         VREQ_OP_RW_COMMIT, 0, W(S, 1, G, N), VREQ_ACT_NONE);
  expect("a commit with no OPEN is late", W(I, 0, 0, 0), VREQ_OP_RW_COMMIT, 0,
         W(I, 0, 0, 0), VREQ_ACT_LATE);
  expect("a commit of a sent request is late", W(S, 1, G, N),
         VREQ_OP_RW_COMMIT, 0, W(S, 1, G, N), VREQ_ACT_LATE);
  expect("give-back", W(O, 0, 0, 0), VREQ_OP_RW_GIVE, 0, W(I, 0, 0, 0),
         VREQ_ACT_NONE);
  expect("give-back leaves the readers to their window", W(O, 1, G, N),
         VREQ_OP_RW_GIVE, 0, W(I, 1, G, N), VREQ_ACT_NONE);
  expect("a give-back with no OPEN is late", W(I, 1, G, ME), VREQ_OP_RW_GIVE,
         0, W(I, 1, G, ME), VREQ_ACT_LATE);
  expect("a give-back of a sent request is late", W(S, 1, G, 0),
         VREQ_OP_RW_GIVE, 0, W(S, 1, G, 0), VREQ_ACT_LATE);

  /* the destroy's notice: owed recorded while the window is out, whatever
   * the write axis and the next window's readers hold */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a notice with the window out records owed", W(rw, 1, G, 0),
           VREQ_OP_NOTICE, 0, W(rw, 1, G, 0) | OWED, VREQ_ACT_DEFER);
    expect("a notice records owed beside the next window's readers",
           W(rw, 1, G, N), VREQ_OP_NOTICE, 0, W(rw, 1, G, N) | OWED,
           VREQ_ACT_DEFER);
    expect("a notice with no window out changes nothing", W(rw, 0, 0, 0),
           VREQ_OP_NOTICE, 0, W(rw, 0, 0, 0), VREQ_ACT_NONE);
    expect("a second notice is late", W(rw, 1, G, N) | OWED, VREQ_OP_NOTICE,
           0, W(rw, 1, G, N) | OWED, VREQ_ACT_LATE);
  }

  /* the closers with the answer owed: the window and both chains close,
   * nothing served and no next window */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("an answer on owed closes the window", W(rw, 1, G, 0) | OWED,
           VREQ_OP_ANSWER, 0, W(rw, 0, 0, 0), VREQ_ACT_RETIRED);
    expect("an answer on owed opens no next window", W(rw, 1, G, N) | OWED,
           VREQ_OP_ANSWER, 0, W(rw, 0, 0, 0), VREQ_ACT_RETIRED);
    expect("GONE on owed closes the window", W(rw, 1, G, N) | OWED,
           VREQ_OP_GONE, 0, W(rw, 0, 0, 0), VREQ_ACT_RETIRED);
    expect("GONE closes the window with no answer owed", W(rw, 1, G, N),
           VREQ_OP_GONE, 0, W(rw, 0, 0, 0), VREQ_ACT_GONE);
    expect("GONE closes a window whose readers were served", W(rw, 1, 0, 0),
           VREQ_OP_GONE, 0, W(rw, 0, 0, 0), VREQ_ACT_GONE);
    expect("GONE with no window out is late", W(rw, 0, 0, 0), VREQ_OP_GONE,
           0, W(rw, 0, 0, 0), VREQ_ACT_LATE);
  }

  /* owed is the read axis's: a reader parks beside it, and the write axis's
   * transitions keep it */
  expect("a reader parks for the next window beside owed",
         W(I, 1, G, 0) | OWED, VREQ_OP_ACQ_RO, ME, W(I, 1, G, ME) | OWED,
         VREQ_ACT_PARK);
  expect("a grant's take keeps owed", W(S, 1, G, N) | OWED, VREQ_OP_RW_CLEAR,
         0, W(I, 1, G, N) | OWED, VREQ_ACT_NONE);
  expect("axis claim keeps owed", W(I, 1, G, 0) | OWED, VREQ_OP_RW_CLAIM, 0,
         W(O, 1, G, 0) | OWED, VREQ_ACT_WON);
  expect("commit keeps owed", W(O, 1, G, 0) | OWED, VREQ_OP_RW_COMMIT, 0,
         W(S, 1, G, 0) | OWED, VREQ_ACT_NONE);
  expect("give-back keeps owed", W(O, 1, G, 0) | OWED, VREQ_OP_RW_GIVE, 0,
         W(I, 1, G, 0) | OWED, VREQ_ACT_NONE);

  /* the cover: a write permission installed here takes the window's cohort
   * and the readers parked for its next window, and leaves the window out,
   * whatever the write axis holds */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a cover takes the window's cohort", W(rw, 1, G, 0),
           VREQ_OP_COVER, 0, W(rw, 1, 0, 0), VREQ_ACT_COVER);
    expect("a cover takes the readers parked for the next window",
           W(rw, 1, 0, N), VREQ_OP_COVER, 0, W(rw, 1, 0, 0), VREQ_ACT_COVER);
    expect("a cover takes both chains", W(rw, 1, G, N), VREQ_OP_COVER, 0,
           W(rw, 1, 0, 0), VREQ_ACT_COVER);
    expect("a cover of a window with nobody on it writes nothing",
           W(rw, 1, 0, 0), VREQ_OP_COVER, 0, W(rw, 1, 0, 0), VREQ_ACT_NONE);
    expect("a cover with no window out writes nothing", W(rw, 0, 0, 0),
           VREQ_OP_COVER, 0, W(rw, 0, 0, 0), VREQ_ACT_NONE);
    expect("a cover keeps owed", W(rw, 1, G, N) | OWED, VREQ_OP_COVER, 0,
           W(rw, 1, 0, 0) | OWED, VREQ_ACT_COVER);
    expect("a cover of a window with nobody on it keeps owed",
           W(rw, 1, 0, 0) | OWED, VREQ_OP_COVER, 0, W(rw, 1, 0, 0) | OWED,
           VREQ_ACT_NONE);
  }

  /* a covered window: a reader joins its next window, never a second
   * request; its answer serves nobody and opens the next window for the
   * readers parked since; the notice defers to it; GONE closes it */
  for (int k = 0; k < 3; k++) {
    uint32_t rw = rws[k];
    expect("a reader joins the next window of a covered window",
           W(rw, 1, 0, 0), VREQ_OP_ACQ_RO, ME, W(rw, 1, 0, ME),
           VREQ_ACT_PARK);
    expect("a covered window's answer serves nobody and closes it",
           W(rw, 1, 0, 0), VREQ_OP_ANSWER, 0, W(rw, 0, 0, 0), VREQ_ACT_SERVE);
    expect("a covered window's answer opens the next window",
           W(rw, 1, 0, N), VREQ_OP_ANSWER, 0, W(rw, 1, N, 0),
           VREQ_ACT_SERVE_SEND);
    expect("a notice with a covered window out records owed", W(rw, 1, 0, 0),
           VREQ_OP_NOTICE, 0, W(rw, 1, 0, 0) | OWED, VREQ_ACT_DEFER);
    expect("a covered window's answer on owed closes it",
           W(rw, 1, 0, 0) | OWED, VREQ_OP_ANSWER, 0, W(rw, 0, 0, 0),
           VREQ_ACT_RETIRED);
    expect("GONE on owed closes a covered window", W(rw, 1, 0, 0) | OWED,
           VREQ_OP_GONE, 0, W(rw, 0, 0, 0), VREQ_ACT_RETIRED);
  }
  /* the write axis's steps leave a covered window as it is */
  expect("a grant's take leaves a covered window out", W(S, 1, 0, 0),
         VREQ_OP_RW_CLEAR, 0, W(I, 1, 0, 0), VREQ_ACT_NONE);
  expect("axis claim beside a covered window", W(I, 1, 0, 0),
         VREQ_OP_RW_CLAIM, 0, W(O, 1, 0, 0), VREQ_ACT_WON);
  expect("commit beside a covered window", W(O, 1, 0, N), VREQ_OP_RW_COMMIT,
         0, W(S, 1, 0, N), VREQ_ACT_NONE);

  walk();

  if (g_fail) {
    return 1;
  }
  printf("PASS val_request_word: request word truth table, %d words walked\n",
         g_nseen);
  return 0;
}

#include "core/coherence/val/arbiters.c"
