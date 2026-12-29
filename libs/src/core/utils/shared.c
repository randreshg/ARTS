/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_shared_ptr_t — atomic_shared_ptr via SPLIT REFERENCE COUNTING.
 * Williams "C++ Concurrency in Action" Sec. 7.2.4, with two refinements that
 * the textbook stack version handles structurally but a single atomic pointer
 * over a recycling allocator does not:
 *
 *   (1) GENERATION TAG (ABA).  The 16-byte DWCAS slot is {cb*, ext}, where
 *       ext = (generation << 16) | claims.  `generation` is bumped on every
 *       store/exchange/compare_exchange.  A control block freed (back to
 *       mimalloc) and recycled to the SAME address is reinstalled under a NEW
 *       generation, so a stalled load holding a stale {cb, ext} can never
 *       DWCAS-claim the recycled cb — what the old type-stable cb pool used to
 *       guarantee structurally.
 *
 *   (2) THE CLAIM IS THE REFERENCE.  A load DWCAS-bumps `claims` (no cb
 *       dereference — immune to a concurrent free) and returns: the claim it
 *       left in the slot is the reference its caller owns, given back like
 *       any other by count -= 1.  So the references of a cb a slot holds are
 *       split between its count and that slot's claims, and the count alone
 *       may stand below the references it was given back (a caller released
 *       a claim the count never received).  Whoever takes the cb out of the
 *       slot moves the slot's claims into the count in the one step that
 *       drops the slot's hold; a loader that finds the claims field half
 *       full moves that half early, so the field never carries into the
 *       generation.
 *
 *   (3) THE HOLD OUTWEIGHS THE CLAIMS.  count = refs + SHARED_HOLD * holds,
 *       where a hold is a slot the cb sits in, or was taken out of by a
 *       remover that has not yet moved the claims in.  SHARED_HOLD exceeds
 *       every claim one slot's field can stand for, so however many claims
 *       were given back early, count stays above zero while any hold is
 *       left: the cb is freed only by the step that takes count to exactly
 *       zero, with no hold left and every claim moved in and given back.
 *       This holds for a cb in several slots at once and for a cb stored
 *       again while an earlier removal of it is still unfinished.
 *
 * No type-stable pool ⇒ per-thread (NUMA-local) cb alloc/free scaling instead
 * of a single global pool head.
 */

#include "arts/utils/shared.h"

#include "arts/defs.h"         /* ARTS_ALIGNED / ARTS_CACHE_LINE_SIZE */
#include "arts/utils/malloc.h" /* arts_calloc_aligned / arts_free */
#include "arts/utils/stdatomic_compat.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One hold in count.  It must exceed the references the claims of one slot
 * can stand for (2^SHARED_CLAIMS_BITS): see (3) above. */
#define SHARED_HOLD_BITS 32
#define SHARED_HOLD ((int64_t)1 << SHARED_HOLD_BITS)

/* Every holder writes count; the words after it a holder only reads, and they
 * are written only before the cb is published, at its install and at its
 * retire (in a Debug build debug_slot also as the cb enters or leaves a slot).
 * The two groups lie on separate lines and a cb is aligned to a line, so no
 * write of a count, its own or a neighbour's, takes the line of the read
 * words. */
struct arts_shared_s {
  /* refs + SHARED_HOLD * holds, less the claims given back before they were
   * moved in; only the exact 0 frees.  Increments are relaxed (the caller
   * already holds or has pinned the cb); a change that can reach zero is
   * acq_rel, so the freer sees every holder's last use.  Moving a ref into
   * a hold, and a bulk move of claims, never reach zero. */
  ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE) _Atomic(int64_t) count;
  ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE) void *object;
  void (*deleter)(void *);
  _Atomic(uint64_t) tag; /* identity stamp — see shared.h */
  /* The route slot this cb was installed into (shared.h).  NULL from make
   * until the winning install's release store, which follows its install CAS
   * and precedes its drain; only that winner writes it, and never again.
   * Every load is acquire, so a reader that sees the slot sees the install
   * and what preceded it, and a holder whose count predates the install
   * reads NULL until that store. */
  _Atomic(void *) home;
#ifndef NDEBUG
  /* The slot the cb is being or was last installed into, NULL once taken out
   * of it: what arts_shared_debug_refs reads the cb's claims from.  Written
   * by an installer while it still owns the reference it installs, and by
   * the remover before it lets go of the hold.  A value for a check,
   * ordering nothing. */
  _Atomic(_Atomic(arts_shared_slot_t) *) debug_slot;
#endif
};

_Static_assert(offsetof(struct arts_shared_s, count) == 0 &&
                   offsetof(struct arts_shared_s, object) ==
                       ARTS_CACHE_LINE_SIZE,
               "count lies alone on the cb's first line");
_Static_assert(sizeof(struct arts_shared_s) == 2 * ARTS_CACHE_LINE_SIZE &&
                   _Alignof(struct arts_shared_s) == ARTS_CACHE_LINE_SIZE,
               "a cb is two whole lines");

#ifndef NDEBUG
static void shared_debug_in(struct arts_shared_s *cb,
                            _Atomic(arts_shared_slot_t) *slot) {
  atomic_store_explicit(&cb->debug_slot, slot, memory_order_relaxed);
}
static void shared_debug_out(struct arts_shared_s *cb,
                             _Atomic(arts_shared_slot_t) *slot) {
  _Atomic(arts_shared_slot_t) *in = slot;
  (void)atomic_compare_exchange_strong_explicit(
      &cb->debug_slot, &in, NULL, memory_order_relaxed, memory_order_relaxed);
}
#else
#define shared_debug_in(cb, slot) ((void)0)
#define shared_debug_out(cb, slot) ((void)0)
#endif

/* ext = (generation << 16) | claims. */
#define SHARED_CLAIMS_BITS 16
/* The claims a loader moves into the count at once when it finds that many in
 * the field: the other half is room for the loads in flight meanwhile, one a
 * thread, so the field cannot carry.  A unit test compiles this file with a
 * smaller number, so that the move happens every few loads. */
#ifndef SHARED_CLAIMS_FOLD
#define SHARED_CLAIMS_FOLD ((uint64_t)1 << (SHARED_CLAIMS_BITS - 1))
#endif
_Static_assert(SHARED_CLAIMS_FOLD >= 1 &&
                   SHARED_CLAIMS_FOLD <=
                       ((uint64_t)1 << (SHARED_CLAIMS_BITS - 1)),
               "a move of claims leaves half the field for loads in flight");
_Static_assert(SHARED_CLAIMS_BITS < SHARED_HOLD_BITS,
               "one hold outweighs the claims of one slot");
static inline uint64_t shared_claims(uint64_t ext) { return ext & 0xFFFFu; }
static inline uint64_t shared_gen(uint64_t ext) {
  return ext >> SHARED_CLAIMS_BITS;
}
/* The ext to install on a store: bump the generation, reset claims to 0. */
static inline uint64_t shared_next_gen_ext(uint64_t ext) {
  return (shared_gen(ext) + 1u) << SHARED_CLAIMS_BITS;
}

/* fetch_add `delta` onto count; free on the transition to exactly 0. */
static void shared_count_add(struct arts_shared_s *cb, int64_t delta) {
  int64_t prev =
      atomic_fetch_add_explicit(&cb->count, delta, memory_order_acq_rel);
  if (prev + delta == 0) {
    if (cb->deleter) {
      cb->deleter(cb->object);
    }
    arts_free(cb);
  }
}

/* ── Local API (single-owner) ──────────────────────────────────────────── */

arts_shared_ptr_t arts_shared_make(void *object, void (*deleter)(void *)) {
  /* The standalone shared-ptr unit tests are library-independent and shim
   * arts_calloc_aligned/arts_free; the zero-init is also a cheap safety net
   * before the fields are set below. */
  struct arts_shared_s *cb = (struct arts_shared_s *)arts_calloc_aligned(
      1, sizeof(struct arts_shared_s), ARTS_CACHE_LINE_SIZE);
  atomic_store_explicit(&cb->count, 1, memory_order_relaxed); /* refs=1 */
  atomic_store_explicit(&cb->home, NULL, memory_order_relaxed);
  cb->object = object;
  cb->deleter = deleter;
  return cb;
}

arts_shared_ptr_t arts_shared_copy(arts_shared_ptr_t b) {
  if (!b) {
    return NULL;
  }
  /* The caller's reference keeps the cb alive; a plain add is safe. */
  atomic_fetch_add_explicit(&b->count, 1, memory_order_relaxed);
  return b;
}

void arts_shared_release(arts_shared_ptr_t *p) {
  arts_shared_ptr_t cb = *p;
  if (!cb) {
    return;
  }
  *p = NULL;
  shared_count_add(cb, -1);
}

void arts_shared_abandon(arts_shared_ptr_t *p) {
  arts_shared_ptr_t cb = *p;
  if (!cb) {
    return;
  }
  *p = NULL;
  /* Unpublished cb (refs == 1, never stored/copied): free WITHOUT running the
   * deleter — the wrapped object stays owned by the caller. */
  arts_free(cb);
}

void *arts_shared_get(arts_shared_ptr_t p) { return p ? p->object : NULL; }

#ifdef ARTS_DEBUG_TEARDOWN
void (*arts_shared_deleter(arts_shared_ptr_t p))(void *) {
  return p ? p->deleter : NULL;
}
#endif

/* Relaxed on both sides: publication order rides the slot.  The stamp
 * happens before the release-CAS that publishes the cb into a slot (in the
 * installing thread's own order, or through the parking of a create that
 * another thread's drain installs), and a reader's tag load is sequenced
 * after the acquire load that pinned the cb out of that slot, or after the
 * acquire load of its home that saw the install's store, so either pairing
 * carries the stamp across. */
void arts_shared_set_tag(arts_shared_ptr_t p, uint64_t tag) {
  atomic_store_explicit(&p->tag, tag, memory_order_relaxed);
}

uint64_t arts_shared_tag(arts_shared_ptr_t p) {
  return atomic_load_explicit(&p->tag, memory_order_relaxed);
}

void arts_shared_set_home(arts_shared_ptr_t p, void *home) {
  atomic_store_explicit(&p->home, home, memory_order_release);
}

void *arts_shared_home(arts_shared_ptr_t p) {
  return atomic_load_explicit(&p->home, memory_order_acquire);
}

#ifndef NDEBUG
/* count less its holds, plus the claims of the slot the cb sits in. */
int64_t arts_shared_debug_refs(arts_shared_ptr_t p) {
  int64_t n = atomic_load_explicit(&p->count, memory_order_relaxed);
  int64_t holds = (n + SHARED_HOLD / 2) >> SHARED_HOLD_BITS;
  int64_t refs = n - holds * SHARED_HOLD;
  _Atomic(arts_shared_slot_t) *slot =
      atomic_load_explicit(&p->debug_slot, memory_order_relaxed);
  if (slot != NULL) {
    arts_shared_slot_t cur = atomic_load_explicit(slot, memory_order_acquire);
    if (cur.cb == p) {
      refs += (int64_t)shared_claims(cur.ext);
    }
  }
  return refs;
}
#endif

/* ── Atomic slot API (multi-thread shared) ─────────────────────────────── */

/* Move SHARED_CLAIMS_FOLD of the slot's claims into the count: count first,
 * so that the references are never in neither.  `cur` is the slot as the
 * caller's claim left it; the caller's reference keeps cb from being freed,
 * so a slot that holds this address holds this cb, in whichever of its stays
 * there, and claims of any stay may be the ones moved.  When the slot holds
 * another cb or fewer claims (a remover moved every claim in itself, or
 * another loader made this move) the addition is taken back; the caller's
 * reference keeps that from reaching zero. */
static void shared_fold_claims(_Atomic(arts_shared_slot_t) *slot,
                               arts_shared_slot_t cur) {
  struct arts_shared_s *cb = cur.cb;
  atomic_fetch_add_explicit(&cb->count, (int64_t)SHARED_CLAIMS_FOLD,
                            memory_order_relaxed);
  while (cur.cb == cb && shared_claims(cur.ext) >= SHARED_CLAIMS_FOLD) {
    arts_shared_slot_t less = {cb, cur.ext - SHARED_CLAIMS_FOLD};
    if (atomic_compare_exchange_weak_explicit(
            slot, &cur, less, memory_order_acq_rel, memory_order_acquire)) {
      return;
    }
  }
  atomic_fetch_sub_explicit(&cb->count, (int64_t)SHARED_CLAIMS_FOLD,
                            memory_order_relaxed);
}

arts_shared_ptr_t arts_shared_slot_load(_Atomic(arts_shared_slot_t) *slot) {
  arts_shared_slot_t cur = atomic_load_explicit(slot, memory_order_acquire);
  arts_shared_slot_t claimed;
  /* Claim: DWCAS claims++ (pure slot CAS, no cb dereference). */
  for (;;) {
    if (cur.cb == NULL) {
      return NULL;
    }
    claimed = (arts_shared_slot_t){cur.cb, cur.ext + 1u};
    assert(shared_claims(claimed.ext) != 0);
    if (atomic_compare_exchange_weak_explicit(
            slot, &cur, claimed, memory_order_acq_rel, memory_order_acquire)) {
      break;
    }
    /* cur reloaded by the failed CAS — retry. */
  }
  if (shared_claims(claimed.ext) >= SHARED_CLAIMS_FOLD) {
    shared_fold_claims(slot, claimed);
  }
  return claimed.cb; /* the claim left in the slot is the caller's reference */
}

/* Install new_val into the slot (one of new_val's refs becomes the slot hold,
 * bumping the generation) and return the displaced value.  Caller has already
 * turned that ref into the hold (or new_val is NULL).  Shared by
 * store/exchange. */
static arts_shared_slot_t shared_slot_install(_Atomic(arts_shared_slot_t) *slot,
                                              arts_shared_ptr_t new_val) {
  arts_shared_slot_t cur = atomic_load_explicit(slot, memory_order_acquire);
  for (;;) {
    arts_shared_slot_t desired = {new_val, shared_next_gen_ext(cur.ext)};
    if (atomic_compare_exchange_weak_explicit(
            slot, &cur, desired, memory_order_acq_rel, memory_order_acquire)) {
      if (cur.cb != NULL) {
        shared_debug_out(cur.cb, slot);
      }
      return cur; /* the displaced value. */
    }
    /* cur reloaded — retry. */
  }
}

void arts_shared_slot_store(_Atomic(arts_shared_slot_t) *slot,
                            arts_shared_ptr_t new_val) {
  if (new_val != NULL) {
    /* One of new_val's refs becomes the slot hold. */
    atomic_fetch_add_explicit(&new_val->count, SHARED_HOLD - 1,
                              memory_order_relaxed);
    shared_debug_in(new_val, slot);
  }
  arts_shared_slot_t old = shared_slot_install(slot, new_val);
  if (old.cb != NULL) {
    /* old leaves the slot: its claims move into the count as the hold goes;
     * free if no reference is left. */
    shared_count_add(old.cb, (int64_t)shared_claims(old.ext) - SHARED_HOLD);
  }
}

arts_shared_ptr_t arts_shared_slot_exchange(_Atomic(arts_shared_slot_t) *slot,
                                            arts_shared_ptr_t new_val) {
  if (new_val != NULL) {
    atomic_fetch_add_explicit(&new_val->count, SHARED_HOLD - 1,
                              memory_order_relaxed);
    shared_debug_in(new_val, slot);
  }
  arts_shared_slot_t old = shared_slot_install(slot, new_val);
  if (old.cb != NULL) {
    /* The claims move in and the hold becomes the reference handed to the
     * caller, which keeps this from reaching zero. */
    atomic_fetch_add_explicit(&old.cb->count,
                              (int64_t)shared_claims(old.ext) - SHARED_HOLD + 1,
                              memory_order_relaxed);
  }
  return old.cb;
}

bool arts_shared_slot_compare_exchange(_Atomic(arts_shared_slot_t) *slot,
                                       arts_shared_ptr_t expected,
                                       arts_shared_ptr_t new_val) {
  arts_shared_slot_t cur = atomic_load_explicit(slot, memory_order_acquire);
  bool hold_set = false;
  for (;;) {
    if (cur.cb != expected) {
      if (hold_set) {
        /* We tentatively set new_val's hold but the slot drifted off expected;
         * undo so new_val stays a plain caller handle. */
        atomic_fetch_sub_explicit(&new_val->count, SHARED_HOLD - 1,
                                  memory_order_relaxed);
        shared_debug_out(new_val, slot);
      }
      return false; /* mismatch — leave slot + both refs untouched. */
    }
    if (new_val != NULL && !hold_set) {
      atomic_fetch_add_explicit(&new_val->count, SHARED_HOLD - 1,
                                memory_order_relaxed);
      shared_debug_in(new_val, slot);
      hold_set = true;
    }
    arts_shared_slot_t desired = {new_val, shared_next_gen_ext(cur.ext)};
    if (atomic_compare_exchange_weak_explicit(
            slot, &cur, desired, memory_order_acq_rel, memory_order_acquire)) {
      /* expected left the slot: its claims move in as the hold goes.  The
       * caller keeps its OWN ref on expected (pinned it against ABA), released
       * separately, so this does not free expected from under the caller.
       * expected == NULL is install-into-empty (CAS NULL→new_val): nothing left
       * the slot, so there is no hold to drop. */
      if (expected != NULL) {
        shared_debug_out(expected, slot);
        shared_count_add(expected,
                         (int64_t)shared_claims(cur.ext) - SHARED_HOLD);
      }
      return true;
    }
    /* CAS failed; cur reloaded.  If only claims/generation changed (cb still
     * expected) the loop retries the install; if cb changed it bails above. */
  }
}

bool arts_shared_slot_peek_empty(_Atomic(arts_shared_slot_t) *slot,
                                 uint64_t *ext) {
  arts_shared_slot_t cur = atomic_load_explicit(slot, memory_order_acquire);
  if (cur.cb != NULL) {
    return false;
  }
  *ext = cur.ext;
  return true;
}

bool arts_shared_slot_install_empty(_Atomic(arts_shared_slot_t) *slot,
                                    uint64_t ext, arts_shared_ptr_t new_val) {
  /* An empty slot carries no claims (a load never claims NULL), so its word
   * changes only by a store or an exchange; one strong CAS decides. */
  arts_shared_slot_t expected = {NULL, ext};
  arts_shared_slot_t desired = {new_val, shared_next_gen_ext(ext)};
  if (new_val != NULL) {
    atomic_fetch_add_explicit(&new_val->count, SHARED_HOLD - 1,
                              memory_order_relaxed);
    shared_debug_in(new_val, slot);
  }
  if (atomic_compare_exchange_strong_explicit(
          slot, &expected, desired, memory_order_acq_rel,
          memory_order_acquire)) {
    return true;
  }
  if (new_val != NULL) {
    atomic_fetch_sub_explicit(&new_val->count, SHARED_HOLD - 1,
                              memory_order_relaxed);
    shared_debug_out(new_val, slot);
  }
  return false;
}
