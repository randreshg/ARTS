/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_UTILS_DEQUE_H
#define ARTS_UTILS_DEQUE_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

/* Opaque Chase-Lev work-stealing deque: one owner pushes and pops at the
 * front; any thread pops at the back.  An element popped on another thread
 * comes with everything its pusher wrote before the push. */
struct arts_deque_s;

struct arts_deque_s *arts_deque_new(unsigned int size);
void arts_deque_delete(struct arts_deque_s *deque);
bool arts_deque_push_front(struct arts_deque_s *deque, void *item,
                           unsigned int priority);
void *arts_deque_pop_front(struct arts_deque_s *deque);
void *arts_deque_pop_back(struct arts_deque_s *deque);
/* How many elements the deque holds: a snapshot, by any thread.  It counts
 * every element whose push happens before the call and that no pop has begun to
 * take before its end; it may count more than the deque held at any one time,
 * and says neither that a pop will find an element nor that it will not.  What
 * the caller loads after the call it loads after the length. */
uint64_t arts_deque_length(struct arts_deque_s *deque);
/* At most what the deque held at some moment before the call returned, whatever
 * moves meanwhile: an element taken while it is read makes it shorter, never
 * longer. */
uint64_t arts_deque_length_least(struct arts_deque_s *deque);

/* A push that leaves a note with the element, for who looks at the old end.  An
 * element pushed without one has the note of whatever lay in its slot before,
 * so a deque whose notes are read takes no other push. */
void arts_deque_push_front_noted(struct arts_deque_s *deque, void *item,
                                 uint8_t note);

/* Of the element at the old end: in *at its place, in *note its note.  False:
 * there is none.  It may leave meanwhile; a take at `at` then fails. */
bool arts_deque_peek_back(struct arts_deque_s *deque, uint64_t *at,
                          uint8_t *note);

/* As arts_deque_pop_back, but only the element whose place is `at`. */
void *arts_deque_pop_back_at(struct arts_deque_s *deque, uint64_t at);

/* How many elements left at the old end so far, or as the last one; the place
 * of the next one there. */
uint64_t arts_deque_left_back(struct arts_deque_s *deque);

#ifdef __cplusplus
}
#endif
#endif
