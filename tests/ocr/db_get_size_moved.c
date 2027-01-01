/* SPDX-License-Identifier: Apache-2.0
 *
 * An EDT that was given to another rank knows there how long the blocks it
 * holds are, as on the rank it was first queued on.
 *
 * Rank 0 has one worker.  A body on it makes blocks and EDTs that hold them,
 * and works on for a while, so that the EDTs wait and a rank with an idle
 * worker is given some of them.  Each EDT has five slots: a block it reads by
 * its start, the same block by a word inside it, a block of size zero, a block
 * of its own that it writes, and that one by a word inside it.
 *
 *   sizes     each asks arts_db_get_size for all of them, by several words, in
 *             rounds until at least one EDT ran on another rank.
 * In the others the first EDT that runs on another rank makes one call that a
 * Debug build refuses there:
 *   read      arts_db_get_size, the word at the length of the block it reads;
 *   write     the same for the block it writes;
 *   zero      the word after the start of the block of size zero;
 *   release   arts_db_release, the word at the length of the block it reads.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NAME "db_get_size_moved"
#define FAIL(...)                                                              \
  do {                                                                         \
    printf("FAIL: " NAME " " __VA_ARGS__);                                     \
    printf("\n");                                                              \
    arts_test_fail();                                                          \
  } while (0)

#define EDTS 32u
#define ROUNDS 200u
#define WORK_NS 20000000u
#define READ_LEN 1000u
#define WRITE_LEN 3001u
#define INSIDE 65u

static const char *g_call = "sizes";

static void wants(const char *what, arts_guid_t word, uint64_t len) {
  const uint64_t got = arts_db_get_size(word);
  if (got != len) {
    FAIL("rank %u: %s: %llu, want %llu", arts_get_current_rank(), what,
         (unsigned long long)got, (unsigned long long)len);
  }
}

static void past(arts_guid_t read, arts_guid_t zero, arts_guid_t written) {
  if (strcmp(g_call, "release") == 0) {
    arts_db_release(read + READ_LEN);
  } else {
    (void)arts_db_get_size(strcmp(g_call, "read") == 0    ? read + READ_LEN
                           : strcmp(g_call, "write") == 0 ? written + WRITE_LEN
                                                          : zero + 1);
  }
  FAIL("a word past a block's length was taken");
  arts_shutdown();
}

/* paramv: the three blocks' starts.  Its result: the rank it ran on. */
static void holder(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const arts_guid_t read = (arts_guid_t)paramv[0];
  const arts_guid_t zero = (arts_guid_t)paramv[1];
  const arts_guid_t written = (arts_guid_t)paramv[2];
  const unsigned int rank = arts_get_current_rank();
  if (rank != 0u && strcmp(g_call, "sizes") != 0) {
    past(read, zero, written);
    return;
  }
  wants("a block it reads, by its start", read, READ_LEN);
  wants("by a word inside it", read + INSIDE, READ_LEN);
  wants("by its last word", read + READ_LEN - 1u, READ_LEN);
  wants("a block of size zero", zero, 0u);
  wants("a block it writes, by its start", written, WRITE_LEN);
  wants("by its last word", written + WRITE_LEN - 1u, WRITE_LEN);
  if ((char *)depv[1].ptr != (char *)depv[0].ptr + INSIDE ||
      (char *)depv[4].ptr != (char *)depv[3].ptr + INSIDE ||
      depv[2].ptr != NULL) {
    FAIL("rank %u: two slots of one block, or the one without bytes", rank);
  }
  memset(depv[3].ptr, 1, WRITE_LEN);
  arts_db_downgrade_release(written);
  wants("a block it wrote and reads on", written, WRITE_LEN);
  arts_edt_set_result((arts_guid_t)rank);
}

static void round_begins(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]);

/* On rank 0: one slot an EDT, the rank it ran on.  paramv: the round. */
static void round_ends(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  unsigned int away = 0;
  for (uint32_t i = 0; i < depc; i++) {
    away += depv[i].guid != NULL_GUID ? 1u : 0u;
  }
  if (arts_test_status() != 0) {
    arts_shutdown();
  } else if (away != 0u) {
    printf("PASS: " NAME ", %u of %u EDTs of round %llu ran on another rank\n",
           away, depc, (unsigned long long)paramv[0]);
    arts_shutdown();
  } else if (paramv[0] + 1u == ROUNDS) {
    FAIL("no EDT ran on another rank");
    arts_shutdown();
  } else {
    const uint64_t next = paramv[0] + 1u;
    (void)arts_edt_create(round_begins, 1, &next, 0, NULL,
                          &(arts_edt_hint_t){.rank = 0u, .worker = 0u});
  }
}

static arts_guid_t block(uint64_t len) {
  void *bytes = NULL;
  const arts_guid_t g =
      arts_db_create(&bytes, len, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  if (len != 0u) {
    memset(bytes, 0, len);
  }
  arts_db_release(g);
  return g;
}

static void round_begins(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const uint64_t begin = arts_get_time_stamp();
  const arts_guid_t judge =
      arts_edt_create(round_ends, 1, paramv, EDTS, NULL,
                      &(arts_edt_hint_t){.rank = 0u, .worker = 0u});
  const arts_guid_t read = block(READ_LEN);
  const arts_guid_t zero = block(0u);
  for (uint32_t i = 0; i < EDTS; i++) {
    const arts_guid_t written = block(WRITE_LEN);
    const arts_guid_t ran = arts_event_create(NULL);
    arts_add_dependence(ran, judge, i, DB_MODE_SCALAR);
    const uint64_t p[3] = {(uint64_t)read, (uint64_t)zero, (uint64_t)written};
    const arts_edt_dep_t d[5] = {
        {.guid = read, .mode = DB_MODE_RO},
        {.guid = read + INSIDE, .mode = DB_MODE_RO},
        {.guid = zero, .mode = DB_MODE_RO},
        {.guid = written, .mode = DB_MODE_RW},
        {.guid = written + INSIDE, .mode = DB_MODE_RW}};
    (void)arts_edt_create(holder, 3, p, 5, d,
                          &(arts_edt_hint_t){.rank = 0u,
                                             .worker = ARTS_HINT_ANY_WORKER,
                                             .completion_event = ran});
  }
  while (arts_get_time_stamp() - begin < WORK_NS) {
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t round = 0u;
  (void)arts_edt_create(round_begins, 1, &round, 0, NULL,
                        &(arts_edt_hint_t){.rank = 0u, .worker = 0u});
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_call = argv[1];
  }
  return arts_rt(argc, argv);
}
