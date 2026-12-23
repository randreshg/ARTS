/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_held_bytes — fixed sequences of creations and acquisitions of 1 MiB
 * blocks, for the registration's record check of the held-bytes counters
 * (BYTES_DB_HELD_HOME and BYTES_DB_HELD_COPY).
 *
 * Usage: db_held_bytes <keep|destroy|wide|cross|mixed|linger>
 *
 * keep, destroy: eight blocks homed on rank 0 and created there with the
 * hold, which main_edt releases.  Then, each step ordered after the one
 * before by its completion event:
 *   read    on the last rank: reads the eight blocks
 *   write   on rank 0: writes them
 *   read    on the last rank: reads them again
 *   end     on rank 0: with `destroy`, destroys the eight blocks and passes
 *           the run's end twice round the ranks; ends the run
 * A rank with one progress thread dispatches one sender's messages in the
 * order they were sent (the transport stamps no per-sender sequence, so with
 * several progress threads it does not): each rank has then handled the
 * destroys, and rank 0 their answers, before the end reaches it.
 *
 * linger: the eight blocks, held while one EDT spins for 300 ms and ends the
 * run: a periodic capture of the bytes held falls inside the spin.
 *
 * wide: sixteen EDTs on rank 0, runnable at once, each of which creates one
 * block homed there; the run ends once all have.  The rank then holds the
 * sixteen, drawn by whichever workers ran the EDTs.
 *
 * cross: two EDTs on rank 0, runnable at once, each spinning until the other
 * has done its part, so that two workers run them.  One creates eight blocks
 * and releases them; the other then destroys them.  The thread that drew the
 * buffers is not the one that returns them, and the rank ends holding none.
 *
 * mixed (two ranks or more): a rank holds blocks homed on it and copies of
 * another rank's at once, after having returned some of its own.  Each step
 * creates the next:
 *   main    on rank 0: creates eight blocks homed there
 *   far     on the last rank: creates six blocks homed there
 *   drop    on rank 0: destroys four of its eight
 *   hop     on the last rank
 *   reader  on rank 0: reads the six far blocks and, holding them, ends the
 *           run
 * Rank 0 ends holding four blocks of its own and six copies, the four
 * destroys handled, which holds where each rank has one progress thread and so
 * dispatches one sender's messages in the order they were sent.
 *
 * The program checks the bytes each step reads; what the ranks held is the
 * record check's to judge.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"

#define BLOCKS 8u
#define WIDE 16u
#define FAR_BLOCKS 6u
#define DROPPED 4u
#define BLOCK_BYTES (1u << 20)

/* paramv: the byte every block must hold; with a second parameter, the byte
 * to write.  Slots 0..7 the blocks, a last slot the step before. */
static void step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)depc;
  const unsigned char want = (unsigned char)paramv[0];
  for (uint32_t b = 0; b < BLOCKS; b++) {
    const unsigned char *p = (const unsigned char *)depv[b].ptr;
    if (p == NULL || p[0] != want || p[BLOCK_BYTES - 1u] != want) {
      arts_printf("FAIL: db_held_bytes: block %u does not hold %u\n", b,
                  (unsigned)want);
      arts_test_fail();
    } else if (paramc > 1u) {
      memset(depv[b].ptr, (int)paramv[1], BLOCK_BYTES);
    }
  }
}

/* paramv: the hops left */
static void end_hop(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (paramv[0] == 0u) {
    if (arts_test_status() == 0) {
      arts_printf("PASS: db_held_bytes\n");
    }
    arts_shutdown();
    return;
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = (unsigned int)(paramv[0] % arts_get_total_ranks());
  uint64_t left = paramv[0] - 1u;
  (void)arts_edt_create(end_hop, 1, &left, 0, NULL, &h);
}

/* paramv: whether to destroy, then the blocks */
static void end_step(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t hops = 0u;
  if (paramv[0] != 0u) {
    for (uint32_t b = 0; b < BLOCKS; b++) {
      arts_db_destroy((arts_guid_t)paramv[1u + b]);
    }
    hops = 2u * arts_get_total_ranks();
  }
  end_hop(1, &hops, 0, NULL);
}

static arts_guid_t latch(void) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  return arts_event_create(&h);
}

static arts_guid_t step_on(unsigned int rank, const arts_guid_t *blocks,
                           arts_db_access_mode_t mode, uint32_t paramc,
                           uint64_t want, uint64_t write, arts_guid_t after) {
  arts_guid_t done = latch();
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = done;
  uint64_t pv[2] = {want, write};
  arts_guid_t e = arts_edt_create(step, paramc, pv, BLOCKS + 1u, NULL, &h);
  for (uint32_t b = 0; b < BLOCKS; b++) {
    arts_add_dependence(blocks[b], e, b, mode);
  }
  arts_add_dependence(after, e, BLOCKS, DB_MODE_SCALAR);
  return done;
}

/* linger: spins, then ends the run */
static void linger_end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const uint64_t until = arts_get_time_stamp() + 300000000ull;
  while (arts_get_time_stamp() < until) {
  }
  arts_printf("PASS: db_held_bytes\n");
  arts_shutdown();
}

/* wide: one block created and kept */
static void wide_create(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t home0 = {.rank = 0u};
  void *p = NULL;
  arts_guid_t b =
      arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
  memset(p, 1, BLOCK_BYTES);
  arts_db_release(b);
}

static void wide_end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("PASS: db_held_bytes\n");
  arts_shutdown();
}

/* cross: the blocks, and which of the two EDTs has done its part */
static arts_guid_t g_cross[BLOCKS];
static _Atomic(unsigned int) g_created;
static _Atomic(unsigned int) g_destroyed;

static void cross_create(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t home0 = {.rank = 0u};
  for (uint32_t b = 0; b < BLOCKS; b++) {
    void *p = NULL;
    g_cross[b] =
        arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
    memset(p, 1, BLOCK_BYTES);
    arts_db_release(g_cross[b]);
  }
  atomic_store_explicit(&g_created, 1u, memory_order_release);
  while (atomic_load_explicit(&g_destroyed, memory_order_acquire) == 0u) {
  }
  arts_printf("PASS: db_held_bytes\n");
  arts_shutdown();
}

static void cross_destroy(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  while (atomic_load_explicit(&g_created, memory_order_acquire) == 0u) {
  }
  for (uint32_t b = 0; b < BLOCKS; b++) {
    arts_db_destroy(g_cross[b]);
  }
  atomic_store_explicit(&g_destroyed, 1u, memory_order_release);
}

/* mixed: slots the six far blocks */
static void mixed_reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  for (uint32_t b = 0; b < depc; b++) {
    const unsigned char *p = (const unsigned char *)depv[b].ptr;
    if (p == NULL || p[0] != 3u || p[BLOCK_BYTES - 1u] != 3u) {
      arts_printf("FAIL: db_held_bytes: far block %u does not hold 3\n", b);
      arts_test_fail();
    }
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_held_bytes\n");
  }
  arts_shutdown();
}

/* mixed, paramv: the six far blocks */
static void mixed_hop(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  arts_guid_t e = arts_edt_create(mixed_reader, 0, NULL, FAR_BLOCKS, NULL, &h);
  for (uint32_t b = 0; b < FAR_BLOCKS; b++) {
    arts_add_dependence((arts_guid_t)paramv[b], e, b, DB_MODE_RO);
  }
}

/* mixed, paramv: rank 0's eight blocks, then the six far blocks */
static void mixed_drop(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  for (uint32_t b = 0; b < DROPPED; b++) {
    arts_db_destroy((arts_guid_t)paramv[b]);
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_get_total_ranks() - 1u;
  (void)arts_edt_create(mixed_hop, FAR_BLOCKS, paramv + BLOCKS, 0, NULL, &h);
}

/* mixed, paramv: rank 0's eight blocks */
static void mixed_far(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t pv[BLOCKS + FAR_BLOCKS];
  memcpy(pv, paramv, BLOCKS * sizeof(uint64_t));
  arts_db_hint_t here = {.rank = arts_get_total_ranks() - 1u};
  for (uint32_t b = 0; b < FAR_BLOCKS; b++) {
    void *p = NULL;
    arts_guid_t g =
        arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &here);
    memset(p, 3, BLOCK_BYTES);
    arts_db_release(g);
    pv[BLOCKS + b] = (uint64_t)g;
  }
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  (void)arts_edt_create(mixed_drop, BLOCKS + FAR_BLOCKS, pv, 0, NULL, &h);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  const char *const *argv = (const char *const *)paramv[1];
  const char *mode = argc == 2 ? argv[1] : "";
  bool destroy = strcmp(mode, "destroy") == 0;
  bool wide = strcmp(mode, "wide") == 0;
  bool mixed = strcmp(mode, "mixed") == 0;
  bool cross = strcmp(mode, "cross") == 0;
  bool linger = strcmp(mode, "linger") == 0;
  if (!destroy && !wide && !cross && !mixed && !linger &&
      strcmp(mode, "keep") != 0) {
    arts_printf("FAIL: db_held_bytes: usage: "
                "<keep|destroy|wide|cross|mixed|linger>\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (wide) {
    arts_event_hint_t lh = ARTS_EVENT_HINT_LATCH(WIDE);
    arts_guid_t all = arts_event_create(&lh);
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 0u;
    arts_guid_t end = arts_edt_create(wide_end, 0, NULL, 1, NULL, &h);
    arts_add_dependence(all, end, 0, DB_MODE_SCALAR);
    h.completion_event = all;
    for (uint32_t i = 0; i < WIDE; i++) {
      (void)arts_edt_create(wide_create, 0, NULL, 0, NULL, &h);
    }
    return;
  }
  if (cross) {
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = 0u;
    (void)arts_edt_create(cross_create, 0, NULL, 0, NULL, &h);
    (void)arts_edt_create(cross_destroy, 0, NULL, 0, NULL, &h);
    return;
  }
  const unsigned int far = arts_get_total_ranks() - 1u;
  arts_db_hint_t home0 = {.rank = 0u};
  uint64_t pv[1u + BLOCKS];
  arts_guid_t blocks[BLOCKS];
  pv[0] = destroy;
  for (uint32_t b = 0; b < BLOCKS; b++) {
    void *p = NULL;
    blocks[b] =
        arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, &home0);
    memset(p, 1, BLOCK_BYTES);
    arts_db_release(blocks[b]);
    pv[1u + b] = (uint64_t)blocks[b];
  }
  if (linger) {
    arts_edt_hint_t lh = ARTS_EDT_HINT_DEFAULTS;
    lh.rank = 0u;
    (void)arts_edt_create(linger_end, 0, NULL, 0, NULL, &lh);
    return;
  }
  if (mixed) {
    arts_edt_hint_t fh = ARTS_EDT_HINT_DEFAULTS;
    fh.rank = far;
    (void)arts_edt_create(mixed_far, BLOCKS, pv + 1, 0, NULL, &fh);
    return;
  }
  arts_guid_t done = step_on(far, blocks, DB_MODE_RO, 1, 1u, 0u, NULL_GUID);
  done = step_on(0u, blocks, DB_MODE_RW, 2, 1u, 2u, done);
  done = step_on(far, blocks, DB_MODE_RO, 1, 2u, 0u, done);

  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = 0u;
  arts_guid_t e = arts_edt_create(end_step, 1u + BLOCKS, pv, 1, NULL, &h);
  arts_add_dependence(done, e, 0, DB_MODE_SCALAR);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
