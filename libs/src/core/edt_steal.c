/* SPDX-License-Identifier: Apache-2.0
 *
 * EDT stealing between ranks (edt_steal.h): the threads' rows, their reader
 * and the judgement of an EDT where it is queued.
 */
#include "arts/edt_steal.h"

#include "arts.h" /* arts_get_time_stamp */
#include "arts/system/config.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"

struct arts_steal_shared_s arts_steal_shared;

#ifdef ARTS_DEBUG_INJECTION
void (*arts_steal_row_hook)(unsigned int point) = NULL;
#define STEAL_ROW_POINT(point)                                                 \
  do {                                                                         \
    if (arts_steal_row_hook != NULL) {                                         \
      arts_steal_row_hook(point);                                              \
    }                                                                          \
  } while (0)
#else
#define STEAL_ROW_POINT(point) ((void)0)
#endif

void arts_steal_node_init(const struct arts_config_s *config) {
  if (!arts_node_info.edt_steal) {
    return;
  }
  /* Zero: not idle, never busy, nothing counted. */
  arts_node_info.steal_rows = (struct arts_steal_row_s *)arts_calloc_aligned(
      config->thread_count, sizeof(struct arts_steal_row_s),
      _Alignof(struct arts_steal_row_s));
}

void arts_steal_node_free(void) {
  arts_free(arts_node_info.steal_rows);
  arts_node_info.steal_rows = NULL;
  arts_thread_info.steal_row = NULL;
}

void arts_steal_thread_init(unsigned int thread_id) {
  arts_thread_info.steal_row = arts_node_info.steal_rows != NULL
                                   ? &arts_node_info.steal_rows[thread_id]
                                   : NULL;
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_idle(struct arts_steal_row_s *row) {
  if (atomic_load_explicit(&row->idle_since, memory_order_relaxed) != 0u) {
    return;
  }
  const uint64_t now = arts_get_time_stamp();
  const uint64_t busy = atomic_load_explicit(&row->busy, memory_order_relaxed);
  if (arts_steal_busy_marked(busy)) {
    atomic_store_explicit(&row->busy, arts_steal_busy_end(busy, now),
                          memory_order_relaxed);
  }
  atomic_store_explicit(&row->idle_since, now, memory_order_relaxed);
  STEAL_ROW_POINT(ARTS_STEAL_ROW_IDLE);
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_busy(struct arts_steal_row_s *row, uint8_t move) {
  if (atomic_load_explicit(&row->idle_since, memory_order_relaxed) != 0u) {
    atomic_store_explicit(&row->idle_since, 0u, memory_order_relaxed);
  }
  const uint64_t busy = atomic_load_explicit(&row->busy, memory_order_relaxed);
  if ((move & ARTS_EDT_MOVE_MAIN) != 0u) {
    if (arts_steal_busy_marked(busy)) {
      atomic_store_explicit(&row->busy,
                            arts_steal_busy_end(busy, arts_get_time_stamp()),
                            memory_order_relaxed);
    }
    return;
  }
  if (!arts_steal_busy_marked(busy)) {
    atomic_store_explicit(&row->busy,
                          arts_steal_busy_begin(busy, arts_get_time_stamp()),
                          memory_order_relaxed);
  }
  const uint32_t given = (move & ARTS_EDT_MOVE_GIVEN) != 0u ? 1u : 0u;
  if (atomic_load_explicit(&row->last_gift, memory_order_relaxed) != given) {
    atomic_store_explicit(&row->last_gift, given, memory_order_relaxed);
  }
  if (given != 0u) {
    STEAL_ROW_POINT(ARTS_STEAL_ROW_MARKED);
    atomic_store_explicit(
        &row->gifts_begun,
        atomic_load_explicit(&row->gifts_begun, memory_order_relaxed) + 1u,
        memory_order_release);
  }
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_busy_no_body(struct arts_steal_row_s *row) {
  if (atomic_load_explicit(&row->idle_since, memory_order_relaxed) == 0u) {
    return;
  }
  atomic_store_explicit(&row->idle_since, 0u, memory_order_relaxed);
  /* An idle worker's word is unmarked. */
  atomic_store_explicit(
      &row->busy,
      arts_steal_busy_begin(
          atomic_load_explicit(&row->busy, memory_order_relaxed),
          arts_get_time_stamp()),
      memory_order_relaxed);
}

/* A worker's gifts and marks, in the one order that keeps them together: with
 * the count of a gift come its marks, or later ones. */
static void steal_read_marks(const struct arts_steal_row_s *row,
                             struct arts_steal_seen_s *seen) {
  seen->begun = atomic_load_explicit(&row->gifts_begun, memory_order_acquire);
  seen->last_gift = atomic_load_explicit(&row->last_gift, memory_order_relaxed);
  seen->idle_since =
      atomic_load_explicit(&row->idle_since, memory_order_relaxed);
}

void arts_steal_look(struct arts_steal_seen_s *w, uint64_t now,
                     bool second_line) {
  for (unsigned int i = 0; i < arts_node_info.worker_thread_count; i++) {
    const struct arts_steal_row_s *row = &arts_node_info.steal_rows[i];
    steal_read_marks(row, &w[i]);
    w[i].busy = arts_steal_busy_at(
        atomic_load_explicit(&row->busy, memory_order_relaxed), now);
    if (second_line) {
      w[i].bodies = atomic_load_explicit(&row->bodies, memory_order_relaxed);
    }
  }
}

/* An idle worker counts as free only while no EDT waits in a deque for it
 * already, so the idle workers are held against the deques' lengths, this
 * EDT's included.  They are counted again after the lengths: a worker that took
 * an EDT and began it since the first count is in the second one no more, where
 * the first would hold it against lengths that lack its EDT.
 *
 * The answer steers a count alone, never an EDT, and it is read while all of it
 * moves.  A HARM too few makes the rank ask too soon, one too many too late;
 * the second is the safe side.  Too few:
 * - a worker that has taken an EDT and not cleared its idle mark yet counts as
 *   free: some tens of ns, or as long as it is off its CPU there;
 * - so does an idle worker that an EDT which names it waits for, until that
 *   worker's next pass, since such an EDT is in no deque;
 * - a gift that begins as the marks are read may be missed;
 * - two threads that queue at the same moment may each miss the other's EDT.
 * Too many, whether or not idle workers are left:
 * - an EDT that the lengths still hold, or this one, may have been taken since,
 *   by a worker that is idle no more;
 * - a worker that goes idle, unseen, is free all the same;
 * - the marks say that a gift runs also in its epilogue, in a delivery made
 *   after it and for the first instant of the next body
 *   (arts_steal_gift_runs). */
static bool steal_queued_is_harm(uint32_t worker) {
  struct arts_steal_seen_s seen;
  if (worker != 0u) {
    steal_read_marks(&arts_node_info.steal_rows[worker - 1u], &seen);
    return arts_steal_gift_runs(&seen);
  }
  const unsigned int workers = arts_node_info.worker_thread_count;
  bool gift_runs = false;
  bool some_idle = false;
  for (unsigned int i = 0; i < workers; i++) {
    steal_read_marks(&arts_node_info.steal_rows[i], &seen);
    gift_runs = gift_runs || arts_steal_gift_runs(&seen);
    some_idle = some_idle || seen.idle_since != 0u;
  }
  if (!gift_runs || !some_idle) {
    return gift_runs;
  }
  STEAL_ROW_POINT(ARTS_STEAL_ROW_JUDGED);
  /* The lengths' loads acquire, so the marks below are read after them. */
  uint64_t waiting = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    waiting += arts_deque_length(arts_node_info.deque[t]);
  }
  uint64_t idle = 0;
  for (unsigned int i = 0; i < workers; i++) {
    steal_read_marks(&arts_node_info.steal_rows[i], &seen);
    idle += seen.idle_since != 0u ? 1u : 0u;
  }
  return idle < waiting;
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_judge_harm(uint32_t worker) {
  if (steal_queued_is_harm(worker)) {
    struct arts_steal_row_s *row = arts_thread_info.steal_row;
    atomic_store_explicit(
        &row->harms,
        atomic_load_explicit(&row->harms, memory_order_relaxed) + 1u,
        memory_order_release);
  }
}

void arts_steal_gift_opens(void) {
  atomic_store_explicit(&arts_steal_shared.gift_open, 1u, memory_order_release);
}

void arts_steal_gift_closes(void) {
  /* Publishes nothing: a thread that still reads it set judges one EDT more. */
  atomic_store_explicit(&arts_steal_shared.gift_open, 0u, memory_order_relaxed);
}
