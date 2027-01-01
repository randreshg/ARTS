/* SPDX-License-Identifier: Apache-2.0
 *
 * The arithmetic of EDT stealing (edt_steal_rules.h).
 */
#include "arts/edt_steal_rules.h"

#include <string.h>

#include "arts/defs.h"

/* Sums that hold this many bodies a worker are halved. */
#define STEAL_BODIES_KEPT 64u
/* The mean is known once this many bodies have ended, or one a worker. */
#define STEAL_MEAN_BODIES 8u
#define STEAL_LONG_FLOOR_NS 64000u
#define STEAL_LONG_COLD_NS 1000000u
/* A worker's busy time grows by a look's interval between two looks.  Past this
 * a look came late, and what it missed is no one body. */
#define STEAL_LATE_NS 256000u
/* A move's time is known once so many EDTs moved; before, it is taken for so
 * many of the shortest answers. */
#define STEAL_MOVES_KNOWN 4u
#define STEAL_MOVE_TRIPS 16u
/* An EDT goes as a probe once the asking rank was idle for so many times the
 * reading that refuses: of its idle time it loses at most one part in so many
 * to a probe that did not pay. */
#define STEAL_PROBE_IDLE 16u
/* A gift grows beyond what was asked for while its bodies are shorter than so
 * many times as its move. */
#define STEAL_GIFT_BODIES 4u
/* A kind is known once this many of its bodies were timed. */
#define STEAL_KIND_BODIES 8u
/* A worker times each of its first bodies of a kind, then one in so many while
 * their mean is shorter than this. */
#define STEAL_TIMED_FIRST 64u
#define STEAL_TIMED_PART 8u
#define STEAL_TIMED_SHORT_NS 4096u
/* The pool leaves after so many times its own time. */
#define STEAL_POOL_QUIET 4.0
#define STEAL_PAUSE_NS 20000u
#define STEAL_PAUSE_MOST_NS 10000000u
/* A HARM moves the level up to this and no further, and 0 is so many steps
 * below it. */
#define STEAL_LEVEL_MOST 8u
#define STEAL_LEVEL_STEPS 4u

static uint64_t steal_cut(arts_uint128_t v) {
  return v > UINT64_MAX ? UINT64_MAX : (uint64_t)v;
}

uint64_t arts_steal_sum(uint64_t a, uint64_t b) {
  return steal_cut((arts_uint128_t)a + b);
}

uint64_t arts_steal_times(uint64_t a, uint64_t b) {
  return steal_cut((arts_uint128_t)a * b);
}

void arts_steal_mean_look(struct arts_steal_mean_s *m, uint64_t busy_total,
                          uint64_t ended_total, unsigned int workers) {
  if (busy_total > m->busy_seen) {
    m->busy += busy_total - m->busy_seen;
    m->busy_seen = busy_total;
  }
  if (ended_total > m->ended_seen) {
    m->ended += ended_total - m->ended_seen;
    m->ended_seen = ended_total;
  }
  if (m->ended >= (uint64_t)STEAL_BODIES_KEPT * workers) {
    m->busy /= 2u;
    m->ended /= 2u;
  }
}

uint64_t arts_steal_mean_ns(const struct arts_steal_mean_s *m,
                            unsigned int running, unsigned int workers) {
  const uint64_t known =
      workers > STEAL_MEAN_BODIES ? workers : STEAL_MEAN_BODIES;
  if (m->ended_seen < known) {
    return 0u;
  }
  const uint64_t bodies = m->ended + running;
  return bodies != 0u ? m->busy / bodies : 0u;
}

bool arts_steal_long_look(struct arts_steal_long_s *l,
                          struct arts_steal_long_at_s *at, uint64_t bodies,
                          uint64_t busy, unsigned int workers) {
  if (busy < at->seen) {
    /* Read with too old a clock: as if this look had not been made. */
    return false;
  }
  bool halved = false;
  if (bodies != at->bodies) {
    const uint64_t grown = busy - at->busy;
    const uint64_t since = busy - at->seen;
    const uint64_t ended = bodies - at->bodies;
    l->s1 += (double)grown;
    if (since > STEAL_LATE_NS && ended > 1u) {
      /* The one body that was under way at the look before, and the others that
       * ended since, share what passed evenly. */
      const double each = (double)since / (double)ended;
      const double first = (double)(at->seen - at->busy) + each;
      l->s2 += (first * (first + (double)at->carry)) +
               ((double)(ended - 1u) * each * each);
      /* The body now under way began at any time since: as long ago as one of
       * those that share it. */
      at->carry = since / ended;
    } else {
      l->s2 += (double)grown * (double)(grown + at->carry);
      at->carry = since;
    }
    at->busy = busy;
    at->bodies = bodies;
    if (l->s1 * l->s1 > (double)STEAL_BODIES_KEPT * workers * l->s2) {
      l->s1 /= 2.0;
      l->s2 /= 2.0;
      halved = true;
    }
  }
  at->seen = busy;
  return halved;
}

uint64_t arts_steal_long_ns(const struct arts_steal_long_s *l,
                            bool mean_known) {
  const bool sampled = l->s1 > 0.0;
  const uint64_t read = sampled ? (uint64_t)(l->s2 / l->s1) : 0u;
  const uint64_t least =
      sampled && mean_known ? STEAL_LONG_FLOOR_NS : STEAL_LONG_COLD_NS;
  return read > least ? read : least;
}

void arts_steal_long_less(struct arts_steal_long_s *l, double time,
                          double squares) {
  l->s1 -= time;
  l->s2 -= squares;
  if (l->s1 <= 0.0 || l->s2 <= 0.0) {
    l->s1 = 0.0;
    l->s2 = 0.0;
  }
}

void arts_steal_long_more(struct arts_steal_long_s *l, double time,
                          double squares) {
  l->s1 += time;
  l->s2 += squares;
}

bool arts_steal_pool_departs(const struct arts_steal_long_s *l, double ever,
                             double time, double squares, double quiet_ns) {
  if (ever <= 0.0 || quiet_ns < STEAL_POOL_QUIET * ever || l->s1 <= time ||
      l->s2 <= squares) {
    return false;
  }
  const double with = l->s2 / l->s1;
  const double without = (l->s2 - squares) / (l->s1 - time);
  return with > (double)STEAL_LONG_FLOOR_NS && without <= with / 2.0;
}

void arts_steal_kind_look(struct arts_steal_kind_s *k, uint64_t timed,
                          uint64_t time, double squares) {
  if (timed <= k->timed_seen || time <= k->time_seen) {
    return;
  }
  k->timed_seen = timed;
  k->time_seen = time;
  if (squares > k->squares_seen) {
    k->squares_seen = squares;
  }
}

bool arts_steal_kind_few(const struct arts_steal_kind_s *k) {
  return k->timed_seen < STEAL_KIND_BODIES;
}

bool arts_steal_kind_times(uint32_t begun, uint64_t timed, uint64_t time) {
  return begun < STEAL_TIMED_FIRST || begun % STEAL_TIMED_PART == 0u ||
         time >= STEAL_TIMED_SHORT_NS * timed;
}

unsigned int arts_steal_most(uint64_t queued, unsigned int cap) {
  const uint64_t half = queued / 2u;
  return half < 1u ? 1u : half < cap ? (unsigned int)half : cap;
}

uint64_t arts_steal_median(uint64_t *v, unsigned int n) {
  for (unsigned int i = 1; i < n; i++) {
    const uint64_t x = v[i];
    unsigned int at = i;
    while (at > 0u && v[at - 1u] > x) {
      v[at] = v[at - 1u];
      at--;
    }
    v[at] = x;
  }
  return n != 0u ? v[n / 2u] : 0u;
}

void arts_steal_last_add(struct arts_steal_last_s *l, uint64_t ns) {
  l->ns[l->seen++ % ARTS_STEAL_LAST] = ns;
}

uint64_t arts_steal_last_ns(const struct arts_steal_last_s *l) {
  uint64_t v[ARTS_STEAL_LAST];
  memcpy(v, l->ns, sizeof(v));
  return arts_steal_median(v, l->seen < ARTS_STEAL_LAST ? (unsigned int)l->seen
                                                        : ARTS_STEAL_LAST);
}

void arts_steal_end_look(struct arts_steal_end_s *end,
                         struct arts_steal_last_s *last, uint64_t left,
                         bool empty, uint64_t now) {
  if (end->open && left != end->left) {
    end->open = false;
    arts_steal_last_add(last, now > end->since_ns
                                  ? (now - end->since_ns) / (left - end->left)
                                  : 0u);
  }
  if (empty) {
    end->open = false;
  } else if (!end->open) {
    *end =
        (struct arts_steal_end_s){.open = true, .left = left, .since_ns = now};
  }
}

void arts_steal_end_given(struct arts_steal_end_s *end) { end->left++; }

uint64_t arts_steal_end_stay_ns(const struct arts_steal_end_s *end,
                                const struct arts_steal_last_s *last,
                                uint64_t at, uint64_t now) {
  const bool same = end->open && at == end->left;
  const uint64_t half =
      same && now > end->since_ns ? (now - end->since_ns) / 2u : 0u;
  const uint64_t seen = arts_steal_last_ns(last);
  return half > seen ? half : seen;
}

/* The start's estimate of a move. */
static uint64_t steal_guess_ns(uint64_t trip_ns) {
  return arts_steal_times(STEAL_MOVE_TRIPS, trip_ns);
}

/* A time from the ask on, less what the ask took to be served. */
static uint64_t steal_moved_ns(uint64_t ready_ns, uint64_t answer_ns,
                               uint64_t trip_ns) {
  const uint64_t back = (trip_ns / 2u) + 1u;
  /* The ask's way, and its wait for the thread that serves it. */
  const uint64_t ask = answer_ns > back ? answer_ns - back : 0u;
  return ready_ns > ask && ready_ns - ask > back ? ready_ns - ask : back;
}

uint64_t arts_steal_move_ns(uint64_t ready_ns, unsigned int ready, bool probed,
                            uint64_t answer_ns, uint64_t trip_ns) {
  const unsigned int known = probed ? 1u : STEAL_MOVES_KNOWN;
  return trip_ns == 0u || ready < known
             ? steal_guess_ns(trip_ns)
             : steal_moved_ns(ready_ns, answer_ns, trip_ns);
}

uint64_t arts_steal_probe_ns(uint64_t move_ns, uint64_t trip_ns,
                             uint64_t idle_ns) {
  const uint64_t guess = steal_guess_ns(trip_ns);
  return move_ns > guess && idle_ns / STEAL_PROBE_IDLE >= move_ns ? guess : 0u;
}

bool arts_steal_probe_clears(uint64_t ready_ns, uint64_t answer_ns,
                             uint64_t trip_ns, uint64_t refused_ns) {
  return steal_moved_ns(ready_ns, answer_ns, trip_ns) < refused_ns;
}

uint64_t arts_steal_idle_ns(const struct arts_steal_seen_s *w,
                            unsigned int workers, uint64_t now,
                            uint64_t gift_ns) {
  uint64_t since = now;
  for (unsigned int i = 0; i < workers; i++) {
    const uint64_t idle = w[i].idle_since;
    since = idle != 0u && idle < since ? idle : since;
  }
  since = gift_ns > since ? gift_ns : since;
  return now > since ? now - since : 0u;
}

bool arts_steal_gift_open(const struct arts_steal_gift_s *g,
                          const struct arts_steal_terms_s *t) {
  if (g->edts < t->want) {
    return true;
  }
  return g->edts != 0u && !g->blocks &&
         g->bodies_ns < arts_steal_times(STEAL_GIFT_BODIES, t->move_ns[0]);
}

bool arts_steal_gift_takes(const struct arts_steal_gift_s *g, bool blocks,
                           const struct arts_steal_terms_s *t,
                           uint64_t stay_ns) {
  const arts_uint128_t move = t->move_ns[blocks ? 1 : 0];
  if (g->edts < t->want) {
    return stay_ns >= t->factor * move;
  }
  if (t->want == 0u || blocks || !arts_steal_gift_open(g, t)) {
    return false;
  }
  const arts_uint128_t before = g->edts / t->want;
  return stay_ns >= move + (before * t->body_ns);
}

void arts_steal_gift_add(struct arts_steal_gift_s *g, bool blocks,
                         const struct arts_steal_terms_s *t) {
  g->edts++;
  g->bodies_ns = arts_steal_sum(g->bodies_ns, t->body_ns);
  g->blocks = g->blocks || blocks;
}

unsigned int arts_steal_want(const struct arts_steal_seen_s *w,
                             unsigned int workers, uint64_t now,
                             uint64_t patience_ns, uint64_t gifts_waiting) {
  unsigned int waited = 0;
  for (unsigned int i = 0; i < workers; i++) {
    const uint64_t since = w[i].idle_since;
    if (since != 0u && since <= now &&
        (w[i].last_gift != 0u || now - since >= patience_ns)) {
      waited++;
    }
  }
  return gifts_waiting < waited ? waited - (unsigned int)gifts_waiting : 0u;
}

void arts_steal_turn_start(struct arts_steal_turn_s *t, unsigned int me,
                           unsigned int ranks, uint64_t first) {
  t->peer = (unsigned int)((me + 1u + (first % (ranks - 1u))) % ranks);
  t->nones = 0u;
  t->pause_ns = STEAL_PAUSE_NS;
  t->until = 0u;
}

void arts_steal_turn_none(struct arts_steal_turn_s *t, unsigned int me,
                          unsigned int ranks, bool counted, uint64_t now) {
  t->peer = (t->peer + 1u) % ranks;
  if (t->peer == me) {
    t->peer = (t->peer + 1u) % ranks;
  }
  if (!counted) {
    return;
  }
  if (++t->nones < ranks - 1u) {
    return;
  }
  t->nones = 0u;
  t->until = now + t->pause_ns;
  t->pause_ns = 2u * t->pause_ns < STEAL_PAUSE_MOST_NS ? 2u * t->pause_ns
                                                       : STEAL_PAUSE_MOST_NS;
}

void arts_steal_turn_gift(struct arts_steal_turn_s *t, unsigned int giver) {
  t->peer = giver;
  t->nones = 0u;
  t->pause_ns = STEAL_PAUSE_NS;
}

static unsigned int steal_level_up(unsigned int level) {
  if (level >= STEAL_LEVEL_MOST) {
    return level;
  }
  const unsigned int up = level == 0u ? 1u : 2u * level;
  return up < STEAL_LEVEL_MOST ? up : STEAL_LEVEL_MOST;
}

/* The number of the last gift that a HARM can be of: one that is just beginning
 * is numbered before it is counted, and a HARM it met may be here between. */
static uint64_t steal_last_gift(const struct arts_steal_again_s *a) {
  return a->number > a->begun ? a->number : a->begun;
}

static uint64_t steal_unjudged(const struct arts_steal_judged_s *j,
                               const struct arts_steal_again_s *a) {
  const uint64_t last = steal_last_gift(a);
  return last > j->judged ? last - j->judged : 0u;
}

/* The sum of the HARMs grew.  Every gift begun, or beginning, and not judged is
 * flagged, and the level rises for each, but for no more than there are HARMs.
 * With none to flag they are the last judged gift's: if that was clean, its
 * lowering of the level is taken back first.  They may be of a flagged gift
 * that runs on, which nothing here tells apart: the level is then too high by
 * those two steps, and the rank asks later.  A gift that is here and that no
 * worker has begun can have met none, however long its blocks take. */
static unsigned int steal_look_harm(struct arts_steal_patience_s *p,
                                    struct arts_steal_judged_s *judged,
                                    const struct arts_steal_again_s *again,
                                    uint64_t harms, unsigned int workers,
                                    unsigned int *charged) {
  uint64_t open = 0;
  for (unsigned int i = 0; i < workers; i++) {
    open += steal_unjudged(&judged[i], &again[i]);
  }
  const uint64_t grown = harms - p->harms_seen;
  p->harms_seen = harms;
  if (open == 0u && !p->last_clean) {
    return 0u; /* its gift is flagged */
  }
  const uint64_t n = open == 0u ? 1u : grown < open ? grown : open;
  *charged = n < UINT32_MAX ? (unsigned int)n : UINT32_MAX;
  for (unsigned int i = 0; i < workers; i++) {
    if (steal_unjudged(&judged[i], &again[i]) != 0u) {
      judged[i].judged = steal_last_gift(&again[i]);
    }
  }
  if (p->adapts) {
    unsigned int level = open == 0u ? p->last_level : p->level;
    /* From any level this many steps reach the highest. */
    for (unsigned int k = 0; k < *charged && k < STEAL_LEVEL_STEPS; k++) {
      level = steal_level_up(level);
    }
    p->level = level;
  }
  p->last_clean = false;
  return ARTS_STEAL_LOOK_HARM;
}

unsigned int arts_steal_patience_look(struct arts_steal_patience_s *p,
                                      struct arts_steal_judged_s *judged,
                                      const struct arts_steal_seen_s *w,
                                      const struct arts_steal_again_s *again,
                                      uint64_t harms, unsigned int workers,
                                      bool walking, unsigned int *charged) {
  *charged = 0u;
  if (harms > p->harms_seen) {
    return steal_look_harm(p, judged, again, harms, workers, charged);
  }
  if (walking) {
    return 0u;
  }
  unsigned int did = 0u;
  for (unsigned int i = 0; i < workers; i++) {
    const uint64_t ended =
        arts_steal_gift_runs(&w[i]) ? w[i].begun - 1u : w[i].begun;
    if (w[i].begun == 0u || ended <= judged[i].judged) {
      continue;
    }
    judged[i].judged = ended;
    p->last_clean = true;
    p->last_level = p->level;
    /* Another number: a later gift has marked the worker, which may have had
     * work of its own between. */
    const bool dry =
        w[i].idle_since != 0u && w[i].last_gift != 0u && w[i].number == ended;
    if (p->adapts && p->level != 0u && dry) {
      p->level /= 2u;
      did = ARTS_STEAL_LOOK_HALVED;
    }
  }
  return did;
}
