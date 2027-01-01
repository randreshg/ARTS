/* SPDX-License-Identifier: Apache-2.0
 *
 * What an EDT waited for last before it became runnable, for the four
 * TIME_WORKER_IDLE_* timers that split a worker's idle time by what ended it.
 *
 * Each thread carries the cause it acts under.  Outside every scope below a
 * thread acts for itself (ARTS_IDLE_SIGNAL_LOCAL).  A scope sets the cause and
 * restores the enclosing one at its end:
 *   - the dispatch of what another rank sent (a message, or the arrival of a
 *     payload whose continuation runs), and arts_steal_step, which acts on
 *     messages after their dispatch: ARTS_IDLE_SIGNAL_REMOTE;
 *   - a delivery of another thread's fire, made here: the firing thread's
 *     cause, which is the scope's above for a progress thread, whose only acts
 *     are in it, and its own for a worker, which dispatches nothing;
 *   - the account of an acquisition the EDT waited for: ARTS_IDLE_ACQUIRE_*,
 *     by the acquire census's verdict.  Nothing but that account is in the
 *     scope, so no satisfaction is ever made under it;
 *   - the creation of the main EDT, which waits for nothing: ARTS_IDLE_NONE.
 * arts_schedule_ready_edt writes the thread's cause into the EDT.
 */
#ifndef ARTS_IDLE_CAUSE_H
#define ARTS_IDLE_CAUSE_H

#include <stdint.h>

#include "arts/counter/Preamble.h"
#include "arts/defs.h"

#define ARTS_IDLE_CAUSED                                                       \
  (ENABLE_TIME_WORKER_IDLE_ACQUIRE_REMOTE ||                                   \
   ENABLE_TIME_WORKER_IDLE_ACQUIRE_LOCAL ||                                    \
   ENABLE_TIME_WORKER_IDLE_SIGNAL_REMOTE ||                                    \
   ENABLE_TIME_WORKER_IDLE_SIGNAL_LOCAL)

enum {
  ARTS_IDLE_SIGNAL_LOCAL = 0, /* a thread's cause before any scope */
  ARTS_IDLE_SIGNAL_REMOTE,
  ARTS_IDLE_ACQUIRE_LOCAL,
  ARTS_IDLE_ACQUIRE_REMOTE,
  ARTS_IDLE_NONE, /* in none of the four timers */
};

#if ARTS_IDLE_CAUSED
extern ARTS_THREAD_LOCAL_IE uint8_t arts_idle_cause;
#endif

/* Opens a scope; returns the enclosing cause, which arts_idle_cause_leave
 * restores. */
static inline uint8_t arts_idle_cause_enter(uint8_t cause) {
#if ARTS_IDLE_CAUSED
  uint8_t outer = arts_idle_cause;
  arts_idle_cause = cause;
  return outer;
#else
  (void)cause;
  return ARTS_IDLE_SIGNAL_LOCAL;
#endif
}

static inline void arts_idle_cause_leave(uint8_t outer) {
#if ARTS_IDLE_CAUSED
  arts_idle_cause = outer;
#else
  (void)outer;
#endif
}

#endif /* ARTS_IDLE_CAUSE_H */
