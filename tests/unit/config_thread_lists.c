/* SPDX-License-Identifier: Apache-2.0
 *
 * worker_threads and progress_threads: one count, or a list in rank order of
 * items <count> and <count>(x<repeat>).
 *
 *   - the parser accepts those forms only, and a refused value changes
 *     nothing;
 *   - one count is every rank's; a list gives rank i its i-th count, and
 *     names exactly the run's ranks, under every launcher;
 *   - the file and the environment variable take the same form;
 *   - a rank left without a worker is refused, naming it, and a progress
 *     count of 0 means what it means as one count;
 *   - the documentation's example, as a file, loads as its comments say;
 *   - where the launcher gives a rank its thread count, the worker list has no
 *     effect and the rank's progress item is taken off the count.
 */

#include "../../libs/src/core/system/config.c"
#include "config_test_common.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define RANKS 8u

static int fails = 0;

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      (void)fprintf(stderr, "FAIL config_thread_lists: " __VA_ARGS__);         \
      (void)fputc('\n', stderr);                                               \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

/* A value the parser accepts: the ranks it names (0: one count, for every
 * rank) and the counts of the first RANKS of them. */
static const struct {
  const char *text;
  uint64_t length;
  unsigned int counts[RANKS];
} accepted[] = {
    {"4", 0, {4, 4, 4, 4, 4, 4, 4, 4}},
    {"0", 0, {0}},
    {"0004", 0, {4, 4, 4, 4, 4, 4, 4, 4}},
    {"4294967295",
     0,
     {UINT_MAX, UINT_MAX, UINT_MAX, UINT_MAX, UINT_MAX, UINT_MAX, UINT_MAX,
      UINT_MAX}},
    {"7(x1)", 1, {7}},
    {"64(x8)", 8, {64, 64, 64, 64, 64, 64, 64, 64}},
    {"3,1", 2, {3, 1}},
    {"2,1(x3),0,5(x2)", 7, {2, 1, 1, 1, 0, 5, 5}},
    {"9(x002),008", 3, {9, 9, 8}},
    {"64(x4),32(x4)", 8, {64, 64, 64, 64, 32, 32, 32, 32}},
    {"1(x4294967295),2(x4294967295)",
     2ull * UINT_MAX,
     {1, 1, 1, 1, 1, 1, 1, 1}},
};

static const char *const refused[] = {
    "",          ",",          "4,",
    ",4",        "4,,4",       "x",
    "-4",        "+4",         " 4",
    "4 ",        "0x10",       "3x",
    "4;4",       "4(",         "4()",
    "4(x)",      "4(2)",       "4(X2)",
    "4(x2",      "4x2",        "4(x2)3",
    "4 (x2)",    "4( x2)",     "4(x 2)",
    "4(x2 )",    "4(x0)",      "4(x-1)",
    "4(x+1)",    "(x2)",       "4(x2),",
    "4(x2)(x2)", "4294967296", "1(x4294967296)",
    "4,x",
};

static void check_parser(void) {
  for (size_t i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
    struct arts_config_counts_s c = {0};
    if (!config_parse_counts(accepted[i].text, &c)) {
      CHECK(0, "'%s' was refused", accepted[i].text);
      continue;
    }
    const uint64_t length = c.list ? config_counts_length(&c) : 0;
    CHECK(length == accepted[i].length, "'%s' names %llu rank(s), want %llu",
          accepted[i].text, (unsigned long long)length,
          (unsigned long long)accepted[i].length);
    const uint64_t ranks = c.list && length < RANKS ? length : (uint64_t)RANKS;
    for (unsigned int r = 0; r < ranks; r++) {
      CHECK(config_counts_item(&c, r) == accepted[i].counts[r],
            "'%s' gives rank %u %u, want %u", accepted[i].text, r,
            config_counts_item(&c, r), accepted[i].counts[r]);
    }
    arts_free(c.text);
    arts_free(c.runs);
  }
  for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
    struct arts_config_counts_s c = {0};
    CHECK(!config_parse_counts(refused[i], &c), "'%s' was accepted",
          refused[i]);
    CHECK(c.text == NULL && c.runs == NULL && c.n_runs == 0 && !c.list,
          "'%s' changed the value", refused[i]);
  }
}

static const char *const env_names[] = {
    "worker_threads",
    "progress_threads",
    "node_count",
    "nodes",
    "ports",
    "launcher",
    "SLURM_PROCID",
    "SLURM_NNODES",
    "SLURM_CPUS_PER_TASK",
    "SLURM_STEP_NODELIST",
    "SLURM_JOB_NODELIST",
};

/* One configuration: the file's lines, the environment's NAME=value words,
 * and what comes of it — the workers and progress threads of each of `ranks`
 * ranks, or, where `said` is set, a refusal that says it. */
struct load_case {
  const char *name;
  const char *file;
  const char *env;
  const char *said;
  unsigned int ranks;
  unsigned int workers[RANKS];
  unsigned int progress[RANKS];
};

#define LOCAL "launcher=local\nnode_count=3\n"
#define ONE "launcher=local\nnode_count=1\n"
#define SSH "launcher=ssh\nnodes=n[1-3]\nports=25000\n"
#define SLURM "SLURM_PROCID=0 SLURM_NNODES=3 SLURM_STEP_NODELIST=n[1-3] "

static const struct load_case cases[] = {
    {"scalars",
     LOCAL "worker_threads=4\nprogress_threads=2\n",
     "",
     NULL,
     3,
     {4, 4, 4},
     {2, 2, 2}},
    {"defaults", LOCAL, "", NULL, 3, {4, 4, 4}, {1, 1, 1}},
    {"lists",
     LOCAL "worker_threads=9,3(x2)\nprogress_threads=2(x2),1\n",
     "",
     NULL,
     3,
     {9, 3, 3},
     {2, 2, 1}},
    {"blanks in the file",
     LOCAL "worker_threads = 9, 3 (x2)\n",
     "",
     NULL,
     3,
     {9, 3, 3},
     {1, 1, 1}},
    {"a progress item of 0",
     LOCAL "progress_threads=0,2,0\n",
     "",
     NULL,
     3,
     {4, 4, 4},
     {1, 2, 1}},
    {"environment over file",
     LOCAL "worker_threads=1\n",
     "worker_threads=5,6,7 progress_threads=3(x3)",
     NULL,
     3,
     {5, 6, 7},
     {3, 3, 3}},
    {"environment alone",
     LOCAL,
     "worker_threads=2(x3)",
     NULL,
     3,
     {2, 2, 2},
     {1, 1, 1}},
    {"one rank, a list of one",
     ONE "worker_threads=6(x1)\n",
     "progress_threads=2(x1)",
     NULL,
     1,
     {8},
     {0}},
    {"one rank, progress alone",
     ONE "worker_threads=0\nprogress_threads=2\n",
     "",
     NULL,
     1,
     {2},
     {0}},
    {"ssh", SSH "worker_threads=3,2,1\n", "", NULL, 3, {3, 2, 1}, {1, 1, 1}},
    {"short list",
     LOCAL "worker_threads=4,4\n",
     "",
     "worker_threads='4,4' lists 2 rank(s), but the run has 3",
     3,
     {0},
     {0}},
    {"long list",
     LOCAL "progress_threads=1(x4)\n",
     "",
     "progress_threads='1(x4)' lists 4 rank(s), but the run has 3",
     3,
     {0},
     {0}},
    {"short list, environment",
     LOCAL,
     "worker_threads=4(x2)",
     "worker_threads='4(x2)' lists 2 rank(s), but the run has 3",
     3,
     {0},
     {0}},
    {"list of two for one rank",
     ONE "worker_threads=4,4\n",
     "",
     "worker_threads='4,4' lists 2 rank(s), but the run has 1",
     1,
     {0},
     {0}},
    {"progress list of two for one rank",
     ONE,
     "progress_threads=1,1",
     "progress_threads='1,1' lists 2 rank(s), but the run has 1",
     1,
     {0},
     {0}},
    {"comment behind a value",
     LOCAL "worker_threads=4,4,4   # three ranks\n",
     "",
     "is neither a count nor a list",
     3,
     {0},
     {0}},
    {"ssh wrong length",
     SSH "worker_threads=4(x2)\n",
     "",
     "lists 2 rank(s), but the run has 3",
     3,
     {0},
     {0}},
    {"malformed",
     LOCAL "worker_threads=4(x0),4,4\n",
     "",
     "worker_threads='4(x0),4,4' is neither a count nor a list",
     3,
     {0},
     {0}},
    {"malformed environment",
     LOCAL,
     "progress_threads=1,,1",
     "progress_threads='1,,1' is neither a count nor a list",
     3,
     {0},
     {0}},
    {"empty",
     LOCAL,
     "worker_threads=",
     "worker_threads='' is neither a count nor a list",
     3,
     {0},
     {0}},
    {"a worker item of 0",
     LOCAL "worker_threads=4,0,4\n",
     "",
     "worker_threads=0 leaves rank 1 no worker thread",
     3,
     {0},
     {0}},
    {"one rank left without a worker",
     ONE "worker_threads=0(x1)\n",
     "",
     "worker_threads=0 leaves rank 0 no worker thread",
     1,
     {0},
     {0}},
    {"slurm",
     "worker_threads=99,0,7\nprogress_threads=2,3,1\nports=25000\n",
     SLURM "SLURM_CPUS_PER_TASK=8",
     NULL,
     3,
     {6, 5, 7},
     {2, 3, 1}},
    {"slurm without a count",
     "worker_threads=9,8,7\nports=25000\n",
     SLURM,
     NULL,
     3,
     {9, 8, 7},
     {1, 1, 1}},
    {"slurm short list",
     "worker_threads=1,1\nports=25000\n",
     SLURM "SLURM_CPUS_PER_TASK=8",
     "worker_threads='1,1' lists 2 rank(s), but the run has 3",
     3,
     {0},
     {0}},
    {"slurm malformed",
     "worker_threads=1;1\nports=25000\n",
     SLURM "SLURM_CPUS_PER_TASK=8",
     "is neither a count nor a list",
     3,
     {0},
     {0}},
};

/* Refusals of one rank's counts, made when they are asked: a load alone does
 * not refuse them. */
static const struct load_case pick_cases[] = {
    {"slurm progress past the count",
     "progress_threads=1,9,1\nports=25000\n",
     SLURM "SLURM_CPUS_PER_TASK=8",
     "progress_threads=9 exceeds the 8 thread(s) rank 1 was given",
     3,
     {0},
     {0}},
    {"past an unsigned int",
     LOCAL "worker_threads=4294967295,1,1\n",
     "",
     "rank 0: worker_threads and progress_threads together are more",
     3,
     {0},
     {0}},
};

/* In a child: loads the case's configuration and asks every rank's counts.  0
 * as the case wants them, 1 where the load or the pick refused. */
static int load_child(const struct load_case *c, const char *path, bool picks) {
  for (size_t i = 0; i < sizeof(env_names) / sizeof(env_names[0]); i++) {
    unsetenv(env_names[i]);
  }
  char words[512];
  (void)snprintf(words, sizeof(words), "%s", c->env);
  for (char *word = strtok(words, " "); word; word = strtok(NULL, " ")) {
    char *equals = strchr(word, '=');
    *equals = '\0';
    setenv(word, equals + 1, 1);
  }
  setenv("ARTS_CONFIG", path, 1);
  g_abort_armed = 1;
  if (setjmp(g_abort_jmp) != 0) {
    return 1;
  }
  struct arts_config_s cfg;
  arts_config_load(&cfg);
  int rc = cfg.table_length == c->ranks ? 0 : 2;
  for (unsigned int r = 0; rc == 0 && picks && r < c->ranks; r++) {
    unsigned int workers = 0;
    unsigned int progress = 0;
    arts_config_rank_counts(&cfg, r, &workers, &progress);
    if (c->said == NULL &&
        (workers != c->workers[r] || progress != c->progress[r])) {
      (void)fprintf(stderr, "rank %u: %u+%u, want %u+%u\n", r, workers,
                    progress, c->workers[r], c->progress[r]);
      rc = 2;
    }
  }
  g_abort_armed = 0;
  arts_config_destroy(&cfg);
  return rc;
}

static void check_load(const struct load_case *c, bool at_pick) {
  char path[64];
  (void)snprintf(path, sizeof(path), "config_thread_lists_%ld.cfg",
                 (long)getpid());
  FILE *f = fopen(path, "w");
  int fds[2];
  if (f == NULL || fputs(c->file, f) == EOF || fclose(f) != 0 ||
      pipe(fds) != 0) {
    CHECK(0, "%s: cannot set up", c->name);
    return;
  }
  const pid_t pid = fork();
  if (pid == 0) {
    (void)close(fds[0]);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[1]);
    _exit(load_child(c, path, c->said == NULL || at_pick));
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
  const int want = c->said != NULL ? 1 : 0;
  CHECK(got == want && (c->said == NULL || strstr(out, c->said) != NULL),
        "%s: ended with %d, want %d%s%s (%s)", c->name, got, want,
        c->said ? " saying " : "", c->said ? c->said : "", out);
  (void)remove(path);
}

/* The lines of the code block under "Counts per Rank" in the documentation,
 * written to a configuration of twelve ranks. */
static void check_documented(void) {
  FILE *doc = fopen(ARTS_CFG_DOC, "r");
  char path[64];
  (void)snprintf(path, sizeof(path), "config_thread_lists_doc_%ld.cfg",
                 (long)getpid());
  FILE *cfg = fopen(path, "w");
  if (doc == NULL || cfg == NULL ||
      fputs("launcher=local\nnode_count=12\n", cfg) == EOF) {
    CHECK(0, "cannot set up the documented example");
    return;
  }
  char line[512];
  bool section = false;
  bool block = false;
  unsigned int lines = 0;
  while (fgets(line, sizeof(line), doc) != NULL) {
    if (!section) {
      section = strcmp(line, "Counts per Rank\n") == 0;
    } else if (!block) {
      block = strcmp(line, ".. code-block:: ini\n") == 0;
    } else if (strncmp(line, "   ", 3) == 0) {
      (void)fputs(line + 3, cfg);
      lines++;
    } else if (lines > 0) {
      break;
    }
  }
  (void)fclose(doc);
  (void)fclose(cfg);
  CHECK(lines > 0, "no example under Counts per Rank in %s", ARTS_CFG_DOC);
  for (size_t i = 0; i < sizeof(env_names) / sizeof(env_names[0]); i++) {
    unsetenv(env_names[i]);
  }
  setenv("ARTS_CONFIG", path, 1);
  struct arts_config_s config;
  arts_config_load(&config);
  CHECK(config.table_length == 12, "the example's run has %u ranks",
        config.table_length);
  for (unsigned int r = 0; r < config.table_length; r++) {
    unsigned int workers = 0;
    unsigned int progress = 0;
    arts_config_rank_counts(&config, r, &workers, &progress);
    CHECK(workers == (r < 8 ? 64u : 32u) && progress == (r == 0 ? 2u : 1u),
          "the example gives rank %u %u+%u", r, workers, progress);
  }
  arts_config_destroy(&config);
  (void)remove(path);
}

int main(void) {
  check_parser();
  check_documented();
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    check_load(&cases[i], false);
  }
  for (size_t i = 0; i < sizeof(pick_cases) / sizeof(pick_cases[0]); i++) {
    check_load(&pick_cases[i], true);
  }
  if (fails != 0) {
    return 1;
  }
  printf("PASS config_thread_lists: counts and lists read as written or "
         "refused\n");
  return 0;
}
