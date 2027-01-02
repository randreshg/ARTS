/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ARTS_EDT_CREATED_H
#define ARTS_EDT_CREATED_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#include "arts.h" /* arts_guid_t */
#include "arts/utils/shared.h"
#include "arts/utils/vector.h"

/* The blocks the EDT on this thread created and still holds (auto-acquire /
 * release path), found by the block's GUID in any order of releases.
 *
 * Each entry is one creator hold: the descriptor handle of a block this worker
 * created (one strong ref), through which the creator's release goes, under the
 * block's GUID from the entry's creation to its removal.  A creator's
 * operations on its own block name the descriptor it made, because the route
 * slot may hold another generation of the GUID until that descriptor installs.
 * After arts_db_downgrade_release the hold is a read hold: `read_only` is set
 * and `read` is the buffer reference that keeps the creator's bytes (NULL for a
 * block with no bytes); both are written and read only by the running EDT's
 * thread.
 *
 * An EDT holds at most one entry of a name: a block's name is issued again only
 * after its destroy round, and the holder's entry leaves the list at its
 * release or destroy.  A search relies on it.
 *
 * The entries are contiguous and in no order: a removal moves the last one into
 * the gap.  Up to ARTS_CREATED_SCAN_MAX of them a search scans the GUIDs.  The
 * list that grows past that gets an index, an open-addressing table from GUID
 * to position that holds exactly the entries, and keeps it until it is empty or
 * drained.  A drain, which takes from the back until the list is empty, ends
 * the index first, at the cost of clearing the table once; its takes then touch
 * no table.
 * A pointer to an entry is valid until the next track or removal.  Everything
 * here is the calling thread's. */
#define ARTS_CREATED_SCAN_MAX 16u

struct arts_created_db_s {
  arts_shared_ptr_t db;
  arts_shared_ptr_t read;
  arts_guid_t guid;
  bool read_only;
  /* While false, no live entry of the EDT's queue names the block for an
   * operation under this hold (arts_dep_acq_s's, of a slot): an entry left by
   * an earlier block of the name has had its effect. */
  bool named;
  /* Written by Debug builds only, for the check of `named`: such an entry was
   * live when the hold began. */
  bool renamed;
};

/* The index's first slot for `guid` in a table of 2^bits, bits in [1, 63].  A
 * block's GUIDs differ by multiples of their class's stride, which one
 * multiplication spreads badly for some strides; the fold and the second one
 * make every bit of the GUID reach the slot. */
static inline uint64_t arts_created_home(arts_guid_t guid, unsigned int bits) {
  const uint64_t odd = UINT64_C(0x9E3779B97F4A7C15);
  uint64_t x = (uint64_t)guid * odd;
  x ^= x >> 32;
  return (x * odd) >> (64u - bits);
}

/* Adds the hold on the block `guid` (the block's start, not NULL_GUID, naming
 * no entry of the list) whose descriptor `h` holds; h's ref moves into the
 * entry. */
void arts_created_track(arts_shared_ptr_t h, arts_guid_t guid);
/* The entry of the block `guid` (not NULL_GUID), or NULL. */
struct arts_created_db_s *arts_created_find(arts_guid_t guid);
/* Takes the entry of the block `guid` off the list into *out, its handles the
 * caller's.  False when there is none. */
bool arts_created_take(arts_guid_t guid, struct arts_created_db_s *out);
/* The drain's take: the last entry, the index ended; false when the list is
 * empty.  For a caller that takes until it is. */
bool arts_created_take_last(struct arts_created_db_s *out);
/* The entries themselves (struct arts_created_db_s), to read: another thread
 * may, once the owner has stopped. */
const arts_vector_t *arts_get_created_db_list(void);
/* Frees the thread's list and index, dropping the refs of every entry still in
 * it: only holds already released, or abandoned with their task, reach here. */
void arts_created_cleanup(void);

#ifndef NDEBUG
/* How many entries' names the last search of the thread compared. */
uint64_t arts_created_compared(void);
/* Whether the list and its index agree and no name has two entries: no index up
 * to the scan's bound unless the list grew past it, a table of at least twice
 * the entries holding each at its position and nothing else, an empty table or
 * none otherwise.  In *in_use the slots of the index in use (0: none) and in
 * *held the slots the thread holds allocated; either may be NULL. */
bool arts_created_check(uint64_t *in_use, uint64_t *held);
#endif

#ifdef __cplusplus
}
#endif
#endif /* ARTS_EDT_CREATED_H */
