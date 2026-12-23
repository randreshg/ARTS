/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_name_class_exhausted -- a size class with no free name at its home ends
 * the run at the create that needs one, with the class's error, and at no
 * earlier point: not while the creating rank's lease still holds names, and
 * not at a request it sent ahead of need.
 *
 * Two ranks, rank 0 the home.  No block takes a hold
 * (ARTS_DB_PROP_NO_ACQUIRE), so nothing is allocated for one.  Modes (the
 * first argument):
 *   tib    The 1 TiB class, 3 names on a rank and no share of them on two
 *          ranks: rank 1 creates three blocks homed on rank 0, each with a
 *          name a batch of the home brought it; once the home installed all
 *          three, rank 1 prints that they returned and creates a fourth,
 *          whose request finds no name: the home ends the run naming rank 1
 *          and the waiting EDT, 3 names in use and none handed out.
 *   spec   The 4 GiB class, 1,023 names on a rank, a share of 7 for rank 1:
 *          rank 1 creates 1,023 blocks homed on rank 0, its share and then
 *          names its lease asked for ahead of need, until the home's
 *          requests ahead of need find none left, which ends nothing; once
 *          the home installed all 1,023, rank 1 prints that they returned
 *          and creates once more, and that create's request ends the run
 *          naming rank 1 and its EDT, with 1,023 names in use and none
 *          handed out.
 *   home   The 4 GiB class on its home: rank 0 creates 1,016 blocks on
 *          itself, none of them on a slot of rank 1's share, prints that
 *          they returned and creates once more: the run ends naming rank 0
 *          and its EDT, 1,016 names in use and rank 1's 7 handed out and
 *          not created.
 * The error is printed by the home with status 1; a create that returns past
 * the class's last name prints FAIL.  The wait for the home's installs is an
 * EDT that re-creates itself and fails the run at its bound.
 *
 * Arguments: <mode> [bound ms] (20000).  Needs no debug facility.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define HOME 0u
#define CREATOR 1u
#define SIZE_1T ((uint64_t)1u << 40)
#define SIZE_4G ((uint64_t)4u << 30)
#define MAX_NAMES 1024u

enum mode_e { MODE_TIB, MODE_SPEC, MODE_HOME };

static enum mode_e g_mode;
static unsigned int g_cls;
static uint64_t g_size;
static long g_bound_ms = 20000L;
/* The creating rank's names, written by its one creating EDT. */
static uint64_t g_names[MAX_NAMES];

static const char *mode_name(void) {
  return g_mode == MODE_TIB ? "tib" : g_mode == MODE_SPEC ? "spec" : "home";
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static void fail_and_end(void) {
  arts_test_fail();
  arts_shutdown();
}

static arts_guid_t create_on(unsigned int home) {
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = home;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, g_size, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID || p != NULL || arts_guid_get_rank(g) != home ||
      arts_db_start(g) != g ||
      (unsigned int)ARTS_GUID_DB_GET_SZHINT(g) != g_cls) {
    arts_printf("FAIL: db_name_class_exhausted %s: a create returned %lu, not "
                "a start of class %u homed on rank %u\n",
                mode_name(), (unsigned long)g, g_cls, home);
    fail_and_end();
    return NULL_GUID;
  }
  return g;
}

/* n names, pairwise distinct. */
static bool distinct(unsigned int n) {
  for (unsigned int i = 0; i < n; i++) {
    for (unsigned int j = i + 1u; j < n; j++) {
      if (g_names[i] == g_names[j]) {
        arts_printf("FAIL: db_name_class_exhausted %s: creates %u and %u were "
                    "given the same name %lu\n",
                    mode_name(), i, j, (unsigned long)g_names[i]);
        fail_and_end();
        return false;
      }
    }
  }
  return true;
}

/* The create past the class's last name, on the rank that made the others.
 * paramv: the creates that returned. */
static void last_create(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int home = HOME;
  arts_printf("db_name_class_exhausted %s: %lu creates returned, every block "
              "installed at its home\n",
              mode_name(), (unsigned long)paramv[0]);
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = home;
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, g_size, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &dh);
  arts_printf("FAIL: db_name_class_exhausted %s: the create past the class's "
              "last name returned %lu\n",
              mode_name(), (unsigned long)g);
  fail_and_end();
}

/* Rank 0, re-creating itself until the class's blocks installed at the home
 * number those the creates returned.  paramv: that number, the clock at the
 * first poll. */
static void settle(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t want = paramv[0];
  uint64_t since = paramv[1] != 0u ? paramv[1] : (uint64_t)now_ms();
  uint64_t slots = arts_db_class_slots(g_cls);
  uint64_t installed = 0;
  for (uint64_t s = 0; s < slots; s++) {
    arts_shared_ptr_t h =
        arts_route_table_lookup_db(arts_db_name_make(HOME, g_cls, s));
    installed += arts_shared_get(h) != NULL ? 1u : 0u;
    arts_shared_release(&h);
  }
  if (installed != want) {
    if (installed > want || now_ms() - (long)since > g_bound_ms) {
      arts_printf("FAIL: db_name_class_exhausted %s: window not reached: the "
                  "home installed %lu blocks of class %u, %lu created\n",
                  mode_name(), (unsigned long)installed, g_cls,
                  (unsigned long)want);
      fail_and_end();
      return;
    }
    uint64_t pv[2] = {want, since};
    (void)edt_on(settle, HOME, 2, pv, 0);
    return;
  }
  uint64_t pv[1] = {want};
  (void)edt_on(last_create, g_mode == MODE_HOME ? HOME : CREATOR, 1, pv, 0);
}

/* The creating rank: every name the class has for it, then the wait for the
 * home's installs.  paramv: the creates to make. */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int n = (unsigned int)paramv[0];
  unsigned int home = HOME;
  uint64_t k = arts_db_names_share(g_cls);
  for (unsigned int i = 0; i < n; i++) {
    arts_guid_t g = create_on(home);
    if (g == NULL_GUID) {
      return;
    }
    g_names[i] = (uint64_t)g;
    uint64_t slot = arts_db_name_slot(g);
    if (g_mode == MODE_HOME && slot >= CREATOR * k &&
        slot < (CREATOR + 1u) * k) {
      arts_printf("FAIL: db_name_class_exhausted home: the home's create %u "
                  "took slot %lu of rank 1's share\n",
                  i, (unsigned long)slot);
      fail_and_end();
      return;
    }
  }
  if (!distinct(n)) {
    return;
  }
  uint64_t pv[2] = {n, 0u};
  (void)edt_on(settle, HOME, 2, pv, 0);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_get_total_ranks() != 2u || arts_get_current_rank() != HOME) {
    arts_printf("FAIL: db_name_class_exhausted needs two ranks, main on rank "
                "0\n");
    fail_and_end();
    return;
  }
  uint64_t slots = arts_db_class_slots(g_cls);
  uint64_t k = arts_db_names_share(g_cls);
  uint64_t want_k = g_mode == MODE_TIB ? 0u : 7u;
  uint64_t want_slots = g_mode == MODE_TIB ? 3u : 1023u;
  if (slots != want_slots || k != want_k) {
    arts_printf("FAIL: db_name_class_exhausted %s: class %u has %lu names and "
                "a share of %lu, expected %lu and %lu\n",
                mode_name(), g_cls, (unsigned long)slots, (unsigned long)k,
                (unsigned long)want_slots, (unsigned long)want_k);
    fail_and_end();
    return;
  }
  /* Every name of the class is rank 1's to create, but for the home mode,
   * where rank 0 creates every name its allocator holds. */
  uint64_t pv[1] = {g_mode == MODE_HOME ? slots - k : slots};
  (void)edt_on(creator, g_mode == MODE_HOME ? HOME : CREATOR, 1, pv, 0);
}

int main(int argc, char **argv) {
  const char *m = argc > 1 ? argv[1] : "";
  if (strcmp(m, "tib") == 0) {
    g_mode = MODE_TIB;
    g_size = SIZE_1T;
  } else if (strcmp(m, "spec") == 0) {
    g_mode = MODE_SPEC;
    g_size = SIZE_4G;
  } else if (strcmp(m, "home") == 0) {
    g_mode = MODE_HOME;
    g_size = SIZE_4G;
  } else {
    arts_printf("FAIL: db_name_class_exhausted: mode tib, spec or home\n");
    return 1;
  }
  if (argc > 2) {
    g_bound_ms = strtol(argv[2], NULL, 10);
  }
  g_cls = (unsigned int)arts_db_szhint_encode(g_size);
  return arts_rt(argc, argv);
}
