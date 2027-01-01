/* SPDX-License-Identifier: Apache-2.0
 *
 * What the coherence layer, the acquire engine and the dispatcher call of an
 * EDT's move (arts/coherence/move.h), for a unit that compiles either without a
 * runtime and moves no EDT.
 */
#ifndef ARTS_TESTS_UNIT_MOVE_STUBS_H
#define ARTS_TESTS_UNIT_MOVE_STUBS_H

#include "arts/coherence/move.h"

#include <stdlib.h>

#ifdef ARTS_DEBUG_TEARDOWN
unsigned int arts_move_waits(void) { return 0; }
unsigned int arts_move_forgotten(void) { return 0; }
#endif
#ifndef MOVE_STUBS_NO_ARM /* the unit compiles the arm's part itself */
void arts_db_move_home(struct arts_db_s *db,
                       const struct arts_msg_db_moved_packet_s *p) {
  (void)db;
  (void)p;
  abort();
}
#endif
void arts_move_answer_arrived(
    const struct arts_msg_db_moved_answer_packet_s *answer) {
  (void)answer;
  abort();
}

#endif /* ARTS_TESTS_UNIT_MOVE_STUBS_H */
