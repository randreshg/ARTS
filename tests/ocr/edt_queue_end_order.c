/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_queue_end_order — an EDT's end releases what it still holds before it
 * satisfies its completion event, and a group fires after its members' bodies.
 *
 * E runs on the last rank, a member of the group g, with the completion event
 * ce, and holds A and two blocks Z0, Z1, each acquired for writing.  E writes
 * A, releases it and satisfies the successor F, which reads A; it then writes
 * Z0 and Z1, creates Y, writes it, registers it as its result and returns, so
 * the end releases Z0, Z1 and Y and then satisfies ce and DECRs g.  F and the
 * consumer C of ce, which also reads Z0, Z1 and A, run on rank 0 and are
 * members of g; G is g's successor.  A set-up EDT on rank 0 creates the blocks
 * and the EDTs; its completion, not a DECR in its body, counts g down, so G
 * follows every operation it issued.
 *
 *   - F reads every word of A as E wrote it: the release precedes the satisfy.
 *   - C reads every word of Y, Z0, Z1 and A as E wrote it: ce is satisfied only
 *     after every release the end makes, those of a block E acquired and of a
 *     block E created alike.
 *   - G finds that F and C have ended: g fires after its members' bodies.
 *
 * F, C and G take their places on one clock of rank 0; G's is the third, so F
 * and C each ran once before the group fired.  Whether E's own DECR of g falls
 * after its completion satisfy is not observable here: C is a member of g, so
 * g cannot fire before C ended whatever that order.  A failure is carried out
 * by exit status.  Every access of a block is ordered by a release and a
 * satisfy, so every coherence cell runs it.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "../test_failure_status.h"
#include "arts.h"

#define WORDS 1024u
#define BYTES (WORDS * sizeof(uint64_t))

enum { TAG_A = 1, TAG_Z0, TAG_Z1, TAG_Y };

static inline uint64_t initial(unsigned int tag, uint64_t k) {
  return (0x1111111111111111ull * tag) ^ (k * 0x9E3779B97F4A7C15ull);
}

static inline uint64_t written(unsigned int tag, uint64_t k) {
  return ~initial(tag, k) + 0xD1B54A32D192ED03ull;
}

static _Atomic(unsigned int) g_clock;
static _Atomic(unsigned int) g_f_stamp;
static _Atomic(unsigned int) g_c_stamp;

static unsigned int stamp(void) {
  return atomic_fetch_add_explicit(&g_clock, 1u, memory_order_relaxed) + 1u;
}

static bool block_is(const char *who, const char *name, const void *ptr,
                     uint64_t (*expect)(unsigned int, uint64_t),
                     unsigned int tag) {
  const uint64_t *w = (const uint64_t *)ptr;
  if (w == NULL) {
    arts_printf("FAIL: edt_queue_end_order: %s acquired %s as NULL\n", who,
                name);
    arts_test_fail();
    return false;
  }
  for (uint64_t k = 0; k < WORDS; k++) {
    if (w[k] != expect(tag, k)) {
      arts_printf("FAIL: edt_queue_end_order: %s read %s[%llu] = %llx, want "
                  "%llx\n",
                  who, name, (unsigned long long)k, (unsigned long long)w[k],
                  (unsigned long long)expect(tag, k));
      arts_test_fail();
      return false;
    }
  }
  return true;
}

static void fill(uint64_t *w, uint64_t (*value)(unsigned int, uint64_t),
                 unsigned int tag) {
  for (uint64_t k = 0; k < WORDS; k++) {
    w[k] = value(tag, k);
  }
}

static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t f = (arts_guid_t)paramv[0];
  arts_guid_t a = depv[0].guid;

  (void)block_is("E", "A", depv[0].ptr, initial, TAG_A);
  (void)block_is("E", "Z0", depv[1].ptr, initial, TAG_Z0);
  (void)block_is("E", "Z1", depv[2].ptr, initial, TAG_Z1);
  if (depv[0].ptr == NULL || depv[1].ptr == NULL || depv[2].ptr == NULL) {
    arts_abort(1);
  }

  fill((uint64_t *)depv[0].ptr, written, TAG_A);
  arts_db_release(a);
  arts_edt_satisfy_slot(f, 1u, NULL_GUID, DB_MODE_SCALAR);

  fill((uint64_t *)depv[1].ptr, written, TAG_Z0);
  fill((uint64_t *)depv[2].ptr, written, TAG_Z1);

  void *yp = NULL;
  arts_guid_t y = arts_db_create(&yp, BYTES, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  fill((uint64_t *)yp, written, TAG_Y);
  arts_edt_set_result(y);
}

static void f_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)block_is("F", "A", depv[0].ptr, written, TAG_A);
  atomic_store_explicit(&g_f_stamp, stamp(), memory_order_release);
}

static void c_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)block_is("C", "Y", depv[0].ptr, written, TAG_Y);
  (void)block_is("C", "Z0", depv[1].ptr, written, TAG_Z0);
  (void)block_is("C", "Z1", depv[2].ptr, written, TAG_Z1);
  (void)block_is("C", "A", depv[3].ptr, written, TAG_A);
  atomic_store_explicit(&g_c_stamp, stamp(), memory_order_release);
}

static void g_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int place = stamp();
  if (atomic_load_explicit(&g_f_stamp, memory_order_acquire) == 0u) {
    arts_printf("FAIL: edt_queue_end_order: the group fired before the "
                "successor ended\n");
    arts_test_fail();
  }
  if (atomic_load_explicit(&g_c_stamp, memory_order_acquire) == 0u) {
    arts_printf("FAIL: edt_queue_end_order: the group fired before the "
                "completion event's consumer ended\n");
    arts_test_fail();
  }
  if (place != 3u) {
    arts_printf("FAIL: edt_queue_end_order: the group's successor took place "
                "%u on the clock, want 3\n",
                place);
    arts_test_fail();
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_queue_end_order %u words\n", WORDS);
  }
  arts_shutdown();
}

static arts_guid_t make_block(unsigned int tag, unsigned int rank) {
  void *p = NULL;
  arts_guid_t b = arts_db_create(&p, BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                                 &(arts_db_hint_t){.rank = rank});
  fill((uint64_t *)p, initial, tag);
  arts_db_release(b);
  return b;
}

/* paramv[0]: g, which this EDT's completion counts down. */
static void setup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int last = arts_get_total_ranks() - 1u;

  arts_guid_t a = make_block(TAG_A, 0u);
  arts_guid_t z0 = make_block(TAG_Z0, 0u);
  arts_guid_t z1 = make_block(TAG_Z1, last);

  arts_guid_t g = (arts_guid_t)paramv[0];
  arts_event_hint_t ch = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t ce = arts_event_create(&ch);

  arts_guid_t gs = arts_edt_create(
      g_body, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(g, gs, 0, DB_MODE_SCALAR);

  arts_guid_t f = arts_edt_create(
      f_body, 0, NULL, 2, NULL,
      &(arts_edt_hint_t){
          .rank = 0u, .group = g, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(a, f, 0, DB_MODE_RO);

  arts_guid_t c = arts_edt_create(
      c_body, 0, NULL, 4, NULL,
      &(arts_edt_hint_t){
          .rank = 0u, .group = g, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(ce, c, 0, DB_MODE_RO);
  arts_add_dependence(z0, c, 1, DB_MODE_RO);
  arts_add_dependence(z1, c, 2, DB_MODE_RO);
  arts_add_dependence(a, c, 3, DB_MODE_RO);

  uint64_t fp = (uint64_t)f;
  arts_guid_t e =
      arts_edt_create(e_body, 1, &fp, 3, NULL,
                      &(arts_edt_hint_t){.rank = last,
                                         .group = g,
                                         .completion_event = ce,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(a, e, 0, DB_MODE_RW);
  arts_add_dependence(z0, e, 1, DB_MODE_RW);
  arts_add_dependence(z1, e, 2, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t g = arts_event_create(&gh);
  uint64_t sp = (uint64_t)g;
  (void)arts_edt_create(setup_edt, 1, &sp, 0, NULL,
                        &(arts_edt_hint_t){.rank = 0u,
                                           .completion_event = g,
                                           .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
