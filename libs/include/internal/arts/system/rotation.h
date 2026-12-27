/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ARTS_SYSTEM_ROTATION_H
#define ARTS_SYSTEM_ROTATION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * arts_rotation_round — one round of the order in which a node deals the EDTs
 * that name no rank: a list of ranks, each in it as often as its share of the
 * run's workers.
 *
 * Rank r has w = first_worker[r + 1] - first_worker[r] workers, at least one.
 * The counts are divided by their greatest common divisor, and their sum L is
 * then the round's length.  Rank r's turn k (0 to w - 1) has a window of
 * positions, from floor(k L / w) up to but not including
 * ceil((k + 1) L / w).  The positions are filled in order, each by the turn
 * whose window has begun and ends first, the lowest rank's of those that end
 * together.  Equal counts give every rank the whole round as its window: 0 to
 * ranks - 1 in that order.
 *
 * Every turn is within its window: any n positions in a row hold at most
 * n w / L whole windows of a rank, so at most n of all ranks together, and
 * then taking the earliest end first misses none.  So after any number m of
 * the round's turns each rank has had its share of them, m w / L, rounded down
 * or up.
 *
 * It is a function of the counts alone, so every rank builds the same round.
 * first_worker has ranks + 1 entries, the first 0; ranks is 1 to
 * ARTS_RANK_LIMIT.  Returns L and stores the round, the caller's to arts_free,
 * in *round.  O(L log ranks).
 */
unsigned int arts_rotation_round(const unsigned int *first_worker,
                                 unsigned int ranks, uint16_t **round);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_SYSTEM_ROTATION_H */
