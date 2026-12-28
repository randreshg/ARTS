/* SPDX-License-Identifier: Apache-2.0
 *
 * EDT stealing between ranks: what each thread writes about itself, and how
 * the rank reads it.
 *
 * Every runtime thread has one row, and writes no other.  A worker keeps there
 * whether it is idle and since when, the time it was busy, the bodies it ended
 * and the gifts it began (a gift: the body of an EDT another rank gave).  The
 * words are values and carry no data of the program: they are relaxed but for
 * harms (its own comment) and gifts_begun, whose release at the begin of a gift
 * lets a reader that loads it first, with acquire, read marks no older than the
 * last gift it counts.
 *
 * A HARM is an EDT made by another rank that becomes ready while a gift runs
 * here and no idle worker is free for it.  The thread that queues the EDT
 * judges it, at that moment.
 *
 * Without a row (the run moves no EDT between ranks) every entry a thread runs
 * on its path is one test.
 */
#ifndef ARTS_EDT_STEAL_H
#define ARTS_EDT_STEAL_H

#include <stdbool.h>
#include <stdint.h>

#include "arts/defs.h"
#include "arts/edt_steal_rules.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/utils/stdatomic_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

struct arts_config_s;

/* [thread_id]; written by its thread alone, an update a load, an add and a
 * store.  The first line is what the looks and a queueing thread read.  A line
 * in between keeps the last one out of the first one's 128-byte pair, which a
 * host's adjacent-line prefetcher fetches whole: a precaution, not measured. */
struct arts_steal_row_s {
  /* The time at which a scheduler pass first found nothing; 0: not idle. */
  _Atomic(uint64_t) idle_since;
  /* arts_steal_busy_*. */
  _Atomic(uint64_t) busy;
  /* The gifts this worker began.  Added to last at a gift's begin, release;
   * a reader loads it before the marks, acquire. */
  _Atomic(uint64_t) gifts_begun;
  /* Whether the body run last, or running, is a gift. */
  _Atomic(uint32_t) last_gift;
  /* The HARMs this thread saw as it queued an EDT.  Every thread queues, so
   * the rank's HARMs are the sum over all rows, and this is the one word of a
   * progress thread's row that is ever written.  Added to with release after
   * the judgement's load of gifts_begun: a reader that loads this word with
   * acquire and gifts_begun after it reads no older a count than the judging
   * thread did. */
  _Atomic(uint64_t) harms;
  /* The bodies ended.  Off the first line, which is read far more often than
   * this is. */
  _Atomic(uint64_t) bodies ARTS_ALIGNED(128);
} ARTS_ALIGNED(128);

/* On a line of its own. */
struct arts_steal_shared_s {
  /* Whether a gift may be on this rank, begun or not: written by one thread,
   * set before it installs a gift's first EDT, read by the threads that queue
   * an EDT.  A hint for them: they read nothing through it.  That a worker
   * which begins the gift finds it set is the doing of the push that queues
   * the gift, whose release follows the set; this store's own release orders
   * only what came before it. */
  _Atomic(uint32_t) gift_open;
} ARTS_ALIGNED(64);
extern struct arts_steal_shared_s arts_steal_shared;

/* Before any runtime thread exists; the free after every other one stopped. */
void arts_steal_node_init(const struct arts_config_s *config);
void arts_steal_node_free(void);
/* On the thread, before it runs anything. */
void arts_steal_thread_init(unsigned int thread_id);

#ifdef ARTS_DEBUG_INJECTION
/* Called on the thread that is at the point, which it may hold; NULL unless a
 * test sets it, before any runtime thread exists. */
extern void (*arts_steal_row_hook)(unsigned int point);
enum {
  ARTS_STEAL_ROW_IDLE,   /* the worker's idle mark stands */
  ARTS_STEAL_ROW_MARKED, /* a gift's marks stand, gifts_begun not added to */
  ARTS_STEAL_ROW_JUDGED  /* a queueing thread has read the workers' marks, a
                            gift running and some worker idle, and goes on to
                            the deques' lengths */
};
#endif

/* What a worker's transitions write into its row, by that worker.  Never
 * inlined, so that the path of a thread without a row carries the test and none
 * of this. */
void arts_steal_row_idle(struct arts_steal_row_s *row);
void arts_steal_row_busy(struct arts_steal_row_s *row, uint8_t move);
void arts_steal_row_busy_no_body(struct arts_steal_row_s *row);

/* A scheduler pass found nothing. */
static inline void arts_steal_idle(void) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL)) {
    arts_steal_row_idle(row);
  }
}

/* A body begins.  main_edt's counts in no sum, so its worker's busy time
 * stands still under it. */
static inline void arts_steal_busy(uint8_t move) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL)) {
    arts_steal_row_busy(row, move);
  }
}

/* Idleness ends without a body: the worker makes a delivery of another
 * thread's fire. */
static inline void arts_steal_busy_no_body(void) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL)) {
    arts_steal_row_busy_no_body(row);
  }
}

/* A body ended, its completion signalled. */
static inline void arts_steal_body_ended(uint8_t move) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL) && (move & ARTS_EDT_MOVE_MAIN) == 0u) {
    atomic_store_explicit(
        &row->bodies,
        atomic_load_explicit(&row->bodies, memory_order_relaxed) + 1u,
        memory_order_relaxed);
  }
}

/* Judges an EDT of another rank just queued while a gift is open.  Never
 * inlined. */
void arts_steal_judge_harm(uint32_t worker);

/* An EDT was queued: called after the push, from copies made before it, since
 * the EDT may have run.  `worker` is the EDT's word: the number plus one, 0
 * for none. */
static inline void arts_steal_queued(uint8_t move, uint32_t worker) {
  if (ARTS_UNLIKELY(arts_thread_info.steal_row != NULL) &&
      (move & ARTS_EDT_MOVE_FROM_AWAY) != 0u &&
      atomic_load_explicit(&arts_steal_shared.gift_open,
                           memory_order_acquire) != 0u) {
    arts_steal_judge_harm(worker);
  }
}

/* Every worker of the rank into w[worker], its busy time at `now`; `bodies`
 * only where `second_line`, else left as it is.  Where the rank has rows. */
void arts_steal_look(struct arts_steal_seen_s *w, uint64_t now,
                     bool second_line);

/* One thread alone calls these two: before it installs the first EDT of a
 * gift, and at a look that finds every gift received begun and none running. */
void arts_steal_gift_opens(void);
void arts_steal_gift_closes(void);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EDT_STEAL_H */
