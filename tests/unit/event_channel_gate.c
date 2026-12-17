/* SPDX-License-Identifier: Apache-2.0
 *
 * event_channel_gate — the channel event's arrival-queue gate
 * (event_channel.c) driven without a runtime.
 *
 * The unit includes the gate and supplies its hooks.  The pop of the gate's
 * arrival queue is interposed, so the log of popped nodes is the holder's pop
 * order, which is the arrival order; the delivery and the answer-none hooks
 * record (dependence or try, satisfaction or none) plainly, in the holder's
 * decision order, so ThreadSanitizer judges whether the count's RMWs hand
 * the role from one holder to the next.  A free is free(); the fuzz sites are
 * this file's own stalls.  Every case ends by replaying the sequential channel
 * over the pop log and requiring the recorded outcomes and the waiting side
 * to equal it.
 *
 *  (a) A producer stopped inside its push's link window, behind and in front
 *      of a counted operation of each kind: the holder decides nothing until
 *      it is released, then the outcomes follow exchange order.
 *  (b) A dependence whose delivery runs a satisfy, a dependence or a try on
 *      the same channel inline: the nested add never takes the role, and the
 *      nested operation is decided before the outer call returns.
 *  (c) Satisfies, dependences and tries from several threads, with widened
 *      windows at the three fuzz sites and some dependences nesting an
 *      operation: each producer's operations are popped in its own order,
 *      every recorded outcome is the sequential channel's, and every
 *      operation is answered once or left waiting.
 *  (d) At rest after a case the count is zero, the arrival queue is empty and
 *      the waiting side holds exactly the remainder.
 *  (e) A count spent on the node ahead of its own: a dependence held before
 *      its count, then a dependence, a satisfy and a try whose counts decide
 *      the nodes ahead of them; the try is answered when the held producer
 *      counts.
 *  (f) The same shape on the data side: a held satisfy, a satisfy, then a
 *      dependence; no delivery until the held producer counts.
 *  (g) The holder that delivered a token is held before its subtraction; the
 *      receiver's unset and test, from another thread, are counted into that
 *      tenure and the test takes the token.
 *  (h) A semaphore of three permits driven by acquire/release and try/release
 *      threads: no more than three are held at once and three satisfactions
 *      wait at the end.
 *  (i) A count spent on another producer's node, with a nested satisfy of the
 *      delivery left on the arrival queue at a tenure's end and decided by the
 *      next one; there is never more than one holder.
 *  (j) The rest check sees each state no run leaves: a count, a node behind
 *      the stub, a waiting side of two kinds, a waiting try.
 */

#include "arts/event.h"
#include "arts/system/threads.h"
#include "arts/utils/mpsc.h"
#include "arts/utils/stdatomic_compat.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NTHREADS 4
#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_THREAD__) || __has_feature(thread_sanitizer)
#define STORM_OPS 20000
#define SEM_ITERS 3000
#else
#define STORM_OPS 100000
#define SEM_ITERS 20000
#endif
#define NESTED_TID NTHREADS /* the pseudo-producer of nested operations */
#define STALL_CHECK_MS 100
#define NONE_ANSWER UINT64_MAX
#define LOG_CAP ((size_t)NTHREADS * STORM_OPS * 2 + 1024)

static int failed;

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL event_channel_gate: " __VA_ARGS__);                         \
      printf("\n");                                                            \
      failed = 1;                                                              \
    }                                                                          \
  } while (0)

/* ---- the gate's hooks ---------------------------------------------------- */

struct pop_entry {
  uint64_t id;
  uint8_t op;
};
struct record {
  uint64_t dep;  /* the dependence or try decided */
  uint64_t data; /* the satisfaction it took, or NONE_ANSWER */
};

static void event_signal_one(struct arts_event_dep_s *dep, arts_guid_t data);
static void event_answer_none(struct arts_event_dep_s *try_node);
static void unit_fuzz(int site);
static void pop_log_append(arts_lf_link_t *n);
static inline void event_node_free(arts_lf_link_t *node) { free(node); }
#define EVENT_CHANNEL_FUZZ(site) unit_fuzz(site)

static arts_lf_link_t *gate_pop_logged(arts_mpsc_t *q) {
  arts_lf_link_t *n = arts_mpsc_pop(q);
  if (n != NULL) {
    pop_log_append(n);
  }
  return n;
}
#define arts_mpsc_pop(q) gate_pop_logged(q)
#include "event_channel.c"
#undef arts_mpsc_pop

/* A node's identity: its producer and that producer's sequence, carried in
 * `target`; a dependence's `slot` says which operation its delivery issues on
 * the same channel (ARTS_CHANNEL_NONE: none). */
#define ID(tid, seq) (((uint64_t)(tid) << 32) | (uint32_t)(seq))
#define ID_TID(id) ((uint32_t)((id) >> 32))
#define ID_SEQ(id) ((uint32_t)(id))

static struct arts_event_s ch;

/* Written only by the thread that holds the role (plainly), read by the
 * driver once that thread's tenure has handed over or the threads are joined.
 */
static struct pop_entry *pop_log;
static size_t pop_n;
static struct record *records;
static size_t rec_n;
static uint32_t nested_issued;
static uint32_t nested_state;

/* What a thread outside the role may observe of it. */
static _Atomic(uint64_t) delivered;
static _Atomic(int) hooks_active;
static _Atomic(int) hooks_max_depth;

/* The semaphore case's mailboxes: a delivery or an answer wakes the thread
 * that issued the dependence or try. */
static bool sem_mode;
static struct {
  _Atomic(int) flag;
  _Atomic(uint64_t) result;
} mailbox[NTHREADS];

static void *xmalloc(size_t n) {
  void *p = calloc(1, n);
  if (!p) {
    printf("FAIL event_channel_gate: out of memory\n");
    exit(1);
  }
  return p;
}

static struct arts_event_dep_s *node_new(uint8_t op, uint64_t id,
                                         uint32_t nested) {
  struct arts_event_dep_s *n = xmalloc(sizeof(*n));
  n->kind = ARTS_GUID_EDT;
  n->op = op;
  n->target = (arts_guid_t)id;
  n->slot = nested;
  return n;
}

static void produce(uint8_t op, uint64_t id, uint32_t nested) {
  channel_produce(&ch, node_new(op, id, nested));
}

static void pop_log_append(arts_lf_link_t *n) {
  const struct arts_event_dep_s *d = (const struct arts_event_dep_s *)n;
  if (pop_n >= LOG_CAP) {
    printf("FAIL event_channel_gate: pop log overflow\n");
    exit(1);
  }
  pop_log[pop_n].id = (uint64_t)d->target;
  pop_log[pop_n].op = d->op;
  pop_n++;
}

static void record_append(uint64_t dep, uint64_t data) {
  if (rec_n >= LOG_CAP) {
    printf("FAIL event_channel_gate: record log overflow\n");
    exit(1);
  }
  records[rec_n].dep = dep;
  records[rec_n].data = data;
  rec_n++;
  atomic_fetch_add_explicit(&delivered, 1u, memory_order_relaxed);
}

static void hook_enter(void) {
  int d = atomic_fetch_add_explicit(&hooks_active, 1, memory_order_relaxed) + 1;
  CHECK(d == 1, "a decision ran inside another decision's hook (depth %d)", d);
  int m = atomic_load_explicit(&hooks_max_depth, memory_order_relaxed);
  if (d > m) {
    atomic_store_explicit(&hooks_max_depth, d, memory_order_relaxed);
  }
}

static void hook_leave(void) {
  atomic_fetch_sub_explicit(&hooks_active, 1, memory_order_relaxed);
}

static void mailbox_wake(uint64_t dep_id, uint64_t result) {
  if (sem_mode) {
    uint32_t t = ID_TID(dep_id);
    atomic_store_explicit(&mailbox[t].result, result, memory_order_relaxed);
    atomic_store_explicit(&mailbox[t].flag, 1, memory_order_release);
  }
}

static void event_signal_one(struct arts_event_dep_s *dep, arts_guid_t data) {
  hook_enter();
  uint64_t p = (uint64_t)dep->target;
  record_append(p, (uint64_t)data);
  if (dep->op == ARTS_CHANNEL_DEPEND && dep->slot != ARTS_CHANNEL_NONE) {
    produce((uint8_t)dep->slot, ID(NESTED_TID, nested_issued++), 0);
    nested_state =
        (uint32_t)atomic_load_explicit(&ch.channel.state, memory_order_relaxed);
  }
  mailbox_wake(p, (uint64_t)data);
  event_node_free(&dep->link);
  hook_leave();
}

static void event_answer_none(struct arts_event_dep_s *try_node) {
  hook_enter();
  uint64_t p = (uint64_t)try_node->target;
  record_append(p, NONE_ANSWER);
  mailbox_wake(p, NONE_ANSWER);
  hook_leave();
}

/* ---- fuzz sites ---------------------------------------------------------- */

struct stall {
  _Atomic(int) hit;
  _Atomic(int) release;
};

static _Thread_local struct stall *tl_stall; /* stop once at tl_stall_site */
static _Thread_local int tl_stall_site = -1;
static _Thread_local uint64_t tl_rng; /* widen windows when non-zero */

static uint32_t rnd(uint64_t *s) {
  *s ^= *s << 13;
  *s ^= *s >> 7;
  *s ^= *s << 17;
  return (uint32_t)*s;
}

static void unit_fuzz(int site) {
  if (tl_stall != NULL && site == tl_stall_site) {
    struct stall *s = tl_stall;
    tl_stall = NULL;
    atomic_store_explicit(&s->hit, 1, memory_order_release);
    while (!atomic_load_explicit(&s->release, memory_order_acquire)) {
      arts_runtime_idle_pause();
    }
    return;
  }
  if (tl_rng != 0 && rnd(&tl_rng) % 10u == 0u) {
    for (uint32_t i = 1u << (rnd(&tl_rng) % 11u); i > 0; i--) {
      arts_runtime_idle_pause();
    }
  }
}

/* ---- helpers ------------------------------------------------------------- */

static void sleep_ms(long ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

static void channel_reset(void) {
  atomic_init(&ch.channel.state, 0u);
  arts_mpsc_init(&ch.channel.ops);
  ch.channel.waiting_head = NULL;
  ch.channel.waiting_tail = NULL;
  pop_n = 0;
  rec_n = 0;
  nested_issued = 0;
  nested_state = 0;
  atomic_store_explicit(&delivered, 0u, memory_order_relaxed);
  atomic_store_explicit(&hooks_active, 0, memory_order_relaxed);
  atomic_store_explicit(&hooks_max_depth, 0, memory_order_relaxed);
}

/* One operation issued from its own thread, optionally stopped once at a
 * fuzz site of its produce. */
struct job {
  uint8_t op;
  uint64_t id;
  uint32_t nested;
  int site; /* -1: no stall */
  struct stall st;
  _Atomic(int) done;
  pthread_t th;
};

static void *job_main(void *arg) {
  struct job *j = arg;
  if (j->site >= 0) {
    tl_stall = &j->st;
    tl_stall_site = j->site;
  }
  produce(j->op, j->id, j->nested);
  atomic_store_explicit(&j->done, 1, memory_order_release);
  return NULL;
}

static void job_start(struct job *j, uint8_t op, uint64_t id, uint32_t nested,
                      int site) {
  j->op = op;
  j->id = id;
  j->nested = nested;
  j->site = site;
  atomic_store_explicit(&j->st.hit, 0, memory_order_relaxed);
  atomic_store_explicit(&j->st.release, 0, memory_order_relaxed);
  atomic_store_explicit(&j->done, 0, memory_order_relaxed);
  pthread_create(&j->th, NULL, job_main, j);
}

static void job_wait_hit(struct job *j) {
  while (!atomic_load_explicit(&j->st.hit, memory_order_acquire)) {
    arts_runtime_idle_pause();
  }
}

static void job_release(struct job *j) {
  atomic_store_explicit(&j->st.release, 1, memory_order_release);
}

static bool job_done(struct job *j) {
  return atomic_load_explicit(&j->done, memory_order_acquire) != 0;
}

static void job_join(struct job *j) { pthread_join(j->th, NULL); }

/* A job run to completion: its own thread, no stall. */
static void run_alone(uint8_t op, uint64_t id) {
  struct job j;
  job_start(&j, op, id, ARTS_CHANNEL_NONE, -1);
  job_join(&j);
}

static uint64_t waiting_len(void) {
  uint64_t n = 0;
  for (arts_lf_link_t *l = ch.channel.waiting_head; l != NULL;
       l = atomic_load_explicit(&l->next, memory_order_relaxed)) {
    n++;
  }
  return n;
}

static uint64_t ops_len(void) {
  uint64_t n = 0;
  arts_lf_link_t *chain = arts_mpsc_drain_remaining(&ch.channel.ops);
  while (chain != NULL) {
    arts_lf_link_t *next =
        atomic_load_explicit(&chain->next, memory_order_relaxed);
    free(chain);
    chain = next;
    n++;
  }
  return n;
}

static void waiting_free(void) {
  arts_lf_link_t *l = ch.channel.waiting_head;
  while (l != NULL) {
    arts_lf_link_t *next = atomic_load_explicit(&l->next, memory_order_relaxed);
    free(l);
    l = next;
  }
  ch.channel.waiting_head = NULL;
  ch.channel.waiting_tail = NULL;
}

/* The sequential channel in arrival order: the pop log replayed against one
 * waiting side.  Its outcomes and its remainder must be the gate's. */
static void replay_check(const char *what) {
  struct pop_entry *wait = xmalloc((pop_n + 1) * sizeof(*wait));
  struct record *want = xmalloc((pop_n + 1) * sizeof(*want));
  size_t wh = 0, wt = 0, nw = 0;
  uint64_t deliveries = 0, nones = 0;
  for (size_t i = 0; i < pop_n; i++) {
    const struct pop_entry n = pop_log[i];
    bool sat_waits = wt > wh && wait[wh].op == ARTS_CHANNEL_SATISFY;
    bool dep_waits = wt > wh && wait[wh].op == ARTS_CHANNEL_DEPEND;
    if (n.op == ARTS_CHANNEL_SATISFY) {
      if (dep_waits) {
        want[nw].dep = wait[wh++].id;
        want[nw++].data = n.id;
        deliveries++;
      } else {
        wait[wt++] = n;
      }
    } else if (sat_waits) {
      want[nw].dep = n.id;
      want[nw++].data = wait[wh++].id;
      deliveries++;
    } else if (n.op == ARTS_CHANNEL_DEPEND) {
      wait[wt++] = n;
    } else {
      want[nw].dep = n.id;
      want[nw++].data = NONE_ANSWER;
      nones++;
    }
  }
  CHECK(rec_n == nw,
        "%s: %zu outcomes recorded, the sequential channel gives %zu", what,
        rec_n, nw);
  for (size_t i = 0; i < rec_n && i < nw; i++) {
    if (records[i].dep != want[i].dep || records[i].data != want[i].data) {
      CHECK(false,
            "%s: outcome %zu is %" PRIx64 "<-%" PRIx64 ", expected %" PRIx64
            "<-%" PRIx64,
            what, i, records[i].dep, records[i].data, want[i].dep,
            want[i].data);
      break;
    }
  }
  size_t left = wt - wh;
  CHECK(2 * deliveries + nones + left == pop_n,
        "%s: an operation was neither answered nor left waiting", what);
  const arts_lf_link_t *l = ch.channel.waiting_head;
  size_t i = wh;
  for (; l != NULL && i < wt; i++) {
    const struct arts_event_dep_s *d = (const struct arts_event_dep_s *)l;
    CHECK((uint64_t)d->target == wait[i].id && d->op == wait[i].op,
          "%s: waiting side entry %zu differs from the sequential channel",
          what, i - wh);
    l = atomic_load_explicit(&l->next, memory_order_relaxed);
  }
  CHECK(l == NULL && i == wt,
        "%s: the waiting side holds %" PRIu64
        " nodes, the sequential channel %zu",
        what, waiting_len(), left);
  free(wait);
  free(want);
}

/* (d): the case's end, at rest: replayed, nothing counted, nothing queued,
 * the waiting side exactly the remainder; frees what is left. */
static void check_rest(const char *what, uint64_t want_waiting) {
  replay_check(what);
  CHECK(atomic_load_explicit(&ch.channel.state, memory_order_relaxed) == 0u,
        "%s: the count rests at %" PRIu64, what,
        atomic_load_explicit(&ch.channel.state, memory_order_relaxed));
  CHECK(channel_quiescent(&ch), "%s: the channel does not rest", what);
  uint64_t w = waiting_len();
  CHECK(want_waiting == UINT64_MAX || w == want_waiting,
        "%s: %" PRIu64 " nodes wait, expected %" PRIu64, what, w, want_waiting);
  uint64_t q = ops_len();
  CHECK(q == 0, "%s: %" PRIu64 " nodes left on the arrival queue", what, q);
  waiting_free();
}

static const uint8_t kinds[3] = {ARTS_CHANNEL_SATISFY, ARTS_CHANNEL_DEPEND,
                                 ARTS_CHANNEL_TRY};
static const char *const kind_name[3] = {"satisfy", "dependence", "try"};

/* ---- (a) a producer inside its link window ------------------------------- */

static void case_window_one(int oi, int xi, bool front) {
  char what[96];
  snprintf(what, sizeof(what), "(a) %s window %s a counted %s", kind_name[xi],
           front ? "in front of" : "behind", kind_name[oi]);
  channel_reset();
  /* A preloaded waiting side makes the counted operation's decision visible:
   * a dependence or try finds a satisfaction, a satisfy finds a dependence. */
  produce(oi == 0 ? ARTS_CHANNEL_DEPEND : ARTS_CHANNEL_SATISFY, ID(9, 0), 0);
  struct job x, o;
  uint64_t o_id = ID(1, 0), x_id = ID(2, 0);
  if (front) {
    /* X exchanges first: its node is behind the stub's unstored link. */
    job_start(&x, kinds[xi], x_id, ARTS_CHANNEL_NONE, EVENT_CHANNEL_FUZZ_LINK);
    job_wait_hit(&x);
    job_start(&o, kinds[oi], o_id, ARTS_CHANNEL_NONE, -1);
  } else {
    /* O is pushed and not yet counted; X exchanges behind it; O then counts
     * and its pop needs the link X has not stored. */
    job_start(&o, kinds[oi], o_id, ARTS_CHANNEL_NONE, EVENT_CHANNEL_FUZZ_COUNT);
    job_wait_hit(&o);
    job_start(&x, kinds[xi], x_id, ARTS_CHANNEL_NONE, EVENT_CHANNEL_FUZZ_LINK);
    job_wait_hit(&x);
    job_release(&o);
  }
  /* O's add is the first count after the preload: a non-zero count means O
   * holds the role, so the checks below see a stalled holder, and an O that
   * returned is what they report. */
  while (atomic_load_explicit(&ch.channel.state, memory_order_relaxed) == 0u &&
         !job_done(&o)) {
    arts_runtime_idle_pause();
  }
  sleep_ms(STALL_CHECK_MS);
  CHECK(!job_done(&o),
        "%s: the counting operation returned while a producer "
        "was in its link window",
        what);
  CHECK(atomic_load_explicit(&delivered, memory_order_relaxed) == 0,
        "%s: an outcome was decided while a link was unstored", what);
  job_release(&x);
  job_join(&x);
  job_join(&o);
  CHECK(pop_n == 3, "%s: %zu nodes decided after the release", what, pop_n);
  if (pop_n == 3) {
    uint64_t first = front ? x_id : o_id, second = front ? o_id : x_id;
    CHECK(pop_log[1].id == first && pop_log[2].id == second,
          "%s: decided out of exchange order", what);
  }
  /* The remainder is whatever the sequential channel leaves, which the
   * replay compares. */
  check_rest(what, UINT64_MAX);
}

static void case_window(void) {
  for (int oi = 0; oi < 3; oi++) {
    for (int xi = 0; xi < 3; xi++) {
      case_window_one(oi, xi, false);
      case_window_one(oi, xi, true);
    }
  }
}

/* ---- (b) an operation issued from a delivery ----------------------------- */

static void case_nested(void) {
  for (int ni = 0; ni < 3; ni++) {
    for (uint32_t pre = 1; pre <= 2; pre++) {
      char what[96];
      snprintf(what, sizeof(what), "(b) nested %s over %u waiting",
               kind_name[ni], pre);
      channel_reset();
      for (uint32_t s = 0; s < pre; s++) {
        produce(ARTS_CHANNEL_SATISFY, ID(1, s), 0);
      }
      produce(ARTS_CHANNEL_DEPEND, ID(0, 0), kinds[ni]);
      CHECK(atomic_load_explicit(&hooks_max_depth, memory_order_relaxed) == 1,
            "%s: the hook's depth reached %d", what,
            atomic_load_explicit(&hooks_max_depth, memory_order_relaxed));
      CHECK(nested_issued == 1 && nested_state == 2,
            "%s: the nested add saw count %u (it must find the tenure's)", what,
            nested_state);
      /* Decided before the outer call returned: the dependence's delivery,
       * then the nested operation (a delivery, an answer or a waiter). */
      size_t decided;
      uint64_t left;
      if (ni == 0) {
        decided = 1;
        left = pre;
      } else if (ni == 1) {
        decided = pre == 2 ? 2 : 1;
        left = pre == 2 ? 0 : 1;
      } else {
        decided = 2;
        left = 0;
      }
      CHECK(rec_n == decided,
            "%s: %zu outcomes when the outer call returned, expected %zu", what,
            rec_n, decided);
      CHECK(pop_n == (size_t)pre + 2, "%s: %zu nodes decided", what, pop_n);
      check_rest(what, left);
    }
  }
}

/* ---- (c) a storm --------------------------------------------------------- */

static uint32_t issued[NTHREADS];

static void *storm_thread(void *arg) {
  int t = (int)(intptr_t)arg;
  tl_rng = 0x9E3779B97F4A7C15ull * (uint64_t)(t + 1);
  uint64_t rs = 0xD1B54A32D192ED03ull * (uint64_t)(t + 1);
  for (int i = 0; i < STORM_OPS; i++) {
    uint32_t r = rnd(&rs) % 10u;
    uint8_t op = r < 4 ? ARTS_CHANNEL_SATISFY
                       : (r < 7 ? ARTS_CHANNEL_DEPEND : ARTS_CHANNEL_TRY);
    uint32_t nested = ARTS_CHANNEL_NONE;
    if (op == ARTS_CHANNEL_DEPEND && rnd(&rs) % 16u == 0u) {
      nested = kinds[rnd(&rs) % 3u];
    }
    produce(op, ID(t, issued[t]++), nested);
  }
  return NULL;
}

/* Each producer's operations are popped in its own order, from 0. */
static void check_producer_order(const char *what, int producers) {
  uint32_t next[NTHREADS + 1];
  memset(next, 0, sizeof(next));
  for (size_t i = 0; i < pop_n; i++) {
    uint32_t t = ID_TID(pop_log[i].id);
    if (t > (uint32_t)producers) {
      continue;
    }
    CHECK(ID_SEQ(pop_log[i].id) == next[t],
          "%s: producer %u's operation %u popped, expected %u", what, t,
          ID_SEQ(pop_log[i].id), next[t]);
    next[t] = ID_SEQ(pop_log[i].id) + 1;
    if (failed) {
      return;
    }
  }
}

static void case_storm(void) {
  channel_reset();
  memset(issued, 0, sizeof(issued));
  pthread_t th[NTHREADS];
  for (int t = 0; t < NTHREADS; t++) {
    pthread_create(&th[t], NULL, storm_thread, (void *)(intptr_t)t);
  }
  for (int t = 0; t < NTHREADS; t++) {
    pthread_join(th[t], NULL);
  }
  uint64_t total = nested_issued;
  for (int t = 0; t < NTHREADS; t++) {
    total += issued[t];
  }
  CHECK(pop_n == total, "(c) %zu nodes popped of %" PRIu64 " issued", pop_n,
        total);
  check_producer_order("(c) storm", NESTED_TID);
  uint64_t rec = rec_n, waiting = waiting_len();
  check_rest("(c) storm", waiting);
  printf("(c) %d threads: %" PRIu64 " operations (%u nested), %" PRIu64
         " outcomes, %" PRIu64 " waiting\n",
         NTHREADS, total, nested_issued, rec, waiting);
}

/* ---- (d) rest states of scripted sequences ------------------------------- */

static void case_rest(void) {
  channel_reset();
  produce(ARTS_CHANNEL_SATISFY, ID(0, 0), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(0, 1), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(0, 2), 0);
  check_rest("(d) three satisfies", 3);

  channel_reset();
  produce(ARTS_CHANNEL_DEPEND, ID(0, 0), 0);
  produce(ARTS_CHANNEL_DEPEND, ID(0, 1), 0);
  produce(ARTS_CHANNEL_TRY, ID(0, 2), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(1, 0), 0);
  check_rest("(d) two dependences, a try, a satisfy", 1);

  channel_reset();
  produce(ARTS_CHANNEL_SATISFY, ID(1, 0), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(1, 1), 0);
  produce(ARTS_CHANNEL_DEPEND, ID(0, 0), ARTS_CHANNEL_DEPEND);
  produce(ARTS_CHANNEL_TRY, ID(0, 1), 0);
  produce(ARTS_CHANNEL_TRY, ID(0, 2), 0);
  check_rest("(d) a dependence nesting a dependence, two tries", 0);

  channel_reset();
  produce(ARTS_CHANNEL_SATISFY, ID(1, 0), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(1, 1), 0);
  produce(ARTS_CHANNEL_SATISFY, ID(1, 2), 0);
  produce(ARTS_CHANNEL_DEPEND, ID(0, 0), ARTS_CHANNEL_SATISFY);
  produce(ARTS_CHANNEL_DEPEND, ID(0, 1), ARTS_CHANNEL_TRY);
  check_rest("(d) dependences nesting a satisfy and a try", 1);
}

/* ---- (e) a count spent on the node ahead of its own ---------------------- */

static void case_ahead_deps(void) {
  const char *what = "(e) counts spent ahead";
  channel_reset();
  produce(ARTS_CHANNEL_SATISFY, ID(1, 0), 0); /* S1, decided */
  struct job d;
  job_start(&d, ARTS_CHANNEL_DEPEND, ID(0, 0), ARTS_CHANNEL_NONE,
            EVENT_CHANNEL_FUZZ_COUNT);
  job_wait_hit(&d);                           /* D pushed, not counted */
  produce(ARTS_CHANNEL_DEPEND, ID(2, 0), 0);  /* D' counts: decides D */
  produce(ARTS_CHANNEL_SATISFY, ID(1, 1), 0); /* S2 counts: decides D' */
  produce(ARTS_CHANNEL_TRY, ID(3, 0), 0);     /* T counts: decides S2 */
  sleep_ms(STALL_CHECK_MS);
  CHECK(rec_n == 2 && records[0].dep == ID(0, 0) &&
            records[0].data == ID(1, 0) && records[1].dep == ID(2, 0) &&
            records[1].data == ID(1, 1),
        "%s: D<-S1 and D'<-S2 are not the two outcomes (%zu recorded)", what,
        rec_n);
  CHECK(atomic_load_explicit(&ch.channel.state, memory_order_relaxed) == 0u,
        "%s: the count is not 0 with D held", what);
  CHECK(!channel_quiescent(&ch), "%s: T's node is not on the arrival queue",
        what);
  job_release(&d);
  job_join(&d);
  CHECK(rec_n == 3 && records[2].dep == ID(3, 0) &&
            records[2].data == NONE_ANSWER,
        "%s: T is not answered none once D counts", what);
  check_rest(what, 0);
}

/* ---- (f) the data side's mirror ------------------------------------------ */

static void case_ahead_sats(void) {
  const char *what = "(f) counts spent ahead, data side";
  channel_reset();
  struct job a;
  job_start(&a, ARTS_CHANNEL_SATISFY, ID(1, 0), ARTS_CHANNEL_NONE,
            EVENT_CHANNEL_FUZZ_COUNT);
  job_wait_hit(&a);                           /* S_a pushed, not counted */
  produce(ARTS_CHANNEL_SATISFY, ID(2, 0), 0); /* S_b counts: decides S_a */
  produce(ARTS_CHANNEL_DEPEND, ID(3, 0), 0);  /* X counts: decides S_b */
  sleep_ms(STALL_CHECK_MS);
  CHECK(rec_n == 0, "%s: %zu outcomes before S_a counts", what, rec_n);
  CHECK(waiting_len() == 2,
        "%s: the waiting side holds %" PRIu64 " satisfactions, expected 2",
        what, waiting_len());
  CHECK(!channel_quiescent(&ch), "%s: X's node is not on the arrival queue",
        what);
  job_release(&a);
  job_join(&a);
  CHECK(rec_n == 1 && records[0].dep == ID(3, 0) && records[0].data == ID(1, 0),
        "%s: X did not take S_a", what);
  produce(ARTS_CHANNEL_TRY, ID(4, 0), 0);
  CHECK(rec_n == 2 && records[1].dep == ID(4, 0) && records[1].data == ID(2, 0),
        "%s: T did not take S_b", what);
  check_rest(what, 0);
}

/* ---- (g) the hand-over window -------------------------------------------- */

static void case_release_window(void) {
  const char *what = "(g) unset and test in the holder's window";
  channel_reset();
  produce(ARTS_CHANNEL_SATISFY, ID(0, 0), 0); /* the token waits */
  struct job h;
  job_start(&h, ARTS_CHANNEL_DEPEND, ID(1, 0), ARTS_CHANNEL_NONE,
            EVENT_CHANNEL_FUZZ_RELEASE);
  job_wait_hit(&h); /* D delivered the token; the count is not subtracted */
  produce(ARTS_CHANNEL_SATISFY, ID(2, 0), 0); /* the receiver's unset */
  produce(ARTS_CHANNEL_TRY, ID(2, 1), 0);     /* its test */
  sleep_ms(STALL_CHECK_MS);
  CHECK(rec_n == 1, "%s: %zu outcomes before the holder leaves", what, rec_n);
  job_release(&h);
  job_join(&h);
  CHECK(rec_n == 2 && records[1].dep == ID(2, 1) && records[1].data == ID(2, 0),
        "%s: the test did not take the token", what);
  check_rest(what, 0);
}

/* ---- (h) a semaphore ----------------------------------------------------- */

#define PERMITS 3
static _Atomic(int) held, max_held;

static void take_permit(int tid, uint32_t *seq, bool try) {
  atomic_store_explicit(&mailbox[tid].flag, 0, memory_order_relaxed);
  produce(try ? ARTS_CHANNEL_TRY : ARTS_CHANNEL_DEPEND, ID(tid, (*seq)++), 0);
  while (!atomic_load_explicit(&mailbox[tid].flag, memory_order_acquire)) {
    arts_runtime_idle_pause();
  }
  if (atomic_load_explicit(&mailbox[tid].result, memory_order_relaxed) ==
      NONE_ANSWER) {
    return;
  }
  int h = atomic_fetch_add_explicit(&held, 1, memory_order_relaxed) + 1;
  int m = atomic_load_explicit(&max_held, memory_order_relaxed);
  while (h > m &&
         !atomic_compare_exchange_weak_explicit(
             &max_held, &m, h, memory_order_relaxed, memory_order_relaxed)) {
  }
  CHECK(h <= PERMITS, "(h) %d permits held of %d", h, PERMITS);
  atomic_fetch_sub_explicit(&held, 1, memory_order_relaxed);
  produce(ARTS_CHANNEL_SATISFY, ID(tid, (*seq)++), 0);
}

static void *sem_thread(void *arg) {
  int t = (int)(intptr_t)arg;
  uint32_t seq = 0;
  tl_rng = 0x9E3779B97F4A7C15ull * (uint64_t)(t + 1);
  for (int i = 0; i < SEM_ITERS; i++) {
    take_permit(t, &seq, t >= NTHREADS / 2);
  }
  return NULL;
}

static void case_semaphore(void) {
  channel_reset();
  sem_mode = true;
  atomic_store_explicit(&held, 0, memory_order_relaxed);
  atomic_store_explicit(&max_held, 0, memory_order_relaxed);
  for (uint32_t k = 0; k < PERMITS; k++) {
    produce(ARTS_CHANNEL_SATISFY, ID(NTHREADS + 1, k), 0);
  }
  pthread_t th[NTHREADS];
  for (int t = 0; t < NTHREADS; t++) {
    pthread_create(&th[t], NULL, sem_thread, (void *)(intptr_t)t);
  }
  for (int t = 0; t < NTHREADS; t++) {
    pthread_join(th[t], NULL);
  }
  sem_mode = false;
  CHECK(atomic_load_explicit(&held, memory_order_relaxed) == 0,
        "(h) permits still held");
  check_rest("(h) semaphore", PERMITS);
  printf("(h) semaphore: at most %d of %d permits held\n",
         atomic_load_explicit(&max_held, memory_order_relaxed), PERMITS);
}

/* ---- (i) a count spent on another producer's node ------------------------ */

static void case_other_node(void) {
  const char *what = "(i) a count spent on another producer's node";
  channel_reset();
  struct job da;
  job_start(&da, ARTS_CHANNEL_DEPEND, ID(1, 0), ARTS_CHANNEL_SATISFY,
            EVENT_CHANNEL_FUZZ_COUNT);
  job_wait_hit(&da); /* D_a pushed, not counted; its delivery nests S_n */
  run_alone(ARTS_CHANNEL_SATISFY, ID(2, 0)); /* S_b counts: decides D_a */
  CHECK(rec_n == 0 && waiting_len() == 1,
        "%s: S_b's tenure left %zu outcomes and %" PRIu64 " waiting", what,
        rec_n, waiting_len());
  run_alone(ARTS_CHANNEL_TRY, ID(3, 0)); /* T counts: S_b to D_a, then T */
  CHECK(rec_n == 2 && records[0].dep == ID(1, 0) &&
            records[0].data == ID(2, 0) && records[1].dep == ID(3, 0) &&
            records[1].data == NONE_ANSWER,
        "%s: expected D_a<-S_b then T none, %zu recorded", what, rec_n);
  CHECK(atomic_load_explicit(&ch.channel.state, memory_order_relaxed) == 0u &&
            !channel_quiescent(&ch),
        "%s: S_n is not left alone on the arrival queue", what);
  job_release(&da);
  job_join(&da);
  CHECK(atomic_load_explicit(&hooks_max_depth, memory_order_relaxed) == 1,
        "%s: two holders decided at once", what);
  check_rest(what, 1);
}

/* ---- (j) the rest check sees each state no run leaves -------------------- */

static void case_unreachable(void) {
  const char *what = "(j) unreachable rest states";
  channel_reset();
  atomic_store_explicit(&ch.channel.state, 1u, memory_order_relaxed);
  CHECK(!channel_quiescent(&ch), "%s: a count with nothing queued rests", what);
  channel_reset();
  arts_mpsc_push(&ch.channel.ops,
                 &node_new(ARTS_CHANNEL_SATISFY, ID(0, 0), 0)->link);
  CHECK(!channel_quiescent(&ch), "%s: a node behind the stub rests", what);
  CHECK(ops_len() == 1, "%s: the node is not queued", what);
  channel_reset();
  channel_waiting_append(&ch, node_new(ARTS_CHANNEL_SATISFY, ID(0, 0), 0));
  channel_waiting_append(&ch, node_new(ARTS_CHANNEL_DEPEND, ID(0, 1), 0));
  CHECK(!channel_quiescent(&ch), "%s: a waiting side of two kinds rests", what);
  waiting_free();
  channel_reset();
  channel_waiting_append(&ch, node_new(ARTS_CHANNEL_TRY, ID(0, 0), 0));
  CHECK(!channel_quiescent(&ch), "%s: a waiting try rests", what);
  waiting_free();
}

/* ---- main ---------------------------------------------------------------- */

static const struct {
  const char *name;
  void (*run)(void);
} cases[] = {
    {"a", case_window},         {"b", case_nested},     {"c", case_storm},
    {"d", case_rest},           {"e", case_ahead_deps}, {"f", case_ahead_sats},
    {"g", case_release_window}, {"h", case_semaphore},  {"i", case_other_node},
    {"j", case_unreachable},
};

int main(int argc, char **argv) {
  pop_log = xmalloc(LOG_CAP * sizeof(*pop_log));
  records = xmalloc(LOG_CAP * sizeof(*records));
  const char *only = argc > 1 ? argv[1] : NULL;
  bool ran = false;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    if (only == NULL || strcmp(only, cases[i].name) == 0) {
      cases[i].run();
      ran = true;
    }
  }
  if (!ran) {
    printf("FAIL event_channel_gate: no case named %s\n", only);
    return 1;
  }
  if (failed) {
    return 1;
  }
  if (only != NULL) {
    printf("PASS event_channel_gate: case %s\n", only);
  } else {
    printf("PASS event_channel_gate: link windows, nested operations, "
           "%d-thread storm, rest states, counts spent ahead, release "
           "window, semaphore, a count on another's node, unreachable rest "
           "states\n",
           NTHREADS);
  }
  return 0;
}
