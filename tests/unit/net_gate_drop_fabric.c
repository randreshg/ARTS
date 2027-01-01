/* SPDX-License-Identifier: Apache-2.0
 *
 * net_gate_drop_fabric — a SHUTDOWN frame taken in by the libfabric
 * transport's reap (transport/net.c), over a self-only fabric.  The reap
 * recognizes the frame itself: it is never dispatched, and the reaping
 * thread takes the rank's shutdown point once it has released the completion
 * queue.
 *
 *   (d) A SHUTDOWN header and then an ordinary header-only message, injected
 *       to this rank and taken in by one arts_net_progress call: the take of
 *       the shutdown point runs with origin WIRE before the dispatcher sees
 *       the ordinary message, the dispatcher never sees the SHUTDOWN, and the
 *       reaping thread counted both frames as received.
 *   (e) A send held in the ring-full spin while a SHUTDOWN header is
 *       injected to this rank: the spin's own reap tries the take once, with
 *       origin BACKPRESSURE, and the send returns false within 1 s, its free
 *       run once.
 *   (f) A destroy answer (CACHE_DESTROY_ACK) sent to this rank through the
 *       send core: with the gate open it is counted sent and dispatched once;
 *       after the gate closed, sent by a thread that owns no end, it is
 *       neither counted, queued nor delivered.
 *   (g) Where the injection hooks are compiled, the same answers with
 *       ARTS_CACHE_DESTROY_ACK_HOLD on: each is held, as a copy, uncounted
 *       and undelivered; the open sends them once each, in the order they
 *       were held, and frees the copies; a second open sends nothing and a
 *       later answer leaves at once; an open after the gate closed frees the
 *       copies and neither counts nor delivers one; an answer sent after the
 *       gate closed, the hold on and not yet opened, is dropped at the gate:
 *       no copy is made and nothing is held; and quiesce frees the copies
 *       still held, unsent.
 *   (h) The hold across two threads.  An answer another thread held is sent
 *       by this thread's open, which learns of the copy through its exchange
 *       of the hold's head alone.  A sender stopped between its read of the
 *       head and its push, while this thread opens the hold, finds the hold
 *       open at its push: it frees its copy and its answer leaves by its own
 *       send, once, held by nothing.  And a sender stopped there while
 *       another answer is pushed links behind that answer: both are held,
 *       and the open sends them in the order their pushes took effect.
 *
 * Standalone: #includes net.c (its statics) and links the real regpool
 * object (the receive buffers need registered memory) and libfabric.  The
 * runtime externs are libc-backed shims; the take of the shutdown point is a
 * shim that records its origin and closes the send gate, as the point's first
 * taker does on a multi-rank run, and returns false, as for a point another
 * thread took; the counters are counted per thread; the allocator records the
 * frees of the pointers a case names; the scheduling fuzz point stops, once,
 * the thread a case arms it for.  FI_PROVIDER=tcp is
 * pinned by the test's environment, whose provider progresses on its own
 * thread, so injected frames reach the completion queue while no thread of
 * this test reaps.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "arts/counter/counter.h"
#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/system/shutdown.h"
#include "arts/system/threads.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/protocol.h"

/* ---- runtime externs the module (and regpool) reference ------------------ */
unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 1; /* self-only fabric */
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
struct arts_runtime_shared_s arts_node_info;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  exit(rc ? rc : 1);
}
void *arts_malloc(size_t size);
void *arts_calloc(size_t n, size_t size) { return calloc(n, size); }
void *arts_calloc_aligned(size_t n, size_t size, size_t align) {
  void *p = NULL;
  if (posix_memalign(&p, align, n * size) != 0) {
    return NULL;
  }
  memset(p, 0, n * size);
  return p;
}
/* The frees of the pointers a case tracks, counted per pointer, and the size
 * whose next allocation is tracked in slot 0 (0: none).  Touched by one thread
 * at a time: the main thread, or a case's second thread between two edges the
 * case states. */
#define TRACKED_MAX 8
static void *g_tracked[TRACKED_MAX];
static int g_tracked_frees[TRACKED_MAX];
static int g_tracked_count;
static size_t g_track_next_size;
void *arts_malloc(size_t size) {
  void *p = malloc(size);
  if (g_track_next_size != 0 && size == g_track_next_size) {
    g_track_next_size = 0;
    g_tracked[0] = p;
    g_tracked_frees[0] = 0;
    g_tracked_count = 1;
  }
  return p;
}
void arts_free(void *ptr) {
  for (int i = 0; i < g_tracked_count; i++) {
    if (ptr != NULL && g_tracked[i] == ptr) {
      g_tracked_frees[i]++;
      /* The address may be handed out again. */
      g_tracked[i] = NULL;
    }
  }
  free(ptr);
}
#ifdef ARTS_DEBUG_INJECTION
/* Armed (1), the next fuzz point any thread reaches stops that thread until
 * the resume. */
static _Atomic(int) g_fuzz_stop;
static _Atomic(bool) g_fuzz_stopped;
static _Atomic(bool) g_fuzz_resume;
void arts_sched_fuzz_point(void) {
  int armed = 1;
  if (!atomic_compare_exchange_strong_explicit(&g_fuzz_stop, &armed, 0,
                                               memory_order_acq_rel,
                                               memory_order_relaxed)) {
    return;
  }
  atomic_store_explicit(&g_fuzz_stopped, true, memory_order_release);
  while (!atomic_load_explicit(&g_fuzz_resume, memory_order_acquire)) {
    sched_yield();
  }
}
#endif

ARTS_THREAD_LOCAL_IE ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE)
arts_counter_t arts_thread_local_counters[NUM_COUNTER_TYPES];
#if ARTS_IDLE_CAUSED
ARTS_THREAD_LOCAL_IE uint8_t arts_idle_cause;
#endif

/* The order in which the entry and the dispatcher saw their frames. */
static _Atomic(int) g_seq;

static _Atomic(int) g_shutdown_dispatched;
static _Atomic(int) g_ordinary_dispatched;
static _Atomic(int) g_ordinary_seq;

/* The destroy answers the dispatcher saw, in order, by their token. */
#define ANSWERS_MAX 16
static _Atomic(int) g_answers_dispatched;
static _Atomic(uint64_t) g_answer_token[ANSWERS_MAX];

#ifdef ARTS_DEBUG_INJECTION
bool arts_dispatch_run_let_go(void) { return false; }
#endif
void arts_transport_dispatch_packet(struct arts_msg_header_s *packet) {
  int seq = atomic_fetch_add_explicit(&g_seq, 1, memory_order_relaxed) + 1;
  if (packet->message_type == MSG_DB_CACHE_DESTROY_ACK) {
    int i = atomic_fetch_add_explicit(&g_answers_dispatched, 1,
                                      memory_order_relaxed);
    if (i < ANSWERS_MAX) {
      atomic_store_explicit(
          &g_answer_token[i],
          ((struct arts_msg_cache_destroy_ack_packet_s *)packet)->home_token,
          memory_order_relaxed);
    }
    return;
  }
  if (packet->message_type == MSG_SHUTDOWN) {
    atomic_fetch_add_explicit(&g_shutdown_dispatched, 1, memory_order_relaxed);
  } else {
    atomic_store_explicit(&g_ordinary_seq, seq, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_ordinary_dispatched, 1, memory_order_relaxed);
  }
}

/* No mesh: nothing is armed, no peer reads as gone, no probe is due. */
bool arts_socket_armed(void) { return false; }
bool arts_socket_peer_gone(unsigned int rank) {
  (void)rank;
  return false;
}
bool arts_socket_probe_due(uint64_t *next_ns) {
  (void)next_ns;
  return false;
}
bool arts_socket_sentinel_check(void) { return false; }

/* Compile the module under test (its statics: g_net, the rings, the reaps). */
#include "../../libs/src/core/transport/net.c"

#ifdef ARTS_DEBUG_INJECTION
/* The answers' hold, and the size of the copy it allocates for one. */
#define ACK_HOLD (&g_holds[NET_HOLD_CACHE_DESTROY_ACK].head)
#define ACK_COPY_SIZE                                                          \
  (sizeof(struct net_held_s) +                                                 \
   sizeof(struct arts_msg_cache_destroy_ack_packet_s))
static uint64_t held_token(const struct net_held_s *h) {
  return ((const struct arts_msg_cache_destroy_ack_packet_s *)h->message)
      ->home_token;
}
#endif

/* ------------------------------------------------------------------------- */

static _Atomic(int) g_entries;
static _Atomic(int) g_entry_origin;
static _Atomic(int) g_entry_seq;

bool arts_exit_take(int rc, enum arts_exit_origin origin) {
  (void)rc;
  int seq = atomic_fetch_add_explicit(&g_seq, 1, memory_order_relaxed) + 1;
  atomic_store_explicit(&g_entry_seq, seq, memory_order_relaxed);
  atomic_store_explicit(&g_entry_origin, (int)origin, memory_order_relaxed);
  atomic_fetch_add_explicit(&g_entries, 1, memory_order_relaxed);
  atomic_store_explicit(&g_net.quiescing, true, memory_order_relaxed);
  return false;
}

_Noreturn void arts_exit_resume(void) {
  printf("FAIL net_gate_drop_fabric: the end resumed after a take that "
         "failed\n");
  fflush(stdout);
  _exit(1);
}

bool arts_shutdown_taken(void) {
  return atomic_load_explicit(&g_entries, memory_order_relaxed) != 0;
}

static _Atomic(int) g_failures;
#define FAIL(...)                                                              \
  do {                                                                         \
    printf("FAIL net_gate_drop_fabric: " __VA_ARGS__);                         \
    atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);           \
  } while (0)

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void sleep_ms(unsigned ms) {
  struct timespec ts = {.tv_sec = ms / 1000u,
                        .tv_nsec = (long)(ms % 1000u) * 1000000L};
  nanosleep(&ts, NULL);
}

static void records_reset(void) {
  atomic_store_explicit(&g_seq, 0, memory_order_relaxed);
  atomic_store_explicit(&g_shutdown_dispatched, 0, memory_order_relaxed);
  atomic_store_explicit(&g_ordinary_dispatched, 0, memory_order_relaxed);
  atomic_store_explicit(&g_ordinary_seq, 0, memory_order_relaxed);
  atomic_store_explicit(&g_entries, 0, memory_order_relaxed);
  atomic_store_explicit(&g_entry_origin, 0, memory_order_relaxed);
  atomic_store_explicit(&g_entry_seq, 0, memory_order_relaxed);
  atomic_store_explicit(&g_answers_dispatched, 0, memory_order_relaxed);
  atomic_store_explicit(&g_net.quiescing, false, memory_order_relaxed);
}

static int load(_Atomic(int) *v) {
  return atomic_load_explicit(v, memory_order_relaxed);
}

/* A header-only frame of `type` to this rank, past the provider's transient
 * refusals while the loopback connection comes up. */
static bool inject_self(unsigned type) {
  struct arts_msg_header_s hdr;
  arts_fill_packet_header(&hdr, sizeof(hdr), type);
  uint64_t deadline = now_ns() + 5ull * 1000000000ull;
  for (;;) {
    ssize_t rc = fi_inject(g_net.ep, &hdr, sizeof(hdr), g_net.peers[0]);
    if (rc == 0) {
      return true;
    }
    if (rc != -FI_EAGAIN || now_ns() > deadline) {
      FAIL("fi_inject of a type-%u header to this rank: %s\n", type,
           fi_strerror((int)-rc));
      return false;
    }
    sleep_ms(1);
  }
}

static uint64_t received(arts_counter_type_t c) {
  return atomic_load_explicit(&arts_thread_local_counters[c].count,
                              memory_order_relaxed);
}

/* ---- (d) ----------------------------------------------------------------- */

/* Reap and dispatch until both frames of an attempt were handled, or 5 s. */
static void drain_attempt(void) {
  uint64_t deadline = now_ns() + 5ull * 1000000000ull;
  while ((load(&g_entries) < 1 || load(&g_ordinary_dispatched) < 1) &&
         load(&g_shutdown_dispatched) == 0 && now_ns() < deadline) {
    arts_net_progress();
  }
}

static void case_d(void) {
  /* The provider lands both frames in the completion queue on its own
   * thread; a frame that lands after the call's read takes another attempt
   * with a longer wait. */
  for (unsigned attempt = 0; attempt < 5; attempt++) {
    records_reset();
    if (!inject_self(MSG_SHUTDOWN) || !inject_self(MSG_TIME_SYNC_REQUEST)) {
      return;
    }
    sleep_ms(20u << attempt);
    uint64_t num0 = received(NUM_REMOTE_RECEIVE);
    uint64_t bytes0 = received(BYTES_REMOTE_RECEIVED);
    arts_net_progress();
    uint64_t num = received(NUM_REMOTE_RECEIVE) - num0;
    uint64_t bytes = received(BYTES_REMOTE_RECEIVED) - bytes0;
    if (load(&g_shutdown_dispatched) != 0) {
      FAIL("(d) the dispatcher saw MSG_SHUTDOWN %d time(s)\n",
           load(&g_shutdown_dispatched));
      return;
    }
    if (load(&g_entries) != 1 || load(&g_ordinary_dispatched) != 1) {
      printf("NOTE net_gate_drop_fabric: (d) attempt %u: the call took in "
             "%d entry and %d ordinary message; waiting longer\n",
             attempt, load(&g_entries), load(&g_ordinary_dispatched));
      drain_attempt();
      if (load(&g_shutdown_dispatched) != 0) {
        FAIL("(d) the dispatcher saw MSG_SHUTDOWN %d time(s)\n",
             load(&g_shutdown_dispatched));
        return;
      }
      if (load(&g_entries) != 1 || load(&g_ordinary_dispatched) != 1) {
        FAIL("(d) attempt %u: %d entry and %d ordinary message within 5 s, "
             "want 1 and 1\n",
             attempt, load(&g_entries), load(&g_ordinary_dispatched));
        return;
      }
      continue;
    }
    if (load(&g_entry_origin) != (int)ARTS_EXIT_WIRE) {
      FAIL("(d) the entry ran with origin %s, want WIRE\n",
           arts_exit_origin_name((enum arts_exit_origin)load(&g_entry_origin)));
    }
    if (load(&g_entry_seq) > load(&g_ordinary_seq)) {
      FAIL("(d) the dispatcher saw the ordinary message before the entry "
           "ran\n");
    }
#if ENABLE_NUM_REMOTE_RECEIVE
    if (num != 2) {
      FAIL("(d) the reaping thread counted %llu received message(s), want "
           "2\n",
           (unsigned long long)num);
    }
#endif
#if ENABLE_BYTES_REMOTE_RECEIVED
    if (bytes != 2 * sizeof(struct arts_msg_header_s)) {
      FAIL("(d) the reaping thread counted %llu received byte(s), want "
           "%zu\n",
           (unsigned long long)bytes, 2 * sizeof(struct arts_msg_header_s));
    }
#endif
    (void)num;
    (void)bytes;
    return;
  }
  FAIL("(d) the two frames never reached one progress call's burst\n");
}

/* ---- (e) ----------------------------------------------------------------- */

static void count_run(void *arg) {
  atomic_fetch_add_explicit((_Atomic(int) *)arg, 1, memory_order_relaxed);
}

struct spin_case {
  _Atomic(bool) spinning;
  _Atomic(bool) done;
  _Atomic(int) frees;
  bool returned;
  uint64_t returned_ns;
};

/* This thread's ring, its drain token held and filled to capacity with
 * inert txns, so a send of either class spins and nothing it queued posts. */
static struct net_ring_s *ring_hold_full(void) {
  struct net_ring_s *r = net_get_ring();
  atomic_store_explicit(&r->draining, 1, memory_order_relaxed);
  for (uint32_t i = 0; i < ARTS_NET_RING_CAP; i++) {
    if (!net_ring_try_enqueue(
            r, net_txn_new(0, NULL, 0, NULL, NULL, NULL, NULL), true)) {
      FAIL("(e) the ring took %u of %u inert txns\n", i, ARTS_NET_RING_CAP);
      break;
    }
  }
  return r;
}

static void ring_release(struct net_ring_s *r) {
  for (;;) {
    uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    if (h == t) {
      break;
    }
    net_txn_complete(r->slots[h % ARTS_NET_RING_CAP]);
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
  }
  atomic_store_explicit(&r->draining, 0, memory_order_release);
}

static void *spin_sender(void *arg) {
  struct spin_case *c = (struct spin_case *)arg;
  struct net_ring_s *r = ring_hold_full();
  struct net_txn_s *txn =
      net_txn_new(0, NULL, 0, NULL, NULL, count_run, &c->frees);
  atomic_store_explicit(&c->spinning, true, memory_order_release);
  c->returned = net_submit(txn, /*is_ack=*/true);
  c->returned_ns = now_ns();
  ring_release(r);
  atomic_store_explicit(&c->done, true, memory_order_release);
  return NULL;
}

/* False when the sender never left the spin, which it is left in. */
static bool case_e(void) {
  records_reset();
  struct spin_case c;
  memset(&c, 0, sizeof(c));
  pthread_t t;
  pthread_create(&t, NULL, spin_sender, &c);
  while (!atomic_load_explicit(&c.spinning, memory_order_acquire)) {
    sleep_ms(1);
  }
  sleep_ms(50);
  if (load(&g_entries) != 0) {
    FAIL("(e) the spin entered the shutdown before any SHUTDOWN arrived\n");
  }
  uint64_t injected = now_ns();
  if (!inject_self(MSG_SHUTDOWN)) {
    return false;
  }
  uint64_t deadline = injected + 3ull * 1000000000ull;
  while (!atomic_load_explicit(&c.done, memory_order_acquire)) {
    if (now_ns() > deadline) {
      FAIL("(e) net_submit still spins 3 s after the SHUTDOWN was "
           "injected (%d entry seen)\n",
           load(&g_entries));
      return false;
    }
    sleep_ms(1);
  }
  pthread_join(t, NULL);
  if (c.returned) {
    FAIL("(e) net_submit returned true after its spin took in a "
         "SHUTDOWN\n");
  }
  if (c.returned_ns - injected >= 1000000000ull) {
    FAIL("(e) net_submit returned %.3f s after the SHUTDOWN was injected\n",
         (double)(c.returned_ns - injected) / 1e9);
  }
  if (load(&g_entries) != 1 ||
      load(&g_entry_origin) != (int)ARTS_EXIT_BACKPRESSURE) {
    FAIL("(e) %d entry, the last with origin %s; want 1, BACKPRESSURE\n",
         load(&g_entries),
         arts_exit_origin_name((enum arts_exit_origin)load(&g_entry_origin)));
  }
  if (load(&g_shutdown_dispatched) != 0) {
    FAIL("(e) the dispatcher saw MSG_SHUTDOWN\n");
  }
  int frees = atomic_load_explicit(&c.frees, memory_order_relaxed);
  if (frees != 1) {
    FAIL("(e) the dropped send's free ran %d time(s), want 1\n", frees);
  }
  return true;
}

/* ---- (f) ----------------------------------------------------------------- */

static uint64_t sent(arts_counter_type_t c) {
  return atomic_load_explicit(&arts_thread_local_counters[c].count,
                              memory_order_relaxed);
}

/* What this thread's sends have been counted as, and what its ring holds. */
struct send_mark {
  uint64_t num;
  uint64_t bytes;
  uint32_t queued;
};

static struct send_mark send_mark_now(void) {
  struct net_ring_s *r = net_get_ring();
  struct send_mark m = {
      sent(NUM_REMOTE_SEND), sent(BYTES_REMOTE_SENT),
      atomic_load_explicit(&r->tail, memory_order_relaxed) -
          atomic_load_explicit(&r->head, memory_order_relaxed)};
  return m;
}

/* `n` answers were counted sent since `m`, and none is queued. */
static void expect_sent_since(const char *what, struct send_mark m,
                              unsigned n) {
  struct send_mark now = send_mark_now();
#if ENABLE_NUM_REMOTE_SEND
  if (now.num - m.num != n) {
    FAIL("%s: %llu send(s) counted, want %u\n", what,
         (unsigned long long)(now.num - m.num), n);
  }
#endif
#if ENABLE_BYTES_REMOTE_SENT
  if (now.bytes - m.bytes !=
      (uint64_t)n * sizeof(struct arts_msg_cache_destroy_ack_packet_s)) {
    FAIL("%s: %llu byte(s) counted sent, want %zu\n", what,
         (unsigned long long)(now.bytes - m.bytes),
         (size_t)n * sizeof(struct arts_msg_cache_destroy_ack_packet_s));
  }
#endif
  if (n == 0 && now.queued != m.queued) {
    FAIL("%s: this thread's ring went from %u to %u queued send(s)\n", what,
         m.queued, now.queued);
  }
}

static void send_answer(uint64_t token) {
  struct arts_msg_cache_destroy_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CACHE_DESTROY_ACK);
  p.db_guid = arts_db_name_make(0u, 0u, 0x5eedu);
  p.home_token = token;
  arts_net_send_core(0, (char *)&p, sizeof(p), NULL, 0, 0, NULL);
}

/* Reap and dispatch until `n` answers were dispatched, or `ms` passed; with
 * n = 0, for the whole of `ms`, since nothing is expected. */
static int answers_after(int n, unsigned ms) {
  uint64_t deadline = now_ns() + (uint64_t)ms * 1000000ull;
  while (now_ns() < deadline && (n == 0 || load(&g_answers_dispatched) < n)) {
    arts_net_progress();
    sleep_ms(1);
  }
  return load(&g_answers_dispatched);
}

static void expect_answers(const char *what, const uint64_t *tokens, int n) {
  int got = answers_after(n, n == 0 ? 300 : 5000);
  if (n != 0 && got == n) {
    /* None may follow the last expected one. */
    got = answers_after(0, 100);
  }
  if (got != n) {
    FAIL("%s: the dispatcher saw %d destroy answer(s), want %d\n", what, got,
         n);
    return;
  }
  for (int i = 0; i < n; i++) {
    uint64_t t =
        atomic_load_explicit(&g_answer_token[i], memory_order_relaxed);
    if (t != tokens[i]) {
      FAIL("%s: answer %d carries token %llu, want %llu\n", what, i,
           (unsigned long long)t, (unsigned long long)tokens[i]);
    }
  }
}

static void case_f(void) {
  records_reset();
  struct send_mark m = send_mark_now();
  send_answer(41);
  expect_sent_since("(f) an answer through the open gate", m, 1);
  expect_answers("(f) an answer through the open gate", (uint64_t[]){41}, 1);

  records_reset();
  arts_net_close_gate();
  m = send_mark_now();
  send_answer(42);
  expect_sent_since("(f) an answer after the gate closed", m, 0);
  expect_answers("(f) an answer after the gate closed", NULL, 0);
}

/* ---- (g) ----------------------------------------------------------------- */

#ifdef ARTS_DEBUG_INJECTION
/* Hold one answer and track its copy, the stack's new top. */
static void hold_answer(const char *what, uint64_t token, uint64_t held_before,
                        int slot) {
  struct send_mark m = send_mark_now();
  send_answer(token);
  expect_sent_since(what, m, 0);
  if (arts_net_destroy_acks_held() != held_before + 1u) {
    FAIL("%s: %llu answer(s) held so far, want %llu\n", what,
         (unsigned long long)arts_net_destroy_acks_held(),
         (unsigned long long)(held_before + 1u));
  }
  struct net_held_s *top = atomic_load_explicit(ACK_HOLD, memory_order_relaxed);
  if (top == NULL || top == NET_HOLD_OPEN || held_token(top) != token) {
    FAIL("%s: the hold's top is not a copy of the answer\n", what);
    top = NULL;
  }
  g_tracked[slot] = top;
  g_tracked_frees[slot] = 0;
  if (g_tracked_count < slot + 1) {
    g_tracked_count = slot + 1;
  }
}

/* Each of the first `n` tracked copies was freed exactly once. */
static void expect_copies_freed(const char *what, int n) {
  for (int i = 0; i < n; i++) {
    if (g_tracked_frees[i] != 1) {
      FAIL("%s: held copy %d was freed %d time(s), want 1\n", what, i,
           g_tracked_frees[i]);
    }
  }
  g_tracked_count = 0;
}

static void hold_rearm(void) {
  setenv("ARTS_CACHE_DESTROY_ACK_HOLD", "1", 1);
  net_hold_init();
}

static void case_g(void) {
  /* Held, then opened with the gate open. */
  records_reset();
  hold_rearm();
  uint64_t held0 = arts_net_destroy_acks_held();
  hold_answer("(g) hold 1", 51, held0, 0);
  hold_answer("(g) hold 2", 52, held0 + 1u, 1);
  hold_answer("(g) hold 3", 53, held0 + 2u, 2);
  expect_answers("(g) three answers held", NULL, 0);
  struct send_mark m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(g) the open", m, 3);
  expect_copies_freed("(g) the open", 3);
  expect_answers("(g) the open", (uint64_t[]){51, 52, 53}, 3);

  /* A second open sends nothing; a later answer leaves at once. */
  records_reset();
  m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(g) a second open", m, 0);
  expect_answers("(g) a second open", NULL, 0);
  m = send_mark_now();
  send_answer(54);
  expect_sent_since("(g) an answer after the open", m, 1);
  expect_answers("(g) an answer after the open", (uint64_t[]){54}, 1);
  if (arts_net_destroy_acks_held() != held0 + 3u) {
    FAIL("(g) an answer sent after the open was counted held\n");
  }

  /* Held, the gate closed, then opened: the gate drops each one. */
  records_reset();
  hold_rearm();
  hold_answer("(g) hold 5", 55, held0 + 3u, 0);
  hold_answer("(g) hold 6", 56, held0 + 4u, 1);
  arts_net_close_gate();
  m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(g) the open after the gate closed", m, 0);
  expect_copies_freed("(g) the open after the gate closed", 2);
  expect_answers("(g) the open after the gate closed", NULL, 0);

  /* A fresh answer after the gate closed, the hold on and not yet opened:
   * the gate drops it before the hold sees it. */
  records_reset();
  hold_rearm();
  uint64_t held1 = arts_net_destroy_acks_held();
  arts_net_close_gate();
  g_tracked_count = 0;
  g_track_next_size = ACK_COPY_SIZE;
  m = send_mark_now();
  send_answer(59);
  expect_sent_since("(g) an answer after the gate closed, the hold unopened",
                    m, 0);
  if (g_track_next_size == 0 || g_tracked_count != 0) {
    FAIL("(g) an answer after the gate closed, the hold unopened: a copy of "
         "it was made\n");
  }
  g_track_next_size = 0;
  g_tracked_count = 0;
  if (arts_net_destroy_acks_held() != held1) {
    FAIL("(g) an answer after the gate closed, the hold unopened: it was "
         "counted held\n");
  }
  if (atomic_load_explicit(ACK_HOLD, memory_order_relaxed) != NULL) {
    FAIL("(g) an answer after the gate closed, the hold unopened: the hold "
         "is not empty\n");
  }
  expect_answers("(g) an answer after the gate closed, the hold unopened",
                 NULL, 0);
}

/* Two answers held to the quiesce, which main runs next. */
static void hold_to_quiesce(void) {
  records_reset();
  hold_rearm();
  uint64_t held0 = arts_net_destroy_acks_held();
  hold_answer("(g) hold 7", 57, held0, 0);
  hold_answer("(g) hold 8", 58, held0 + 1u, 1);
  expect_answers("(g) two answers held to the quiesce", NULL, 0);
}

/* ---- (h) ----------------------------------------------------------------- */

/* Set by the main thread, relaxed, and polled by the second thread: no edge
 * between the two threads comes from it. */
static _Atomic(bool) g_h_leave;

static void *h_holder(void *arg) {
  (void)arg;
  send_answer(61);
  while (!atomic_load_explicit(&g_h_leave, memory_order_relaxed)) {
    sched_yield();
  }
  return NULL;
}

static void *h_sender(void *arg) {
  send_answer((uint64_t)(uintptr_t)arg);
  return NULL;
}

/* Arm the fuzz point's stop, start a sender of `token` and wait until it
 * stands between its link store and its push, its copy tracked in slot 0. */
static void h_stop_sender(pthread_t *t, uint64_t token) {
  atomic_store_explicit(&g_fuzz_stopped, false, memory_order_relaxed);
  atomic_store_explicit(&g_fuzz_resume, false, memory_order_relaxed);
  g_tracked_count = 0;
  g_track_next_size = ACK_COPY_SIZE;
  atomic_store_explicit(&g_fuzz_stop, 1, memory_order_release);
  pthread_create(t, NULL, h_sender, (void *)(uintptr_t)token);
  uint64_t deadline = now_ns() + 5ull * 1000000000ull;
  while (!atomic_load_explicit(&g_fuzz_stopped, memory_order_acquire) &&
         now_ns() < deadline) {
    sched_yield();
  }
  if (!atomic_load_explicit(&g_fuzz_stopped, memory_order_acquire)) {
    FAIL("(h) the sender of %llu never reached its push\n",
         (unsigned long long)token);
    /* No later fuzz point, this thread's own included, may take the stop. */
    atomic_store_explicit(&g_fuzz_stop, 0, memory_order_release);
  }
  if (g_tracked_count != 1) {
    FAIL("(h) the sender of %llu made no copy before its push\n",
         (unsigned long long)token);
  }
}

static void case_h(void) {
  /* Held by another thread, sent by this one.  This thread learns of the
   * copy by peeking the head, relaxed, and reads it only after the open's
   * exchange. */
  records_reset();
  hold_rearm();
  atomic_store_explicit(&g_h_leave, false, memory_order_relaxed);
  pthread_t t;
  pthread_create(&t, NULL, h_holder, NULL);
  struct net_held_s *copy = NULL;
  uint64_t deadline = now_ns() + 5ull * 1000000000ull;
  while ((copy = atomic_load_explicit(ACK_HOLD, memory_order_relaxed)) ==
             NULL &&
         now_ns() < deadline) {
    sched_yield();
  }
  if (copy == NULL || copy == NET_HOLD_OPEN) {
    FAIL("(h) the other thread's answer was not held within 5 s\n");
  }
  g_tracked[0] = copy;
  g_tracked_frees[0] = 0;
  g_tracked_count = 1;
  struct send_mark m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(h) the open of another thread's hold", m, 1);
  expect_copies_freed("(h) the open of another thread's hold", 1);
  atomic_store_explicit(&g_h_leave, true, memory_order_relaxed);
  pthread_join(t, NULL);
  expect_answers("(h) the open of another thread's hold", (uint64_t[]){61}, 1);

  /* A sender stopped between its read of the head and its push, across this
   * thread's open.  The stop is this thread's edge to the sender's copy, and
   * the join its edge to the sender's free. */
  records_reset();
  hold_rearm();
  uint64_t held0 = arts_net_destroy_acks_held();
  h_stop_sender(&t, 62);
  m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(h) the open before the sender's push", m, 0);
  atomic_store_explicit(&g_fuzz_resume, true, memory_order_release);
  pthread_join(t, NULL);
  expect_copies_freed("(h) a push that finds the hold open", 1);
  if (arts_net_destroy_acks_held() != held0) {
    FAIL("(h) a push that found the hold open was counted held\n");
  }
  if (atomic_load_explicit(ACK_HOLD, memory_order_relaxed) != NET_HOLD_OPEN) {
    FAIL("(h) a push that found the hold open left its copy on the hold\n");
  }
  expect_answers("(h) a push that finds the hold open", (uint64_t[]){62}, 1);

  /* A sender stopped between its link store and its push while this thread
   * pushes another answer.  The hold's order is the order in which the pushes
   * take effect: the stopped sender's push fails against the new head, links
   * its copy behind it and is held second, so the open sends this thread's
   * answer first.  The stop is this thread's edge to the sender's copy, and
   * the join its edge to the sender's push. */
  records_reset();
  hold_rearm();
  held0 = arts_net_destroy_acks_held();
  h_stop_sender(&t, 63);
  hold_answer("(h) a push across a stopped sender", 64, held0, 1);
  atomic_store_explicit(&g_fuzz_resume, true, memory_order_release);
  pthread_join(t, NULL);
  if (arts_net_destroy_acks_held() != held0 + 2u) {
    FAIL("(h) a push that lost to another push: %llu answer(s) held, want "
         "2\n",
         (unsigned long long)(arts_net_destroy_acks_held() - held0));
  }
  struct net_held_s *top = atomic_load_explicit(ACK_HOLD, memory_order_relaxed);
  if (top == NULL || top != g_tracked[0] ||
      atomic_load_explicit(&top->next, memory_order_relaxed) !=
          g_tracked[1]) {
    FAIL("(h) a push that lost to another push is not linked ahead of the "
         "push it lost to\n");
  }
  m = send_mark_now();
  arts_net_destroy_ack_hold_open();
  expect_sent_since("(h) the open of two senders' hold", m, 2);
  expect_copies_freed("(h) the open of two senders' hold", 2);
  expect_answers("(h) the open of two senders' hold", (uint64_t[]){64, 63},
                 2);
}
#endif

int main(void) {
  setenv("FI_PROVIDER", "tcp", 1);
  /* One process: loopback, which no interface coming or going changes. */
  arts_net_init(NULL, NULL, NULL, true);
  if (!arts_regpool_init(arts_net_domain(), arts_net_mr_endpoint(),
                         (size_t)32 * 1024 * 1024, 0)) {
    printf("FAIL net_gate_drop_fabric: regpool init failed\n");
    return 1;
  }
  arts_net_rx_arm();
  unsigned char addr[ARTS_NET_ADDR_MAX];
  unsigned alen = arts_net_own_address(addr, sizeof(addr));
  arts_net_av_insert_table(addr, alen, 1);

  case_d();
  if (!case_e()) {
    /* A sender may still be in the spin: end without the provider's exit
     * handlers, which it would race. */
    printf("FAIL net_gate_drop_fabric: %d failure(s)\n",
           atomic_load_explicit(&g_failures, memory_order_relaxed));
    fflush(stdout);
    _exit(1);
  }

  case_f();
#ifdef ARTS_DEBUG_INJECTION
  case_g();
  case_h();
  if (atomic_load_explicit(&g_failures, memory_order_relaxed) != 0) {
    /* The hold may not be in a state quiesce can walk. */
    printf("FAIL net_gate_drop_fabric: %d failure(s)\n",
           atomic_load_explicit(&g_failures, memory_order_relaxed));
    fflush(stdout);
    _exit(1);
  }
  hold_to_quiesce();
  uint64_t sent_before_quiesce = sent(NUM_REMOTE_SEND);
#endif

  arts_net_quiesce();
#ifdef ARTS_DEBUG_INJECTION
  /* The rings are gone: only the counters are read. */
  if (sent(NUM_REMOTE_SEND) != sent_before_quiesce) {
    FAIL("(g) the quiesce counted a held answer sent\n");
  }
  expect_copies_freed("(g) the quiesce", 2);
  if (atomic_load_explicit(ACK_HOLD, memory_order_relaxed) != NET_HOLD_OPEN) {
    FAIL("(g) the quiesce left the hold's head naming a freed copy\n");
  }
#endif
  arts_net_reclaim();
  arts_regpool_cleanup();
  arts_net_teardown();

  int failures = atomic_load_explicit(&g_failures, memory_order_relaxed);
  if (failures != 0) {
    printf("FAIL net_gate_drop_fabric: %d failure(s)\n", failures);
    return 1;
  }
  printf("PASS net_gate_drop_fabric\n");
  return 0;
}
