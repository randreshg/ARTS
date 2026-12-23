/* SPDX-License-Identifier: Apache-2.0
 *
 * A word that names no data block, in a slot that takes a block's name or as
 * the argument of a destroy.  A word's home is read from its top 12 bits; one
 * that is no rank of the run (a small value, NULL_GUID's neighbours, the word
 * of a block homed past the last rank) cannot be routed, and a word whose
 * rank field is zero can equal a route-table marker, so the acquire and the
 * destroy end the run with a line naming the word before any table is
 * touched.  A word whose home is a rank of the run is sent to its home, where
 * a word that finds no block there is an early message of a block that may
 * yet be created: the acquire or the destroy parks on the route slot of the
 * word's start, the call returns, and nothing runs until a block is installed
 * under that name, which this program never creates.  NULL_GUID names nothing
 * and a destroy of it warns and returns.
 *
 * argv[1] names the shape, one per run:
 *   slot <word> <mode> <route>
 *                        an EDT's one slot, in the mode ro or rw, holds the
 *                        word, by the route `satisfied` (a satisfy after the
 *                        creation) or `given` (the creation's depv).  The word:
 *                        a number below 64, whose start is NULL_GUID;
 *                        past_run, the name of a block homed on the first
 *                        rank past the run; event or edt, a GUID of that kind
 *                        homed here, on which the acquire parks and the EDT
 *                        does not run;
 *   destroy_value        arts_db_destroy of the value 42;
 *   destroy_event_home   arts_db_destroy of an event's GUID, homed here: the
 *                        destroy parks and the call returns;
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
 * shapes that go on print their pass line.  Those that park read the
 * parked message through arts_ooo_debug_parked from an EDT that re-creates
 * itself, within a bound, in a group (what a member creates joins it), and
 * the run ends with status 0 from an EDT that waits for the group; the EDT
 * whose acquire parks is created outside it.  The parked message and, in the
 * acquire's shape, the admitted EDT are work the end leaves undone, which
 * the teardown's count line reports (one parked message, and one admitted
 * EDT in the acquire's shape), with no violation.
 */
#include "arts.h"

#include "arts/gas/guid.h"
#include "arts/ooo.h"
#include "arts/transport/protocol.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PARK_BOUND_MS 20000L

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

static void fill_one_slot(arts_guid_t word, arts_db_access_mode_t mode,
                          bool given) {
  const arts_edt_dep_t dep = {.guid = word, .mode = mode};
  arts_guid_t edt =
      arts_edt_create(never_acquired, 0, NULL, 1, given ? &dep : NULL, NULL);
  if (!given) {
    arts_edt_satisfy_slot(edt, 0, word, mode);
  }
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
  arts_guid_t edt = arts_edt_create(hold_null_body, 1, &pv, 1, NULL, NULL);
  arts_edt_satisfy_slot(edt, 0, NULL_GUID, DB_MODE_RW);
}

static void let_through(const char *shape) {
  arts_printf("FAIL: db_word_names_no_block: %s was let through\n", shape);
  arts_shutdown();
}

#ifdef ARTS_DEBUG_INJECTION
/* Set by the poll that saw the message parked, read by the EDT that ends the
 * run once the group completed. */
static _Atomic(unsigned int) g_judged;

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* paramv: the start of the word, the engine kind (OOO_DB_ACQUIRE or
 * OOO_DB_DESTROY), the clock at the first poll (0 before it), the shape's
 * name. */
static void watch_parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t word = (arts_guid_t)paramv[0];
  ooo_kind_t kind = (ooo_kind_t)paramv[1];
  uint64_t since = paramv[2] != 0u ? paramv[2] : (uint64_t)now_ms();
  const char *shape = (const char *)paramv[3];
  unsigned int parked = arts_ooo_debug_parked(word, kind, MSG_COUNT);
  if (parked > 1u) {
    arts_printf("FAIL: db_word_names_no_block %s: %u messages parked on the "
                "one word\n",
                shape, parked);
    arts_shutdown();
    return;
  }
  if (parked == 1u) {
    atomic_store_explicit(&g_judged, 1u, memory_order_relaxed);
    return;
  }
  if (now_ms() - (long)since > PARK_BOUND_MS) {
    arts_printf("FAIL: db_word_names_no_block %s: window not reached: nothing "
                "parked\n",
                shape);
    arts_shutdown();
    return;
  }
  uint64_t pv[4] = {(uint64_t)word, (uint64_t)kind, since, paramv[3]};
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  (void)arts_edt_create(watch_parked, 4, pv, 0, NULL, &h);
}

/* Once every EDT of the group completed: the verdict and the end.  paramv:
 * the shape's name. */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const char *shape = (const char *)paramv[0];
  if (atomic_load_explicit(&g_judged, memory_order_relaxed) == 0u) {
    arts_printf("FAIL: db_word_names_no_block %s: every EDT completed before "
                "the poll's verdict\n",
                shape);
  } else {
    arts_printf("PASS: db_word_names_no_block %s\n", shape);
  }
  arts_shutdown();
}
#endif

/* The message `kind` names `word`, whose start is the name at its home that
 * the message parks on and no install of this program will ever drain: the run
 * ends once it is seen parked.  main_edt belongs to no group, so the EDT
 * whose acquire parks, which main_edt creates, is outside the group opened
 * here. */
static void expect_parked(arts_guid_t word, ooo_kind_t kind,
                          const char *shape) {
#ifdef ARTS_DEBUG_INJECTION
  uint64_t pv[4] = {(uint64_t)arts_db_start(word), (uint64_t)kind, 0u,
                    (uint64_t)shape};
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_get_current_rank();
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);
  arts_edt_hint_t wh = h;
  wh.group = group;
  (void)arts_edt_create(watch_parked, 4, pv, 0, NULL, &wh);
  uint64_t fpv[1] = {(uint64_t)shape};
  arts_guid_t f = arts_edt_create(finish, 1, fpv, 1, NULL, &h);
  arts_add_dependence(group, f, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
#else
  (void)word;
  (void)kind;
  arts_printf("FAIL: db_word_names_no_block: %s needs the injection hooks\n",
              shape);
  arts_shutdown();
#endif
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *shape = argc > 1 ? argv[1] : "";

  if (strcmp(shape, "slot") == 0 && argc > 4) {
    const bool event = strcmp(argv[2], "event") == 0;
    const bool edt = strcmp(argv[2], "edt") == 0;
    const arts_guid_t word =
        event ? arts_event_create(NULL)
        : edt ? arts_guid_reserve(ARTS_GUID_EDT, arts_get_current_rank())
        : strcmp(argv[2], "past_run") == 0
            ? arts_db_name_make(arts_get_total_ranks(), 1, 1)
            : (arts_guid_t)strtoull(argv[2], NULL, 10);
    static char name[64]; /* the poll's EDTs print it */
    (void)snprintf(name, sizeof(name), "slot_%s_%s_%s", argv[2], argv[3],
                   argv[4]);
    fill_one_slot(word, strcmp(argv[3], "rw") == 0 ? DB_MODE_RW : DB_MODE_RO,
                  strcmp(argv[4], "given") == 0);
    if (event || edt) {
      expect_parked(word, OOO_DB_ACQUIRE, name);
    }
  } else if (strcmp(shape, "destroy_value") == 0) {
    arts_db_destroy((arts_guid_t)42);
    let_through(shape);
  } else if (strcmp(shape, "destroy_event_home") == 0) {
    arts_guid_t ev = arts_event_create(NULL);
    arts_db_destroy(ev);
    expect_parked(ev, OOO_DB_DESTROY, "destroy_event_home");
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
