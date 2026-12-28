/* SPDX-License-Identifier: Apache-2.0
 *
 * The arithmetic of EDT stealing (edt_steal_rules.h).
 */
#include "arts/edt_steal_rules.h"

#include "arts/defs.h"

/* Sums that hold this many bodies a worker are halved. */
#define STEAL_BODIES_KEPT 64u
/* The mean is known once this many bodies have ended, or one a worker. */
#define STEAL_MEAN_BODIES 8u
#define STEAL_LONG_FLOOR_NS 64000u
#define STEAL_LONG_COLD_NS 1000000u
/* What an EDT's hand-over takes on the threads that make it. */
#define STEAL_EDT_NS 2000u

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
  return m->busy / (m->ended + running);
}

void arts_steal_long_look(struct arts_steal_long_s *l,
                          struct arts_steal_long_at_s *at, uint64_t bodies,
                          uint64_t busy, unsigned int workers) {
  if (busy < at->seen) {
    /* Read with too old a clock: as if this look had not been made. */
    return;
  }
  if (bodies != at->bodies) {
    const uint64_t grown = busy - at->busy;
    l->s1 += (double)grown;
    l->s2 += (double)grown * (double)(grown + at->carry);
    at->carry = busy - at->seen;
    at->busy = busy;
    at->bodies = bodies;
    if (l->s1 * l->s1 > (double)STEAL_BODIES_KEPT * workers * l->s2) {
      l->s1 /= 2.0;
      l->s2 /= 2.0;
    }
  }
  at->seen = busy;
}

uint64_t arts_steal_long_ns(const struct arts_steal_long_s *l,
                            bool mean_known) {
  const bool sampled = l->s1 > 0.0;
  const uint64_t read = sampled ? (uint64_t)(l->s2 / l->s1) : 0u;
  const uint64_t least =
      sampled && mean_known ? STEAL_LONG_FLOOR_NS : STEAL_LONG_COLD_NS;
  return read > least ? read : least;
}

uint64_t arts_steal_wait_ns(uint64_t queued, bool none_idle, uint64_t mean_ns,
                            unsigned int workers) {
  return (queued + (none_idle ? 1u : 0u)) * mean_ns / workers;
}

uint64_t arts_steal_cost_ns(unsigned int edts, unsigned int hops,
                            uint64_t bytes, uint64_t h_ns, uint64_t owed_ns,
                            uint64_t mib_ns) {
  const uint64_t link = (uint64_t)(((arts_uint128_t)bytes * mib_ns) >> 20);
  return ((uint64_t)STEAL_EDT_NS * edts) + h_ns + (hops * h_ns) + owed_ns +
         link;
}
