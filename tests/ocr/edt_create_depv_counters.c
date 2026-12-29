/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_create_depv_counters — three phases of creations between four marks, for
 * the registration's record check of the creation's and the satisfy's
 * counters.
 *
 * main_edt makes every creation and every mark in its own body, on rank 0; the
 * EDTs run on the last rank.  Each phase creates 16 EDTs:
 *   1  of 8 slots, all satisfied by the creation: four NULL_GUID, three
 *      values, and a block read (a fourth value on several ranks, where the
 *      block's reads would add rank 0's answers to the messages it sends);
 *   2  the same slots, satisfied one by one after the creation;
 *   3  of one slot, not given and then registered on an event that has fired
 *      with NULL_GUID.
 * Each EDT's completion lowers a latch whose fire runs the EDT that ends the
 * run.  The latch counts main_edt too, which lowers it after the last mark, so
 * no satisfy but the phases' own is made between two marks.
 */

#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define EDTS 16u
#define SLOTS 8u

/* paramv: whether the last slot holds the block */
static void body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  for (uint32_t i = 0; i < depc; i++) {
    const bool block = paramv[0] != 0u && i + 1u == depc;
    const arts_guid_t want = i < SLOTS / 2u ? NULL_GUID : (arts_guid_t)(2u * i);
    if (block ? depv[i].ptr == NULL || *(const unsigned char *)depv[i].ptr != 7u
              : depv[i].ptr != NULL || depv[i].guid != want) {
      arts_printf("FAIL: edt_create_depv_counters: slot %u holds %lx\n", i,
                  (unsigned long)depv[i].guid);
      arts_test_fail();
    }
  }
}

static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_create_depv_counters\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int last = arts_get_total_ranks() - 1u;
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(3 * EDTS + 1);
  const arts_guid_t latch = arts_event_create(&lh);
  const arts_guid_t end =
      arts_edt_create(end_edt, 0, NULL, 1, NULL,
                      &(arts_edt_hint_t){.rank = arts_get_current_rank(),
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(latch, end, 0, DB_MODE_SCALAR);

  arts_edt_dep_t dep[SLOTS];
  for (uint32_t i = 0; i < SLOTS; i++) {
    dep[i] = (arts_edt_dep_t){.guid = i < SLOTS / 2u ? NULL_GUID
                                                     : (arts_guid_t)(2u * i),
                              .mode = DB_MODE_SCALAR};
  }
  const uint64_t with_block = last == 0u ? 1u : 0u;
  if (with_block != 0u) {
    void *p = NULL;
    arts_guid_t b = arts_db_create(&p, 64u, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
    memset(p, 7, 64u);
    arts_db_release(b);
    dep[SLOTS - 1u] = (arts_edt_dep_t){.guid = b, .mode = DB_MODE_RO};
  }
  const uint64_t none = 0u;
  const arts_guid_t fired = arts_event_create(NULL);
  arts_event_satisfy(fired, NULL_GUID);

  const arts_edt_hint_t h = {
      .rank = last, .completion_event = latch, .worker = ARTS_HINT_ANY_WORKER};
  arts_counter_mark(1u);
  for (uint32_t e = 0; e < EDTS; e++) {
    (void)arts_edt_create(body, 1, &with_block, SLOTS, dep, &h);
  }
  arts_counter_mark(2u);
  for (uint32_t e = 0; e < EDTS; e++) {
    arts_guid_t g = arts_edt_create(body, 1, &with_block, SLOTS, NULL, &h);
    for (uint32_t i = 0; i < SLOTS; i++) {
      arts_edt_satisfy_slot(g, i, dep[i].guid, dep[i].mode);
    }
  }
  arts_counter_mark(3u);
  for (uint32_t e = 0; e < EDTS; e++) {
    arts_guid_t g = arts_edt_create(body, 1, &none, 1, NULL, &h);
    arts_event_add_dependence_to_edt(fired, g, 0, DB_MODE_SCALAR);
  }
  arts_counter_mark(4u);
  arts_event_satisfy_slot(latch, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
