/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_dep_sort_and_classify — the acquire engine's one alias rule, driven
 * directly on synthetic dependence vectors.
 *
 * An EDT acquires each distinct block ONCE, and any word of a block names it.
 * The engine decides that before anything fires: it records every slot's
 * START (the start of the block its word names for a slot it acquires, the
 * word itself for any other), orders the deps by start (so same-block slots
 * are adjacent, whichever of the block's words they name, and a serialized
 * walk takes blocks in one global order) with the strongest mode first inside
 * a block and ties keeping slot order, then names the first slot of each
 * block's group the OWNER of that block's single acquisition and every later
 * slot naming it an ALIAS, in the slot's acquire record.  Slots that acquire
 * nothing — a NULL GUID, a value slot (DB_MODE_SCALAR, whatever its word), a
 * slot already carrying a pointer — are neither, and their alias bit must
 * come back exactly as it went in.  A word of 1 to 63 in a read or write slot
 * has the start NULL_GUID: it opens a group of its own like any other block's.
 * The expected starts are computed here from the class's stride and never
 * from arts_db_start.
 *
 * The function is pure: no runtime state, no allocation, no dispatch.  So this
 * test links the real symbol out of the per-config static libarts and calls it
 * on stack arrays; the runtime is never started, and the answers below are the
 * same in every build configuration.
 */

#include "arts.h" /* arts_edt_dep_t, DB_MODE_*, NULL_GUID */
#include "arts/db.h" /* arts_dep_sort_and_classify, struct arts_dep_acq_s */
#include "arts/gas/guid.h" /* arts_db_name_make, ARTS_GUID_MAKE_FLAT */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_DEPS 8u

static int failures;

static arts_guid_t db_guid(uint64_t slot) {
  return arts_db_name_make(0u, 0u, slot);
}

/* A start of class `cls` (stride above 64 from class 2 on). */
static arts_guid_t class_guid(unsigned int cls, uint64_t slot) {
  return arts_db_name_make(0u, cls, slot);
}

/* The class's stride in bytes, by the definition alone. */
static uint64_t own_stride(unsigned int cls) {
  unsigned int e = cls >> 5, m = cls & 31u;
  uint64_t granules = e ? (uint64_t)(32u + m) << (e - 1u) : (uint64_t)m;
  return cls == 0 ? 64u : granules * 64u;
}

/* The start of the block `w` names: the word less its offset in the block,
 * the position's remainder by the class's stride. */
static arts_guid_t own_start(arts_guid_t w) {
  unsigned int cls = (unsigned int)(((uint64_t)w >> 42) & 1023u);
  uint64_t pos = (uint64_t)w & (((uint64_t)1 << 42) - 1u);
  return (arts_guid_t)((uint64_t)w - pos % own_stride(cls));
}

/* The slot's recorded start by the engine's rule. */
static arts_guid_t own_slot_start(const arts_edt_dep_t *d) {
  bool acquired = d->guid != NULL_GUID && d->mode != DB_MODE_NULL &&
                  d->mode != DB_MODE_SCALAR && d->ptr == NULL;
  return acquired ? own_start(d->guid) : d->guid;
}

static arts_guid_t event_guid(uint64_t key) {
  return ARTS_GUID_MAKE_FLAT(ARTS_GUID_EVENT, 0u, key);
}

static unsigned int strength(arts_db_access_mode_t mode) {
  if (mode == DB_MODE_RW) {
    return 2u;
  }
  return mode == DB_MODE_RO ? 1u : 0u;
}

/* The visit order from the slots' starts alone: ascending as signed integers,
 * the stronger mode first among equal starts, slot order among equal modes. */
static void expected_order(const arts_edt_dep_t *depv, uint32_t depc,
                           uint32_t *out) {
  bool used[MAX_DEPS] = {false};
  for (uint32_t k = 0; k < depc; k++) {
    uint32_t best = depc;
    for (uint32_t i = 0; i < depc; i++) {
      if (used[i]) {
        continue;
      }
      if (best == depc) {
        best = i;
        continue;
      }
      intptr_t wi = (intptr_t)own_slot_start(&depv[i]),
               wb = (intptr_t)own_slot_start(&depv[best]);
      if (wi < wb || (wi == wb && strength(depv[i].mode) >
                                      strength(depv[best].mode))) {
        best = i;
      }
    }
    used[best] = true;
    out[k] = best;
  }
}

/* Run one case and compare both answers: the visit order and, per slot, the
 * owner/alias verdict.  `want_alias` uses -1 for "the classifier must not touch
 * this slot" — the slot goes in pre-set to the opposite of what a classified
 * slot would get (`preset`), so a stray write shows up. */
static void check(const char *name, const arts_edt_dep_t *depv,
                  const bool *preset, uint32_t depc,
                  const uint32_t *want_sorted, const int *want_alias) {
  uint32_t got[MAX_DEPS];
  struct arts_dep_acq_s acq[MAX_DEPS];
  memset(acq, 0, sizeof(acq));
  for (uint32_t i = 0; i < depc; i++) {
    acq[i].alias = preset != NULL && preset[i];
  }
  arts_dep_sort_and_classify(depv, acq, depc, got);
  for (uint32_t i = 0; i < depc; i++) {
    if (acq[i].start != own_slot_start(&depv[i])) {
      (void)fprintf(stderr,
                    "FAIL dep_alias_classify[%s]: slot %u start %lx want %lx\n",
                    name, i, (unsigned long)acq[i].start,
                    (unsigned long)own_slot_start(&depv[i]));
      failures++;
    }
  }
  for (uint32_t k = 0; k < depc; k++) {
    if (got[k] != want_sorted[k]) {
      (void)fprintf(stderr,
                    "FAIL dep_alias_classify[%s]: order[%u] got %u want %u\n",
                    name, k, got[k], want_sorted[k]);
      failures++;
    }
  }
  for (uint32_t i = 0; i < depc; i++) {
    bool before = preset != NULL && preset[i];
    bool want = (want_alias[i] < 0) ? before : (want_alias[i] != 0);
    if (acq[i].alias != want) {
      (void)fprintf(stderr,
                    "FAIL dep_alias_classify[%s]: slot %u alias=%d want %d%s\n",
                    name, i, (int)acq[i].alias, (int)want,
                    want_alias[i] < 0 ? " (must be untouched)" : "");
      failures++;
    }
  }
}

int main(void) {
  const arts_guid_t g1 = db_guid(0x11u);
  const arts_guid_t g2 = db_guid(0x22u); /* g1 < g2: same kind and rank */

  /* Two write slots on one block: the first is the acquisition, the second
   * aliases it.  Order is already slot order — the tie keeps it. */
  {
    arts_edt_dep_t d[2];
    memset(d, 0, sizeof(d));
    d[0].guid = g1;
    d[0].mode = DB_MODE_RW;
    d[1].guid = g1;
    d[1].mode = DB_MODE_RW;
    const uint32_t order[2] = {0u, 1u};
    const int alias[2] = {0, 1};
    check("rw+rw", d, NULL, 2u, order, alias);
  }

  /* Declared read first, written second.  The WRITE must own the acquisition
   * whatever its slot index: a write released as a read is not exclusive, and
   * where the release is what carries the bytes home it is dropped. */
  {
    arts_edt_dep_t d[2];
    memset(d, 0, sizeof(d));
    d[0].guid = g1;
    d[0].mode = DB_MODE_RO;
    d[1].guid = g1;
    d[1].mode = DB_MODE_RW;
    const uint32_t order[2] = {1u, 0u};
    const int alias[2] = {1, 0};
    check("ro+rw", d, NULL, 2u, order, alias);
  }

  /* Read, write, read: one owner in the middle, two aliases, and the two reads
   * keep their slot order behind it. */
  {
    arts_edt_dep_t d[3];
    memset(d, 0, sizeof(d));
    d[0].guid = g1;
    d[0].mode = DB_MODE_RO;
    d[1].guid = g1;
    d[1].mode = DB_MODE_RW;
    d[2].guid = g1;
    d[2].mode = DB_MODE_RO;
    const uint32_t order[3] = {1u, 0u, 2u};
    const int alias[3] = {1, 0, 1};
    check("ro+rw+ro", d, NULL, 3u, order, alias);
  }

  /* Two blocks interleaved: the sort gathers each block's slots, and each block
   * gets its own owner — a block's classification never depends on another's. */
  {
    arts_edt_dep_t d[4];
    memset(d, 0, sizeof(d));
    d[0].guid = g1;
    d[0].mode = DB_MODE_RO;
    d[1].guid = g2;
    d[1].mode = DB_MODE_RW;
    d[2].guid = g1;
    d[2].mode = DB_MODE_RW;
    d[3].guid = g2;
    d[3].mode = DB_MODE_RO;
    const uint32_t order[4] = {2u, 0u, 1u, 3u};
    const int alias[4] = {1, 0, 0, 1};
    check("two blocks", d, NULL, 4u, order, alias);
  }

  /* A NULL GUID and two value slots (DB_MODE_SCALAR), one naming a block and
   * one carrying an event's GUID, acquire nothing: they are neither owner nor
   * alias, and a value slot naming a block does not open that block's group
   * either — the write below is still the block's first acquiring slot, hence
   * its owner.  The visit order is computed from the slot words as signed
   * integers, then the mode's strength. */
  {
    arts_edt_dep_t d[5];
    memset(d, 0, sizeof(d));
    d[0].guid = NULL_GUID;
    d[0].mode = DB_MODE_RO;
    d[1].guid = g1;
    d[1].mode = DB_MODE_SCALAR;
    d[2].guid = event_guid(0x33u);
    d[2].mode = DB_MODE_SCALAR;
    d[3].guid = g1;
    d[3].mode = DB_MODE_RW;
    d[4].guid = g1;
    d[4].mode = DB_MODE_RO;
    const bool preset[5] = {true, true, true, true, false};
    uint32_t order[5];
    expected_order(d, 5u, order);
    const int alias[5] = {-1, -1, -1, 0, 1};
    check("unacquired slots", d, preset, 5u, order, alias);
  }

  /* A slot already carrying a pointer is not part of the acquisition the
   * engine is about to make — and the next slot naming the block is that
   * acquisition's owner, not an alias of a slot that acquires nothing. */
  {
    arts_edt_dep_t d[2];
    unsigned int storage = 0u;
    memset(d, 0, sizeof(d));
    d[0].guid = g1;
    d[0].mode = DB_MODE_RO;
    d[0].ptr = &storage;
    d[1].guid = g1;
    d[1].mode = DB_MODE_RO;
    const bool preset[2] = {true, false};
    const uint32_t order[2] = {0u, 1u};
    const int alias[2] = {-1, 0};
    check("pre-filled slot", d, preset, 2u, order, alias);
  }

  /* Two words of one block, the read slot's word the lower: they are one
   * group by their common start, and the write owns it though the read's word
   * sorts first by word.  Class 2 has a stride of 128 bytes. */
  {
    const arts_guid_t b = class_guid(2u, 5u);
    arts_edt_dep_t d[2];
    memset(d, 0, sizeof(d));
    d[0].guid = b + 3u;
    d[0].mode = DB_MODE_RO;
    d[1].guid = b + 70u;
    d[1].mode = DB_MODE_RW;
    const uint32_t order[2] = {1u, 0u};
    const int alias[2] = {1, 0};
    check("ro+rw by two words", d, NULL, 2u, order, alias);
  }

  /* The same on the largest class, whose words reach far into the position
   * field, and a start that is also a read's word. */
  {
    const arts_guid_t b = class_guid(1022u, 0u);
    arts_edt_dep_t d[3];
    memset(d, 0, sizeof(d));
    d[0].guid = b + ((uint64_t)1 << 40) + 5u;
    d[0].mode = DB_MODE_RO;
    d[1].guid = b;
    d[1].mode = DB_MODE_RO;
    d[2].guid = b + 7u;
    d[2].mode = DB_MODE_RW;
    const uint32_t order[3] = {2u, 0u, 1u};
    const int alias[3] = {1, 1, 0};
    check("largest class", d, NULL, 3u, order, alias);
  }

  /* Two neighbouring blocks, each named by two words in two modes: the sort
   * gathers each block's slots whichever word they name. */
  {
    const arts_guid_t a = class_guid(2u, 3u), b = class_guid(2u, 4u);
    arts_edt_dep_t d[4];
    memset(d, 0, sizeof(d));
    d[0].guid = b + 1u;
    d[0].mode = DB_MODE_RW;
    d[1].guid = a + 127u;
    d[1].mode = DB_MODE_RO;
    d[2].guid = a + 2u;
    d[2].mode = DB_MODE_RW;
    d[3].guid = b + 100u;
    d[3].mode = DB_MODE_RO;
    const uint32_t order[4] = {2u, 1u, 0u, 3u};
    const int alias[4] = {0, 1, 0, 1};
    check("two blocks by interior words", d, NULL, 4u, order, alias);
  }

  /* A word of 1 to 63 in a read or write slot has the start NULL_GUID: alone
   * it owns its group. */
  {
    arts_edt_dep_t d[1];
    memset(d, 0, sizeof(d));
    d[0].guid = (arts_guid_t)5u;
    d[0].mode = DB_MODE_RW;
    const uint32_t order[1] = {0u};
    const int alias[1] = {0};
    check("null start alone", d, NULL, 1u, order, alias);
  }

  /* Two such words share one group: the write owns it. */
  {
    arts_edt_dep_t d[2];
    memset(d, 0, sizeof(d));
    d[0].guid = (arts_guid_t)5u;
    d[0].mode = DB_MODE_RO;
    d[1].guid = (arts_guid_t)9u;
    d[1].mode = DB_MODE_RW;
    const uint32_t order[2] = {1u, 0u};
    const int alias[2] = {1, 0};
    check("null start twice", d, NULL, 2u, order, alias);
  }

  /* A NULL GUID (acquires nothing, so untouched) sorts beside a word of 1 to
   * 63 (the same start) and ahead of a block: the word still opens a group,
   * and the block opens its own. */
  {
    arts_edt_dep_t d[3];
    memset(d, 0, sizeof(d));
    d[0].guid = NULL_GUID;
    d[0].mode = DB_MODE_RO;
    d[1].guid = (arts_guid_t)7u;
    d[1].mode = DB_MODE_RW;
    d[2].guid = g1;
    d[2].mode = DB_MODE_RO;
    const bool preset[3] = {true, false, true};
    uint32_t order[3];
    expected_order(d, 3u, order);
    const int alias[3] = {-1, 0, 0};
    check("null start beside a NULL GUID", d, preset, 3u, order, alias);
  }

  if (failures != 0) {
    return 1;
  }
  printf("PASS dep_alias_classify: starts, owner/alias and visit order on "
         "thirteen shapes\n");
  return 0;
}
