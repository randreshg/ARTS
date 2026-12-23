/* SPDX-License-Identifier: Apache-2.0 */
/* The part of depv_in_block that needs the runtime's own headers, which name
 * what ocr.h names: holds the create body of the EDTs of one OCR function
 * right after the install, on the creating thread. */
#include "arts/edt.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>

static _Atomic(uint64_t) g_fn;   /* the function whose creates are held */
static _Atomic(uint64_t) g_held; /* the GUID of the held EDT; 0: none */
static _Atomic(uint64_t) g_go;   /* the GUID whose create goes on */

/* The shim's EDTs carry their OCR function in their first parameter. */
static void installed(struct arts_edt_s *edt) {
  const uint64_t fn = atomic_load_explicit(&g_fn, memory_order_acquire);
  const uint64_t *paramv = (const uint64_t *)(edt + 1);
  if (fn == 0u || edt->paramc == 0u || paramv[0] != fn) {
    return;
  }
  const uint64_t guid = (uint64_t)edt->guid;
  atomic_store_explicit(&g_held, guid, memory_order_release);
  while (atomic_load_explicit(&g_go, memory_order_acquire) != guid) {
    sched_yield();
  }
}

static __attribute__((constructor)) void set_hook(void) {
  arts_edt_installed_hook = installed;
}

void hold_creates_of(void *fn) {
  atomic_store_explicit(&g_fn, (uint64_t)(uintptr_t)fn, memory_order_release);
}

/* The held EDT's GUID, taken once. */
uint64_t wait_held(void) {
  uint64_t guid;
  while ((guid = atomic_exchange_explicit(&g_held, 0u, memory_order_acq_rel)) ==
         0u) {
    sched_yield();
  }
  return guid;
}

void let_go(uint64_t guid) {
  atomic_store_explicit(&g_go, guid, memory_order_release);
}
