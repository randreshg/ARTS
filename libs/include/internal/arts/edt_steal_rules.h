/* SPDX-License-Identifier: Apache-2.0
 *
 * The arithmetic of EDT stealing: what a rank makes of the words its workers
 * write.  Pure functions of their arguments; no runtime state.
 *
 * Times are in ns, and a time of 0 means unknown where an entry says so.  The
 * words behind the arguments are written while they are read, so a reading may
 * be below an earlier one: a difference is 0 where it would be negative, and a
 * largest reading once seen is never replaced by a smaller one.
 */
#ifndef ARTS_EDT_STEAL_RULES_H
#define ARTS_EDT_STEAL_RULES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The busy word: a sum of 63 bits above a mark.  Marked, the sum lacks the
 * reader's clock, so a stretch still under way reads true and needs no store
 * before its end.  A clock older than the mark reads low by the difference,
 * never below 0.  A worker taken off its CPU between its clock read and the
 * store that ends a stretch leaves the word reading high by that time: a look
 * that takes such a sum drops the later, lower ones until the worker's busy
 * time has caught up, and counts the bodies ended meanwhile as one, so the long
 * body comes out too long, never too short. */
static inline bool arts_steal_busy_marked(uint64_t word) {
  return (word & 1u) != 0u;
}

/* The sum at `now`. */
static inline uint64_t arts_steal_busy_at(uint64_t word, uint64_t now) {
  if (!arts_steal_busy_marked(word)) {
    return word >> 1;
  }
  /* Modulo 2^63; a negative sum has the highest of its bits set. */
  const uint64_t sum = ((word >> 1) + now) << 1;
  return (sum >> 63) != 0u ? 0u : sum >> 1;
}

/* Of an unmarked word: a busy stretch begins. */
static inline uint64_t arts_steal_busy_begin(uint64_t word, uint64_t now) {
  return (((word >> 1) - now) << 1) | 1u;
}

/* Of a marked word: the stretch ends. */
static inline uint64_t arts_steal_busy_end(uint64_t word, uint64_t now) {
  return arts_steal_busy_at(word, now) << 1;
}

/* The mean body over the latest bodies of a rank: the totals as last seen
 * (`ended_seen`, all that ever ended, alone decides whether the mean is known)
 * and the two sums it is taken from.  All zero at the start. */
struct arts_steal_mean_s {
  uint64_t busy_seen;
  uint64_t ended_seen;
  uint64_t busy;
  uint64_t ended;
};

void arts_steal_mean_look(struct arts_steal_mean_s *m, uint64_t busy_total,
                          uint64_t ended_total, unsigned int workers);

/* 0: unknown.  `running`: the workers in a body now, whose part so far is in
 * the busy time. */
uint64_t arts_steal_mean_ns(const struct arts_steal_mean_s *m,
                            unsigned int running, unsigned int workers);

/* The long body: the length of the body in which a moment of the rank's busy
 * time falls, sampled.  s1 sums the growths of the workers' busy times, s2 each
 * growth times the body length it stands for. */
struct arts_steal_long_s {
  double s1;
  double s2;
};

/* One a worker, all zero at the start. */
struct arts_steal_long_at_s {
  uint64_t bodies; /* at the look at which `bodies` last moved, */
  uint64_t busy;   /* and the busy time then */
  uint64_t seen;   /* the busy time at the look before this one */
  uint64_t carry;  /* its growth in the interval that ended at the look `busy`
                      is of: where the body under way then may have begun */
};

/* At every look for every worker, whether its bodies moved or not. */
void arts_steal_long_look(struct arts_steal_long_s *l,
                          struct arts_steal_long_at_s *at, uint64_t bodies,
                          uint64_t busy, unsigned int workers);

/* Never unknown: without a sample, or while the mean is not known, a guess on
 * the long side. */
uint64_t arts_steal_long_ns(const struct arts_steal_long_s *l, bool mean_known);

/* How long the last of `queued` EDTs waits here for a worker. */
uint64_t arts_steal_wait_ns(uint64_t queued, bool none_idle, uint64_t mean_ns,
                            unsigned int workers);

/* What moving `edts` EDTs costs: `h_ns` one hop, `hops` those waited for one
 * after another beside the first, `owed_ns` what the link still has to send,
 * `mib_ns` the time of one MiB on it. */
uint64_t arts_steal_cost_ns(unsigned int edts, unsigned int hops,
                            uint64_t bytes, uint64_t h_ns, uint64_t owed_ns,
                            uint64_t mib_ns);

/* One worker as one look read it. */
struct arts_steal_seen_s {
  uint64_t begun;      /* the gifts it began */
  uint64_t idle_since; /* 0: not idle */
  uint64_t busy;       /* the busy time at the look's clock */
  uint64_t bodies;     /* the bodies it ended */
  uint32_t last_gift;  /* the body run last, or running, was given */
};

/* Whether the worker runs a given EDT, as its marks say it: the body it ran
 * last was a gift, and it is not idle.  That is also so in the gift's epilogue,
 * while the worker makes a delivery after the gift, and between the clearing of
 * its idle mark and that of its gift mark as its next body begins.  A gift that
 * runs is never missed where `begun`, read before the marks, counts it; one
 * that has just begun may be. */
static inline bool arts_steal_gift_runs(const struct arts_steal_seen_s *w) {
  return w->last_gift != 0u && w->idle_since == 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EDT_STEAL_RULES_H */
