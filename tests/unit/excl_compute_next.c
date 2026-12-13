/* SPDX-License-Identifier: Apache-2.0
 *
 * The EXCL arbiters (coherence/excl/arbiters.c), the PURE state-transition
 * functions of the retention this tree compiles.
 *
 * PURGE: excl_compute_next(cur, op, &grant), the lock-state transition over
 * [td | state_bit | w | r].  Given the current packed lock_state and an
 * op, it returns the next packed state and sets *grant to NONE / ONE_RW /
 * ALL_RO / DESTROY.  This test pins its FULL truth table with explicit,
 * hand-derived expected values — no oracle that merely re-implements the
 * function — covering:
 *   - none→rw / none→ro grants
 *   - RW arriving while RO held (w==0 && r>0): parks, bit→RO, no grant
 *   - rw→rw (w>0 acquire): bit UNCHANGED, no grant (held writer serves it)
 *   - D7: new RO grant while RW waiting (RO phase extends)
 *   - RO arriving while RW held: parks, bit→RW
 *   - D6: rw→rw chain on release (w-1>0 grants next writer)
 *   - rw→ro on release (w-1==0 && r>0 drains all RO)
 *   - ro→rw on release (r-1==0 && w>0 grants one writer)
 *   - state_bit normalization to 0 whenever a counter reaches 0;
 *   - the teardown mark: a destroy with releases owed only marks, the last
 *     release tears down, and the torn-down word counts and grants no
 *     acquire;
 * and walks every word reachable within a small bound.  cache_compute_next,
 * the cache word's arbiter, its expected words written out by hand from the
 * cell's rows: every row (write permission keeps the readers parked on the
 * read request as holders of the turn and leaves the request out; the read
 * grant serves the readers parked on it or, with none, closes the request and
 * goes back in one transition; the destroy's notice records owed while the
 * read request is out; GONE closes it and, on owed, owes the answer);
 * sequences driven as the commit sites drive them; and every word reachable
 * from an idle cache through acquires, grants, releases, a legal destroy, its
 * notice and GONE, with ghost counts of the parked and holding acquires: no
 * reader parked with no request out, a request out with nobody on it only
 * once write permission covered it, and no answer owed with no request out.
 *
 * RETAIN: cache_owner_compute_next, the cache word's arbiter, its expected
 * words written out by hand from the cell's rows, owed's bit (43) stated in
 * the unit: every row (a migration's DELIVER keeps the readers parked on the
 * read request in the count, holders under the owner bit, and leaves the
 * request out; the read grant and the owner's answer to its own forwarded
 * request each decide on owed in one transition, a grant that finds nobody
 * kept when unmarked and returned at once when marked or early-tokened; the
 * destroy's notice cancels a read grant or records owed while the read
 * request is out, and a second notice is refused; GONE closes the request,
 * on owed owing the answer, its readers parked ending the run; owed carried
 * unchanged by every other transition); sequences driven as retain.c's
 * commit sites drive the word; and every word reachable from an idle cache,
 * a sticky owner and a resident rank without the write permission, with
 * ghost counts of the parked and holding acquires, the direct transitions of
 * owner_try_execute, owner_serve_readers and the recall modelled field-wise
 * from their rows, through a legal destroy, its notice, GONE and the
 * request's other closers.  And the home directory's
 * lock_owner_compute_next: its live rows, the destroy's mark from each live
 * phase, the marked word's counting steps and refused acquires, the
 * zero-count edge (lock_owner_zero_counts) and every home word reachable
 * through requests, CONFIRMs, returns, the mark and its counting steps.
 *
 * The arbiters are static to the unit that includes them; this file reaches
 * them the same way, by #including coherence/excl/arbiters.c.  Built and
 * registered in every EXCL tree.
 *
 * Build: -DARTS_VALIDITY_EXCL=1 -DARTS_RETENTION_{PURGE,RETAIN}=1
 * -DARTS_UNIT_STANDALONE_SHIMS.
 */

#include <stdio.h>

#include "arts/coherence/excl/types.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ARTS_RETENTION_PURGE
/* op + grant codes mirror the arbiter (kept in sync via the same header
 * defines for the packed-state macros). */
#define T_RW_ACQ 0
#define T_RO_ACQ 1
#define T_RW_REL 2
#define T_RO_REL 3
#define T_TEARDOWN 4
#define G_NONE 0
#define G_ONE_RW 1
#define G_ALL_RO 2
#define G_DESTROY 3

/* Forward decls of the SUT (static in the arbiter TU #included below). */
static uint64_t excl_compute_next(uint64_t cur, int op, uint32_t *out_grant);
static uint64_t cache_compute_next(uint64_t cur, int op, uint32_t *out_action);

static int g_rc = 0;
static int g_checks = 0;

/* Assert: applying `op` to MAKE_STATE(in_bit,in_w,in_r) yields
 * MAKE_STATE(ex_bit,ex_w,ex_r) and grant==ex_grant. */
static void chk(const char *name, uint32_t in_bit, uint32_t in_w, uint32_t in_r,
                int op, uint32_t ex_bit, uint32_t ex_w, uint32_t ex_r,
                uint32_t ex_grant) {
  uint64_t cur = LOCK_MAKE_STATE(in_bit, in_w, in_r);
  uint32_t grant = 0xffffffff;
  uint64_t next = excl_compute_next(cur, op, &grant);
  uint32_t nw = EXCL_STATE_W(next), nr = EXCL_STATE_R(next),
           nb = EXCL_STATE_BIT(next);
  g_checks++;
  if (nw != ex_w || nr != ex_r || nb != ex_bit || grant != ex_grant) {
    (void)fprintf(
        stderr,
        "FAIL [%s]: in(bit=%u w=%u r=%u) op=%d => out(bit=%u w=%u r=%u "
        "grant=%u) expected(bit=%u w=%u r=%u grant=%u)\n",
        name, in_bit, in_w, in_r, op, nb, nw, nr, grant, ex_bit, ex_w, ex_r,
        ex_grant);
    g_rc = 1;
  }
}

/* One step of a lock-word sequence: apply `op`, check the whole word (the
 * mark and the spare bits included) and the grant, carry the produced word
 * on. */
static void step_lock(const char *name, uint64_t *cur, int op, uint64_t want,
                      uint32_t ex_grant) {
  uint32_t grant = 0xffffffff;
  uint64_t next = excl_compute_next(*cur, op, &grant);
  g_checks++;
  if (next != want || grant != ex_grant) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out(%llx grant=%u) "
                  "expected(%llx grant=%u)\n",
                  name, (unsigned long long)*cur, op, (unsigned long long)next,
                  grant, (unsigned long long)want, ex_grant);
    g_rc = 1;
  }
  *cur = next;
}

/* Every lock word reachable from a fresh home (idle, or seeded with the
 * creator's hold), with at most LW_MAX ranks counted per axis.  Each produced
 * word keeps its spare bits zero and its phase bit normalized; the teardown
 * is returned exactly on the transition that leaves a marked word with
 * nothing counted, and the torn-down word counts and grants no acquire. */
#define LW_MAX 3u
static void lock_walk(void) {
  enum { CAP = 4096 };
  static uint64_t seen[CAP];
  int n = 0, head = 0;
  seen[n++] = LOCK_MAKE_STATE(0u, 0u, 0u);
  seen[n++] = LOCK_MAKE_STATE(0u, 1u, 0u);
  const uint64_t layout =
      LOCK_MAKE_STATE_TD(1u, 1u, EXCL_STATE_W_MASK, EXCL_STATE_R_MASK);
  while (head < n) {
    uint64_t cur = seen[head++];
    uint32_t w = EXCL_STATE_W(cur), r = EXCL_STATE_R(cur);
    bool torn = EXCL_STATE_TEARDOWN(cur) && w == 0u && r == 0u;
    for (int op = EXCL_OP_RW_ACQ; op <= EXCL_OP_TEARDOWN; op++) {
      if ((op == EXCL_OP_RW_ACQ && w == LW_MAX) ||
          (op == EXCL_OP_RO_ACQ && r == LW_MAX) ||
          (op == EXCL_OP_RW_REL && w == 0u) ||
          (op == EXCL_OP_RO_REL && r == 0u)) {
        continue;
      }
      uint32_t grant = 0xffffffff;
      uint64_t next = excl_compute_next(cur, op, &grant);
      uint32_t nw = EXCL_STATE_W(next), nr = EXCL_STATE_R(next);
      bool edge = EXCL_STATE_TEARDOWN(next) && nw == 0u && nr == 0u;
      g_checks++;
      bool ok = (next & ~layout) == 0u &&
                !((nw == 0u || nr == 0u) && EXCL_STATE_BIT(next) != 0u) &&
                (grant == LOCK_GRANT_DESTROY) == (edge && !torn) &&
                !(torn && (next != cur || grant != LOCK_GRANT_NONE));
      /* A grant is given only into the phase it belongs to. */
      if (grant == LOCK_GRANT_ONE_RW) {
        ok = ok && nw > 0u && (nr == 0u || op == EXCL_OP_RW_REL);
      } else if (grant == LOCK_GRANT_ALL_RO) {
        ok = ok && nr > 0u &&
             (nw == 0u || EXCL_STATE_BIT(next) == EXCL_PHASE_BIT_RO);
      }
      if (!ok) {
        (void)fprintf(stderr, "FAIL [lock walk]: %llx op=%d => %llx grant=%u\n",
                      (unsigned long long)cur, op, (unsigned long long)next,
                      grant);
        g_rc = 1;
        return;
      }
      int i = 0;
      while (i < n && seen[i] != next) {
        i++;
      }
      if (i == n) {
        if (n == CAP) {
          (void)fprintf(stderr, "FAIL [lock walk]: too many words\n");
          g_rc = 1;
          return;
        }
        seen[n++] = next;
      }
    }
  }
}

/* The cache word, written out by hand: [rw_state:2 (63..62) | ro_state:2
 * (61..60) | owed:1 (59) | spare:1 (58) | wc:28 (57..30) | rc:30 (29..0)].
 * owed is the destroy's answer deferred to the read request; its bit is
 * stated here, not taken from the header, so a header that moved it fails. */
#define OWED_BIT ((uint64_t)1 << 59)
#define SPARE_BIT ((uint64_t)1 << 58)
static uint64_t cw(uint32_t rws, uint32_t ros, uint32_t owed, uint32_t wc,
                   uint32_t rc) {
  return CACHE_MAKE(rws, ros, wc, rc) | (owed != 0u ? OWED_BIT : 0u);
}

/* Assert: applying `op` to `in` yields `want` and the action `ex_act`. */
static void chk_cache(const char *name, uint64_t in, int op, uint64_t want,
                      uint32_t ex_act) {
  uint32_t act = 0xffffffff;
  uint64_t next = cache_compute_next(in, op, &act);
  g_checks++;
  if (next != want || act != ex_act) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out(%llx act=%u) "
                  "expected(%llx act=%u)\n",
                  name, (unsigned long long)in, op, (unsigned long long)next,
                  act, (unsigned long long)want, ex_act);
    g_rc = 1;
  }
}

/* A transition the run ends at (its caller judges the pre-image): only the
 * action, the read axis and owed of the produced word are the row's. */
static void chk_cache_axis(const char *name, uint64_t in, int op,
                           uint32_t ex_ros, uint32_t ex_owed, uint32_t ex_act) {
  uint32_t act = 0xffffffff;
  uint64_t next = cache_compute_next(in, op, &act);
  g_checks++;
  if (CACHE_RO_ST(next) != ex_ros || ((next & OWED_BIT) != 0u) != ex_owed ||
      act != ex_act) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out(%llx act=%u) expected "
                  "ro_state %u owed %u act %u\n",
                  name, (unsigned long long)in, op, (unsigned long long)next,
                  act, ex_ros, ex_owed, ex_act);
    g_rc = 1;
  }
}

/* One step of a SEQUENCE: apply `op` as its commit site does, check the whole
 * word and the action, and carry the word on.  A single-round table cannot
 * reach a state that takes several transitions to build, which is where a
 * covered request, a turn held by readers and an exactly-once drain are
 * decided. */
static void step_cache(const char *name, uint64_t *c, int op, uint64_t want,
                       uint32_t ex_act) {
  uint32_t act = 0xffffffff;
  uint64_t next = cache_compute_next(*c, op, &act);
  g_checks++;
  if (next != want || act != ex_act) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out(%llx act=%u) "
                  "expected(%llx act=%u)\n",
                  name, (unsigned long long)*c, op, (unsigned long long)next,
                  act, (unsigned long long)want, ex_act);
    g_rc = 1;
  }
  *c = next;
}

/* Every word reachable from an idle cache, with at most CW_MAX acquires per
 * axis outstanding, driven as the commit sites and the network drive it, and
 * ghost state beside it: the acquires parked on each axis's request and the
 * ones holding; whether write permission covered the read request that is out
 * (`covered`); whether the block was destroyed (`destroyed`: the program
 * released every hold and the home tore the block down) and whether this rank
 * was told (`noticed`).  A grant or a release is applied only where the
 * arbiter takes it (a refused one is a message the home never sends); the
 * destroy is legal only with nothing held or parked; after it no acquire
 * comes, no grant comes (the home tears down only once every read grant it
 * counted came back), the notice comes once, and GONE answers a request still
 * out.  Checked on every transition:
 *   - the read count is the parked readers while the read request is out and
 *     no write grant is held, the holders otherwise;
 *   - the write count is the parked writers at REQ, the holders at GRANT;
 *   - a write grant serves exactly the writers and the readers parked, all
 *     holders of the turn from its transition on, and leaves the read request
 *     out; a read grant serves exactly the readers parked, or, with none,
 *     closes the request in the same transition;
 *   - no reader is parked with no request out, and a request out with nobody
 *     parked on it was covered by write permission;
 *   - no answer is owed with no request out, and owed only after the notice;
 *   - the two grants are never held together, a held grant counts a holder,
 *     and the spare bit stays clear.
 * The walk must reach every shape the rows name (the flags below). */
#define CW_MAX 3u
struct cw_node {
  uint64_t word;
  uint8_t parked_r, live_r, parked_w, live_w;
  uint8_t covered, destroyed, noticed;
};

static bool cw_same(const struct cw_node *a, const struct cw_node *b) {
  return a->word == b->word && a->parked_r == b->parked_r &&
         a->live_r == b->live_r && a->parked_w == b->parked_w &&
         a->live_w == b->live_w && a->covered == b->covered &&
         a->destroyed == b->destroyed && a->noticed == b->noticed;
}

static bool cw_invariant(const struct cw_node *s) {
  uint32_t rws = CACHE_RW_ST(s->word), ros = CACHE_RO_ST(s->word);
  uint32_t wc = CACHE_RW_CNT(s->word), rc = CACHE_RO_CNT(s->word);
  bool owed = (s->word & OWED_BIT) != 0u;
  bool rc_parked = ros == CACHE_ST_REQ && rws != CACHE_ST_GRANT;
  return s->parked_r == (rc_parked ? rc : 0u) &&
         s->live_r == (rc_parked ? 0u : rc) &&
         s->parked_w == (rws == CACHE_ST_REQ ? wc : 0u) &&
         s->live_w == (rws == CACHE_ST_GRANT ? wc : 0u) &&
         (s->parked_r == 0u || ros == CACHE_ST_REQ) &&
         (ros != CACHE_ST_REQ || s->parked_r != 0u || s->covered) &&
         (s->covered == 0u || ros == CACHE_ST_REQ) &&
         (rws == CACHE_ST_REQ) == (s->parked_w != 0u) &&
         !(ros == CACHE_ST_IDLE && rc != 0u && rws != CACHE_ST_GRANT) &&
         !(owed && ros != CACHE_ST_REQ) && (!owed || s->noticed) &&
         !(rws == CACHE_ST_GRANT && ros == CACHE_ST_GRANT) &&
         !(rws == CACHE_ST_GRANT && wc == 0u && rc == 0u) &&
         !(ros == CACHE_ST_GRANT && rc == 0u) && rws != 3u && ros != 3u &&
         (s->word & SPARE_BIT) == 0u;
}

enum {
  W_ACQ_RW,
  W_ACQ_RO,
  W_GRANT_RW,
  W_GRANT_RO,
  W_REL_RW,
  W_REL_RO,
  W_DESTROY, /* ghost: the program's destroy, the home's teardown */
  W_NOTICE,
  W_GONE,
  W_STEPS
};

static void cache_walk(void) {
  enum { CAP = 16384 };
  static struct cw_node seen[CAP];
  int n = 0, head = 0;
  /* The shapes the rows name, each of which the walk must reach. */
  bool cover = false, cover_empty = false, second_cover = false;
  bool turn_ended_by_reader = false, turn_ended_by_writer_covered = false;
  bool hit_under_turn_covered = false, joined_covered = false;
  bool read_grant_serves = false, read_grant_returns = false;
  bool read_grant_under_write_request = false;
  bool deferred = false, answered_at_once = false;
  bool gone_quiet = false, gone_owed = false;
  memset(seen, 0, sizeof(seen));
  seen[n++].word = cw(CACHE_ST_IDLE, CACHE_ST_IDLE, 0u, 0u, 0u);
  while (head < n) {
    const struct cw_node cur = seen[head++];
    uint32_t rws = CACHE_RW_ST(cur.word), ros = CACHE_RO_ST(cur.word);
    for (int st = 0; st < W_STEPS; st++) {
      static const int ops[W_STEPS] = {CACHE_OP_ACQ_RW,
                                       CACHE_OP_ACQ_RO,
                                       CACHE_OP_GRANT_RW,
                                       CACHE_OP_GRANT_RO,
                                       CACHE_OP_REL_RW,
                                       CACHE_OP_REL_RO,
                                       -1,
                                       CACHE_OP_NOTICE,
                                       CACHE_OP_GONE};
      int op = ops[st];
      bool acquire = st == W_ACQ_RW || st == W_ACQ_RO;
      bool release = st == W_REL_RW || st == W_REL_RO;
      bool grant = st == W_GRANT_RW || st == W_GRANT_RO;
      bool idle = cur.parked_r + cur.live_r + cur.parked_w + cur.live_w == 0u;
      if ((acquire && cur.destroyed) || (grant && cur.destroyed) ||
          (st == W_ACQ_RW && cur.parked_w + cur.live_w == CW_MAX) ||
          (st == W_ACQ_RO && cur.parked_r + cur.live_r == CW_MAX) ||
          (st == W_REL_RW && cur.live_w == 0u) ||
          (st == W_REL_RO && cur.live_r == 0u) ||
          (st == W_DESTROY && (cur.destroyed || !idle)) ||
          (st == W_NOTICE && (!cur.destroyed || cur.noticed)) ||
          (st == W_GONE && (!cur.destroyed || ros != CACHE_ST_REQ))) {
        continue;
      }
      struct cw_node nx = cur;
      uint32_t act = 0xffffffff;
      bool ok = true;
      if (st == W_DESTROY) {
        nx.destroyed = 1u;
        act = CACHE_ACT_NONE;
      } else {
        nx.word = cache_compute_next(cur.word, op, &act);
      }
      g_checks++;
      if (st == W_DESTROY) {
        /* the ghost step moves no word */
      } else if (act == CACHE_ACT_LATE) {
        /* Refused, the word unchanged: never an acquire inside the bound, a
         * holder's release, the notice or GONE of a legal run. */
        ok = nx.word == cur.word && grant;
      } else if (act == CACHE_ACT_SELF_SERVE) {
        ok = acquire;
        if (st == W_ACQ_RW) {
          nx.live_w++;
        } else {
          nx.live_r++;
          hit_under_turn_covered |=
              rws == CACHE_ST_GRANT && ros == CACHE_ST_REQ;
        }
      } else if (act == CACHE_ACT_SEND_RW || act == CACHE_ACT_SEND_RO ||
                 act == CACHE_ACT_PARK) {
        /* The request opens exactly when its own axis is idle; a reader that
         * finds the read request out joins it, covered or not. */
        if (st == W_ACQ_RW) {
          ok = act ==
               (rws == CACHE_ST_IDLE ? CACHE_ACT_SEND_RW : CACHE_ACT_PARK);
          nx.parked_w++;
        } else {
          ok = st == W_ACQ_RO &&
               act ==
                   (ros == CACHE_ST_IDLE ? CACHE_ACT_SEND_RO : CACHE_ACT_PARK);
          joined_covered |=
              act == CACHE_ACT_PARK && cur.covered && cur.parked_r == 0u;
          nx.parked_r++;
        }
      } else if (act == CACHE_ACT_DRAIN_RW) {
        /* The writers and the readers it found parked, every one a holder
         * of the turn from this transition on; the read request stays out. */
        ok = st == W_GRANT_RW && CACHE_RW_CNT(cur.word) == cur.parked_w &&
             CACHE_RO_CNT(cur.word) == cur.parked_r &&
             CACHE_RO_ST(nx.word) == ros &&
             CACHE_RO_CNT(nx.word) == cur.parked_r;
        if (ros == CACHE_ST_REQ) {
          cover = true;
          cover_empty |= cur.parked_r == 0u;
          second_cover |= cur.covered != 0u;
          nx.covered = 1u;
        }
        nx.live_w += nx.parked_w;
        nx.parked_w = 0u;
        nx.live_r += nx.parked_r;
        nx.parked_r = 0u;
      } else if (act == CACHE_ACT_DRAIN_RO) {
        ok = st == W_GRANT_RO && cur.parked_r != 0u &&
             CACHE_RO_CNT(nx.word) == cur.parked_r;
        nx.live_r += nx.parked_r;
        nx.parked_r = 0u;
        nx.covered = 0u;
        read_grant_serves = true;
        read_grant_under_write_request |= rws == CACHE_ST_REQ;
      } else if (st == W_GRANT_RO && act == CACHE_ACT_REL_RO) {
        /* A read grant that finds nobody: only a covered request, closed in
         * the same transition, and the grant goes back. */
        ok = cur.parked_r == 0u && cur.covered &&
             CACHE_RO_ST(nx.word) == CACHE_ST_IDLE;
        nx.covered = 0u;
        read_grant_returns = true;
      } else if (release) {
        ok = act == CACHE_ACT_NONE || act == CACHE_ACT_REL_RW ||
             act == CACHE_ACT_REL_RO;
        if (st == W_REL_RW) {
          nx.live_w--;
        } else {
          nx.live_r--;
        }
        if (act != CACHE_ACT_NONE) {
          /* A grant goes back when its last holder leaves: the write turn
           * at the last writer or covered reader, whichever is last. */
          ok = ok && nx.live_w == 0u && nx.live_r == 0u &&
               (act == CACHE_ACT_REL_RW) == (rws == CACHE_ST_GRANT);
          turn_ended_by_reader |=
              act == CACHE_ACT_REL_RW && st == W_REL_RO && ros == CACHE_ST_REQ;
          turn_ended_by_writer_covered |=
              act == CACHE_ACT_REL_RW && st == W_REL_RW && ros == CACHE_ST_REQ;
        }
      } else if (act == CACHE_ACT_DEFER) {
        ok = st == W_NOTICE && ros == CACHE_ST_REQ;
        nx.noticed = 1u;
        deferred = true;
      } else if (st == W_NOTICE && act == CACHE_ACT_NONE) {
        ok = ros != CACHE_ST_REQ && nx.word == cur.word;
        nx.noticed = 1u;
        answered_at_once = true;
      } else if (act == CACHE_ACT_GONE || act == CACHE_ACT_RETIRED) {
        /* GONE closes the request, a covered one in a legal run, and with
         * it the answer the notice deferred. */
        ok = st == W_GONE && cur.parked_r == 0u &&
             CACHE_RO_ST(nx.word) == CACHE_ST_IDLE &&
             (nx.word & OWED_BIT) == 0u &&
             (act == CACHE_ACT_RETIRED) == ((cur.word & OWED_BIT) != 0u);
        nx.covered = 0u;
        gone_quiet |= act == CACHE_ACT_GONE;
        gone_owed |= act == CACHE_ACT_RETIRED;
      } else {
        ok = false; /* no other transition exists */
      }
      if (!ok || !cw_invariant(&nx)) {
        (void)fprintf(stderr,
                      "FAIL [cache walk]: %llx step=%d => %llx act=%u "
                      "(parked r=%u w=%u, live r=%u w=%u, covered %u, "
                      "destroyed %u, noticed %u)\n",
                      (unsigned long long)cur.word, st,
                      (unsigned long long)nx.word, act, nx.parked_r,
                      nx.parked_w, nx.live_r, nx.live_w, nx.covered,
                      nx.destroyed, nx.noticed);
        g_rc = 1;
        return;
      }
      int i = 0;
      while (i < n && !cw_same(&seen[i], &nx)) {
        i++;
      }
      if (i == n) {
        if (n == CAP) {
          (void)fprintf(stderr, "FAIL [cache walk]: too many words\n");
          g_rc = 1;
          return;
        }
        seen[n++] = nx;
      }
    }
  }
  if (!cover || !cover_empty || !second_cover || !turn_ended_by_reader ||
      !turn_ended_by_writer_covered || !hit_under_turn_covered ||
      !joined_covered || !read_grant_serves || !read_grant_returns ||
      !read_grant_under_write_request || !deferred || !answered_at_once ||
      !gone_quiet || !gone_owed) {
    (void)fprintf(stderr,
                  "FAIL [cache walk]: not reached: cover %d, a cover with "
                  "nobody parked %d, a second cover %d, a turn ended by a "
                  "covered reader %d, by a writer with the request covered "
                  "%d, a local hit under the turn with the request out %d, a "
                  "reader joining a covered request %d, a read grant serving "
                  "%d, returned at once %d, with the write request out %d, "
                  "the notice deferred %d, answered at once %d, GONE quiet "
                  "%d, GONE with the answer owed %d\n",
                  (int)cover, (int)cover_empty, (int)second_cover,
                  (int)turn_ended_by_reader, (int)turn_ended_by_writer_covered,
                  (int)hit_under_turn_covered, (int)joined_covered,
                  (int)read_grant_serves, (int)read_grant_returns,
                  (int)read_grant_under_write_request, (int)deferred,
                  (int)answered_at_once, (int)gone_quiet, (int)gone_owed);
    g_rc = 1;
  }
}

int main(void) {
  const uint32_t RW = EXCL_PHASE_BIT_RW; /* 0 */
  const uint32_t RO = EXCL_PHASE_BIT_RO; /* 1 */

  /* ===== RW_ACQ ===== */
  /* none -> rw : w0 r0 => w1 r0, grant ONE_RW, bit normalized 0 (r==0). */
  chk("rwacq none->rw", 0, 0, 0, T_RW_ACQ, 0, 1, 0, G_ONE_RW);
  /* RW arriving while RO held (w==0 && r>0): parks, bit->RO, no grant. */
  chk("rwacq w0 r1 ->park RO", 0, 0, 1, T_RW_ACQ, RO, 1, 1, G_NONE);
  chk("rwacq w0 r3 ->park RO", RO, 0, 3, T_RW_ACQ, RO, 1, 3, G_NONE);
  /* rw->rw (already a writer participant, w>0): bit UNCHANGED, no grant. */
  chk("rwacq w1 r0 rw->rw", 0, 1, 0, T_RW_ACQ, 0, 2, 0, G_NONE);
  /* w>0 with readers present: bit must stay whatever it was (not forced RO). */
  chk("rwacq w1 r2 bit RW unchanged", RW, 1, 2, T_RW_ACQ, RW, 2, 2, G_NONE);
  chk("rwacq w2 r2 bit RO unchanged", RO, 2, 2, T_RW_ACQ, RO, 3, 2, G_NONE);
  /* ===== RO_ACQ ===== */
  /* none -> ro : w0 r0 => grant ALL_RO; bit set RO but normalized to 0 since
   * w==0 after (one counter zero => bit 0). */
  chk("roacq none->ro", 0, 0, 0, T_RO_ACQ, 0, 0, 1, G_ALL_RO);
  /* ro -> ro : w0 r1 => grant ALL_RO, bit normalized 0 (w==0). */
  chk("roacq ro->ro", RO, 0, 1, T_RO_ACQ, 0, 0, 2, G_ALL_RO);
  /* D7: RW waiting (w>0) but RO phase held (bit RO, r>0): RO extends, grant. */
  chk("roacq D7 extend RO", RO, 1, 1, T_RO_ACQ, RO, 1, 2, G_ALL_RO);
  /* RW held (w>0, bit RW): RO parks, bit->RW, no grant. */
  chk("roacq w1 r0 ->park RW", RW, 1, 0, T_RO_ACQ, RW, 1, 1, G_NONE);
  chk("roacq w2 bit RW park", RW, 2, 0, T_RO_ACQ, RW, 2, 1, G_NONE);

  /* ===== RW_REL ===== */
  /* rw->none : w1 r0 => w0 r0, no grant, bit 0. */
  chk("rwrel rw->none", 0, 1, 0, T_RW_REL, 0, 0, 0, G_NONE);
  /* D6 rw->rw : w2 r0 => w1, grant ONE_RW. */
  chk("rwrel D6 rw->rw", RW, 2, 0, T_RW_REL, 0, 1, 0, G_ONE_RW);
  /* rw->rw with readers waiting still grants the next writer (w-1>0). */
  chk("rwrel D6 rw->rw r>0", RW, 3, 2, T_RW_REL, RW, 2, 2, G_ONE_RW);
  /* rw->ro : w1 r2 => w0, drain ALL_RO, bit->RO normalized 0 (w==0). */
  chk("rwrel rw->ro drain", RW, 1, 2, T_RW_REL, 0, 0, 2, G_ALL_RO);

  /* ===== RO_REL ===== */
  /* ro->none : w0 r1 => w0 r0, no grant. */
  chk("rorel ro->none", 0, 0, 1, T_RO_REL, 0, 0, 0, G_NONE);
  /* ro still held (r-1>0): no grant. */
  chk("rorel ro->ro", RO, 0, 3, T_RO_REL, 0, 0, 2, G_NONE);
  /* ro->rw : last reader leaves (r-1==0) while w>0 => grant ONE_RW, bit->RW
   * normalized 0 (r==0). */
  chk("rorel ro->rw", RO, 2, 1, T_RO_REL, 0, 2, 0, G_ONE_RW);
  /* r-1==0 but w==0 => nothing. */
  chk("rorel r0 w0 nothing", 0, 0, 1, T_RO_REL, 0, 0, 0, G_NONE);

  /* ===== state_bit normalization invariant ===== */
  /* Any transition leaving one counter at 0 must clear bit to 0. */
  chk("norm rwrel leaves w0 bit0", RO, 1, 0, T_RW_REL, 0, 0, 0, G_NONE);
  chk("norm rorel leaves r0 bit0", RO, 0, 1, T_RO_REL, 0, 0, 0, G_NONE);

  /* ===== the teardown mark ===== */
  {
    /* A destroy that finds releases owed marks the word; requests that land
     * before the zero edge are still counted and served; the release that
     * reaches the zero edge tears down, and the torn-down word refuses every
     * later acquire, a duplicate destroy included. */
    uint64_t w = LOCK_MAKE_STATE(RW, 1, 0);
    step_lock("td: a reader parks behind the writer", &w, T_RO_ACQ,
              LOCK_MAKE_STATE_TD(0, RW, 1, 1), G_NONE);
    step_lock("td: the destroy marks", &w, T_TEARDOWN,
              LOCK_MAKE_STATE_TD(1, RW, 1, 1), G_NONE);
    step_lock("td: a writer that lands now is counted", &w, T_RW_ACQ,
              LOCK_MAKE_STATE_TD(1, RW, 2, 1), G_NONE);
    step_lock("td: the writer's release passes the turn", &w, T_RW_REL,
              LOCK_MAKE_STATE_TD(1, RW, 1, 1), G_ONE_RW);
    step_lock("td: the last writer's release opens the read phase", &w,
              T_RW_REL, LOCK_MAKE_STATE_TD(1, 0, 0, 1), G_ALL_RO);
    step_lock("td: the last release tears down", &w, T_RO_REL,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_DESTROY);
    step_lock("td: a writer after the teardown is refused", &w, T_RW_ACQ,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_NONE);
    step_lock("td: a reader after the teardown is refused", &w, T_RO_ACQ,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_NONE);
    step_lock("td: a duplicate destroy changes nothing", &w, T_TEARDOWN,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_NONE);
  }
  {
    /* A destroy that finds nothing owed tears down at once. */
    uint64_t w = LOCK_MAKE_STATE(0, 0, 0);
    step_lock("td idle: the destroy tears down", &w, T_TEARDOWN,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_DESTROY);
    step_lock("td idle: a writer after it is refused", &w, T_RW_ACQ,
              LOCK_MAKE_STATE_TD(1, 0, 0, 0), G_NONE);
  }
  lock_walk();

  /* ===== the cache word =====
   * Each axis has its own request: an acquire opens or joins the request of
   * its own axis whatever the other axis holds, and its own answer closes it.
   * Write permission serves the writers and the readers parked on the read
   * request, holders of the turn from its transition on; the read request
   * stays out, covered, and its later grant serves the readers parked on it
   * since or, with none, is returned in the transition that closes it.  The
   * destroy's notice, after the retire, records owed while the read request
   * is out; GONE closes the request and, on owed, owes the answer. */
  const uint32_t I = CACHE_ST_IDLE, Q = CACHE_ST_REQ, G = CACHE_ST_GRANT;
  const uint32_t RMAX = (uint32_t)CACHE_CNT_MASK;
  const uint32_t WMAX = (uint32_t)CACHE_RW_CNT_MASK;

  if (CACHE_OWED_BIT != OWED_BIT || CACHE_OWED(OWED_BIT) != 1u ||
      (CACHE_MAKE(G, G, WMAX, RMAX) & (OWED_BIT | SPARE_BIT)) != 0u) {
    (void)fprintf(stderr, "FAIL [layout]: owed is not bit 59 of the cache "
                          "word, alone\n");
    g_rc = 1;
  }

  /* ACQ_RO */
  chk_cache("roacq opens the read request", cw(I, I, 0, 0, 0), CACHE_OP_ACQ_RO,
            cw(I, Q, 0, 0, 1), CACHE_ACT_SEND_RO);
  chk_cache("roacq opens it with the write request out", cw(Q, I, 0, 1, 0),
            CACHE_OP_ACQ_RO, cw(Q, Q, 0, 1, 1), CACHE_ACT_SEND_RO);
  chk_cache("roacq joins the read request", cw(I, Q, 0, 0, 1), CACHE_OP_ACQ_RO,
            cw(I, Q, 0, 0, 2), CACHE_ACT_PARK);
  chk_cache("roacq joins it with the write request out", cw(Q, Q, 0, 1, 1),
            CACHE_OP_ACQ_RO, cw(Q, Q, 0, 1, 2), CACHE_ACT_PARK);
  chk_cache("roacq joins a covered request, opening none", cw(I, Q, 0, 0, 0),
            CACHE_OP_ACQ_RO, cw(I, Q, 0, 0, 1), CACHE_ACT_PARK);
  chk_cache("roacq joins a covered request with the write request out",
            cw(Q, Q, 0, 1, 0), CACHE_OP_ACQ_RO, cw(Q, Q, 0, 1, 1),
            CACHE_ACT_PARK);
  chk_cache("roacq under the write grant is a local hit", cw(G, I, 0, 1, 0),
            CACHE_OP_ACQ_RO, cw(G, I, 0, 1, 1), CACHE_ACT_SELF_SERVE);
  chk_cache("roacq under the write grant, the request covered, is a local hit",
            cw(G, Q, 0, 1, 2), CACHE_OP_ACQ_RO, cw(G, Q, 0, 1, 3),
            CACHE_ACT_SELF_SERVE);
  chk_cache("roacq under the read grant is a local hit", cw(I, G, 0, 0, 1),
            CACHE_OP_ACQ_RO, cw(I, G, 0, 0, 2), CACHE_ACT_SELF_SERVE);
  chk_cache("roacq under the read grant, the write request out",
            cw(Q, G, 0, 1, 1), CACHE_OP_ACQ_RO, cw(Q, G, 0, 1, 2),
            CACHE_ACT_SELF_SERVE);
  chk_cache("roacq on a full count is late", cw(I, G, 0, 0, RMAX),
            CACHE_OP_ACQ_RO, cw(I, G, 0, 0, RMAX), CACHE_ACT_LATE);

  /* ACQ_RW */
  chk_cache("rwacq opens the write request", cw(I, I, 0, 0, 0), CACHE_OP_ACQ_RW,
            cw(Q, I, 0, 1, 0), CACHE_ACT_SEND_RW);
  chk_cache("rwacq opens it with the read request out", cw(I, Q, 0, 0, 2),
            CACHE_OP_ACQ_RW, cw(Q, Q, 0, 1, 2), CACHE_ACT_SEND_RW);
  chk_cache("rwacq opens it with a covered request out", cw(I, Q, 0, 0, 0),
            CACHE_OP_ACQ_RW, cw(Q, Q, 0, 1, 0), CACHE_ACT_SEND_RW);
  chk_cache("rwacq opens it under the read grant", cw(I, G, 0, 0, 2),
            CACHE_OP_ACQ_RW, cw(Q, G, 0, 1, 2), CACHE_ACT_SEND_RW);
  chk_cache("rwacq joins the write request", cw(Q, I, 0, 1, 0), CACHE_OP_ACQ_RW,
            cw(Q, I, 0, 2, 0), CACHE_ACT_PARK);
  chk_cache("rwacq under the write grant is a local hit", cw(G, I, 0, 1, 0),
            CACHE_OP_ACQ_RW, cw(G, I, 0, 2, 0), CACHE_ACT_SELF_SERVE);
  chk_cache("rwacq under the turn its covered readers hold is a local hit",
            cw(G, Q, 0, 0, 1), CACHE_OP_ACQ_RW, cw(G, Q, 0, 1, 1),
            CACHE_ACT_SELF_SERVE);
  chk_cache("rwacq on a full count is late", cw(G, I, 0, WMAX, 0),
            CACHE_OP_ACQ_RW, cw(G, I, 0, WMAX, 0), CACHE_ACT_LATE);

  /* GRANT_RW: the readers counted on the read request stay in the count,
   * holders of the turn, and the request stays out. */
  chk_cache("rwgrant serves its writers", cw(Q, I, 0, 1, 0), CACHE_OP_GRANT_RW,
            cw(G, I, 0, 1, 0), CACHE_ACT_DRAIN_RW);
  chk_cache("rwgrant keeps the parked readers, holders of the turn",
            cw(Q, Q, 0, 1, 2), CACHE_OP_GRANT_RW, cw(G, Q, 0, 1, 2),
            CACHE_ACT_DRAIN_RW);
  chk_cache("rwgrant with a covered request out and nobody on it",
            cw(Q, Q, 0, 2, 0), CACHE_OP_GRANT_RW, cw(G, Q, 0, 2, 0),
            CACHE_ACT_DRAIN_RW);
  chk_cache("rwgrant with no writer counted is late", cw(Q, Q, 0, 0, 2),
            CACHE_OP_GRANT_RW, cw(Q, Q, 0, 0, 2), CACHE_ACT_LATE);
  chk_cache("rwgrant at idle is late", cw(I, I, 0, 0, 0), CACHE_OP_GRANT_RW,
            cw(I, I, 0, 0, 0), CACHE_ACT_LATE);
  chk_cache("rwgrant at a live hold is late", cw(G, I, 0, 1, 0),
            CACHE_OP_GRANT_RW, cw(G, I, 0, 1, 0), CACHE_ACT_LATE);
  chk_cache("rwgrant under a held read grant is late", cw(Q, G, 0, 1, 1),
            CACHE_OP_GRANT_RW, cw(Q, G, 0, 1, 1), CACHE_ACT_LATE);
  chk_cache("rwgrant with readers counted on no request is late",
            cw(Q, I, 0, 1, 1), CACHE_OP_GRANT_RW, cw(Q, I, 0, 1, 1),
            CACHE_ACT_LATE);

  /* GRANT_RO: one transition decides between serving and returning. */
  chk_cache("rogrant serves the readers parked on the request",
            cw(I, Q, 0, 0, 2), CACHE_OP_GRANT_RO, cw(I, G, 0, 0, 2),
            CACHE_ACT_DRAIN_RO);
  chk_cache("rogrant with the write request out", cw(Q, Q, 0, 1, 2),
            CACHE_OP_GRANT_RO, cw(Q, G, 0, 1, 2), CACHE_ACT_DRAIN_RO);
  chk_cache("rogrant that finds no reader closes the request and goes back",
            cw(I, Q, 0, 0, 0), CACHE_OP_GRANT_RO, cw(I, I, 0, 0, 0),
            CACHE_ACT_REL_RO);
  chk_cache("rogrant that finds no reader, the write request out",
            cw(Q, Q, 0, 1, 0), CACHE_OP_GRANT_RO, cw(Q, I, 0, 1, 0),
            CACHE_ACT_REL_RO);
  chk_cache("rogrant at idle is late", cw(I, I, 0, 0, 0), CACHE_OP_GRANT_RO,
            cw(I, I, 0, 0, 0), CACHE_ACT_LATE);
  chk_cache("rogrant at a held read grant is late", cw(I, G, 0, 0, 1),
            CACHE_OP_GRANT_RO, cw(I, G, 0, 0, 1), CACHE_ACT_LATE);
  chk_cache("rogrant under a held write grant is late", cw(G, Q, 0, 1, 1),
            CACHE_OP_GRANT_RO, cw(G, Q, 0, 1, 1), CACHE_ACT_LATE);
  chk_cache("rogrant under a held write grant, nobody on the request, is late",
            cw(G, Q, 0, 1, 0), CACHE_OP_GRANT_RO, cw(G, Q, 0, 1, 0),
            CACHE_ACT_LATE);
  chk_cache("rogrant on a request whose destroy answer is owed is late",
            cw(I, Q, 1, 0, 0), CACHE_OP_GRANT_RO, cw(I, Q, 1, 0, 0),
            CACHE_ACT_LATE);
  chk_cache("rogrant on owed with readers parked is late", cw(I, Q, 1, 0, 1),
            CACHE_OP_GRANT_RO, cw(I, Q, 1, 0, 1), CACHE_ACT_LATE);

  /* REL_RW / REL_RO: the write turn's zero edge waits for every writer and
   * every reader under it, covered or a local hit. */
  chk_cache("rwrel with a writer left", cw(G, I, 0, 2, 0), CACHE_OP_REL_RW,
            cw(G, I, 0, 1, 0), CACHE_ACT_NONE);
  chk_cache("rwrel with a covered reader left: the turn holds",
            cw(G, Q, 0, 1, 1), CACHE_OP_REL_RW, cw(G, Q, 0, 0, 1),
            CACHE_ACT_NONE);
  chk_cache("rwrel at the zero edge", cw(G, I, 0, 1, 0), CACHE_OP_REL_RW,
            cw(I, I, 0, 0, 0), CACHE_ACT_REL_RW);
  chk_cache("rwrel at the zero edge, the covered request stays out",
            cw(G, Q, 0, 1, 0), CACHE_OP_REL_RW, cw(I, Q, 0, 0, 0),
            CACHE_ACT_REL_RW);
  chk_cache("rorel of a covered reader with the writer left", cw(G, Q, 0, 1, 1),
            CACHE_OP_REL_RO, cw(G, Q, 0, 1, 0), CACHE_ACT_NONE);
  chk_cache("rorel of the last covered reader ends the turn", cw(G, Q, 0, 0, 1),
            CACHE_OP_REL_RO, cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
  chk_cache("rorel of the last reader under the turn ends it",
            cw(G, I, 0, 0, 1), CACHE_OP_REL_RO, cw(I, I, 0, 0, 0),
            CACHE_ACT_REL_RW);
  chk_cache("rorel with a reader left", cw(I, G, 0, 0, 2), CACHE_OP_REL_RO,
            cw(I, G, 0, 0, 1), CACHE_ACT_NONE);
  chk_cache("rorel at the zero edge", cw(I, G, 0, 0, 1), CACHE_OP_REL_RO,
            cw(I, I, 0, 0, 0), CACHE_ACT_REL_RO);
  chk_cache("rorel at the zero edge, the write request out", cw(Q, G, 0, 1, 1),
            CACHE_OP_REL_RO, cw(Q, I, 0, 1, 0), CACHE_ACT_REL_RO);

  /* NOTICE, after the retire: owed while the read request is out. */
  chk_cache("notice with a covered request out defers its answer",
            cw(I, Q, 0, 0, 0), CACHE_OP_NOTICE, cw(I, Q, 1, 0, 0),
            CACHE_ACT_DEFER);
  chk_cache("notice with readers parked on the request defers its answer",
            cw(I, Q, 0, 0, 1), CACHE_OP_NOTICE, cw(I, Q, 1, 0, 1),
            CACHE_ACT_DEFER);
  chk_cache("notice with both requests out defers its answer to the read",
            cw(Q, Q, 0, 1, 0), CACHE_OP_NOTICE, cw(Q, Q, 1, 1, 0),
            CACHE_ACT_DEFER);
  chk_cache("notice with no request out answers now", cw(I, I, 0, 0, 0),
            CACHE_OP_NOTICE, cw(I, I, 0, 0, 0), CACHE_ACT_NONE);
  chk_cache("notice with the write request alone out answers now",
            cw(Q, I, 0, 1, 0), CACHE_OP_NOTICE, cw(Q, I, 0, 1, 0),
            CACHE_ACT_NONE);
  chk_cache("notice at a held read grant answers now", cw(I, G, 0, 0, 1),
            CACHE_OP_NOTICE, cw(I, G, 0, 0, 1), CACHE_ACT_NONE);
  chk_cache("a second notice is late", cw(I, Q, 1, 0, 0), CACHE_OP_NOTICE,
            cw(I, Q, 1, 0, 0), CACHE_ACT_LATE);

  /* GONE: the request's answer when it found no block. */
  chk_cache("gone closes a covered request", cw(I, Q, 0, 0, 0), CACHE_OP_GONE,
            cw(I, I, 0, 0, 0), CACHE_ACT_GONE);
  chk_cache("gone closes the request the destroy's answer waits for",
            cw(I, Q, 1, 0, 0), CACHE_OP_GONE, cw(I, I, 0, 0, 0),
            CACHE_ACT_RETIRED);
  chk_cache("gone closes the read request alone", cw(Q, Q, 0, 1, 0),
            CACHE_OP_GONE, cw(Q, I, 0, 1, 0), CACHE_ACT_GONE);
  chk_cache("gone on owed closes the read request alone", cw(Q, Q, 1, 1, 0),
            CACHE_OP_GONE, cw(Q, I, 0, 1, 0), CACHE_ACT_RETIRED);
  chk_cache_axis("gone with readers parked closes, its caller judges them",
                 cw(I, Q, 0, 0, 2), CACHE_OP_GONE, I, 0u, CACHE_ACT_GONE);
  chk_cache_axis("gone on owed with readers parked", cw(I, Q, 1, 0, 1),
                 CACHE_OP_GONE, I, 0u, CACHE_ACT_RETIRED);
  chk_cache("gone with no request out is late", cw(I, I, 0, 0, 0),
            CACHE_OP_GONE, cw(I, I, 0, 0, 0), CACHE_ACT_LATE);
  chk_cache("gone at a held read grant is late", cw(I, G, 0, 0, 1),
            CACHE_OP_GONE, cw(I, G, 0, 0, 1), CACHE_ACT_LATE);

  {
    /* The write turn arrives while the read request is out: the grant serves
     * the writer and both parked readers, all holders of the turn; a reader
     * that arrives under it is a local hit; the turn ends with the last of
     * them, a covered reader here, and the request stays out.  A reader
     * after the turn joins it, opening none, and its grant serves that one. */
    uint64_t c = cw(I, I, 0, 0, 0);
    step_cache("cover: a reader requests", &c, CACHE_OP_ACQ_RO,
               cw(I, Q, 0, 0, 1), CACHE_ACT_SEND_RO);
    step_cache("cover: a second reader joins", &c, CACHE_OP_ACQ_RO,
               cw(I, Q, 0, 0, 2), CACHE_ACT_PARK);
    step_cache("cover: a writer requests at once", &c, CACHE_OP_ACQ_RW,
               cw(Q, Q, 0, 1, 2), CACHE_ACT_SEND_RW);
    step_cache("cover: the write grant serves all three", &c, CACHE_OP_GRANT_RW,
               cw(G, Q, 0, 1, 2), CACHE_ACT_DRAIN_RW);
    step_cache("cover: a reader under the grant is a local hit", &c,
               CACHE_OP_ACQ_RO, cw(G, Q, 0, 1, 3), CACHE_ACT_SELF_SERVE);
    step_cache("cover: it releases", &c, CACHE_OP_REL_RO, cw(G, Q, 0, 1, 2),
               CACHE_ACT_NONE);
    step_cache("cover: the writer releases, the readers hold the turn", &c,
               CACHE_OP_REL_RW, cw(G, Q, 0, 0, 2), CACHE_ACT_NONE);
    step_cache("cover: a covered reader releases", &c, CACHE_OP_REL_RO,
               cw(G, Q, 0, 0, 1), CACHE_ACT_NONE);
    step_cache("cover: the last covered reader ends the turn", &c,
               CACHE_OP_REL_RO, cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
    step_cache("cover: a reader after the turn joins the request", &c,
               CACHE_OP_ACQ_RO, cw(I, Q, 0, 0, 1), CACHE_ACT_PARK);
    step_cache("cover: the read grant serves it", &c, CACHE_OP_GRANT_RO,
               cw(I, G, 0, 0, 1), CACHE_ACT_DRAIN_RO);
    step_cache("cover: the read grant goes back", &c, CACHE_OP_REL_RO,
               cw(I, I, 0, 0, 0), CACHE_ACT_REL_RO);
  }
  {
    /* The writer releases last: it ends the turn; the read grant that follows
     * finds nobody and is returned in the transition that closes it. */
    uint64_t c = cw(Q, Q, 0, 1, 1);
    step_cache("returned: the write grant", &c, CACHE_OP_GRANT_RW,
               cw(G, Q, 0, 1, 1), CACHE_ACT_DRAIN_RW);
    step_cache("returned: the covered reader releases", &c, CACHE_OP_REL_RO,
               cw(G, Q, 0, 1, 0), CACHE_ACT_NONE);
    step_cache("returned: the writer ends the turn", &c, CACHE_OP_REL_RW,
               cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
    step_cache("returned: the read grant finds nobody and goes back", &c,
               CACHE_OP_GRANT_RO, cw(I, I, 0, 0, 0), CACHE_ACT_REL_RO);
  }
  {
    /* Two write turns cover one read request: the second serves the reader
     * that joined it after the first. */
    uint64_t c = cw(Q, Q, 0, 1, 1);
    step_cache("two covers: the first grant", &c, CACHE_OP_GRANT_RW,
               cw(G, Q, 0, 1, 1), CACHE_ACT_DRAIN_RW);
    step_cache("two covers: the writer releases", &c, CACHE_OP_REL_RW,
               cw(G, Q, 0, 0, 1), CACHE_ACT_NONE);
    step_cache("two covers: the covered reader ends the turn", &c,
               CACHE_OP_REL_RO, cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
    step_cache("two covers: a reader joins the request", &c, CACHE_OP_ACQ_RO,
               cw(I, Q, 0, 0, 1), CACHE_ACT_PARK);
    step_cache("two covers: a writer requests", &c, CACHE_OP_ACQ_RW,
               cw(Q, Q, 0, 1, 1), CACHE_ACT_SEND_RW);
    step_cache("two covers: the second grant serves the joiner", &c,
               CACHE_OP_GRANT_RW, cw(G, Q, 0, 1, 1), CACHE_ACT_DRAIN_RW);
    step_cache("two covers: the joiner releases", &c, CACHE_OP_REL_RO,
               cw(G, Q, 0, 1, 0), CACHE_ACT_NONE);
    step_cache("two covers: the writer ends the turn", &c, CACHE_OP_REL_RW,
               cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
    step_cache("two covers: the read grant goes back", &c, CACHE_OP_GRANT_RO,
               cw(I, I, 0, 0, 0), CACHE_ACT_REL_RO);
  }
  {
    /* The read grant arrives first, the write request out: it serves the
     * readers and no writer; the write grant follows their release. */
    uint64_t c = cw(Q, Q, 0, 1, 2);
    step_cache("read first: the read grant", &c, CACHE_OP_GRANT_RO,
               cw(Q, G, 0, 1, 2), CACHE_ACT_DRAIN_RO);
    step_cache("read first: a reader releases", &c, CACHE_OP_REL_RO,
               cw(Q, G, 0, 1, 1), CACHE_ACT_NONE);
    step_cache("read first: the read grant goes back", &c, CACHE_OP_REL_RO,
               cw(Q, I, 0, 1, 0), CACHE_ACT_REL_RO);
    step_cache("read first: the write grant", &c, CACHE_OP_GRANT_RW,
               cw(G, I, 0, 1, 0), CACHE_ACT_DRAIN_RW);
  }
  {
    /* A holder of the write turn becomes a reader while a covered request is
     * out: it joins as a holder, and the turn ends at its read release. */
    uint64_t c = cw(G, Q, 0, 1, 0);
    step_cache("downgrade: the join", &c, CACHE_OP_ACQ_RO, cw(G, Q, 0, 1, 1),
               CACHE_ACT_SELF_SERVE);
    step_cache("downgrade: the write release", &c, CACHE_OP_REL_RW,
               cw(G, Q, 0, 0, 1), CACHE_ACT_NONE);
    step_cache("downgrade: the read release ends the turn", &c, CACHE_OP_REL_RO,
               cw(I, Q, 0, 0, 0), CACHE_ACT_REL_RW);
    step_cache("downgrade: the read grant goes back", &c, CACHE_OP_GRANT_RO,
               cw(I, I, 0, 0, 0), CACHE_ACT_REL_RO);
  }
  {
    /* The block is destroyed with a covered request out.  GONE first: it
     * closes the request quietly, and the notice then answers at once. */
    uint64_t c = cw(I, Q, 0, 0, 0);
    step_cache("destroyed, GONE first: GONE", &c, CACHE_OP_GONE,
               cw(I, I, 0, 0, 0), CACHE_ACT_GONE);
    step_cache("destroyed, GONE first: the notice answers now", &c,
               CACHE_OP_NOTICE, cw(I, I, 0, 0, 0), CACHE_ACT_NONE);
  }
  {
    /* The notice first: it defers its answer to the request, whose GONE then
     * owes it. */
    uint64_t c = cw(I, Q, 0, 0, 0);
    step_cache("destroyed, notice first: the notice", &c, CACHE_OP_NOTICE,
               cw(I, Q, 1, 0, 0), CACHE_ACT_DEFER);
    step_cache("destroyed, notice first: GONE owes the answer", &c,
               CACHE_OP_GONE, cw(I, I, 0, 0, 0), CACHE_ACT_RETIRED);
  }
  cache_walk();

  if (g_rc != 0) {
    return 1;
  }
  printf("PASS excl_compute_next: %d transitions (the lock word: RW/RO "
         "ACQ/REL, D6 rw->rw chain, D7 new-RO-while-RW-waiting, state_bit "
         "normalization, the teardown mark and every reachable word; the "
         "cache word: one request per axis, write permission that serves the "
         "parked readers as holders of the turn and leaves their request out, "
         "the read grant that serves the readers parked since or goes back in "
         "its one transition, the notice's owed and GONE, and every reachable "
         "word with its parked and holding populations) all correct\n",
         g_checks);
  return 0;
}
#endif /* ARTS_RETENTION_PURGE */

#ifdef ARTS_RETENTION_RETAIN
/* RETAIN's cache arbiter cache_owner_compute_next, its parked-population
 * reading, and the home arbiter lock_owner_compute_next with the destroy's
 * mark and the zero-count edge. */
static uint64_t cache_owner_compute_next(uint64_t cur, int op,
                                         uint32_t *out_action);
static uint64_t lock_owner_compute_next(uint64_t cur, int op,
                                        unsigned int new_owner,
                                        uint32_t *out_action);
static inline bool lock_owner_zero_counts(uint64_t pre, uint64_t next);
static inline bool cache_owner_serves_ro(uint64_t s);
static inline uint32_t cache_owner_parked_rw(uint64_t s);
static inline uint32_t cache_owner_parked_ro(uint64_t s);

static int g_rc = 0;
static int g_checks = 0;

#define NT ARTS_EXCL_NO_TARGET
#define W(own, rws, ros, mt, wc, rc) CACHE_MAKE_FULL(own, rws, ros, mt, wc, rc)
/* The destroy's owed, written out by hand: bit 43, below migrate_target
 * (57..44) and above the spare bit 42. */
#define OWED ((uint64_t)1 << 43)
#define SPARE ((uint64_t)1 << 42)
_Static_assert(OWED == CACHE_OWED_BIT, "owed is bit 43 of the word");

/* The readers a transition resumes, as its commit site computes them: a read
 * grant's drain, from its pre-image. */
static uint32_t owed_ro(uint64_t pre, uint32_t act) {
  return act == CACHE_ACT_DRAIN_RO ? cache_owner_parked_ro(pre) : 0u;
}

/* One step of a cache-word sequence: apply `op`, check the whole word (the
 * debt, owed and the spare bit included) and the action, carry the word on. */
static void step_owner(const char *name, uint64_t *cur, int op, uint64_t want,
                       uint32_t ex_act) {
  uint32_t act = 0xffffffff;
  uint64_t next = cache_owner_compute_next(*cur, op, &act);
  g_checks++;
  if (next != want || act != ex_act) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out %llx act=%u, expected %llx "
                  "act=%u\n",
                  name, (unsigned long long)*cur, op, (unsigned long long)next,
                  act, (unsigned long long)want, ex_act);
    g_rc = 1;
  }
  *cur = next;
}

static void chk_owner(const char *name, uint64_t cur, int op, uint64_t want,
                      uint32_t ex_act) {
  step_owner(name, &cur, op, want, ex_act);
}

/* A read answer (op), checked with the readers it resumes. */
static void chk_answer(const char *name, uint64_t cur, int op, uint64_t want,
                       uint32_t ex_act, uint32_t ex_resumed) {
  uint32_t act = 0xffffffff;
  uint64_t next = cache_owner_compute_next(cur, op, &act);
  uint32_t resumed = owed_ro(cur, act);
  g_checks++;
  if (next != want || act != ex_act || resumed != ex_resumed) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out %llx act=%u resumed=%u, "
                  "expected %llx act=%u resumed=%u\n",
                  name, (unsigned long long)cur, op, (unsigned long long)next,
                  act, resumed, (unsigned long long)want, ex_act, ex_resumed);
    g_rc = 1;
  }
}

static void chk_parked(const char *name, uint64_t s, uint32_t ex_rw,
                       uint32_t ex_ro) {
  g_checks++;
  if (cache_owner_parked_rw(s) != ex_rw || cache_owner_parked_ro(s) != ex_ro) {
    (void)fprintf(stderr,
                  "FAIL [%s]: parked rw=%u ro=%u, expected rw=%u ro=%u\n", name,
                  cache_owner_parked_rw(s), cache_owner_parked_ro(s), ex_rw,
                  ex_ro);
    g_rc = 1;
  }
}

/* GONE's verdict at its requester: readers parked on the request (at an owner
 * the count is holders, none parked) end the run. */
static void chk_gone(const char *name, uint64_t cur, uint64_t want,
                     uint32_t ex_act, bool ex_ends) {
  chk_owner(name, cur, CACHE_OP_GONE, want, ex_act);
  g_checks++;
  if ((cache_owner_parked_ro(cur) != 0u) != ex_ends) {
    (void)fprintf(stderr,
                  "FAIL [%s]: GONE on %llx: the run %s, expected it to %s\n",
                  name, (unsigned long long)cur,
                  cache_owner_parked_ro(cur) != 0u ? "ends" : "goes on",
                  ex_ends ? "end" : "go on");
    g_rc = 1;
  }
}

/* owed is set by the notice alone and taken off by the read request's closers
 * alone: every other transition carries it as it is. */
static void chk_carries_owed(const char *name, uint64_t cur, int op) {
  uint32_t a0 = 0xffffffff, a1 = 0xffffffff;
  uint64_t n0 = cache_owner_compute_next(cur, op, &a0);
  uint64_t n1 = cache_owner_compute_next(cur | OWED, op, &a1);
  g_checks++;
  if ((n0 & OWED) != 0u || n1 != (n0 | OWED) || a1 != a0) {
    (void)fprintf(stderr,
                  "FAIL [%s]: op=%d on %llx => %llx act=%u, on it with owed => "
                  "%llx act=%u (owed must ride the transition unchanged)\n",
                  name, op, (unsigned long long)cur, (unsigned long long)n0, a0,
                  (unsigned long long)n1, a1);
    g_rc = 1;
  }
}

static void chk_lock(const char *name, uint64_t cur, int op,
                     unsigned int new_owner, uint64_t want, uint32_t ex_act) {
  uint32_t act = 0xffffffff;
  uint64_t next = lock_owner_compute_next(cur, op, new_owner, &act);
  g_checks++;
  if (next != want || act != ex_act) {
    (void)fprintf(stderr,
                  "FAIL [%s]: in %llx op=%d => out %llx act=%u, expected %llx "
                  "act=%u\n",
                  name, (unsigned long long)cur, op, (unsigned long long)next,
                  act, (unsigned long long)want, ex_act);
    g_rc = 1;
  }
}

static void chk_zero(const char *name, uint64_t pre, uint64_t next, bool want) {
  bool got = lock_owner_zero_counts(pre, next);
  g_checks++;
  if (got != want) {
    (void)fprintf(stderr,
                  "FAIL [%s]: zero_counts(%llx -> %llx) = %d, expected %d\n",
                  name, (unsigned long long)pre, (unsigned long long)next,
                  (int)got, (int)want);
    g_rc = 1;
  }
}

/* A home transition, checked with whether it is the counting step that takes
 * the marked word to zero counts (the step that retires the home). */
static void chk_lock_z(const char *name, uint64_t cur, int op,
                       unsigned int new_owner, uint64_t want, uint32_t ex_act,
                       bool ex_zero) {
  uint32_t act = 0xffffffff;
  chk_lock(name, cur, op, new_owner, want, ex_act);
  chk_zero(name, cur, lock_owner_compute_next(cur, op, new_owner, &act),
           ex_zero);
}

/* The destroy's mark from each live phase keeps owner, w and r, is never the
 * zero-count step itself, and a cancel leaves a live word as it is. */
static void mark_rows(void) {
  static const uint32_t phases[3] = {EXCL_PHASE_IDLE, EXCL_PHASE_RW,
                                     EXCL_PHASE_RO};
  static const uint32_t counts[6][2] = {{0, 0}, {1, 0}, {0, 1},
                                        {1, 1}, {2, 1}, {1, 2}};
  static const unsigned int owners[2] = {5u,
                                         (unsigned int)EXCL_STATE_OWNER_MASK};
  char name[128];
  for (int p = 0; p < 3; p++) {
    for (int o = 0; o < 2; o++) {
      for (int k = 0; k < 6; k++) {
        uint32_t w = counts[k][0], r = counts[k][1];
        uint64_t cur = LOCK_MAKE(phases[p], owners[o], w, r);
        (void)snprintf(name, sizeof(name),
                       "the mark on phase %u, owner %u w %u r %u kept",
                       phases[p], owners[o], w, r);
        chk_lock_z(name, cur, EXCL_OP_TEARDOWN, 0u,
                   LOCK_MAKE(EXCL_PHASE_MARKED, owners[o], w, r),
                   EXCL_ACTION_NONE, false);
        (void)snprintf(name, sizeof(name),
                       "a cancel leaves phase %u (owner %u w %u r %u)",
                       phases[p], owners[o], w, r);
        chk_lock_z(name, cur, EXCL_OP_RO_CANCEL, 0u, cur, EXCL_ACTION_NONE,
                   false);
      }
    }
  }
}

/* Every op on every marked word with (w, r) in {0,1,2}^2 and two owners, the
 * whole word compared: a counting step takes its unit and decides no action
 * (a return or a cancel at r >= 1, a CONFIRM at w >= 1, the callers'
 * precondition); the step that leaves w == 0 && r == 0 is the zero-count
 * step; a read request and a write request leave the word as it is (their
 * callers answer GONE and end the run), and so does the teardown, a row of
 * the table that no run reaches (only the destroy whose begin won marks). */
static void marked_rows(void) {
  static const unsigned int owners[2] = {3u,
                                         (unsigned int)EXCL_STATE_OWNER_MASK};
  char name[128];
  for (int o = 0; o < 2; o++) {
    unsigned int own = owners[o], other = owners[1 - o];
    for (uint32_t w = 0; w <= 2u; w++) {
      for (uint32_t r = 0; r <= 2u; r++) {
        uint64_t t = LOCK_MAKE(EXCL_PHASE_MARKED, own, w, r);
        if (r != 0u) {
          (void)snprintf(name, sizeof(name),
                         "marked: a return takes one from r (owner %u w %u r "
                         "%u)",
                         own, w, r);
          chk_lock_z(name, t, EXCL_OP_RO_RET, 0u,
                     LOCK_MAKE(EXCL_PHASE_MARKED, own, w, r - 1u),
                     EXCL_ACTION_NONE, w == 0u && r == 1u);
          (void)snprintf(name, sizeof(name),
                         "marked: a cancel or a held read's GONE takes one "
                         "from r (owner %u w %u r %u)",
                         own, w, r);
          chk_lock_z(name, t, EXCL_OP_RO_CANCEL, 0u,
                     LOCK_MAKE(EXCL_PHASE_MARKED, own, w, r - 1u),
                     EXCL_ACTION_NONE, w == 0u && r == 1u);
        }
        if (w != 0u) {
          (void)snprintf(name, sizeof(name),
                         "marked: a confirm takes one from w and writes the "
                         "owner (owner %u w %u r %u)",
                         own, w, r);
          chk_lock_z(name, t, EXCL_OP_CONFIRM, other,
                     LOCK_MAKE(EXCL_PHASE_MARKED, other, w - 1u, r),
                     EXCL_ACTION_NONE, w == 1u && r == 0u);
        }
        (void)snprintf(name, sizeof(name),
                       "marked: a write request is not counted (owner %u w %u "
                       "r %u)",
                       own, w, r);
        chk_lock_z(name, t, EXCL_OP_RW_ACQ, other, t, EXCL_ACTION_NONE, false);
        (void)snprintf(name, sizeof(name),
                       "marked: a read request is not counted (owner %u w %u r "
                       "%u)",
                       own, w, r);
        chk_lock_z(name, t, EXCL_OP_RO_ACQ, other, t, EXCL_ACTION_NONE, false);
        (void)snprintf(name, sizeof(name),
                       "marked: the teardown row leaves it (owner %u w %u r "
                       "%u)",
                       own, w, r);
        chk_lock_z(name, t, EXCL_OP_TEARDOWN, other, t, EXCL_ACTION_NONE,
                   false);
      }
    }
  }
}

/* The zero-count edge over every (pre phase, pre w, pre r, next w, next r)
 * with counts <= 2, next in pre's phase and, from a live phase, marked (the
 * mark's own CAS): true exactly when pre is marked with a count above zero and
 * next has both at zero. */
static void zero_table(void) {
  static const uint32_t phases[4] = {EXCL_PHASE_IDLE, EXCL_PHASE_RW,
                                     EXCL_PHASE_RO, EXCL_PHASE_MARKED};
  char name[128];
  for (int p = 0; p < 4; p++) {
    for (uint32_t pw = 0; pw <= 2u; pw++) {
      for (uint32_t pr = 0; pr <= 2u; pr++) {
        for (uint32_t nw = 0; nw <= 2u; nw++) {
          for (uint32_t nr = 0; nr <= 2u; nr++) {
            uint64_t pre = LOCK_MAKE(phases[p], 5u, pw, pr);
            bool want = phases[p] == EXCL_PHASE_MARKED &&
                        (pw != 0u || pr != 0u) && nw == 0u && nr == 0u;
            (void)snprintf(name, sizeof(name),
                           "zero: phase %u, (%u,%u) -> (%u,%u) in that phase",
                           phases[p], pw, pr, nw, nr);
            chk_zero(name, pre, LOCK_MAKE(phases[p], 5u, nw, nr), want);
            if (phases[p] != EXCL_PHASE_MARKED) {
              (void)snprintf(name, sizeof(name),
                             "zero: phase %u, (%u,%u) -> (%u,%u) marked",
                             phases[p], pw, pr, nw, nr);
              chk_zero(name, pre, LOCK_MAKE(EXCL_PHASE_MARKED, 5u, nw, nr),
                       false);
            }
          }
        }
      }
    }
  }
}

/* Every home word reachable from an idle home owned by rank 0 through at most
 * LW_MAX write and read requests, their CONFIRMs and returns, one destroy and
 * the counting steps after it, with ghost counts of the requests the word
 * owes (each a write the home counted and no CONFIRM took, a read counted and
 * no return, cancel or GONE closed).  Every word keeps its counts equal to
 * the ghosts; IDLE has nothing counted, RW a write, RO a read; a marked word
 * stays marked, its counts only fall, and no action is decided on it; the
 * zero-count edge is met at most once per run and only on the marked word.
 * A CONFIRM comes only from a migration the home forwarded (phase RW). */
#define LW_MAX 2u
struct lw_node {
  uint64_t word;
  uint8_t w, r;      /* ghosts */
  uint8_t retired;   /* the zero-count step ran */
  uint8_t forwarded; /* a migration forwarded and not yet confirmed */
};
static void lock_walk(void) {
  enum { CAP = 4096 };
  static struct lw_node seen[CAP];
  int n = 0, head = 0;
  bool mark_kept_rw = false, mark_kept_ro = false, mark_at_zero = false;
  bool zero_by_confirm = false, zero_by_return = false, zero_by_cancel = false;
  memset(seen, 0, sizeof(seen));
  seen[n++].word = LOCK_MAKE(EXCL_PHASE_IDLE, 0u, 0u, 0u);
  while (head < n) {
    const struct lw_node cur = seen[head++];
    uint64_t w = cur.word;
    bool marked = LOCK_PHASE(w) == EXCL_PHASE_MARKED;
    for (int op = 0; op <= 6; op++) {
      struct lw_node nx = cur;
      uint32_t act = 0xffffffff;
      int lop;
      unsigned int nown = 0u;
      switch (op) {
      case 0: /* at the marked word: not counted (the run ends) */
        if (cur.w >= LW_MAX && !marked) {
          continue;
        }
        lop = EXCL_OP_RW_ACQ;
        nx.w += marked ? 0u : 1u;
        break;
      case 1: /* at the marked word: not counted (answered GONE) */
        if (cur.r >= LW_MAX && !marked) {
          continue;
        }
        lop = EXCL_OP_RO_ACQ;
        nx.r += marked ? 0u : 1u;
        break;
      case 2:
        if (!cur.forwarded) {
          continue;
        }
        lop = EXCL_OP_CONFIRM;
        nown = 1u + (unsigned int)(cur.w % 2u);
        nx.w--;
        nx.forwarded = 0;
        break;
      case 3: /* a return; on the marked word also a GONE's or a cancel's */
        if (cur.r == 0u || (!marked && LOCK_PHASE(w) != EXCL_PHASE_RO)) {
          continue;
        }
        lop = EXCL_OP_RO_RET;
        nx.r--;
        break;
      case 4:
        if (cur.r == 0u || !marked) {
          continue;
        }
        lop = EXCL_OP_RO_CANCEL;
        nx.r--;
        break;
      case 5: /* the mark; at the marked word the table's row alone */
        lop = EXCL_OP_TEARDOWN;
        break;
      default: /* a cancel on a live word: no step */
        if (marked) {
          continue;
        }
        lop = EXCL_OP_RO_CANCEL;
        break;
      }
      nx.word = lock_owner_compute_next(w, lop, nown, &act);
      bool zero = lock_owner_zero_counts(w, nx.word);
      g_checks++;
      uint32_t ph = LOCK_PHASE(nx.word);
      bool ok = LOCK_W(nx.word) == nx.w && LOCK_R(nx.word) == nx.r;
      if (ph == EXCL_PHASE_IDLE) {
        ok = ok && nx.w == 0u && nx.r == 0u;
      } else if (ph == EXCL_PHASE_RW) {
        ok = ok && nx.w != 0u;
      } else if (ph == EXCL_PHASE_RO) {
        ok = ok && nx.r != 0u;
      }
      if (marked) {
        ok = ok && ph == EXCL_PHASE_MARKED && act == EXCL_ACTION_NONE &&
             (lop == EXCL_OP_CONFIRM || LOCK_OWNER(nx.word) == LOCK_OWNER(w)) &&
             ((lop != EXCL_OP_RW_ACQ && lop != EXCL_OP_RO_ACQ &&
               lop != EXCL_OP_TEARDOWN) ||
              nx.word == w);
      }
      if (lop == EXCL_OP_TEARDOWN && !marked) {
        ok = ok && ph == EXCL_PHASE_MARKED && act == EXCL_ACTION_NONE &&
             LOCK_OWNER(nx.word) == LOCK_OWNER(w);
        mark_kept_rw |= LOCK_PHASE(w) == EXCL_PHASE_RW;
        mark_kept_ro |= LOCK_PHASE(w) == EXCL_PHASE_RO;
        mark_at_zero |= nx.w == 0u && nx.r == 0u;
        /* the marking frame retires at once when it found zero counts */
        if (nx.w == 0u && nx.r == 0u) {
          nx.retired = 1;
        }
      }
      if (zero) {
        ok = ok && marked && !cur.retired && nx.w == 0u && nx.r == 0u;
        nx.retired = 1;
        zero_by_confirm |= lop == EXCL_OP_CONFIRM;
        zero_by_return |= lop == EXCL_OP_RO_RET;
        zero_by_cancel |= lop == EXCL_OP_RO_CANCEL;
      } else if (marked && nx.w == 0u && nx.r == 0u && !cur.retired) {
        ok = false; /* reached zero counts and no step retires */
      }
      if (!marked && lop != EXCL_OP_TEARDOWN) {
        if (act == EXCL_ACTION_FORWARD_MIGRATE) {
          ok = ok && !nx.forwarded && ph == EXCL_PHASE_RW;
          nx.forwarded = 1;
        }
      }
      if (!ok) {
        (void)fprintf(stderr,
                      "FAIL [lock walk]: %llx (w %u r %u) op=%d => %llx act=%u "
                      "zero=%d (ghost w %u r %u)\n",
                      (unsigned long long)w, cur.w, cur.r, lop,
                      (unsigned long long)nx.word, act, (int)zero, nx.w, nx.r);
        g_rc = 1;
        return;
      }
      int i = 0;
      while (i < n && !(seen[i].word == nx.word && seen[i].w == nx.w &&
                        seen[i].r == nx.r && seen[i].retired == nx.retired &&
                        seen[i].forwarded == nx.forwarded)) {
        i++;
      }
      if (i == n) {
        if (n == CAP) {
          (void)fprintf(stderr, "FAIL [lock walk]: too many states\n");
          g_rc = 1;
          return;
        }
        seen[n++] = nx;
      }
    }
  }
  if (!mark_kept_rw || !mark_kept_ro || !mark_at_zero || !zero_by_confirm ||
      !zero_by_return || !zero_by_cancel) {
    (void)fprintf(stderr,
                  "FAIL [lock walk]: not reached: a mark on the write phase "
                  "(%d), on the read phase (%d), at zero counts (%d); the "
                  "zero-count step by a CONFIRM (%d), a return (%d), a cancel "
                  "(%d)\n",
                  (int)mark_kept_rw, (int)mark_kept_ro, (int)mark_at_zero,
                  (int)zero_by_confirm, (int)zero_by_return,
                  (int)zero_by_cancel);
    g_rc = 1;
  }
  printf("lock walk: %d states\n", n);
}

/* A cache as retain.c's commit sites drive it, with ghost counts of the
 * parked and holding acquires.  The ship, the serve's demote, the self-grant
 * and the recall are the direct CASes of owner_try_execute,
 * owner_serve_readers and excl_recall_on, modelled here from their rows on
 * the fields each one moves (every other field, owed and the debt included,
 * kept).  A legal destroy comes once nothing is held or parked, and after it
 * no acquire or release: its notice, GONE, the request's other answers and a
 * stale recall. */
#define CW_MAX 3u
struct cw_node {
  uint64_t word;
  uint8_t parked_r, live_r, parked_w, live_w;
  uint8_t covered;   /* write permission reached the rank with the request
                      * out */
  uint8_t destroyed; /* the block's destroy happened at its home */
  uint8_t noticed;   /* its notice reached this rank */
  uint8_t answers;   /* answers to the notice sent (by it or a closer) */
};

enum {
  M_SHIP = 100, /* a migration away: own 1 -> 0, the write grant leaves */
  M_DEMOTE,     /* the serve relinquishes the write grant, the bytes stay */
  M_SELF_GRANT, /* the home forwards this resident rank its own write turn */
  M_RECALL,     /* the home recalls a read grant (or overtakes its answer) */
  M_DESTROY,    /* the block's destroy at its home (no step on this word) */
};

static bool cw_serves(uint64_t w) { return cache_owner_serves_ro(w); }

/* The word against the ghosts, and the facts the commit sites lean on. */
static bool cw_invariant(const struct cw_node *s) {
  uint64_t w = s->word;
  uint32_t own = CACHE_OWNER(w), rws = CACHE_RW_ST(w), ros = CACHE_RO_ST(w);
  uint32_t wc = CACHE_RW_CNT(w), rc = CACHE_RO_CNT(w);
  bool serves = cw_serves(w);
  bool read_grant = ros == CACHE_ST_GRANT || ros == CACHE_ST_GRANT_PURGE;
  bool owed = (w & OWED) != 0u;
  return s->parked_r == (serves ? 0u : rc) && s->live_r == (serves ? rc : 0u) &&
         s->parked_w == (rws == CACHE_ST_REQ ? wc : 0u) &&
         s->live_w == (rws == CACHE_ST_GRANT ? wc : 0u) &&
         /* no reader parked with no request out */
         (s->parked_r == 0u || ros == CACHE_ST_REQ) &&
         /* a request out with nobody parked only once write permission
          * covered it */
         (ros != CACHE_ST_REQ || s->parked_r != 0u || s->covered) &&
         (rws == CACHE_ST_REQ) == (s->parked_w != 0u) &&
         (rws != CACHE_ST_IDLE || wc == 0u) &&
         /* a resident rank parks no reader */
         (own == 0u || s->parked_r == 0u) &&
         (rws != CACHE_ST_GRANT || own == 1u) &&
         !(read_grant && (own == 1u || rws == CACHE_ST_GRANT)) &&
         !(read_grant && !CACHE_GRANTED(w)) &&
         !(ros == CACHE_ST_IDLE && CACHE_GRANTED(w)) &&
         /* owed only while the read request is out, after the notice */
         (!owed || (ros == CACHE_ST_REQ && s->noticed)) &&
         /* the notice is answered exactly once: by itself or, deferred, by
          * the request's closer */
         s->answers <= 1u && (!s->noticed || owed || s->answers == 1u) &&
         (!s->noticed || !owed || s->answers == 0u) &&
         CACHE_MIGRATE_TARGET(w) == NT && (w & SPARE) == 0u && rws != 3u;
}

static void cache_walk(void) {
  enum { CAP = 16384 };
  static struct cw_node seen[CAP];
  int n = 0, head = 0;
  bool cover_with_readers = false, hit_at_owner_request_out = false;
  bool ship_request_out = false, join_covered = false;
  bool grant_serves = false, grant_kept_empty = false;
  bool grant_returned_empty = false, own_under_writer = false;
  bool own_under_readers = false, notice_cancels = false;
  bool notice_defers = false, notice_idle = false;
  bool retired_by_grant = false, retired_by_own = false;
  bool retired_by_gone = false, gone_quiet = false, recall_token = false;
  bool recall_returns = false, recall_marks = false;
  memset(seen, 0, sizeof(seen));
  /* an idle first-touch cache, the creator's sticky owner after its
   * release, and a resident rank without the write permission */
  seen[n++].word = W(0, CACHE_ST_IDLE, CACHE_ST_IDLE, NT, 0, 0);
  seen[n++].word = W(1, CACHE_ST_GRANT, CACHE_ST_IDLE, NT, 0, 0);
  seen[n++].word = W(1, CACHE_ST_IDLE, CACHE_ST_IDLE, NT, 0, 0);
  static const int ops[] = {CACHE_OP_ACQ_RW,
                            CACHE_OP_ACQ_RO,
                            CACHE_OP_GRANT_RW,
                            CACHE_OP_GRANT_RO,
                            CACHE_OP_GRANT_RO_MARKED,
                            CACHE_OP_OWN_RO,
                            CACHE_OP_REL_RW,
                            CACHE_OP_REL_RO,
                            CACHE_OP_NOTICE,
                            CACHE_OP_GONE,
                            M_SHIP,
                            M_DEMOTE,
                            M_SELF_GRANT,
                            M_RECALL,
                            M_DESTROY};
  const uint64_t lm = CACHE_OWNER_LEASED_MASK;
  while (head < n) {
    const struct cw_node cur = seen[head++];
    uint64_t w = cur.word;
    uint32_t own = CACHE_OWNER(w), rws = CACHE_RW_ST(w), ros = CACHE_RO_ST(w);
    uint32_t wc = CACHE_RW_CNT(w), rc = CACHE_RO_CNT(w);
    bool quiet = cur.parked_r == 0u && cur.live_r == 0u && cur.parked_w == 0u &&
                 cur.live_w == 0u;
    for (size_t k = 0; k < sizeof(ops) / sizeof(ops[0]); k++) {
      int op = ops[k];
      bool acquire = op == CACHE_OP_ACQ_RW || op == CACHE_OP_ACQ_RO;
      bool release = op == CACHE_OP_REL_RW || op == CACHE_OP_REL_RO;
      if ((acquire || release) && cur.destroyed) {
        continue; /* nothing is acquired or released after a legal destroy */
      }
      if ((op == CACHE_OP_ACQ_RW && cur.parked_w + cur.live_w >= CW_MAX) ||
          (op == CACHE_OP_ACQ_RO && cur.parked_r + cur.live_r >= CW_MAX) ||
          (op == CACHE_OP_REL_RW && cur.live_w == 0u) ||
          (op == CACHE_OP_REL_RO && cur.live_r == 0u) ||
          (op == CACHE_OP_NOTICE && (!cur.destroyed || cur.noticed)) ||
          (op == CACHE_OP_GONE && (!cur.destroyed || ros != CACHE_ST_REQ)) ||
          (op == M_DESTROY && (cur.destroyed || !quiet))) {
        continue;
      }
      struct cw_node nx = cur;
      uint32_t act = CACHE_ACT_NONE;
      bool ok = true;
      g_checks++;
      if (op == M_DESTROY) {
        nx.destroyed = 1;
      } else if (op == M_SHIP) {
        /* owner_try_execute's migration away: no live granted writer, no
         * reader counted; a pending migration means a live acquire, which no
         * legal destroy follows. */
        if (own != 1u || (rws == CACHE_ST_GRANT && wc != 0u) || rc != 0u ||
            cur.destroyed) {
          continue;
        }
        ship_request_out |= ros == CACHE_ST_REQ;
        nx.word = w & ~((uint64_t)1 << 62);
        if (rws == CACHE_ST_GRANT) {
          nx.word &= ~((uint64_t)3 << 60);
        }
      } else if (op == M_DEMOTE) {
        /* owner_serve_readers: resident, the write grant with no writer. */
        if (own != 1u || rws != CACHE_ST_GRANT || wc != 0u) {
          continue;
        }
        nx.word = w & ~((uint64_t)3 << 60);
      } else if (op == M_SELF_GRANT) {
        /* owner_try_execute's self-migration: it drains rw_pending only. */
        if (own != 1u || rws != CACHE_ST_REQ || cur.destroyed) {
          continue;
        }
        nx.word = (w & ~((uint64_t)3 << 60)) | ((uint64_t)CACHE_ST_GRANT << 60);
        nx.live_w += nx.parked_w;
        nx.parked_w = 0u;
      } else if (op == M_RECALL) {
        if (ros == CACHE_ST_GRANT && rc == 0u) {
          nx.word = w & ~(((uint64_t)3 << 58) | lm); /* returned */
          recall_returns = true;
        } else if (ros == CACHE_ST_GRANT) {
          nx.word = (w & ~((uint64_t)3 << 58)) |
                    ((uint64_t)CACHE_ST_GRANT_PURGE << 58);
          recall_marks = true;
        } else if (ros == CACHE_ST_REQ && !CACHE_GRANTED(w)) {
          nx.word = w | lm; /* the early token */
          recall_token = true;
        } else {
          continue;
        }
      } else {
        act = 0xffffffff;
        nx.word = cache_owner_compute_next(w, op, &act);
        if (act == CACHE_ACT_LATE) {
          /* Refused, the word unchanged: never an acquire inside the bound,
           * a holder's release or the notice inside the contract; a
           * message the home never sends here. */
          if (nx.word == w && !acquire && !release && op != CACHE_OP_NOTICE &&
              op != CACHE_OP_GONE) {
            continue;
          }
          ok = false;
        } else if (act == CACHE_ACT_SELF_SERVE) {
          ok = acquire;
          if (op == CACHE_OP_ACQ_RW) {
            nx.live_w++;
          } else {
            nx.live_r++;
            hit_at_owner_request_out |= own == 1u && ros == CACHE_ST_REQ;
          }
        } else if (act == CACHE_ACT_SEND_RW || act == CACHE_ACT_SEND_RO ||
                   act == CACHE_ACT_PARK) {
          if (op == CACHE_OP_ACQ_RW) {
            ok = act ==
                 (rws == CACHE_ST_IDLE ? CACHE_ACT_SEND_RW : CACHE_ACT_PARK);
            nx.parked_w++;
          } else {
            /* A reader nothing here serves opens the read request exactly
             * when that axis is idle, and joins it (a covered one too)
             * otherwise, whatever the write axis holds. */
            ok = op == CACHE_OP_ACQ_RO && !cw_serves(w) &&
                 act == (ros == CACHE_ST_IDLE ? CACHE_ACT_SEND_RO
                                              : CACHE_ACT_PARK);
            join_covered |= act == CACHE_ACT_PARK && cur.parked_r == 0u;
            if (act == CACHE_ACT_SEND_RO) {
              nx.covered = 0;
            }
            nx.parked_r++;
          }
        } else if (act == CACHE_ACT_DRAIN_RW) {
          /* The writers and the readers parked on the read request become
           * holders under the owner bit; the request stays out. */
          ok = op == CACHE_OP_GRANT_RW &&
               cache_owner_parked_rw(w) == cur.parked_w &&
               cache_owner_parked_ro(w) == cur.parked_r &&
               CACHE_RO_ST(nx.word) == ros;
          cover_with_readers |= cur.parked_r != 0u;
          if (ros == CACHE_ST_REQ) {
            nx.covered = 1;
          }
          nx.live_w += nx.parked_w;
          nx.parked_w = 0u;
          nx.live_r += nx.parked_r;
          nx.parked_r = 0u;
        } else if (act == CACHE_ACT_DRAIN_RO) {
          ok = (op == CACHE_OP_GRANT_RO || op == CACHE_OP_GRANT_RO_MARKED) &&
               owed_ro(w, act) == cur.parked_r && cur.parked_r != 0u;
          grant_serves = true;
          nx.live_r += nx.parked_r;
          nx.parked_r = 0u;
          nx.covered = 0;
        } else if (act == CACHE_ACT_RETIRED) {
          /* A closer that found owed: the request closes, nothing is
           * admitted, the deferred answer goes. */
          ok = (op == CACHE_OP_GRANT_RO || op == CACHE_OP_GRANT_RO_MARKED ||
                op == CACHE_OP_OWN_RO || op == CACHE_OP_GONE) &&
               (w & OWED) != 0u && CACHE_RO_ST(nx.word) == CACHE_ST_IDLE;
          retired_by_grant |=
              op == CACHE_OP_GRANT_RO || op == CACHE_OP_GRANT_RO_MARKED;
          retired_by_own |= op == CACHE_OP_OWN_RO;
          retired_by_gone |= op == CACHE_OP_GONE;
          nx.answers++;
          nx.covered = 0;
        } else if (act == CACHE_ACT_GONE) {
          ok = op == CACHE_OP_GONE && cur.parked_r == 0u &&
               CACHE_RO_ST(nx.word) == CACHE_ST_IDLE;
          gone_quiet = true;
          nx.covered = 0;
        } else if (act == CACHE_ACT_CANCELLED) {
          ok = op == CACHE_OP_NOTICE;
          notice_cancels = true;
          nx.noticed = 1;
          nx.answers++;
        } else if (act == CACHE_ACT_DEFER) {
          ok = op == CACHE_OP_NOTICE && ros == CACHE_ST_REQ;
          notice_defers = true;
          nx.noticed = 1;
        } else if (op == CACHE_OP_NOTICE) {
          ok = act == CACHE_ACT_NONE && nx.word == w;
          notice_idle = true;
          nx.noticed = 1;
          nx.answers++;
        } else if (op == CACHE_OP_OWN_RO) {
          /* The owner answers its own request: its readers are holders
           * already, so nobody is resumed. */
          ok = act == CACHE_ACT_NONE && CACHE_RO_CNT(nx.word) == rc;
          own_under_writer |= cur.live_w != 0u;
          own_under_readers |= cur.live_r != 0u;
          nx.covered = 0;
        } else if (op == CACHE_OP_GRANT_RO || op == CACHE_OP_GRANT_RO_MARKED) {
          /* A grant that found nobody: kept (unmarked) or returned at once
           * (marked or early-tokened). */
          ok = cur.parked_r == 0u &&
               (act == CACHE_ACT_NONE || act == CACHE_ACT_REL_RO);
          grant_kept_empty |= act == CACHE_ACT_NONE;
          grant_returned_empty |= act == CACHE_ACT_REL_RO;
          nx.covered = 0;
        } else if (release) {
          ok = act == CACHE_ACT_NONE || act == CACHE_ACT_REL_RO ||
               act == CACHE_ACT_MIGRATE;
          if (op == CACHE_OP_REL_RW) {
            nx.live_w--;
          } else {
            nx.live_r--;
          }
        } else {
          ok = false;
        }
      }
      if (!ok || !cw_invariant(&nx)) {
        (void)fprintf(
            stderr,
            "FAIL [cache walk]: %llx op=%d => %llx act=%u (parked r=%u "
            "w=%u, live r=%u w=%u, covered %u destroyed %u noticed "
            "%u answers %u)\n",
            (unsigned long long)w, op, (unsigned long long)nx.word, act,
            nx.parked_r, nx.parked_w, nx.live_r, nx.live_w, nx.covered,
            nx.destroyed, nx.noticed, nx.answers);
        g_rc = 1;
        return;
      }
      int i = 0;
      while (i < n && memcmp(&seen[i], &nx, sizeof(nx)) != 0) {
        i++;
      }
      if (i == n) {
        if (n == CAP) {
          (void)fprintf(stderr, "FAIL [cache walk]: too many states\n");
          g_rc = 1;
          return;
        }
        seen[n++] = nx;
      }
    }
  }
  if (!cover_with_readers || !hit_at_owner_request_out || !ship_request_out ||
      !join_covered || !grant_serves || !grant_kept_empty ||
      !grant_returned_empty || !own_under_writer || !own_under_readers ||
      !notice_cancels || !notice_defers || !notice_idle || !retired_by_grant ||
      !retired_by_own || !retired_by_gone || !gone_quiet || !recall_token ||
      !recall_returns || !recall_marks) {
    (void)fprintf(
        stderr,
        "FAIL [cache walk]: not reached: write permission covering "
        "parked readers %d, a local hit at an owner with its request "
        "out %d, a migration away with the request out %d, a reader "
        "joining a covered request %d, a read grant serving %d, kept "
        "empty %d, returned empty %d, the owner's own answer under a "
        "live writer %d, under live readers %d, the notice "
        "cancelling %d, deferring %d, at an idle axis %d, owed closed "
        "by a read grant %d, by the own answer %d, by GONE %d, GONE "
        "closing quietly %d, a recall's early token %d, return %d, "
        "mark %d\n",
        (int)cover_with_readers, (int)hit_at_owner_request_out,
        (int)ship_request_out, (int)join_covered, (int)grant_serves,
        (int)grant_kept_empty, (int)grant_returned_empty, (int)own_under_writer,
        (int)own_under_readers, (int)notice_cancels, (int)notice_defers,
        (int)notice_idle, (int)retired_by_grant, (int)retired_by_own,
        (int)retired_by_gone, (int)gone_quiet, (int)recall_token,
        (int)recall_returns, (int)recall_marks);
    g_rc = 1;
  }
  printf("cache walk: %d states\n", n);
}

int main(void) {
  const uint32_t I = CACHE_ST_IDLE, Q = CACHE_ST_REQ, G = CACHE_ST_GRANT,
                 GP = CACHE_ST_GRANT_PURGE;
  const uint64_t LEASED = CACHE_OWNER_LEASED_MASK;
  const uint32_t D = 5u; /* a migrate target */

  /* ===== ACQ_RW: the count and the decision in one transition ===== */
  chk_owner("rwacq joins the held grant", W(1, G, I, NT, 0, 0), CACHE_OP_ACQ_RW,
            W(1, G, I, NT, 1, 0), CACHE_ACT_SELF_SERVE);
  chk_owner("rwacq parks on the request out", W(0, Q, I, NT, 1, 0),
            CACHE_OP_ACQ_RW, W(0, Q, I, NT, 2, 0), CACHE_ACT_PARK);
  chk_owner("rwacq: a resident rank without the permission requests",
            W(1, I, I, NT, 0, 0), CACHE_OP_ACQ_RW, W(1, Q, I, NT, 1, 0),
            CACHE_ACT_SEND_RW);
  chk_owner("rwacq: a non-owner requests, its read request out",
            W(0, I, Q, NT, 0, 1), CACHE_OP_ACQ_RW, W(0, Q, Q, NT, 1, 1),
            CACHE_ACT_SEND_RW);
  chk_owner("rwacq: an owner with its covered read request out joins the "
            "grant",
            W(1, G, Q, NT, 0, 1), CACHE_OP_ACQ_RW, W(1, G, Q, NT, 1, 1),
            CACHE_ACT_SELF_SERVE);
  chk_owner("rwacq: a full count is refused",
            W(1, G, I, NT, CACHE_OWNER_WC_MASK, 0), CACHE_OP_ACQ_RW,
            W(1, G, I, NT, CACHE_OWNER_WC_MASK, 0), CACHE_ACT_LATE);

  /* ===== ACQ_RO: served under the owner bit, the write grant or a read
   * grant; otherwise it opens or joins its own read request ===== */
  chk_owner("roacq: the resident copy serves", W(1, I, I, NT, 0, 0),
            CACHE_OP_ACQ_RO, W(1, I, I, NT, 0, 1), CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: resident with a write request out, ro_st untouched",
            W(1, Q, I, NT, 1, 0), CACHE_OP_ACQ_RO, W(1, Q, I, NT, 1, 1),
            CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: an owner with its covered request out, a local hit",
            W(1, G, Q, NT, 1, 2), CACHE_OP_ACQ_RO, W(1, G, Q, NT, 1, 3),
            CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: a demoted owner with its covered request out, a local hit",
            W(1, I, Q, NT, 0, 0), CACHE_OP_ACQ_RO, W(1, I, Q, NT, 0, 1),
            CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: the write grant serves", W(1, G, I, NT, 1, 0),
            CACHE_OP_ACQ_RO, W(1, G, I, NT, 1, 1), CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: a retained read grant serves",
            W(0, I, G, NT, 0, 0) | LEASED, CACHE_OP_ACQ_RO,
            W(0, I, G, NT, 0, 1) | LEASED, CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: a grant marked for return serves",
            W(0, I, GP, NT, 0, 1) | LEASED, CACHE_OP_ACQ_RO,
            W(0, I, GP, NT, 0, 2) | LEASED, CACHE_ACT_SELF_SERVE);
  chk_owner("roacq: a non-owner opens a read request", W(0, I, I, NT, 0, 0),
            CACHE_OP_ACQ_RO, W(0, I, Q, NT, 0, 1), CACHE_ACT_SEND_RO);
  chk_owner("roacq: a non-owner opens its own read request beside its write "
            "request",
            W(0, Q, I, NT, 1, 0), CACHE_OP_ACQ_RO, W(0, Q, Q, NT, 1, 1),
            CACHE_ACT_SEND_RO);
  chk_owner("roacq coalesces on the read request out", W(0, I, Q, NT, 0, 1),
            CACHE_OP_ACQ_RO, W(0, I, Q, NT, 0, 2), CACHE_ACT_PARK);
  chk_owner("roacq joins the covered request the bytes left behind, opening "
            "none",
            W(0, I, Q, NT, 0, 0), CACHE_OP_ACQ_RO, W(0, I, Q, NT, 0, 1),
            CACHE_ACT_PARK);
  chk_owner("roacq coalesces on the read request out, the write request out",
            W(0, Q, Q, NT, 1, 1), CACHE_OP_ACQ_RO, W(0, Q, Q, NT, 1, 2),
            CACHE_ACT_PARK);
  chk_owner("roacq: a full count is refused",
            W(1, I, I, NT, 0, CACHE_OWNER_RC_MASK), CACHE_OP_ACQ_RO,
            W(1, I, I, NT, 0, CACHE_OWNER_RC_MASK), CACHE_ACT_LATE);

  /* ===== the parked populations a serving transition owes ===== */
  chk_parked("parked: both requests out", W(0, Q, Q, NT, 2, 3), 2, 3);
  chk_parked("parked: resident, writers wait for the self-grant",
             W(1, Q, I, NT, 2, 1), 2, 0);
  chk_parked("parked: an owner with its covered request out, holders only",
             W(1, G, Q, NT, 1, 2), 0, 0);
  chk_parked("parked: under the write grant every count is live",
             W(1, G, I, NT, 2, 1), 0, 0);
  chk_parked("parked: under a read grant the readers are live",
             W(0, I, G, NT, 0, 2) | LEASED, 0, 0);
  chk_parked("parked: under a marked read grant too",
             W(0, Q, GP, NT, 1, 2) | LEASED, 1, 0);
  chk_parked("parked: idle", W(0, I, I, NT, 0, 0), 0, 0);

  /* ===== a migration's DELIVER keeps the read count ===== */
  chk_owner("grant rw: the writers, no reader request out",
            W(0, Q, I, NT, 2, 0), CACHE_OP_GRANT_RW, W(1, G, I, NT, 2, 0),
            CACHE_ACT_DRAIN_RW);
  chk_parked("grant rw: it owes the two writers", W(0, Q, I, NT, 2, 0), 2, 0);
  chk_owner("grant rw: the readers parked on the read request stay counted, "
            "holders under the owner bit, the request out",
            W(0, Q, Q, NT, 1, 3), CACHE_OP_GRANT_RW, W(1, G, Q, NT, 1, 3),
            CACHE_ACT_DRAIN_RW);
  chk_parked("grant rw: it owes the writer and the three readers",
             W(0, Q, Q, NT, 1, 3), 1, 3);
  chk_owner("grant rw: an early recall's token stays with the read request",
            W(0, Q, Q, NT, 1, 1) | LEASED, CACHE_OP_GRANT_RW,
            W(1, G, Q, NT, 1, 1) | LEASED, CACHE_ACT_DRAIN_RW);
  chk_owner("grant rw: a covered request with nobody parked stays out",
            W(0, Q, Q, NT, 1, 0), CACHE_OP_GRANT_RW, W(1, G, Q, NT, 1, 0),
            CACHE_ACT_DRAIN_RW);
  chk_owner("grant rw: no write request out is late", W(0, I, Q, NT, 0, 1),
            CACHE_OP_GRANT_RW, W(0, I, Q, NT, 0, 1), CACHE_ACT_LATE);
  chk_owner("grant rw: at an owner is late", W(1, Q, I, NT, 1, 0),
            CACHE_OP_GRANT_RW, W(1, Q, I, NT, 1, 0), CACHE_ACT_LATE);
  chk_owner("grant rw: under a read grant is late",
            W(0, Q, G, NT, 1, 0) | LEASED, CACHE_OP_GRANT_RW,
            W(0, Q, G, NT, 1, 0) | LEASED, CACHE_ACT_LATE);
  chk_owner("grant rw: under a marked read grant is late",
            W(0, Q, GP, NT, 1, 1) | LEASED, CACHE_OP_GRANT_RW,
            W(0, Q, GP, NT, 1, 1) | LEASED, CACHE_ACT_LATE);
  chk_owner("grant rw: readers counted on no read request is late",
            W(0, Q, I, NT, 1, 1), CACHE_OP_GRANT_RW, W(0, Q, I, NT, 1, 1),
            CACHE_ACT_LATE);

  /* ===== a read DELIVER, one transition deciding on owed ===== */
  chk_answer("grant ro: the parked readers", W(0, I, Q, NT, 0, 2),
             CACHE_OP_GRANT_RO, W(0, I, G, NT, 0, 2) | LEASED,
             CACHE_ACT_DRAIN_RO, 2u);
  chk_answer("grant ro: the write request out", W(0, Q, Q, NT, 1, 1),
             CACHE_OP_GRANT_RO, W(0, Q, G, NT, 1, 1) | LEASED,
             CACHE_ACT_DRAIN_RO, 1u);
  chk_answer("grant ro: an early recall marks the grant for return",
             W(0, I, Q, NT, 0, 1) | LEASED, CACHE_OP_GRANT_RO,
             W(0, I, GP, NT, 0, 1) | LEASED, CACHE_ACT_DRAIN_RO, 1u);
  chk_answer("grant ro: the home marked it for return", W(0, I, Q, NT, 0, 3),
             CACHE_OP_GRANT_RO_MARKED, W(0, I, GP, NT, 0, 3) | LEASED,
             CACHE_ACT_DRAIN_RO, 3u);
  chk_answer("grant ro: nobody parked, unmarked: kept", W(0, I, Q, NT, 0, 0),
             CACHE_OP_GRANT_RO, W(0, I, G, NT, 0, 0) | LEASED, CACHE_ACT_NONE,
             0u);
  chk_answer("grant ro: nobody parked, the write request out: kept",
             W(0, Q, Q, NT, 1, 0), CACHE_OP_GRANT_RO,
             W(0, Q, G, NT, 1, 0) | LEASED, CACHE_ACT_NONE, 0u);
  chk_answer("grant ro: nobody parked, the home marked it: returned at once",
             W(0, I, Q, NT, 0, 0), CACHE_OP_GRANT_RO_MARKED,
             W(0, I, I, NT, 0, 0), CACHE_ACT_REL_RO, 0u);
  chk_answer("grant ro: nobody parked, early-tokened: returned at once",
             W(0, I, Q, NT, 0, 0) | LEASED, CACHE_OP_GRANT_RO,
             W(0, I, I, NT, 0, 0), CACHE_ACT_REL_RO, 0u);
  chk_answer("grant ro: nobody parked, marked and early-tokened: returned",
             W(0, Q, Q, NT, 1, 0) | LEASED, CACHE_OP_GRANT_RO_MARKED,
             W(0, Q, I, NT, 1, 0), CACHE_ACT_REL_RO, 0u);
  chk_answer("grant ro: owed: the request closes, nothing admitted",
             W(0, I, Q, NT, 0, 0) | OWED, CACHE_OP_GRANT_RO,
             W(0, I, I, NT, 0, 0), CACHE_ACT_RETIRED, 0u);
  chk_answer("grant ro marked: owed: closes, the early token with it",
             W(0, I, Q, NT, 0, 0) | OWED | LEASED, CACHE_OP_GRANT_RO_MARKED,
             W(0, I, I, NT, 0, 0), CACHE_ACT_RETIRED, 0u);
  chk_answer("grant ro: owed with a reader parked: nothing admitted",
             W(0, I, Q, NT, 0, 1) | OWED, CACHE_OP_GRANT_RO,
             W(0, I, I, NT, 0, 1), CACHE_ACT_RETIRED, 0u);
  chk_answer("grant ro: no read request out is late", W(0, I, I, NT, 0, 0),
             CACHE_OP_GRANT_RO, W(0, I, I, NT, 0, 0), CACHE_ACT_LATE, 0u);
  chk_answer("grant ro: at an owner is late", W(1, I, Q, NT, 0, 0),
             CACHE_OP_GRANT_RO, W(1, I, Q, NT, 0, 0), CACHE_ACT_LATE, 0u);
  chk_answer("grant ro: under the write grant is late", W(1, G, Q, NT, 1, 0),
             CACHE_OP_GRANT_RO, W(1, G, Q, NT, 1, 0), CACHE_ACT_LATE, 0u);
  chk_answer("grant ro marked: at an owner is late", W(1, G, Q, NT, 0, 1),
             CACHE_OP_GRANT_RO_MARKED, W(1, G, Q, NT, 0, 1), CACHE_ACT_LATE,
             0u);

  /* ===== the owner's answer to its own forwarded read request ===== */
  chk_answer("own ro: under a live writer, its readers holders already",
             W(1, G, Q, NT, 1, 2), CACHE_OP_OWN_RO, W(1, G, I, NT, 1, 2),
             CACHE_ACT_NONE, 0u);
  chk_answer("own ro: beside a live reader, the early token cleared",
             W(1, G, Q, NT, 0, 1) | LEASED, CACHE_OP_OWN_RO,
             W(1, G, I, NT, 0, 1), CACHE_ACT_NONE, 0u);
  chk_answer("own ro: at a demoted owner with nobody", W(1, I, Q, NT, 0, 0),
             CACHE_OP_OWN_RO, W(1, I, I, NT, 0, 0), CACHE_ACT_NONE, 0u);
  chk_answer("own ro: its write request out", W(1, Q, Q, NT, 1, 0),
             CACHE_OP_OWN_RO, W(1, Q, I, NT, 1, 0), CACHE_ACT_NONE, 0u);
  chk_answer("own ro: a migration pending is kept", W(1, G, Q, D, 0, 1),
             CACHE_OP_OWN_RO, W(1, G, I, D, 0, 1), CACHE_ACT_NONE, 0u);
  chk_answer("own ro: owed: closes and owes the answer",
             W(1, I, Q, NT, 0, 0) | OWED, CACHE_OP_OWN_RO, W(1, I, I, NT, 0, 0),
             CACHE_ACT_RETIRED, 0u);
  chk_answer("own ro: owed and the early token",
             W(1, G, Q, NT, 0, 0) | OWED | LEASED, CACHE_OP_OWN_RO,
             W(1, G, I, NT, 0, 0), CACHE_ACT_RETIRED, 0u);
  chk_answer("own ro: not the owner is late", W(0, I, Q, NT, 0, 1),
             CACHE_OP_OWN_RO, W(0, I, Q, NT, 0, 1), CACHE_ACT_LATE, 0u);
  chk_answer("own ro: no read request out is late", W(1, G, I, NT, 0, 0),
             CACHE_OP_OWN_RO, W(1, G, I, NT, 0, 0), CACHE_ACT_LATE, 0u);

  /* ===== releases ===== */
  {
    /* Two writers join the retained grant, a migration is forwarded in, the
     * last release ships the bytes; a writer arriving after that opens a
     * request in the same transition that counts it, so the request always
     * has that writer waiting. */
    uint64_t w = W(1, G, I, NT, 0, 0);
    step_owner("sticky: X joins", &w, CACHE_OP_ACQ_RW, W(1, G, I, NT, 1, 0),
               CACHE_ACT_SELF_SERVE);
    step_owner("sticky: Y joins", &w, CACHE_OP_ACQ_RW, W(1, G, I, NT, 2, 0),
               CACHE_ACT_SELF_SERVE);
    w = W(1, G, I, D, 2, 0); /* the FORWARD installs the target */
    step_owner("sticky: X releases", &w, CACHE_OP_REL_RW, W(1, G, I, D, 1, 0),
               CACHE_ACT_NONE);
    step_owner("sticky: Y's release ships the bytes", &w, CACHE_OP_REL_RW,
               W(0, I, I, NT, 0, 0), CACHE_ACT_MIGRATE);
    step_owner("sticky: Z requests, counted with its request", &w,
               CACHE_OP_ACQ_RW, W(0, Q, I, NT, 1, 0), CACHE_ACT_SEND_RW);
    chk_parked("sticky: the migration back owes Z", w, 1, 0);
  }
  {
    /* Readers live under the write grant outlast the last writer: the grant
     * and the migration wait for the read count's zero edge. */
    uint64_t w = W(1, G, I, D, 1, 1);
    step_owner("rw-ro: the last writer leaves, a reader holds", &w,
               CACHE_OP_REL_RW, W(1, G, I, D, 0, 1), CACHE_ACT_NONE);
    step_owner("rw-ro: the reader's zero edge", &w, CACHE_OP_REL_RO,
               W(1, G, I, D, 0, 0), CACHE_ACT_REL_RO);
  }
  chk_owner("sticky: with no target the last release keeps the grant",
            W(1, G, I, NT, 1, 0), CACHE_OP_REL_RW, W(1, G, I, NT, 0, 0),
            CACHE_ACT_NONE);
  chk_owner("rorel: a marked grant returns at its zero edge",
            W(0, I, GP, NT, 0, 1) | LEASED, CACHE_OP_REL_RO,
            W(0, I, I, NT, 0, 0), CACHE_ACT_REL_RO);
  chk_owner("rorel: an unmarked grant is retained",
            W(0, I, G, NT, 0, 1) | LEASED, CACHE_OP_REL_RO,
            W(0, I, G, NT, 0, 0) | LEASED, CACHE_ACT_REL_RO);
  chk_owner("rorel: a covered reader at an owner, the request left out",
            W(1, G, Q, NT, 0, 1) | LEASED, CACHE_OP_REL_RO,
            W(1, G, Q, NT, 0, 0) | LEASED, CACHE_ACT_REL_RO);
  chk_owner("rorel: a covered reader at a demoted owner, the request out",
            W(1, I, Q, NT, 0, 1), CACHE_OP_REL_RO, W(1, I, Q, NT, 0, 0),
            CACHE_ACT_REL_RO);

  /* ===== the destroy's notice ===== */
  {
    static const uint32_t rcs[3] = {0u, 1u, 3u};
    char name[128];
    for (int g = 0; g < 2; g++) {
      uint32_t ros = g == 0 ? G : GP;
      const char *kind = g == 0 ? "retained" : "marked";
      for (int k = 0; k < 3; k++) {
        (void)snprintf(name, sizeof(name), "notice: cancels a %s grant, rc %u",
                       kind, rcs[k]);
        chk_owner(name, W(0, I, ros, NT, 0, rcs[k]) | LEASED, CACHE_OP_NOTICE,
                  W(0, I, I, NT, 0, rcs[k]), CACHE_ACT_CANCELLED);
        (void)snprintf(name, sizeof(name),
                       "notice: cancels a %s grant, rc %u, the write request "
                       "out",
                       kind, rcs[k]);
        chk_owner(name, W(0, Q, ros, NT, 1, rcs[k]) | LEASED, CACHE_OP_NOTICE,
                  W(0, Q, I, NT, 1, rcs[k]), CACHE_ACT_CANCELLED);
      }
    }
  }
  chk_owner("notice: a cancel keeps a migrate target",
            W(0, I, G, D, 0, 1) | LEASED, CACHE_OP_NOTICE, W(0, I, I, D, 0, 1),
            CACHE_ACT_CANCELLED);
  chk_owner("notice: a covered request out records owed", W(0, I, Q, NT, 0, 0),
            CACHE_OP_NOTICE, W(0, I, Q, NT, 0, 0) | OWED, CACHE_ACT_DEFER);
  chk_owner("notice: a request out with a reader parked records owed",
            W(0, I, Q, NT, 0, 1), CACHE_OP_NOTICE, W(0, I, Q, NT, 0, 1) | OWED,
            CACHE_ACT_DEFER);
  chk_owner("notice: a request with the early token records owed, the token "
            "kept",
            W(0, I, Q, NT, 0, 0) | LEASED, CACHE_OP_NOTICE,
            W(0, I, Q, NT, 0, 0) | LEASED | OWED, CACHE_ACT_DEFER);
  chk_owner("notice: the owner's own covered request records owed",
            W(1, G, Q, NT, 0, 0) | LEASED, CACHE_OP_NOTICE,
            W(1, G, Q, NT, 0, 0) | LEASED | OWED, CACHE_ACT_DEFER);
  chk_owner("notice: a demoted owner's covered request records owed",
            W(1, I, Q, NT, 0, 0), CACHE_OP_NOTICE, W(1, I, Q, NT, 0, 0) | OWED,
            CACHE_ACT_DEFER);
  chk_owner("notice: an idle read axis is left, answered at once",
            W(0, I, I, NT, 0, 0), CACHE_OP_NOTICE, W(0, I, I, NT, 0, 0),
            CACHE_ACT_NONE);
  chk_owner("notice: a write request alone out owes nothing",
            W(0, Q, I, NT, 1, 0), CACHE_OP_NOTICE, W(0, Q, I, NT, 1, 0),
            CACHE_ACT_NONE);
  chk_owner("notice: the sticky owner is left", W(1, G, I, NT, 0, 0),
            CACHE_OP_NOTICE, W(1, G, I, NT, 0, 0), CACHE_ACT_NONE);
  chk_owner("notice: a second notice is refused", W(0, I, Q, NT, 0, 0) | OWED,
            CACHE_OP_NOTICE, W(0, I, Q, NT, 0, 0) | OWED, CACHE_ACT_LATE);
  chk_owner("notice: a retained grant without ro_granted is refused",
            W(0, I, G, NT, 0, 1), CACHE_OP_NOTICE, W(0, I, G, NT, 0, 1),
            CACHE_ACT_LATE);
  chk_owner("notice: a marked grant without ro_granted is refused",
            W(0, I, GP, NT, 0, 0), CACHE_OP_NOTICE, W(0, I, GP, NT, 0, 0),
            CACHE_ACT_LATE);
  /* A reader's release on the word a cancel leaves reaches the rc zero edge
   * with ro_st IDLE before and after: it relinquishes nothing, so no
   * RO_RETURN derives from it. */
  chk_owner("notice: a reader's release after a cancel decides no send",
            W(0, I, I, NT, 0, 1), CACHE_OP_REL_RO, W(0, I, I, NT, 0, 0),
            CACHE_ACT_REL_RO);

  /* ===== GONE at the requester ===== */
  chk_gone("gone: a covered request closes quietly", W(0, I, Q, NT, 0, 0),
           W(0, I, I, NT, 0, 0), CACHE_ACT_GONE, false);
  chk_gone("gone: the early token goes with it", W(0, Q, Q, NT, 1, 0) | LEASED,
           W(0, Q, I, NT, 1, 0), CACHE_ACT_GONE, false);
  chk_gone("gone: at an owner its readers are holders, none parked",
           W(1, G, Q, NT, 0, 2), W(1, G, I, NT, 0, 2), CACHE_ACT_GONE, false);
  chk_gone("gone: owed: closes and owes the answer",
           W(0, I, Q, NT, 0, 0) | OWED, W(0, I, I, NT, 0, 0), CACHE_ACT_RETIRED,
           false);
  chk_gone("gone: owed at an owner", W(1, I, Q, NT, 0, 0) | OWED | LEASED,
           W(1, I, I, NT, 0, 0), CACHE_ACT_RETIRED, false);
  chk_gone("gone: readers parked end the run", W(0, I, Q, NT, 0, 2),
           W(0, I, I, NT, 0, 2), CACHE_ACT_GONE, true);
  chk_gone("gone: readers parked end the run, owed or not",
           W(0, I, Q, NT, 0, 1) | OWED, W(0, I, I, NT, 0, 1), CACHE_ACT_RETIRED,
           true);
  chk_owner("gone: no read request out is late", W(0, I, I, NT, 0, 0),
            CACHE_OP_GONE, W(0, I, I, NT, 0, 0), CACHE_ACT_LATE);
  chk_owner("gone: a read grant is late", W(0, I, G, NT, 0, 0) | LEASED,
            CACHE_OP_GONE, W(0, I, G, NT, 0, 0) | LEASED, CACHE_ACT_LATE);

  /* ===== owed rides every other transition unchanged ===== */
  chk_carries_owed("owed: a writer's local hit", W(1, G, Q, NT, 0, 0),
                   CACHE_OP_ACQ_RW);
  chk_carries_owed("owed: a reader's local hit", W(1, G, Q, NT, 0, 0),
                   CACHE_OP_ACQ_RO);
  chk_carries_owed("owed: a reader joins", W(0, I, Q, NT, 0, 0),
                   CACHE_OP_ACQ_RO);
  chk_carries_owed("owed: a writer requests", W(0, I, Q, NT, 0, 0),
                   CACHE_OP_ACQ_RW);
  chk_carries_owed("owed: a migration's DELIVER", W(0, Q, Q, NT, 1, 0),
                   CACHE_OP_GRANT_RW);
  chk_carries_owed("owed: a writer's release", W(1, G, Q, NT, 1, 0),
                   CACHE_OP_REL_RW);
  chk_carries_owed("owed: a release that ships", W(1, G, Q, D, 1, 0),
                   CACHE_OP_REL_RW);
  chk_carries_owed("owed: a reader's release", W(1, G, Q, NT, 0, 1),
                   CACHE_OP_REL_RO);

  /* ===== sequences, as retain.c's commit sites drive the word ===== */
  {
    /* A request held through the rank's own migration.  The two
     * readers parked on it run at the DELIVER as holders under the owner
     * bit, a third reader is a local hit, the writer's release keeps the
     * sticky grant, and the home forwards the request to this rank, the
     * owner it names: the answer resumes nobody and touches no count. */
    uint64_t w = W(0, I, I, NT, 0, 0);
    step_owner("held: R1 opens the read request", &w, CACHE_OP_ACQ_RO,
               W(0, I, Q, NT, 0, 1), CACHE_ACT_SEND_RO);
    step_owner("held: W opens the write request", &w, CACHE_OP_ACQ_RW,
               W(0, Q, Q, NT, 1, 1), CACHE_ACT_SEND_RW);
    step_owner("held: R2 joins the read request", &w, CACHE_OP_ACQ_RO,
               W(0, Q, Q, NT, 1, 2), CACHE_ACT_PARK);
    w |= LEASED; /* a recall overtook the request's answer */
    chk_parked("held: the migration owes the writer and both readers", w, 1, 2);
    step_owner("held: the migration lands", &w, CACHE_OP_GRANT_RW,
               W(1, G, Q, NT, 1, 2) | LEASED, CACHE_ACT_DRAIN_RW);
    step_owner("held: R3 is a local hit", &w, CACHE_OP_ACQ_RO,
               W(1, G, Q, NT, 1, 3) | LEASED, CACHE_ACT_SELF_SERVE);
    step_owner("held: W releases, the grant sticks", &w, CACHE_OP_REL_RW,
               W(1, G, Q, NT, 0, 3) | LEASED, CACHE_ACT_NONE);
    step_owner("held: the owner answers its own request", &w, CACHE_OP_OWN_RO,
               W(1, G, I, NT, 0, 3), CACHE_ACT_NONE);
    step_owner("held: a reader after the answer is a local hit", &w,
               CACHE_OP_ACQ_RO, W(1, G, I, NT, 0, 4), CACHE_ACT_SELF_SERVE);
  }
  {
    /* The other side: a migration away waits for the covered readers as
     * for the writers; the bytes leave with the request still out; a reader
     * after that joins it, and the read DELIVER serves it. */
    uint64_t w = W(0, Q, Q, NT, 1, 2);
    step_owner("away: the migration lands", &w, CACHE_OP_GRANT_RW,
               W(1, G, Q, NT, 1, 2), CACHE_ACT_DRAIN_RW);
    w = W(1, G, Q, D, 1, 2); /* the next migration is forwarded in */
    step_owner("away: the writer releases, the readers hold the bytes", &w,
               CACHE_OP_REL_RW, W(1, G, Q, D, 0, 2), CACHE_ACT_NONE);
    step_owner("away: a covered reader releases", &w, CACHE_OP_REL_RO,
               W(1, G, Q, D, 0, 1), CACHE_ACT_NONE);
    step_owner("away: the last covered reader's zero edge", &w, CACHE_OP_REL_RO,
               W(1, G, Q, D, 0, 0), CACHE_ACT_REL_RO);
    w = W(0, I, Q, NT, 0, 0); /* owner_try_execute ships */
    step_owner("away: a reader joins the covered request, opening none", &w,
               CACHE_OP_ACQ_RO, W(0, I, Q, NT, 0, 1), CACHE_ACT_PARK);
    chk_answer("away: the read DELIVER serves it", w, CACHE_OP_GRANT_RO,
               W(0, I, G, NT, 0, 1) | LEASED, CACHE_ACT_DRAIN_RO, 1u);
  }
  {
    /* The covered request's notice, then each closer. */
    uint64_t base[3] = {W(0, I, Q, NT, 0, 0), W(1, G, Q, NT, 0, 0),
                        W(0, I, Q, NT, 0, 0) | LEASED};
    uint64_t w = base[0];
    step_owner("closers: the notice records owed", &w, CACHE_OP_NOTICE,
               W(0, I, Q, NT, 0, 0) | OWED, CACHE_ACT_DEFER);
    step_owner("closers: GONE sends the answer", &w, CACHE_OP_GONE,
               W(0, I, I, NT, 0, 0), CACHE_ACT_RETIRED);
    w = base[0];
    step_owner("closers: the notice records owed (2)", &w, CACHE_OP_NOTICE,
               W(0, I, Q, NT, 0, 0) | OWED, CACHE_ACT_DEFER);
    step_owner("closers: a read grant sends the answer, admits nothing", &w,
               CACHE_OP_GRANT_RO, W(0, I, I, NT, 0, 0), CACHE_ACT_RETIRED);
    w = base[1];
    step_owner("closers: the owner's notice records owed", &w, CACHE_OP_NOTICE,
               W(1, G, Q, NT, 0, 0) | OWED, CACHE_ACT_DEFER);
    step_owner("closers: the own answer sends it", &w, CACHE_OP_OWN_RO,
               W(1, G, I, NT, 0, 0), CACHE_ACT_RETIRED);
    w = base[2];
    step_owner("closers: GONE first closes quietly", &w, CACHE_OP_GONE,
               W(0, I, I, NT, 0, 0), CACHE_ACT_GONE);
    step_owner("closers: the notice then answers at once", &w, CACHE_OP_NOTICE,
               W(0, I, I, NT, 0, 0), CACHE_ACT_NONE);
    w = base[0];
    step_owner("closers: a kept grant first", &w, CACHE_OP_GRANT_RO,
               W(0, I, G, NT, 0, 0) | LEASED, CACHE_ACT_NONE);
    step_owner("closers: the notice then cancels it", &w, CACHE_OP_NOTICE,
               W(0, I, I, NT, 0, 0), CACHE_ACT_CANCELLED);
  }

  cache_walk();

  /* ===== the home directory: requests, CONFIRMs and returns on a live word,
   * unchanged by the destroy's mark ===== */
  chk_lock("home: a writer at idle migrates", LOCK_MAKE(EXCL_PHASE_IDLE, 0, 0, 0),
           EXCL_OP_RW_ACQ, 0, LOCK_MAKE(EXCL_PHASE_RW, 0, 1, 0),
           EXCL_ACTION_FORWARD_MIGRATE);
  chk_lock("home: a writer in the write phase queues",
           LOCK_MAKE(EXCL_PHASE_RW, 2, 1, 0), EXCL_OP_RW_ACQ, 0,
           LOCK_MAKE(EXCL_PHASE_RW, 2, 2, 0), EXCL_ACTION_NONE);
  chk_lock("home: a writer in the read phase is held",
           LOCK_MAKE(EXCL_PHASE_RO, 2, 0, 1), EXCL_OP_RW_ACQ, 0,
           LOCK_MAKE(EXCL_PHASE_RO, 2, 1, 1), EXCL_ACTION_NONE);
  chk_lock("home: a reader at idle is served", LOCK_MAKE(EXCL_PHASE_IDLE, 0, 0, 0),
           EXCL_OP_RO_ACQ, 0, LOCK_MAKE(EXCL_PHASE_RO, 0, 0, 1),
           EXCL_ACTION_FORWARD_SERVE_ONE);
  chk_lock("home: a reader in the read phase is served, a writer waiting",
           LOCK_MAKE(EXCL_PHASE_RO, 0, 1, 1), EXCL_OP_RO_ACQ, 0,
           LOCK_MAKE(EXCL_PHASE_RO, 0, 1, 2), EXCL_ACTION_FORWARD_SERVE_ONE);
  chk_lock("home: a reader in the write phase is held",
           LOCK_MAKE(EXCL_PHASE_RW, 0, 1, 0), EXCL_OP_RO_ACQ, 0,
           LOCK_MAKE(EXCL_PHASE_RW, 0, 1, 1), EXCL_ACTION_NONE);
  chk_lock("home: the confirm flips to the read phase",
           LOCK_MAKE(EXCL_PHASE_RW, 0, 1, 1), EXCL_OP_CONFIRM, 3,
           LOCK_MAKE(EXCL_PHASE_RO, 3, 0, 1), EXCL_ACTION_FORWARD_SERVE_ALL);
  chk_lock("home: the confirm chains the next writer (D6)",
           LOCK_MAKE(EXCL_PHASE_RW, 0, 2, 0), EXCL_OP_CONFIRM, 3,
           LOCK_MAKE(EXCL_PHASE_RW, 3, 1, 0), EXCL_ACTION_FORWARD_MIGRATE);
  chk_lock("home: the confirm chains the next writer, reads held (D6)",
           LOCK_MAKE(EXCL_PHASE_RW, 0, 2, 2), EXCL_OP_CONFIRM, 3,
           LOCK_MAKE(EXCL_PHASE_RW, 3, 1, 2), EXCL_ACTION_FORWARD_MIGRATE);
  chk_lock("home: the last confirm idles", LOCK_MAKE(EXCL_PHASE_RW, 0, 1, 0),
           EXCL_OP_CONFIRM, 3, LOCK_MAKE(EXCL_PHASE_IDLE, 3, 0, 0),
           EXCL_ACTION_NONE);
  chk_lock("home: the last read return flips to the write phase",
           LOCK_MAKE(EXCL_PHASE_RO, 3, 1, 1), EXCL_OP_RO_RET, 0,
           LOCK_MAKE(EXCL_PHASE_RW, 3, 1, 0), EXCL_ACTION_FORWARD_MIGRATE);
  chk_lock("home: the last read return idles", LOCK_MAKE(EXCL_PHASE_RO, 3, 0, 1),
           EXCL_OP_RO_RET, 0, LOCK_MAKE(EXCL_PHASE_IDLE, 3, 0, 0),
           EXCL_ACTION_NONE);
  chk_lock("home: a read return keeps the read phase",
           LOCK_MAKE(EXCL_PHASE_RO, 3, 1, 2), EXCL_OP_RO_RET, 0,
           LOCK_MAKE(EXCL_PHASE_RO, 3, 1, 1), EXCL_ACTION_NONE);

  /* ===== the destroy's mark and the zero-count edge ===== */
  mark_rows();
  marked_rows();
  zero_table();
  lock_walk();

  if (g_rc != 0) {
    return 1;
  }
  printf("PASS excl_compute_next: %d transitions (RETAIN cache word: the "
         "acquire's count and decision in one transition, write permission "
         "keeping the readers parked on the read request as holders under "
         "the owner bit with the request out, the read grant and the owner's "
         "own answer each one transition deciding on owed, a grant that finds "
         "nobody kept or returned, the notice cancelling a grant or recording "
         "owed, GONE, owed carried by every other transition, the parked "
         "populations, every reachable word through a legal destroy; the "
         "home directory: its live rows, the mark, the marked word's counting "
         "steps and refusals, the zero-count edge, every reachable word) all "
         "correct\n",
         g_checks);
  return 0;
}
#endif /* ARTS_RETENTION_RETAIN */

#ifdef ARTS_UNIT_STANDALONE_SHIMS
void *arts_calloc(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void arts_free(void *ptr) { free(ptr); }
void *arts_malloc(size_t size) { return malloc(size); }

/* The standalone build links no runtime: every runtime symbol an included
 * coherence translation unit may reference must resolve here. */
#include "arts/coherence/buffer.h"
#include "arts/utils/shared.h"
unsigned int arts_global_rank_id = 0;
void arts_transport_send_async(int rank, char *message, unsigned int length) {
  (void)rank;
  (void)message;
  (void)length;
}
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  (void)cache;
  return NULL;
}
void arts_db_buf_release(arts_shared_ptr_t *h) { (void)h; }
struct arts_db_buffer_s *arts_db_buf_install(struct arts_db_cache_s *cache,
                                             uint64_t new_version,
                                             const void *data_payload,
                                             uint64_t db_size) {
  (void)cache;
  (void)new_version;
  (void)data_payload;
  (void)db_size;
  return NULL;
}
void arts_db_buf_write_inplace(struct arts_db_cache_s *cache, const void *data,
                               uint64_t db_size) {
  (void)cache;
  (void)data;
  (void)db_size;
}
void *arts_shared_get(arts_shared_ptr_t p) {
  (void)p;
  return NULL;
}
void arts_send_db_cache_destroy(unsigned int sharer_rank, arts_guid_t db_guid,
                                uint64_t home_token) {
  (void)sharer_rank;
  (void)db_guid;
  (void)home_token;
}
#endif

#include "core/coherence/excl/arbiters.c"
