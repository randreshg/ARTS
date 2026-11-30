/* SPDX-License-Identifier: Apache-2.0 */
/* ocrDbRelease(NULL_GUID) releases nothing and answers success: the EDT's
 * hold on its block keeps its slot, its pointer and its bytes, and a release
 * of the block itself afterwards is the one release the hold takes. */
#include "ocr.h"

static ocrGuid_t worker(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc; (void)pv;
  u8 status = ocrDbRelease(NULL_GUID);
  u64 *bytes = dc == 1 ? (u64 *)dv[0].ptr : NULL;
  if (status != 0 || bytes == NULL || *bytes != 42 ||
      ocrGuidIsNull(dv[0].guid)) {
    PRINTF("FAIL: ocrDbRelease(NULL_GUID) returned %u, the slot holds guid=%lx "
           "ptr=%p\n",
           (unsigned)status, (unsigned long)dv[0].guid.guid, dv[0].ptr);
    ocrAbort(1);
    return NULL_GUID;
  }
  *bytes = 43;
  ocrDbRelease(dv[0].guid);
  ocrDbDestroy(dv[0].guid);
  PRINTF("PASS: ocrDbRelease(NULL_GUID) changes nothing\n");
  ocrShutdown();
  return NULL_GUID;
}

ocrGuid_t mainEdt(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc; (void)pv; (void)dc; (void)dv;
  ocrGuid_t db, tpl, edt;
  u64 *bytes;
  ocrDbCreate(&db, (void **)&bytes, sizeof(*bytes), DB_PROP_NONE, NULL_HINT,
              NO_ALLOC);
  *bytes = 42;
  ocrDbRelease(db);
  ocrEdtTemplateCreate(&tpl, worker, 0, 1);
  ocrEdtCreate(&edt, tpl, 0, NULL, 1, NULL, EDT_PROP_NONE, NULL_HINT, NULL);
  ocrEdtTemplateDestroy(tpl);
  ocrAddDependence(db, edt, 0, DB_MODE_RW);
  return NULL_GUID;
}
