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

/*
 * arts_rank_threads_init — every rank learns how many threads every rank runs.
 *
 * Main thread, once, on every rank: after the mesh of a run of several is
 * formed and before any thread is placed.  Each rank reads its own
 * configuration, so the counts may differ from rank to rank.  `config` holds
 * the two this rank's threads are created by; nothing may change them after
 * this call.  It writes, the same on every rank,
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
