/* SPDX-License-Identifier: Apache-2.0
 *
 * A word that names a byte past its block's length ends the run in a build
 * that checks assertions.  Every entry that takes a block's word is given, in
 * its own shape, the word start + length (the first byte past a block whose
 * class bound exceeds its length), and for a block of size zero the word
 * start + 1: a dependence slot's acquire, arts_db_release,
 * arts_db_downgrade_release, arts_db_publish and arts_db_destroy.  A word
 * inside the block, the last byte included, is accepted by all of them.
 *
 * argv[1] names the shape, one per run:
 *   slot            an RO slot satisfied with start + LEN;
 *   slot_last       the control: an RO slot satisfied with start + LEN - 1
 *                   is acquired and its EDT runs;
 *   release         arts_db_release(start + LEN) by the creating EDT;
 *   downgrade       arts_db_downgrade_release(start + LEN) likewise;
 *   publish         arts_db_publish(start + LEN) likewise;
 *   destroy         arts_db_destroy(start + LEN) likewise;
 *   zero_slot       an RO slot of a block of size zero satisfied with
 *                   start + 1;
 *   zero_release    arts_db_release(start + 1) by the creator of a block of
 *                   size zero;
 *   dep_<m>_<call>  an EDT whose one slot holds the block by its start in mode
 *                   <m> (rw or ro) calls <call> (release, downgrade, publish,
 *                   destroy) on start + LEN: the dependence's hold, where the
 *                   shapes above act on the creator's;
 *   gpu_alias       two RO slots of a block of the ARTS_DB_GPU_PIN kind, one
 *                   by its start and one by start + LEN: the second is an
 *                   alias of the first, whose descriptor the acquire reaches
 *                   through the payload.
 * A shape the run ends on prints no pass line; an EDT body or a call that
 * goes on in such a shape prints FAIL: and the run ends.  The control prints
 * its pass line.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NAME "db_word_past_length"
#define LEN 100u

static void ran(const char *shape) {
  printf("FAIL: " NAME " %s was let through\n", shape);
  arts_test_fail();
  arts_shutdown();
}

static void body_past(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  ran((const char *)paramv[0]);
}

static void body_last(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  if (depv[0].ptr == NULL) {
    printf("FAIL: " NAME " slot_last: the slot has no pointer\n");
    arts_test_fail();
  } else if (*(volatile const char *)depv[0].ptr != 0x5a) {
    printf("FAIL: " NAME " slot_last: the last byte reads wrongly\n");
    arts_test_fail();
  }
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " slot_last\n");
  }
  arts_shutdown();
}

enum { CALL_RELEASE, CALL_DOWNGRADE, CALL_PUBLISH, CALL_DESTROY };

/* paramv[0]: the shape's name, paramv[1]: the call, paramv[2]: the block.
 * depv[0]: the block by its start. */
static void dep_call(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t past = (arts_guid_t)paramv[2] + (arts_guid_t)LEN;
  switch (paramv[1]) {
  case CALL_RELEASE:
    arts_db_release(past);
    break;
  case CALL_DOWNGRADE:
    arts_db_downgrade_release(past);
    break;
  case CALL_PUBLISH:
    arts_db_publish(past);
    break;
  default:
    arts_db_destroy(past);
    break;
  }
  ran((const char *)paramv[0]);
}

static void satisfy_slot(arts_guid_t word, arts_edt_t f, const char *shape) {
  uint64_t pv = (uint64_t)(uintptr_t)shape;
  arts_guid_t edt = arts_edt_create(f, 1, &pv, 1, NULL, NULL);
  arts_edt_satisfy_slot(edt, 0, word, DB_MODE_RO);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  int argc = paramc > 0u ? (int)paramv[0] : 0;
  char **argv = paramc > 1u ? (char **)paramv[1] : NULL;
  const char *shape = argc > 1 ? argv[1] : "";

  int zero = strncmp(shape, "zero_", 5) == 0;
  int gpu = strcmp(shape, "gpu_alias") == 0;
  uint64_t len = zero ? 0u : LEN;
  uint64_t past = zero ? 1u : LEN;
  void *vp = NULL;
  arts_guid_t g = arts_db_create(&vp, len, gpu ? ARTS_DB_GPU_PIN : ARTS_DB,
                                 ARTS_DB_PROP_NONE, NULL);
  if (g == NULL_GUID || arts_db_start(g) != g) {
    printf("FAIL: " NAME " the create returned word %llu\n",
           (unsigned long long)g);
    arts_test_fail();
    arts_shutdown();
    return;
  }
  if (vp != NULL && !zero) {
    memset(vp, 0x5a, len);
  }

  if (strcmp(shape, "slot") == 0 || strcmp(shape, "zero_slot") == 0 ||
      strcmp(shape, "slot_last") == 0) {
    arts_db_release(g);
    if (strcmp(shape, "slot_last") == 0) {
      satisfy_slot(g + (arts_guid_t)(len - 1u), body_last, shape);
    } else {
      satisfy_slot(g + (arts_guid_t)past, body_past, shape);
    }
  } else if (strncmp(shape, "dep_", 4) == 0) {
    static const char *const calls[4] = {"release", "downgrade", "publish",
                                         "destroy"};
    int ro = strncmp(shape + 4, "ro_", 3) == 0;
    unsigned call = 0;
    while (call < 4u && strcmp(shape + 7, calls[call]) != 0) {
      call++;
    }
    arts_db_release(g);
    if (call == 4u) {
      printf("FAIL: " NAME " unknown shape '%s'\n", shape);
      arts_test_fail();
      arts_shutdown();
      return;
    }
    uint64_t pv[3] = {(uint64_t)(uintptr_t)shape, call, (uint64_t)g};
    arts_guid_t edt = arts_edt_create(dep_call, 3, pv, 1, NULL, NULL);
    arts_edt_satisfy_slot(edt, 0, g, ro ? DB_MODE_RO : DB_MODE_RW);
  } else if (gpu) {
    arts_db_release(g);
    uint64_t pv = (uint64_t)(uintptr_t)shape;
    arts_guid_t edt = arts_edt_create(body_past, 1, &pv, 2, NULL, NULL);
    arts_edt_satisfy_slot(edt, 0, g, DB_MODE_RO);
    arts_edt_satisfy_slot(edt, 1, g + (arts_guid_t)LEN, DB_MODE_RO);
  } else if (strcmp(shape, "release") == 0 ||
             strcmp(shape, "zero_release") == 0) {
    arts_db_release(g + (arts_guid_t)past);
    ran(shape);
  } else if (strcmp(shape, "downgrade") == 0) {
    arts_db_downgrade_release(g + (arts_guid_t)past);
    ran(shape);
  } else if (strcmp(shape, "publish") == 0) {
    arts_db_publish(g + (arts_guid_t)past);
    ran(shape);
  } else if (strcmp(shape, "destroy") == 0) {
    arts_db_destroy(g + (arts_guid_t)past);
    ran(shape);
  } else {
    printf("FAIL: " NAME " unknown shape '%s'\n", shape);
    arts_test_fail();
    arts_shutdown();
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
