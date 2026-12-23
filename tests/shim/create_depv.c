/* SPDX-License-Identifier: Apache-2.0 */
/* The create-time dependence array of ocrEdtCreate, an entry of each kind.
 *
 * split  NULL_GUID satisfies its slot with nothing, a block and the block an
 *        event carries arrive in the default mode, read-write, and
 *        UNINITIALIZED_GUID leaves its slot to a later ocrAddDependence.  The
 *        EDT runs on the last rank.
 * label  two creates under one label, the first EDT live while the second
 *        create is made: a block in the second's array is the second EDT's,
 *        and the first gets only what is added under the label afterwards. */
#include "ocr.h"

#include "extensions/ocr-affinity.h"
#include "extensions/ocr-labeling.h"

static void check(const char *what, const ocrEdtDep_t *d, u64 want, u32 mode) {
  const int block = want != 0;
  if ((d->ptr != NULL) != block || d->mode != mode ||
      ocrGuidIsNull(d->guid) == block || (block && *(u64 *)d->ptr != want)) {
    PRINTF("FAIL: %s: guid %lx ptr %p mode %u\n", what,
           (unsigned long)d->guid.guid, d->ptr, (u32)d->mode);
    ocrAbort(1);
  }
}

static ocrGuid_t split(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  check("NULL_GUID", &dv[0], 0, DB_MODE_NULL);
  check("a block", &dv[1], 11, DB_MODE_RW);
  check("an event", &dv[2], 12, DB_MODE_RW);
  check("a slot left open", &dv[3], 13, DB_MODE_RO);
  return NULL_GUID;
}

static ocrGuid_t first(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  check("the label's first EDT", &dv[0], 0, DB_MODE_NULL);
  return NULL_GUID;
}

static ocrGuid_t second(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  check("the label's second EDT", &dv[0], 14, DB_MODE_RW);
  return NULL_GUID;
}

static ocrGuid_t finale(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  (void)dv;
  PRINTF("PASS: every create-time dependence reached its own slot\n");
  ocrShutdown();
  return NULL_GUID;
}

static ocrGuid_t block(u64 value) {
  ocrGuid_t db;
  u64 *p;
  ocrDbCreate(&db, (void **)&p, sizeof(u64), DB_PROP_NONE, NULL_HINT, NO_ALLOC);
  *p = value;
  ocrDbRelease(db);
  return db;
}

static void create(ocrGuid_t *edt, ocrEdt_t fn, u32 depc, ocrGuid_t *depv,
                   u16 props, ocrHint_t *hint, ocrGuid_t *out) {
  ocrGuid_t tpl;
  ocrEdtTemplateCreate(&tpl, fn, 0, depc);
  ocrEdtCreate(edt, tpl, 0, NULL, depc, depv, props, hint, out);
  ocrEdtTemplateDestroy(tpl);
}

ocrGuid_t mainEdt(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc;
  (void)pv;
  (void)dc;
  (void)dv;
  u64 ranks = 0;
  ocrGuid_t affinity, event, range, label, edt, out[3];
  ocrHint_t last;
  ocrAffinityCount(AFFINITY_PD, &ranks);
  ocrAffinityGetAt(AFFINITY_PD, ranks - 1, &affinity);
  ocrHintInit(&last, OCR_HINT_EDT_T);
  ocrSetHintValue(&last, OCR_HINT_EDT_AFFINITY,
                  ocrAffinityToHintValue(affinity));

  ocrEventCreate(&event, OCR_EVENT_STICKY_T, EVT_PROP_TAKES_ARG);
  ocrGuid_t each[4] = {NULL_GUID, block(11), event, UNINITIALIZED_GUID};
  create(&edt, split, 4, each, EDT_PROP_NONE, &last, &out[0]);
  ocrEventSatisfy(event, block(12));
  ocrAddDependence(block(13), edt, 3, DB_MODE_RO);

  ocrGuidRangeCreate(&range, 2, GUID_USER_EDT);
  ocrGuidFromIndex(&label, range, 1);
  ocrGuid_t open = UNINITIALIZED_GUID, given = block(14);
  create(&label, first, 1, &open, GUID_PROP_IS_LABELED, NULL_HINT, &out[1]);
  create(&label, second, 1, &given, GUID_PROP_IS_LABELED, NULL_HINT, &out[2]);
  ocrAddDependence(NULL_GUID, label, 0, DB_MODE_NULL);

  create(&edt, finale, 3, out, EDT_PROP_NONE, NULL_HINT, NULL);
  return NULL_GUID;
}
