/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_dep_owner — the slot a release, a publish or a downgrade acts on, on
 * synthetic dependence vectors.
 *
 * Property: where the search starts never changes what it finds.  For each
 * vector, each block it names, a block it does not name and NULL_GUID, the
 * search from every slot, from depc and from values past it returns what this
 * test's own scan from slot 0 returns: the block's first slot in a read or
 * write mode that is no alias, else its first slot in a device-side internal
 * mode, else depc.  Then the slot found is cleared with its aliases, as a
 * release clears them, and every start is asked again, until no block is held.
 *
 * Where the runtime is compiled without NDEBUG the slots each search read are
 * counted: an owner g slots from the start within 2g + 1, and never more than
 * the vector has.  So a body that names its blocks in slot order, in reverse
 * or in every second slot, either way, reads a few slots a search, each search
 * starting behind the slot the last one found, and the far end costs one pass.
 *
 * The vectors mix read, write and internal modes, value slots, empty slots and
 * NULL_GUID, and name few blocks by any of their words, so that owners lie
 * before and behind their aliases and behind internal-mode slots of their
 * block.  The records are the engine's (arts_dep_sort_and_classify).  The
 * search reads the EDT's count of slots and its records alone, so the EDT is a
 * zeroed one and the runtime is never started.
 */

#include "arts.h"
#include "arts/db.h"
#include "arts/gas/guid.h" /* arts_db_name_make */
#include "arts/runtime_types.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPS 64u
#define MAX_BLOCKS 64u
#define ORDER_DEPS 56u

/* Two device-side internal modes: a build without a GPU names none of them. */
#define INTERNAL_A ((arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + 0))
#define INTERNAL_B ((arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + 2))

static int failures;
/* What the vectors covered, judged at the end. */
static unsigned long g_owners, g_behind_alias, g_internal, g_internal_later,
    g_none;

static uint64_t g_state = 0x5eed5eed5eedull;
static uint32_t draw(uint32_t n) {
  g_state ^= g_state << 13;
  g_state ^= g_state >> 7;
  g_state ^= g_state << 17;
  return (uint32_t)((g_state >> 20) % n);
}

static arts_guid_t block_start(uint32_t b) {
  return arts_db_name_make(0u, 2u, (uint64_t)b + 1u);
}

static bool is_coherent(arts_db_access_mode_t m) {
  return m == DB_MODE_RO || m == DB_MODE_RW;
}

static uint32_t own_scan(const struct arts_dep_acq_s *acq,
                         const arts_edt_dep_t *depv, uint32_t depc,
                         arts_guid_t start) {
  if (start == NULL_GUID) {
    return depc;
  }
  uint32_t internal = depc;
  for (uint32_t i = 0; i < depc; i++) {
    if (acq[i].start != start || acq[i].alias || depv[i].mode == DB_MODE_NULL ||
        depv[i].mode == DB_MODE_SCALAR) {
      continue;
    }
    if (is_coherent(depv[i].mode)) {
      return i;
    }
    internal = internal == depc ? i : internal;
  }
  return internal;
}

/* The last search read at most `most` slots. */
static void reads_check(uint32_t depc, uint32_t from, uint32_t most) {
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  const uint32_t read = arts_dep_owner_read();
  if (read > most && failures++ < 20) {
    printf("FAIL: dep_owner_search: %u slots, from %u: %u read, at most %u "
           "wanted\n",
           depc, from, read, most);
  }
#else
  (void)depc;
  (void)from;
  (void)most;
#endif
}

static uint32_t ask(const struct arts_edt_s *edt, const arts_edt_dep_t *depv,
                    arts_guid_t start) {
  const uint32_t depc = edt->depc;
  const uint32_t want = own_scan(edt->dep_acq, depv, depc, start);
  for (uint32_t k = 0; k < depc + 6u; k++) {
    const uint32_t from = k < depc + 4u    ? k
                          : k == depc + 4u ? UINT32_MAX
                                           : UINT32_MAX - 1u;
    const uint32_t got = arts_dep_owner(edt, depv, start, from);
    if (start != NULL_GUID) {
      const uint32_t at = from < depc ? from : depc;
      const uint32_t far = got < at ? at - got : got - at;
      const bool owner = got < depc && is_coherent(depv[got].mode);
      reads_check(depc, from,
                  owner && 2u * far + 1u < depc ? 2u * far + 1u : depc);
    }
    if (got != want && failures++ < 20) {
      printf("FAIL: dep_owner_search: %u slots, start %llx, from %u: slot %u, "
             "want %u\n",
             depc, (unsigned long long)start, from, got, want);
    }
  }
  return want;
}

static void one_vector(uint32_t depc, uint32_t blocks, bool internal) {
  static struct arts_edt_s edt;
  static arts_edt_dep_t depv[MAX_DEPS];
  static struct arts_dep_acq_s acq[MAX_DEPS];
  memset(acq, 0, sizeof(acq));
  for (uint32_t i = 0; i < depc; i++) {
    const uint32_t kind = draw(internal ? 10u : 7u);
    depv[i].ptr = NULL;
    depv[i].guid = block_start(draw(blocks)) + (arts_guid_t)draw(64u);
    depv[i].mode = kind < 3u    ? DB_MODE_RO
                   : kind < 6u  ? DB_MODE_RW
                   : kind == 6u ? DB_MODE_SCALAR
                   : kind == 7u ? INTERNAL_A
                                : INTERNAL_B;
    if (draw(12u) == 0u) {
      depv[i].guid = NULL_GUID;
    }
  }
  const size_t room = arts_dep_order_room(depv, depc);
  uint32_t *order = (uint32_t *)calloc(room + 1u, sizeof(*order));
  if (order == NULL) {
    printf("FAIL: dep_owner_search: out of memory\n");
    exit(1);
  }
  (void)arts_dep_sort_and_classify(depv, acq, depc, order, room);
  free(order);
  edt.depc = depc;
  edt.dep_acq = acq;

  (void)ask(&edt, depv, NULL_GUID);
  (void)ask(&edt, depv, block_start(blocks));
  uint32_t left = blocks;
  while (left != 0u) {
    left = 0;
    for (uint32_t b = 0; b < blocks; b++) {
      const arts_guid_t start = block_start(b);
      const uint32_t at = ask(&edt, depv, start);
      if (at == depc) {
        g_none++;
        continue;
      }
      if (is_coherent(depv[at].mode)) {
        g_owners++;
        for (uint32_t i = 0; i < at; i++) {
          if (acq[i].start == start && acq[i].alias) {
            g_behind_alias++;
            break;
          }
        }
        for (uint32_t i = 0; i < at; i++) {
          if (acq[i].start == start && depv[i].mode >= DB_MODE_INTERNAL_BASE) {
            g_internal_later++;
            break;
          }
        }
      } else {
        g_internal++;
      }
      if (draw(3u) == 0u) {
        left++; /* released in a later pass */
        continue;
      }
      for (uint32_t i = at;;) {
        const uint32_t next = acq[i].next_alias;
        depv[i].guid = NULL_GUID;
        depv[i].mode = DB_MODE_NULL;
        if (next == 0u) {
          break;
        }
        i = next - 1u;
      }
      left++;
    }
  }
}

/* A body that names the blocks of `step`-th slots from `first` on, each search
 * starting behind the slot the last one found: the first reads at most
 * `first_most` slots, each later one `most`. */
static void one_order(uint32_t first, int step, uint32_t first_most,
                      uint32_t most) {
  static struct arts_edt_s edt;
  static arts_edt_dep_t depv[ORDER_DEPS];
  static struct arts_dep_acq_s acq[ORDER_DEPS];
  memset(acq, 0, sizeof(acq));
  for (uint32_t i = 0; i < ORDER_DEPS; i++) {
    depv[i] = (arts_edt_dep_t){
        .guid = block_start(i), .ptr = NULL, .mode = DB_MODE_RW};
    acq[i].start = depv[i].guid;
  }
  edt.depc = ORDER_DEPS;
  edt.dep_acq = acq;
  uint32_t from = 0;
  for (int i = (int)first; i >= 0 && i < (int)ORDER_DEPS; i += step) {
    const uint32_t got =
        arts_dep_owner(&edt, depv, block_start((uint32_t)i), from);
    reads_check(ORDER_DEPS, from, i == (int)first ? first_most : most);
    if (got != (uint32_t)i && failures++ < 20) {
      printf("FAIL: dep_owner_search: step %d: slot %u for slot %d\n", step,
             got, i);
    }
    depv[i].guid = NULL_GUID;
    depv[i].mode = DB_MODE_NULL;
    from = got + 1u;
  }
}

int main(void) {
  one_order(0, 1, 1, 1);
  one_order(ORDER_DEPS - 1u, -1, ORDER_DEPS, 4);
  one_order(0, 2, 1, 3);
  one_order(ORDER_DEPS - 2u, -2, ORDER_DEPS, 6);
  one_order(ORDER_DEPS - 1u, -(int)(ORDER_DEPS - 1u), ORDER_DEPS, ORDER_DEPS);
  for (uint32_t round = 0; round < 3000u; round++) {
    const uint32_t depc = round % 3u == 0u ? 1u + draw(5u) : 1u + draw(40u);
    one_vector(depc, 1u + draw(depc), round % 2u != 0u);
  }
  one_vector(MAX_DEPS, MAX_BLOCKS - 1u, true);
  if (g_owners == 0u || g_behind_alias == 0u || g_internal == 0u ||
      g_internal_later == 0u || g_none == 0u) {
    printf("FAIL: dep_owner_search: not covered: owners %lu, behind an alias "
           "%lu, internal %lu, behind an internal slot %lu, none %lu\n",
           g_owners, g_behind_alias, g_internal, g_internal_later, g_none);
    failures++;
  }
  if (failures != 0) {
    printf("FAIL: dep_owner_search: %d wrong answers\n", failures);
    return 1;
  }
  printf("PASS: dep_owner_search\n");
  return 0;
}
