/* SPDX-License-Identifier: Apache-2.0
 *
 * Single-thread invariants for arts_shared_ptr_t: make / copy / release /
 * get and the atomic slot API.  Standalone — compiled against shared.c
 * directly with libc-backed arts_calloc_aligned/arts_free shims (see the
 * bottom of this file), so it needs no ARTS runtime.
 */

#include "arts/utils/shared.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Atomic(int) g_deleted; /* total deleter invocations */
static void *g_last_deleted;   /* object pointer of the most recent delete */

static void counting_deleter(void *obj) {
  atomic_fetch_add_explicit(&g_deleted, 1, memory_order_relaxed);
  g_last_deleted = obj;
}

int main(void) {
  int obj_a = 0xA;
  int obj_b = 0xB;

  /* make: strong=1, get returns the object, deleter not yet run. */
  arts_shared_ptr_t a = arts_shared_make(&obj_a, counting_deleter);
  assert(a != NULL);
  assert(arts_shared_get(a) == &obj_a);
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 0);

  /* copy: strong 1->2; releasing one ref does NOT run the deleter. */
  arts_shared_ptr_t a2 = arts_shared_copy(a);
  assert(a2 == a);
  arts_shared_release(&a);
  assert(a == NULL);                    /* release nulls the handle */
  /* Still one ref alive. */
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 0);

  /* last release runs the deleter exactly once with the right object. */
  arts_shared_release(&a2);
  assert(a2 == NULL);
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 1);
  assert(g_last_deleted == &obj_a);

  /* copy/release of NULL are no-ops. */
  assert(arts_shared_copy(NULL) == NULL);
  arts_shared_ptr_t n = NULL;
  arts_shared_release(&n); /* must not crash */

  /* Atomic slot: store transfers the make ref into the slot. */
  _Atomic(arts_shared_slot_t) slot;
  atomic_init(&slot, (arts_shared_slot_t){0});    /* empty slot {NULL, ext=0} */
  assert(arts_shared_slot_load(&slot) == NULL);   /* empty slot */

  arts_shared_ptr_t b = arts_shared_make(&obj_b, counting_deleter);
  arts_shared_slot_store(&slot, b); /* slot owns b's ref */

  /* load yields a fresh caller-owned ref; releasing it must NOT destroy
   * the object (the slot still holds a ref). */
  arts_shared_ptr_t local = arts_shared_slot_load(&slot);
  assert(local == b);
  assert(arts_shared_get(local) == &obj_b);
  arts_shared_release(&local);
  /* obj_b is still alive in the slot. */
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 1);

  /* exchange to NULL hands the slot's ref back to us; releasing it now
   * destroys obj_b. */
  arts_shared_ptr_t old =
      arts_shared_slot_exchange(&slot, (arts_shared_ptr_t)NULL);
  assert(old == b);
  arts_shared_release(&old);
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 2);
  assert(g_last_deleted == &obj_b);

  /* store over an occupied slot releases the previous occupant. */
  arts_shared_ptr_t c1 = arts_shared_make(&obj_a, counting_deleter);
  arts_shared_ptr_t c2 = arts_shared_make(&obj_b, counting_deleter);
  arts_shared_slot_store(&slot, c1);
  arts_shared_slot_store(&slot, c2); /* c1 released here */
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 3);
  arts_shared_slot_store(&slot, (arts_shared_ptr_t)NULL); /* c2 released */
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 4);

  /* abandon: cancel an unpublished cb WITHOUT running the deleter — an
   * install that loses keeps its object, so the caller still owns it. */
  int obj_c = 0xC;
  arts_shared_ptr_t aborted = arts_shared_make(&obj_c, counting_deleter);
  arts_shared_abandon(&aborted);
  assert(aborted == NULL);
  /* The deleter did not run for obj_c. */
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 4);
  /* The cb must have recycled cleanly: make + fully release another object
   * (would corrupt / miscount on a broken abandon). */
  arts_shared_ptr_t reuse = arts_shared_make(&obj_c, counting_deleter);
  arts_shared_release(&reuse);
  assert(atomic_load_explicit(&g_deleted, memory_order_relaxed) == 5);
  assert(g_last_deleted == &obj_c);
  arts_shared_ptr_t an = NULL;
  arts_shared_abandon(&an); /* NULL no-op must not crash */

  printf("shared_basic: OK\n");
  return 0;
}

/* ── libc-backed shims so the test links without the ARTS runtime ──────── */
void *arts_calloc_aligned(size_t nmemb, size_t size, size_t align) {
  void *p = NULL;
  if (posix_memalign(&p, align, nmemb * size) != 0) {
    abort();
  }
  memset(p, 0, nmemb * size);
  return p;
}
void arts_free(void *ptr) { free(ptr); }
