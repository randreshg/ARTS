/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_rank_threads_init's verdicts, the exchange stubbed.  Rank 0 of two
 * takes its own counts from the lists; more threads of its own than it can be
 * given end it before it tells them; and where the ranks share the CPUs, the
 * sum of both ranks' threads ends it, though it would fit alone.
 */

#include "../../libs/src/core/system/config.c"
#include "../../libs/src/core/system/rank_threads.c"
#include "config_test_common.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct arts_runtime_shared_s arts_node_info;

/* The other rank's counts, and the exit status that says they were asked. */
#define TOLD 3
static unsigned int g_peer_threads;
static int g_told;

void arts_mesh_exchange_threads(struct arts_rank_threads_s *rank) {
  g_told = TOLD;
  rank[1].workers = g_peer_threads - 1u;
  rank[1].threads = g_peer_threads;
}

/* In a child: 0 the rank goes on with its own item of each list, 1 it ended
 * before it told its counts, 1 + TOLD after. */
static int run(bool shared, unsigned int peer, unsigned int cpus) {
  const pid_t pid = fork();
  if (pid == 0) {
    struct arts_config_s config;
    memset(&config, 0, sizeof(config));
    (void)config_parse_counts("2,7", &config.worker_counts);
    (void)config_parse_counts("1,3", &config.progress_counts);
    config.table_length = 2;
    config.shared_pu_pool = shared;
    arts_global_rank_count = 2;
    g_peer_threads = peer;
    g_abort_armed = 1;
    if (setjmp(g_abort_jmp) != 0) {
      _exit(1 + g_told);
    }
    arts_rank_threads_init(&config, cpus);
    _exit(config.worker_thread_count == 2 &&
                  config.progress_thread_count == 1 && config.thread_count == 3
              ? 0
              : 100);
  }
  int status = 0;
  return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status)
             ? WEXITSTATUS(status)
             : -1;
}

int main(void) {
  static const struct {
    const char *name;
    bool shared;
    unsigned int peer;
    unsigned int cpus;
    int want;
  } cases[] = {
      {"fits", true, 5, 8, 0},
      {"sum too many", true, 5, 7, 1 + TOLD},
      {"own CPUs each", false, 5, 3, 0},
      {"own too many", true, 5, 2, 1},
      {"own too many, own CPUs", false, 5, 2, 1},
  };
  int fails = 0;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    const int got = run(cases[i].shared, cases[i].peer, cases[i].cpus);
    if (got != cases[i].want) {
      (void)fprintf(stderr, "FAIL rank_threads_sum: %s: %d, want %d\n",
                    cases[i].name, got, cases[i].want);
      fails++;
    }
  }
  if (fails != 0) {
    return 1;
  }
  printf("PASS rank_threads_sum\n");
  return 0;
}
