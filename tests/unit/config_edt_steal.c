/* SPDX-License-Identifier: Apache-2.0
 *
 * The three keys of EDT stealing between ranks.
 *
 * Properties:
 *   - an empty configuration file gives edt_steal=0,
 *     edt_steal_wait_factor=2 and edt_steal_patience=3;
 *   - each key is read from the file, and the environment overrides it;
 *   - each of the two numbers is refused outside 1..64, naming the key and the
 *     value, whether edt_steal is set or not.
 *
 * config_compute_derived is file-static, so config.c is included whole;
 * ARTS_ERROR reaches the longjmp abort stub of config_test_common.h.
 */

#include "../../libs/src/core/system/config.c"
#include "config_test_common.h"

#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

static int fails = 0;

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      (void)fprintf(stderr, "FAIL config_edt_steal: " __VA_ARGS__);            \
      (void)fputc('\n', stderr);                                               \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

static const char *const keys[] = {"edt_steal", "edt_steal_wait_factor",
                                   "edt_steal_patience"};

/* The environment a load reads: none of the keys, and no batch system's. */
static void clear_env(void) {
  static const char *const names[] = {
      "launcher",       "nodes",         "node_count", "ports",
      "SLURM_PROCID",   "SLURM_NNODES",  "LSB_HOSTS",  "LSB_MCPU_HOSTS",
      "FLUX_TASK_RANK", "worker_threads"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    (void)unsetenv(names[i]);
  }
  for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
    (void)unsetenv(keys[i]);
  }
}

static void loads(const char *name, const char *file, bool steal,
                  unsigned int factor, unsigned int patience) {
  char path[64];
  (void)snprintf(path, sizeof(path), "config_edt_steal_%ld.cfg",
                 (long)getpid());
  FILE *f = fopen(path, "w");
  if (f == NULL || fputs(file, f) == EOF || fclose(f) != 0) {
    CHECK(0, "%s: cannot write %s", name, path);
    return;
  }
  (void)setenv("ARTS_CONFIG", path, 1);
  struct arts_config_s c;
  arts_config_load(&c);
  CHECK(c.edt_steal == steal && c.edt_steal_wait_factor == factor &&
            c.edt_steal_patience == patience,
        "%s: read %d, %u, %u; want %d, %u, %u", name, (int)c.edt_steal,
        c.edt_steal_wait_factor, c.edt_steal_patience, (int)steal, factor,
        patience);
  arts_config_destroy(&c);
  (void)remove(path);
}

/* Derives a minimal one-rank configuration with the given keys in a forked
 * child: the child ends with 0 when it is accepted, and with 1 after the
 * refusal's line on stderr. */
static void derives(bool steal, unsigned int factor, unsigned int patience,
                    const char *said) {
  int fds[2];
  if (pipe(fds) != 0) {
    CHECK(0, "pipe");
    return;
  }
  const pid_t pid = fork();
  if (pid == 0) {
    (void)close(fds[0]);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[1]);
    static struct arts_config_s c;
    static struct arts_config_count_run_s four = {4, 1};
    c.table_length = 1;
    c.worker_counts.runs = &four;
    c.worker_counts.n_runs = 1;
    c.route_table_size = 16;
    c.gpu_route_table_size = 12;
    c.deque_size = 4096;
    c.edt_steal = steal;
    c.edt_steal_wait_factor = factor;
    c.edt_steal_patience = patience;
    g_abort_armed = 1;
    if (setjmp(g_abort_jmp) != 0) {
      _exit(1);
    }
    config_compute_derived(&c);
    _exit(0);
  }
  (void)close(fds[1]);
  char out[4096];
  size_t len = 0;
  ssize_t n = 0;
  while (len + 1 < sizeof(out) &&
         (n = read(fds[0], out + len, sizeof(out) - 1 - len)) > 0) {
    len += (size_t)n;
  }
  out[len] = '\0';
  (void)close(fds[0]);
  int status = 0;
  const bool reaped = pid > 0 && waitpid(pid, &status, 0) == pid;
  const int got = reaped && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  CHECK(got == (said != NULL ? 1 : 0) &&
            (said == NULL || strstr(out, said) != NULL),
        "edt_steal=%d factor=%u patience=%u ended with %d (%s)", (int)steal,
        factor, patience, got, out);
}

int main(void) {
  clear_env();
  loads("an empty file", "", false, 2, 3);
  const char *const set =
      "edt_steal=1\nedt_steal_wait_factor=4\nedt_steal_patience=6\n";
  loads("the file", set, true, 4, 6);
  (void)setenv("edt_steal", "0", 1);
  loads("edt_steal from the environment", set, false, 4, 6);
  (void)unsetenv("edt_steal");
  (void)setenv("edt_steal_wait_factor", "8", 1);
  loads("the wait factor from the environment", set, true, 8, 6);
  (void)unsetenv("edt_steal_wait_factor");
  (void)setenv("edt_steal_patience", "9", 1);
  loads("the patience from the environment", set, true, 4, 9);
  clear_env();

  for (int steal = 0; steal <= 1; steal++) {
    derives(steal != 0, 1, 1, NULL);
    derives(steal != 0, 64, 64, NULL);
    derives(steal != 0, 0, 3, "edt_steal_wait_factor=0 is out of range 1..64");
    derives(steal != 0, 65, 3,
            "edt_steal_wait_factor=65 is out of range 1..64");
    derives(steal != 0, 2, 0, "edt_steal_patience=0 is out of range 1..64");
    derives(steal != 0, 2, 65, "edt_steal_patience=65 is out of range 1..64");
  }

  if (fails != 0) {
    return 1;
  }
  printf("PASS config_edt_steal\n");
  return 0;
}
