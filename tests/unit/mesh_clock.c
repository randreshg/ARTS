// SPDX-License-Identifier: Apache-2.0
/*
 * mesh_clock — pure_unit (loopback pairs + fork)
 *
 * TARGET: arts_mesh_measure_clock (libs/src/core/transport/bootstrap.c) and
 * the clock it sets, arts_get_cluster_time_stamp (libs/src/core/utils/diag.c).
 *
 * Every rank is a process of its own whose monotonic clock this test shifts.
 * A rank notes each reading of its clock while it measures, two a round trip,
 * so the test knows the shortest trip by itself.  What every rank other than
 * 0 that returns must satisfy, in each case: its distance from rank 0's clock
 * is within half of that trip of the true one, it read the clock for 16 trips,
 * and until the last of them its cluster clock was its own.
 *
 * CASES:
 *   DIFFERENCE     20 ranks, more than rank 0 answers at a time, hours ahead
 *                  of rank 0 and behind it.
 *   ONE_CLOCK      ranks of one machine: the distance stored is 0, and the
 *                  two clocks read the same.
 *   ONE_CLOCK_LIE  in a Debug build, ranks said to share a clock that do not
 *                  end by an assertion.
 *   SHORTEST       rank 0 holds every trip but one for 20 ms, before its
 *                  reading or after it: only the trip it did not hold bounds
 *                  the distance.
 *   SPLIT          each answer comes in two parts.
 *   BEHIND_FRAME   a rank's first request lies behind its address frame.
 *   RANK_STALLS    a rank that stops between two trips ends rank 0 at the
 *                  deadline with an exchange line naming it alone, though more
 *                  ranks than rank 0 answers at a time wait behind it, and
 *                  they have what they asked for.
 *   RANK_GONE      a rank that ends between two trips ends rank 0 at once with
 *                  a hangup line naming it.
 *   DONE_CLOSES    a rank that has its last answer and closes, while another
 *                  has asked nothing yet, is not a failure.
 *   ROOT_STALLS    rank 0 that stops answering ends a rank at the deadline
 *                  with an exchange line naming it.
 *   ROOT_GONE      rank 0 that ends before the last answer ends a rank at
 *                  once with a hangup line naming it.
 *
 * The real socket.c, bootstrap.c and diag.c are compiled into this TU; the
 * fabric's two bootstrap calls and the runtime's externs are stubbed.  The
 * stubbed arts_exit and arts_exit_resume end the process with 70 + rc.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "arts.h"
#include "arts/runtime_state.h"
#include "arts/system/config.h"
#include "arts/system/shutdown.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"

/* ----- extern stubs the included units need ----- */
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
unsigned int arts_global_rank_id;
unsigned int arts_global_rank_count;

static int g_exit_rc;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(70 + rc);
}
bool arts_exit_take(int rc, enum arts_exit_origin origin) {
  (void)origin;
  g_exit_rc = rc;
  return true;
}
_Noreturn void arts_exit_resume(void) { _exit(70 + g_exit_rc); }
void arts_exit_startup_arm(uint64_t at_ns) { (void)at_ns; }
void arts_exit_startup_disarm(void) {}
unsigned int arts_signal_handlers_rank(void) { return 0; }
bool arts_exit_began(void) { return false; }
bool arts_exit_rank_known(void) { return true; }
bool arts_shutdown_taken(void) { return false; }
void *arts_malloc(size_t s) { return malloc(s); }
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_realloc(void *p, size_t s) { return realloc(p, s); }
void arts_free(void *p) { free(p); }
#ifdef ARTS_DEBUG_INJECTION
bool arts_dispatch_run_let_go(void) { return false; }
#endif
void arts_transport_dispatch_packet(struct arts_msg_header_s *packet) {
  (void)packet;
}

#define BLOB 16u
unsigned arts_net_own_address(void *buf, unsigned buflen) {
  if (buflen < BLOB) {
    return 0;
  }
  memset(buf, (int)(0x40u + arts_global_rank_id), BLOB);
  return BLOB;
}
void arts_net_av_insert_table(const void *addrs, unsigned addrlen,
                              unsigned count) {
  (void)addrs;
  (void)addrlen;
  (void)count;
}

/* ----- the rank's clock ----- */
#define TRIPS 16u
#define MAX_RANKS 20u

static int64_t g_shift;
static uint64_t g_frozen; /* what the clock reads when not 0 */
static uint64_t g_read[2 * TRIPS];
static unsigned int g_reads;
static bool g_noting;
static bool g_stored_early;

static uint64_t now_ns(void) {
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int shifted_clock(clockid_t id, struct timespec *ts);
#define clock_gettime shifted_clock
#include "../../libs/src/core/utils/diag.c"
#undef clock_gettime

static int shifted_clock(clockid_t id, struct timespec *ts) {
  (void)id;
  const uint64_t at =
      g_frozen != 0 ? g_frozen : (uint64_t)((int64_t)now_ns() + g_shift);
  ts->tv_sec = (time_t)(at / 1000000000ull);
  ts->tv_nsec = (long)(at % 1000000000ull);
  if (g_noting) {
    if (g_reads < 2 * TRIPS) {
      g_read[g_reads] = at;
    }
    g_reads++;
    g_stored_early |= arts_cluster_clock_of(at) != at;
  }
  return 0;
}

#include "../../libs/src/core/transport/bootstrap.c"
#include "../../libs/src/core/transport/socket.c"

static int g_failed;

#define FAIL(...)                                                              \
  do {                                                                         \
    fprintf(stdout, "FAIL mesh_clock: ");                                      \
    fprintf(stdout, __VA_ARGS__);                                              \
    fputc('\n', stdout);                                                       \
    g_failed++;                                                                \
  } while (0)

static void sleep_ms(long ms) {
  struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
  while (nanosleep(&t, &t) != 0 && errno == EINTR) {
  }
}

/* ----- the ranks ----- */

/* A run: rank 0's connection to rank r is root[r], and far[r] is r's. */
struct run_s {
  unsigned int n;
  int root[MAX_RANKS];
  int far[MAX_RANKS];
  int64_t shift[MAX_RANKS];
  uint64_t budget_ms; /* a rank's startup deadline, from its own start */
  bool one_clock;
  bool frame_first;
};

struct child_s {
  pid_t pid;
  int err;
};

/* What a rank says of its measurement, in memory it shares with the test. */
struct said_s {
  unsigned int reads;
  bool stored_early;
  bool same; /* its two clocks read the same, held still */
  uint64_t shortest;
  int64_t ahead;
};
static struct said_s *g_said;

static bool loopback_pair(int *near, int *far) {
  int l = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof(a);
  if (l < 0 || bind(l, (struct sockaddr *)&a, sizeof(a)) != 0 ||
      listen(l, 1) != 0 || getsockname(l, (struct sockaddr *)&a, &len) != 0) {
    return false;
  }
  *near = socket(AF_INET, SOCK_STREAM, 0);
  if (*near < 0 || connect(*near, (struct sockaddr *)&a, sizeof(a)) != 0) {
    return false;
  }
  *far = accept(l, NULL, NULL);
  close(l);
  const int one = 1;
  return *far >= 0 &&
         setsockopt(*near, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == 0 &&
         setsockopt(*far, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == 0;
}

static void drop(int *fd) {
  if (*fd >= 0) {
    close(*fd);
    *fd = -1;
  }
}

static void run_open(struct run_s *run, unsigned int n) {
  memset(run, 0, sizeof(*run));
  run->n = n;
  run->budget_ms = 10000u;
  for (unsigned int r = 0; r < MAX_RANKS; r++) {
    run->root[r] = run->far[r] = -1;
  }
  for (unsigned int r = 1; r < n; r++) {
    if (!loopback_pair(&run->root[r], &run->far[r])) {
      printf("FAIL mesh_clock: a loopback pair: %s\n", strerror(errno));
      exit(1);
    }
    run->shift[r] = ((r & 1u) != 0 ? -1 : 1) * (int64_t)r * 1234567890123ll;
  }
  run->shift[0] = 77000000000000ll;
  memset(g_said, 0, MAX_RANKS * sizeof(*g_said));
}

static void run_close(struct run_s *run) {
  for (unsigned int r = 1; r < run->n; r++) {
    drop(&run->root[r]);
    drop(&run->far[r]);
  }
}

/* Rank `self` of the run in a process of its own, which takes its end of every
 * connection from this one: it exits 0 once it has measured. */
static struct child_s rank_start(struct run_s *run, unsigned int self) {
  int p[2];
  if (pipe(p) != 0) {
    perror("pipe");
    exit(1);
  }
  fflush(NULL);
  struct child_s c = {.pid = fork(), .err = p[0]};
  /* A pid that is not a child's is never signalled. */
  if (c.pid < 0) {
    perror("fork");
    exit(1);
  }
  if (c.pid != 0) {
    close(p[1]);
    if (self == 0) {
      for (unsigned int r = 1; r < run->n; r++) {
        drop(&run->root[r]);
      }
    } else {
      drop(&run->far[self]);
    }
    return c;
  }
  close(p[0]);
  dup2(p[1], STDERR_FILENO);
  const struct rlimit no_core = {0, 0};
  (void)setrlimit(RLIMIT_CORE, &no_core);
  static struct arts_config_table_s rows[MAX_RANKS];
  static struct arts_config_s cfg;
  static char names[MAX_RANKS][12];
  for (unsigned int i = 0; i < run->n; i++) {
    snprintf(names[i], sizeof(names[i]), "h%u", i);
    rows[i].rank = i;
    rows[i].ip_address = names[i];
    rows[i].port = 25000;
  }
  cfg.table_length = run->n;
  cfg.nodes = run->n;
  cfg.my_rank = self;
  cfg.table = rows;
  arts_transport_set_config(&cfg);
  arts_global_rank_id = self;
  arts_global_rank_count = run->n;
  arts_socket_fd = (int *)calloc(run->n, sizeof(int));
  for (unsigned int r = 0; r < run->n; r++) {
    arts_socket_fd[r] = -1;
    if (self == 0) {
      arts_socket_fd[r] = run->root[r];
      drop(&run->far[r]);
    } else {
      drop(&run->root[r]);
      if (r == self) {
        arts_socket_fd[0] = run->far[r];
      } else {
        drop(&run->far[r]);
      }
    }
  }
  if (self != 0) {
    arts_socket_fd[self] = -1;
  }
  g_shift = run->shift[self];
  g_startup_deadline_ns = now_ns() + run->budget_ms * 1000000ull;
  if (run->frame_first) {
    (void)arts_net_exchange_addresses((struct arts_net_run_s){0});
  }
  g_noting = true;
  arts_mesh_measure_clock(run->one_clock);
  g_noting = false;
  struct said_s *say = &g_said[self];
  say->reads = g_reads;
  say->stored_early = g_stored_early;
  say->shortest = UINT64_MAX;
  for (unsigned int i = 0; i + 1 < g_reads && i < 2 * TRIPS; i += 2) {
    if (g_read[i + 1] - g_read[i] < say->shortest) {
      say->shortest = g_read[i + 1] - g_read[i];
    }
  }
  g_frozen = now_ns() + 99000000000000ull;
  say->ahead = (int64_t)(arts_get_time_stamp() - arts_get_cluster_time_stamp());
  say->same = arts_get_time_stamp() == arts_get_cluster_time_stamp();
  _exit(0);
}

struct end_s {
  int status;
  uint64_t ended_ns;
  char text[8192];
};

static void rank_wait(struct child_s c, struct end_s *e) {
  const uint64_t until = now_ns() + 15000000000ull;
  e->status = -1;
  while (now_ns() < until) {
    int st;
    if (waitpid(c.pid, &st, WNOHANG) == c.pid) {
      e->status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
      break;
    }
    sleep_ms(1);
  }
  e->ended_ns = now_ns();
  if (e->status < 0) {
    kill(c.pid, SIGKILL);
    int st;
    waitpid(c.pid, &st, 0);
    e->status = 999;
  }
  ssize_t n = read(c.err, e->text, sizeof(e->text) - 1);
  e->text[n > 0 ? n : 0] = '\0';
  close(c.err);
}

static void expect_measured(const char *name, const struct run_s *run,
                            unsigned int r, struct child_s c) {
  struct end_s e;
  rank_wait(c, &e);
  if (e.status != 0) {
    FAIL("%s: rank %u ended %d\n%s", name, r, e.status, e.text);
    return;
  }
  if (r == 0) {
    if (!g_said[0].same) {
      FAIL("%s: rank 0's two clocks differ", name);
    }
    return;
  }
  const struct said_s *s = &g_said[r];
  const int64_t want = run->one_clock ? 0 : run->shift[r] - run->shift[0];
  const int64_t off = s->ahead - want;
  const uint64_t half = run->one_clock ? 0 : (s->shortest + 1) / 2;
  if (s->reads != 2 * TRIPS) {
    FAIL("%s: rank %u read its clock %u times, not twice a trip", name, r,
         s->reads);
  }
  if ((uint64_t)(off < 0 ? -off : off) > half) {
    FAIL("%s: rank %u is %" PRId64 " ns from the true distance, and half its "
         "shortest trip is %" PRIu64 " ns",
         name, r, off, half);
  }
  if (s->stored_early) {
    FAIL("%s: rank %u's cluster clock moved before its last trip ended", name,
         r);
  }
}

static void expect_line(const char *name, struct child_s c, uint64_t from,
                        double lo_ms, double hi_ms, const char *line) {
  struct end_s e;
  rank_wait(c, &e);
  const double ms = (double)(e.ended_ns - from) / 1e6;
  if (e.status != 145 || ms < lo_ms || ms > hi_ms ||
      strstr(e.text, line) == NULL) {
    FAIL("%s: ended %d after %.0f ms, without \"%s\"\n%s", name, e.status, ms,
         line, e.text);
  }
}

/* ----- the far ends this test drives ----- */
static bool read_full(int fd, void *buf, size_t n) {
  size_t have = 0;
  while (have < n) {
    ssize_t r = recv(fd, (uint8_t *)buf + have, n - have, 0);
    if (r <= 0) {
      return false;
    }
    have += (size_t)r;
  }
  return true;
}

static bool write_full(int fd, const void *buf, size_t n) {
  return send(fd, buf, n, MSG_NOSIGNAL) == (ssize_t)n;
}

/* `trips` round trips as the rank behind `fd`, from trip `first` on. */
static bool ask(int fd, unsigned int first, unsigned int trips) {
  for (unsigned int i = first; i < first + trips; i++) {
    const uint8_t number = (uint8_t)i;
    uint64_t b;
    if (!write_full(fd, &number, 1) || !read_full(fd, &b, sizeof(b))) {
      return false;
    }
  }
  return true;
}

static bool take_ask(int fd, unsigned int trip) {
  uint8_t number;
  return read_full(fd, &number, 1) && number == trip;
}

/* ----- the cases ----- */
static void case_difference(void) {
  struct run_s run;
  run_open(&run, MAX_RANKS);
  struct child_s c[MAX_RANKS];
  for (unsigned int r = 0; r < run.n; r++) {
    c[r] = rank_start(&run, r);
  }
  for (unsigned int r = 0; r < run.n; r++) {
    expect_measured("DIFFERENCE", &run, r, c[r]);
  }
  run_close(&run);
}

static void case_one_clock(void) {
  struct run_s run;
  run_open(&run, 4);
  run.one_clock = true;
  struct child_s c[4];
  for (unsigned int r = 0; r < run.n; r++) {
    run.shift[r] = 5000000000ll;
  }
  for (unsigned int r = 0; r < run.n; r++) {
    c[r] = rank_start(&run, r);
  }
  for (unsigned int r = 0; r < run.n; r++) {
    expect_measured("ONE_CLOCK", &run, r, c[r]);
  }
  run_close(&run);
}

#ifndef NDEBUG
static void case_one_clock_lie(void) {
  struct run_s run;
  run_open(&run, 2);
  run.one_clock = true;
  struct child_s root = rank_start(&run, 0);
  struct child_s c = rank_start(&run, 1);
  struct end_s e;
  rank_wait(c, &e);
  if (e.status != 128 + SIGABRT) {
    FAIL("ONE_CLOCK_LIE: rank 1 ended %d\n%s", e.status, e.text);
  }
  rank_wait(root, &e);
  run_close(&run);
}
#endif

/* This test is rank 0 to rank 1's 16 trips.  With `hold` it keeps each but
 * the sixth for 20 ms; with `split` it sends each answer in two parts. */
static void drive_root(const char *name, bool hold, bool split) {
  struct run_s run;
  run_open(&run, 2);
  struct child_s c = rank_start(&run, 1);
  for (unsigned int i = 0; i < TRIPS; i++) {
    if (!take_ask(run.root[1], i)) {
      FAIL("%s: trip %u's request", name, i);
      break;
    }
    const bool held = hold && i != 5;
    if (held && (i & 1u) != 0) {
      sleep_ms(20);
    }
    const uint64_t b = (uint64_t)((int64_t)now_ns() + run.shift[0]);
    if (held && (i & 1u) == 0) {
      sleep_ms(20);
    }
    bool sent;
    if (split) {
      sent = write_full(run.root[1], &b, 3);
      sleep_ms(1);
      sent = sent && write_full(run.root[1], (const uint8_t *)&b + 3, 5);
    } else {
      sent = write_full(run.root[1], &b, sizeof(b));
    }
    if (!sent) {
      FAIL("%s: trip %u's answer", name, i);
      break;
    }
  }
  expect_measured(name, &run, 1, c);
  run_close(&run);
}

static void case_behind_frame(void) {
  struct run_s run;
  run_open(&run, 3);
  run.frame_first = true;
  struct child_s root = rank_start(&run, 0);
  struct child_s two;
  struct {
    uint8_t frame[offsetof(struct arts_net_addr_frame_s, addr) + BLOB];
    uint8_t first;
  } out;
  struct arts_net_addr_frame_s f;
  memset(&f, 0, sizeof(f));
  f.rank = 1;
  f.len = BLOB;
  memset(f.addr, 0x41, BLOB);
  memcpy(out.frame, &f, sizeof(out.frame));
  out.first = 0;
  uint64_t b;
  if (!write_full(run.far[1], &out, sizeof(out))) {
    FAIL("BEHIND_FRAME: rank 1's frame and request");
  }
  sleep_ms(100);
  /* Rank 2 has no connection to rank 1, so the test is it too. */
  f.rank = 2;
  memset(f.addr, 0x42, BLOB);
  if (!write_full(run.far[2], &f, sizeof(out.frame)) ||
      !read_full(run.far[1], out.frame, sizeof(out.frame)) ||
      !read_full(run.far[2], out.frame, sizeof(out.frame)) ||
      !read_full(run.far[1], &b, sizeof(b)) || !ask(run.far[1], 1, TRIPS - 1)) {
    FAIL("BEHIND_FRAME: the trips of rank 1");
  }
  run.frame_first = false;
  two = rank_start(&run, 2);
  expect_measured("BEHIND_FRAME", &run, 2, two);
  expect_measured("BEHIND_FRAME", &run, 0, root);
  run_close(&run);
}

static void case_rank_stalls(void) {
  struct run_s run;
  run_open(&run, MAX_RANKS);
  run.budget_ms = 2000u;
  const uint64_t from = now_ns();
  struct child_s root = rank_start(&run, 0);
  struct child_s c[MAX_RANKS];
  for (unsigned int r = 2; r < run.n; r++) {
    c[r] = rank_start(&run, r);
  }
  if (!ask(run.far[1], 0, 3)) {
    FAIL("RANK_STALLS: rank 1's three trips");
  }
  for (unsigned int r = 2; r < run.n; r++) {
    expect_measured("RANK_STALLS", &run, r, c[r]);
  }
  expect_line("RANK_STALLS", root, from, 1900.0, 2700.0,
              "ARTS_MESH_FAILED rank=0 host=h0 phase=exchange missing=1 "
              "missing_hosts=h1 more=0\n");
  run_close(&run);
}

static void case_rank_gone(void) {
  struct run_s run;
  run_open(&run, 3);
  struct child_s root = rank_start(&run, 0);
  if (!ask(run.far[1], 0, 3)) {
    FAIL("RANK_GONE: rank 1's three trips");
  }
  const uint64_t from = now_ns();
  drop(&run.far[1]);
  expect_line("RANK_GONE", root, from, 0.0, 500.0,
              "ARTS_MESH_FAILED rank=0 host=h0 phase=hangup missing=1 "
              "missing_hosts=h1 more=0\n");
  run_close(&run);
}

static void case_done_closes(void) {
  struct run_s run;
  run_open(&run, 3);
  struct child_s root = rank_start(&run, 0);
  if (!ask(run.far[1], 0, TRIPS)) {
    FAIL("DONE_CLOSES: rank 1's trips");
  }
  drop(&run.far[1]);
  sleep_ms(200);
  if (!ask(run.far[2], 0, TRIPS)) {
    FAIL("DONE_CLOSES: rank 2's trips");
  }
  expect_measured("DONE_CLOSES", &run, 0, root);
  run_close(&run);
}

static void case_root_fails(const char *name, bool gone) {
  struct run_s run;
  run_open(&run, 2);
  run.budget_ms = 1000u;
  uint64_t from = now_ns();
  struct child_s c = rank_start(&run, 1);
  for (unsigned int i = 0; i < 3; i++) {
    const uint64_t b = (uint64_t)((int64_t)now_ns() + run.shift[0]);
    if (!take_ask(run.root[1], i) || !write_full(run.root[1], &b, sizeof(b))) {
      FAIL("%s: trip %u", name, i);
    }
  }
  if (gone) {
    from = now_ns();
    drop(&run.root[1]);
    expect_line(name, c, from, 0.0, 500.0,
                "ARTS_MESH_FAILED rank=1 host=h1 phase=hangup missing=0 "
                "missing_hosts=h0 more=0\n");
  } else {
    expect_line(name, c, from, 900.0, 1500.0,
                "ARTS_MESH_FAILED rank=1 host=h1 phase=exchange missing=0 "
                "missing_hosts=h0 more=0\n");
  }
  run_close(&run);
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  g_said = (struct said_s *)mmap(NULL, MAX_RANKS * sizeof(*g_said),
                                 PROT_READ | PROT_WRITE,
                                 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (g_said == MAP_FAILED) {
    perror("FAIL mesh_clock: mmap");
    return 1;
  }
  case_difference();
  case_one_clock();
#ifndef NDEBUG
  case_one_clock_lie();
#endif
  drive_root("SHORTEST", true, false);
  drive_root("SPLIT", false, true);
  case_behind_frame();
  case_rank_stalls();
  case_rank_gone();
  case_done_closes();
  case_root_fails("ROOT_STALLS", false);
  case_root_fails("ROOT_GONE", true);
  if (g_failed) {
    printf("FAIL mesh_clock: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("PASS mesh_clock\n");
  return 0;
}
