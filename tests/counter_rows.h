/* SPDX-License-Identifier: Apache-2.0 */

#ifndef ARTS_TESTS_COUNTER_ROWS_H
#define ARTS_TESTS_COUNTER_ROWS_H

/* This rank's value of a counter of events, summed over its threads' rows in a
 * running program.  It holds every event that happens before the call; a
 * counter the build leaves out reads 0. */

#include "arts/counter/counter.h"
#include "arts/runtime_state.h"

static inline uint64_t arts_test_counter_sum(arts_counter_type_t counter) {
  uint64_t sum = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    sum += atomic_load_explicit(&arts_node_info.live_counters[t][counter].count,
                                memory_order_relaxed);
  }
  return sum;
}

#endif /* ARTS_TESTS_COUNTER_ROWS_H */
