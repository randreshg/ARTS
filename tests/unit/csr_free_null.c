/* SPDX-License-Identifier: Apache-2.0
 *
 * Pure-unit test for arts_csr_free's NULL handling.
 *
 * Contract under test:
 *   arts_csr_free(csr) tolerates a NULL csr: a slot that acquired nothing
 *   holds a NULL pointer, and arts_csr_free(NULL) must neither dereference
 *   the NULL nor destroy anything (a partition such a slot names is destroyed
 *   by the slot's guid).  A non-NULL csr's free reaches
 *   arts_db_destroy(partGuid) (verified via a destroy-recording stub), which
 *   proves the test exercises the real arts_csr_free body, not a fake.
 *
 * The ARTS runtime is NOT started.  csr.c references the edge_vector and
 * block_distribution helpers, so all three graph TUs are compiled via
 * #include.  Every other runtime symbol they reference is stubbed below; only
 * arts_db_destroy is actually reached.
 */

#define ARTS_SYSTEM_PRINT_H
#define ARTS_INFO(...) ((void)0)
#define ARTS_DEBUG(...) ((void)0)
#define ARTS_WARN(...) ((void)0)
#define ARTS_ERROR(...) ((void)0)

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts/gas/guid.h"
#include "arts/graph.h"

/* --- allocator contract (mirrors libs/src/core/utils/malloc.c) -------------
 */
void *arts_malloc(size_t size) { return size ? malloc(size) : NULL; }
void *arts_calloc(size_t nmemb, size_t size) {
  return (nmemb && size) ? calloc(nmemb, size) : NULL;
}
void *arts_realloc(void *ptr, size_t size) {
  if (!ptr) {
    return arts_malloc(size);
  }
  if (!size) {
    free(ptr);
    return NULL;
  }
  return realloc(ptr, size);
}
void arts_free(void *ptr) { free(ptr); }

/* --- stubs for the runtime symbols csr.c references -------------------------
 */
static arts_guid_t g_last_destroyed;
static int g_destroy_calls;
void arts_db_destroy(arts_guid_t guid) {
  g_last_destroyed = guid;
  g_destroy_calls++;
}
arts_guid_t arts_db_create(void **ptr, uint64_t len, arts_db_types_t db_type,
                           uint16_t flags, const arts_db_hint_t *hint) {
  (void)len;
  (void)db_type;
  (void)flags;
  (void)hint;
  if (ptr) {
    *ptr = NULL;
  }
  return 0;
}
void arts_db_release(arts_guid_t guid) { (void)guid; }
arts_guid_t arts_event_create(const arts_event_hint_t *hint) {
  (void)hint;
  return ARTS_GUID_MAKE_FLAT(ARTS_GUID_EVENT, 0u, 1u);
}
void arts_event_satisfy(arts_guid_t event_guid, arts_guid_t data_guid) {
  (void)event_guid;
  (void)data_guid;
}
bool arts_guid_is_local(arts_guid_t guid) {
  (void)guid;
  return true;
}
unsigned int arts_get_current_rank(void) { return 0; }
unsigned int arts_get_total_ranks(void) { return 1; }
arts_guid_t arts_guid_reserve_range(arts_guid_kind_t kind, unsigned int size,
                                    unsigned int rank) {
  (void)kind;
  (void)size;
  (void)rank;
  return 0;
}
arts_guid_t arts_guid_from_index(arts_guid_t range_guid, unsigned int idx) {
  (void)range_guid;
  (void)idx;
  return 0;
}
arts_guid_kind_t arts_guid_get_kind(arts_guid_t guid) {
  (void)guid;
  return ARTS_GUID_RESERVED;
}

/* Compile the three graph TUs into this test (single TU so the stubs above
 * satisfy their references). */
#include "../../libs/src/graph/block_distribution.c"
#include "../../libs/src/graph/csr.c"
#include "../../libs/src/graph/edge_vector.c"

static int g_fail = 0;
#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL csr_free_null: %s (%s:%d)\n", msg, __FILE__,       \
              __LINE__);                                                       \
      g_fail = 1;                                                              \
    }                                                                          \
  } while (0)

/* Happy path: arts_csr_free on a non-NULL csr reaches arts_db_destroy with the
 * stored partGuid -> confirms we are calling the real body. */
static void test_nonnull_free_reaches_destroy(void) {
  arts_csr_graph_t csr;
  memset(&csr, 0, sizeof(csr));
  csr.partGuid = ARTS_GUID_DB_MAKE(0u, 0u, 0x1234567u);
  g_destroy_calls = 0;
  g_last_destroyed = 0;
  arts_csr_free(&csr);
  CHECK(g_destroy_calls == 1, "non-NULL free calls arts_db_destroy once");
  CHECK(g_last_destroyed == ARTS_GUID_DB_MAKE(0u, 0u, 0x1234567u),
        "free passes csr->partGuid to arts_db_destroy");
}

static void test_free_null(void) {
  g_destroy_calls = 0;
  arts_csr_free(NULL);
  CHECK(g_destroy_calls == 0, "arts_csr_free(NULL) destroyed something");
}

int main(void) {
  test_nonnull_free_reaches_destroy();
  test_free_null();

  if (g_fail) {
    return 1;
  }
  printf("PASS csr_free_null: arts_csr_free(NULL) tolerated; non-NULL free "
         "reaches arts_db_destroy(partGuid)\n");
  return 0;
}
