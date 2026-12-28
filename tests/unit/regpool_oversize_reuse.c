/* SPDX-License-Identifier: Apache-2.0
 *
 * Retired oversize mappings: which request takes one, and which of them the
 * pool gives back.
 *
 *   claim   the shortest retired mapping that covers a request with at most a
 *           quarter to spare and an alignment at least as strict; among equal
 *           lengths one on the caller's node;
 *   order   every eviction takes the longest retired first;
 *   bound   the oversize mappings, live and retired, never pass the most the
 *           live ones have held together plus an eighth of it: a new mapping
 *           gives back what it must, a free gives nothing back, and a claim
 *           of a longer mapping counts by the mapping's length;
 *   model   drawn sequences of allocations and frees against a model that
 *           says, after every step, which mappings are live and which retired;
 *   held    while a teardown is in flight its range still counts: a request
 *           that would pass the bound waits for it and gives back nothing
 *           more, goes on as soon as it has room or a mapping that serves it is
 *           freed, and takes a mapping retired meanwhile; a mapping that
 *           cannot be made is counted nowhere;
 *   kept    a range whose registration does not close stays mapped and counts
 *           as neither live nor retired;
 *   race    of two requests for one retired mapping exactly one takes it;
 *   threads the books and the bound while several threads allocate and free.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Set when the pool puts the thread that owns it to sleep; the pool's lock is
 * held, so whoever takes that lock after seeing it finds the thread asleep. */
static _Thread_local _Atomic(bool) *t_parked;
static int observed_wait(pthread_cond_t *cv, pthread_mutex_t *lock) {
  if (t_parked != NULL)
    atomic_store_explicit(t_parked, true, memory_order_release);
  return pthread_cond_wait(cv, lock);
}
#define pthread_cond_wait(cv, lock) observed_wait(cv, lock)

#include "regpool_counted.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define ROOMY ((size_t)64 << 30)

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_oversize_reuse: ");                                 \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

static void start(int nodes, uint64_t set) {
  regpool_sim_declare(nodes, REGPOOL_SIM_FREE);
  for (int n = 0; n < nodes; n++)
    regpool_sim_set_node_free(n, ROOMY);
  regpool_sim_set_thread_node(0);
  pool_counts_reset();
  arts_regpool_set_topology((unsigned)nodes, 0, set, NULL);
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, (unsigned)nodes)) {
    printf("FAIL regpool_oversize_reuse: init\n");
    exit(1);
  }
}

/* An oversize mapping's allocation, whatever its length. */
static void *take_aligned(size_t len, size_t align, int node) {
  void *p = regpool_alloc_direct(len, align, node);
  if (p == NULL) {
    printf("FAIL regpool_oversize_reuse: allocation of %zu\n", len);
    exit(1);
  }
  return p;
}
static void *take(size_t len) { return take_aligned(len, 64, 0); }

/* The bytes of oversize mappings the pool has mapped. */
static size_t mapped(void) { return (size_t)pool_mapped() - SLAB_BYTES; }

/* The most the oversize mappings may hold, live and retired. */
static size_t cap_of(size_t peak) { return peak + peak / 8; }

typedef enum { GONE, LIVE, RETIRED } state_t;

/* The table entry of the oversize mapping at `p`, and its state. */
static regpool_slab_t *entry_of(const void *p, state_t *st) {
  regpool_slab_t *hit = NULL;
  *st = GONE;
  pthread_mutex_lock(&g_lock);
  size_t n = atomic_load_explicit(&g_slab_count, memory_order_relaxed);
  for (size_t i = 0; i < n; i++) {
    unsigned s = arts_regpool_entry_state(
        atomic_load_explicit(&g_slab_word[i], memory_order_relaxed));
    if (s != REGPOOL_SLOT_FREE && g_slabs[i].is_direct &&
        g_slabs[i].mr.base == p) {
      hit = &g_slabs[i];
      *st = s == REGPOOL_SLOT_LIVE ? LIVE : RETIRED;
    }
  }
  pthread_mutex_unlock(&g_lock);
  return hit;
}

static state_t state_of(const void *p) {
  state_t st;
  (void)entry_of(p, &st);
  return st;
}

/* With no request in flight the pool's sums are the table's. */
static void check_books(const char *at) {
  size_t live = 0, retired = 0;
  pthread_mutex_lock(&g_lock);
  size_t n = atomic_load_explicit(&g_slab_count, memory_order_relaxed);
  for (size_t i = 0; i < n; i++) {
    const regpool_slab_t *s = &g_slabs[i];
    unsigned st = arts_regpool_entry_state(
        atomic_load_explicit(&g_slab_word[i], memory_order_relaxed));
    if (st == REGPOOL_SLOT_FREE || !s->is_direct)
      continue;
    if (st == REGPOOL_SLOT_LIVE)
      live += s->mr.len;
    else if (!s->mr_kept)
      retired += s->mr.len;
  }
  CHECK(live == g_direct_live && retired == g_direct_retired &&
            g_direct_tearing == 0 && g_evicting == 0,
        "%s: books live %zu retired %zu tearing %zu, table live %zu retired "
        "%zu",
        at, g_direct_live, g_direct_retired, g_direct_tearing, live, retired);
  CHECK(g_direct_live <= g_direct_peak, "%s: live above its peak", at);
  pthread_mutex_unlock(&g_lock);
}

static regpool_slab_t *claim(size_t len, size_t align, int node) {
  pthread_mutex_lock(&g_lock);
  regpool_slab_t *s = regpool_claim_retired_locked(len, align, node);
  pthread_mutex_unlock(&g_lock);
  return s;
}

/* Allocate `count` mappings while all are live, then free them in order. */
static void retire(void **p, const size_t *len, int count) {
  for (int i = 0; i < count; i++)
    p[i] = take(len[i]);
  for (int i = 0; i < count; i++)
    arts_regpool_free(p[i]);
}

static void claims(void) {
  start(1, 1);
  void *p[3];
  const size_t len[3] = {24 * MIB, 20 * MIB, 22 * MIB};
  retire(p, len, 3);

  CHECK(claim(26 * MIB, 2 * MIB, 0) == NULL, "a shorter mapping was claimed");
  void *a = take(18 * MIB);
  CHECK(a == p[1], "the shortest mapping that fits was not taken");
  CHECK(arts_regpool_lookup(a)->len == 20 * MIB,
        "a claim changed the mapping's length");
  void *b = take(18 * MIB);
  CHECK(b == p[2], "the next shortest was not taken");
  CHECK(claim(18 * MIB, 2 * MIB, 0) == NULL,
        "a mapping more than a quarter longer was claimed");
  regpool_slab_t *c = claim(20 * MIB, 2 * MIB, 0);
  CHECK(c != NULL && c->mr.base == p[0], "24 serves 20");
  check_books("claims");
  arts_regpool_free(a);
  arts_regpool_free(b);
  arts_regpool_free(p[0]);

  /* Exactly a quarter to spare. */
  (void)regpool_evict_retired(SIZE_MAX);
  void *q = take(20 * MIB);
  arts_regpool_free(q);
  c = claim(16 * MIB, 2 * MIB, 0);
  CHECK(c != NULL && c->mr.base == q, "a quarter to spare is within the fit");
  arts_regpool_free(q);
  (void)regpool_evict_retired(SIZE_MAX);
  q = take(22 * MIB);
  arts_regpool_free(q);
  CHECK(claim(16 * MIB, 2 * MIB, 0) == NULL,
        "more than a quarter to spare was claimed");

  /* Alignment: the mapping's own, whatever its address happens to be. */
  CHECK(claim(22 * MIB, 4 * MIB, 0) == NULL,
        "a less aligned mapping was claimed");
  (void)regpool_evict_retired(SIZE_MAX);
  void *w = take_aligned(24 * MIB, 8 * MIB, 0);
  arts_regpool_free(w);
  c = claim(24 * MIB, 4 * MIB, 0);
  CHECK(c != NULL && c->mr.base == w, "a stricter alignment serves a looser");
  arts_regpool_free(w);
  arts_regpool_cleanup();
}

static void node_preference(void) {
  start(2, 0x1);
  void *on0 = take(20 * MIB);
  regpool_sim_set_node_free(0, ARTS_REGPOOL_NODE_HEADROOM);
  void *on1 = take(20 * MIB);
  regpool_sim_set_node_free(0, ROOMY);
  void *shorter = take(18 * MIB);
  CHECK(arts_regpool_lookup(on0)->numa_node == 0 &&
            arts_regpool_lookup(on1)->numa_node == 1,
        "setup: the mappings are not on nodes 0 and 1");
  arts_regpool_free(on0);
  arts_regpool_free(on1);
  regpool_slab_t *s = claim(20 * MIB, 2 * MIB, 1);
  CHECK(s != NULL && s->mr.base == on1, "node 1's mapping for node 1");
  arts_regpool_free(on1);
  s = claim(20 * MIB, 2 * MIB, 0);
  CHECK(s != NULL && s->mr.base == on0, "node 0's mapping for node 0");
  arts_regpool_free(on0);
  arts_regpool_free(shorter);
  CHECK(state_of(shorter) == RETIRED, "setup: the shorter one is retired");
  s = claim(18 * MIB, 2 * MIB, 1);
  CHECK(s != NULL && s->mr.base == shorter,
        "the shorter mapping comes before the caller's node");
  arts_regpool_free(shorter);
  arts_regpool_cleanup();
}

static void order(void) {
  start(1, 1);
  void *a = take(20 * MIB), *b = take(20 * MIB), *c = take(20 * MIB),
       *d = take(20 * MIB);
  arts_regpool_free(b);
  arts_regpool_free(c);
  arts_regpool_free(a);
  CHECK(regpool_evict_retired(1) == 20 * MIB && state_of(b) == GONE &&
            state_of(c) == RETIRED && state_of(a) == RETIRED,
        "the longest retired was not given back first");
  pthread_mutex_lock(&g_lock);
  size_t gave = regpool_evict_retired_locked(1);
  pthread_mutex_unlock(&g_lock);
  CHECK(gave == 20 * MIB && state_of(c) == GONE && state_of(a) == RETIRED,
        "under the lock the longest retired was not given back first");
  /* Claimed and freed again, a mapping is the newest. */
  arts_regpool_free(d);
  regpool_slab_t *s = claim(20 * MIB, 2 * MIB, 0);
  CHECK(s != NULL, "setup: nothing claimed");
  void *again = s->mr.base;
  void *other = again == a ? d : a;
  arts_regpool_free(again);
  CHECK(regpool_evict_retired(1) == 20 * MIB && state_of(other) == GONE &&
            state_of(again) == RETIRED,
        "a mapping retired again kept its old age");
  check_books("order");
  arts_regpool_cleanup();
}

static void bound(void) {
  /* A free gives nothing back, and the same requests find their mappings. */
  start(1, 1);
  void *a = take(20 * MIB), *b = take(24 * MIB);
  arts_regpool_free(a);
  arts_regpool_free(b);
  CHECK(mapped() == 44 * MIB, "a free gave a mapping back");
  void *a2 = take(20 * MIB), *b2 = take(24 * MIB);
  CHECK(a2 == a && b2 == b && mapped() == 44 * MIB,
        "the same requests again were not served by the same mappings");
  arts_regpool_free(a2);
  arts_regpool_free(b2);
  check_books("bound");
  arts_regpool_cleanup();

  /* As many as make room, longest retired first, and no more. */
  static const struct {
    size_t want;
    int gone;
  } room[] = {{12 * MIB, 0}, {52 * MIB, 1}, {56 * MIB, 2}};
  for (unsigned k = 0; k < sizeof room / sizeof room[0]; k++) {
    start(1, 1);
    void *p[3];
    const size_t len[3] = {40 * MIB, 40 * MIB, 20 * MIB};
    retire(p, len, 3);
    void *n = take(room[k].want);
    for (int i = 0; i < 3; i++)
      CHECK((state_of(p[i]) == GONE) == (i < room[k].gone),
            "a request of %zu MiB: mapping %d in age", room[k].want / MIB, i);
    arts_regpool_free(n);
    check_books("room");
    arts_regpool_cleanup();
  }
}

/* The eighth above the peak: what a new mapping leaves retired may reach it
 * and not pass it. */
static void eighth(void) {
  start(1, 1);
  void *big = take(64 * MIB);
  arts_regpool_free(big);
  void *a = take(8 * MIB);
  CHECK(state_of(big) == RETIRED && mapped() == cap_of(64 * MIB),
        "a retired mapping inside the eighth was given back");
  void *b = take(2 * MIB);
  CHECK(state_of(big) == GONE && mapped() == 10 * MIB,
        "a retired mapping beyond the eighth was kept");
  arts_regpool_free(a);
  arts_regpool_free(b);
  check_books("eighth");
  arts_regpool_cleanup();
}

/* A claim of a longer mapping raises the peak by what it holds, not by what
 * was asked, and the bound follows that peak. */
static void claim_peak(void) {
  start(1, 1);
  void *x = take(20 * MIB);
  arts_regpool_free(x);
  void *y = take(200 * MIB);
  void *x2 = take(18 * MIB);
  CHECK(x2 == x, "setup: the retired mapping was not claimed");
  CHECK(g_direct_peak == 220 * MIB, "after the claim the peak is %zu MiB",
        g_direct_peak / MIB);
  arts_regpool_free(y);
  void *z = take(26 * MIB);
  CHECK(state_of(y) == RETIRED && mapped() == 246 * MIB,
        "a mapping inside the bound of the claimed peak was given back");
  arts_regpool_free(x2);
  arts_regpool_free(z);
  check_books("claim peak");
  arts_regpool_cleanup();
}

/* ---- the model ----------------------------------------------------------- */
#define MAX_ITEMS 128
#define MAX_LIVE 10
#define STEPS 1500

typedef struct {
  void *p;
  size_t len;
} item_t;

typedef struct {
  item_t live[MAX_ITEMS], ret[MAX_ITEMS]; /* ret: longest retired first */
  int nlive, nret;
  size_t live_bytes, ret_bytes, peak;
} model_t;

static void model_drop_retired(model_t *m, int i) {
  m->ret_bytes -= m->ret[i].len;
  memmove(&m->ret[i], &m->ret[i + 1],
          (size_t)(m->nret - i - 1) * sizeof(m->ret[0]));
  m->nret--;
}

static void model_live(model_t *m, void *p, size_t len) {
  m->live[m->nlive++] = (item_t){p, len};
  m->live_bytes += len;
  if (m->live_bytes > m->peak)
    m->peak = m->live_bytes;
}

static void model_alloc(model_t *m, size_t want) {
  size_t best = 0;
  for (int i = 0; i < m->nret; i++) {
    size_t l = m->ret[i].len;
    if (l >= want && l - want <= want / 4 && (best == 0 || l < best))
      best = l;
  }
  void *p = take(want);
  if (best != 0) {
    int i = 0;
    while (i < m->nret && m->ret[i].p != p)
      i++;
    CHECK(i < m->nret && m->ret[i].len == best,
          "a request of %zu MiB did not take a retired mapping of %zu",
          want / MIB, best / MIB);
    if (i < m->nret)
      model_drop_retired(m, i);
    model_live(m, p, best);
    return;
  }
  size_t peak = m->live_bytes + want > m->peak ? m->live_bytes + want : m->peak;
  while (m->nret > 0 && m->live_bytes + want + m->ret_bytes > cap_of(peak))
    model_drop_retired(m, 0);
  model_live(m, p, want);
}

static void model_free(model_t *m, int i) {
  item_t it = m->live[i];
  arts_regpool_free(it.p);
  m->live[i] = m->live[--m->nlive];
  m->live_bytes -= it.len;
  m->ret[m->nret++] = it;
  m->ret_bytes += it.len;
}

static void model_compare(const model_t *m, int step) {
  for (int i = 0; i < m->nlive; i++)
    CHECK(state_of(m->live[i].p) == LIVE &&
              arts_regpool_lookup(m->live[i].p)->len == m->live[i].len,
          "step %d: a live mapping is not", step);
  for (int i = 0; i < m->nret; i++)
    CHECK(state_of(m->ret[i].p) == RETIRED,
          "step %d: a mapping of %zu MiB, %d in age, is not retired", step,
          m->ret[i].len / MIB, i);
  CHECK(mapped() == m->live_bytes + m->ret_bytes,
        "step %d: %zu MiB mapped, the model has %zu live and %zu retired", step,
        mapped() / MIB, m->live_bytes / MIB, m->ret_bytes / MIB);
  CHECK(mapped() <= cap_of(m->peak), "step %d: the bound is passed", step);
  check_books("model");
}

static void model(unsigned seed) {
  start(1, 1);
  static model_t m;
  memset(&m, 0, sizeof m);
  unsigned r = seed;
  for (int step = 0; step < STEPS && !g_failed; step++) {
    bool alloc = m.nlive == 0 || (m.nlive < MAX_LIVE && rand_r(&r) % 2 == 0);
    if (alloc)
      model_alloc(&m, (size_t)(1 + rand_r(&r) % 8) * 2 * MIB);
    else
      model_free(&m, (int)(rand_r(&r) % (unsigned)m.nlive));
    model_compare(&m, step);
  }
  while (m.nlive > 0)
    model_free(&m, 0);
  model_compare(&m, STEPS);
  arts_regpool_cleanup();
}

/* ---- a registration that closes when the test says, or not at all -------- */
typedef struct {
  struct fid_mr mr; /* first: a fid is the address of its held_mr_t */
  sem_t in_close, go;
} held_mr_t;

static int held_close(struct fid *fid) {
  held_mr_t *h = (held_mr_t *)fid;
  sem_post(&h->in_close);
  while (sem_wait(&h->go) != 0 && errno == EINTR)
    ;
  return 0;
}
static int busy_close(struct fid *fid) {
  (void)fid;
  return -FI_EBUSY;
}
static struct fi_ops g_held_ops = {.size = sizeof(struct fi_ops),
                                   .close = held_close};
static struct fi_ops g_busy_ops = {.size = sizeof(struct fi_ops),
                                   .close = busy_close};
static struct fid_mr g_busy_mr = {.fid = {.ops = &g_busy_ops}};
static held_mr_t g_held[2] = {{.mr = {.fid = {.ops = &g_held_ops}}},
                              {.mr = {.fid = {.ops = &g_held_ops}}}};

static void set_mr(const void *p, struct fid_mr *mr) {
  state_t st;
  regpool_slab_t *s = entry_of(p, &st);
  CHECK(s != NULL, "setup: no mapping to give a registration");
  if (s != NULL) {
    pthread_mutex_lock(&g_lock);
    s->mr.mr = mr;
    pthread_mutex_unlock(&g_lock);
  }
}

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
static bool done_within(_Atomic(bool) *flag, unsigned ms) {
  uint64_t end = now_ms() + ms;
  while (!atomic_load_explicit(flag, memory_order_acquire)) {
    if (now_ms() >= end)
      return false;
    usleep(1000);
  }
  return true;
}

/* A request of `len` bytes, or with none one eviction of a mapping. */
typedef struct {
  size_t len;
  void *p;
  _Atomic(bool) parked, done;
} job_t;

static void *run_job(void *arg) {
  job_t *j = arg;
  t_parked = &j->parked;
  if (j->len != 0)
    j->p = take(j->len);
  else
    (void)regpool_evict_retired(1);
  atomic_store_explicit(&j->done, true, memory_order_release);
  return NULL;
}

static void hold(const void *p, int which) {
  sem_init(&g_held[which].in_close, 0, 0);
  sem_init(&g_held[which].go, 0, 0);
  set_mr(p, &g_held[which].mr);
}

/* Whether the job sleeps in the pool; false when it ends without having. */
static bool parks(job_t *j) {
  uint64_t end = now_ms() + 30000;
  while (!atomic_load_explicit(&j->parked, memory_order_acquire)) {
    if (atomic_load_explicit(&j->done, memory_order_acquire))
      return false;
    if (now_ms() >= end) {
      printf("FAIL regpool_oversize_reuse: stuck\n");
      exit(1);
    }
    usleep(1000);
  }
  return true;
}

static void wait_in_close(int which) {
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += 30;
  if (sem_timedwait(&g_held[which].in_close, &until) != 0) {
    printf("FAIL regpool_oversize_reuse: no teardown began\n");
    exit(1);
  }
}

static void finish_job(pthread_t t, job_t *j) {
  if (!done_within(&j->done, 30000)) {
    printf("FAIL regpool_oversize_reuse: stuck\n");
    exit(1);
  }
  pthread_join(t, NULL);
}

/* While one request tears a mapping down, a second that would pass the bound
 * waits for it and gives back nothing more: live and retired are within the
 * bound without the range on its way out. */
static void held(void) {
  start(1, 1);
  void *x = take(8 * MIB), *y = take(4 * MIB);
  arts_regpool_free(x);
  arts_regpool_free(y);
  hold(x, 0);
  job_t first = {.len = 40 * MIB}, second = {.len = 8 * MIB};
  pthread_t t1, t2;
  pthread_create(&t1, NULL, run_job, &first);
  wait_in_close(0);
  pthread_create(&t2, NULL, run_job, &second);
  CHECK(parks(&second),
        "a mapping was made while one that had to go was still mapped");
  CHECK(state_of(y) == RETIRED,
        "a mapping was given back for bytes already on their way out");
  sem_post(&g_held[0].go);
  finish_job(t1, &first);
  finish_job(t2, &second);
  CHECK(state_of(y) == RETIRED, "a mapping within the bound was given back");
  check_books("held");
  arts_regpool_free(first.p);
  arts_regpool_free(second.p);
  arts_regpool_cleanup();
}

/* A waiting request goes on as soon as it has room, whatever other teardowns
 * are still in flight. */
static void woken(void) {
  start(1, 1);
  void *x = take(40 * MIB), *z = take(8 * MIB);
  arts_regpool_free(x);
  arts_regpool_free(z);
  hold(x, 0);
  hold(z, 1);
  job_t ex = {.len = 0}, ez = {.len = 0}, w = {.len = 24 * MIB};
  pthread_t tx, tz, tw;
  pthread_create(&tx, NULL, run_job, &ex);
  wait_in_close(0);
  pthread_create(&tz, NULL, run_job, &ez);
  wait_in_close(1);
  pthread_create(&tw, NULL, run_job, &w);
  CHECK(parks(&w), "setup: the request did not wait");
  sem_post(&g_held[0].go);
  CHECK(done_within(&w.done, 30000),
        "a request with room slept until the last teardown ended");
  sem_post(&g_held[1].go);
  finish_job(tw, &w);
  finish_job(tx, &ex);
  finish_job(tz, &ez);
  check_books("woken");
  arts_regpool_free(w.p);
  arts_regpool_cleanup();
}

/* A request that dropped the lock takes a mapping that was retired meanwhile
 * rather than make one. */
static void looked_again(void) {
  start(1, 1);
  void *x = take(8 * MIB), *y = take(12 * MIB);
  arts_regpool_free(x);
  hold(x, 0);
  job_t r = {.len = 12 * MIB};
  pthread_t t;
  pthread_create(&t, NULL, run_job, &r);
  wait_in_close(0);
  arts_regpool_free(y);
  sem_post(&g_held[0].go);
  finish_job(t, &r);
  CHECK(r.p == y && mapped() == 12 * MIB,
        "a mapping was made beside one that serves the request");
  check_books("looked again");
  arts_regpool_free(r.p);
  arts_regpool_cleanup();
}

/* A free during a teardown wakes a waiting request, which looks again and
 * takes the freed mapping without waiting for the teardown. */
static void freed_to_a_sleeper(void) {
  start(1, 1);
  void *x = take(40 * MIB), *y = take(24 * MIB);
  arts_regpool_free(x);
  hold(x, 0);
  job_t ex = {.len = 0}, w = {.len = 24 * MIB};
  pthread_t tx, tw;
  pthread_create(&tx, NULL, run_job, &ex);
  wait_in_close(0);
  pthread_create(&tw, NULL, run_job, &w);
  CHECK(parks(&w), "setup: the request did not wait");
  arts_regpool_free(y);
  CHECK(done_within(&w.done, 30000),
        "a request slept past a mapping that serves it");
  sem_post(&g_held[0].go);
  finish_job(tw, &w);
  finish_job(tx, &ex);
  CHECK(w.p == y, "the freed mapping was not taken");
  check_books("freed to a sleeper");
  arts_regpool_free(w.p);
  arts_regpool_cleanup();
}

/* A request no mapping can be made for leaves no live bytes behind. */
static void unmappable(void) {
  start(1, 1);
  void *a = take(8 * MIB);
  CHECK(regpool_alloc_direct(SIZE_MAX / 4, 64, 0) == NULL,
        "setup: a quarter of the address space was mapped");
  check_books("unmappable");
  arts_regpool_free(a);
  arts_regpool_cleanup();
}

static void kept(void) {
  /* At an eviction. */
  start(1, 1);
  unsigned char *x = take(8 * MIB);
  set_mr(x, &g_busy_mr);
  arts_regpool_free(x);
  CHECK(regpool_evict_retired(SIZE_MAX) == 0, "bytes given back");
  CHECK(state_of(x) == GONE && mapped() == 8 * MIB && g_direct_retired == 0 &&
            g_direct_live == 0,
        "a range that did not close: state %d, mapped %zu, retired %zu",
        (int)state_of(x), mapped(), g_direct_retired);
  x[0] = 1;
  x[8 * MIB - 1] = 1;
  void *y = take(8 * MIB);
  CHECK(y != x, "a forgotten range was claimed");
  arts_regpool_free(y);
  check_books("kept at eviction");
  arts_regpool_cleanup();

  /* At an unregistration, of a retired mapping and of a live one. */
  start(1, 1);
  void *r = take(8 * MIB);
  void *l = take(10 * MIB);
  arts_regpool_free(r);
  set_mr(r, &g_busy_mr);
  set_mr(l, &g_busy_mr);
  CHECK(!arts_regpool_unregister(), "a refused close went unreported");
  CHECK(g_direct_retired == 0 && g_direct_live == 10 * MIB,
        "kept: live %zu retired %zu", g_direct_live, g_direct_retired);
  check_books("kept at unregister");
  CHECK(claim(8 * MIB, 2 * MIB, 0) == NULL, "a kept mapping was claimed");
  CHECK(regpool_evict_retired(SIZE_MAX) == 0, "a kept mapping was evicted");
  arts_regpool_free(l);
  CHECK(claim(10 * MIB, 2 * MIB, 0) == NULL, "a kept mapping was claimed");
  CHECK(g_direct_retired == 0 && g_direct_live == 0,
        "kept and freed: live %zu retired %zu", g_direct_live,
        g_direct_retired);
  check_books("kept and freed");
  arts_regpool_cleanup();
}

static pthread_barrier_t g_barrier;

static void *racer(void *arg) {
  void **out = arg;
  pthread_barrier_wait(&g_barrier);
  *out = take(8 * MIB);
  return NULL;
}

static void race(void) {
  start(1, 1);
  for (int round = 0; round < 100 && !g_failed; round++) {
    (void)regpool_evict_retired(SIZE_MAX);
    void *x = take(8 * MIB);
    arts_regpool_free(x);
    pthread_barrier_init(&g_barrier, NULL, 2);
    pthread_t t[2];
    void *got[2] = {NULL, NULL};
    for (int i = 0; i < 2; i++)
      pthread_create(&t[i], NULL, racer, &got[i]);
    for (int i = 0; i < 2; i++)
      pthread_join(t[i], NULL);
    pthread_barrier_destroy(&g_barrier);
    CHECK(got[0] != got[1] && (got[0] == x || got[1] == x),
          "round %d: the retired mapping went to %s", round,
          got[0] == got[1] ? "both" : "neither");
    check_books("race");
    arts_regpool_free(got[0]);
    arts_regpool_free(got[1]);
  }
  arts_regpool_cleanup();
}

#define THREADS 4
#define THREAD_STEPS 600
#define THREAD_BLOCKS 4

static _Atomic(bool) g_stop;
static _Atomic(bool) g_torn;

static void *churn(void *arg) {
  unsigned r = (unsigned)(uintptr_t)arg;
  uint64_t *blk[THREAD_BLOCKS] = {NULL};
  size_t words[THREAD_BLOCKS] = {0};
  for (int step = 0; step < THREAD_STEPS; step++) {
    int i = (int)(rand_r(&r) % THREAD_BLOCKS);
    uint64_t tag = (uint64_t)(uintptr_t)arg << 32 | (unsigned)i;
    if (blk[i] == NULL) {
      size_t len = (size_t)(1 + rand_r(&r) % 6) * 2 * MIB;
      blk[i] = take(len);
      words[i] = len / sizeof(uint64_t);
      blk[i][0] = tag;
      blk[i][words[i] - 1] = tag;
    } else {
      if (blk[i][0] != tag || blk[i][words[i] - 1] != tag)
        atomic_store_explicit(&g_torn, true, memory_order_relaxed);
      arts_regpool_free(blk[i]);
      blk[i] = NULL;
    }
  }
  for (int i = 0; i < THREAD_BLOCKS; i++)
    if (blk[i] != NULL)
      arts_regpool_free(blk[i]);
  return NULL;
}

/* What is mapped and published never passes the bound. */
static void *observer(void *arg) {
  bool *passed = arg;
  while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
    pthread_mutex_lock(&g_lock);
    if (mapped() > cap_of(g_direct_peak))
      *passed = true;
    pthread_mutex_unlock(&g_lock);
    usleep(100);
  }
  return NULL;
}

static void threads(void) {
  start(1, 1);
  pthread_t t[THREADS], o;
  bool passed = false;
  pthread_create(&o, NULL, observer, &passed);
  for (int i = 0; i < THREADS; i++)
    pthread_create(&t[i], NULL, churn, (void *)(uintptr_t)(i + 1));
  for (int i = 0; i < THREADS; i++)
    pthread_join(t[i], NULL);
  atomic_store_explicit(&g_stop, true, memory_order_relaxed);
  pthread_join(o, NULL);
  CHECK(!atomic_load_explicit(&g_torn, memory_order_relaxed),
        "two requests held one mapping");
  CHECK(!passed, "the mapped total passed the bound");
  check_books("threads");
  arts_regpool_cleanup();
}

int main(void) {
  claims();
  node_preference();
  order();
  bound();
  eighth();
  claim_peak();
  model(1);
  model(2);
  held();
  woken();
  looked_again();
  freed_to_a_sleeper();
  unmappable();
  kept();
  race();
  threads();
  if (g_failed)
    return 1;
  printf("PASS regpool_oversize_reuse\n");
  return 0;
}
