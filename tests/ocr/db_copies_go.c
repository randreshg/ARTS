/* SPDX-License-Identifier: Apache-2.0
 *
 * db_copies_go — a rank gives a copy's bytes back once another rank wrote the
 * block: BLOCKS blocks homed on rank 0 are written in turns, the writer a rank
 * further each turn, and every rank reads all of them, twice at once, behind
 * each turn's writers.  Every reader finds its turn's words.  The last turn is
 * rank 0's and nobody reads behind it, so the run ends with every other rank's
 * copy dead: the registration's record check asks that no rank holds a byte of
 * another rank's block.
 */
#include "arts.h"

#include <stdint.h>

#include "../test_failure_status.h"

#define BLOCKS 6u
#define TURNS 4u /* a rank's */
#define WORDS 32768u
#define READERS 2u

static uint64_t word_of(uint64_t turn, uint64_t block, uint64_t i) {
  return (turn << 40) ^ (block << 32) ^ (i * 2654435761u);
}

static void check(const uint64_t *p, uint64_t turn, uint64_t block,
                  const char *who) {
  for (uint64_t i = 0; i < WORDS; i++) {
    if (p == NULL || p[i] != word_of(turn, block, i)) {
      arts_printf("FAIL: db_copies_go: rank %u, turn %lu, block %lu: a %s "
                  "found other words\n",
                  arts_get_current_rank(), (unsigned long)turn,
                  (unsigned long)block, who);
      arts_test_fail();
      return;
    }
  }
}

/* paramv: turn, block. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  check((const uint64_t *)depv[0].ptr, paramv[0], paramv[1], "reader");
}

static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t *p = (uint64_t *)depv[0].ptr;
  if (paramv[0] > 1u) {
    check(p, paramv[0] - 1u, paramv[1], "writer");
  }
  for (uint64_t i = 0; p != NULL && i < WORDS; i++) {
    p[i] = word_of(paramv[0], paramv[1], i);
  }
}

static void last(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("PASS: db_copies_go\n");
  arts_shutdown();
}

static arts_guid_t latch(unsigned int n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  return arts_event_create(&h);
}

/* paramv: turn, the blocks. */
static void turn_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  const unsigned int ranks = arts_get_total_ranks();
  const uint64_t turn = paramv[0];
  const bool final = turn == (uint64_t)TURNS * ranks;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.worker = ARTS_HINT_ANY_WORKER;
  uint64_t next[1u + BLOCKS];
  next[0] = turn + 1u;
  for (uint32_t b = 0; b < BLOCKS; b++) {
    next[1u + b] = paramv[1u + b];
  }
  h.rank = 0;
  const arts_guid_t over = latch(final ? BLOCKS : BLOCKS * ranks * READERS);
  const arts_guid_t then =
      arts_edt_create(final ? last : turn_edt, paramc, next, 1, NULL, &h);
  arts_add_dependence(over, then, 0, DB_MODE_SCALAR);
  for (uint32_t b = 0; b < BLOCKS; b++) {
    const uint64_t params[2] = {turn, b};
    const arts_guid_t written = final ? over : latch(1);
    arts_edt_dep_t d[2] = {
        {.guid = (arts_guid_t)paramv[1u + b], .ptr = NULL, .mode = DB_MODE_RW},
        {.guid = NULL_GUID, .ptr = NULL, .mode = DB_MODE_NULL}};
    if (!final) {
      d[0].mode = DB_MODE_RO;
      h.completion_event = over;
      for (unsigned int k = 0; k < ranks * READERS; k++) {
        h.rank = k % ranks;
        const arts_guid_t r = arts_edt_create(reader, 2, params, 2, d, &h);
        arts_add_dependence(written, r, 1, DB_MODE_SCALAR);
      }
      d[0].mode = DB_MODE_RW;
    }
    h.completion_event = written;
    h.rank = (unsigned int)(turn % ranks);
    (void)arts_edt_create(writer, 2, params, 1, d, &h);
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t home = ARTS_DB_HINT_DEFAULTS;
  home.rank = 0;
  uint64_t params[1u + BLOCKS];
  params[0] = 1u;
  for (uint32_t b = 0; b < BLOCKS; b++) {
    void *none = NULL;
    params[1u + b] =
        (uint64_t)arts_db_create(&none, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NO_ACQUIRE, &home);
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0;
  h.worker = ARTS_HINT_ANY_WORKER;
  (void)arts_edt_create(turn_edt, 1u + BLOCKS, params, 0, NULL, &h);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
