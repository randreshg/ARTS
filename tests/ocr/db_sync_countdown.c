/* SPDX-License-Identifier: Apache-2.0
 *
 * A countdown whose last member destroys what all of them used.
 *
 * In each round every rank runs a group of workers that hold the rank's
 * counter block for writing.  Each writes a data block of its own that a
 * reader on the next rank has read, releases it, and counts the group's word
 * down between arts_db_sync_before_store() and arts_db_sync_after_load().  The
 * one that brings it to zero destroys the data blocks of all: their releases
 * come before its destroys by the count alone.  A destroy that overtook a
 * release still in progress would leave that release's EDT, and so the round,
 * unfinished.  The next round begins at the round's end.
 *
 * Arguments: rounds.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define HNAME "db_sync_countdown"
#define MEMBERS 4u
#define WORDS 32u

static uint64_t g_rounds = 40u;

#define EDT(name)                                                              \
  static void name(uint32_t paramc, const uint64_t *paramv, uint32_t depc,     \
                   arts_edt_dep_t depv[])
#define UNUSED()                                                               \
  do {                                                                         \
    (void)paramc;                                                              \
    (void)paramv;                                                              \
    (void)depc;                                                                \
    (void)depv;                                                                \
  } while (0)

static arts_edt_hint_t on(unsigned int rank, arts_guid_t group,
                          arts_guid_t completion) {
  return (arts_edt_hint_t){.rank = rank,
                           .worker = ARTS_HINT_ANY_WORKER,
                           .group = group,
                           .completion_event = completion};
}

/* depv[0]: a data block, read: its rank holds a copy from here on. */
EDT(reader) {
  UNUSED();
  const uint64_t *d = (const uint64_t *)depv[0].ptr;
  if (d == NULL || d[0] != 1u) {
    printf("FAIL: " HNAME ": a reader found other words\n");
    arts_test_fail();
  }
}

/* paramv: the group's data blocks.  depv[0]: this member's, written; depv[1]:
 * the counter, written; depv[2]: the reader's completion. */
EDT(member) {
  UNUSED();
  uint64_t *d = (uint64_t *)depv[0].ptr;
  _Atomic(uint64_t) *count = (_Atomic(uint64_t) *)depv[1].ptr;
  arts_guid_t mine = depv[0].guid;
  for (unsigned int j = 0; j < WORDS; j++) {
    d[j] = 2u;
  }
  arts_db_release(mine);
  arts_db_sync_before_store(depv[1].guid);
  uint64_t was = atomic_fetch_sub_explicit(count, 1u, memory_order_acq_rel);
  arts_db_sync_after_load();
  if (was == 1u) {
    for (unsigned int i = 0; i < MEMBERS; i++) {
      arts_db_destroy((arts_guid_t)paramv[i]);
    }
  }
}

/* On the group's rank. */
EDT(open_group) {
  UNUSED();
  unsigned int me = arts_get_current_rank();
  unsigned int next = (me + 1u) % arts_get_total_ranks();
  arts_guid_t group = arts_current_group();
  void *p = NULL;
  arts_guid_t count =
      arts_db_create(&p, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  atomic_init((_Atomic(uint64_t) *)p, MEMBERS);
  arts_db_release(count);
  uint64_t d[MEMBERS];
  for (unsigned int i = 0; i < MEMBERS; i++) {
    /* Homes on both sides: this rank's and the reader's. */
    arts_db_hint_t home = {.rank = (i & 1u) != 0u ? next : me};
    d[i] = (uint64_t)arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                    ARTS_DB_PROP_NONE, &home);
    for (unsigned int j = 0; j < WORDS; j++) {
      ((uint64_t *)p)[j] = 1u;
    }
    arts_db_release((arts_guid_t)d[i]);
  }
  for (unsigned int i = 0; i < MEMBERS; i++) {
    arts_guid_t read = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
    arts_edt_hint_t h = on(me, group, NULL_GUID);
    arts_guid_t m = arts_edt_create(member, MEMBERS, d, 3u, NULL, &h);
    arts_add_dependence(read, m, 2, DB_MODE_SCALAR);
    arts_add_dependence((arts_guid_t)d[i], m, 0, DB_MODE_RW);
    arts_add_dependence(count, m, 1, DB_MODE_RW);
    h = on(next, group, read);
    arts_guid_t r = arts_edt_create(reader, 0, NULL, 1u, NULL, &h);
    arts_add_dependence((arts_guid_t)d[i], r, 0, DB_MODE_RO);
  }
}

/* paramv: the round. */
EDT(round_edt) {
  UNUSED();
  if (paramv[0] == g_rounds) {
    if (arts_test_status() == 0) {
      printf("PASS: " HNAME ": %llu rounds\n", (unsigned long long)g_rounds);
    }
    arts_shutdown();
    return;
  }
  arts_guid_t group = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
  uint64_t r = paramv[0] + 1u;
  arts_edt_hint_t h = on(0u, NULL_GUID, NULL_GUID);
  arts_guid_t next = arts_edt_create(round_edt, 1, &r, 1u, NULL, &h);
  arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  for (unsigned int i = 0; i < arts_get_total_ranks(); i++) {
    h = on(i, group, NULL_GUID);
    arts_edt_create(open_group, 0, NULL, 0u, NULL, &h);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  UNUSED();
  uint64_t zero = 0u;
  arts_edt_hint_t h = on(0u, NULL_GUID, NULL_GUID);
  arts_edt_create(round_edt, 1, &zero, 0u, NULL, &h);
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_rounds = strtoull(argv[1], NULL, 10);
  }
  return arts_rt(argc, argv);
}
