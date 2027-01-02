/* SPDX-License-Identifier: Apache-2.0
 *
 * The per-EDT queue (edt_queue.h): the producer's appends and admission, the
 * cut record's open, unit and continuation, and the baton holder's advance.
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "arts/edt_context.h" /* arts_current_edt */
#include "arts/edt_queue.h"
#include "arts/system/print.h" /* ARTS_ERROR */
#include "arts/system/schedfuzz.h"
#include "arts/system/shutdown.h"
#include "arts/utils/malloc.h"

/* The points where the queue's threads decide, each an ARTS_EDT_QUEUE_STEP
 * site (edt_queue.h). */
enum arts_edt_queue_step_e {
  ARTS_EDT_QUEUE_STEP_ADMIT_RETIRED = 1,
  ARTS_EDT_QUEUE_STEP_ADMIT_STAGE,
  ARTS_EDT_QUEUE_STEP_P2_LINK,
  ARTS_EDT_QUEUE_STEP_P2_CLAIM,
  ARTS_EDT_QUEUE_STEP_P3_REF,
  ARTS_EDT_QUEUE_STEP_P3_LINK,
  ARTS_EDT_QUEUE_STEP_P3_CONVERT,
  ARTS_EDT_QUEUE_STEP_C1_UNIT,
  ARTS_EDT_QUEUE_STEP_C2_CONT,
  ARTS_EDT_QUEUE_STEP_C2_DONE,
  ARTS_EDT_QUEUE_STEP_C2_CLAIM,
  ARTS_EDT_QUEUE_STEP_C2_REF,
  ARTS_EDT_QUEUE_STEP_H1_LOOK,
  ARTS_EDT_QUEUE_STEP_H1_DONE,
  ARTS_EDT_QUEUE_STEP_H1_RUN,
  ARTS_EDT_QUEUE_STEP_H1_RAN,
  ARTS_EDT_QUEUE_STEP_H1_MARK,
  ARTS_EDT_QUEUE_STEP_H1_COUNT,
  ARTS_EDT_QUEUE_STEP_H2_PUT,
  ARTS_EDT_QUEUE_STEP_H2_FINAL,
  ARTS_EDT_QUEUE_STEP_P4_END,
};

#ifndef ARTS_EDT_QUEUE_STEP
#define ARTS_EDT_QUEUE_STEP(q, step) arts_sched_fuzz_point()
#endif
#ifndef ARTS_EDT_QUEUE_RANK_END
#define ARTS_EDT_QUEUE_RANK_END() arts_shutdown_taken()
#endif

/* The entry whose frame this thread runs at its turn, NULL while it runs
 * none: written by the holder around each frame and read by the frame on the
 * same thread. */
static ARTS_THREAD_LOCAL struct arts_edt_queue_entry_s *tl_turn = NULL;

#ifndef NDEBUG
ARTS_THREAD_LOCAL_IE unsigned char arts_db_sync_unannounced =
    ARTS_DB_SYNC_CHECKED;
#else
ARTS_THREAD_LOCAL_IE unsigned char arts_db_sync_unannounced = 0;
#endif

#ifdef ARTS_DEBUG_TEARDOWN
/* The rank's live entries: incremented where an entry is linked, before its
 * link, and decremented where an entry is retired, so for each entry the
 * increment happens before the decrement and the balance never goes below
 * zero.  Relaxed: it only counts, and its one reader runs after every other
 * thread stopped. */
static _Atomic(uint64_t) queue_entries_live = 0;

uint64_t arts_edt_queue_entries_live(void) {
  return atomic_load_explicit(&queue_entries_live, memory_order_relaxed);
}
#endif

static struct arts_edt_queue_entry_s *entry_of(struct arts_cut_s *cut) {
  char *at = (char *)cut - offsetof(struct arts_edt_queue_entry_s, u.cut);
  return (struct arts_edt_queue_entry_s *)at;
}

/* A count on the EDT that the queue holds (a record's, or the runnable
 * phase's at FINAL) is dropped; the last drop frees the EDT and this block,
 * so the caller touches neither after it. */
static void queue_drop(arts_shared_ptr_t cb) { arts_shared_release(&cb); }

/* The producer's block, made at the EDT's first cut (of an EDT that moved here,
 * by the frame that installs it, the producer until the EDT is queued);
 * reachable from another thread only through an entry the producer links later.
 */
static struct arts_edt_queue_s *queue_make(arts_shared_ptr_t cb) {
  struct arts_edt_queue_s *q = arts_malloc(sizeof *q);
  atomic_init(&q->qw, (uint64_t)0);
  atomic_init(&q->retired, (uint64_t)0);
  q->cb = cb;
  atomic_init(&q->first, (struct arts_edt_queue_entry_s *)NULL);
  q->head_link = &q->first;
  q->tail_link = &q->first;
  q->appended = 0;
  q->fill = &q->entry[0];
  q->fill_end = &q->entry[ARTS_EDT_QUEUE_INLINE];
  q->chunks = NULL;
  q->last_chunk = NULL;
  q->scan = NULL;
  q->scan_index = 0;
#ifdef ARTS_DB_SYNC_MARKS
  q->sync_marked = 0;
  q->sync_joined = UINT64_MAX;
#endif
  return q;
}

/* The producer's next free entry, in the block's own chunk or in a chunk it
 * allocates; no other thread sees it before its link. */
static struct arts_edt_queue_entry_s *entry_take(struct arts_edt_queue_s *q) {
  if (q->fill == q->fill_end) {
    struct arts_edt_queue_chunk_s *c = arts_malloc(sizeof *c);
    c->next = NULL;
    if (q->last_chunk != NULL) {
      q->last_chunk->next = c;
    } else {
      q->chunks = c;
    }
    q->last_chunk = c;
    q->fill = &c->entry[0];
    q->fill_end = &c->entry[ARTS_EDT_QUEUE_CHUNK];
  }
  struct arts_edt_queue_entry_s *e = q->fill++;
  atomic_init(&e->next, (struct arts_edt_queue_entry_s *)NULL);
  e->q = q;
  return e;
}

static void entry_link(struct arts_edt_queue_s *q,
                       struct arts_edt_queue_entry_s *e) {
#ifdef ARTS_DEBUG_TEARDOWN
  (void)atomic_fetch_add_explicit(&queue_entries_live, 1u,
                                  memory_order_relaxed);
#endif
  atomic_store_explicit(q->tail_link, e, memory_order_release);
  q->tail_link = &e->next;
  if (q->scan == NULL) {
    q->scan = e;
  }
  q->appended++;
#ifdef ARTS_DB_SYNC_MARKS
  arts_db_sync_unannounced |= ARTS_DB_SYNC_UNANNOUNCED;
#endif
}

static void queue_advance(struct arts_edt_queue_s *q, uint64_t seen);

static bool queue_live(struct arts_edt_queue_s *q) {
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_ADMIT_RETIRED);
  uint64_t retired = atomic_load_explicit(&q->retired, memory_order_acquire);
  return retired != q->appended;
}

static bool queue_live_names(struct arts_edt_queue_s *q, arts_guid_t obj) {
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_ADMIT_RETIRED);
  uint64_t retired = atomic_load_explicit(&q->retired, memory_order_acquire);
  if (retired == q->appended) {
    return false;
  }
  /* Entries retire in list order, so every entry before `retired` is
   * retired; the scan starts at the first one not known to be. */
  while (q->scan_index < retired) {
    q->scan = atomic_load_explicit(&q->scan->next, memory_order_relaxed);
    q->scan_index++;
  }
  for (struct arts_edt_queue_entry_s *e = q->scan; e != NULL;
       e = atomic_load_explicit(&e->next, memory_order_relaxed)) {
    ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_ADMIT_STAGE);
    uint8_t stage = atomic_load_explicit(&e->stage, memory_order_acquire);
    if (stage != ARTS_EDT_QUEUE_RETIRED && e->obj == obj) {
      return true;
    }
  }
  return false;
}

#ifdef ARTS_DB_SYNC_MARKS
bool arts_edt_queue_live_names_from(struct arts_edt_queue_s *q,
                                    struct arts_edt_queue_entry_s *from,
                                    arts_guid_t obj) {
  (void)q;
  for (struct arts_edt_queue_entry_s *e = from; e != NULL;
       e = atomic_load_explicit(&e->next, memory_order_relaxed)) {
    ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_ADMIT_STAGE);
    uint8_t stage = atomic_load_explicit(&e->stage, memory_order_acquire);
    if (stage != ARTS_EDT_QUEUE_RETIRED && e->obj == obj) {
      return true;
    }
  }
  return false;
}
#endif

bool arts_edt_queue_admits(struct arts_edt_queue_s *q,
                           enum arts_edt_queue_class_e cls, arts_guid_t obj) {
  assert(q != NULL && "an EDT that never cut runs every operation at the call");
  switch (cls) {
  case ARTS_EDT_QUEUE_SYNC_OP:
  case ARTS_EDT_QUEUE_OWN_RETIRE:
    return !queue_live(q);
#ifdef ARTS_DB_SYNC_MARKS
  case ARTS_EDT_QUEUE_RETIRE_OP:
    return !(q->sync_joined != UINT64_MAX ? queue_live(q)
                                          : queue_live_names(q, obj));
  case ARTS_EDT_QUEUE_DATA_OP:
#else
  case ARTS_EDT_QUEUE_DATA_OP:
  case ARTS_EDT_QUEUE_RETIRE_OP:
#endif
    return !queue_live_names(q, obj);
  case ARTS_EDT_QUEUE_OBTAIN_OP:
    return true;
  }
  assert(false && "an operation's class is one of the admission's");
  return false;
}

void arts_edt_queue_append(struct arts_edt_queue_s *q, arts_guid_t obj,
                           arts_edt_queue_run_t run, const void *args,
                           size_t size) {
  assert(q != NULL && "an operation queues only behind a live entry");
  assert(size <= ARTS_EDT_QUEUE_ARGS);
  struct arts_edt_queue_entry_s *e = entry_take(q);
  atomic_init(&e->stage, (uint8_t)ARTS_EDT_QUEUE_OP);
  e->obj = obj;
  e->u.op.run = run;
  static_assert(ARTS_EDT_QUEUE_ARGS <= UINT8_MAX,
                "an operation's captured size is stored in one byte");
  e->u.op.size = (uint8_t)size;
  if (size != 0) {
    memcpy(e->u.op.args, args, size);
  }
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P2_LINK);
  entry_link(q, e);
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P2_CLAIM);
  /* Same-word pairing with queue_advance's put-down: of this claim and the
   * holder's CAS, the later in qw's order reads the other, so either this
   * claim finds the baton free and advances behind its own link, or the CAS
   * fails and its holder looks again. */
  uint64_t was = atomic_fetch_add_explicit(&q->qw, 1u, memory_order_acq_rel);
  assert((was & (ARTS_EDT_QUEUE_FINAL | ARTS_EDT_QUEUE_END)) == 0u &&
         "the producer appends only before its end");
  if ((was & ARTS_EDT_QUEUE_CLAIMS) == 0u) {
    queue_advance(q, was + 1u);
  }
}

struct arts_cut_s *arts_edt_queue_open_cut(struct arts_edt_queue_s **qp,
                                           arts_shared_ptr_t cb,
                                           struct arts_edt_queue_entry_s *turn,
                                           arts_guid_t obj,
                                           enum arts_cut_site_e site) {
  if (turn != NULL) {
    struct arts_edt_queue_s *q = turn->q;
#ifndef NDEBUG
    /* Relaxed: the holder's own link, loaded with acquire at its look. */
    struct arts_edt_queue_entry_s *head =
        atomic_load_explicit(q->head_link, memory_order_relaxed);
    uint8_t stage = atomic_load_explicit(&turn->stage, memory_order_relaxed);
    assert(head == turn && stage == ARTS_EDT_QUEUE_OP &&
           "a frame at its turn converts the head OP its holder runs");
#endif
    ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P3_REF);
    (void)arts_shared_copy(q->cb);
    arts_cut_open(&turn->u.cut, site);
    ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P3_CONVERT);
    atomic_store_explicit(&turn->stage, (uint8_t)ARTS_EDT_QUEUE_CUT,
                          memory_order_relaxed);
    return &turn->u.cut;
  }
  struct arts_edt_queue_s *q = *qp;
  if (q == NULL) {
    q = queue_make(cb);
    *qp = q;
  }
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P3_REF);
  (void)arts_shared_copy(q->cb);
  struct arts_edt_queue_entry_s *e = entry_take(q);
  atomic_init(&e->stage, (uint8_t)ARTS_EDT_QUEUE_CUT);
  e->obj = obj;
  arts_cut_open(&e->u.cut, site);
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P3_LINK);
  entry_link(q, e);
  return &e->u.cut;
}

struct arts_cut_s *arts_edt_queue_open_frame_cut(arts_guid_t obj,
                                                 enum arts_cut_site_e site) {
  struct arts_edt_queue_entry_s *turn = tl_turn;
  if (turn != NULL) {
    assert(turn->obj == obj &&
           "a frame at its turn cuts on its entry's object");
    return arts_edt_queue_open_cut(NULL, NULL, turn, obj, site);
  }
  /* At the call the thread runs the EDT's body or its end.  A GPU EDT's end
   * runs on a thread that runs no EDT, so its frame has no queue to open a
   * cut in. */
  struct arts_edt_s *edt = arts_current_edt;
  if (edt == NULL || edt->edt_type == ARTS_EDT_GPU) {
    ARTS_ERROR("edt queue: guid %lu: an operation that awaits another rank "
               "was issued by no EDT's body or end (a GPU EDT's end has no "
               "queue to wait in)",
               (unsigned long)obj);
  }
  return arts_edt_queue_open_cut(&edt->q, edt->self_cb, NULL, obj, site);
}

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
bool arts_edt_queue_frame_alone(void) {
  struct arts_edt_s *edt = arts_current_edt;
  return tl_turn == NULL && edt != NULL && edt->edt_type != ARTS_EDT_GPU &&
         (edt->q == NULL || !queue_live(edt->q));
}
#endif

bool arts_edt_queue_unit(struct arts_cut_s *cut) {
  /* This unit, not yet taken, keeps due above zero, so the record is open. */
  ARTS_EDT_QUEUE_STEP(entry_of(cut)->q, ARTS_EDT_QUEUE_STEP_C1_UNIT);
  uint32_t was = atomic_fetch_sub_explicit(&cut->due, 1u, memory_order_acq_rel);
  assert(was != 0u && "an answer's unit was charged before it could exist");
  return was == 1u;
}

bool arts_edt_queue_cts_unit(struct arts_cut_s *cut) {
  /* This unit, not yet taken, keeps the CTS counter above zero, and a unit
   * still owed on due keeps the record open. */
  ARTS_EDT_QUEUE_STEP(entry_of(cut)->q, ARTS_EDT_QUEUE_STEP_C1_UNIT);
  uint32_t was = atomic_fetch_sub_explicit(&cut->cts, 1u, memory_order_acq_rel);
  assert(was != 0u && "a CTS's unit was charged before it could exist");
  return was == 1u;
}

void arts_edt_queue_continue(struct arts_cut_s *cut,
                             arts_edt_queue_cont_t cont) {
  struct arts_edt_queue_s *q = entry_of(cut)->q;
  arts_shared_ptr_t cb = q->cb;
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_C2_CONT);
  if (cont != NULL && cont(cut)) {
    return;
  }
  /* done follows the continuation's last step and precedes the claim, so
   * the holder that reads it retires the record only after the
   * continuation; the record's count keeps the block under the claim, even
   * one that reads FINAL.  Same-word pairing with queue_advance's put-down,
   * as at the append. */
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_C2_DONE);
  arts_cut_close(cut);
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_C2_CLAIM);
  uint64_t was = atomic_fetch_add_explicit(&q->qw, 1u, memory_order_acq_rel);
  if ((was & (ARTS_EDT_QUEUE_FINAL | ARTS_EDT_QUEUE_CLAIMS)) == 0u) {
    queue_advance(q, was + 1u);
  }
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_C2_REF);
  queue_drop(cb);
}

bool arts_edt_queue_end(struct arts_edt_queue_s *q) {
  if (q == NULL) {
    return true;
  }
  ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_P4_END);
  /* Same-word pairing with queue_advance's put-down: a put-down that looked
   * at an empty list before this claim fails, so FINAL is written only with
   * END in the value looked behind. */
  uint64_t was = atomic_fetch_add_explicit(&q->qw, ARTS_EDT_QUEUE_END + 1u,
                                           memory_order_acq_rel);
  assert((was & (ARTS_EDT_QUEUE_FINAL | ARTS_EDT_QUEUE_END)) == 0u &&
         "the producer ends once");
  if ((was & ARTS_EDT_QUEUE_CLAIMS) == 0u) {
    queue_advance(q, was + ARTS_EDT_QUEUE_END + 1u);
  }
  return false;
}

/* The holder's advance from `seen`, the value its claim left.  Returns with
 * the baton put down, with FINAL written (the runnable-phase reference
 * dropped: the block may be gone), or still held when the rank's end began
 * before an OP. */
static void queue_advance(struct arts_edt_queue_s *q, uint64_t seen) {
  for (;;) {
    bool open = false;
    for (;;) {
      ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_LOOK);
      struct arts_edt_queue_entry_s *e =
          atomic_load_explicit(q->head_link, memory_order_acquire);
      if (e == NULL) {
        break;
      }
      uint8_t stage = atomic_load_explicit(&e->stage, memory_order_relaxed);
      if (stage == ARTS_EDT_QUEUE_OP) {
        if (ARTS_EDT_QUEUE_RANK_END()) {
          return;
        }
        uint64_t args[ARTS_EDT_QUEUE_ARGS / sizeof(uint64_t)];
        memcpy(args, e->u.op.args, e->u.op.size);
        arts_edt_queue_run_t run = e->u.op.run;
        ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_RUN);
        struct arts_edt_queue_entry_s *outer = tl_turn;
        tl_turn = e;
        run(e, args);
        tl_turn = outer;
        ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_RAN);
        stage = atomic_load_explicit(&e->stage, memory_order_relaxed);
      }
      if (stage == ARTS_EDT_QUEUE_CUT) {
        ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_DONE);
        uint8_t done =
            atomic_load_explicit(&e->u.cut.done, memory_order_acquire);
        if (done == 0u) {
          open = true;
          break;
        }
      }
      ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_MARK);
      atomic_store_explicit(&e->stage, (uint8_t)ARTS_EDT_QUEUE_RETIRED,
                            memory_order_release);
      ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H1_COUNT);
      atomic_fetch_add_explicit(&q->retired, 1u, memory_order_release);
#ifdef ARTS_DEBUG_TEARDOWN
      (void)atomic_fetch_sub_explicit(&queue_entries_live, 1u,
                                      memory_order_relaxed);
#endif
      q->head_link = &e->next;
    }
    assert((seen & ARTS_EDT_QUEUE_FINAL) == 0u &&
           (seen & ARTS_EDT_QUEUE_CLAIMS) != 0u);
    uint64_t down = seen & ARTS_EDT_QUEUE_END;
    if (!open && down != 0u) {
      down |= ARTS_EDT_QUEUE_FINAL;
    }
    ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H2_PUT);
    /* Same-word pairing with every claim (arts_edt_queue_append,
     * arts_edt_queue_continue, arts_edt_queue_end): a newer claim fails this
     * CAS, whose acquire takes what that claim published, and the loop looks
     * again. */
    if (atomic_compare_exchange_strong_explicit(
            &q->qw, &seen, down, memory_order_acq_rel, memory_order_acquire)) {
      if ((down & ARTS_EDT_QUEUE_FINAL) != 0u) {
        ARTS_EDT_QUEUE_STEP(q, ARTS_EDT_QUEUE_STEP_H2_FINAL);
        queue_drop(q->cb);
      }
      return;
    }
  }
}

void arts_edt_queue_sweep(struct arts_edt_queue_s *q) {
  if (q == NULL) {
    return;
  }
  /* Every other thread stopped before the sweep: its loads carry values only,
   * and its drops on the EDT come after the walk, since the last one may free
   * the block.  A record's held counts name other objects, so they go in
   * the walk. */
  uint64_t open = 0;
  for (struct arts_edt_queue_entry_s *e =
           atomic_load_explicit(&q->first, memory_order_relaxed);
       e != NULL; e = atomic_load_explicit(&e->next, memory_order_relaxed)) {
    uint8_t stage = atomic_load_explicit(&e->stage, memory_order_relaxed);
    if (stage == ARTS_EDT_QUEUE_CUT &&
        atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) == 0u) {
      arts_shared_release(&e->u.cut.q.held.source);
      arts_shared_release(&e->u.cut.q.held.pin);
      open++;
    }
  }
  arts_shared_ptr_t cb = q->cb;
  while (open-- != 0u) {
    queue_drop(cb);
  }
}

void arts_edt_queue_free(struct arts_edt_queue_s *q) {
  if (q == NULL) {
    return;
  }
  struct arts_edt_queue_chunk_s *c = q->chunks;
  while (c != NULL) {
    struct arts_edt_queue_chunk_s *next = c->next;
    arts_free(c);
    c = next;
  }
  arts_free(q);
}
