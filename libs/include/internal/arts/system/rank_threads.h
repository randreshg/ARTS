/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ARTS_SYSTEM_RANK_THREADS_H
#define ARTS_SYSTEM_RANK_THREADS_H

#include <stdint.h>

#include "arts/system/config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The threads one rank runs: its workers (at least one), and those and its
 * progress threads together. */
struct arts_rank_threads_s {
  uint32_t workers;
  uint32_t threads;
};

/* Ends the process where the threads of a run whose ranks share the CPUs are
 * more than `cpus`. */
void arts_rank_threads_check_sum(unsigned int ranks, uint64_t threads,
                                 unsigned int cpus);

/*
 * arts_rank_threads_init — every rank learns how many threads every rank runs.
 *
 * Main thread, once, on every rank: after the mesh of a run of several is
 * formed and before any thread is placed.  A list gives each rank its counts,
 * and each rank reads its own configuration, so they may differ from rank to
 * rank.  The call takes this rank's from `config` into the fields its threads
 * are created by, which nothing may change afterwards, and writes, the same on
 * every rank,
 *   arts_node_info.first_worker               the workers below each rank,
 *   arts_node_info.edt_round, edt_round_len   the rotation over the ranks,
 * and, where the ranks share this machine's PUs, config->pu_offset, the
 * threads of the ranks below this one.
 *
 * `cpus` is how many CPUs this rank's threads can be given.  A rank that runs
 * more threads ends before it tells its counts, and every rank ends where the
 * ranks share the CPUs and their threads together are more.  The round is built
 * after both, so it is never longer than the CPUs of all ranks together.
 */
void arts_rank_threads_init(struct arts_config_s *config, unsigned int cpus);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_SYSTEM_RANK_THREADS_H */
