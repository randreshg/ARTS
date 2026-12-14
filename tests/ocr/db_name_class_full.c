/* SPDX-License-Identifier: Apache-2.0
 *
 * A size class that has no name left refuses the create with an error naming
 * the class.  The largest class (the length ARTS_DB_SIZE_MAX) has one name
 * per rank, since two starts of its stride do not fit the position field, so
 * the second create of that length on one rank finds the class full.  Neither
 * block takes the creator's hold or memory: ARTS_DB_PROP_NO_ACQUIRE creates
 * the descriptor alone.
 *
 * The first block is kept alive across the second create, so no name has
 * returned to the class.  The run ends in the second create with status 1 and
 * the class's exhaustion error: the class, its byte range and stride, the
 * rank and EDT of the create (here the home's own) and the class's census,
 * one name, in use; the program's own FAIL line is printed only when a create
 * returns that the class could not name.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>

#define NAME "db_name_class_full"
#define TOP_CLASS 1022u

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  void *p = NULL;
  arts_guid_t first = arts_db_create(&p, ARTS_DB_SIZE_MAX, ARTS_DB,
                                     ARTS_DB_PROP_NO_ACQUIRE, &h);
  if (first == NULL_GUID || arts_db_start(first) != first ||
      arts_db_size_bound(first) != ARTS_DB_SIZE_MAX ||
      ((uint64_t)first >> ARTS_WORD_CLASS_SHIFT & 1023u) != TOP_CLASS ||
      arts_db_home(first) != arts_get_current_rank()) {
    printf("FAIL: " NAME " the first create returned word %llu\n",
           (unsigned long long)first);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_guid_t second = arts_db_create(&p, ARTS_DB_SIZE_MAX, ARTS_DB,
                                      ARTS_DB_PROP_NO_ACQUIRE, &h);
  printf("FAIL: " NAME " the second create of the full class returned word "
         "%llu\n",
         (unsigned long long)second);
  arts_test_fail();
  arts_shutdown();
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
