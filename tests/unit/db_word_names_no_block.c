/* SPDX-License-Identifier: Apache-2.0
 *
 * A word that names no data block, in a slot that takes a block's name or as
 * the argument of a destroy.  A word's home is read from its top 12 bits; one
 * that is no rank of the run (a small value, NULL_GUID's neighbours, the word
 * of a block homed past the last rank) cannot be routed, and a word whose
 * rank field is zero can equal a route-table marker, so the acquire and the
 * destroy end the run with a line naming the word before any table is
 * touched.  A word whose home is a rank of the run is sent to its home, where
 * a word that names no block there is a miss.  NULL_GUID names nothing and a
 * destroy of it warns and returns.
 *
 * argv[1] names the shape, one per run:
 *   slot_value_ro <v>    an RO slot satisfied with the value v (1, 2, 42);
 *   slot_past_run_rw     an RW slot satisfied with the name of a block homed
 *                        on the first rank past the run;
 *   slot_event_home_rw   an RW slot satisfied with an event's GUID, homed here;
 *   destroy_value        arts_db_destroy of the value 42;
 *   destroy_event_home   arts_db_destroy of an event's GUID, homed here;
 *   destroy_null         arts_db_destroy(NULL_GUID): the run goes on;
 *   hold_null_slot_release, hold_null_slot_downgrade, hold_null_slot_publish
 *                        an EDT whose one RW slot holds NULL_GUID, which holds
 *                        nothing, calls arts_db_release(1),
 *                        arts_db_downgrade_release(1) or arts_db_publish(1)
 *                        (the word 1 reduces to the start NULL_GUID, which
 *                        is no hold): the call does nothing and the slot is
 *                        as it was.
 * A shape the run ends on prints no pass line; an EDT body that runs, or a
 * destroy that returns, in such a shape prints FAIL: and the run ends.  The
 * shapes that go on print their pass line.
 */
#include "arts.h"

#include "arts/gas/guid.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void never_acquired(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: db_word_names_no_block: the EDT whose slot names no "
              "block ran\n");
  arts_shutdown();
}

static void satisfy_one_slot(arts_guid_t word, arts_db_access_mode_t mode) {
  arts_guid_t edt = arts_edt_create(never_acquired, 0, NULL, 1, NULL);
  arts_edt_satisfy_slot(edt, 0, word, mode);
}

enum { HOLD_RELEASE, HOLD_DOWNGRADE, HOLD_PUBLISH };
static const char *const hold_name[3] = {"hold_null_slot_release",
                                         "hold_null_slot_downgrade",
                                         "hold_null_slot_publish"};

static void hold_null_body(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned which = (unsigned)paramv[0];
  if (depv[0].guid != NULL_GUID || depv[0].ptr != NULL ||
      depv[0].mode != DB_MODE_RW) {
    arts_printf("FAIL: db_word_names_no_block %s: the slot arrived as word "
                "%lu mode %d\n",
                hold_name[which], (unsigned long)depv[0].guid,
                (int)depv[0].mode);
    arts_shutdown();
    return;
  }
  if (which == HOLD_RELEASE) {
    arts_db_release((arts_guid_t)1);
  } else if (which == HOLD_DOWNGRADE) {
    arts_db_downgrade_release((arts_guid_t)1);
  } else {
    arts_db_publish((arts_guid_t)1);
  }
  if (depv[0].guid != NULL_GUID || depv[0].ptr != NULL ||
      depv[0].mode != DB_MODE_RW) {
    arts_printf("FAIL: db_word_names_no_block %s: the call left the slot as "
                "word %lu pointer %p mode %d\n",
                hold_name[which], (unsigned long)depv[0].guid, depv[0].ptr,
                (int)depv[0].mode);
  } else {
    arts_printf("PASS: db_word_names_no_block %s\n", hold_name[which]);
  }
  arts_shutdown();
}

static void hold_null_slot(unsigned which) {
  uint64_t pv = which;
  arts_guid_t edt = arts_edt_create(hold_null_body, 1, &pv, 1, NULL);
  arts_edt_satisfy_slot(edt, 0, NULL_GUID, DB_MODE_RW);
}

static void let_through(const char *shape) {
  arts_printf("FAIL: db_word_names_no_block: %s was let through\n", shape);
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *shape = argc > 1 ? argv[1] : "";

  if (strcmp(shape, "slot_value_ro") == 0 && argc > 2) {
    satisfy_one_slot((arts_guid_t)strtoull(argv[2], NULL, 10), DB_MODE_RO);
  } else if (strcmp(shape, "slot_past_run_rw") == 0) {
    satisfy_one_slot(arts_db_name_make(arts_get_total_ranks(), 1, 1),
                     DB_MODE_RW);
  } else if (strcmp(shape, "slot_event_home_rw") == 0) {
    satisfy_one_slot(arts_event_create(NULL), DB_MODE_RW);
  } else if (strcmp(shape, "destroy_value") == 0) {
    arts_db_destroy((arts_guid_t)42);
    let_through(shape);
  } else if (strcmp(shape, "destroy_event_home") == 0) {
    arts_db_destroy(arts_event_create(NULL));
    let_through(shape);
  } else if (strcmp(shape, "hold_null_slot_release") == 0) {
    hold_null_slot(HOLD_RELEASE);
  } else if (strcmp(shape, "hold_null_slot_downgrade") == 0) {
    hold_null_slot(HOLD_DOWNGRADE);
  } else if (strcmp(shape, "hold_null_slot_publish") == 0) {
    hold_null_slot(HOLD_PUBLISH);
  } else if (strcmp(shape, "destroy_null") == 0) {
    arts_db_destroy(NULL_GUID);
    arts_printf("PASS: db_word_names_no_block destroy_null\n");
    arts_shutdown();
  } else {
    arts_printf("FAIL: db_word_names_no_block: unknown shape '%s'\n", shape);
    arts_shutdown();
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
