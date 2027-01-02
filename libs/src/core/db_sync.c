/* SPDX-License-Identifier: Apache-2.0
 *
 * The two calls around a synchronizing atomic and the rank's marks
 * (db_sync.h).
 *
 * The calls hold no fence: the edge from the storer to the reader is the
 * program's own atomic, or its flush, which stands between the call's load of
 * the marks' count and the access of the word on both sides (arts.h).
 */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "arts.h"
#include "arts/db.h" /* arts_db_held_for_write, arts_db_hold_named */
#include "arts/db_sync.h"
#include "arts/edt_context.h" /* arts_current_edt */
#include "arts/edt_queue.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/utils/malloc.h"

static_assert(_Alignof(struct arts_db_sync_outstanding_s) ==
                      ARTS_CACHE_LINE_SIZE &&
                  sizeof(struct arts_db_sync_outstanding_s) ==
                      ARTS_CACHE_LINE_SIZE,
              "the marks' count shares its cache line with nothing");
static struct arts_db_sync_outstanding_s outstanding;
_Atomic(uint64_t) *const arts_db_sync_outstanding = &outstanding.made_open;

extern inline void arts_db_sync_before_store(arts_guid_t db);
extern inline void arts_db_sync_after_load(void);

#ifdef ARTS_DB_SYNC_MARKS

/* The points where a thread of the calls decides, each between two accesses of
 * the place, of a mark or of a queue. */
enum arts_db_sync_step_e {
  ARTS_DB_SYNC_STEP_MAKE_EXCHANGED = 1, /* the slot's exchange | the count */
  ARTS_DB_SYNC_STEP_MAKE_COUNTED,       /* the count | the old mark's head */
  ARTS_DB_SYNC_STEP_STATE_LOADED,       /* the state's load | the claim */
  ARTS_DB_SYNC_STEP_CLAIMED,            /* the claim | the mark's head */
  ARTS_DB_SYNC_STEP_PUSH_LOADED,        /* the push's load | its CAS */
  ARTS_DB_SYNC_STEP_WAIT_CHARGED,       /* the charge | the push */
  ARTS_DB_SYNC_STEP_MAKE_WAITED,        /* the wait | the end's append */
  ARTS_DB_SYNC_STEP_END_CLOSED,         /* the close | the clear */
  ARTS_DB_SYNC_STEP_END_CLEARED,        /* the clear | open's decrement */
  ARTS_DB_SYNC_STEP_DRAIN_NEXT,         /* a taken waiter | its unit */
};

/* A whitebox unit may define it before it includes this file; by default the
 * schedule-fuzz point, its argument not evaluated. */
#ifndef ARTS_DB_SYNC_STEP
#define ARTS_DB_SYNC_STEP(point) arts_sched_fuzz_point()
#endif

static struct arts_db_sync_place_s place;

/* The ended value of a mark's waiters: an address no wait's node has. */
static arts_lf_link_t mark_ended;

/* The waits this thread has taken from ended marks and not yet released, and
 * whether a frame of it releases them. */
static ARTS_THREAD_LOCAL arts_lf_link_t *tl_ended = NULL;
static ARTS_THREAD_LOCAL bool tl_ending = false;

/* Nothing of the calling EDT's own is left unannounced. */
static void sync_all_announced(void) {
  arts_db_sync_unannounced &= (unsigned char)~ARTS_DB_SYNC_UNANNOUNCED;
}

/* Same-word pairing with mark_close: a push that reads the ended value, at its
 * first load or in a failed CAS, reads the close and with it what the mark
 * stood for; one that succeeds is read by the close's exchange.  False: ended,
 * the node is on no list. */
static bool mark_push(struct arts_db_sync_mark_s *m, arts_lf_link_t *node) {
  arts_lf_link_t *old =
      atomic_load_explicit(&m->wait_head, memory_order_acquire);
  do {
    if (old == &mark_ended) {
      return false;
    }
    atomic_store_explicit(&node->next, old, memory_order_relaxed);
    ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_PUSH_LOADED);
  } while (!atomic_compare_exchange_weak_explicit(
      &m->wait_head, &old, node, memory_order_acq_rel, memory_order_acquire));
  return true;
}

/* Same-word pairing with mark_push; unconditional, never behind an emptiness
 * probe.  Returns the waiters, newest first. */
static arts_lf_link_t *mark_close(struct arts_db_sync_mark_s *m) {
  arts_lf_link_t *chain = atomic_exchange_explicit(&m->wait_head, &mark_ended,
                                                   memory_order_acq_rel);
  assert(chain != &mark_ended && "a mark ends once");
  return chain;
}

static bool mark_is_ended(struct arts_db_sync_mark_s *m) {
  return atomic_load_explicit(&m->wait_head, memory_order_acquire) ==
         &mark_ended;
}

/* A wait's continuation: the mark ended. */
static bool sync_wait_done(struct arts_cut_s *cut) {
  arts_shared_release(&cut->q.held.pin);
  return false;
}

/* Appends the caller's wait for mark h, whose count passes to the record, as an
 * entry naming obj, and returns the entry.  It makes the EDT's queue when there
 * is none, so the caller reads edt->q again. */
static struct arts_edt_queue_entry_s *
sync_wait(struct arts_edt_s *edt, arts_guid_t obj, arts_shared_ptr_t h) {
  struct arts_cut_s *cut = arts_edt_queue_open_cut(&edt->q, edt->self_cb, NULL,
                                                   obj, ARTS_CUT_SYNC_MARK);
  struct arts_edt_queue_entry_s *e = arts_edt_queue_last(edt->q);
  cut->q.held.pin = h;
  cut->q.waiter.cut = cut;
  arts_cut_charge(cut, 1u);
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_WAIT_CHARGED);
  if (!mark_push((struct arts_db_sync_mark_s *)arts_shared_get(h),
                 &cut->q.waiter.link)) {
    /* The frame's own unit keeps the record open. */
    (void)arts_edt_queue_unit(cut);
  }
  if (arts_cut_frame_drop(cut)) {
    arts_edt_queue_continue(cut, sync_wait_done);
  }
  return e;
}

/* The mark's end, run at the end entry's turn: every earlier entry of the maker
 * is retired.  The waits it releases go on a list of the thread, which the
 * outermost such frame empties: an operation of a released queue may end
 * another mark, and a chain of marks must not nest. */
static void sync_end_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  arts_shared_ptr_t h;
  memcpy(&h, args, sizeof h);
  arts_lf_link_t *chain =
      mark_close((struct arts_db_sync_mark_s *)arts_shared_get(h));
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_END_CLOSED);
  /* A failure needs nothing: a later mark is there, whose maker waits for this
   * one.  `h`, still held, keeps the comparison from an address used again. */
  (void)arts_shared_slot_compare_exchange(&place.newest, h, NULL);
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_END_CLEARED);
  uint64_t was = atomic_fetch_sub_explicit(arts_db_sync_outstanding, 1u,
                                           memory_order_release);
  assert(ARTS_DB_SYNC_OPEN(was) != 0u && "a mark ends after it was counted");
  (void)was;
  while (chain != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&chain->next, memory_order_relaxed);
    atomic_store_explicit(&chain->next, tl_ended, memory_order_relaxed);
    tl_ended = chain;
    chain = next;
  }
  arts_shared_release(&h);
  if (tl_ending) {
    return;
  }
  tl_ending = true;
  while (tl_ended != NULL) {
    struct arts_db_pub_waiter_s *w =
        ARTS_CONTAINER_OF(tl_ended, struct arts_db_pub_waiter_s, link);
    struct arts_cut_s *cut = w->cut;
    tl_ended = atomic_load_explicit(&w->link.next, memory_order_relaxed);
    ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_DRAIN_NEXT);
    if (arts_edt_queue_unit(cut)) {
      arts_edt_queue_continue(cut, sync_wait_done);
    }
  }
  tl_ending = false;
}

/* A name's frame: the entry only holds back the block's later operations. */
static void sync_name_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  (void)args;
}

/* The caller has something of its own live that no mark announced. */
static ARTS_ATTRIBUTE(__noinline__) void sync_make(struct arts_edt_s *edt,
                                                   arts_guid_t start) {
  struct arts_edt_queue_s *q = edt->q;
  struct arts_db_sync_mark_s *m = arts_malloc(sizeof *m);
  atomic_init(&m->wait_head, (arts_lf_link_t *)NULL);
  m->maker = q;
  arts_shared_ptr_t h = arts_shared_make(m, arts_free);
  arts_shared_ptr_t of_entry = arts_shared_copy(h);
  /* Same-word pairing with another maker's exchange: the later of two takes
   * the earlier's mark and waits for it. */
  arts_shared_ptr_t old = arts_shared_slot_exchange(&place.newest, h);
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_MAKE_EXCHANGED);
  uint64_t was = atomic_fetch_add_explicit(
      arts_db_sync_outstanding,
      (UINT64_C(1) << ARTS_DB_SYNC_OUTSTANDING_BITS) + 1u,
      memory_order_release);
  assert(ARTS_DB_SYNC_OPEN(was) != ARTS_DB_SYNC_OPEN_MASK &&
         "the open marks fit their field");
  (void)was;
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_MAKE_COUNTED);
  if (old != NULL) {
    struct arts_db_sync_mark_s *o =
        (struct arts_db_sync_mark_s *)arts_shared_get(old);
    /* The caller's own older mark ends at an earlier entry of this queue; a
     * look that misses another's end is decided again by mark_push. */
    if (o->maker == q || mark_is_ended(o)) {
      arts_shared_release(&old);
    } else {
      (void)sync_wait(edt, start, old);
    }
  }
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_MAKE_WAITED);
  arts_edt_queue_append(q, start, sync_end_run, &of_entry, sizeof of_entry);
  arts_db_hold_named(start);
  /* sync_joined stays: a mark put in between the exchange and the count is
   * counted and not waited for. */
  q->sync_marked = q->appended;
  sync_all_announced();
  q->sync_entry = arts_edt_queue_last(q);
}

/* What the EDT waits for, or has seen ended, is every mark counted in `w`. */
static void sync_covered(struct arts_edt_queue_s *q, uint64_t w,
                         struct arts_edt_queue_entry_s *e) {
  q->sync_joined = ARTS_DB_SYNC_MADE(w);
  q->sync_entry = e;
}

/* Claims the newest mark for a caller whose state load read `w`, some mark
 * open. NULL: nothing to wait for (every mark counted in `w` has ended, or the
 * newest is the caller's own, which its queue holds already), and recorded;
 * else the mark, with the claim's count. */
static arts_shared_ptr_t sync_claim(struct arts_edt_queue_s *q, uint64_t w,
                                    bool *own) {
  *own = false;
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_STATE_LOADED);
  arts_shared_ptr_t h = arts_shared_slot_load(&place.newest);
  ARTS_DB_SYNC_STEP(ARTS_DB_SYNC_STEP_CLAIMED);
  /* A look that misses the end is decided again by mark_push. */
  struct arts_db_sync_mark_s *m =
      (struct arts_db_sync_mark_s *)arts_shared_get(h);
  if (h == NULL || mark_is_ended(m)) {
    if (q != NULL) {
      sync_covered(q, w, NULL);
    }
    arts_shared_release(&h);
    return NULL;
  }
  if (q != NULL && m->maker == q) {
    /* sync_entry is that mark's end: a wait appended later was for a mark
     * newer than it. */
    q->sync_joined = ARTS_DB_SYNC_MADE(w);
    *own = true;
    arts_shared_release(&h);
    return NULL;
  }
  return h;
}

/* The caller has nothing of its own to announce, and `w` counts an open mark.
 */
static ARTS_ATTRIBUTE(__noinline__) void sync_join(struct arts_edt_s *edt,
                                                   uint64_t w,
                                                   arts_guid_t start) {
  struct arts_edt_queue_s *q = edt->q;
  if (q == NULL || ARTS_DB_SYNC_MADE(w) != q->sync_joined) {
    bool own;
    arts_shared_ptr_t h = sync_claim(q, w, &own);
    if (h != NULL) {
      struct arts_edt_queue_entry_s *e = sync_wait(edt, start, h);
      arts_db_hold_named(start);
      q = edt->q;
      sync_covered(q, w, e);
      q->sync_marked = q->appended;
      sync_all_announced();
      return;
    }
    if (!own) {
      return;
    }
  }
  /* Covered: the block's later operations wait for sync_entry if it, or an
   * entry behind it, names the block.  The stage's acquire takes what a
   * retired entry stood for: the EDT's next operation on the block may run
   * without asking the queue. */
  struct arts_edt_queue_entry_s *e = q->sync_entry;
  if (e == NULL || atomic_load_explicit(&e->stage, memory_order_acquire) ==
                       ARTS_EDT_QUEUE_RETIRED) {
    return;
  }
  if (arts_edt_queue_live_names_from(q, e, start)) {
    return;
  }
  arts_edt_queue_append(q, start, sync_name_run, NULL, 0);
  arts_db_hold_named(start);
  q->sync_marked = q->appended;
  sync_all_announced();
}

static ARTS_ATTRIBUTE(__noinline__) void sync_observe(struct arts_edt_s *edt,
                                                      uint64_t w) {
  if (edt->edt_type == ARTS_EDT_GPU) {
    return;
  }
  struct arts_edt_queue_s *q = edt->q;
  bool own;
  arts_shared_ptr_t h = sync_claim(q, w, &own);
  if (h == NULL) {
    return;
  }
  /* An own operation no mark announced stays unannounced behind the wait. */
  bool none = q == NULL || q->appended == q->sync_marked;
  struct arts_edt_queue_entry_s *e = sync_wait(edt, NULL_GUID, h);
  q = edt->q;
  sync_covered(q, w, e);
  if (none) {
    q->sync_marked = q->appended;
    sync_all_announced();
  }
}

void arts_db_sync_before_store_call(arts_guid_t db) {
  struct arts_edt_s *edt = arts_current_edt;
  if (edt == NULL) {
    return;
  }
#ifndef NDEBUG
  if (!arts_db_held_for_write(db)) {
    ARTS_ERROR("arts_db_sync_before_store: the calling EDT does not hold the "
               "block of guid %lu for writing",
               (unsigned long)db);
  }
#endif
  struct arts_edt_queue_s *q = edt->q;
  /* Entries retire in order: anything live means the last one appended is. */
  bool own =
      q != NULL && q->appended != q->sync_marked &&
      atomic_load_explicit(&q->retired, memory_order_acquire) != q->appended;
  assert((!own || (arts_db_sync_unannounced & ARTS_DB_SYNC_UNANNOUNCED) != 0) &&
         "the thread's byte says what its EDT has to announce");
  if (own) {
    sync_make(edt, arts_db_start(db));
    return;
  }
  sync_all_announced();
  uint64_t w =
      atomic_load_explicit(arts_db_sync_outstanding, memory_order_acquire);
  if (ARTS_DB_SYNC_OPEN(w) == 0u) {
    return;
  }
  if (edt->edt_type != ARTS_EDT_GPU) {
    sync_join(edt, w, arts_db_start(db));
  }
}

void arts_db_sync_after_load_call(void) {
  uint64_t w =
      atomic_load_explicit(arts_db_sync_outstanding, memory_order_acquire);
  if (ARTS_DB_SYNC_OPEN(w) == 0u) {
    return;
  }
  struct arts_edt_s *edt = arts_current_edt;
  if (edt == NULL) {
    return;
  }
  if (edt->q != NULL && ARTS_DB_SYNC_MADE(w) == edt->q->sync_joined) {
    return;
  }
  sync_observe(edt, w);
}

void arts_db_sync_teardown(void) {
  arts_shared_slot_store(&place.newest, NULL);
}

#ifdef ARTS_DEBUG_TEARDOWN
unsigned int arts_db_sync_debug_check(void) {
  if (arts_edt_queue_entries_live() != 0u) {
    return 0u;
  }
  /* Every other thread stopped: the state's load carries its value only. */
  uint64_t w =
      atomic_load_explicit(arts_db_sync_outstanding, memory_order_relaxed);
  arts_shared_ptr_t h = arts_shared_slot_load(&place.newest);
  unsigned int viol = ARTS_DB_SYNC_OPEN(w) != 0u || h != NULL ? 1u : 0u;
  if (viol != 0u) {
    const struct arts_db_sync_mark_s *m =
        (const struct arts_db_sync_mark_s *)arts_shared_get(h);
    ARTS_DEBUG("QUIESCENCE-DEBUG: marks left with no queue entry live: made "
               "%llu, open %llu, the newest one's maker %p",
               (unsigned long long)ARTS_DB_SYNC_MADE(w),
               (unsigned long long)ARTS_DB_SYNC_OPEN(w),
               m != NULL ? (const void *)m->maker : NULL);
    (void)m;
  }
  arts_shared_release(&h);
  return viol;
}
#endif

#else /* !ARTS_DB_SYNC_MARKS */

void arts_db_sync_before_store_call(arts_guid_t db) {
#ifndef NDEBUG
  if (arts_current_edt != NULL && !arts_db_held_for_write(db)) {
    ARTS_ERROR("arts_db_sync_before_store: the calling EDT does not hold the "
               "block of guid %lu for writing",
               (unsigned long)db);
  }
#endif
  (void)db;
}

void arts_db_sync_after_load_call(void) {}

#endif /* ARTS_DB_SYNC_MARKS */
