/* SPDX-License-Identifier: Apache-2.0 */
#include "arts/edt_created.h"

#include "arts/defs.h"
#include "arts/utils/malloc.h"

#include <assert.h>
#include <string.h>

/* The smallest table holds the first list that outgrows the scan at most half
 * full; a table above CREATED_KEEP_SLOTS is not kept past its list. */
#define CREATED_MIN_BITS 6u
#define CREATED_KEEP_SLOTS 1024u

static_assert((1u << CREATED_MIN_BITS) >= 2u * (ARTS_CREATED_SCAN_MAX + 1u),
              "the smallest index is at most half full");

/* A slot is empty while `guid` is NULL_GUID, which names no block. */
struct created_slot_s {
  arts_guid_t guid;
  uint64_t at;
};

/* `slots` (2^bits of them) is all empty while `on` is false. */
struct created_index_s {
  struct created_slot_s *slots;
  unsigned int bits;
  bool on;
};

static ARTS_THREAD_LOCAL_IE arts_vector_t created_list = {0};
static ARTS_THREAD_LOCAL_IE struct created_index_s created_index = {0};

#ifndef NDEBUG
static ARTS_THREAD_LOCAL_IE uint64_t created_compared;
/* Whether the last check found the table of an index that is off all empty; it
 * stays so until an index is built. */
static ARTS_THREAD_LOCAL_IE bool created_off_table_checked;
#define CREATED_COMPARED_SET(n) (created_compared = (n))
#define CREATED_COMPARED_ADD() (created_compared++)

uint64_t arts_created_compared(void) { return created_compared; }
#else
#define CREATED_COMPARED_SET(n) ((void)0)
#define CREATED_COMPARED_ADD() ((void)0)
#endif

static inline struct arts_created_db_s *created_entries(void) {
  return (struct arts_created_db_s *)arts_vector_at(&created_list, 0);
}

static inline uint64_t created_mask(void) {
  return (UINT64_C(1) << created_index.bits) - 1u;
}

static void created_index_insert(arts_guid_t guid, uint64_t at) {
  uint64_t mask = created_mask();
  uint64_t i = arts_created_home(guid, created_index.bits);
  while (created_index.slots[i].guid != NULL_GUID) {
    i = (i + 1u) & mask;
  }
  created_index.slots[i] = (struct created_slot_s){.guid = guid, .at = at};
}

/* The slot of the entry at `at`, named `guid`; NULL when the table has none. */
static struct created_slot_s *created_index_slot(arts_guid_t guid,
                                                 uint64_t at) {
  uint64_t mask = created_mask();
  for (uint64_t i = arts_created_home(guid, created_index.bits);
       created_index.slots[i].guid != NULL_GUID; i = (i + 1u) & mask) {
    if (created_index.slots[i].guid == guid &&
        created_index.slots[i].at == at) {
      return &created_index.slots[i];
    }
  }
  return NULL;
}

/* Backward-shift deletion: each later slot of the run whose home does not lie
 * after the hole moves into it, so that no search meets an empty slot before
 * what it looks for. */
static void created_index_erase(const struct created_slot_s *slot) {
  struct created_slot_s *slots = created_index.slots;
  uint64_t mask = created_mask();
  uint64_t hole = (uint64_t)(slot - slots);
  for (uint64_t i = (hole + 1u) & mask; slots[i].guid != NULL_GUID;
       i = (i + 1u) & mask) {
    uint64_t home = arts_created_home(slots[i].guid, created_index.bits);
    if (((i - home) & mask) >= ((i - hole) & mask)) {
      slots[hole] = slots[i];
      hole = i;
    }
  }
  slots[hole].guid = NULL_GUID;
}

/* Turns the index on over the list's `count` entries, in a table of at least
 * twice as many slots. */
static void created_index_build(uint64_t count) {
  unsigned int bits = CREATED_MIN_BITS;
  while ((UINT64_C(1) << bits) < 2u * count) {
    bits++;
  }
  if (created_index.slots == NULL || created_index.bits < bits) {
    arts_free(created_index.slots);
    created_index.slots = (struct created_slot_s *)arts_calloc(
        (size_t)1 << bits, sizeof(struct created_slot_s));
    created_index.bits = bits;
  }
  created_index.on = true;
#ifndef NDEBUG
  created_off_table_checked = false;
#endif
  const struct arts_created_db_s *entries = created_entries();
  for (uint64_t i = 0; i < count; i++) {
    created_index_insert(entries[i].guid, i);
  }
}

void arts_created_track(arts_shared_ptr_t h, arts_guid_t guid) {
  if (created_list.element_size == 0) {
    arts_vector_init(&created_list, sizeof(struct arts_created_db_s), 8);
  }
  /* The index finds a second entry of a name at once; the check covers the
   * list without one. */
  assert((!created_index.on || arts_created_find(guid) == NULL) &&
         "an EDT holds one entry of a name");
  struct arts_created_db_s entry = {.db = h,
                                    .read = NULL,
                                    .guid = guid,
                                    .read_only = false,
                                    .named = false,
                                    .renamed = false};
  arts_vector_push(&created_list, &entry);
  uint64_t count = arts_vector_count(&created_list);
  if (!created_index.on) {
    if (count > ARTS_CREATED_SCAN_MAX) {
      created_index_build(count);
    }
  } else if (2u * count > created_mask() + 1u) {
    created_index_build(count);
  } else {
    created_index_insert(guid, count - 1u);
  }
}

struct arts_created_db_s *arts_created_find(arts_guid_t guid) {
  struct arts_created_db_s *entries = created_entries();
  CREATED_COMPARED_SET(0);
  if (created_index.on) {
    uint64_t mask = created_mask();
    for (uint64_t i = arts_created_home(guid, created_index.bits);
         created_index.slots[i].guid != NULL_GUID; i = (i + 1u) & mask) {
      CREATED_COMPARED_ADD();
      if (created_index.slots[i].guid == guid) {
        return &entries[created_index.slots[i].at];
      }
    }
    return NULL;
  }
  /* From the back: the newest block is the one most often released. */
  for (uint64_t i = arts_vector_count(&created_list); i > 0; i--) {
    CREATED_COMPARED_ADD();
    if (entries[i - 1u].guid == guid) {
      return &entries[i - 1u];
    }
  }
  return NULL;
}

/* Turns the index off.  Its table is all empty on return: freed above
 * CREATED_KEEP_SLOTS, else kept, cleared here unless the caller's removals have
 * emptied it. */
static void created_index_drop(bool emptied) {
  created_index.on = false;
  if (created_mask() + 1u > CREATED_KEEP_SLOTS) {
    arts_free(created_index.slots);
    created_index = (struct created_index_s){0};
  } else if (!emptied) {
    memset(created_index.slots, 0,
           (size_t)(created_mask() + 1u) * sizeof(struct created_slot_s));
  }
}

bool arts_created_take(arts_guid_t guid, struct arts_created_db_s *out) {
  const struct arts_created_db_s *entry = arts_created_find(guid);
  if (entry == NULL) {
    return false;
  }
  const struct arts_created_db_s *entries = created_entries();
  uint64_t at = (uint64_t)(entry - entries);
  uint64_t last = arts_vector_count(&created_list) - 1u;
  *out = entries[at];
  arts_vector_swap_remove(&created_list, at);
  if (!created_index.on) {
    return true;
  }
  struct created_slot_s *slot = created_index_slot(out->guid, at);
  assert(slot != NULL && "the removed entry has its slot");
  created_index_erase(slot);
  if (at != last) {
    struct created_slot_s *moved = created_index_slot(entries[at].guid, last);
    assert(moved != NULL && "the moved entry has its slot");
    moved->at = at;
  }
  if (last == 0) {
    created_index_drop(true);
  }
  return true;
}

bool arts_created_take_last(struct arts_created_db_s *out) {
  uint64_t count = arts_vector_count(&created_list);
  if (count == 0) {
    return false;
  }
  if (created_index.on) {
    created_index_drop(false);
  }
  *out = created_entries()[count - 1u];
  arts_vector_swap_remove(&created_list, count - 1u);
  return true;
}

const arts_vector_t *arts_get_created_db_list(void) { return &created_list; }

void arts_created_cleanup(void) {
  struct arts_created_db_s *entries = created_entries();
  for (uint64_t i = 0; i < arts_vector_count(&created_list); i++) {
    arts_shared_release(&entries[i].read);
    arts_shared_release(&entries[i].db);
  }
  arts_vector_free(&created_list);
  arts_free(created_index.slots);
  created_index = (struct created_index_s){0};
}

#ifndef NDEBUG
bool arts_created_check(uint64_t *in_use, uint64_t *held) {
  uint64_t slots = created_index.slots != NULL ? created_mask() + 1u : 0;
  if (in_use != NULL) {
    *in_use = created_index.on ? slots : 0;
  }
  if (held != NULL) {
    *held = slots;
  }
  uint64_t count = arts_vector_count(&created_list);
  const struct arts_created_db_s *entries = created_entries();
  for (uint64_t i = 0; i < count; i++) {
    if (entries[i].guid == NULL_GUID) {
      return false;
    }
    if (created_index.on) {
      /* Its own slot, and the first of its name in the run: no other entry
       * has the name. */
      if (created_index_slot(entries[i].guid, i) == NULL ||
          arts_created_find(entries[i].guid) != &entries[i]) {
        return false;
      }
    } else {
      for (uint64_t j = 0; j < i; j++) {
        if (entries[j].guid == entries[i].guid) {
          return false;
        }
      }
    }
  }
  if (!created_index.on) {
    if (count > ARTS_CREATED_SCAN_MAX) {
      return false;
    }
    if (created_off_table_checked) {
      return true;
    }
  }
  uint64_t used = 0;
  for (uint64_t i = 0; i < slots; i++) {
    used += created_index.slots[i].guid != NULL_GUID;
  }
  if (!created_index.on) {
    created_off_table_checked = used == 0;
    return used == 0;
  }
  return count != 0 && used == count && slots >= 2u * count;
}
#endif
