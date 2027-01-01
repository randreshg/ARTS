/* SPDX-License-Identifier: Apache-2.0
 *
 * EDT stealing between ranks: what each thread writes about itself, how the
 * rank reads it, and the messages by which ranks ask one another for EDTs.
 *
 * Every runtime thread has one row, and writes no other.  A worker keeps there
 * whether it is idle and since when, the time it was busy, the bodies it ended
 * and the gifts it began (a gift: the body of an EDT another rank gave).  The
 * words are values and carry no data of the program: they are relaxed but for
 * those whose comments say what else they order, and gifts_begun, whose release
 * at the begin of a gift lets a reader that loads it first, with acquire, read
 * marks no older than the last gift it counts.
 *
 * A HARM is an EDT made by another rank that becomes ready while a gift runs
 * here and no idle worker is free for it.  The thread that queues the EDT
 * judges it, at that moment.  The named thread learns from it how long to let a
 * worker idle before it asks (arts_steal_patience_look).
 *
 * One progress thread of a rank, the named thread (the first), alone acts on
 * the messages: whichever thread takes one in only puts a copy on the rank's
 * list, which the named thread empties between its dispatches.  So nothing of
 * EDT stealing runs inside another message's handler.
 *
 * A thread keeps the same way, for each kind of EDT the program names (the
 * hint's id), what it measured of the bodies and how many it queued less those
 * it took, so that one long body of a rare kind does not stand for a long time
 * for how long this rank's bodies are.  Only the ids
 * below ARTS_STEAL_KINDS are kept; an EDT with any other id is as one without.
 *
 * Without a row (the run moves no EDT between ranks) every entry a thread runs
 * on its path is one test.
 */
#ifndef ARTS_EDT_STEAL_H
#define ARTS_EDT_STEAL_H

#include <stdbool.h>
#include <stdint.h>

#include "arts/counter/Preamble.h"
#include "arts/defs.h"
#include "arts/edt_steal_rules.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/utils/stdatomic_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

struct arts_config_s;
struct arts_msg_header_s;

#define ARTS_STEAL_KINDS 4096u
/* The ids are used in blocks of so many, one bit a block. */
#define ARTS_STEAL_KIND_BLOCK 16u
#define ARTS_STEAL_KIND_WORDS (ARTS_STEAL_KINDS / ARTS_STEAL_KIND_BLOCK / 64u)

static inline bool arts_steal_kind_kept(uint32_t id) {
  return id != 0u && id < ARTS_STEAL_KINDS;
}

/* The timed bodies of one kind on one worker, which alone writes them. */
struct arts_steal_kind_row_s {
  _Atomic(uint64_t) timed;
  _Atomic(double) squares;
  /* Added to last, release; a reader loads it first, acquire, and so reads no
   * fewer bodies than the time is of: a mean too low. */
  _Atomic(uint64_t) time;
  uint32_t begun; /* the worker's own */
  uint32_t pad;
};

/* The unit of the times that share a word. */
#define ARTS_STEAL_TICK_NS 256u
/* When an EDT was ready, in the upper 40 bits, and in the lower how long after
 * its ask, or their largest value, 4.3 s, both in ticks.  The clock's bits come
 * round after 78 hours.  The time since the ask is a difference of 32-bit ticks:
 * from 18.3 minutes on it begins again at 0. */
#define ARTS_STEAL_TOOK_BITS 24u
#define ARTS_STEAL_TOOK_MOST ((1u << ARTS_STEAL_TOOK_BITS) - 1u)
static inline uint64_t arts_steal_ready_word(uint64_t now_ns, uint32_t took) {
  return ((now_ns / ARTS_STEAL_TICK_NS) << ARTS_STEAL_TOOK_BITS) |
         (took < ARTS_STEAL_TOOK_MOST ? took : ARTS_STEAL_TOOK_MOST);
}

/* One a thread, which alone writes it; relaxed but for a kind's time.  The
 * memory is zero before any thread exists, so a bit read late hides a count for
 * a moment and nothing else. */
struct arts_steal_kind_table_s {
  /* Bit b of the whole: this thread has used an id of the block b. */
  _Atomic(uint64_t) blocks[ARTS_STEAL_KIND_WORDS];
  /* The id of the body in course; 0: none, or it has none that is kept. */
  _Atomic(uint32_t) running;
  uint64_t begun_at; /* the thread's own; 0: the body is not timed */
  /* Modulo 2^32, the EDTs this thread pushed onto a deque less those it took
   * from one to run or to give away.  Another thread may take what this one
   * pushed, so only the sum over all threads is a count; one read while it
   * moves may be below 0. */
  _Atomic(uint32_t) queued[ARTS_STEAL_KINDS] ARTS_ALIGNED(64);
  struct arts_steal_kind_row_s kind[ARTS_STEAL_KINDS] ARTS_ALIGNED(64);
} ARTS_ALIGNED(64);

/* [thread_id]; written by its thread alone, an update a load, an add and a
 * store.  The first line is what the looks and a queueing thread read.  A line
 * in between keeps the last one out of the first one's 128-byte pair, which a
 * host's adjacent-line prefetcher fetches whole: a precaution, not measured. */
struct arts_steal_row_s {
  /* The time at which a scheduler pass first found nothing; 0: not idle.  This
   * and last_gift are stored with release at a gift's begin and loaded with
   * acquire: a thread that finds a gift by them hands gift_number, stored
   * before them, on to whoever acquires the HARM it adds. */
  _Atomic(uint64_t) idle_since;
  /* arts_steal_busy_*. */
  _Atomic(uint64_t) busy;
  /* The gifts this worker began.  Added to last at a gift's begin, release;
   * a reader loads it before the marks, acquire. */
  _Atomic(uint64_t) gifts_begun;
  /* Whether the body run last, or running, is a gift: so a worker that was idle
   * after one reads as running one from the clearing of its idle mark on. */
  _Atomic(uint32_t) last_gift;
  /* The HARMs this thread saw as it queued an EDT.  Every thread queues, so
   * the rank's HARMs are the sum over all rows; a progress thread writes this
   * and `walking` alone in its row.  Added to with release after
   * the judgement's load of gifts_begun: a reader that loads this word with
   * acquire and gifts_begun after it reads no older a count than the judging
   * thread did. */
  _Atomic(uint64_t) harms;
  /* The number, counted from 1, of the gift this worker began last; 0: none.
   * Written before the marks and the count of its gift, so a reader that loads
   * gifts_begun first, with acquire, finds the number of that gift or of a
   * later one.  A body that is no gift leaves it: the EDT that found no free
   * worker is often what the worker begins next. */
  _Atomic(uint64_t) gift_number;
  /* This thread reads the workers' marks to judge an EDT, and has not yet added
   * the HARM they may show.  A store->load pair with the named thread, which
   * reads the marks and then this word: a seq_cst fence lies between on both
   * sides, so either it finds this set, or this thread finds the marks as the
   * named thread did, or later ones.  Cleared with release after harms: who
   * finds it clear again finds the HARM. */
  _Atomic(uint32_t) walking;
  /* The bodies ended.  Off the first line, which is read far more often than
   * this is. */
  _Atomic(uint64_t) bodies ARTS_ALIGNED(128);
  /* The thread's own: its body run last was a plain one (arts_steal_plain), and
   * it was not idle since, so the marks stand as the next such body needs
   * them. */
  bool plain;
  /* Constant from the init on. */
  struct arts_steal_kind_table_s *kinds;
  /* The last EDTs given to this rank that this thread saw ready, without blocks
   * and with some (arts_steal_ready_word); 0: none yet. */
  _Atomic(uint64_t) ready[2 * ARTS_STEAL_LAST];
  uint32_t readied[2]; /* the thread's own */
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
  /* The probe that is out, by the word that its EDT carries: above the tick of
   * its ask one bit that is set; 0: none is.  Written by the named thread
   * before it installs the EDT, whose way to the thread that readies it hands
   * it on. */
  _Atomic(uint64_t) probe;
  /* How long after its ask the probe's EDT was ready, in ticks, above two bits:
   * whether it holds blocks, and one that is set; 0: it is not ready.  Stored
   * with release after the thread's own record of it. */
  _Atomic(uint64_t) probe_took;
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
  ARTS_STEAL_ROW_HARM,   /* a queueing thread found a HARM and has not added
                            it */
  ARTS_STEAL_ROW_JUDGED  /* a queueing thread has read the workers' marks, a
                            gift running and some worker idle, and goes on to
                            the deques' lengths */
};
#endif

/* Of an EDT of this rank's own, or of its creator's, that gives no kind: one
 * after another of these changes no mark. */
static inline bool arts_steal_plain(const struct arts_edt_s *edt) {
  return edt->id == 0u &&
         (edt->move & (ARTS_EDT_MOVE_GIVEN | ARTS_EDT_MOVE_MAIN)) == 0u;
}

/* What a worker's transitions write into its row, by that worker.  Never
 * inlined, so that the path of a thread without a row carries the test and none
 * of this. */
void arts_steal_row_idle(struct arts_steal_row_s *row);
void arts_steal_row_busy(struct arts_steal_row_s *row,
                         const struct arts_edt_s *edt);
void arts_steal_row_busy_no_body(struct arts_steal_row_s *row);
void arts_steal_row_kind_ended(struct arts_steal_row_s *row, uint32_t id);

/* A scheduler pass found nothing. */
static inline void arts_steal_idle(void) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL)) {
    arts_steal_row_idle(row);
  }
}

/* A body begins.  main_edt's counts in no sum, so its worker's busy time
 * stands still under it. */
static inline void arts_steal_busy(const struct arts_edt_s *edt) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL) && !(row->plain && arts_steal_plain(edt))) {
    arts_steal_row_busy(row, edt);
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
static inline void arts_steal_body_ended(const struct arts_edt_s *edt) {
  struct arts_steal_row_s *row = arts_thread_info.steal_row;
  if (ARTS_UNLIKELY(row != NULL) && (edt->move & ARTS_EDT_MOVE_MAIN) == 0u) {
    atomic_store_explicit(
        &row->bodies,
        atomic_load_explicit(&row->bodies, memory_order_relaxed) + 1u,
        memory_order_relaxed);
    if (arts_steal_kind_kept(edt->id)) {
      arts_steal_row_kind_ended(row, edt->id);
    }
  }
}

/* What the pusher of an EDT notes beside it in the deque, for the thread that
 * may give it away and must not read it there.  0: it is not given. */
enum {
  ARTS_STEAL_NOTE_LEAVES = 0x1, /* it may leave the rank */
  ARTS_STEAL_NOTE_BLOCKS = 0x2  /* it holds blocks */
};
uint8_t arts_steal_note(const struct arts_edt_s *edt);

/* An EDT given to this rank is ready: before its push, on a thread with a
 * row. */
void arts_steal_ready(const struct arts_edt_s *edt);

/* arts_steal_queued on a thread with a row.  Never inlined. */
void arts_steal_row_queued(uint8_t move, uint32_t worker, uint32_t id);

/* An EDT that its push counted and the calling thread took from a deque leaves
 * the deques for a gift: once for each EDT given or offered, and not for one
 * put back at once. */
void arts_steal_kind_gone(uint32_t id);
/* The gift was refused: before the EDT is back in a deque.  The named
 * thread. */
void arts_steal_kind_returns(uint32_t id);

/* An EDT was queued: called after the push, from copies made before it, since
 * the EDT may have run.  `worker` is the EDT's word: the number plus one, 0
 * for none; an EDT that names one is in no deque.  `id` is 0 for an EDT on a
 * GPU's deque. */
static inline void arts_steal_queued(uint8_t move, uint32_t worker,
                                     uint32_t id) {
  if (ARTS_UNLIKELY(arts_thread_info.steal_row != NULL) &&
      (id != 0u || (move & ARTS_EDT_MOVE_FROM_AWAY) != 0u)) {
    arts_steal_row_queued(move, worker, id);
  }
}

/* What the counters need to tell how long an EDT that another rank gave waits
 * for a worker: it lies behind the EDT's slots, in no other EDT and in no
 * image, since a given EDT is given no more. */
#define ARTS_STEAL_STAMPED                                                     \
  (ENABLE_NUM_EDT_STEAL_LATE || ENABLE_TIME_EDT_STEAL_WAIT_WORKER)
#if ARTS_STEAL_STAMPED
struct arts_steal_stamps_s {
  /* Written by the thread that queues the EDT, before the push, which hands it
   * to the worker that takes the EDT. */
  uint64_t queued_ns;
  /* This rank's long body as the EDT arrived; UINT64_MAX where that was not on
   * the named thread, which alone knows it. */
  uint64_t long_ns;
};
#define ARTS_STEAL_STAMPS_SIZE sizeof(struct arts_steal_stamps_s)
void arts_steal_stamp_arrival(struct arts_edt_s *edt);
void arts_steal_stamp_queued(struct arts_edt_s *edt);
void arts_steal_stamp_begun(const struct arts_edt_s *edt);
#else
#define ARTS_STEAL_STAMPS_SIZE 0u
#endif

/* `edt` was made of a given EDT's image, with ARTS_STEAL_STAMPS_SIZE bytes
 * behind its slots; no other thread has it yet. */
static inline void arts_steal_gift_arrives(struct arts_edt_s *edt) {
#if ARTS_STEAL_STAMPED
  arts_steal_stamp_arrival(edt);
#else
  (void)edt;
#endif
}

/* An EDT is queued next: before the push, unlike arts_steal_queued. */
static inline void arts_steal_gift_queued(struct arts_edt_s *edt) {
#if ARTS_STEAL_STAMPED
  if (ARTS_UNLIKELY((edt->move & ARTS_EDT_MOVE_GIVEN) != 0u)) {
    arts_steal_stamp_queued(edt);
  }
#else
  (void)edt;
#endif
}

/* A worker has the EDT, whose body comes next. */
static inline void arts_steal_gift_begun(const struct arts_edt_s *edt) {
#if ARTS_STEAL_STAMPED
  if (ARTS_UNLIKELY((edt->move & ARTS_EDT_MOVE_GIVEN) != 0u)) {
    arts_steal_stamp_begun(edt);
  }
#else
  (void)edt;
#endif
}

/* Every worker of the rank into w[worker], its busy time at `now`; `bodies`
 * only where `second_line`, else left as it is.  Where the rank has rows. */
void arts_steal_look(struct arts_steal_seen_s *w, uint64_t now,
                     bool second_line);

/* What one reader makes of the threads' kinds: its own, on one thread; all zero
 * at the start.  A loop over the kinds goes over `used` alone.
 *
 * The workers' sums are read one block a look, and a sweep is once every block
 * of every worker: its end brings `kind` up to date and judges the pool
 * (arts_steal_pool_departs).  The pool leaves the long body's sums at most
 * once, and comes back for good if another kind like it then runs. */
struct arts_steal_kinds_s {
  uint64_t used[ARTS_STEAL_KIND_WORDS]; /* the union of the blocks seen */
  uint64_t bits[ARTS_STEAL_KIND_WORDS]; /* the blocks of `worker` not yet read
                                           in this sweep */
  unsigned int worker;                  /* being swept */
#ifdef ARTS_DEBUG_INJECTION
  uint64_t sweeps; /* ended */
#endif
  uint64_t busy_seen;    /* the rank's busy time at the last sweep's end */
  unsigned int halvings; /* of the long body's sums since then */
  double quiet;          /* the rank's busy time since the pool last grew by a
                            part that weighs */
  enum { ARTS_STEAL_POOL_IN, ARTS_STEAL_POOL_OUT, ARTS_STEAL_POOL_DONE } pool;
  bool may_leave; /* the pool could have left at the last sweep's end */
  /* What left the long body's sums, halved whenever they were since. */
  double out_time;
  double out_squares;
  uint64_t scanned_at; /* the last scan of `queued`, its begin; 0: none yet */
  uint64_t scan_ns;    /* what it took */
  uint32_t count[ARTS_STEAL_KINDS]; /* what it found, less what was taken */
  struct arts_steal_kind_s kind[ARTS_STEAL_KINDS];
  struct {
    uint64_t timed;
    uint64_t time;
    double squares;
  } sum[ARTS_STEAL_KINDS]; /* of the sweep in course */
  struct {
    double time;
    double squares;
  } part[ARTS_STEAL_KINDS]; /* in the long body's sums, of a kind not known */
};

/* At every look, after the long body's: `busy_total` is the workers' busy time,
 * `halved` whether that look halved the long body's sums. */
void arts_steal_kinds_look(struct arts_steal_kinds_s *k,
                           struct arts_steal_long_s *l, uint64_t busy_total,
                           bool halved);

/* One thread alone calls these two: before it installs the first EDT of a
 * gift, and at a look that finds every gift received begun and none running. */
void arts_steal_gift_opens(void);
void arts_steal_gift_closes(void);

/* A message of EDT stealing arrived: any progress thread, inside its dispatch.
 * Ends the run where this rank moves no EDT, since the key must be the same on
 * every rank. */
void arts_steal_receive(const struct arts_msg_header_s *packet);

/* The named thread, once a pass of its loop and never inside a dispatch: acts
 * on the messages listed, up to one ask, looks at the workers and asks.
 *
 * An ask is answered by at most one gift, of at most ARTS_MOVE_EDTS_MAX EDTs.
 * It looks at an EDT in a deque at most once for each EDT that joins the gift
 * and once more for each deque of the rank, since a deque whose EDT does not go
 * is left: no count of a program's EDTs is in that bound. */
void arts_steal_step(void);

/* Frees the list once every other runtime thread stopped.  Returns the EDTs in
 * it: given to this rank, and on none. */
unsigned int arts_steal_discard(void);

/* Why an ask got no EDT. */
enum arts_steal_none_e {
  ARTS_STEAL_NONE_MOVE,  /* the asker does not know a move's time */
  ARTS_STEAL_NONE_EMPTY, /* nothing is queued */
  ARTS_STEAL_NONE_HELD,  /* nothing that could go: only EDTs that may not, or
                            the asker has no memory for what they hold */
  ARTS_STEAL_NONE_SHORT  /* an EDT waits too short a time for its move */
};

#ifdef ARTS_DEBUG_INJECTION
/* Each NULL, or zero, unless a test sets it, before any runtime thread exists.
 * Both functions are called on the named thread, which they may hold, but for
 * the step LISTED, which comes on the progress thread that took the message
 * in.  ASKED and NONE_SENT come before their sends, so whoever learns of the
 * message finds the step reported; GIVEN comes after. */
enum arts_steal_step_e {
  ARTS_STEAL_STEP_LISTED,    /* a message is on the list; value: its type */
  ARTS_STEAL_STEP_ASKED,     /* value: the EDTs asked for */
  ARTS_STEAL_STEP_ASK_IN,    /* an ask was taken from the list */
  ARTS_STEAL_STEP_JUDGED,    /* an EDT is judged in its deque; value: its stay
                                there, ns */
  ARTS_STEAL_STEP_TAKEN,     /* it was worth the move and taken; value: the
                                mean body, ns; UINT64_MAX: unknown */
  ARTS_STEAL_STEP_PUT_BACK,  /* it stays; value: its note */
  ARTS_STEAL_STEP_GIVEN,     /* it has left this rank */
  ARTS_STEAL_STEP_NONE_SENT, /* value: enum arts_steal_none_e */
  ARTS_STEAL_STEP_NONE_IN,   /* a NONE was taken from the list; value: 1 if it
                                counts towards a pause, else 0 */
  ARTS_STEAL_STEP_OFFER_IN,  /* an OFFER was acted on */
  ARTS_STEAL_STEP_GIFT_IN,   /* a gift was taken from the list; value: its
                                EDTs */
  ARTS_STEAL_STEP_INSTALLED, /* they were installed; value: how many */
  ARTS_STEAL_STEP_SEEN,      /* HARMs were counted; value: how many */
  ARTS_STEAL_STEP_HARM,      /* they were; value: the level after it */
  ARTS_STEAL_STEP_HALVED,    /* value: the level after it; of this and the two
                                before at most one a look each */
};
extern void (*arts_steal_step_hook)(unsigned int step, arts_guid_t edt,
                                    uint64_t value);
/* In place of the rank's own decision whether, whom and for how many to ask;
 * called at every pass that finds no ask and no probe out. */
extern bool (*arts_steal_ask_hook)(unsigned int *victim, unsigned int *want);
extern struct arts_steal_forced_s {
  /* 0: measured */
  uint64_t mean_ns, long_ns;
  uint64_t move_ns; /* what this rank asks with */
  uint64_t stay_ns; /* of every EDT it judges */
  bool keep_gifts;  /* a gift stays on the list */
  /* Ticks by which the ask that the next gift answers is dated back. */
  uint32_t asked_less;
} arts_steal_forced;
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EDT_STEAL_H */
