/* SPDX-License-Identifier: Apache-2.0 */
/* The array of create-time dependences lies in a data block that the new EDT
 * writes, so ocrEdtCreate may not read it once the EDT can run.
 *
 * mainEdt holds the block and keeps the array in it.  The create is held right
 * after the install (held_create.c), so each order is made:
 *   ready    {the block, a slot left open}: a helper adds the open slot's
 *            dependence, the child runs and overwrites every entry with a word
 *            that names no object, and only then does the create go on;
 *   event    {the block, a fired event}: another EDT that holds the block for
 *            writing overwrites every entry while the create is held; the
 *            child must still be registered on the event it was given. */
#include "ocr.h"

#include <sched.h>
#include <stdatomic.h>

void hold_creates_of(void *fn);
uint64_t wait_held(void);
void let_go(uint64_t guid);

#define ENTRIES 2
#define NO_OBJECT ((intptr_t)43) /* odd, and the GUID of no event */

static _Atomic(unsigned int) g_started, g_ran;

static void overwrite(ocrGuid_t *entry) {
  for (u32 i = 0; i < ENTRIES; i++) {
    entry[i].guid = NO_OBJECT;
  }
}

static ocrGuid_t ready_child(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  overwrite((ocrGuid_t *)dv[0].ptr);
  atomic_store_explicit(&g_ran, 1u, memory_order_release);
  return NULL_GUID;
}

static ocrGuid_t helper(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  (void)dv;
  atomic_store_explicit(&g_started, 1u, memory_order_release);
  const uint64_t held = wait_held();
  ocrGuid_t child = {.guid = (intptr_t)held};
  ocrAddDependence(NULL_GUID, child, 1, DB_MODE_NULL);
  while (atomic_load_explicit(&g_ran, memory_order_acquire) == 0u) {
    sched_yield();
  }
  let_go(held);
  return NULL_GUID;
}

static ocrGuid_t writer(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  atomic_store_explicit(&g_started, 2u, memory_order_release);
  const uint64_t held = wait_held();
  overwrite((ocrGuid_t *)dv[0].ptr);
  let_go(held);
  return NULL_GUID;
}

static ocrGuid_t event_child(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  if (dc != 2 || dv[0].ptr == NULL || dv[1].ptr == NULL ||
      *(u64 *)dv[1].ptr != 7) {
    PRINTF("FAIL: the event's slot does not hold what the event carried\n");
    ocrAbort(1);
  }
  return NULL_GUID;
}

static ocrGuid_t finale(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  (void)dv;
  PRINTF("PASS: ocrEdtCreate reads its array before the EDT can run\n");
  ocrShutdown();
  return NULL_GUID;
}

static ocrGuid_t create(ocrEdt_t fn, u32 depc, ocrGuid_t *depv,
                        ocrGuid_t *out) {
  ocrGuid_t tpl, edt;
  ocrEdtTemplateCreate(&tpl, fn, 0, depc);
  ocrEdtCreate(&edt, tpl, 0, NULL, depc, depv, EDT_PROP_NONE, NULL_HINT, out);
  ocrEdtTemplateDestroy(tpl);
  return edt;
}

static void wait_started(unsigned int n) {
  while (atomic_load_explicit(&g_started, memory_order_acquire) != n) {
    sched_yield();
  }
}

ocrGuid_t mainEdt(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  (void)dv;
  ocrGuid_t block, data, event, last, out[2];
  ocrGuid_t *entry;
  u64 *word;
  ocrDbCreate(&block, (void **)&entry, ENTRIES * sizeof(ocrGuid_t),
              DB_PROP_NONE, NULL_HINT, NO_ALLOC);
  ocrDbCreate(&data, (void **)&word, sizeof(u64), DB_PROP_NONE, NULL_HINT,
              NO_ALLOC);
  *word = 7;
  ocrDbRelease(data);
  ocrEventCreate(&last, OCR_EVENT_ONCE_T, EVT_PROP_NONE);

  create(helper, 0, NULL, NULL);
  wait_started(1u);
  entry[0] = block;
  entry[1] = UNINITIALIZED_GUID;
  hold_creates_of((void *)ready_child);
  create(ready_child, ENTRIES, entry, &out[0]);

  create(writer, 1, &block, NULL);
  wait_started(2u);
  ocrEventCreate(&event, OCR_EVENT_STICKY_T, EVT_PROP_TAKES_ARG);
  ocrEventSatisfy(event, data);
  entry[0] = block;
  entry[1] = event;
  hold_creates_of((void *)event_child);
  create(event_child, ENTRIES, entry, &out[1]);

  ocrGuid_t ends[3] = {out[0], out[1], last};
  create(finale, 3, ends, NULL);
  ocrEventSatisfy(last, NULL_GUID);
  return NULL_GUID;
}
