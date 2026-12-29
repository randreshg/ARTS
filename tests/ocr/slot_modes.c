/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* slot_modes — the mode a body reads in each of its slots.
 *
 * With no argument, one EDT on every rank, whose slots are given each way a
 * slot can be satisfied, checks them at its start:
 *   a value and a notification (NULL_GUID), in DB_MODE_SCALAR;
 *   NULL_GUID in DB_MODE_RO and in DB_MODE_RW, which keep their mode;
 *   blocks in DB_MODE_RO and DB_MODE_RW, one of them in two slots;
 *   an event's value and an event's block, each in the mode of the
 *   registration, not of anything the satisfy said.
 * It then releases one block, downgrades one and publishes one, and checks
 * every slot again: the released block's slots, the alias included, hold
 * nothing (NULL_GUID, no pointer, DB_MODE_NULL); the downgraded one is
 * DB_MODE_RO, the published one as it was, and no other slot changed.
 *
 * With an entry and a mode's number as arguments, main_edt on rank 0 calls the
 * entry for a slot of an EDT homed on the last rank in a mode no satisfaction
 * carries: DB_MODE_NULL, a number past the modes, or one of the range the
 * runtime keeps for itself.  The calling rank ends the run.  A call let through
 * leaves the EDT's other slot open and ends the run with status 0. */

#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
  S_VALUE,
  S_NOTE,
  S_NULL_RO,
  S_NULL_RW,
  S_READ,
  S_WRITE,       /* released by the body */
  S_WRITE_ALIAS, /* the same block, read */
  S_DOWN,        /* downgraded by the body */
  S_PUB,         /* published by the body */
  S_EVENT_VALUE,
  S_EVENT_BLOCK,
  SLOTS
};
#define VALUE ((arts_guid_t)0x7d3)
#define EVENT_VALUE ((arts_guid_t)0x7d5)

static const arts_db_access_mode_t k_mode[SLOTS] = {
    [S_VALUE] = DB_MODE_SCALAR,   [S_NOTE] = DB_MODE_SCALAR,
    [S_NULL_RO] = DB_MODE_RO,     [S_NULL_RW] = DB_MODE_RW,
    [S_READ] = DB_MODE_RO,        [S_WRITE] = DB_MODE_RW,
    [S_WRITE_ALIAS] = DB_MODE_RO, [S_DOWN] = DB_MODE_RW,
    [S_PUB] = DB_MODE_RW,         [S_EVENT_VALUE] = DB_MODE_SCALAR,
    [S_EVENT_BLOCK] = DB_MODE_RO};

static void expect(const char *when, uint32_t slot, const arts_edt_dep_t *have,
                   arts_guid_t guid, const void *ptr,
                   arts_db_access_mode_t mode) {
  if (have->guid != guid || have->ptr != ptr || have->mode != mode) {
    arts_printf("FAIL: slot_modes: %s, slot %u holds %lx ptr %p mode %u, want "
                "%lx ptr %p mode %u\n",
                when, slot, (unsigned long)have->guid, have->ptr,
                (unsigned int)have->mode, (unsigned long)guid, ptr,
                (unsigned int)mode);
    arts_test_fail();
  }
}

/* paramv: the word of each slot */
static void body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  arts_edt_dep_t first[SLOTS];
  memcpy(first, depv, sizeof(first));
  for (uint32_t s = 0; s < depc; s++) {
    const bool block = k_mode[s] != DB_MODE_SCALAR && paramv[s] != 0u;
    if ((depv[s].ptr != NULL) != block) {
      arts_printf("FAIL: slot_modes: slot %u has %s pointer\n", s,
                  block ? "no" : "a");
      arts_test_fail();
    }
    expect("at the start", s, &depv[s], (arts_guid_t)paramv[s], depv[s].ptr,
           k_mode[s]);
  }
  arts_db_release(depv[S_WRITE].guid);
  arts_db_downgrade_release(depv[S_DOWN].guid);
  arts_db_publish(depv[S_PUB].guid);
  for (uint32_t s = 0; s < depc; s++) {
    if (s == S_WRITE || s == S_WRITE_ALIAS) {
      expect("after the release", s, &depv[s], NULL_GUID, NULL, DB_MODE_NULL);
    } else {
      expect("after the body's calls", s, &depv[s], first[s].guid, first[s].ptr,
             s == S_DOWN ? DB_MODE_RO : first[s].mode);
    }
  }
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: slot_modes\n");
  }
  arts_shutdown();
}

static arts_guid_t block(void) {
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, 64u, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  memset(p, 1, 64u);
  arts_db_release(b);
  return b;
}

static void view(void) {
  const unsigned int ranks = arts_get_total_ranks();
  arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH((int32_t)ranks);
  arts_guid_t done = arts_event_create(&lh);
  arts_guid_t f = arts_edt_create(
      finale, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(done, f, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < ranks; r++) {
    uint64_t word[SLOTS] = {
        [S_VALUE] = (uint64_t)VALUE, [S_EVENT_VALUE] = (uint64_t)EVENT_VALUE};
    word[S_READ] = (uint64_t)block();
    word[S_WRITE] = word[S_WRITE_ALIAS] = (uint64_t)block();
    word[S_DOWN] = (uint64_t)block();
    word[S_PUB] = (uint64_t)block();
    word[S_EVENT_BLOCK] = (uint64_t)block();
    arts_guid_t e =
        arts_edt_create(body, SLOTS, word, SLOTS, NULL,
                        &(arts_edt_hint_t){.rank = r,
                                           .completion_event = done,
                                           .worker = ARTS_HINT_ANY_WORKER});
    for (uint32_t s = 0; s < SLOTS; s++) {
      if (s == S_EVENT_VALUE || s == S_EVENT_BLOCK) {
        arts_guid_t ev = arts_event_create(NULL);
        arts_event_add_dependence_to_edt(ev, e, s, k_mode[s]);
        arts_event_satisfy(ev, (arts_guid_t)word[s]);
      } else {
        arts_edt_satisfy_slot(e, s, (arts_guid_t)word[s], k_mode[s]);
      }
    }
  }
}

static void never(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

static void refused(const char *entry, arts_db_access_mode_t mode) {
  const arts_edt_hint_t last = {.rank = arts_get_total_ranks() - 1u,
                                .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t e = arts_edt_create(never, 0, NULL, 2, NULL, &last);
  if (strcmp(entry, "satisfy") == 0) {
    arts_edt_satisfy_slot(e, 1, (arts_guid_t)42, mode);
  } else if (strcmp(entry, "add_value") == 0) {
    arts_add_dependence((arts_guid_t)42, e, 1, mode);
  } else if (strcmp(entry, "add_event") == 0) {
    arts_add_dependence(arts_event_create(NULL), e, 1, mode);
  } else if (strcmp(entry, "register") == 0) {
    arts_event_add_dependence_to_edt(arts_event_create(NULL), e, 1, mode);
  } else {
    arts_guid_t ch = arts_event_create(&ARTS_EVENT_HINT_CHANNEL);
    arts_event_try_dependence_to_edt(ch, e, 1, mode);
  }
  arts_printf("FAIL: slot_modes: %s took mode %u\n", entry, (unsigned int)mode);
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const int argc = (int)paramv[0];
  char **argv = (char **)(uintptr_t)paramv[1];
  if (argc > 2) {
    refused(argv[1], (arts_db_access_mode_t)strtoul(argv[2], NULL, 10));
  } else {
    view();
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
