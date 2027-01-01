/* SPDX-License-Identifier: Apache-2.0
 *
 * EDT stealing between ranks (edt_steal.h): the threads' rows, their reader,
 * the judgement of an EDT where it is queued, and the named thread's work.
 */
#include "arts/edt_steal.h"

#include <assert.h>
#include <math.h>
#include <string.h>

#include "arts.h" /* arts_get_time_stamp */
#include "arts/coherence/move.h"
#include "arts/counter/Preamble.h"
#include "arts/counter/counter.h"
#include "arts/edt.h"
#include "arts/idle_cause.h"
#include "arts/system/config.h"
#include "arts/system/print.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"
#include "arts/utils/mpsc.h"
#include "arts/utils/random.h"

struct arts_steal_shared_s arts_steal_shared;

/* A message as it arrived. */
struct steal_node_s {
  arts_lf_link_t link; /* first */
  uint64_t arrived_ns;
  uint64_t packet[]; /* the whole message, 8-aligned */
};

/* What the counters add for a gift as it leaves, besides what it carries. */
#define STEAL_TALLIED                                                          \
  (ENABLE_NUM_EDT_STEAL_GIVEN || ENABLE_TIME_EDT_STEAL_EXPECT_STAY ||          \
   ENABLE_TIME_EDT_STEAL_EXPECT_MOVE)
struct steal_tally_s {
  uint64_t edts;
  uint64_t stay_ns; /* what each was expected to wait here, summed, */
  uint64_t move_ns; /* and what its move was expected to take */
};

#ifdef ARTS_DEBUG_INJECTION
/* The EDTs of a gift, for the step that says they left. */
struct steal_gift_s {
  unsigned int edts;
  arts_guid_t edt[ARTS_MOVE_EDTS_MAX];
};
#endif

/* The named thread's own, but for the list, which every progress thread pushes
 * to: a push's release carries the node to the pop. */
static struct {
  arts_mpsc_t list;
  bool begun;   /* the first step was made */
  bool ask_out; /* an ask of this rank has no answer yet: a NONE, or the GIVE,
                   before which an OFFER may come */
  /* The key, constant from the init on. */
  unsigned int wait_factor;
  /* What the looks at the workers made. */
  uint64_t looked_ns;             /* the last look; 0: none yet */
  uint64_t second_ns;             /* the last one that read the second line */
  struct arts_steal_seen_s *seen; /* [worker] */
  struct arts_steal_long_at_s *long_at; /* [worker] */
  struct arts_steal_judged_s *judged;   /* [worker] */
  struct arts_steal_again_s *again;     /* [worker] */
  struct arts_steal_long_s long_body;
  struct arts_steal_mean_s mean;
  unsigned int running; /* the workers in a body as the mean was summed */
  struct arts_steal_patience_s patience;
  /* The asks. */
  struct arts_steal_turn_s turn;
  uint64_t asked_ns;
  bool ask_counts;   /* a NONE to the ask out counts towards a pause */
  bool offer_in;     /* the ask out is answered already, by an OFFER */
  uint64_t *trip_ns; /* [rank]: the shortest an answer took; 0: none came */
  uint64_t gift_ns;  /* when the last gift came; 0: none did */
  uint32_t asked_tick; /* of the last ask */
  /* Of moves without blocks, and with some. */
  bool refused[2];           /* an EDT stayed since the last gift, by what an
                                ask said of its move */
  uint64_t ready_from_ns[2]; /* the last probe that cleared the times before
                                it; 0: none did */
  struct {
    bool asked;             /* the ask out may bring one */
    unsigned int victim;    /* of that ask */
    uint64_t refused_ns[2]; /* the readings then that it is to check; 0: none */
    uint64_t out_ns; /* when it came; 0: none is here that is not ready */
  } probe;
  struct arts_steal_last_s answers; /* the last ones of any rank */
  uint64_t received;                /* the EDTs given to this rank */
  bool open; /* what this thread last stored in gift_open */
  /* The answers. */
  unsigned int cursor;          /* the deque that is looked at next */
  struct arts_steal_end_s *end; /* [thread]: its deque's old end */
  struct arts_steal_last_s stays;
  uint64_t ends_ns; /* the last look at them */
#if STEAL_TALLIED
  struct steal_tally_s *tally; /* [rank]: of the same gift as `gift` */
#endif
#ifdef ARTS_DEBUG_INJECTION
  struct steal_gift_s *gift; /* [rank]: the last one for it, offered or given */
#endif
} steal;

/* A look at the marks, and one that also reads each worker's bodies. */
#define STEAL_LOOK_NS 5000u
#define STEAL_SECOND_NS 32000u
/* A look at the deques' old ends. */
#define STEAL_ENDS_NS 20000u

/* The threads' tables of kinds, which the rows point into, and the named
 * thread's own reader of them.  Both constant from the init on. */
static struct arts_steal_kind_table_s *steal_kind_tables;
static struct arts_steal_kinds_s *steal_kinds;

/* The time a scan's counts are used again, in scans. */
#define STEAL_SCAN_REST 16u
/* A scan that took longer stood still. */
#define STEAL_SCAN_MOST_NS 1000000u
/* What grew by this part of the pool's time weighs. */
#define STEAL_POOL_PART 8.0

#ifdef ARTS_DEBUG_INJECTION
void (*arts_steal_row_hook)(unsigned int point) = NULL;
#define STEAL_ROW_POINT(point)                                                 \
  do {                                                                         \
    if (arts_steal_row_hook != NULL) {                                         \
      arts_steal_row_hook(point);                                              \
    }                                                                          \
  } while (0)

void (*arts_steal_step_hook)(unsigned int step, arts_guid_t edt,
                             uint64_t value) = NULL;
bool (*arts_steal_ask_hook)(unsigned int *victim, unsigned int *want) = NULL;
struct arts_steal_forced_s arts_steal_forced;
#define STEAL_STEP(step, edt, value)                                           \
  do {                                                                         \
    if (arts_steal_step_hook != NULL) {                                        \
      arts_steal_step_hook(ARTS_STEAL_STEP_##step, (edt), (value));            \
    }                                                                          \
  } while (0)
#else
#define STEAL_ROW_POINT(point) ((void)0)
#define STEAL_STEP(step, edt, value) ((void)0)
#endif

void arts_steal_node_init(const struct arts_config_s *config) {
  if (!arts_node_info.edt_steal) {
    return;
  }
  /* Zero: not idle, never busy, nothing counted. */
  arts_node_info.steal_rows = (struct arts_steal_row_s *)arts_calloc_aligned(
      config->thread_count, sizeof(struct arts_steal_row_s),
      _Alignof(struct arts_steal_row_s));
  steal_kind_tables = (struct arts_steal_kind_table_s *)arts_calloc_aligned(
      config->thread_count, sizeof(struct arts_steal_kind_table_s),
      _Alignof(struct arts_steal_kind_table_s));
  for (unsigned int t = 0; t < config->thread_count; t++) {
    arts_node_info.steal_rows[t].kinds = &steal_kind_tables[t];
  }
  steal_kinds =
      (struct arts_steal_kinds_s *)arts_calloc(1, sizeof(*steal_kinds));
  const unsigned int workers = arts_node_info.worker_thread_count;
  steal.seen =
      (struct arts_steal_seen_s *)arts_calloc(workers, sizeof(*steal.seen));
  steal.long_at = (struct arts_steal_long_at_s *)arts_calloc(
      workers, sizeof(*steal.long_at));
  steal.judged =
      (struct arts_steal_judged_s *)arts_calloc(workers, sizeof(*steal.judged));
  steal.again =
      (struct arts_steal_again_s *)arts_calloc(workers, sizeof(*steal.again));
  steal.trip_ns =
      (uint64_t *)arts_calloc(arts_global_rank_count, sizeof(uint64_t));
#if STEAL_TALLIED
  steal.tally = (struct steal_tally_s *)arts_calloc(arts_global_rank_count,
                                                    sizeof(*steal.tally));
#endif
#ifdef ARTS_DEBUG_INJECTION
  steal.gift = (struct steal_gift_s *)arts_calloc(arts_global_rank_count,
                                                  sizeof(*steal.gift));
#endif
  steal.end = (struct arts_steal_end_s *)arts_calloc(config->thread_count,
                                                     sizeof(*steal.end));
  steal.wait_factor = config->edt_steal_wait_factor;
  steal.patience.level = config->edt_steal_patience;
  steal.patience.adapts = config->edt_steal_patience != 0u;
  arts_mpsc_init(&steal.list);
}

void arts_steal_node_free(void) {
  arts_free(arts_node_info.steal_rows);
  arts_node_info.steal_rows = NULL;
  arts_free(steal_kind_tables);
  steal_kind_tables = NULL;
  arts_free(steal_kinds);
  steal_kinds = NULL;
  arts_free(steal.seen);
  arts_free(steal.long_at);
  arts_free(steal.judged);
  arts_free(steal.again);
  arts_free(steal.trip_ns);
#if STEAL_TALLIED
  arts_free(steal.tally);
#endif
#ifdef ARTS_DEBUG_INJECTION
  arts_free(steal.gift);
#endif
  arts_free(steal.end);
  arts_thread_info.steal_row = NULL;
}

void arts_steal_thread_init(unsigned int thread_id) {
  arts_thread_info.steal_row = arts_node_info.steal_rows != NULL
                                   ? &arts_node_info.steal_rows[thread_id]
                                   : NULL;
}

static void steal_kind_used(struct arts_steal_kind_table_s *t, uint32_t id) {
  const uint32_t block = id / ARTS_STEAL_KIND_BLOCK;
  const uint64_t bit = (uint64_t)1 << (block % 64u);
  const uint64_t bits =
      atomic_load_explicit(&t->blocks[block / 64u], memory_order_relaxed);
  if ((bits & bit) == 0u) {
    atomic_store_explicit(&t->blocks[block / 64u], bits | bit,
                          memory_order_relaxed);
  }
}

/* The one place that writes `queued`; `delta` modulo 2^32. */
static void steal_kind_add(struct arts_steal_kind_table_s *t, uint32_t id,
                           uint32_t delta) {
  steal_kind_used(t, id);
  atomic_store_explicit(
      &t->queued[id],
      atomic_load_explicit(&t->queued[id], memory_order_relaxed) + delta,
      memory_order_relaxed);
}

uint8_t arts_steal_note(const struct arts_edt_s *edt) {
  if ((edt->move & (ARTS_EDT_MOVE_PINNED | ARTS_EDT_MOVE_GIVEN)) != 0u ||
      edt->depc > ARTS_EDT_GIFT_SLOTS_MAX) {
    return 0u;
  }
  if (!arts_move_holds(edt)) {
    return ARTS_STEAL_NOTE_LEAVES;
  }
  return ARTS_MOVE_BLOCKS_STAY
             ? 0u
             : (uint8_t)(ARTS_STEAL_NOTE_LEAVES | ARTS_STEAL_NOTE_BLOCKS);
}

/* Above the tick of a probe's ask. */
#define STEAL_PROBE_OUT ((uint64_t)1 << 32)

void arts_steal_ready(const struct arts_edt_s *edt) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  const unsigned int blocks = arts_move_holds(edt) ? 1u : 0u;
  const uint64_t now = arts_get_time_stamp();
  const uint32_t took = (uint32_t)(now / ARTS_STEAL_TICK_NS) - edt->asked;
  const unsigned int at =
      (blocks * ARTS_STEAL_LAST) + (row->readied[blocks]++ % ARTS_STEAL_LAST);
  atomic_store_explicit(&row->ready[at], arts_steal_ready_word(now, took),
                        memory_order_relaxed);
  if (atomic_load_explicit(&arts_steal_shared.probe, memory_order_relaxed) ==
      (STEAL_PROBE_OUT | edt->asked)) {
    atomic_store_explicit(&arts_steal_shared.probe_took,
                          ((uint64_t)took << 2) | (blocks << 1) | 1u,
                          memory_order_release);
  }
}

void arts_steal_kind_gone(uint32_t id) {
  if (arts_steal_kind_kept(id)) {
    steal_kind_add(arts_thread_info.steal_row->kinds, id, UINT32_MAX);
  }
}

void arts_steal_kind_returns(uint32_t id) {
  if (arts_steal_kind_kept(id)) {
    steal_kind_add(arts_thread_info.steal_row->kinds, id, 1u);
    /* The last scan's counts, which the EDT may have left, serve no more. */
    steal_kinds->scanned_at = 0u;
  }
}

static void steal_kind_runs(struct arts_steal_kind_table_s *t, uint32_t id) {
  if (atomic_load_explicit(&t->running, memory_order_relaxed) != id) {
    atomic_store_explicit(&t->running, id, memory_order_relaxed);
  }
}

static void steal_kind_begins(struct arts_steal_kind_table_s *t,
                              const struct arts_edt_s *edt) {
  const uint32_t id =
      edt->edt_type == ARTS_EDT_CPU && arts_steal_kind_kept(edt->id) ? edt->id
                                                                     : 0u;
  steal_kind_runs(t, id);
  if (id == 0u) {
    if (t->begun_at != 0u) {
      t->begun_at = 0u;
    }
    return;
  }
  if (edt->worker == 0u) {
    steal_kind_add(t, id, UINT32_MAX);
  } else {
    /* It was on no deque; its end writes the kind's sums. */
    steal_kind_used(t, id);
  }
  struct arts_steal_kind_row_s *kind = &t->kind[id];
  const bool times = arts_steal_kind_times(
      kind->begun++, atomic_load_explicit(&kind->timed, memory_order_relaxed),
      atomic_load_explicit(&kind->time, memory_order_relaxed));
  t->begun_at = times ? arts_get_time_stamp() : 0u;
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_kind_ended(struct arts_steal_row_s *row, uint32_t id) {
  const uint64_t begun = row->kinds->begun_at;
  if (begun == 0u) {
    return;
  }
  const uint64_t now = arts_get_time_stamp();
  const uint64_t took = now > begun ? now - begun : 0u;
  struct arts_steal_kind_row_s *kind = &row->kinds->kind[id];
  atomic_store_explicit(
      &kind->timed,
      atomic_load_explicit(&kind->timed, memory_order_relaxed) + 1u,
      memory_order_relaxed);
  atomic_store_explicit(
      &kind->squares,
      atomic_load_explicit(&kind->squares, memory_order_relaxed) +
          ((double)took * (double)took),
      memory_order_relaxed);
  atomic_store_explicit(
      &kind->time,
      atomic_load_explicit(&kind->time, memory_order_relaxed) + took,
      memory_order_release);
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_idle(struct arts_steal_row_s *row) {
  if (atomic_load_explicit(&row->idle_since, memory_order_relaxed) != 0u) {
    return;
  }
  row->plain = false;
  const uint64_t now = arts_get_time_stamp();
  const uint64_t busy = atomic_load_explicit(&row->busy, memory_order_relaxed);
  if (arts_steal_busy_marked(busy)) {
    atomic_store_explicit(&row->busy, arts_steal_busy_end(busy, now),
                          memory_order_relaxed);
  }
  steal_kind_runs(row->kinds, 0u);
  atomic_store_explicit(&row->idle_since, now, memory_order_release);
  STEAL_ROW_POINT(ARTS_STEAL_ROW_IDLE);
}

ARTS_ATTRIBUTE(__noinline__)
void arts_steal_row_busy(struct arts_steal_row_s *row,
                         const struct arts_edt_s *edt) {
  const uint8_t move = edt->move;
  const uint32_t given = (move & ARTS_EDT_MOVE_GIVEN) != 0u ? 1u : 0u;
  row->plain = arts_steal_plain(edt);
  uint64_t gifts = 0;
  if (given != 0u) {
    gifts = atomic_load_explicit(&row->gifts_begun, memory_order_relaxed) + 1u;
    atomic_store_explicit(&row->gift_number, gifts, memory_order_relaxed);
  }
  if (atomic_load_explicit(&row->idle_since, memory_order_relaxed) != 0u) {
    atomic_store_explicit(&row->idle_since, 0u, memory_order_release);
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
  if (atomic_load_explicit(&row->last_gift, memory_order_relaxed) != given) {
    atomic_store_explicit(&row->last_gift, given, memory_order_release);
  }
  if (given != 0u) {
    STEAL_ROW_POINT(ARTS_STEAL_ROW_MARKED);
    atomic_store_explicit(&row->gifts_begun, gifts, memory_order_release);
  }
  steal_kind_begins(row->kinds, edt);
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
 * the count of a gift come its marks, or later ones; with an idle mark the body
 * it stands after, or a later one; and the number last, so that it is of no
 * gift before the one the marks are of. */
static void steal_read_marks(const struct arts_steal_row_s *row,
                             struct arts_steal_seen_s *seen) {
  seen->begun = atomic_load_explicit(&row->gifts_begun, memory_order_acquire);
  seen->idle_since =
      atomic_load_explicit(&row->idle_since, memory_order_acquire);
  seen->last_gift = atomic_load_explicit(&row->last_gift, memory_order_acquire);
  seen->number = atomic_load_explicit(&row->gift_number, memory_order_relaxed);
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

#define STEAL_NO_BLOCK UINT32_MAX

/* The lowest block of `bits`, which it leaves; STEAL_NO_BLOCK: none. */
static uint32_t steal_next_block(uint64_t bits[ARTS_STEAL_KIND_WORDS]) {
  for (uint32_t w = 0; w < ARTS_STEAL_KIND_WORDS; w++) {
    if (bits[w] != 0u) {
      const uint32_t b = (uint32_t)__builtin_ctzll(bits[w]);
      bits[w] &= bits[w] - 1u;
      return (w * 64u) + b;
    }
  }
  return STEAL_NO_BLOCK;
}

static bool steal_any_block(const uint64_t bits[ARTS_STEAL_KIND_WORDS]) {
  uint64_t any = 0;
  for (uint32_t w = 0; w < ARTS_STEAL_KIND_WORDS; w++) {
    any |= bits[w];
  }
  return any != 0u;
}

/* The kinds of a reader's used blocks, one after another. */
struct steal_walk_s {
  uint64_t left[ARTS_STEAL_KIND_WORDS]; /* the blocks after this one */
  uint32_t id;
  uint32_t more; /* ids after `id` in its block */
};

static struct steal_walk_s steal_walk(const struct arts_steal_kinds_s *k) {
  struct steal_walk_s w = {.id = 0u, .more = 0u};
  memcpy(w.left, k->used, sizeof(w.left));
  return w;
}

/* The next id; 0: none is left. */
static uint32_t steal_walk_next(struct steal_walk_s *w) {
  if (w->more == 0u) {
    const uint32_t block = steal_next_block(w->left);
    if (block == STEAL_NO_BLOCK) {
      return 0u;
    }
    w->id = block * ARTS_STEAL_KIND_BLOCK;
    w->more = ARTS_STEAL_KIND_BLOCK - 1u;
    if (w->id != 0u) {
      return w->id;
    }
  }
  w->more--;
  return ++w->id;
}

/* A thread's used blocks into `bits`, and into `used`.  Whether it has any. */
static bool steal_read_blocks(struct arts_steal_kinds_s *k, unsigned int thread,
                              uint64_t bits[ARTS_STEAL_KIND_WORDS]) {
  for (uint32_t w = 0; w < ARTS_STEAL_KIND_WORDS; w++) {
    bits[w] = atomic_load_explicit(&steal_kind_tables[thread].blocks[w],
                                   memory_order_relaxed);
    k->used[w] |= bits[w];
  }
  return steal_any_block(bits);
}

/* The threads are read one after another while they queue and take, so a kind's
 * sum may lack a push whose taking it has: below 0 it is 0. */
static void steal_kinds_scan(struct arts_steal_kinds_s *k) {
  const uint64_t begin = arts_get_time_stamp();
  const uint64_t took =
      k->scan_ns < STEAL_SCAN_MOST_NS ? k->scan_ns : STEAL_SCAN_MOST_NS;
  if (k->scanned_at != 0u && begin - k->scanned_at < STEAL_SCAN_REST * took) {
    return;
  }
  /* A kind outside `used` has no count. */
  struct steal_walk_s old = steal_walk(k);
  for (uint32_t id = steal_walk_next(&old); id != 0u;
       id = steal_walk_next(&old)) {
    k->count[id] = 0u;
  }
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    const struct arts_steal_kind_table_s *table = &steal_kind_tables[t];
    uint64_t bits[ARTS_STEAL_KIND_WORDS];
    (void)steal_read_blocks(k, t, bits);
    for (uint32_t b = steal_next_block(bits); b != STEAL_NO_BLOCK;
         b = steal_next_block(bits)) {
      const uint32_t first = b * ARTS_STEAL_KIND_BLOCK;
      for (uint32_t id = first; id < first + ARTS_STEAL_KIND_BLOCK; id++) {
        k->count[id] +=
            atomic_load_explicit(&table->queued[id], memory_order_relaxed);
      }
    }
  }
  struct steal_walk_s all = steal_walk(k);
  for (uint32_t id = steal_walk_next(&all); id != 0u;
       id = steal_walk_next(&all)) {
    if ((int32_t)k->count[id] < 0) {
      k->count[id] = 0u;
    }
  }
  k->scanned_at = begin;
  k->scan_ns = arts_get_time_stamp() - begin;
}

static bool steal_in_pool(const struct arts_steal_kind_s *kind) {
  return kind->timed_seen != 0u && arts_steal_kind_few(kind);
}

/* Whether an EDT of the pool is queued here, or one runs that will be of it
 * when it ends, the first of its kind included.  One that names a worker is in
 * no count, and one just taken may be in neither. */
static bool steal_pool_waits(struct arts_steal_kinds_s *k) {
  steal_kinds_scan(k);
  struct steal_walk_s w = steal_walk(k);
  for (uint32_t id = steal_walk_next(&w); id != 0u; id = steal_walk_next(&w)) {
    if (k->count[id] != 0u && steal_in_pool(&k->kind[id])) {
      return true;
    }
  }
  for (unsigned int i = 0; i < arts_node_info.worker_thread_count; i++) {
    const uint32_t id = atomic_load_explicit(&steal_kind_tables[i].running,
                                             memory_order_relaxed);
    if (id != 0u && arts_steal_kind_few(&k->kind[id])) {
      return true;
    }
  }
  return false;
}

/* `ever`, `time` and `squares`: of the pool as the sweep leaves it. */
static void steal_judge_pool(struct arts_steal_kinds_s *k,
                             struct arts_steal_long_s *l, bool grew,
                             double ever, double time, double squares) {
  if (k->pool == ARTS_STEAL_POOL_IN) {
    /* At two sweeps one after the other: a body that ended after its block was
     * read is in the sums of the next one alone. */
    const bool may =
        arts_steal_pool_departs(l, ever, time, squares, k->quiet) &&
        !steal_pool_waits(k);
    if (may && k->may_leave) {
      arts_steal_long_less(l, time, squares);
      k->out_time = time;
      k->out_squares = squares;
      k->pool = ARTS_STEAL_POOL_OUT;
    }
    k->may_leave = may;
  } else if (k->pool == ARTS_STEAL_POOL_OUT && grew) {
    arts_steal_long_more(l, k->out_time, k->out_squares);
    k->pool = ARTS_STEAL_POOL_DONE;
  }
}

static void steal_sweep_ends(struct arts_steal_kinds_s *k,
                             struct arts_steal_long_s *l, uint64_t busy_total) {
  const double kept = ldexp(1.0, -(int)k->halvings);
  k->halvings = 0u;
  k->out_time *= kept;
  k->out_squares *= kept;
  double ever = 0.0;
  double time = 0.0;
  double squares = 0.0;
  double most = 0.0; /* the largest growth of a kind not known until now */
  struct steal_walk_s w = steal_walk(k);
  for (uint32_t id = steal_walk_next(&w); id != 0u; id = steal_walk_next(&w)) {
    struct arts_steal_kind_s *kind = &k->kind[id];
    const struct arts_steal_kind_s was = *kind;
    arts_steal_kind_look(kind, k->sum[id].timed, k->sum[id].time,
                         k->sum[id].squares);
    memset(&k->sum[id], 0, sizeof(k->sum[id]));
    if (!arts_steal_kind_few(&was)) {
      continue;
    }
    const double grown = (double)(kind->time_seen - was.time_seen);
    most = grown > most ? grown : most;
    if (!arts_steal_kind_few(kind)) {
      memset(&k->part[id], 0, sizeof(k->part[id]));
      continue;
    }
    /* A halving may have come before this growth: too little then leaves the
     * long body's sums, never too much. */
    k->part[id].time = (k->part[id].time + grown) * kept;
    k->part[id].squares =
        (k->part[id].squares + (kind->squares_seen - was.squares_seen)) * kept;
    ever += (double)kind->time_seen;
    time += k->part[id].time;
    squares += k->part[id].squares;
  }
  const bool grew = most > 0.0 && most >= ever / STEAL_POOL_PART;
  if (busy_total > k->busy_seen) {
    k->quiet += (double)(busy_total - k->busy_seen);
    k->busy_seen = busy_total;
  }
  if (grew) {
    k->quiet = 0.0;
  }
  steal_judge_pool(k, l, grew, ever, time, squares);
#ifdef ARTS_DEBUG_INJECTION
  k->sweeps++;
#endif
}

/* Whether a block is left to this sweep, in `bits`: of `worker`, or of the
 * next one that has used any. */
static bool steal_sweep_goes_on(struct arts_steal_kinds_s *k) {
  while (!steal_any_block(k->bits)) {
    if (++k->worker >= arts_node_info.worker_thread_count) {
      return false;
    }
    (void)steal_read_blocks(k, k->worker, k->bits);
  }
  return true;
}

void arts_steal_kinds_look(struct arts_steal_kinds_s *k,
                           struct arts_steal_long_s *l, uint64_t busy_total,
                           bool halved) {
  k->halvings += halved ? 1u : 0u;
  if (!steal_any_block(k->bits)) {
    /* Only between two sweeps. */
    k->worker = 0u;
    (void)steal_read_blocks(k, 0u, k->bits);
  }
  if (steal_sweep_goes_on(k)) {
    const struct arts_steal_kind_table_s *table = &steal_kind_tables[k->worker];
    const uint32_t first = steal_next_block(k->bits) * ARTS_STEAL_KIND_BLOCK;
    for (uint32_t id = first; id < first + ARTS_STEAL_KIND_BLOCK; id++) {
      const struct arts_steal_kind_row_s *kind = &table->kind[id];
      k->sum[id].time +=
          atomic_load_explicit(&kind->time, memory_order_acquire);
      k->sum[id].timed +=
          atomic_load_explicit(&kind->timed, memory_order_relaxed);
      k->sum[id].squares +=
          atomic_load_explicit(&kind->squares, memory_order_relaxed);
    }
    if (steal_sweep_goes_on(k)) {
      return;
    }
  }
  steal_sweep_ends(k, l, busy_total);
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
void arts_steal_row_queued(uint8_t move, uint32_t worker, uint32_t id) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (worker == 0u && arts_steal_kind_kept(id)) {
    steal_kind_add(row->kinds, id, 1u);
  }
  if ((move & ARTS_EDT_MOVE_FROM_AWAY) != 0u &&
      atomic_load_explicit(&arts_steal_shared.gift_open,
                           memory_order_acquire) != 0u) {
    atomic_store_explicit(&row->walking, 1u, memory_order_relaxed);
    /* Before the marks: with the named thread's fence (steal_walking). */
    atomic_thread_fence(memory_order_seq_cst);
    if (steal_queued_is_harm(worker)) {
      STEAL_ROW_POINT(ARTS_STEAL_ROW_HARM);
      atomic_store_explicit(
          &row->harms,
          atomic_load_explicit(&row->harms, memory_order_relaxed) + 1u,
          memory_order_release);
    }
    atomic_store_explicit(&row->walking, 0u, memory_order_release);
  }
}

void arts_steal_gift_opens(void) {
  atomic_store_explicit(&arts_steal_shared.gift_open, 1u, memory_order_release);
}

void arts_steal_gift_closes(void) {
  /* Publishes nothing: a thread that still reads it set judges one EDT more. */
  atomic_store_explicit(&arts_steal_shared.gift_open, 0u, memory_order_relaxed);
}

void arts_steal_receive(const struct arts_msg_header_s *packet) {
  if (!arts_node_info.edt_steal) {
    ARTS_ERROR("edt_steal differs between ranks: rank %u moves EDTs between "
               "ranks and rank %u does not",
               packet->rank, arts_global_rank_id);
  }
  const uint64_t now = arts_get_time_stamp();
  struct steal_node_s *n =
      (struct steal_node_s *)arts_malloc(sizeof(*n) + packet->size);
  n->arrived_ns = now;
  memcpy(n->packet, packet, packet->size);
  arts_mpsc_push(&steal.list, &n->link);
  STEAL_STEP(LISTED, NULL_GUID, packet->message_type);
}

/* 0: unknown. */
static uint64_t steal_mean_ns(void) {
#ifdef ARTS_DEBUG_INJECTION
  if (arts_steal_forced.mean_ns != 0u) {
    return arts_steal_forced.mean_ns;
  }
#endif
  return arts_steal_mean_ns(&steal.mean, steal.running,
                            arts_node_info.worker_thread_count);
}

/* ---- the giver ---- */

/* What an ask is judged by, read as it is taken. */
struct steal_ask_s {
  struct arts_steal_terms_s terms;
  uint32_t short_of; /* what NONE says of the EDT not worth its move */
  unsigned int most; /* the most EDTs that go */
  bool none_idle;    /* of this rank's workers */
  uint64_t now;
};

/* The EDTs in the rank's deques, no more than there are. */
static uint64_t steal_queued(void) {
  uint64_t queued = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    queued += arts_deque_length_least(arts_node_info.deque[t]);
  }
  return queued;
}

/* The giver's counters, each on the named thread's row.  A gift is counted once
 * GIVE has left, so that an offer the asker refused is in none of them but that
 * of its NONE; and before the steps that say so.  What it carries is counted
 * where that is sent (arts/coherence/move.h). */

#if STEAL_TALLIED
static struct steal_tally_s steal_tally; /* of the gift being filled */
static struct steal_tally_s steal_worth; /* of the EDT judged last */
#endif

/* An EDT is worth its move, by these two times. */
static void steal_count_worth(uint64_t stay_ns, uint64_t move_ns) {
#if STEAL_TALLIED
  steal_worth.stay_ns = stay_ns;
  steal_worth.move_ns = move_ns;
#else
  (void)stay_ns;
  (void)move_ns;
#endif
}

/* It is in the gift. */
static void steal_count_joins(void) {
#if STEAL_TALLIED
  steal_tally.edts++;
  steal_tally.stay_ns += steal_worth.stay_ns;
  steal_tally.move_ns += steal_worth.move_ns;
#endif
}

static void steal_count_filled(unsigned int taker) {
#if STEAL_TALLIED
  steal.tally[taker] = steal_tally;
  memset(&steal_tally, 0, sizeof(steal_tally));
#else
  (void)taker;
#endif
}

static void steal_count_gave(unsigned int taker) {
  (void)taker;
  INCREMENT_NUM_EDT_STEAL_GIFT_BY(1);
  INCREMENT_NUM_EDT_STEAL_GIVEN_BY(steal.tally[taker].edts);
  INCREMENT_TIME_EDT_STEAL_EXPECT_STAY_BY(steal.tally[taker].stay_ns);
  INCREMENT_TIME_EDT_STEAL_EXPECT_MOVE_BY(steal.tally[taker].move_ns);
}

static void steal_count_none(uint64_t why) {
  switch (why) {
  case ARTS_STEAL_NONE_EMPTY:
    INCREMENT_NUM_EDT_STEAL_NONE_EMPTY_BY(1);
    break;
  case ARTS_STEAL_NONE_HELD:
    INCREMENT_NUM_EDT_STEAL_NONE_HELD_BY(1);
    break;
  case ARTS_STEAL_NONE_SHORT:
    INCREMENT_NUM_EDT_STEAL_NONE_SHORT_BY(1);
    break;
  case ARTS_STEAL_NONE_MOVE:
    INCREMENT_NUM_EDT_STEAL_NONE_UNMEASURED_BY(1);
    break;
  default:
    assert(false && "a NONE for a reason that no counter has");
    break;
  }
}

/* How long the EDT at place `at`, the old end of the cursor's deque, still
 * stays in it.  An idle worker would take it now. */
static uint64_t steal_stay_ns(const struct steal_ask_s *a, uint64_t at) {
#ifdef ARTS_DEBUG_INJECTION
  if (arts_steal_forced.stay_ns != 0u) {
    return arts_steal_forced.stay_ns;
  }
#endif
  return a->none_idle ? arts_steal_end_stay_ns(&steal.end[steal.cursor],
                                               &steal.stays, at, a->now)
                      : 0u;
}

static bool steal_none(enum arts_steal_none_e *none,
                       enum arts_steal_none_e why) {
  *none = why;
  return false;
}

/* The terms of an ask.  False: it gets a NONE with no deque touched, and *none
 * says why. */
static bool steal_terms(struct steal_ask_s *a,
                        const struct arts_msg_edt_steal_ask_packet_s *ask,
                        enum arts_steal_none_e *none) {
  assert(ask->want != 0u && "an ask for nothing");
  a->now = arts_get_time_stamp();
  const uint64_t queued = steal_queued();
  if (queued == 0u) {
    return steal_none(none, ARTS_STEAL_NONE_EMPTY);
  }
  a->terms.want = ask->want;
  a->terms.factor = steal.wait_factor;
  a->terms.move_ns[0] = ask->move_ns[0];
  a->terms.move_ns[1] = ask->move_ns[1];
  if (a->terms.move_ns[0] == 0u || a->terms.move_ns[1] == 0u) {
    return steal_none(none, ARTS_STEAL_NONE_MOVE);
  }
  const uint64_t body = steal_mean_ns();
  a->terms.body_ns = body != 0u ? body : UINT64_MAX;
  a->most = ask->alone != 0u ? 1u : arts_steal_most(queued, ARTS_MOVE_EDTS_MAX);
  arts_steal_look(steal.seen, a->now, false);
  a->none_idle = true;
  for (unsigned int i = 0; i < arts_node_info.worker_thread_count; i++) {
    a->none_idle = a->none_idle && steal.seen[i].idle_since == 0u;
  }
  return true;
}

/* The EDT stays: back in a deque before anything else is done, in this thread's
 * own, the one it may push to.  With the note 0 it is not taken for a gift
 * again, though its reason may have been of this moment alone, a block that
 * another EDT holds too: each later ask would take it once more, and lay it
 * behind the EDTs that came after it. */
static void steal_put_back(struct arts_edt_s *edt, uint8_t note) {
#ifdef ARTS_DEBUG_INJECTION
  /* After the push the EDT may have run. */
  const arts_guid_t guid = edt->guid;
#endif
  arts_deque_push_front_noted(arts_thread_info.my_deque, edt, note);
  STEAL_STEP(PUT_BACK, guid, note);
}

/* What is left of a gift's bounds. */
struct steal_room_s {
  uint64_t message;
  uint64_t bytes;
  unsigned int blocks;
};
static const struct steal_room_s steal_room_all = {
    .message =
        ARTS_NET_MSG_MAX - sizeof(struct arts_msg_edt_steal_give_packet_s),
    .bytes = ARTS_MOVE_BYTES_MAX,
    .blocks = ARTS_MOVE_BLOCKS_MAX};

/* Whether the EDT may go, and in this gift. */
static bool steal_may_go(const struct arts_edt_s *edt,
                         const struct steal_room_s *room) {
  return arts_move_may_go(edt, room->message) &&
         arts_move_block_bytes(edt) <= room->bytes &&
         arts_move_blocks(edt) <= room->blocks;
}

/* A closed EDT is in the gift: out of the deques, and so of their counts. */
static void steal_joined(const struct arts_edt_s *edt,
                         struct steal_room_s *room) {
  room->message -= arts_move_message_bytes(edt);
  room->bytes -= arts_move_block_bytes(edt);
  room->blocks -= arts_move_blocks(edt);
  arts_steal_kind_gone(edt->id);
}

/* GIVE has left. */
static void steal_gave(unsigned int taker) {
  steal_count_gave(taker);
#ifdef ARTS_DEBUG_INJECTION
  const struct steal_gift_s *gift = &steal.gift[taker];
  for (unsigned int i = 0; i < gift->edts; i++) {
    STEAL_STEP(GIVEN, gift->edt[i], 0u);
  }
#else
  (void)taker;
#endif
}

static void steal_send_gift(unsigned int taker, struct arts_edt_s *const *edts,
                            unsigned int n) {
  steal_count_filled(taker);
#ifdef ARTS_DEBUG_INJECTION
  struct steal_gift_s *gift = &steal.gift[taker];
  gift->edts = n;
  for (unsigned int i = 0; i < n; i++) {
    gift->edt[i] = edts[i]->guid;
  }
#endif
  if (arts_move_send(taker, edts, n)) {
    steal_gave(taker);
  }
}

static void steal_answer_none(unsigned int asker, uint64_t why,
                              uint32_t short_of) {
  steal_count_none(why);
  STEAL_STEP(NONE_SENT, NULL_GUID, why);
  struct arts_msg_edt_steal_none_packet_s none = {.short_of = short_of};
  arts_fill_packet_header(&none.header, sizeof(none), MSG_EDT_STEAL_NONE);
  arts_transport_send_async((int)asker, (char *)&none, sizeof(none));
}

/* The EDT at the old end of the cursor's deque, taken if it is to go with the
 * gift; else NULL, and why in *none.  It is judged where it lies, by what its
 * pusher noted beside it: an EDT in a deque is not this thread's to read. */
static struct arts_edt_s *steal_take(struct steal_ask_s *a,
                                     const struct arts_steal_gift_s *gift,
                                     bool *blocks,
                                     enum arts_steal_none_e *none) {
  struct arts_deque_s *deque = arts_node_info.deque[steal.cursor];
  uint64_t at;
  uint8_t note;
  if (!arts_deque_peek_back(deque, &at, &note)) {
    return NULL;
  }
  if ((note & ARTS_STEAL_NOTE_LEAVES) == 0u) {
    *none = ARTS_STEAL_NONE_HELD;
    return NULL;
  }
  *blocks = (note & ARTS_STEAL_NOTE_BLOCKS) != 0u;
  const uint64_t stay = steal_stay_ns(a, at);
  STEAL_STEP(JUDGED, NULL_GUID, stay);
  if (!arts_steal_gift_takes(gift, *blocks, &a->terms, stay)) {
    *none = ARTS_STEAL_NONE_SHORT;
    a->short_of = *blocks ? ARTS_MSG_STEAL_SHORT_BLOCKS : ARTS_MSG_STEAL_SHORT;
    return NULL;
  }
  steal_count_worth(stay, a->terms.move_ns[*blocks ? 1 : 0]);
  struct arts_edt_s *edt =
      (struct arts_edt_s *)arts_deque_pop_back_at(deque, at);
  if (edt != NULL) {
    arts_steal_end_given(&steal.end[steal.cursor]);
    STEAL_STEP(TAKEN, edt->guid, a->terms.body_ns);
  }
  return edt;
}

/* Fills the gift from the old ends of the deques, one after another; returns
 * how many EDTs it has, and in *none why none if it is 0.  A deque is left at
 * the first EDT in it that may not go, and the gift ends at the first that is
 * not worth its move or finds no room left in it.  What the EDT alone can say,
 * whether its blocks may move now and fit, is asked once it is taken, and one
 * that does not go is put back. */
static unsigned int steal_fill_gift(struct steal_ask_s *a,
                                    struct arts_edt_s **edts,
                                    enum arts_steal_none_e *none) {
  struct arts_steal_gift_s gift;
  memset(&gift, 0, sizeof(gift));
  struct steal_room_s room = steal_room_all;
  *none = ARTS_STEAL_NONE_EMPTY;
  for (unsigned int left = arts_node_info.total_thread_count;
       left != 0u && gift.edts < a->most &&
       arts_steal_gift_open(&gift, &a->terms);) {
    bool blocks;
    struct arts_edt_s *edt = steal_take(a, &gift, &blocks, none);
    if (edt != NULL && steal_may_go(edt, &room) && arts_move_close(edt)) {
      edts[gift.edts] = edt;
      arts_steal_gift_add(&gift, blocks, &a->terms);
      steal_count_joins();
      steal_joined(edt, &room);
      continue;
    }
    if (*none == ARTS_STEAL_NONE_SHORT) {
      break;
    }
    if (edt != NULL) {
      *none = ARTS_STEAL_NONE_HELD;
      if (!steal_may_go(edt, &room) && steal_may_go(edt, &steal_room_all)) {
        /* The next gift may have the room that this one lacks. */
        steal_put_back(edt, arts_steal_note(edt));
        break;
      }
      steal_put_back(edt, 0u);
    }
    steal.cursor = (steal.cursor + 1u) % arts_node_info.total_thread_count;
    left--;
  }
  return gift.edts;
}

#ifdef ARTS_DEBUG_INJECTION
/* The same with the EDTs the hook took, judged by nothing but whether they may
 * go. */
static unsigned int steal_fill_picked(unsigned int taker,
                                      struct arts_edt_s **edts) {
  steal_count_worth(0u, 0u);
  const unsigned int n = arts_move_pick_hook(taker, edts, ARTS_MOVE_EDTS_MAX);
  struct steal_room_s room = steal_room_all;
  unsigned int go = 0;
  for (unsigned int i = 0; i < n; i++) {
    struct arts_edt_s *edt = edts[i];
    STEAL_STEP(TAKEN, edt->guid, 0u);
    if (steal_may_go(edt, &room) && arts_move_close(edt)) {
      steal_joined(edt, &room);
      steal_count_joins();
      edts[go++] = edt;
    } else {
      steal_put_back(edt, 0u);
    }
  }
  return go;
}
#endif

static void steal_answer(const struct arts_msg_edt_steal_ask_packet_s *ask) {
  STEAL_STEP(ASK_IN, NULL_GUID, 0u);
  const unsigned int asker = ask->header.rank;
  struct arts_edt_s *edts[ARTS_MOVE_EDTS_MAX];
  enum arts_steal_none_e none = ARTS_STEAL_NONE_HELD;
  unsigned int n = 0;
  struct steal_ask_s a;
  memset(&a, 0, sizeof(a));
#ifdef ARTS_DEBUG_INJECTION
  const bool picked = arts_move_pick_hook != NULL;
  if (picked) {
    n = steal_fill_picked(asker, edts);
  }
#else
  const bool picked = false;
#endif
  if (!picked && steal_terms(&a, ask, &none)) {
    n = steal_fill_gift(&a, edts, &none);
  }
  if (n == 0u) {
    steal_answer_none(asker, none, a.short_of);
  } else {
    steal_send_gift(asker, edts, n);
  }
}

/* The taker has its landings, or no memory for them: then the EDTs stay and the
 * ask gets none. */
static void
steal_offer_taken(const struct arts_msg_edt_steal_take_packet_s *take) {
  if (arts_move_taken(take) != 0u) {
    steal_gave(take->header.rank);
  } else {
    steal_answer_none(take->header.rank, ARTS_STEAL_NONE_HELD, 0u);
  }
}

/* ---- the asker ---- */

/* How long ago the EDT of a row's word was ready, in ticks. */
static uint64_t steal_ready_age(uint64_t w, uint64_t now) {
  const uint64_t clock = UINT64_MAX >> ARTS_STEAL_TOOK_BITS;
  return ((now / ARTS_STEAL_TICK_NS) - (w >> ARTS_STEAL_TOOK_BITS)) & clock;
}

/* Whether that was at `since` or later; all of a tick is one moment. */
static bool steal_ready_since(uint64_t w, uint64_t now, uint64_t since) {
  return steal_ready_age(w, now) <=
         (now / ARTS_STEAL_TICK_NS) - (since / ARTS_STEAL_TICK_NS);
}

/* A probe came and its EDT is not ready.  Once it is, what its move took is in
 * the readings, alone where it shows the older ones to be out of date. */
static bool steal_probe_is_out(void) {
  if (steal.probe.out_ns == 0u) {
    return false;
  }
  const uint64_t took =
      atomic_load_explicit(&arts_steal_shared.probe_took, memory_order_acquire);
  if (took == 0u) {
    return true;
  }
  const unsigned int blocks = (unsigned int)(took >> 1) & 1u;
  if (arts_steal_probe_clears(
          (took >> 2) * ARTS_STEAL_TICK_NS, arts_steal_last_ns(&steal.answers),
          steal.trip_ns[steal.probe.victim], steal.probe.refused_ns[blocks])) {
    steal.ready_from_ns[blocks] = steal.probe.out_ns;
  }
  steal.probe.out_ns = 0u;
  atomic_store_explicit(&arts_steal_shared.probe, 0u, memory_order_relaxed);
  return false;
}

/* What the move of an EDT to this rank takes, by the newest ones that any
 * thread saw ready. */
static uint64_t steal_move_ns(unsigned int victim, unsigned int blocks,
                              uint64_t now) {
#ifdef ARTS_DEBUG_INJECTION
  if (arts_steal_forced.move_ns != 0u) {
    return arts_steal_forced.move_ns;
  }
#endif
  const unsigned int first = blocks * ARTS_STEAL_LAST;
  uint64_t last[ARTS_STEAL_LAST]; /* as in the rows, but by its age */
  unsigned int n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    const struct arts_steal_row_s *row = &arts_node_info.steal_rows[t];
    for (unsigned int i = 0; i < ARTS_STEAL_LAST; i++) {
      const uint64_t w =
          atomic_load_explicit(&row->ready[first + i], memory_order_relaxed);
      if (w == 0u || !steal_ready_since(w, now, steal.ready_from_ns[blocks])) {
        continue;
      }
      const uint64_t aged = (steal_ready_age(w, now) << ARTS_STEAL_TOOK_BITS) |
                            (w & ARTS_STEAL_TOOK_MOST);
      unsigned int at = n;
      if (n == ARTS_STEAL_LAST) {
        at = 0u;
        for (unsigned int k = 1; k < ARTS_STEAL_LAST; k++) {
          at = last[k] > last[at] ? k : at;
        }
        if (last[at] <= aged) {
          continue;
        }
      } else {
        n++;
      }
      last[at] = aged;
    }
  }
  for (unsigned int i = 0; i < n; i++) {
    last[i] = (last[i] & ARTS_STEAL_TOOK_MOST) * ARTS_STEAL_TICK_NS;
  }
  return arts_steal_move_ns(
      arts_steal_median(last, n), n, steal.ready_from_ns[blocks] != 0u,
      arts_steal_last_ns(&steal.answers), steal.trip_ns[victim]);
}

/* What the ask says of the moves: of each kind its reading, or the start's
 * estimate where a probe of the reading is due.  Then one EDT is asked for, of
 * whichever kind. */
static void steal_says_moves(struct arts_msg_edt_steal_ask_packet_s *ask,
                             unsigned int victim) {
  const uint64_t now = arts_get_time_stamp();
  const uint64_t idle = arts_steal_idle_ns(
      steal.seen, arts_node_info.worker_thread_count, now, steal.gift_ns);
  steal.probe.asked = false;
  steal.probe.victim = victim;
  for (unsigned int i = 0; i < 2u; i++) {
    const uint64_t read = steal_move_ns(victim, i, now);
    uint64_t probe =
        steal.refused[i]
            ? arts_steal_probe_ns(read, steal.trip_ns[victim], idle)
            : 0u;
#ifdef ARTS_DEBUG_INJECTION
    probe = arts_steal_forced.move_ns != 0u ? 0u : probe;
#endif
    ask->move_ns[i] = probe != 0u ? probe : read;
    steal.probe.refused_ns[i] = probe != 0u ? read : 0u;
    steal.probe.asked = steal.probe.asked || probe != 0u;
  }
  ask->alone = steal.probe.asked ? 1u : 0u;
}

static void steal_ask(unsigned int victim, unsigned int want) {
  struct arts_msg_edt_steal_ask_packet_s ask = {
      .want = want < UINT16_MAX ? (uint16_t)want : UINT16_MAX};
  steal_says_moves(&ask, victim);
  arts_fill_packet_header(&ask.header, sizeof(ask), MSG_EDT_STEAL_ASK);
  steal.ask_out = true;
  steal.offer_in = false;
  /* The first ask of a rank teaches the trip and can get nothing. */
  steal.ask_counts = ask.move_ns[0] != 0u;
  INCREMENT_NUM_EDT_STEAL_ASK_BY(1);
  STEAL_STEP(ASKED, NULL_GUID, want);
  steal.asked_ns = arts_get_time_stamp();
  steal.asked_tick = (uint32_t)(steal.asked_ns / ARTS_STEAL_TICK_NS);
  arts_transport_send_async((int)victim, (char *)&ask, sizeof(ask));
}

/* The first message that answers the ask out arrived. */
static void steal_trip_ends(unsigned int rank, uint64_t arrived_ns) {
  /* 0 says that none came. */
  const uint64_t took =
      arrived_ns > steal.asked_ns ? arrived_ns - steal.asked_ns : 1u;
  if (steal.trip_ns[rank] == 0u || took < steal.trip_ns[rank]) {
    steal.trip_ns[rank] = took;
  }
  arts_steal_last_add(&steal.answers, took);
}

/* The ask out has its whole answer: a NONE, or a gift, of whose two messages
 * the first ended the trip. */
static void steal_answered(unsigned int rank, uint64_t arrived_ns) {
  assert(steal.ask_out && "an answer to no ask");
  if (!steal.offer_in) {
    steal_trip_ends(rank, arrived_ns);
  }
  steal.ask_out = false;
}

/* Every EDT of the gift is counted and the word is open before the first is
 * installed: its last account may be the push that a worker takes it from.  An
 * EDT whose bytes or whose home's answer are still to come is received and not
 * begun: meanwhile the word is open and no gift runs, so who queues an EDT of
 * another rank reads the marks for a "no".  Nothing cheaper opens the word
 * before the EDT's last account, which any thread may pay. */
static void steal_given(const struct arts_msg_edt_steal_give_packet_s *give) {
  steal.gift_ns = arts_get_time_stamp();
#ifdef ARTS_DEBUG_INJECTION
  steal.asked_tick -= arts_steal_forced.asked_less;
  arts_steal_forced.asked_less = 0u;
#endif
  if (steal.probe.asked) {
    steal.probe.asked = false;
    steal.probe.out_ns = steal.gift_ns;
    /* Before the install, and so before any thread can ready the EDT. */
    atomic_store_explicit(&arts_steal_shared.probe_took, 0u,
                          memory_order_relaxed);
    atomic_store_explicit(&arts_steal_shared.probe,
                          STEAL_PROBE_OUT | steal.asked_tick,
                          memory_order_relaxed);
  }
  steal.refused[0] = false;
  steal.refused[1] = false;
  STEAL_STEP(GIFT_IN, NULL_GUID, give->edts);
  steal.received += give->edts;
  if (!steal.open) {
    steal.open = true;
    arts_steal_gift_opens();
  }
  const unsigned int installed = arts_move_given(give, steal.asked_tick);
  STEAL_STEP(INSTALLED, NULL_GUID, installed);
  (void)installed;
}

static void steal_refused(const struct arts_msg_edt_steal_none_packet_s *none) {
  steal.refused[0] = steal.refused[0] || none->short_of == ARTS_MSG_STEAL_SHORT;
  steal.refused[1] =
      steal.refused[1] || none->short_of == ARTS_MSG_STEAL_SHORT_BLOCKS;
}

static void steal_drain(void) {
  bool answered = false;
  while (!answered) {
    arts_lf_link_t *l = arts_mpsc_pop(&steal.list);
    if (l == NULL) {
      return;
    }
    struct steal_node_s *n = (struct steal_node_s *)l;
    const struct arts_msg_header_s *packet =
        (const struct arts_msg_header_s *)n->packet;
    switch (packet->message_type) {
    case MSG_EDT_STEAL_ASK:
      steal_answer((const struct arts_msg_edt_steal_ask_packet_s *)packet);
      answered = true;
      break;
    case MSG_EDT_STEAL_NONE:
      STEAL_STEP(NONE_IN, NULL_GUID, steal.ask_counts ? 1u : 0u);
      steal_answered(packet->rank, n->arrived_ns);
      steal_refused((const struct arts_msg_edt_steal_none_packet_s *)packet);
      arts_steal_turn_none(&steal.turn, arts_global_rank_id,
                           arts_global_rank_count, steal.ask_counts,
                           arts_get_time_stamp());
      break;
    case MSG_EDT_STEAL_OFFER:
      steal_trip_ends(packet->rank, n->arrived_ns);
      steal.offer_in = true;
      arts_move_offered(
          (const struct arts_msg_edt_steal_offer_packet_s *)packet);
      STEAL_STEP(OFFER_IN, NULL_GUID, 0u);
      break;
    case MSG_EDT_STEAL_TAKE:
      steal_offer_taken(
          (const struct arts_msg_edt_steal_take_packet_s *)packet);
      break;
    case MSG_EDT_STEAL_GIVE:
#ifdef ARTS_DEBUG_INJECTION
      if (arts_steal_forced.keep_gifts) {
        arts_mpsc_push(&steal.list, &n->link);
        return;
      }
#endif
      steal_given((const struct arts_msg_edt_steal_give_packet_s *)packet);
      steal_answered(packet->rank, n->arrived_ns);
      arts_steal_turn_gift(&steal.turn, packet->rank);
      break;
    default:
      ARTS_ERROR("a message of type %u from rank %u is none of EDT stealing",
                 packet->message_type, packet->rank);
      break;
    }
    arts_free(n);
  }
}

/* The workers' second line: the mean body, and the long body with its kinds,
 * which begin together at the first look, so that what the kinds' pool takes
 * from the long body's sums was added to them. */
static void steal_look_bodies(void) {
  const unsigned int workers = arts_node_info.worker_thread_count;
  uint64_t busy = 0;
  uint64_t bodies = 0;
  unsigned int running = 0;
  bool halved = false;
  for (unsigned int i = 0; i < workers; i++) {
    const struct arts_steal_seen_s *w = &steal.seen[i];
    busy += w->busy;
    bodies += w->bodies;
    running += w->idle_since == 0u ? 1u : 0u;
    halved = arts_steal_long_look(&steal.long_body, &steal.long_at[i],
                                  w->bodies, w->busy, workers) ||
             halved;
  }
  arts_steal_mean_look(&steal.mean, busy, bodies, workers);
  steal.running = running;
  arts_steal_kinds_look(steal_kinds, &steal.long_body, busy, halved);
}

static uint64_t steal_long_ns(void) {
#ifdef ARTS_DEBUG_INJECTION
  if (arts_steal_forced.long_ns != 0u) {
    return arts_steal_forced.long_ns;
  }
#endif
  return arts_steal_long_ns(
      &steal.long_body,
      arts_steal_mean_ns(&steal.mean, steal.running,
                         arts_node_info.worker_thread_count) != 0u);
}

#if ARTS_STEAL_STAMPED
/* On what a given EDT waits for a worker, once it holds all it needs. */

static struct arts_steal_stamps_s *steal_stamps(const struct arts_edt_s *edt) {
  return (struct arts_steal_stamps_s *)((uintptr_t)edt +
                                        arts_edt_total_size(edt));
}

void arts_steal_stamp_arrival(struct arts_edt_s *edt) {
  const bool named = arts_thread_info.role == ARTS_ROLE_PROGRESS &&
                     arts_thread_info.group_pos == 0u;
  struct arts_steal_stamps_s *s = steal_stamps(edt);
  s->queued_ns = 0u;
  s->long_ns = named ? steal_long_ns() : UINT64_MAX;
}

void arts_steal_stamp_queued(struct arts_edt_s *edt) {
  steal_stamps(edt)->queued_ns = arts_get_time_stamp();
}

void arts_steal_stamp_begun(const struct arts_edt_s *edt) {
  const struct arts_steal_stamps_s *s = steal_stamps(edt);
  const uint64_t now = arts_get_time_stamp();
  const uint64_t waited = now > s->queued_ns ? now - s->queued_ns : 0u;
  INCREMENT_TIME_EDT_STEAL_WAIT_WORKER_BY(waited);
  if (waited > s->long_ns) {
    INCREMENT_NUM_EDT_STEAL_LATE_BY(1);
  }
}
#endif

/* The sum over every thread's row: a progress thread queues EDTs too.  Each
 * load acquires, so a worker's gifts read after it are no older than what the
 * thread that counted the HARM saw. */
static uint64_t steal_harms(void) {
  uint64_t harms = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    harms += atomic_load_explicit(&arts_node_info.steal_rows[t].harms,
                                  memory_order_acquire);
  }
  return harms;
}

/* Whether a thread may still add a HARM for a gift that the marks, just read,
 * show as ended.  Read before the HARMs: a thread that is found through has
 * added its own.  With no gift here none is judged.  While threads walk without
 * a gap no ended gift is judged and gift_open stays set: a halving may be lost
 * and a HARM of a later time counted, both of which only make the rank ask
 * later; no ask waits for this. */
static bool steal_walking(void) {
  if (!steal.open) {
    return false;
  }
  /* Between the marks and `walking`: with the queueing thread's
   * (arts_steal_row_queued). */
  atomic_thread_fence(memory_order_seq_cst);
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    if (atomic_load_explicit(&arts_node_info.steal_rows[t].walking,
                             memory_order_acquire) != 0u) {
      return true;
    }
  }
  return false;
}

/* What the gifts here came to since the last look, the workers' rows read.
 * Returns the EDTs given to this rank that no worker has begun. */
static uint64_t steal_look_gifts(void) {
  const unsigned int workers = arts_node_info.worker_thread_count;
  const bool walking = steal_walking();
  const uint64_t harms = steal_harms();
  if (harms > steal.patience.harms_seen) {
    for (unsigned int i = 0; i < workers; i++) {
      const struct arts_steal_row_s *row = &arts_node_info.steal_rows[i];
      steal.again[i].begun =
          atomic_load_explicit(&row->gifts_begun, memory_order_acquire);
      steal.again[i].number =
          atomic_load_explicit(&row->gift_number, memory_order_relaxed);
    }
  }
  unsigned int charged = 0;
  const unsigned int did =
      arts_steal_patience_look(&steal.patience, steal.judged, steal.seen,
                               steal.again, harms, workers, walking, &charged);
  if (charged != 0u) {
    INCREMENT_NUM_EDT_STEAL_HARM_BY(charged);
    STEAL_STEP(SEEN, NULL_GUID, charged);
  }
  if ((did & ARTS_STEAL_LOOK_HARM) != 0u) {
    STEAL_STEP(HARM, NULL_GUID, steal.patience.level);
  }
  if ((did & ARTS_STEAL_LOOK_HALVED) != 0u) {
    STEAL_STEP(HALVED, NULL_GUID, steal.patience.level);
  }
  uint64_t begun = 0;
  bool runs = false;
  for (unsigned int i = 0; i < workers; i++) {
    begun += steal.seen[i].begun;
    runs = runs || arts_steal_gift_runs(&steal.seen[i]);
  }
  if (steal.open && !runs && !walking && begun == steal.received) {
    steal.open = false;
    arts_steal_gift_closes();
  }
  return steal.received - begun;
}

/* Whether to ask at this look, whom and for how many. */
static bool steal_decides(uint64_t now, uint64_t gifts_waiting,
                          unsigned int *victim, unsigned int *want) {
  const unsigned int workers = arts_node_info.worker_thread_count;
  bool some_idle = false;
  for (unsigned int i = 0; i < workers; i++) {
    some_idle = some_idle || steal.seen[i].idle_since != 0u;
  }
  if (!some_idle || steal.ask_out || now < steal.turn.until ||
      steal_probe_is_out()) {
    return false;
  }
  *victim = steal.turn.peer;
  *want = arts_steal_want(
      steal.seen, workers, now,
      arts_steal_times(steal_long_ns(), steal.patience.level), gifts_waiting);
  return *want != 0u;
}

static void steal_look_ends(uint64_t now) {
  steal.ends_ns = now;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    struct arts_deque_s *deque = arts_node_info.deque[t];
    const uint64_t left = arts_deque_left_back(deque);
    arts_steal_end_look(&steal.end[t], &steal.stays, left,
                        arts_deque_length_least(deque) == 0u, now);
  }
}

static void steal_look(void) {
  const uint64_t now = arts_get_time_stamp();
  if (now - steal.ends_ns >= STEAL_ENDS_NS) {
    steal_look_ends(now);
  }
  bool asks = false;
  unsigned int victim = 0;
  unsigned int want = 0;
  if (now - steal.looked_ns >= STEAL_LOOK_NS) {
    const bool second = now - steal.second_ns >= STEAL_SECOND_NS;
    steal.looked_ns = now;
    arts_steal_look(steal.seen, now, second);
    if (second) {
      steal.second_ns = now;
      steal_look_bodies();
    }
    asks = steal_decides(now, steal_look_gifts(), &victim, &want);
  }
#ifdef ARTS_DEBUG_INJECTION
  if (arts_steal_ask_hook != NULL) {
    asks = !steal.ask_out && !steal_probe_is_out() &&
           arts_steal_ask_hook(&victim, &want);
  }
#endif
  if (asks) {
    steal_ask(victim, want);
  }
}

void arts_steal_step(void) {
  /* An EDT that becomes ready here was made so by another rank's message. */
  const uint8_t cause = arts_idle_cause_enter(ARTS_IDLE_SIGNAL_REMOTE);
  if (!steal.begun) {
    steal.begun = true;
    arts_steal_turn_start(&steal.turn, arts_global_rank_id,
                          arts_global_rank_count, arts_thread_safe_random());
  }
  steal_drain();
  steal_look();
  arts_idle_cause_leave(cause);
}

unsigned int arts_steal_discard(void) {
  if (!arts_node_info.edt_steal) {
    return 0;
  }
  unsigned int given = 0;
  arts_lf_link_t *l = arts_mpsc_drain_remaining(&steal.list);
  while (l != NULL) {
    struct steal_node_s *n = (struct steal_node_s *)l;
    l = atomic_load_explicit(&l->next, memory_order_relaxed);
    const struct arts_msg_header_s *packet =
        (const struct arts_msg_header_s *)n->packet;
    if (packet->message_type == MSG_EDT_STEAL_GIVE) {
      given += ((const struct arts_msg_edt_steal_give_packet_s *)packet)->edts;
    }
    arts_free(n);
  }
  return given;
}
