/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_rules — the arithmetic by which a rank turns what its workers
 * write and its looks read into a mean body, a long body, how long an EDT
 * stays and what its move takes (edt_steal_rules.c), judges which EDTs go in
 * one gift, and decides whom to ask and when, with no runtime.  Times in ns.
 *
 * The long body is checked on streams of bodies played against a schedule of
 * looks: a body that ends at a look belongs to it.  The expected readings are
 * exact values of the rule for these streams, worked out apart from the code.
 */

#include "arts/edt_steal_rules.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define US 1000ull
#define MS 1000000ull

static unsigned int g_failures;

static void expect(const char *what, uint64_t has, uint64_t want,
                   uint64_t within) {
  const uint64_t off = has > want ? has - want : want - has;
  if (off > within) {
    (void)fprintf(stderr,
                  "FAIL edt_steal_rules: %s: %" PRIu64 ", want %" PRIu64 "\n",
                  what, has, want);
    g_failures++;
  }
}

/* ---- the busy word ---- */

static void busy_word(void) {
  uint64_t w = arts_steal_busy_begin(0u, 100u);
  expect("a begun word is marked", arts_steal_busy_marked(w), 1u, 0u);
  expect("begun at 100, read at 150", arts_steal_busy_at(w, 150u), 50u, 0u);
  w = arts_steal_busy_end(w, 160u);
  expect("an ended word is unmarked", arts_steal_busy_marked(w), 0u, 0u);
  expect("ended at 160", arts_steal_busy_at(w, 1000u), 60u, 0u);
  w = arts_steal_busy_begin(w, 200u);
  expect("begun again at 200, read at 230", arts_steal_busy_at(w, 230u), 90u,
         0u);
  /* A clock older than the mark lowers the reading by what it is older. */
  expect("begun at 200, read at 190", arts_steal_busy_at(w, 190u), 50u, 0u);
  expect("nothing before, begun at 200, read at 190",
         arts_steal_busy_at(arts_steal_busy_begin(0u, 200u), 190u), 0u, 0u);
  w = arts_steal_busy_begin(0u, 5u * MS);
  expect("never ended, read 10 s on",
         arts_steal_busy_at(w, (5u * MS) + (10000u * MS)), 10000u * MS, 0u);
}

/* ---- the mean body ---- */

static void mean_body(void) {
  struct arts_steal_mean_s m;
  memset(&m, 0, sizeof(m));
  arts_steal_mean_look(&m, 700u * US, 7u, 3u);
  expect("mean of 7 bodies", arts_steal_mean_ns(&m, 0u, 3u), 0u, 0u);
  arts_steal_mean_look(&m, 800u * US, 8u, 3u);
  expect("mean of 8 bodies", arts_steal_mean_ns(&m, 0u, 3u), 100u * US, 0u);

  /* A total below the last one seen teaches nothing. */
  arts_steal_mean_look(&m, 650u * US, 8u, 3u);
  expect("busy after a smaller total", m.busy, 800u * US, 0u);
  expect("ended after a smaller total", m.ended, 8u, 0u);
  expect("busy_seen after a smaller total", m.busy_seen, 800u * US, 0u);
  arts_steal_mean_look(&m, 900u * US, 9u, 3u);
  expect("busy counted from the larger total", m.busy, 900u * US, 0u);
  expect("ended counted on", m.ended, 9u, 0u);

  memset(&m, 0, sizeof(m));
  arts_steal_mean_look(&m, 800u * US, 8u, 8u);
  expect("mean with as many bodies begun as ended",
         arts_steal_mean_ns(&m, 8u, 8u), 50u * US, 0u);
  expect("mean of fewer bodies than workers", arts_steal_mean_ns(&m, 0u, 9u),
         0u, 0u);

  memset(&m, 0, sizeof(m));
  arts_steal_mean_look(&m, 192u * 100u * US, 192u, 3u);
  arts_steal_mean_look(&m, (192u * 100u * US) + (192u * 300u * US), 384u, 3u);
  expect("mean over a halving", arts_steal_mean_ns(&m, 0u, 3u), 233333u, 0u);
}

/* ---- the long body ---- */

struct body {
  uint64_t runs;
  uint64_t idle; /* after it */
};

/* A stream: `kinds` bodies over and over, played up to a look. */
struct stream {
  const struct body *kinds;
  unsigned int kind_count;
  unsigned int next;
  uint64_t begins; /* of the body `next` */
  uint64_t ended;
  uint64_t busy; /* of the bodies ended */
};

static void stream_to(struct stream *s, uint64_t t, uint64_t *bodies,
                      uint64_t *busy) {
  while (s->begins + s->kinds[s->next].runs <= t) {
    s->busy += s->kinds[s->next].runs;
    s->begins += s->kinds[s->next].runs + s->kinds[s->next].idle;
    s->ended++;
    s->next = (s->next + 1u) % s->kind_count;
  }
  *bodies = s->ended;
  *busy = s->busy + (t > s->begins ? t - s->begins : 0u);
}

enum looks { EVEN, ONE_LATE, STALLED, SOME_TWICE };

/* Plays a stream against looks every 32 us; beside it, where `still` is given,
 * a worker whose row never moves. */
static void play(struct arts_steal_long_s *l, struct arts_steal_long_at_s *at,
                 struct arts_steal_long_at_s *still, const struct body *kinds,
                 unsigned int kind_count, uint64_t until, enum looks looks,
                 unsigned int workers) {
  struct stream s = {kinds, kind_count, 0u, 0u, 0u, 0u};
  uint64_t n = 0;
  uint64_t bodies;
  uint64_t busy;
  for (uint64_t t = 32u * US; t <= until; t += 32u * US, n++) {
    uint64_t when = t;
    if (looks == ONE_LATE && t >= 3200u * US && t < 3400u * US) {
      if (t != 3200u * US) {
        continue;
      }
      when = 3400u * US;
    }
    if (looks == STALLED && t >= 3200u * US && t < 23200u * US) {
      continue;
    }
    stream_to(&s, when, &bodies, &busy);
    const double before =
        l->s1 + (bodies != at->bodies ? (double)(busy - at->busy) : 0.0);
    const bool halved = arts_steal_long_look(l, at, bodies, busy, workers);
    expect("a look says that it halved the sums", halved, l->s1 < before, 0u);
    if (still != NULL) {
      (void)arts_steal_long_look(l, still, 0u, 0u, workers);
    }
    if (looks == SOME_TWICE && n % 7u == 0u) {
      stream_to(&s, when + 1u, &bodies, &busy);
      (void)arts_steal_long_look(l, at, bodies, busy, workers);
    }
  }
}

static uint64_t reading(const struct arts_steal_long_s *l) {
  return l->s1 > 0.0 ? (uint64_t)(l->s2 / l->s1) : 0u;
}

#define COUNT(a) ((unsigned int)(sizeof(a) / sizeof((a)[0])))

static void long_body(void) {
  static const struct body b100[] = {{100u * US, 0u}};
  static const struct body b10000[] = {{10u * MS, 0u}};
  static const struct body b5000[] = {{5u * MS, 0u}};
  static const struct body b20[] = {{20u * US, 0u}};
  static const struct body b1_127[] = {{1u * US, 0u}, {127u * US, 0u}};
  static const struct body b1_1000[] = {{1u * US, 0u}, {1000u * US, 0u}};
  static const struct body b300_1x7[] = {
      {300u * US, 0u}, {1u * US, 0u}, {1u * US, 0u}, {1u * US, 0u},
      {1u * US, 0u},   {1u * US, 0u}, {1u * US, 0u}, {1u * US, 0u}};
  static const struct body b1_127_idle[] = {{1u * US, 0u},
                                            {127u * US, 128u * US}};
  static const struct {
    const char *name;
    const struct body *kinds;
    unsigned int kind_count;
    uint64_t until;
    enum looks looks;
    uint64_t reads;
  } rows[] = {
      {"100 us", b100, COUNT(b100), 1600u * US, EVEN, 130560u},
      {"10 ms", b10000, COUNT(b10000), 40u * MS, EVEN, 10024013u},
      {"20 us", b20, COUNT(b20), 320u * US, EVEN, 60800u},
      {"1 and 127 us", b1_127, COUNT(b1_127), 12800u * US, EVEN, 111955u},
      {"1 and 1,000 us", b1_1000, COUNT(b1_1000), 32032u * US, EVEN, 1031193u},
      {"300 and 7 of 1 us", b300_1x7, COUNT(b300_1x7), 19648u * US, EVEN,
       326150u},
      {"300 and 7 of 1 us, one look late", b300_1x7, COUNT(b300_1x7),
       19648u * US, ONE_LATE, 329033u},
      {"100 us, no look for 20 ms", b100, COUNT(b100), 40u * MS, STALLED,
       131421u},
      {"300 and 7 of 1 us, no look for 20 ms", b300_1x7, COUNT(b300_1x7),
       40u * MS, STALLED, 290432u},
      {"5 ms, no look for 20 ms", b5000, COUNT(b5000), 40u * MS, STALLED,
       5744704u},
      {"300 and 7 of 1 us, looks in pairs", b300_1x7, COUNT(b300_1x7),
       19648u * US, SOME_TWICE, 326150u},
      {"1 and 127 us, then idle", b1_127_idle, COUNT(b1_127_idle), 12800u * US,
       EVEN, 111840u},
  };
  for (unsigned int i = 0; i < COUNT(rows); i++) {
    struct arts_steal_long_s l = {0.0, 0.0};
    struct arts_steal_long_at_s at = {0u, 0u, 0u, 0u};
    play(&l, &at, NULL, rows[i].kinds, rows[i].kind_count, rows[i].until,
         rows[i].looks, 1u);
    expect(rows[i].name, reading(&l), rows[i].reads, 10u);
    if (rows[i].kinds == b20) {
      expect("20 us, floored", arts_steal_long_ns(&l, true), 64u * US, 0u);
    }
  }

  /* A worker that ends no body and is never busy adds nothing. */
  static const struct body b1000[] = {{1000u * US, 0u}};
  struct arts_steal_long_s one = {0.0, 0.0};
  struct arts_steal_long_s two = {0.0, 0.0};
  struct arts_steal_long_at_s at1 = {0u, 0u, 0u, 0u};
  struct arts_steal_long_at_s at2 = {0u, 0u, 0u, 0u};
  struct arts_steal_long_at_s still = {0u, 0u, 0u, 0u};
  play(&one, &at1, NULL, b1000, 1u, 200u * MS, EVEN, 2u);
  play(&two, &at2, &still, b1000, 1u, 200u * MS, EVEN, 2u);
  expect("beside a worker that never moves", reading(&two), reading(&one), 0u);
  expect("bodies of 1,000 us", reading(&one), 1000u * US, 40u * US);

  /* Looks that find no ended body, and a sum below the last one seen. */
  struct arts_steal_long_s l = {0.0, 0.0};
  struct arts_steal_long_at_s at = {0u, 0u, 0u, 0u};
  (void)arts_steal_long_look(&l, &at, 0u, 10u * US, 1u);
  expect("s1 before a body ended", (uint64_t)l.s1, 0u, 0u);
  expect("seen before a body ended", at.seen, 10u * US, 0u);
  (void)arts_steal_long_look(&l, &at, 1u, 40u * US, 1u);
  expect("s1 at the first ended body", (uint64_t)l.s1, 40u * US, 0u);
  expect("carry at the first ended body", at.carry, 30u * US, 0u);
  const double s1 = l.s1;
  const double s2 = l.s2;
  (void)arts_steal_long_look(&l, &at, 1u, 70u * US, 1u);
  expect("an unmoved look leaves both sums", l.s1 == s1 && l.s2 == s2, 1u, 0u);
  expect("an unmoved look leaves bodies", at.bodies, 1u, 0u);
  expect("an unmoved look leaves busy", at.busy, 40u * US, 0u);
  expect("an unmoved look leaves carry", at.carry, 30u * US, 0u);
  expect("an unmoved look moves seen", at.seen, 70u * US, 0u);
  (void)arts_steal_long_look(&l, &at, 2u, 60u * US, 1u);
  expect("a smaller sum leaves both sums", l.s1 == s1 && l.s2 == s2, 1u, 0u);
  expect("a smaller sum leaves at",
         at.bodies == 1u && at.busy == 40u * US && at.carry == 30u * US &&
             at.seen == 70u * US,
         1u, 0u);
  (void)arts_steal_long_look(&l, &at, 2u, 90u * US, 1u);
  expect("the next growth counts from the larger reading", (uint64_t)l.s1,
         90u * US, 0u);
  expect("the carry counts from the larger reading", at.carry, 20u * US, 0u);

  /* Cold: no sample, or the mean unknown. */
  const struct arts_steal_long_s none = {0.0, 0.0};
  const struct arts_steal_long_s short_one = {130000.0, 130000.0 * 130000.0};
  const struct arts_steal_long_s long_one = {1e7, 1e14};
  expect("no sample, mean unknown", arts_steal_long_ns(&none, false), 1u * MS,
         0u);
  expect("no sample, mean known", arts_steal_long_ns(&none, true), 1u * MS, 0u);
  expect("130 us, mean unknown", arts_steal_long_ns(&short_one, false), 1u * MS,
         0u);
  expect("130 us, mean known", arts_steal_long_ns(&short_one, true), 130u * US,
         0u);
  expect("10 ms, mean unknown", arts_steal_long_ns(&long_one, false), 10u * MS,
         0u);
}

/* ---- the stay and the move ---- */

static void last_of(struct arts_steal_last_s *l, unsigned int n, uint64_t ns) {
  for (unsigned int i = 0; i < n; i++) {
    arts_steal_last_add(l, ns);
  }
}

static void medians(void) {
  struct arts_steal_last_s l;
  memset(&l, 0, sizeof(l));
  expect("the median of none", arts_steal_last_ns(&l), 0u, 0u);
  arts_steal_last_add(&l, 7u);
  expect("the median of one", arts_steal_last_ns(&l), 7u, 0u);
  arts_steal_last_add(&l, 1u);
  arts_steal_last_add(&l, 9u);
  expect("the median of 7, 1, 9", arts_steal_last_ns(&l), 7u, 0u);
  arts_steal_last_add(&l, 8u);
  expect("the median of 7, 1, 9, 8", arts_steal_last_ns(&l), 8u, 0u);
  last_of(&l, 9u, 10u);
  last_of(&l, 7u, 500u);
  expect("nine of 10 and seven of 500, older ones gone", arts_steal_last_ns(&l),
         10u, 0u);
  arts_steal_last_add(&l, 500u);
  expect("eight of each", arts_steal_last_ns(&l), 500u, 0u);
}

/* Of the EDT that is watched. */
static uint64_t stay_at(const struct arts_steal_end_s *e,
                        const struct arts_steal_last_s *l, uint64_t now) {
  return arts_steal_end_stay_ns(e, l, e->left, now);
}

static void stays(void) {
  struct arts_steal_last_s l;
  struct arts_steal_end_s e;
  memset(&l, 0, sizeof(l));
  memset(&e, 0, sizeof(e));
  expect("the stay at an end never seen", stay_at(&e, &l, 9000u), 0u, 0u);
  arts_steal_end_look(&e, &l, 5u, false, 100u);
  expect("half of the time no one took there", stay_at(&e, &l, 300u), 100u, 0u);
  expect("a clock before the first look", stay_at(&e, &l, 50u), 0u, 0u);
  arts_steal_end_look(&e, &l, 6u, false, 400u);
  expect("a worker took one after 300", arts_steal_last_ns(&l), 300u, 0u);
  /* One that this thread takes ends no stay. */
  arts_steal_end_given(&e);
  arts_steal_end_look(&e, &l, 7u, false, 500u);
  expect("stays seen after a gift", l.seen, 1u, 0u);
  expect("the last stay while it is the longer", stay_at(&e, &l, 1000u), 300u,
         0u);
  expect("the time since a worker took there, a gift or not",
         stay_at(&e, &l, 1200u), 400u, 0u);
  arts_steal_end_look(&e, &l, 8u, true, 1300u);
  expect("the one behind the gift left after 900", arts_steal_last_ns(&l), 900u,
         0u);
  arts_steal_end_look(&e, &l, 8u, true, 1400u);
  expect("an empty deque has no stay but the last ones'",
         stay_at(&e, &l, 9000u), 900u, 0u);
  /* What came and went between two looks was never seen. */
  arts_steal_end_look(&e, &l, 12u, false, 2000u);
  expect("stays seen", l.seen, 2u, 0u);
  arts_steal_end_look(&e, &l, 13u, false, 1900u);
  expect("a stay by a clock that is behind", l.ns[2], 0u, 0u);
  /* It emptied with no take seen: a gift was its last. */
  arts_steal_end_given(&e);
  arts_steal_end_look(&e, &l, 14u, true, 5000u);
  expect("stays seen at the end", l.seen, 3u, 0u);
  arts_steal_end_look(&e, &l, 14u, false, 6000u);
  expect("the next one's stay begins anew", stay_at(&e, &l, 6400u), 300u, 0u);

  /* More than one left between two looks: each stayed for its share. */
  memset(&l, 0, sizeof(l));
  memset(&e, 0, sizeof(e));
  arts_steal_end_look(&e, &l, 10u, false, 1000u);
  arts_steal_end_look(&e, &l, 14u, false, 1400u);
  expect("four left in 400", arts_steal_last_ns(&l), 100u, 0u);
  expect("stays seen for the four", l.seen, 1u, 0u);
  arts_steal_end_given(&e);
  arts_steal_end_look(&e, &l, 17u, false, 1800u);
  expect("two left in 400, and one that was given", l.ns[1], 200u, 0u);
  /* Another EDT than the watched one lies at the end: its age is not known. */
  expect("the age of the watched one",
         arts_steal_end_stay_ns(&e, &l, 17u, 3000u), 600u, 0u);
  expect("not that of the one behind it",
         arts_steal_end_stay_ns(&e, &l, 18u, 3000u), 200u, 0u);
}

static void moves(void) {
  expect("the move before any answer",
         arts_steal_move_ns(40u * US, 9u, false, 0u, 0u), 0u, 0u);
  expect("the move with three seen",
         arts_steal_move_ns(40u * US, 3u, false, 25u * US, 20u * US), 320u * US,
         0u);
  expect("the move with four seen",
         arts_steal_move_ns(40u * US, 4u, false, 25u * US, 20u * US), 25001u,
         0u);
  expect("a move shorter than the way back",
         arts_steal_move_ns(15u * US, 4u, false, 25u * US, 20u * US), 10001u,
         0u);
  expect("an answer shorter than the way back",
         arts_steal_move_ns(40u * US, 4u, false, 5u * US, 20u * US), 40u * US,
         0u);

  expect("the move by one that was probed",
         arts_steal_move_ns(40u * US, 1u, true, 25u * US, 20u * US), 25001u,
         0u);
  expect("the move once that one is not ready",
         arts_steal_move_ns(0u, 0u, true, 25u * US, 20u * US), 320u * US, 0u);

  /* What does not fit 64 bits is the largest value. */
  const uint64_t largest = UINT64_MAX;
  expect("a trip that is too long",
         arts_steal_move_ns(0u, 0u, false, 0u, 1ull << 61), largest, 0u);
  expect("a sum that is too large", arts_steal_sum(largest - 1u, 2u), largest,
         0u);
  expect("a product that is too large",
         arts_steal_times(1ull << 33, 1ull << 31), largest, 0u);
}

/* An answer takes 20 us, so a move is guessed at 320 us. */
static void probes(void) {
  const uint64_t trip = 20u * US;
  const uint64_t guess = 320u * US;
  const uint64_t slow = 50u * MS;
  expect("a probe as soon as the rank was idle for 16 readings",
         arts_steal_probe_ns(slow, trip, 16u * slow), guess, 0u);
  expect("none before", arts_steal_probe_ns(slow, trip, (16u * slow) - 1u), 0u,
         0u);
  expect("none for a reading as long as the guess",
         arts_steal_probe_ns(guess, trip, UINT64_MAX), 0u, 0u);
  expect("one for a longer reading",
         arts_steal_probe_ns(guess + 1u, trip, UINT64_MAX), guess, 0u);
  expect("none before any answer", arts_steal_probe_ns(0u, 0u, UINT64_MAX), 0u,
         0u);

  /* Of each time 14,999 ns were the ask's. */
  const uint64_t read = 100u * MS;
  expect("a probe far below the reading clears, though above the guess",
         arts_steal_probe_clears(1300u * US, 25u * US, trip, read), 1u, 0u);
  expect("one just below it",
         arts_steal_probe_clears(read + 14998u, 25u * US, trip, read), 1u, 0u);
  expect("one as long as it does not",
         arts_steal_probe_clears(read + 14999u, 25u * US, trip, read), 0u, 0u);
  expect("nor a longer one",
         arts_steal_probe_clears(120u * MS, 25u * US, trip, read), 0u, 0u);

  const struct arts_steal_seen_s w[3] = {
      {.idle_since = 0u}, {.idle_since = 700u}, {.idle_since = 400u}};
  expect("idle since the first worker was",
         arts_steal_idle_ns(w, 3u, 1000u, 0u), 600u, 0u);
  expect("and since the last gift", arts_steal_idle_ns(w, 3u, 1000u, 900u),
         100u, 0u);
  expect("a worker idle by a later clock", arts_steal_idle_ns(w, 3u, 300u, 0u),
         0u, 0u);
  expect("no worker idle", arts_steal_idle_ns(w, 1u, 1000u, 0u), 0u, 0u);
}

/* ---- how many go ---- */

/* `queued` EDTs wait, each `stay_ns` if it is not taken; the move of one
 * without a block takes 10 us, of one with a block 20 us, and each has a block
 * from number `blocks_from` on. */
static unsigned int gift_of(unsigned int factor, uint64_t queued,
                            unsigned int want, uint64_t body_ns,
                            unsigned int blocks_from, uint64_t stay_ns) {
  const struct arts_steal_terms_s t = {.move_ns = {10u * US, 20u * US},
                                       .body_ns = body_ns,
                                       .want = want,
                                       .factor = factor};
  struct arts_steal_gift_s g;
  memset(&g, 0, sizeof(g));
  const unsigned int most = arts_steal_most(queued, 32u);
  while (g.edts < most && (want == 0u || arts_steal_gift_open(&g, &t))) {
    const bool blocks = g.edts >= blocks_from;
    if (!arts_steal_gift_takes(&g, blocks, &t, stay_ns)) {
      break;
    }
    arts_steal_gift_add(&g, blocks, &t);
  }
  return g.edts;
}
#define NO_BLOCKS UINT32_MAX

static void gifts(void) {
  expect("the most of 1 queued", arts_steal_most(1u, 32u), 1u, 0u);
  expect("the most of 11 queued", arts_steal_most(11u, 32u), 5u, 0u);
  expect("the most of 2^40 queued", arts_steal_most(1ull << 40, 32u), 32u, 0u);

  const unsigned int no = NO_BLOCKS;
  expect("400 of 1 us, 1 wanted", gift_of(1u, 400u, 1u, 1u * US, no, 100u * US),
         32u, 0u);
  expect("100 of 5 us, 1 wanted", gift_of(1u, 100u, 1u, 5u * US, no, 100u * US),
         8u, 0u);
  expect("the same where the fifth is the last that gains",
         gift_of(1u, 100u, 1u, 5u * US, no, 30u * US), 5u, 0u);
  expect("10 of 20 us, 8 wanted", gift_of(1u, 10u, 8u, 20u * US, no, 1u * MS),
         5u, 0u);
  expect("10 of 1 ms, 2 wanted", gift_of(1u, 10u, 2u, 1u * MS, no, 1u * MS), 2u,
         0u);
  expect("2 wanted, their bodies not known",
         gift_of(1u, 100u, 2u, UINT64_MAX, no, 1u * MS), 2u, 0u);
  expect("none wanted", gift_of(1u, 100u, 0u, 1u * US, no, 1u * MS), 0u, 0u);
  expect("a stay as long as the move",
         gift_of(1u, 100u, 1u, 1u * US, no, 10u * US), 1u, 0u);
  expect("a stay shorter than the move",
         gift_of(1u, 100u, 1u, 1u * US, no, (10u * US) - 1u), 0u, 0u);
  expect("the third with a block",
         gift_of(1u, 100u, 1u, 5u * US, 2u, 100u * US), 2u, 0u);
  expect("1 wanted, each with a block",
         gift_of(1u, 100u, 1u, 5u * US, 0u, 100u * US), 1u, 0u);
  expect("3 wanted, each with a block",
         gift_of(1u, 100u, 3u, 5u * US, 0u, 20u * US), 3u, 0u);
  expect("with a block, a stay shorter than its move",
         gift_of(1u, 100u, 3u, 5u * US, 0u, (20u * US) - 1u), 0u, 0u);
  /* The factor is of the move, not of the body. */
  expect("a stay of twice the move at a factor of 2",
         gift_of(2u, 3u, 1u, 5u * US, no, 20u * US), 1u, 0u);
  expect("a shorter one", gift_of(2u, 3u, 1u, 5u * US, no, (20u * US) - 1u), 0u,
         0u);
  expect("a factor of 64", gift_of(64u, 3u, 1u, 97u * US, no, 640u * US), 1u,
         0u);
  expect("a shorter stay at 64",
         gift_of(64u, 3u, 1u, 97u * US, no, (640u * US) - 1u), 0u, 0u);

  /* Both sides may be too long for 64 bits. */
  const struct arts_steal_gift_s none = {.edts = 0u};
  const struct arts_steal_terms_s t = {
      .move_ns = {10u * US, 20u * US}, .want = 3u, .factor = 1u};
  const struct arts_steal_terms_s far = {
      .move_ns = {UINT64_MAX, UINT64_MAX}, .want = 1u, .factor = 64u};
  expect("the longest stay against 64 of the longest moves",
         arts_steal_gift_takes(&none, false, &far, UINT64_MAX), 0u, 0u);

  /* It has what was asked for, and its bodies are short beside the move. */
  const struct arts_steal_terms_s one_wanted = {
      .move_ns = {10u * US, 20u * US}, .want = 1u, .factor = 1u};
  struct arts_steal_gift_s has = {.edts = 1u, .bodies_ns = (40u * US) - 1u};
  expect("a gift without a block is open past what was asked",
         arts_steal_gift_open(&has, &one_wanted), 1u, 0u);
  has.blocks = true;
  expect("a gift with a block is open past what was asked",
         arts_steal_gift_open(&has, &one_wanted), 0u, 0u);
  has.blocks = false;
  has.bodies_ns++;
  expect("a gift of four times the move is open past what was asked",
         arts_steal_gift_open(&has, &one_wanted), 0u, 0u);
  has.blocks = true;
  expect("a gift of one that was asked for more is open",
         arts_steal_gift_open(&has, &t), 1u, 0u);
}

/* ---- by kind: three workers ---- */

/* A kind of which `n` bodies were timed, each `ns` long. */
static struct arts_steal_kind_s kind_of(unsigned int n, uint64_t ns) {
  struct arts_steal_kind_s k;
  memset(&k, 0, sizeof(k));
  arts_steal_kind_look(&k, n, n * ns, (double)n * (double)ns * (double)ns);
  return k;
}

static void one_kind(void) {
  const struct arts_steal_kind_s seven = kind_of(7u, 2u * MS);
  const struct arts_steal_kind_s eight = kind_of(8u, 10u * MS);
  expect("7 bodies are few", arts_steal_kind_few(&seven), 1u, 0u);
  expect("8 bodies are not few", arts_steal_kind_few(&eight), 0u, 0u);

  struct arts_steal_kind_s k = kind_of(192u, 100u * US);
  const uint64_t time = (192u * 100u * US) + (192u * 300u * US);
  const double squares = (192.0 * 1e10) + (192.0 * 9e10);
  arts_steal_kind_look(&k, 384u, time, squares);
  expect("a kind's bodies", k.timed_seen, 384u, 0u);
  expect("their time", k.time_seen, time, 0u);
  const struct arts_steal_kind_s was = k;
  arts_steal_kind_look(&k, 383u, time + MS, squares);
  arts_steal_kind_look(&k, 385u, time - 1u, squares);
  arts_steal_kind_look(&k, 385u, time, squares);
  expect("a total not above the one seen changes nothing",
         memcmp(&k, &was, sizeof(k)) == 0, 1u, 0u);
}

static unsigned int timed_of(unsigned int begins, uint64_t body) {
  uint64_t timed = 0;
  for (uint32_t i = 0; i < begins; i++) {
    timed += arts_steal_kind_times(i, timed, timed * body) ? 1u : 0u;
  }
  return (unsigned int)timed;
}

static void pool(void) {
  const struct arts_steal_long_s sums = {5e7, 1.052e14};
  expect("the long body with the pool", reading(&sums), 2104000u, 0u);
  struct arts_steal_long_s l = sums;
  arts_steal_long_less(&l, 1e7, 1e14);
  expect("the long body without the pool", reading(&l), 130000u, 0u);
  arts_steal_long_more(&l, 1e7, 1e14);
  expect("what left is back", l.s1 == sums.s1 && l.s2 == sums.s2, 1u, 0u);
  arts_steal_long_less(&l, 6e7, 1e14);
  expect("more time than there is", l.s1 == 0.0 && l.s2 == 0.0, 1u, 0u);
  expect("no sample is left", arts_steal_long_ns(&l, true), 1u * MS, 0u);
  l = sums;
  arts_steal_long_less(&l, 1e7, 2e14);
  expect("more squares than there are", l.s1 == 0.0 && l.s2 == 0.0, 1u, 0u);

  expect("the pool leaves", arts_steal_pool_departs(&sums, 1e7, 1e7, 1e14, 4e7),
         1u, 0u);
  expect("the pool is not quiet long enough",
         arts_steal_pool_departs(&sums, 1e7, 1e7, 1e14, 3.99e7), 0u, 0u);
  expect("a pool of 3 us", arts_steal_pool_departs(&sums, 3e3, 3e3, 3e6, 4e7),
         0u, 0u);
  expect("a pool that is no half of the long body",
         arts_steal_pool_departs(&sums, 1e7, 1e7, 4e13, 4e7), 0u, 0u);
  expect("an empty pool", arts_steal_pool_departs(&sums, 0.0, 0.0, 0.0, 4e7),
         0u, 0u);
}

/* ---- the asker ---- */

static void want(void) {
  const uint64_t now = 10u * MS;
  struct arts_steal_seen_s w[3];
  memset(w, 0, sizeof(w));
  w[1].idle_since = now - (400u * US);
  w[2].idle_since = now - (10u * US);
  w[2].last_gift = 1u;
  const uint64_t patience = 192u * US;
  expect("wanted, no gift waiting", arts_steal_want(w, 3u, now, patience, 0u),
         2u, 0u);
  expect("wanted, one gift waiting", arts_steal_want(w, 3u, now, patience, 1u),
         1u, 0u);
  expect("wanted, three gifts waiting",
         arts_steal_want(w, 3u, now, patience, 3u), 0u, 0u);
  w[1].idle_since = now + 50u;
  w[1].last_gift = 1u;
  w[2].idle_since = now + 50u;
  expect("wanted, idle since after the look's clock",
         arts_steal_want(w, 3u, now, patience, 0u), 0u, 0u);
}

static void turn(void) {
  struct arts_steal_turn_s t;
  arts_steal_turn_start(&t, 0u, 4u, 3u);
  expect("the first peer", t.peer, 1u, 0u);
  arts_steal_turn_start(&t, 2u, 4u, 1u);
  expect("the first peer of rank 2, past the end", t.peer, 0u, 0u);

  arts_steal_turn_start(&t, 0u, 4u, 0u);
  arts_steal_turn_none(&t, 0u, 4u, false, 5u * US);
  expect("the peer after an uncounted NONE", t.peer, 2u, 0u);
  expect("an uncounted NONE", t.nones, 0u, 0u);
  arts_steal_turn_start(&t, 0u, 4u, 0u);
  uint64_t pause = 20u * US;
  for (unsigned int round = 0; round < 12u; round++) {
    const uint64_t before = t.until;
    arts_steal_turn_none(&t, 0u, 4u, true, 1u * MS);
    expect("the second peer", t.peer, 2u, 0u);
    arts_steal_turn_none(&t, 0u, 4u, true, 1u * MS);
    expect("the third peer", t.peer, 3u, 0u);
    expect("no pause within a round", t.until, before, 0u);
    arts_steal_turn_none(&t, 0u, 4u, true, 1u * MS);
    expect("the first peer again", t.peer, 1u, 0u);
    expect("the pause", t.until, (1u * MS) + pause, 0u);
    pause = 2u * pause < 10u * MS ? 2u * pause : 10u * MS;
  }
  expect("the longest pause", t.pause_ns, 10u * MS, 0u);

  arts_steal_turn_none(&t, 0u, 4u, true, 1u * MS);
  arts_steal_turn_gift(&t, 2u);
  expect("the giver is the next peer", t.peer, 2u, 0u);
  expect("no NONE counted after a gift", t.nones, 0u, 0u);
  expect("the pause after a gift", t.pause_ns, 20u * US, 0u);

  arts_steal_turn_start(&t, 0u, 16u, 0u);
  for (unsigned int i = 0; i < 15u; i++) {
    expect("16 ranks, no pause yet", t.until, 0u, 0u);
    arts_steal_turn_none(&t, 0u, 16u, true, 1u * MS);
  }
  expect("16 ranks, the pause after 15", t.until, 1020u * US, 0u);
  expect("16 ranks, the first peer again", t.peer, 1u, 0u);
}

/* ---- the patience ---- */

/* Three workers and the looks at them. */
struct looked {
  struct arts_steal_patience_s p;
  struct arts_steal_judged_s judged[3];
  struct arts_steal_again_s again[3];
  struct arts_steal_seen_s w[3];
  uint64_t harms;
};
static struct looked at_level(unsigned int level) {
  struct looked l;
  memset(&l, 0, sizeof(l));
  l.p.level = level;
  l.p.adapts = true;
  return l;
}
/* What worker i is seen doing: GIFT runs one, ENDED found nothing after one,
 * OWN runs an EDT of its rank. */
enum doing { GIFT, ENDED, OWN };
static void seen(struct looked *l, unsigned int i, uint64_t begun,
                 enum doing doing) {
  l->w[i].begun = begun;
  l->w[i].number = begun;
  l->w[i].last_gift = doing == OWN ? 0u : 1u;
  l->w[i].idle_since = doing == ENDED ? 7u : 0u;
  l->again[i].begun = begun;
  l->again[i].number = begun;
}
static bool g_walking; /* of the next looks */
static void look(const char *what, struct looked *l, uint64_t harms,
                 unsigned int level, unsigned int did, unsigned int charged) {
  unsigned int c = 9u;
  l->harms += harms;
  expect(what,
         arts_steal_patience_look(&l->p, l->judged, l->w, l->again, l->harms,
                                  3u, g_walking, &c),
         did, 0u);
  expect(what, l->p.level, level, 0u);
  expect(what, c, charged, 0u);
}

#define HARMED ARTS_STEAL_LOOK_HARM
#define HALVED ARTS_STEAL_LOOK_HALVED

/* One gift after another on worker 0, each with a HARM, or each clean. */
static void steps(unsigned int from, const unsigned int *up, unsigned int ups,
                  const unsigned int *down, unsigned int downs) {
  struct looked l = at_level(from);
  uint64_t n = 0;
  for (unsigned int i = 0; i < ups; i++) {
    seen(&l, 0u, ++n, GIFT);
    look("a gift begins", &l, 0u, l.p.level, 0u, 0u);
    look("its HARM", &l, 1u, up[i], HARMED, 1u);
    seen(&l, 0u, n, ENDED);
    look("it ends, flagged", &l, 0u, up[i], 0u, 0u);
  }
  if (downs != 0u) {
    l = at_level(from);
  }
  for (unsigned int i = 0; i < downs; i++) {
    const unsigned int was = l.p.level;
    seen(&l, 0u, ++n, GIFT);
    look("a clean gift runs", &l, 0u, was, 0u, 0u);
    seen(&l, 0u, n, ENDED);
    look("a clean end", &l, 0u, down[i], was != 0u ? HALVED : 0u, 0u);
    look("the same end again", &l, 0u, down[i], 0u, 0u);
  }
}

static void levels(void) {
  static const unsigned int up0[] = {1u, 2u, 4u, 8u, 8u};
  static const unsigned int down8[] = {4u, 2u, 1u, 0u, 0u};
  static const unsigned int up3[] = {6u, 8u};
  static const unsigned int down3[] = {1u, 0u};
  static const unsigned int up20[] = {20u};
  steps(0u, up0, 5u, NULL, 0u);
  steps(8u, NULL, 0u, down8, 5u);
  steps(3u, up3, 2u, down3, 2u);
  steps(20u, up20, 1u, NULL, 0u);

  struct looked l = at_level(1u);
  seen(&l, 0u, 1u, ENDED);
  look("a clean end at level 1", &l, 0u, 0u, HALVED, 0u);
  look("its late HARM, the halving taken back", &l, 1u, 2u, HARMED, 1u);
  look("a second late HARM", &l, 1u, 2u, 0u, 0u);

  l = at_level(8u);
  seen(&l, 0u, 1u, ENDED);
  look("a clean end at level 8", &l, 0u, 4u, HALVED, 0u);
  l.w[0].idle_since = 0u; /* a delivery */
  look("a delivery after it", &l, 0u, 4u, 0u, 0u);
  l.w[0].idle_since = 99u;
  look("idle again after it", &l, 0u, 4u, 0u, 0u);

  /* The key 0: all of it is seen and nothing moves. */
  l = at_level(0u);
  l.p.adapts = false;
  seen(&l, 0u, 1u, GIFT);
  look("a HARM at a fixed level of 0", &l, 1u, 0u, HARMED, 1u);
  seen(&l, 0u, 2u, ENDED);
  look("a clean end at a fixed level", &l, 0u, 0u, 0u, 0u);
  look("its late HARM at a fixed level", &l, 1u, 0u, HARMED, 1u);
}

static void patience(void) {
  struct looked l = at_level(4u);
  seen(&l, 0u, 1u, ENDED);
  look("a clean end at level 4", &l, 0u, 2u, HALVED, 0u);
  look("its late HARM, the halving taken back", &l, 1u, 8u, HARMED, 1u);

  l = at_level(1u);
  seen(&l, 0u, 1u, ENDED);
  look("begun and ended between two looks, a HARM", &l, 1u, 2u, HARMED, 1u);
  look("no halving after it", &l, 0u, 2u, 0u, 0u);
  l = at_level(1u);
  seen(&l, 0u, 2u, ENDED);
  look("two such gifts, two HARMs", &l, 2u, 4u, HARMED, 2u);
  l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  look("one gift, two HARMs", &l, 2u, 2u, HARMED, 1u);

  l = at_level(1u);
  l.again[0].begun = 1u; /* begun after its row was read */
  l.again[0].number = 1u;
  look("a HARM of a gift begun after its row was read", &l, 1u, 2u, HARMED, 1u);
  seen(&l, 0u, 1u, ENDED);
  look("that gift ends", &l, 0u, 2u, 0u, 0u);

  l = at_level(2u);
  seen(&l, 0u, 1u, OWN);
  look("a clean gift, its worker on its own work", &l, 0u, 2u, 0u, 0u);
  seen(&l, 1u, 1u, GIFT);
  look("a later HARM is another gift's", &l, 3u, 4u, HARMED, 1u);

  l = at_level(4u);
  seen(&l, 0u, 1u, GIFT);
  look("a gift runs", &l, 0u, 4u, 0u, 0u);
  seen(&l, 0u, 2u, GIFT);
  look("a further gift, the first judged", &l, 0u, 4u, 0u, 0u);
  seen(&l, 0u, 2u, ENDED);
  look("the further one ends", &l, 0u, 2u, HALVED, 0u);

  /* Marked by the next gift as the look read it, after work of its own. */
  l = at_level(4u);
  seen(&l, 0u, 1u, ENDED);
  l.w[0].number = 2u;
  look("a clean gift, the worker's marks another's", &l, 0u, 4u, 0u, 0u);

  l = at_level(1u);
  look("a HARM with no gift", &l, 1u, 1u, 0u, 0u);
  seen(&l, 0u, 1u, GIFT);
  look("is not the next gift's", &l, 0u, 1u, 0u, 0u);

  /* Its gift is just beginning: numbered, and not counted. */
  l = at_level(1u);
  l.again[0].number = 1u;
  look("a HARM before its gift is counted", &l, 1u, 2u, HARMED, 1u);
  seen(&l, 0u, 1u, GIFT);
  look("its gift is counted now", &l, 0u, 2u, 0u, 0u);
  seen(&l, 0u, 1u, ENDED);
  look("and ends, flagged", &l, 0u, 2u, 0u, 0u);

  /* A second HARM of a flagged gift, while another gift is here that no worker
   * can begin yet: no row shows that one, and the HARM is not kept for it. */
  l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  look("a gift's HARM", &l, 1u, 2u, HARMED, 1u);
  look("its second one, noted at once", &l, 1u, 2u, 0u, 0u);
  expect("HARMs noted", l.p.harms_seen, 2u, 0u);
  seen(&l, 1u, 1u, GIFT);
  look("the other gift begins", &l, 0u, 2u, 0u, 0u);
  seen(&l, 1u, 1u, ENDED);
  look("and its clean end halves", &l, 0u, 1u, HALVED, 0u);
}

/* A thread that saw a gift run adds its HARM after that gift ended, another one
 * open beside it. */
static void harm_walk(void) {
  struct looked l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  seen(&l, 1u, 1u, GIFT);
  look("two gifts run", &l, 0u, 1u, 0u, 0u);
  seen(&l, 0u, 1u, ENDED);
  g_walking = true;
  look("one ended, a thread still judges", &l, 0u, 1u, 0u, 0u);
  expect("gifts judged meanwhile", l.judged[0].judged, 0u, 0u);
  g_walking = false;
  look("its HARM counts", &l, 1u, 2u, HARMED, 1u);
  look("the flagged end", &l, 0u, 2u, 0u, 0u);
  l = at_level(1u);
  seen(&l, 0u, 1u, ENDED);
  g_walking = true;
  look("another ended", &l, 0u, 1u, 0u, 0u);
  g_walking = false;
  look("and met no HARM", &l, 0u, 0u, HALVED, 0u);
}

/* Which gifts a HARM can be of. */
static void harm_whose(void) {
  struct looked l = at_level(4u);
  seen(&l, 0u, 1u, OWN);
  look("a gift ended, its worker on its own work", &l, 0u, 4u, 0u, 0u);
  look("then a HARM", &l, 1u, 8u, HARMED, 1u);

  l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  seen(&l, 1u, 1u, GIFT);
  look("two gifts run, three HARMs", &l, 3u, 4u, HARMED, 2u);
  l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  seen(&l, 1u, 1u, GIFT);
  look("two gifts run, one HARM", &l, 1u, 2u, HARMED, 1u);
  seen(&l, 0u, 1u, ENDED);
  look("one of them ends: both are flagged", &l, 0u, 2u, 0u, 0u);

  /* Another worker's number is ahead of its count: that gift is open too, and
   * its end lowers nothing. */
  l = at_level(1u);
  seen(&l, 0u, 1u, GIFT);
  l.again[1].number = 1u;
  look("a gift runs and one is beginning, two HARMs", &l, 2u, 4u, HARMED, 2u);
  seen(&l, 1u, 1u, GIFT);
  look("the second is counted", &l, 0u, 4u, 0u, 0u);
  seen(&l, 1u, 1u, ENDED);
  look("the second ends", &l, 0u, 4u, 0u, 0u);
  l = at_level(1u);
  seen(&l, 1u, 1u, ENDED);
  look("a clean gift", &l, 0u, 0u, HALVED, 0u);
  seen(&l, 0u, 1u, GIFT);
  l.again[1].number = 2u;
  look("a gift is beginning after another", &l, 1u, 1u, HARMED, 1u);
}

int main(void) {
  busy_word();
  mean_body();
  long_body();
  medians();
  stays();
  moves();
  probes();
  gifts();
  one_kind();
  expect("bodies of 1 us timed", timed_of(1000u, 1u * US), 181u, 0u);
  expect("bodies of 1 ms timed", timed_of(1000u, 1u * MS), 1000u, 0u);
  pool();
  want();
  turn();
  levels();
  patience();
  harm_whose();
  harm_walk();
  if (g_failures != 0u) {
    return 1;
  }
  printf("PASS edt_steal_rules\n");
  return 0;
}
