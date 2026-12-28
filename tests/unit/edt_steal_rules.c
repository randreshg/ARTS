/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_steal_rules — the arithmetic by which a rank turns what its workers
 * write and its looks read into a mean body, a long body, a wait and a cost
 * (edt_steal_rules.c), with no runtime.  Times in ns.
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

enum looks { EVEN, ONE_LATE, SOME_TWICE };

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
    stream_to(&s, when, &bodies, &busy);
    arts_steal_long_look(l, at, bodies, busy, workers);
    if (still != NULL) {
      arts_steal_long_look(l, still, 0u, 0u, workers);
    }
    if (looks == SOME_TWICE && n % 7u == 0u) {
      stream_to(&s, when + 1u, &bodies, &busy);
      arts_steal_long_look(l, at, bodies, busy, workers);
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
  arts_steal_long_look(&l, &at, 0u, 10u * US, 1u);
  expect("s1 before a body ended", (uint64_t)l.s1, 0u, 0u);
  expect("seen before a body ended", at.seen, 10u * US, 0u);
  arts_steal_long_look(&l, &at, 1u, 40u * US, 1u);
  expect("s1 at the first ended body", (uint64_t)l.s1, 40u * US, 0u);
  expect("carry at the first ended body", at.carry, 30u * US, 0u);
  const double s1 = l.s1;
  const double s2 = l.s2;
  arts_steal_long_look(&l, &at, 1u, 70u * US, 1u);
  expect("an unmoved look leaves both sums", l.s1 == s1 && l.s2 == s2, 1u, 0u);
  expect("an unmoved look leaves bodies", at.bodies, 1u, 0u);
  expect("an unmoved look leaves busy", at.busy, 40u * US, 0u);
  expect("an unmoved look leaves carry", at.carry, 30u * US, 0u);
  expect("an unmoved look moves seen", at.seen, 70u * US, 0u);
  arts_steal_long_look(&l, &at, 2u, 60u * US, 1u);
  expect("a smaller sum leaves both sums", l.s1 == s1 && l.s2 == s2, 1u, 0u);
  expect("a smaller sum leaves at",
         at.bodies == 1u && at.busy == 40u * US && at.carry == 30u * US &&
             at.seen == 70u * US,
         1u, 0u);
  arts_steal_long_look(&l, &at, 2u, 90u * US, 1u);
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

/* ---- the wait and the cost ---- */

static void wait_and_cost(void) {
  expect("wait, no worker idle", arts_steal_wait_ns(10u, true, 100u * US, 3u),
         366666u, 0u);
  expect("wait, one idle", arts_steal_wait_ns(10u, false, 100u * US, 3u),
         333333u, 0u);
  expect("cost", arts_steal_cost_ns(1u, 14u, 245960u, 1500u, 0u, 104858u),
         49096u, 0u);
  expect("cost of two with what is owed",
         arts_steal_cost_ns(2u, 14u, 245960u, 1500u, 700u, 104858u), 51796u,
         0u);
  expect("cost of 1 TiB at 1 s a MiB",
         arts_steal_cost_ns(1u, 0u, 1ull << 40, 0u, 0u, 1000u * MS),
         ((1ull << 20) * 1000u * MS) + 2000u, 0u);
}

int main(void) {
  busy_word();
  mean_body();
  long_body();
  wait_and_cost();
  if (g_failures != 0u) {
    return 1;
  }
  printf("PASS edt_steal_rules\n");
  return 0;
}
