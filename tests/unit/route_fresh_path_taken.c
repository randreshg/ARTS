/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* route_fresh_path_taken — a create of a GUID it minted itself reserves the
 * GUID's slot by the fresh path, and every other create by the general one.
 *
 * The oracle is the slot's claim_key.  A general reservation publishes a key
 * by a claim, whose owner writes the key into claim_key first, and the slot
 * is reclaimable only after the key's object retires, so claim_key == G for
 * as long as G lives in a slot a claim published.  The fresh path never
 * writes claim_key, and G was never claimed anywhere, so a fresh slot's
 * claim_key is never G.  Each GUID the program made is checked while its
 * object lives, on the rank whose slot holds it, by an EDT the creator hands
 * it to (an EDT checks its own slot):
 *   - fresh: EDTs, events and data blocks (acquiring and NO_ACQUIRE) created
 *     for this rank with minted GUIDs, and the creator's own descriptor of a
 *     data block homed on another rank, installed under the name the creator
 *     took before its create left;
 *   - general: creates of reserved EDT and event GUIDs, each EDT and event a
 *     create on another rank homed here, and the home's install of a data
 *     block a create from another rank names (acquiring or NO_ACQUIRE): a
 *     message of the block can reach its home before the create and reserve
 *     the name's slot, so the arrival installs into the slot the engine's
 *     reservation names, which a fresh publication would find taken.
 * Only GUIDs the program made are judged, so the runtime's own creates do
 * not enter the oracle.
 *
 * A data block's name can be handed out again once its destroy round ended,
 * and a name's second block is a different object in the same slot.  So no
 * block is destroyed before every check was made: the checkers form a group,
 * and each rank destroys the blocks it is home of only after the group
 * completed, then waits for its route table to hold none of the program's
 * blocks.  The program's work runs in a set-up EDT, whose completion the
 * final EDT also waits for, so the end follows every EDT's completion.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/gas/route_table.h"

enum { FRESH = 0, GENERAL = 1 };

#define SETTLE_MS 20000L
#define MAX_REMOTE 8u

static _Atomic(unsigned int) g_checked;

/* Judge `g` on this rank: its slot's claim_key against the path it took.  The
 * object must be installed here: a miss would make the lookup below reserve
 * the GUID itself, which reads as the general path whatever the create did. */
static void judge(arts_guid_t g, int path, const char *what) {
  arts_shared_ptr_t h = arts_route_table_lookup(g);
  if (h == NULL) {
    arts_printf("FAIL: route_fresh_path_taken %s %lu is not installed on rank "
                "%u\n",
                what, (unsigned long)g, arts_get_current_rank());
    arts_test_fail();
    return;
  }
  arts_route_item_t *slot = NULL;
  arts_route_table_reserve_or_lookup(g, &slot);
  arts_guid_t ck = atomic_load_explicit(&slot->claim_key, memory_order_relaxed);
  bool general = ck == g;
  if (general != (path == GENERAL)) {
    arts_printf("FAIL: route_fresh_path_taken %s %lu took the %s path on rank "
                "%u\n",
                what, (unsigned long)g, general ? "general" : "fresh",
                arts_get_current_rank());
    arts_test_fail();
  }
  arts_shared_release(&h);
  atomic_fetch_add_explicit(&g_checked, 1u, memory_order_relaxed);
}

/* paramv: path, what (0 EDT) */
static void self_check(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge(arts_edt_get_current_guid(), (int)paramv[0],
        paramv[1] ? "reserved EDT" : "EDT");
}

/* paramv: guid, path, kind (1 event, 2 data block), destroy (events only: a
 * block is destroyed after every check), then (an event satisfied once the
 * check is done, or NULL_GUID) */
static void check_other(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  judge(g, (int)paramv[1], paramv[2] == 1u ? "event" : "data block");
  if (paramv[3] && paramv[2] == 1u) {
    arts_event_destroy(g);
  }
  if ((arts_guid_t)paramv[4] != NULL_GUID) {
    arts_event_satisfy((arts_guid_t)paramv[4], NULL_GUID);
  }
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t guid, arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.guid = guid;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t latch_on_rank(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static void check_later(arts_guid_t g, int path, uint64_t kind,
                        unsigned int rank, arts_guid_t group, bool destroy) {
  uint64_t pv[5] = {(uint64_t)g, (uint64_t)path, kind, destroy ? 1u : 0u,
                    (uint64_t)NULL_GUID};
  (void)edt_on(check_other, rank, 5, pv, 0, NULL_GUID, group);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* Runs on every rank once the checkers' group completed.  paramv: the final
 * latch, the clock at the first poll (0 before it), the count of blocks, the
 * blocks' names.  Destroys the blocks this rank is home of, then polls until
 * its route table holds none of them. */
static void reap(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int me = arts_get_current_rank();
  unsigned int count = (unsigned int)paramv[2];
  uint64_t since = paramv[1];
  if (since == 0u) {
    for (unsigned int i = 0; i < count; i++) {
      arts_guid_t g = (arts_guid_t)paramv[3 + i];
      if (arts_guid_get_rank(g) == me) {
        arts_db_destroy(g);
      }
    }
    since = (uint64_t)now_ms();
  }
  bool installed = false;
  for (unsigned int i = 0; i < count; i++) {
    arts_shared_ptr_t h =
        arts_route_table_lookup_db((arts_guid_t)paramv[3 + i]);
    installed = installed || arts_shared_get(h) != NULL;
    arts_shared_release(&h);
  }
  if (installed && now_ms() - (long)since <= SETTLE_MS) {
    uint64_t pv[3u + count];
    memcpy(pv, paramv, sizeof(pv));
    pv[1] = since;
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = me;
    (void)arts_edt_create(reap, 3u + count, pv, 0, NULL, &h);
    return;
  }
  if (installed) {
    arts_printf("FAIL: route_fresh_path_taken rank %u: a destroyed block is "
                "still installed\n",
                me);
    arts_test_fail();
  }
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("PASS: route_fresh_path_taken %u checks on rank 0\n",
              atomic_load_explicit(&g_checked, memory_order_relaxed));
  arts_shutdown();
}

/* paramv: the set-up's own completion event. */
static void setup(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t setup_done = (arts_guid_t)paramv[0];
  unsigned int here = arts_get_current_rank();
  unsigned int n = arts_get_total_ranks();
  arts_event_hint_t fh = ARTS_EVENT_HINT_LATCH(1);
  fh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&fh);
  uint64_t blocks[2u + 2u * MAX_REMOTE];
  unsigned int nblocks = 0;
  if (n - 1u > MAX_REMOTE) {
    arts_printf("FAIL: route_fresh_path_taken supports %u ranks at most\n",
                MAX_REMOTE + 1u);
    arts_test_fail();
    arts_shutdown();
    return;
  }

  /* EDTs: minted for this rank, and created under a reserved GUID. */
  uint64_t fresh_pv[2] = {FRESH, 0u};
  uint64_t general_pv[2] = {GENERAL, 1u};
  (void)edt_on(self_check, here, 2, fresh_pv, 0, NULL_GUID, group);
  (void)edt_on(self_check, here, 2, general_pv, 0,
               arts_guid_reserve(ARTS_GUID_EDT, here), group);

  /* Events: minted, and labeled from a reserved range. */
  arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
  check_later(arts_event_create(&eh), FRESH, 1u, here, group, true);
  arts_guid_t range =
      arts_guid_reserve_range(ARTS_GUID_EVENT, 4, ARTS_HINT_CURRENT_RANK);
  for (unsigned int i = 0; i < 4; i++) {
    arts_event_hint_t lh = ARTS_EVENT_HINT_DEFAULTS;
    lh.guid = arts_guid_from_index(range, i);
    check_later(arts_event_create(&lh), GENERAL, 1u, here, group, true);
  }

  /* Data blocks: minted, acquiring and NO_ACQUIRE. */
  void *p = NULL;
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = here;
  arts_guid_t d1 = arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
  arts_db_release(d1);
  blocks[nblocks++] = (uint64_t)d1;
  check_later(d1, FRESH, 2u, here, group, false);
  arts_guid_t d2 =
      arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  blocks[nblocks++] = (uint64_t)d2;
  check_later(d2, FRESH, 2u, here, group, false);

  /* Every other rank: a minted EDT, event and data block homed there. */
  for (unsigned int r = 0; r < n; r++) {
    if (r == here) {
      continue;
    }
    uint64_t remote_pv[2] = {GENERAL, 0u};
    (void)edt_on(self_check, r, 2, remote_pv, 0, NULL_GUID, group);

    arts_event_hint_t reh = ARTS_EVENT_HINT_DEFAULTS;
    reh.rank = r;
    arts_guid_t ev = arts_event_create(&reh);
    /* Checked at its home once it fired there, so its create has
     * installed it. */
    uint64_t epv[5] = {(uint64_t)ev, GENERAL, 1u, 1u, (uint64_t)NULL_GUID};
    arts_guid_t chk = edt_on(check_other, r, 5, epv, 1, NULL_GUID, group);
    arts_add_dependence(ev, chk, 0, DB_MODE_SCALAR);
    arts_event_satisfy(ev, NULL_GUID);

    arts_db_hint_t xh = ARTS_DB_HINT_DEFAULTS;
    xh.rank = r;
    arts_guid_t dr = arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NONE, &xh);
    arts_db_release(dr);
    blocks[nblocks++] = (uint64_t)dr;
    /* The creator's own descriptor is checked here first; then the home's
     * checker, which holds the block read-only, looks at the home's. */
    arts_event_hint_t ah = ARTS_EVENT_HINT_DEFAULTS;
    ah.rank = r;
    arts_guid_t after = arts_event_create(&ah);
    uint64_t hpv[5] = {(uint64_t)dr, GENERAL, 2u, 0u, (uint64_t)NULL_GUID};
    arts_guid_t home = edt_on(check_other, r, 5, hpv, 2, NULL_GUID, group);
    arts_add_dependence(after, home, 0, DB_MODE_SCALAR);
    arts_add_dependence(dr, home, 1, DB_MODE_RO);
    uint64_t cpv[5] = {(uint64_t)dr, FRESH, 2u, 0u, (uint64_t)after};
    (void)edt_on(check_other, here, 5, cpv, 0, NULL_GUID, group);

    /* A block homed there that takes no hold: the create leaves no descriptor
     * here, and the home's install is the one to judge.  Its checker holds
     * the block, so it runs once the create's arrival installed it. */
    arts_guid_t dn =
        arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &xh);
    blocks[nblocks++] = (uint64_t)dn;
    uint64_t npv[5] = {(uint64_t)dn, GENERAL, 2u, 0u, (uint64_t)NULL_GUID};
    arts_guid_t nhome = edt_on(check_other, r, 5, npv, 1, NULL_GUID, group);
    arts_add_dependence(dn, nhome, 0, DB_MODE_RO);
  }

  /* Once every checker completed, each rank reaps its blocks. */
  arts_guid_t reaped = latch_on_rank(here, (int32_t)n);
  arts_guid_t fin = edt_on(finish, here, 0, NULL, 2, NULL_GUID, NULL_GUID);
  arts_add_dependence(reaped, fin, 0, DB_MODE_SCALAR);
  arts_add_dependence(setup_done, fin, 1, DB_MODE_SCALAR);
  uint64_t rpv[3u + 2u + 2u * MAX_REMOTE];
  rpv[0] = (uint64_t)reaped;
  rpv[1] = 0u;
  rpv[2] = nblocks;
  memcpy(&rpv[3], blocks, nblocks * sizeof(uint64_t));
  for (unsigned int r = 0; r < n; r++) {
    arts_guid_t rp = edt_on(reap, r, 3u + nblocks, rpv, 1, NULL_GUID, NULL_GUID);
    arts_add_dependence(group, rp, 0, DB_MODE_SCALAR);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_event_hint_t sh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t setup_done = arts_event_create(&sh);
  uint64_t pv = (uint64_t)setup_done;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  h.completion_event = setup_done;
  (void)arts_edt_create(setup, 1, &pv, 0, NULL, &h);
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
