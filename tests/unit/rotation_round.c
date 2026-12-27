/* SPDX-License-Identifier: Apache-2.0
 *
 * rotation_round — pure_unit of arts_rotation_round
 * (libs/src/core/system/rotation.c), the order in which a node deals the EDTs
 * that name no rank.
 *
 *   EQUAL    equal counts, few or many, give 0 to N - 1 once.
 *   EXACT    the round of small unequal counts, written out here; and one rank
 *            of 256 workers beside 256 ranks of one: the large one, the first
 *            small one, the large one, the second small one, ..
 *   SHARE    whatever the counts, a round has as many turns of a rank as its
 *            count over the common divisor, and after every number of turns
 *            each rank has had less than one more and less than one fewer than
 *            its share of them.
 *   RULE     and where the ranks are few enough to look at every one for every
 *            position: the turn there is, of the ranks' next turns whose
 *            windows have begun, the one whose window ends first, of the lowest
 *            rank.
 *
 * Integers only.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts.h"
#include "arts/system/rotation.h"

void *arts_malloc(size_t size) { return malloc(size); }
void *arts_calloc(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void arts_free(void *ptr) { free(ptr); }

static int g_failed;

#define FAIL(...)                                                              \
  do {                                                                         \
    printf("FAIL rotation_round: " __VA_ARGS__);                               \
    printf("\n");                                                              \
    g_failed++;                                                                \
  } while (0)

static unsigned int g_workers[ARTS_RANK_LIMIT];
static unsigned int g_first[ARTS_RANK_LIMIT + 1u];

/* The round of g_workers' first n counts. */
static unsigned int round_of(unsigned int n, uint16_t **round) {
  g_first[0] = 0;
  for (unsigned int r = 0; r < n; r++) {
    g_first[r + 1u] = g_first[r] + g_workers[r];
  }
  *round = NULL;
  return arts_rotation_round(g_first, n, round);
}

static void check_equal(unsigned int n, unsigned int workers) {
  for (unsigned int r = 0; r < n; r++) {
    g_workers[r] = workers;
  }
  uint16_t *round;
  const unsigned int length = round_of(n, &round);
  if (length != n) {
    FAIL("EQUAL: %u ranks of %u workers give a round of %u", n, workers,
         length);
  }
  for (unsigned int t = 0; t < length && t < n; t++) {
    if (round[t] != t) {
      FAIL("EQUAL: %u ranks of %u workers: turn %u is rank %u's", n, workers, t,
           round[t]);
      break;
    }
  }
  arts_free(round);
}

/* The counts and the round are written as one digit a rank. */
static void check_exact(const char *counts, unsigned int scale,
                        const char *want) {
  const unsigned int n = (unsigned int)strlen(counts);
  for (unsigned int r = 0; r < n; r++) {
    g_workers[r] = (unsigned int)(counts[r] - '0') * scale;
  }
  uint16_t *round;
  const unsigned int length = round_of(n, &round);
  char got[64] = "";
  for (unsigned int t = 0; t < length && t < sizeof(got) - 1u; t++) {
    got[t] = (char)('0' + round[t]);
    got[t + 1u] = '\0';
  }
  if (strcmp(got, want) != 0) {
    FAIL("EXACT: counts %s times %u give %s, want %s", counts, scale, got,
         want);
  }
  arts_free(round);
}

/* Rank `large` has 256 workers and each of 256 others one.  The last window of
 * every rank ends with the round, so the last two turns are in the order of
 * their ranks. */
static void check_one_large(unsigned int large) {
  for (unsigned int r = 0; r < 257u; r++) {
    g_workers[r] = r == large ? 256u : 1u;
  }
  uint16_t *round;
  const unsigned int length = round_of(257u, &round);
  if (length != 512u) {
    FAIL("EXACT: 256 beside 256 of one: a round of %u", length);
  }
  for (unsigned int t = 0; t < length && t < 512u; t++) {
    const unsigned int small = (t / 2u) + (t / 2u >= large ? 1u : 0u);
    const bool swapped = t >= 510u && large == 256u;
    const unsigned int want = (t % 2u == 0u) != swapped ? large : small;
    if (round[t] != want) {
      FAIL("EXACT: 256 at rank %u beside 256 of one: turn %u is rank %u's, "
           "want %u",
           large, t, round[t], want);
      break;
    }
  }
  arts_free(round);
}

static uint64_t common_divisor(uint64_t a, uint64_t b) {
  return b == 0u ? a : common_divisor(b, a % b);
}

/* Whether n of the first m turns of a round of `length` are less than one away
 * from the share of a rank of weight w. */
static bool shared(uint64_t n, uint64_t m, uint64_t w, uint64_t length) {
  const uint64_t has = n * length;
  const uint64_t share = m * w;
  return has < share + length && share < has + length;
}

/* The turn at position t by the rule, looked for among every rank. */
static unsigned int by_rule(unsigned int n, unsigned int t, const uint64_t *had,
                            uint64_t divisor, uint64_t length) {
  unsigned int best = n;
  uint64_t best_end = 0;
  for (unsigned int r = 0; r < n; r++) {
    const uint64_t w = g_workers[r] / divisor;
    /* The window begins at floor(had L / w): at or before t. */
    if (had[r] == w || had[r] * length >= ((uint64_t)t + 1u) * w) {
      continue;
    }
    uint64_t end = ((had[r] + 1u) * length) / w;
    end += end * w < (had[r] + 1u) * length ? 1u : 0u;
    if (best == n || end < best_end) {
      best = r;
      best_end = end;
    }
  }
  return best;
}

static void check_share(const char *name, unsigned int n, bool rule) {
  static uint64_t had[ARTS_RANK_LIMIT];
  const int failed = g_failed;
  memset(had, 0, sizeof(had));
  uint64_t divisor = 0;
  uint64_t sum = 0;
  for (unsigned int r = 0; r < n; r++) {
    divisor = common_divisor(g_workers[r], divisor);
    sum += g_workers[r];
  }
  uint16_t *round;
  const unsigned int length = round_of(n, &round);
  if (length != sum / divisor) {
    FAIL("SHARE %s: a round of %u turns, want %llu", name, length,
         (unsigned long long)(sum / divisor));
    arts_free(round);
    return;
  }
  for (unsigned int t = 0; t < length && g_failed == failed; t++) {
    const unsigned int r = round[t];
    if (r >= n) {
      FAIL("SHARE %s: turn %u is rank %u's", name, t, r);
      break;
    }
    if (rule && r != by_rule(n, t, had, divisor, length)) {
      FAIL("RULE %s: %u ranks: turn %u is rank %u's, want %u", name, n, t, r,
           by_rule(n, t, had, divisor, length));
    }
    /* A rank is furthest behind its share just before a turn of its own and
     * furthest ahead of it just after. */
    const uint64_t w = g_workers[r] / divisor;
    if (!shared(had[r], t, w, length) ||
        !shared(had[r] + 1u, (uint64_t)t + 1u, w, length)) {
      FAIL("SHARE %s: rank %u of %u workers has had %llu turns before turn %u "
           "of %u",
           name, r, g_workers[r], (unsigned long long)had[r], t, length);
    }
    had[r]++;
  }
  for (unsigned int r = 0; r < n && g_failed == failed; r++) {
    if (had[r] != g_workers[r] / divisor) {
      FAIL("SHARE %s: rank %u of %u workers has %llu turns", name, r,
           g_workers[r], (unsigned long long)had[r]);
    }
  }
  arts_free(round);
}

static uint32_t g_seed = 12345u;
static unsigned int draw(unsigned int below) {
  g_seed = (g_seed * 1103515245u) + 12345u;
  return (g_seed >> 16) % below;
}

int main(void) {
  static const unsigned int ranks[] = {
      1u, 2u, 3u, 4u, 7u, 20u, ARTS_RANK_LIMIT};
  static const unsigned int workers[] = {1u, 4u, 9u, 255u, 65535u};
  for (unsigned int i = 0; i < sizeof(ranks) / sizeof(ranks[0]); i++) {
    for (unsigned int j = 0; j < sizeof(workers) / sizeof(workers[0]); j++) {
      check_equal(ranks[i], workers[j]);
    }
  }

  check_exact("12", 1u, "101");
  check_exact("12", 32u, "101");
  check_exact("23", 5u, "10101");
  check_exact("411", 1u, "001002");
  check_exact("931", 1u, "0001001001002");
  check_exact("139", 1u, "2212221220212");
  check_exact("331", 7u, "0101012");
  check_exact("91111", 1u, "0001002003004");
  check_one_large(0u);
  check_one_large(200u);
  check_one_large(256u);

  /* Few ranks and small counts, of which some are alike and some share a
   * divisor. */
  for (unsigned int i = 0; i < 4000u && g_failed == 0; i++) {
    const unsigned int n = 1u + draw(24u);
    const unsigned int most = 1u + draw(40u);
    const unsigned int scale = 1u + draw(4u);
    for (unsigned int r = 0; r < n; r++) {
      g_workers[r] = (1u + draw(most)) * scale;
    }
    check_share("small", n, true);
  }
  /* Large counts, a few times apart or nearly equal. */
  for (unsigned int i = 0; i < 20u && g_failed == 0; i++) {
    const unsigned int n = 2u + draw(6u);
    for (unsigned int r = 0; r < n; r++) {
      g_workers[r] = i % 2u == 0u ? 1u + draw(20000u) : 20000u - draw(5u);
    }
    check_share("large", n, true);
  }

  /* As many ranks as a run can have. */
  for (unsigned int r = 0; r < ARTS_RANK_LIMIT; r++) {
    g_workers[r] = 1u + draw(256u);
  }
  check_share("mixed", ARTS_RANK_LIMIT, false);
  for (unsigned int r = 0; r < ARTS_RANK_LIMIT; r++) {
    g_workers[r] = r == 1000u ? 127u : 128u;
  }
  check_share("one short", ARTS_RANK_LIMIT, false);

  if (g_failed != 0) {
    printf("FAIL rotation_round: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("PASS rotation_round\n");
  return 0;
}
