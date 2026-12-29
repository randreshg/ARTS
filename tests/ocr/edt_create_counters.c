/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_create_counters — the counters of an EDT's creation (its slots, how it
 * was placed, its depth) and of a satisfy that carries NULL_GUID, on a fixed
 * creation tree.  The registration's record check holds each counter to its
 * value; the program judges nothing itself.
 *
 * Every EDT is created on rank 0; the last rank is L.
 *   main (depth 0, the runtime's creation, no slot)
 *     end  (1): the current rank, 1 slot, waits for the latch
 *     A    (1): a NULL hint
 *     B    (0): ARTS_HINT_ANY_RANK with same_depth
 *     C    (1): the current rank, 2 slots, satisfied with NULL_GUID and
 *               with the value 42
 *       D  (2): a NULL hint; a chain of 15 links on the current rank follows
 *               it, at depths 3 to 17
 *       E  (2): rank L
 * A and B are two consecutive draws of rank 0's rotation, so on two ranks
 * exactly one of them is created for the other rank, as E is.  D's creator is
 * at depth 1: D takes the rotation when the bound is above 1 and rank 0
 * otherwise, and the chain is created where D runs, so a run on several ranks
 * is given a bound of 1.
 *
 * The latch counts A, B, E and the chain's last link; its fire satisfies
 * end's slot with NULL_GUID.
 */

#include <stdint.h>

#include "arts.h"

#define CHAIN_LAST 17u

static void decr(arts_guid_t latch) {
  arts_event_satisfy_slot(latch, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void leaf(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  decr((arts_guid_t)paramv[0]);
}

/* [latch, own depth] */
static void chain(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (paramv[1] < CHAIN_LAST) {
    uint64_t p[2] = {paramv[0], paramv[1] + 1u};
    (void)arts_edt_create(chain, 2, p, 0, NULL,
                          &(arts_edt_hint_t){.rank = ARTS_HINT_CURRENT_RANK,
                                             .worker = ARTS_HINT_ANY_WORKER});
  } else {
    decr((arts_guid_t)paramv[0]);
  }
}

static void c_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t p[2] = {paramv[0], 2u};
  (void)arts_edt_create(chain, 2, p, 0, NULL, NULL);
  (void)arts_edt_create(leaf, 1, paramv, 0, NULL,
                        &(arts_edt_hint_t){.rank = arts_get_total_ranks() - 1u,
                                           .worker = ARTS_HINT_ANY_WORKER});
}

static void end_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(4);
  uint64_t latch = (uint64_t)arts_event_create(&lh);

  const arts_edt_hint_t here = {.rank = ARTS_HINT_CURRENT_RANK,
                                .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t end = arts_edt_create(end_edt, 0, NULL, 1, NULL, &here);
  arts_add_dependence((arts_guid_t)latch, end, 0, DB_MODE_SCALAR);

  (void)arts_edt_create(leaf, 1, &latch, 0, NULL, NULL);
  (void)arts_edt_create(leaf, 1, &latch, 0, NULL,
                        &(arts_edt_hint_t){.rank = ARTS_HINT_ANY_RANK,
                                           .same_depth = true,
                                           .worker = ARTS_HINT_ANY_WORKER});

  arts_guid_t c = arts_edt_create(c_edt, 1, &latch, 2, NULL, &here);
  arts_edt_satisfy_slot(c, 0, NULL_GUID, DB_MODE_SCALAR);
  arts_edt_satisfy_slot(c, 1, (arts_guid_t)42, DB_MODE_SCALAR);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
