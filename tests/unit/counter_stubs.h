/* SPDX-License-Identifier: Apache-2.0
 *
 * Counter stubs for a test that compiles a runtime translation unit without
 * the counter translation unit: the unit's introspection increments, and the
 * clock a timed span of it reads, resolve here, so the test links under
 * whatever counter set the tree enables.
 *
 * Including this header DEFINES these symbols; include it in exactly one
 * translation unit of a program that links neither the counter translation
 * unit nor the one that defines arts_get_time_stamp.
 */
#ifndef ARTS_TESTS_COUNTER_STUBS_H
#define ARTS_TESTS_COUNTER_STUBS_H

#include <stdint.h>

#include "arts/counter/counter.h"
#include "arts/defs.h"

ARTS_THREAD_LOCAL_IE arts_counter_t
    arts_thread_local_counters[NUM_COUNTER_TYPES];

void arts_counter_increment_by(arts_counter_t *counter, uint64_t num) {
  (void)counter;
  (void)num;
}

void arts_counter_decrement_by(arts_counter_t *counter, uint64_t num) {
  (void)counter;
  (void)num;
}

uint64_t arts_get_time_stamp(void) { return 0u; }

#endif /* ARTS_TESTS_COUNTER_STUBS_H */
