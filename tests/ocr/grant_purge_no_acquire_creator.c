/* SPDX-License-Identifier: Apache-2.0
 *
 * A data block created NO_ACQUIRE from a rank that is not its home must still
 * be writable by a third rank.
 *
 * NO_ACQUIRE says the creator takes no hold: it neither acquires the block nor
 * releases it, so it never reaches an idle edge and can never hand the write
 * right on.  It does not even keep a cache for the block.  The only rank that
 * can hold that right at rest is therefore the block's home, and the home-side
 * create must end saying so.  Name the creator
 * instead and the first writer's request is addressed to a rank that holds
 * nothing — and has nothing to be asked with: nothing answers, and the write
 * never runs.
 *
 * The creator runs on a rank that is neither the home nor the writer, so the
 * first write turn is asked for by a third rank: a home that named the
 * creator as the holder would send that request's round to a rank that holds
 * nothing, and it would never be answered.
 *
 * The failure is a WEDGE, not a wrong value, so the ctest timeout is half the
 * oracle here and the value check is the other half.  Three distinct ranks are
 * needed to keep home, creator and writer apart, which is exactly the
 * configuration in which the creator can be neither.
 */

#include "arts.h"

#include <stdint.h>
#include <stdio.h>

#include "../test_failure_status.h"

#define SENTINEL 0xDEC0DEDu

/* Writer: runs on a rank that is not the home, takes the write turn the home
 * must have kept for it, and stamps the block. */
static void writer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  unsigned int *p = (unsigned int *)depv[0].ptr;
  if (p == NULL) {
    (void)fprintf(stderr, "FAIL: grant_purge_no_acquire_creator writer got "
                          "no storage for its write turn\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  *p = SENTINEL;
}

/* Reader: on the home, gated on the writer's epilogue, so the release that
 * published the write has already completed. */
static void reader_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  const unsigned int *p = (const unsigned int *)depv[1].ptr;
  unsigned int got = (p != NULL) ? *p : 0u;
  if (got != SENTINEL) {
    (void)fprintf(stderr,
                  "FAIL: grant_purge_no_acquire_creator read 0x%x want 0x%x\n",
                  got, SENTINEL);
    arts_test_fail();
  } else {
    arts_printf("PASS: grant_purge_no_acquire_creator\n");
  }
  arts_shutdown();
}

/* Wiring runs only once the block's name has reached it, as a value. */
static void wirer_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t child = (arts_guid_t)paramv[0];

  arts_guid_t done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));

  arts_guid_t w =
      arts_edt_create(writer_edt, 0, NULL, 1, NULL,
                      &(arts_edt_hint_t){.rank = 2u,
                                         .completion_event = done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(child, w, 0, DB_MODE_RW);

  arts_guid_t r = arts_edt_create(
      reader_edt, 0, NULL, 2, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(done, r, 0, DB_MODE_SCALAR);
  arts_add_dependence(child, r, 1, DB_MODE_RO);
}

/* Creator: runs on rank 1, creates a block homed on rank 0, taking no hold on
 * it, and hands its name to the wirer on rank 0. */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = 0u;

  /* NO_ACQUIRE hands back no pointer — the creator holds nothing to write,
   * and on a remote home it does not even keep a cache for the block. */
  void *p = NULL;
  arts_guid_t child = arts_db_create(&p, sizeof(unsigned int), ARTS_DB,
                                     ARTS_DB_PROP_NO_ACQUIRE, &h);
  if (p != NULL) {
    (void)fprintf(stderr, "FAIL: grant_purge_no_acquire_creator got a "
                          "writable pointer for a block it never acquired\n");
    arts_test_fail();
  }
  uint64_t cparam = (uint64_t)child;
  (void)arts_edt_create(
      wirer_edt, 1, &cparam, 0, NULL,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_printf("=== grant_purge_no_acquire_creator ===\n");

  unsigned int nranks = arts_get_total_ranks();
  if (nranks < 3u) {
    arts_printf("FAIL: grant_purge_no_acquire_creator: needs >= 3 ranks "
                "(have %u) to keep home, creator and writer apart\n",
                nranks);
    arts_test_fail();
    arts_shutdown();
    return;
  }

  (void)arts_edt_create(
      creator_edt, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 1u, .worker = ARTS_HINT_ANY_WORKER});
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
