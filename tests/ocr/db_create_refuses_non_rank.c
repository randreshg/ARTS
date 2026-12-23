/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_create_issue — every create path of a data block, from EDTs on every
 * rank, names the block at its home, leaves the home's roster as the create's
 * hold dictates, and leaves a block every protocol serves and destroys.
 *
 * A scenario is a creating rank c, a home h in {c, c+1, c+2} (mod the rank
 * count; c+2 only where there are three ranks or more), a mode (the creator's
 * hold, or ARTS_DB_PROP_NO_ACQUIRE) and a size (0, 64, 65536 bytes).  Its
 * creator EDT runs on c and creates the block homed on h; with the hold it
 * writes pattern P0 and releases.  Where the home's answer carries a credit
 * ({VAL,INV}·HOME and FLUSH), the creator's own descriptor of a non-empty
 * block homed elsewhere holds a non-zero credit txid when the create returns,
 * read before the release.  The creator then makes, in order:
 *   - a reader on h holding the block RO, before any other rank touches it:
 *     it checks P0 (with the hold) and reads the home's roster, which must
 *     name an acquiring creator other than h and no NO_ACQUIRE creator;
 *   - a writer on w (RW; with the hold it checks P0 first), which writes P1,
 *     w being another rank than h for a NO_ACQUIRE block, whose first writer
 *     it is;
 *   - readers on c and on h, which read P1;
 *   - a destroyer on c, after both readers.
 * A zero-size block's pointer is NULL on every rank.  Every creator gives its
 * block's name to one collector EDT as the value of a DB_MODE_SCALAR slot, and
 * the names must be pairwise distinct.  After all destroys every rank's route
 * table holds none of the blocks; where the build counts the descriptors a
 * rank ended (ARTS_DEBUG_DB_QUARANTINE) a rank ended exactly one per block it
 * held a descriptor of (the ranks c, h and w), and where it counts destroy
 * rounds (ARTS_DEBUG_LANDING_BALANCE) a rank started one round per block it
 * homes and has none outstanding.  A DB-free EDT then ends the run.
 *
 * Every wait is bounded at 20 s and fails the run at its bound.
 */

#include <stdbool.h>

/// @file db_create_refuses_non_rank.c
/// @brief A data-block create whose hint names no rank of the run ends the run
///        with an error, before anything is sent.
///
/// A data block's name is issued at its home; a hint whose rank is no rank of
/// the run (a rank past the last, ARTS_HINT_ANY_RANK or ARTS_HINT_ROUND_ROBIN)
/// has no home that could answer, so the create refuses it instead of sleeping
/// for an answer that cannot come.  The refusal is the same with and without
/// ARTS_DB_PROP_NO_ACQUIRE, in every build.  Each invocation makes one such
/// create and ends the run with status 1 and the error naming the hint; a
/// create that returns fails the program.
///
/// Arguments: <past_n|any_rank|round_robin> [no_acquire].

#include "arts.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;

  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *shape = argc > 1 ? argv[1] : "";
  bool no_acquire = argc > 2 && strcmp(argv[2], "no_acquire") == 0;

  arts_db_hint_t hint = ARTS_DB_HINT_DEFAULTS;
  if (strcmp(shape, "past_n") == 0) {
    hint.rank = arts_get_total_ranks();
  } else if (strcmp(shape, "any_rank") == 0) {
    hint.rank = ARTS_HINT_ANY_RANK;
  } else if (strcmp(shape, "round_robin") == 0) {
    hint.rank = ARTS_HINT_ROUND_ROBIN;
  } else {
    arts_printf("FAIL: db_create_refuses_non_rank: unknown shape '%s'\n", shape);
    arts_shutdown();
    return;
  }

  void *ptr = NULL;
  (void)arts_db_create(&ptr, 64u, ARTS_DB,
                       no_acquire ? ARTS_DB_PROP_NO_ACQUIRE : ARTS_DB_PROP_NONE,
                       &hint);
  arts_printf("FAIL: db_create_refuses_non_rank: the create of shape %s%s "
              "returned\n",
              shape, no_acquire ? " (no_acquire)" : "");
  arts_shutdown();
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
