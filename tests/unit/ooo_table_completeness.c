/* SPDX-License-Identifier: Apache-2.0
 *
 * ooo_table_completeness — per-config g_ooo_table[] handler-wiring audit.
 *
 * Invariants under test (ooo.c g_ooo_table + ooo.h enum arts_ooo_kind):
 *
 *  (1) NO NULL SLOT.  Every index in [0, OOO_KIND_COUNT) must map to a
 *      non-NULL handler.  A config that adds a kind to the enum but forgets to
 *      wire it in the initializer leaves an implicit NULL function pointer →
 *      call-through-NULL on the first defer of that kind, with no
 *      diagnostic.  This test makes that a hard, deterministic failure at
 *      run time (and the per-slot mapping below makes it a build-time
 *      symbol-resolution failure too, since each expected handler is named).
 *
 *  (2) EXACT KIND SET.  The engine gates the EDT and event kinds and, at a
 *      data block's home, the data block's kinds, in every build.  The test
 *      asserts each named enum maps to its expected handler (the OOO_<NAME>
 *      == arts_handler_<name> naming invariant, but for OOO_DB_ACQUIRE, whose
 *      handler is arts_db_acquire_refire) and that OOO_KIND_COUNT equals the
 *      number of kinds named, so a kind left in or added to the enum fails
 *      here.
 *
 * The g_ooo_table initializer references handler symbols by name, so this TU
 * provides each as a distinct, identifiable stub; the test then checks that the
 * table entry for a given kind is exactly that stub.  Standalone — #includes
 * ooo.c, no ARTS runtime, no threads.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/utils/shared.h"

/* Distinct stub bodies — each must be a unique address so the per-slot mapping
 * check is meaningful (the compiler must not merge identical-body functions).
 * We tag each with its own static int read in the body to defeat ICF. */
#define MK_HANDLER(name)                                                       \
  static volatile int g_tag_##name;                                            \
  void name(void *i, void *a) {                                                \
    (void)i;                                                                   \
    (void)a;                                                                   \
    g_tag_##name++;                                                            \
  }

MK_HANDLER(arts_handler_edt_create)
MK_HANDLER(arts_handler_event_create)
MK_HANDLER(arts_handler_event_satisfy_slot)
MK_HANDLER(arts_handler_edt_satisfy_slot)
MK_HANDLER(arts_handler_event_add_dependence)
MK_HANDLER(arts_handler_event_try_dependence)
MK_HANDLER(arts_handler_edt_destroy)
MK_HANDLER(arts_handler_event_destroy)
MK_HANDLER(arts_handler_db_packet)
MK_HANDLER(arts_handler_db_read)
MK_HANDLER(arts_db_acquire_refire)
MK_HANDLER(arts_handler_db_destroy)
MK_HANDLER(arts_handler_db_move_land)

/* route_table + allocator shims (ooo.c needs them at link time even though the
 * completeness test never reserves a slot or allocates a payload). */
static arts_route_item_t g_slot;
void arts_route_table_reserve_or_lookup(arts_guid_t key,
                                        arts_route_item_t **out) {
  (void)key;
  *out = &g_slot;
}
void *arts_malloc(size_t size) { return malloc(size); }
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a, n * s) != 0) {
    abort();
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }
#ifdef ARTS_DEBUG_INJECTION
void arts_sched_fuzz_point(void) {}
#endif
bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t key) {
  (void)h;
  (void)key;
  return false;
}
bool arts_route_table_set_destroyed_item(arts_guid_t key,
                                         arts_shared_ptr_t cb) {
  (void)key;
  (void)cb;
  return false;
}
void arts_route_table_delete_unpublished(arts_guid_kind_t kind, void *obj) {
  (void)kind;
  (void)obj;
}

/* Expose the file-static g_ooo_table by compiling ooo.c into this TU. */
#include "../../libs/src/core/ooo.c"

void arts_db_read_gone(const struct arts_msg_header_s *packet) { (void)packet; }
#ifdef ARTS_DEBUG_INJECTION
arts_route_item_t *arts_route_table_debug_slot(arts_guid_t key) {
  (void)key;
  return NULL;
}
#endif

/* The running EDT, read by the engine's Debug force-defer check: none. */
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;

#include "counter_stubs.h"

/* A small reflection table: each ENTRY pins kind -> expected handler symbol. */
struct expect_s {
  ooo_kind_t kind;
  arts_ooo_handler_fn_t fn;
  const char *name;
};

#define E(K, F) {K, F, #K " -> " #F}

static const struct expect_s g_expect[] = {
    E(OOO_EDT_CREATE, arts_handler_edt_create),
    E(OOO_EVENT_CREATE, arts_handler_event_create),
    E(OOO_EVENT_SATISFY_SLOT, arts_handler_event_satisfy_slot),
    E(OOO_EDT_SATISFY_SLOT, arts_handler_edt_satisfy_slot),
    E(OOO_EVENT_ADD_DEPENDENCE, arts_handler_event_add_dependence),
    E(OOO_EVENT_TRY_DEPENDENCE, arts_handler_event_try_dependence),
    E(OOO_EDT_DESTROY, arts_handler_edt_destroy),
    E(OOO_EVENT_DESTROY, arts_handler_event_destroy),
    E(OOO_DB_PACKET, arts_handler_db_packet),
    E(OOO_DB_READ, arts_handler_db_read),
    E(OOO_DB_ACQUIRE, arts_db_acquire_refire),
    E(OOO_DB_DESTROY, arts_handler_db_destroy),
    E(OOO_DB_MOVE_LAND, arts_handler_db_move_land),
};

#define N_EXPECT ((int)(sizeof(g_expect) / sizeof(g_expect[0])))

/* Compile-time pin: the number of kinds the enum holds (excluding the
 * OOO_KIND_COUNT sentinel) MUST equal the explicit expectation list.  If a
 * kind is added/removed in the enum without updating this test (or the table),
 * the build fails here. */
_Static_assert(OOO_KIND_COUNT == N_EXPECT,
               "g_ooo_table kind count drifted from the expected set");

int main(void) {
  /* (1) No NULL slot anywhere in [0, OOO_KIND_COUNT). */
  for (int k = 0; k < OOO_KIND_COUNT; k++) {
    if (g_ooo_table[k] == NULL) {
      (void)fprintf(
          stderr,
          "FAIL: g_ooo_table[%d] is NULL — a kind in the enum is "
          "unwired (call-through-NULL on first defer)\n",
          k);
      return 1;
    }
  }

  /* (2) Each named kind maps to exactly its expected handler symbol, and the
   * expectation list covers every index [0, OOO_KIND_COUNT) bijectively. */
  int covered[OOO_KIND_COUNT];
  for (int k = 0; k < OOO_KIND_COUNT; k++) {
    covered[k] = 0;
  }
  for (int e = 0; e < N_EXPECT; e++) {
    ooo_kind_t k = g_expect[e].kind;
    if ((int)k < 0 || (int)k >= OOO_KIND_COUNT) {
      (void)fprintf(stderr, "FAIL: expected kind %d out of range (%s)\n",
                    (int)k, g_expect[e].name);
      return 1;
    }
    if (g_ooo_table[k] != g_expect[e].fn) {
      (void)fprintf(stderr, "FAIL: %s — table has %p, expected %p\n",
                    g_expect[e].name, (void *)g_ooo_table[k],
                    (void *)g_expect[e].fn);
      return 1;
    }
    if (covered[k]) {
      (void)fprintf(stderr, "FAIL: kind %d expected twice (%s)\n",
                    (int)k, g_expect[e].name);
      return 1;
    }
    covered[k] = 1;
  }
  for (int k = 0; k < OOO_KIND_COUNT; k++) {
    if (!covered[k]) {
      (void)fprintf(
          stderr,
          "FAIL: g_ooo_table[%d] populated but not pinned by the "
          "expectation list (untested kind)\n",
          k);
      return 1;
    }
  }

  printf("PASS ooo_table_completeness: %d kinds, all wired + pinned\n",
         OOO_KIND_COUNT);
  return 0;
}
