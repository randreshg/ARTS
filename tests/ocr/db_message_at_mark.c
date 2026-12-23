/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/// @file db_message_at_mark.c
/// @brief A second destroy, or a write request, that reaches a destroyed
///        block's home while the home is still installed ends the run with
///        an error naming the block.
///
/// A destroy can leave its block's home installed while something the home
/// counted is still owed to it (the exclusion protocol under RETAIN marks the
/// home's word and retires the home only once its last count is answered).
/// Only a program outside the destroy contract sends the home anything else
/// for the block meanwhile: a second destroy, or a write acquire issued after
/// the destroy.  Each must end the run on the home's rank, rank 0, with status
/// 1 and its line: `data block <guid>: a second destroy of the block, on rank
/// 0`, or `lock: data block <guid>: a write request from rank 0 reached its
/// home after the block's destroy`.  A use that is served fails the program; a
/// second destroy that ends nothing fails it once a watcher on its rank has
/// waited 20 s after it; a write request that ends nothing is the test's
/// time-out.
///
/// The main task on rank 0, the home, creates B, fills it and releases it.  A
/// reader {B: RO} on rank 1 reads it, so rank 1 holds a read grant B's home
/// counts, and returns.  Its completion readies the destroyer, which
/// destroys B; the run holds every answer to a destroy notice
/// (ARTS_CACHE_DESTROY_ACK_HOLD=1), so rank 1's answer, which reports the
/// read grant its notice cancelled, never reaches the home and the home keeps
/// that count, and the home, until the end.  Then:
///   destroy_twice  the destroyer, on rank 1, destroys B again, and starts the
///                  watcher;
///   write_at_mark  the destroyer, on rank 0, readies a writer {B: RW} on
///                  rank 0, which acquires B after its destroy.
///
/// Arguments: the shape.  Needs two ranks.

#include "arts.h"

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"

enum shape { SHAPE_DESTROY_TWICE, SHAPE_WRITE_AT_MARK, SHAPE_COUNT };

static const char *const k_shape_name[SHAPE_COUNT] = {"destroy_twice",
                                                      "write_at_mark"};

#define HOME_RANK 0u
#define PEER_RANK 1u
#define WORDS 8u
#define WATCH_MS 20000L

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion_event;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static void fail_and_end(const char *what) {
  arts_printf("FAIL: db_message_at_mark %s\n", what);
  arts_test_fail();
  arts_shutdown();
}

/* rank 1. depv: B (RO) */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const uint64_t *p = (const uint64_t *)depv[0].ptr;
  if (p == NULL || p[0] != 0x51u) {
    fail_and_end("the reader did not read the creator's bytes");
  }
}

/* rank 0. depv: B (RW) */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  fail_and_end("a write acquire of the destroyed block was served");
}

/* rank 1, after the second destroy: the run ends at the home before the
 * bound.  paramv: the clock when it started */
static void watcher(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (now_ms() - (long)paramv[0] < WATCH_MS) {
    (void)edt_on(watcher, PEER_RANK, 1, paramv, 0, NULL_GUID);
    return;
  }
  fail_and_end("the second destroy did not end the run");
}

/* After the reader's completion.  paramv: B, the shape */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t b = (arts_guid_t)paramv[0];
  arts_db_destroy(b);
  if (paramv[1] == SHAPE_DESTROY_TWICE) {
    arts_db_destroy(b);
    uint64_t start = (uint64_t)now_ms();
    (void)edt_on(watcher, PEER_RANK, 1, &start, 0, NULL_GUID);
    return;
  }
  /* The writer's acquire runs inside this call: its write request reaches
   * the home, on this rank, after the destroy. */
  arts_guid_t w = edt_on(writer, HOME_RANK, 0, NULL, 1, NULL_GUID);
  arts_add_dependence(b, w, 0, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *name = argc > 1 ? argv[1] : "";
  int shape = -1;
  for (int s = 0; s < SHAPE_COUNT; s++) {
    if (strcmp(name, k_shape_name[s]) == 0) {
      shape = s;
    }
  }
  if (shape < 0 || arts_get_total_ranks() < 2u ||
      arts_get_current_rank() != HOME_RANK) {
    fail_and_end("needs two ranks, main on rank 0 and a shape: destroy_twice "
                 "or write_at_mark");
    return;
  }
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = HOME_RANK;
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB,
                                 ARTS_DB_PROP_NONE, &h);
  if (b == NULL_GUID || p == NULL || arts_guid_get_rank(b) != HOME_RANK) {
    fail_and_end("no block homed on rank 0");
    return;
  }
  memset(p, 0, WORDS * sizeof(uint64_t));
  ((uint64_t *)p)[0] = 0x51u;
  arts_db_release(b);
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  unsigned int destroyer_rank =
      shape == SHAPE_DESTROY_TWICE ? PEER_RANK : HOME_RANK;
  eh.rank = destroyer_rank;
  arts_guid_t read_done = arts_event_create(&eh);
  uint64_t dpv[2] = {(uint64_t)b, (uint64_t)shape};
  arts_guid_t d = edt_on(destroyer, destroyer_rank, 2, dpv, 1, NULL_GUID);
  arts_add_dependence(read_done, d, 0, DB_MODE_SCALAR);
  arts_guid_t r = edt_on(reader, PEER_RANK, 0, NULL, 1, read_done);
  arts_add_dependence(b, r, 0, DB_MODE_RO);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
