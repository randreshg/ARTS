/* SPDX-License-Identifier: Apache-2.0
 *
 * The two calls around a synchronizing atomic (arts_db_sync_before_store,
 * arts_db_sync_after_load; arts.h), and the rank's marks.
 *
 * A mark says that its maker's EDT has operations open which were issued
 * before a store a reader may see.  The store-side call makes one and appends
 * its end to the caller's queue (edt_queue.h) as an operation, so a mark ends
 * once every earlier entry of its maker is retired.  A new mark's maker waits
 * for the mark it replaced, so the rank's newest mark ends after every mark
 * made before it, and whoever waits for the newest waits for all.  A wait is an
 * open cut of the waiter's queue: no call waits.
 */

#ifndef ARTS_DB_SYNC_H
#define ARTS_DB_SYNC_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts.h"      /* ARTS_DB_SYNC_OUTSTANDING_BITS */
#include "arts/defs.h" /* ARTS_ALIGNED_MAX */
#include "arts/utils/lockfree_lifo.h"
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"

#include <stdint.h>

#if !defined(ARTS_VALIDITY_VAL) && !defined(ARTS_VALIDITY_INV) &&              \
    !defined(ARTS_VALIDITY_EXCL) && !defined(ARTS_VALIDITY_FLUSH)
#error "the per-EDT queue's layout depends on the cell"
#endif

/* The cells where another EDT of the rank can read a word of a block before an
 * earlier publication of the word's writer is complete: those whose write half
 * opens a record of the EDT's queue (ARTS_CUT_*) while the write right stays
 * on the rank or leaves without it.  An arm that comes to open one belongs
 * here.  FLUSH opens records too, but there the program orders every pair of a
 * block's write holds. */
#if defined(ARTS_VALIDITY_INV) ||                                              \
    (defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_HOME))
#define ARTS_DB_SYNC_MARKS
#endif

/* The bits of arts_db_sync_unannounced, which an EDT's own thread alone
 * accesses.  UNANNOUNCED clear implies that the EDT installed on the thread has
 * nothing of its own to announce: it has no queue, or its queue's `appended`
 * equals `sync_marked` or `retired`.  Set at each append and, for an EDT whose
 * queue another thread opened before its body, at its install on the thread.
 * CHECKED is set for good where the runtime checks each store-side call. */
#define ARTS_DB_SYNC_UNANNOUNCED 1u
#define ARTS_DB_SYNC_CHECKED 2u

/* The word arts_db_sync_outstanding points to, static, on a line no write but
 * its own touches. */
struct arts_db_sync_outstanding_s {
  /* [made:36 | open:28]: the marks ever put into the slot, and those not ended.
   * A maker adds to both after its exchange, with release: who reads a count
   * with acquire and then the slot finds the last counted mark or a later one.
   * An end takes one from `open` as its last write, with release: who reads
   * open 0 has what every counted mark stood for.  0 for good in a cell without
   * marks. */
  _Atomic(uint64_t) made_open;
} ARTS_ALIGNED_MAX;

#ifdef ARTS_DB_SYNC_MARKS

struct arts_edt_queue_s;

/* Owned by an arts_shared_ptr_t: one count for the rank's slot, one for the
 * maker's end entry (in its captured arguments), one for each wait's record
 * (held.pin); freed at the last. */
struct arts_db_sync_mark_s {
  /* The waiters: NULL, the newest wait's node, or the ended value, once and
   * for good.  Written by mark_push's CAS and mark_close's exchange alone, both
   * acq_rel; a load that may read the ended value is acquire, since its reader
   * goes on without waiting.  Not an arts_lf_stack_t, whose drain would open an
   * ended mark again. */
  _Atomic(arts_lf_link_t *) wait_head;
  /* The queue the end entry is in.  Plain: written before the exchange that
   * publishes the mark.  A caller compares it only with its own queue as read
   * before its claim or exchange of the slot: queue blocks are freed and their
   * addresses come back, but a mark leaves the slot's reach (cleared, or
   * replaced before its maker's failed clear) before its maker's queue is
   * freed. */
  const struct arts_edt_queue_s *maker;
};

/* The rank's one place, static; the word of arts_db_sync_outstanding counts
 * its marks. */
struct arts_db_sync_place_s {
  /* The last mark made, or NULL once it has ended.  Written by a maker's
   * exchange and by the clear at a mark's end, a CAS from that mark. */
  _Atomic(arts_shared_slot_t) newest;
} ARTS_ALIGNED_MAX;

#define ARTS_DB_SYNC_OPEN_MASK                                                 \
  ((UINT64_C(1) << ARTS_DB_SYNC_OUTSTANDING_BITS) - 1u)
#define ARTS_DB_SYNC_OPEN(word) ((word) & ARTS_DB_SYNC_OPEN_MASK)
#define ARTS_DB_SYNC_MADE(word) ((word) >> ARTS_DB_SYNC_OUTSTANDING_BITS)

/* Empties the place, at the rank's end, after every other thread stopped and
 * the route tables were swept. */
void arts_db_sync_teardown(void);

#ifdef ARTS_DEBUG_TEARDOWN
/* The teardown walk's rule, after every other thread stopped: with no entry of
 * any queue live, no mark is open and the slot is empty.  Returns the
 * violations, printed as one QUIESCENCE-DEBUG line. */
unsigned int arts_db_sync_debug_check(void);
#endif

#else /* !ARTS_DB_SYNC_MARKS */

static inline void arts_db_sync_teardown(void) {}
#ifdef ARTS_DEBUG_TEARDOWN
static inline unsigned int arts_db_sync_debug_check(void) { return 0u; }
#endif

#endif /* ARTS_DB_SYNC_MARKS */

#ifdef __cplusplus
}
#endif

#endif /* ARTS_DB_SYNC_H */
