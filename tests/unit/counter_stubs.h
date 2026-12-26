/* SPDX-License-Identifier: Apache-2.0
 *
 * Counter stubs for a test that compiles a runtime translation unit without
 * the counter translation unit: the row the unit's introspection increments
 * update, the cause its thread acts under, and the clock a timed span of it
 * reads, resolve here, so the test links under whatever counter set the tree
 * enables.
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
#include "arts/idle_cause.h"

ARTS_THREAD_LOCAL_IE ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE)
arts_counter_t arts_thread_local_counters[NUM_COUNTER_TYPES];
#if ARTS_IDLE_CAUSED
ARTS_THREAD_LOCAL_IE uint8_t arts_idle_cause;
#endif

uint64_t arts_get_time_stamp(void) { return 0u; }

#endif /* ARTS_TESTS_COUNTER_STUBS_H */
