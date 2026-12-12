/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/// @file db_message_after_destroy.c
/// @brief A message for a data block already destroyed, which only a program
///        outside the destroy contract can make, ends the run with an error
///        naming the message and the block.
///
/// A data block's messages find the block or end the run: nothing waits for a
/// block that will not come again.  Each invocation destroys a block, with
/// every hold on it released, and then makes one more use of its name; the
/// use must end the run on the rank that finds no block, with status 1 and the
/// line `data block <guid>: <message> found no block on rank <r>`, in every
/// build.  A read request is answered instead where the runtime answers one
/// that finds no block (the validation and invalidation protocols, and the
/// exclusion protocol under PURGE): the run ends on the requesting rank,
/// whose reader waits on the request, with status 1 and the line `data block
/// <guid>: a read request found no block, with readers parked on it on rank
/// <r>`.  A use that is served, or that returns, fails the program (a use that
/// waits is the test's time-out).
///
/// Shapes (argument 1):
///   home_destroy_twice    the home destroys the block it created twice
///   home_acquire          an EDT on the home acquires the destroyed block
///   remote_destroy_twice  an EDT on rank 1 destroys it twice (two destroys
///                         the home dispatches in turn)
///   request_ro            an EDT on rank 1, which never touched the block,
///                         acquires it read-only (its first touch's request,
///                         which ends the run on rank 1)
///   request_rw            the same, for writing
///
/// The creator is an EDT on rank 0, the block's home.

#include "arts.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"

enum shape {
  SHAPE_HOME_DESTROY_TWICE,
  SHAPE_HOME_ACQUIRE,
  SHAPE_REMOTE_DESTROY_TWICE,
  SHAPE_REQUEST_RO,
  SHAPE_REQUEST_RW,
  SHAPE_COUNT
};

static const char *const k_shape_name[SHAPE_COUNT] = {
    "home_destroy_twice", "home_acquire", "remote_destroy_twice", "request_ro",
    "request_rw"};

#define HOME_RANK 0u
#define OTHER_RANK 1u

/* An acquire of the destroyed block was served: the miss did not end the
 * run. */
static void user_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: db_message_after_destroy: the %s acquire of a destroyed "
              "block was served\n",
              k_shape_name[paramv[0]]);
  arts_test_fail();
  arts_shutdown();
}

/* runs on rank 1 */
static void destroy_twice_edt(uint32_t paramc, const uint64_t *paramv,
                              uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t g = (arts_guid_t)paramv[0];
  arts_db_destroy(g);
  arts_db_destroy(g);
}

/* runs on rank 0, the block's home */
static void creator_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t shape = paramv[0];
  void *p = NULL;
  arts_guid_t g =
      arts_db_create(&p, 64u, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  if (p == NULL) {
    arts_printf("FAIL: db_message_after_destroy: the create returned no "
                "block\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  memset(p, 0x5a, 64u);

  if (shape == SHAPE_REMOTE_DESTROY_TWICE) {
    arts_db_release(g);
    uint64_t params[1] = {(uint64_t)g};
    arts_edt_create(destroy_twice_edt, 1, params, 0,
                    &(arts_edt_hint_t){.rank = OTHER_RANK});
    return;
  }

  arts_db_destroy(g);
  if (shape == SHAPE_HOME_DESTROY_TWICE) {
    arts_db_destroy(g);
    arts_printf("FAIL: db_message_after_destroy: the second destroy of a "
                "block returned\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }

  uint64_t params[1] = {shape};
  arts_edt_hint_t hint = {.rank = shape == SHAPE_HOME_ACQUIRE ? HOME_RANK
                                                              : OTHER_RANK};
  arts_guid_t user = arts_edt_create(user_edt, 1, params, 1, &hint);
  arts_add_dependence(g, user, 0,
                      shape == SHAPE_REQUEST_RW ? DB_MODE_RW : DB_MODE_RO);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;

  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *name = argc > 1 ? argv[1] : "";
  uint64_t shape = SHAPE_COUNT;
  for (uint64_t i = 0; i < SHAPE_COUNT; ++i) {
    if (strcmp(name, k_shape_name[i]) == 0) {
      shape = i;
    }
  }
  bool two_ranks = shape == SHAPE_REMOTE_DESTROY_TWICE ||
                   shape == SHAPE_REQUEST_RO || shape == SHAPE_REQUEST_RW;
  if (shape == SHAPE_COUNT ||
      arts_get_total_ranks() != (two_ranks ? 2u : 1u)) {
    arts_printf("FAIL: db_message_after_destroy: shape '%s' on %u rank(s)\n",
                name, arts_get_total_ranks());
    arts_test_fail();
    arts_shutdown();
    return;
  }
  arts_edt_create(creator_edt, 1, &shape, 0,
                  &(arts_edt_hint_t){.rank = HOME_RANK});
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
