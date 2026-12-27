/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_dep_sort_and_classify — the acquire engine's one alias rule and the one
 * order of its serialized walk, driven directly on synthetic dependence
 * vectors.
 *
 * An EDT acquires each distinct block ONCE, and any word of a block names it.
 * The engine decides that before anything fires.  Of the slots in a read or
 * write mode that name one block, the one of the strongest mode, the lowest
 * among equals, OWNS the block's single acquisition; every other is its ALIAS
 * and hangs on the owner's list.  Slots that acquire nothing — a NULL GUID, a
 * value slot (DB_MODE_SCALAR, whatever its word), a slot already carrying a
 * pointer — and slots in a device-side internal mode are neither, and take no
 * place on the walk whatever their mode.  A word of 1 to 63 in a read or
 * write slot has the start NULL_GUID: it opens a group of its own like any
 * other block's.  Every slot's START is recorded: the start of the block its
 * word names for a slot that acquires, the word itself for any other.
 *
 * The walk holds the owners whose acquisitions the protocol serializes and no
 * other slot, by ascending start: writes under VAL and INV, reads and writes
 * under EXCL, none under FLUSH.  So its answer is the cell's, and so is this
 * test's: which modes are on it is written down here, never asked of the
 * runtime.
 *
 * Shapes with their answers written out come first; then random vectors, and
 * rows of equal blocks, which are what fills an EDT of many slots, each
 * compared with a reference that finds every slot's owner by comparing it with
 * every other and selects the walk by repeated minimum.  The expected starts
 * are computed here from the class's stride and never from arts_db_start.
 *
 * Beyond a number of slots the engine looks a block up in a table, and only the
 * spread of the names over it keeps that from comparing each slot with all the
 * others, at no change of any answer.  Where a vector has nothing on the walk
 * the table is still there to be read, but for the walk's end in its first
 * entry: a search is no longer than the run of full entries it falls in, so the
 * longest run bounds every one.
 *
 * The functions are pure: no runtime state, no allocation, no dispatch.  So
 * this test links the real symbols out of the per-config static libarts and
 * calls them on its own arrays, each with a guard behind it; the runtime is
 * never started.
 */

#include "arts.h" /* arts_edt_dep_t, DB_MODE_*, NULL_GUID */
#include "arts/db.h" /* arts_dep_sort_and_classify, struct arts_dep_acq_s */
#include "arts/gas/guid.h" /* arts_db_name_make, ARTS_GUID_MAKE_FLAT */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPS 400u
/* The longest run of full entries the names below may make: well above what
 * names spread evenly over a table half full do, and below what the wider
 * vectors' would, crowded into one place. */
#define MAX_RUN 64u
#define GUARD 4u
#define GUARD_WORD 0xa5c3a5c3u

static int failures;
/* The cases' coverage, judged at the end: the runtime may choose its method by
 * the number of slots, so vectors well on either side of any choice must have
 * had aliases and, where the cell has a walk, one that slot order is not. */
static unsigned long g_aliases[2], g_unordered[2], g_yielded[2], g_tables;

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

static bool own_acquires(const arts_edt_dep_t *d) {
  return d->guid != NULL_GUID && d->mode != DB_MODE_SCALAR && d->ptr == NULL;
}

/* The slot is an owner or an alias. */
static bool own_shares(const arts_edt_dep_t *d) {
  return own_acquires(d) && (d->mode == DB_MODE_RO || d->mode == DB_MODE_RW);
}

/* The slot's recorded start by the engine's rule. */
static arts_guid_t own_slot_start(const arts_edt_dep_t *d) {
  return own_acquires(d) ? own_start(d->guid) : d->guid;
}

/* An owner in this mode is on the walk. */
static bool own_serialized(arts_db_access_mode_t mode) {
#if defined(ARTS_VALIDITY_EXCL)
  return mode == DB_MODE_RO || mode == DB_MODE_RW;
#elif defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  return mode == DB_MODE_RW;
#elif defined(ARTS_VALIDITY_FLUSH)
  (void)mode;
  return false;
#else
#error "a validity this test does not know"
#endif
}

static arts_guid_t event_guid(uint64_t key) {
  return ARTS_GUID_MAKE_FLAT(ARTS_GUID_EVENT, 0u, key);
}

static void fail(const char *name, const char *what, uint32_t at, uint64_t got,
                 uint64_t want) {
  if (failures++ < 40) {
    (void)fprintf(
        stderr, "FAIL dep_alias_classify[%s]: %s %u is %llx, want %llx\n", name,
        what, at, (unsigned long long)got, (unsigned long long)want);
  }
}

/* Run one vector and compare everything the engine hands on: the counts, each
 * slot's start and owner, the owners' lists and the walk.  `owner[i]` is the
 * slot that owns slot i's acquisition, i itself for an owner, and is read for
 * the slots that share alone; `walk` the owners the cell serializes in their
 * order, `nwalk` of them.  The records and the order go in zero-filled, as the
 * engine's are. */
static void check_against(const char *name, const arts_edt_dep_t *depv,
                          uint32_t depc, const uint32_t *owner,
                          const uint32_t *walk, uint32_t nwalk) {
  static uint32_t seen[MAX_DEPS];
  uint32_t acquired = 0;
  for (uint32_t i = 0; i < depc; i++) {
    acquired += own_acquires(&depv[i]) ? 1u : 0u;
  }
  const size_t room = arts_dep_order_room(depv, depc);
  struct arts_dep_acq_s *acq =
      (struct arts_dep_acq_s *)calloc((size_t)depc + 1u, sizeof(*acq));
  uint32_t *order = (uint32_t *)calloc(room + GUARD, sizeof(*order));
  arts_edt_dep_t *given =
      (arts_edt_dep_t *)malloc(((size_t)depc + 1u) * sizeof(*given));
  if (acq == NULL || order == NULL || given == NULL) {
    (void)fprintf(stderr, "FAIL dep_alias_classify: out of memory\n");
    exit(1);
  }
  memcpy(given, depv, depc * sizeof(*given));
  memset(&acq[depc], 0xa5, sizeof(acq[depc]));
  for (uint32_t k = 0; k < GUARD; k++) {
    order[room + k] = GUARD_WORD;
  }

  const uint32_t got = arts_dep_sort_and_classify(depv, acq, depc, order, room);
  if (got != acquired) {
    fail(name, "count of slots that acquire", 0, got, acquired);
  }

  for (uint32_t i = 0; i < depc; i++) {
    if (depv[i].guid != given[i].guid || depv[i].ptr != given[i].ptr ||
        depv[i].mode != given[i].mode) {
      fail(name, "the vector itself changed at slot", i, 1, 0);
    }
    if (acq[i].start != own_slot_start(&depv[i])) {
      fail(name, "start of slot", i, (uint64_t)acq[i].start,
           (uint64_t)own_slot_start(&depv[i]));
    }
    const bool shares = own_shares(&depv[i]);
    const bool want = shares && owner[i] != i;
    if (acq[i].alias != want) {
      fail(name, "alias bit of slot", i, acq[i].alias, want);
    }
    if (!shares && acq[i].next_alias != 0u) {
      fail(name, "list of a slot that shares nothing, slot", i,
           acq[i].next_alias, 0);
    }
    seen[i] = depc;
  }
  /* Each owner's list holds its aliases, each once, and nothing else. */
  for (uint32_t i = 0; i < depc; i++) {
    if (!own_shares(&depv[i]) || owner[i] != i) {
      continue;
    }
    uint32_t steps = 0;
    for (uint32_t next = acq[i].next_alias; next != 0u && steps <= depc;
         next = acq[next - 1u].next_alias, steps++) {
      if (next > depc || !own_shares(&depv[next - 1u]) ||
          owner[next - 1u] != i || next - 1u == i || seen[next - 1u] != depc) {
        fail(name, "a list leads to no alias of its owner, slot", i, next - 1u,
             i);
        break;
      }
      seen[next - 1u] = i;
    }
  }
  for (uint32_t i = 0; i < depc; i++) {
    if (own_shares(&depv[i]) && owner[i] != i && seen[i] != owner[i]) {
      fail(name, "the list that holds alias slot", i, seen[i], owner[i]);
    }
  }
  if (room == 0u ? nwalk != 0u : room < (size_t)nwalk + 1u) {
    fail(name, "room for the walk", 0, room, nwalk + 1u);
  } else if (room != 0u) {
    for (uint32_t k = 0; k < nwalk; k++) {
      if (order[k] != walk[k]) {
        fail(name, "walk place", k, order[k], walk[k]);
      }
    }
    if (order[nwalk] != ARTS_DEP_WALK_END) {
      fail(name, "end of the walk at", nwalk, order[nwalk], ARTS_DEP_WALK_END);
    }
  }
  if (room > 2u * (size_t)MAX_RUN && nwalk == 0u) {
    uint32_t run = 0, longest = 0;
    for (size_t k = 0; k < 2u * room; k++) {
      run = order[k % room] != 0u ? run + 1u : 0u;
      longest = run > longest ? run : longest;
    }
    if (longest > MAX_RUN) {
      fail(name, "longest run of full entries, of entries", (uint32_t)room,
           longest, MAX_RUN);
    }
    g_tables++;
  }
  for (uint32_t k = 0; k < GUARD; k++) {
    if (order[room + k] != GUARD_WORD) {
      fail(name, "word behind the walk's room", k, order[room + k], GUARD_WORD);
    }
  }
  struct arts_dep_acq_s guard;
  memset(&guard, 0xa5, sizeof(guard));
  if (memcmp(&acq[depc], &guard, sizeof(guard)) != 0) {
    fail(name, "record behind the last", depc, 1, 0);
  }
  free(given);
  free(order);
  free(acq);
}

/* A shape with its answer written out: slot i's owner (-1 for a slot that
 * shares nothing) and all the owners by ascending start, of which the cell
 * walks those it serializes. */
static void check(const char *name, const arts_edt_dep_t *depv, uint32_t depc,
                  const int *want_owner, const uint32_t *by_start,
                  uint32_t owners) {
  uint32_t owner[8], walk[8], n = 0;
  for (uint32_t i = 0; i < depc; i++) {
    if ((want_owner[i] >= 0) != own_shares(&depv[i])) {
      fail(name, "the shape's own answer for slot", i, 0, 1);
    }
    owner[i] = want_owner[i] < 0 ? i : (uint32_t)want_owner[i];
  }
  for (uint32_t k = 0; k < owners; k++) {
    if (own_serialized(depv[by_start[k]].mode)) {
      walk[n++] = by_start[k];
    }
  }
  check_against(name, depv, depc, owner, walk, n);
}

/* The reference: every slot compared with every other, the walk by repeated
 * minimum. */
static void check_reference(const char *name, const arts_edt_dep_t *depv,
                            uint32_t depc) {
  static uint32_t owner[MAX_DEPS], walk[MAX_DEPS];
  static arts_guid_t start[MAX_DEPS];
  static bool todo[MAX_DEPS]; /* the slot shares; then: is still to walk */
  uint32_t n = 0, shares = 0, aliases = 0, yielded = 0;
  for (uint32_t i = 0; i < depc; i++) {
    owner[i] = i;
    start[i] = own_slot_start(&depv[i]);
    todo[i] = own_shares(&depv[i]);
    shares += todo[i] ? 1u : 0u;
  }
  for (uint32_t i = 0; i < depc; i++) {
    if (!todo[i]) {
      continue;
    }
    uint32_t first = i;
    for (uint32_t j = 0; j < depc; j++) {
      if (!todo[j] || start[j] != start[i]) {
        continue;
      }
      first = j < first ? j : first;
      if (depv[j].mode == depv[owner[i]].mode ? j < owner[i]
                                              : depv[j].mode == DB_MODE_RW) {
        owner[i] = j;
      }
    }
    aliases += owner[i] != i ? 1u : 0u;
    yielded += owner[i] != first ? 1u : 0u;
  }
  for (uint32_t i = 0; i < depc; i++) {
    todo[i] = todo[i] && owner[i] == i && own_serialized(depv[i].mode);
  }
  bool unordered = false;
  for (;;) {
    uint32_t least = depc;
    for (uint32_t i = 0; i < depc; i++) {
      if (todo[i] &&
          (least == depc || (intptr_t)start[i] < (intptr_t)start[least])) {
        least = i;
      }
    }
    if (least == depc) {
      break;
    }
    todo[least] = false;
    unordered = unordered || (n > 0u && walk[n - 1u] > least);
    walk[n++] = least;
  }
  const unsigned int wide = shares >= 100u ? 1u : 0u;
  if (shares <= 8u || wide != 0u) {
    g_aliases[wide] += aliases;
    g_yielded[wide] += yielded;
    g_unordered[wide] += unordered ? 1u : 0u;
  }
  check_against(name, depv, depc, owner, walk, n);
}

static uint64_t g_state = 0x5eed5eed5eedull;
static uint64_t rnd(void) {
  uint64_t z = (g_state += 0x9e3779b97f4a7c15ull);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}
static uint32_t below(uint32_t n) { return (uint32_t)(rnd() % n); }

/* A vector of depc slots over `blocks` blocks.  `writes` in 8 slots are writes,
 * and `plain` in 16 are something other than a word of a block in a read or
 * write mode.  The blocks lie in one array, named in `order` 0 by
 * ascending and in 1 by descending start, or, in 2, anywhere: any home, any
 * class. */
static void random_case(uint32_t depc, uint32_t blocks, uint32_t plain,
                        uint32_t writes, uint32_t order) {
  static arts_edt_dep_t d[MAX_DEPS];
  static arts_guid_t block[MAX_DEPS];
  static const unsigned int homes[] = {0u, 1u, 2u, 2046u, 2047u, 4094u};
  static unsigned int storage;
  const unsigned int cls = 1u + below(200u);
  const uint64_t base = below(1000u);
  for (uint32_t b = 0; b < blocks; b++) {
    if (order != 2u) {
      block[b] = arts_db_name_make(1u, cls, base + b);
      continue;
    }
    const unsigned int home = homes[below(6u)], any = below(200u);
    block[b] = arts_db_name_make(home, any, below(blocks));
  }
  memset(d, 0, sizeof(d));
  for (uint32_t i = 0; i < depc; i++) {
    uint32_t b = below(blocks);
    if (order != 2u && blocks >= depc) {
      b = order == 0u ? i : blocks - 1u - i;
    }
    const uint64_t offset =
        below(3u) == 0u ? 0u : rnd() % own_stride((block[b] >> 42) & 1023u);
    d[i].guid = block[b] + (arts_guid_t)offset;
    d[i].mode = below(8u) < writes ? DB_MODE_RW : DB_MODE_RO;
    if (below(16u) >= plain) {
      continue;
    }
    switch (below(8u)) {
    case 0: /* a value that is a block's word */
      d[i].mode = DB_MODE_SCALAR;
      break;
    case 1: /* any value */
      d[i].guid = (arts_guid_t)rnd();
      d[i].mode = DB_MODE_SCALAR;
      break;
    case 2: /* a notification */
      d[i].guid = NULL_GUID;
      d[i].mode = DB_MODE_SCALAR;
      break;
    case 3: /* no block */
      d[i].guid = NULL_GUID;
      break;
    case 4: /* no satisfaction */
      d[i].guid = NULL_GUID;
      d[i].mode = DB_MODE_NULL;
      break;
    case 5:
      d[i].ptr = &storage;
      break;
    case 6: /* a word of the start NULL_GUID */
      d[i].guid = (arts_guid_t)(1u + below(63u));
      break;
    default:
      d[i].mode =
          (arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + (int)below(3u));
      break;
    }
  }
  char name[96];
  (void)snprintf(name, sizeof(name),
                 "random: %u slots, %u blocks, plain %u, writes %u, order %u",
                 depc, blocks, plain, writes, order);
  check_reference(name, d, depc);
}

static void random_vectors(void) {
  static const uint32_t plains[] = {0u, 0u, 5u, 14u};
  static const uint32_t writes[] = {0u, 1u, 4u, 8u};
  for (uint32_t depc = 0; depc <= 80u; depc++) {
    for (uint32_t k = 0; k < 384u; k++) {
      const uint32_t spread = k / 128u; /* few, some and all distinct */
      const uint32_t blocks = spread == 0u   ? 1u + below(3u)
                              : spread == 1u ? 1u + depc / 2u
                                             : 1u + 2u * depc;
      random_case(depc, blocks, plains[k % 4u], writes[k / 4u % 4u],
                  k / 16u % 3u);
    }
  }
  for (uint32_t k = 0; k < 960u; k++) {
    const uint32_t depc = 81u + below(MAX_DEPS - 80u);
    const uint32_t spread = k / 48u % 4u;
    const uint32_t blocks = spread == 0u   ? 1u + below(3u)
                            : spread == 1u ? 1u + depc / 2u
                            : spread == 2u ? depc
                                           : MAX_DEPS;
    random_case(depc, blocks, plains[k % 4u], writes[k / 4u % 4u],
                k / 16u % 3u);
  }
}

/* The rows of equal blocks a program creates: many starts of ONE class at one
 * stride, every `step`-th block of it, named forwards, backwards and out of
 * order, each block once and then a quarter of them again: all read, then a
 * third of the slots written. */
static void strided_names(void) {
  static arts_edt_dep_t d[MAX_DEPS];
  static const uint32_t steps[] = {1u, 2u, 3u, 7u, 64u, 1000u};
  static const uint32_t sizes[] = {20u, 100u, 320u};
  for (unsigned int cls = 1u; cls < 400u; cls += 23u) {
    for (uint32_t k = 0; k < 2u * 6u * 3u * 3u; k++) {
      const uint32_t step = steps[k % 6u], blocks = sizes[k / 6u % 3u];
      const uint32_t order = k / 18u % 3u;
      const uint32_t depc = blocks + blocks / 4u;
      if (own_stride(cls) * step * blocks >= (uint64_t)1 << 42) {
        continue;
      }
      memset(d, 0, sizeof(d));
      for (uint32_t i = 0; i < depc; i++) {
        const uint32_t b = i >= blocks   ? (i - blocks) * 3u
                           : order == 0u ? i
                           : order == 1u ? blocks - 1u - i
                                         : (i * 37u + 11u) % blocks;
        d[i].guid = class_guid(cls, (uint64_t)b * step);
        d[i].mode = k >= 54u && (i + k) % 3u == 0u ? DB_MODE_RW : DB_MODE_RO;
      }
      char name[96];
      (void)snprintf(name, sizeof(name),
                     "strided: class %u, %u blocks, step %u, order %u", cls,
                     blocks, step, order);
      check_reference(name, d, depc);
    }
  }
}

static void written_shapes(void) {
  const arts_guid_t g1 = db_guid(0x11u);
  const arts_guid_t g2 = db_guid(0x22u); /* g1 < g2: same kind and rank */

  /* Two write slots on one block: the first is the acquisition, the second
   * aliases it. */
  {
    arts_edt_dep_t d[2] = {{.guid = g1, .mode = DB_MODE_RW},
                           {.guid = g1, .mode = DB_MODE_RW}};
    check("rw+rw", d, 2u, (const int[]){0, 0}, (const uint32_t[]){0u}, 1u);
  }

  /* Declared read first, written second.  The WRITE must own the acquisition
   * whatever its slot index: a write released as a read is not exclusive, and
   * where the release is what carries the bytes home it is dropped. */
  {
    arts_edt_dep_t d[2] = {{.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RW}};
    check("ro+rw", d, 2u, (const int[]){1, 1}, (const uint32_t[]){1u}, 1u);
  }

  /* Read, write, read, write: one owner in the middle, three aliases. */
  {
    arts_edt_dep_t d[4] = {{.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RW},
                           {.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RW}};
    check("ro+rw+ro+rw", d, 4u, (const int[]){1, 1, 1, 1},
          (const uint32_t[]){1u}, 1u);
  }

  /* Reads that already share give way to a write together. */
  {
    arts_edt_dep_t d[4] = {{.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RW}};
    check("ro+ro+ro+rw", d, 4u, (const int[]){3, 3, 3, 3},
          (const uint32_t[]){3u}, 1u);
  }

  /* Two blocks interleaved: each gets its own owner — a block's classification
   * never depends on another's. */
  {
    arts_edt_dep_t d[4] = {{.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g2, .mode = DB_MODE_RW},
                           {.guid = g1, .mode = DB_MODE_RW},
                           {.guid = g2, .mode = DB_MODE_RO}};
    check("two blocks", d, 4u, (const int[]){2, 1, 2, 1},
          (const uint32_t[]){2u, 1u}, 2u);
  }

  /* A NULL GUID and two value slots (DB_MODE_SCALAR), one naming a block and
   * one carrying an event's GUID, acquire nothing: they are neither owner nor
   * alias, and a value slot naming a block does not open that block's group
   * either — the write below is still the block's first acquiring slot, hence
   * its owner. */
  {
    arts_edt_dep_t d[5] = {{.guid = NULL_GUID, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_SCALAR},
                           {.guid = event_guid(0x33u), .mode = DB_MODE_SCALAR},
                           {.guid = g1, .mode = DB_MODE_RW},
                           {.guid = g1, .mode = DB_MODE_RO}};
    check("unacquired slots", d, 5u, (const int[]){-1, -1, -1, 3, 3},
          (const uint32_t[]){3u}, 1u);
  }

  /* Slots in write mode that name no block, more of them than there are owners,
   * lower than the owner and higher: the walk has room for the owner alone. */
  {
    static unsigned int storage;
    arts_edt_dep_t d[5] = {{.guid = NULL_GUID, .mode = DB_MODE_RW},
                           {.guid = NULL_GUID, .mode = DB_MODE_RW},
                           {.guid = g1, .mode = DB_MODE_RW},
                           {.guid = g2, .ptr = &storage, .mode = DB_MODE_RW},
                           {.guid = NULL_GUID, .mode = DB_MODE_RW}};
    check("null writes", d, 5u, (const int[]){-1, -1, 2, -1, -1},
          (const uint32_t[]){2u}, 1u);
  }

  /* A slot already carrying a pointer is not part of the acquisition the
   * engine is about to make — and the next slot naming the block is that
   * acquisition's owner, not an alias of a slot that acquires nothing. */
  {
    static unsigned int storage;
    arts_edt_dep_t d[2] = {{.guid = g1, .ptr = &storage, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RO}};
    check("pre-filled slot", d, 2u, (const int[]){-1, 1},
          (const uint32_t[]){1u}, 1u);
  }

  /* A slot in a device-side internal mode acquires on its own terms, beside
   * the acquisition the read and the write share. */
  {
    arts_edt_dep_t d[3] = {{.guid = g1, .mode = DB_MODE_INTERNAL_BASE},
                           {.guid = g1, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RW}};
    check("internal mode", d, 3u, (const int[]){-1, 2, 2},
          (const uint32_t[]){2u}, 1u);
  }

  /* Two words of one block, the read slot's word the lower: they are one
   * group by their common start.  Class 2 has a stride of 128 bytes. */
  {
    const arts_guid_t b = class_guid(2u, 5u);
    arts_edt_dep_t d[2] = {{.guid = b + 3u, .mode = DB_MODE_RO},
                           {.guid = b + 70u, .mode = DB_MODE_RW}};
    check("ro+rw by two words", d, 2u, (const int[]){1, 1},
          (const uint32_t[]){1u}, 1u);
  }

  /* The same on the largest class, whose words reach far into the position
   * field, and a start that is also a read's word. */
  {
    const arts_guid_t b = class_guid(1022u, 0u);
    arts_edt_dep_t d[3] = {
        {.guid = b + ((uint64_t)1 << 40) + 5u, .mode = DB_MODE_RO},
        {.guid = b, .mode = DB_MODE_RO},
        {.guid = b + 7u, .mode = DB_MODE_RW}};
    check("largest class", d, 3u, (const int[]){2, 2, 2},
          (const uint32_t[]){2u}, 1u);
  }

  /* Two neighbouring blocks, each named by two words in two modes. */
  {
    const arts_guid_t a = class_guid(2u, 3u), b = class_guid(2u, 4u);
    arts_edt_dep_t d[4] = {{.guid = b + 1u, .mode = DB_MODE_RW},
                           {.guid = a + 127u, .mode = DB_MODE_RO},
                           {.guid = a + 2u, .mode = DB_MODE_RW},
                           {.guid = b + 100u, .mode = DB_MODE_RO}};
    check("two blocks by interior words", d, 4u, (const int[]){0, 2, 2, 0},
          (const uint32_t[]){2u, 0u}, 2u);
  }

  /* A word of 1 to 63 in a read or write slot has the start NULL_GUID: alone
   * it owns its group. */
  {
    arts_edt_dep_t d[1] = {{.guid = (arts_guid_t)5u, .mode = DB_MODE_RW}};
    check("null start alone", d, 1u, (const int[]){0}, (const uint32_t[]){0u},
          1u);
  }

  /* Two such words share one group: the write owns it. */
  {
    arts_edt_dep_t d[2] = {{.guid = (arts_guid_t)5u, .mode = DB_MODE_RO},
                           {.guid = (arts_guid_t)9u, .mode = DB_MODE_RW}};
    check("null start twice", d, 2u, (const int[]){1, 1},
          (const uint32_t[]){1u}, 1u);
  }

  /* A NULL GUID, which acquires nothing, beside a word of 1 to 63, which has
   * the same start, and a block: the word still opens a group, and the block
   * its own. */
  {
    arts_edt_dep_t d[3] = {{.guid = NULL_GUID, .mode = DB_MODE_RO},
                           {.guid = g1, .mode = DB_MODE_RO},
                           {.guid = (arts_guid_t)7u, .mode = DB_MODE_RW}};
    check("null start beside a NULL GUID", d, 3u, (const int[]){-1, 1, 2},
          (const uint32_t[]){2u, 1u}, 2u);
  }
}

int main(void) {
  written_shapes();
  random_vectors();
  strided_names();
  for (unsigned int wide = 0; wide < 2u; wide++) {
    const bool walks = own_serialized(DB_MODE_RW);
    if (g_aliases[wide] == 0u || g_yielded[wide] == 0u ||
        (walks && g_unordered[wide] == 0u)) {
      (void)fprintf(stderr,
                    "FAIL dep_alias_classify: the %s random vectors had %lu "
                    "aliases, %lu behind a later owner, and %lu walks out of "
                    "slot order\n",
                    wide ? "wide" : "small", g_aliases[wide], g_yielded[wide],
                    g_unordered[wide]);
      failures++;
    }
  }
  if (g_tables == 0u && !own_serialized(DB_MODE_RO)) {
    (void)fprintf(stderr, "FAIL dep_alias_classify: no table was read\n");
    failures++;
  }
  if (failures != 0) {
    return 1;
  }
  printf("PASS dep_alias_classify: starts, owners, their aliases and the walk "
         "on fifteen shapes, strided names and random vectors\n");
  return 0;
}
