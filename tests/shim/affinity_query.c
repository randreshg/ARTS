/* SPDX-License-Identifier: Apache-2.0 */
/* ocrAffinityQuery answers the rank an object lives on: for a data block
 * created with an affinity hint on the last rank and for an event created
 * there, on that rank and on every other; and the affinity it answers, passed
 * through ocrAffinityToHintValue as an EDT's affinity hint, creates the EDT on
 * that rank.  An event created here answers this rank. */
#include "ocr.h"
#include "extensions/ocr-affinity.h"

static void fail(const char *what) {
  PRINTF("FAIL: %s\n", what);
  ocrAbort(1);
}

static u64 answer(ocrGuid_t object) {
  u64 count = 1;
  ocrGuid_t aff;
  aff.guid = 0;
  if (ocrAffinityQuery(object, &count, &aff) != 0 || count != 1) {
    fail("ocrAffinityQuery gave no affinity");
  }
  return (u64)aff.guid;
}

static u64 current_rank(void) {
  ocrGuid_t aff;
  ocrAffinityGetCurrent(&aff);
  return (u64)aff.guid;
}

static ocrGuid_t leaf(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc; (void)dc; (void)dv;
  if (current_rank() != pv[0]) {
    fail("an EDT hinted at a queried affinity ran on another rank");
    return NULL_GUID;
  }
  PRINTF("PASS: ocrAffinityQuery names the rank of a block and of an event\n");
  ocrShutdown();
  return NULL_GUID;
}

/* pv[0]: the last rank; pv[1]: the block, created hinted at it. */
static ocrGuid_t probe(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc; (void)dc; (void)dv;
  u64 last = pv[0];
  ocrGuid_t block;
  block.guid = (intptr_t)pv[1];
  if (current_rank() != last) {
    fail("the probe EDT ran on another rank than its hint");
    return NULL_GUID;
  }
  ocrGuid_t event;
  ocrEventCreate(&event, OCR_EVENT_STICKY_T, EVT_PROP_NONE);
  if (answer(event) != last) {
    fail("an event created on the last rank answers another rank");
    return NULL_GUID;
  }
  if (answer(block) != last) {
    fail("a block hinted at the last rank answers another rank (queried there)");
    return NULL_GUID;
  }
  ocrEventDestroy(event);

  ocrGuid_t aff;
  aff.guid = (intptr_t)answer(block);
  ocrHint_t hint;
  ocrHintInit(&hint, OCR_HINT_EDT_T);
  ocrSetHintValue(&hint, OCR_HINT_EDT_AFFINITY, ocrAffinityToHintValue(aff));
  ocrGuid_t tpl, edt;
  ocrEdtTemplateCreate(&tpl, leaf, 1, 0);
  u64 param = last;
  ocrEdtCreate(&edt, tpl, 1, &param, 0, NULL, EDT_PROP_NONE, &hint, NULL);
  ocrEdtTemplateDestroy(tpl);
  return NULL_GUID;
}

ocrGuid_t mainEdt(u32 pc, u64 *pv, u32 dc, ocrEdtDep_t dv[]) {
  (void)pc; (void)pv; (void)dc; (void)dv;
  u64 ranks = 0;
  ocrAffinityCount(AFFINITY_PD, &ranks);
  ocrGuid_t last;
  ocrAffinityGetAt(AFFINITY_PD, ranks - 1u, &last);

  ocrGuid_t here_event;
  ocrEventCreate(&here_event, OCR_EVENT_STICKY_T, EVT_PROP_NONE);
  if (answer(here_event) != current_rank()) {
    fail("an event created here answers another rank");
    return NULL_GUID;
  }
  ocrEventDestroy(here_event);

  ocrHint_t dbh;
  ocrHintInit(&dbh, OCR_HINT_DB_T);
  ocrSetHintValue(&dbh, OCR_HINT_DB_AFFINITY, ocrAffinityToHintValue(last));
  ocrGuid_t block;
  u64 *p = NULL;
  ocrDbCreate(&block, (void **)&p, sizeof(*p), DB_PROP_NONE, &dbh, NO_ALLOC);
  if (p == NULL) {
    fail("a data block was created with no pointer");
    return NULL_GUID;
  }
  *p = 1;
  ocrDbRelease(block);
  if (answer(block) != ranks - 1u) {
    fail("a block hinted at the last rank answers another rank");
    return NULL_GUID;
  }

  ocrHint_t eh;
  ocrHintInit(&eh, OCR_HINT_EDT_T);
  ocrSetHintValue(&eh, OCR_HINT_EDT_AFFINITY, ocrAffinityToHintValue(last));
  ocrGuid_t tpl, edt;
  ocrEdtTemplateCreate(&tpl, probe, 2, 0);
  u64 params[2] = {ranks - 1u, (u64)block.guid};
  ocrEdtCreate(&edt, tpl, 2, params, 0, NULL, EDT_PROP_NONE, &eh, NULL);
  ocrEdtTemplateDestroy(tpl);
  return NULL_GUID;
}
