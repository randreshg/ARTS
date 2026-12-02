/* SPDX-License-Identifier: Apache-2.0
 *
 * A use of a destroyed block's name is caught while the name is kept out of
 * use.  One EDT creates a block B, destroys it (no other rank cached it, so
 * its destroy round ends inside the call and the name is handed back on this
 * worker) and at once creates a block of B's size class.  With the name
 * quarantine the new block gets another name; a task that then names B in a
 * slot finds no block at B's home, and the run ends there with status 1.
 * A name the allocator handed out again at once would resolve to the new
 * block, the slot would be served and the task's body would print the FAIL
 * line.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>

#define NAME "db_name_quarantine_catches"
#define BYTES 64u

/* The stale name's slot was served: B resolved to a block. */
static void stale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  printf("FAIL: " NAME " a destroyed block's name was served\n");
  arts_test_fail();
  arts_shutdown();
}

static void body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &h);
  if (b == NULL_GUID || p == NULL) {
    printf("FAIL: " NAME " the create returned no block\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_db_destroy(b);
  arts_guid_t c = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE,
                                 &h);
  if (c == NULL_GUID || c == b) {
    printf("FAIL: " NAME " the next create of the class got the name just "
           "destroyed\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
  eh.rank = arts_get_current_rank();
  arts_guid_t t = arts_edt_create(stale, 0, NULL, 1, &eh);
  arts_edt_satisfy_slot(t, 0, b, DB_MODE_RO);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_edt_hint_t eh = ARTS_EDT_HINT_DEFAULTS;
  eh.rank = arts_get_current_rank();
  (void)arts_edt_create(body, 0, NULL, 0, &eh);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
