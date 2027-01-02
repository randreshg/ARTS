/* SPDX-License-Identifier: Apache-2.0
 *
 * buffer_made_once — a block's first buffer is made once, whoever comes for it
 * first: of the threads that find the block without one, one allocates it and
 * the others sleep until the slot has a buffer, or until the one gives up.
 *
 *   1. Threads that come together: one draw from the pool, one buffer.
 *   2. The one is held in its draw: the others sleep, which their own CPU time
 *      shows, and wake with its buffer.
 *   3. A buffer comes by another way while the one is held: the others go on
 *      at once, the newcomer stays, and the one's own buffer goes back.
 *   4. The one's draw fails: another of them draws, and the rest get that
 *      buffer.
 *   5. Every draw fails: every thread has tried for itself and returned, and
 *      the block can still get a buffer.
 *
 * Standalone: buffer.c and shared.c over a pool of the test's own, which
 * counts the draws and can hold or refuse one.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* pthread_tryjoin_np */
#endif
#include "arts/coherence/buffer.h"
#include "arts/coherence/types.h"
#include "arts/memory/regpool.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DB_SIZE 4096u
#define THREADS 8
#define ROUNDS 3000
#define HOLD_MS 300L
#define WAIT_MS 2000L

static _Atomic(unsigned) g_failed;
static _Atomic(long) g_draws, g_out;
static _Atomic(long) g_refuse; /* draws still to refuse */
static _Atomic(bool) g_hold, g_held;
static struct arts_db_s *g_db;
static pthread_barrier_t g_barrier;
static long g_cpu_ns[THREADS];
static void *g_seen[THREADS];
static _Thread_local bool t_others; /* a draw of another way's buffer */

static void check(bool ok, const char *what) {
  if (!ok) {
    printf("FAIL: %s\n", what);
    atomic_store_explicit(&g_failed, 1u, memory_order_relaxed);
  }
}

static long now(clockid_t c) {
  struct timespec t;
  (void)clock_gettime(c, &t);
  return (long)t.tv_sec * 1000000000L + t.tv_nsec;
}

static void nap(void) {
  const struct timespec t = {0, 1000000L};
  (void)nanosleep(&t, NULL);
}

/* Until `f` reads `want`; false when it does not within the bound. */
static bool until(_Atomic(bool) *f, bool want) {
  const long end = now(CLOCK_MONOTONIC) + WAIT_MS * 1000000L;
  while (atomic_load_explicit(f, memory_order_acquire) != want) {
    if (now(CLOCK_MONOTONIC) > end) {
      return false;
    }
    nap();
  }
  return true;
}

/* ---- the pool ---- */

void *arts_malloc_aligned(size_t size, size_t align) {
  void *p = NULL;
  size_t a = align < sizeof(void *) ? sizeof(void *) : align;
  return posix_memalign(&p, a, size) == 0 ? p : NULL;
}
void *arts_calloc_aligned(size_t nmemb, size_t size, size_t align) {
  void *p = arts_malloc_aligned(nmemb * size, align);
  if (p == NULL) {
    abort();
  }
  return memset(p, 0, nmemb * size);
}
void arts_free(void *p) { free(p); }

void *arts_regpool_alloc_aligned(size_t size, size_t align) {
  if (!t_others) {
    atomic_fetch_add_explicit(&g_draws, 1, memory_order_relaxed);
    if (atomic_load_explicit(&g_hold, memory_order_acquire)) {
      atomic_store_explicit(&g_held, true, memory_order_release);
      (void)until(&g_hold, false);
    }
    if (atomic_load_explicit(&g_refuse, memory_order_relaxed) > 0 &&
        atomic_fetch_sub_explicit(&g_refuse, 1, memory_order_relaxed) > 0) {
      return NULL;
    }
  }
  atomic_fetch_add_explicit(&g_out, 1, memory_order_relaxed);
  return arts_malloc_aligned(size, align);
}
void *arts_regpool_try_alloc_aligned(size_t size, size_t align) {
  return arts_regpool_alloc_aligned(size, align);
}
void arts_regpool_free(void *p) {
  atomic_fetch_sub_explicit(&g_out, 1, memory_order_relaxed);
  free(p);
}

/* ---- the threads ---- */

static void begin(void) {
  g_db = (struct arts_db_s *)arts_calloc_aligned(1, sizeof(*g_db), 64);
  g_db->db_type = ARTS_DB;
  atomic_init(&g_db->cache.db_size, DB_SIZE);
  atomic_init(&g_db->cache.payload_pending, (uint8_t)1);
  atomic_store_explicit(&g_draws, 0, memory_order_relaxed);
}

static void *in_slot(void) {
  arts_shared_ptr_t h = arts_db_buf_acquire(&g_db->cache);
  void *p = arts_shared_get(h);
  arts_db_buf_release(&h);
  return p;
}

static void end(const char *what) {
  arts_shared_slot_store(&g_db->cache.buffer, NULL);
  free(g_db);
  if (atomic_exchange_explicit(&g_out, 0, memory_order_relaxed) != 0) {
    printf("FAIL: %s: a buffer did not go back to the pool\n", what);
    atomic_store_explicit(&g_failed, 1u, memory_order_relaxed);
  }
}

static void *comes(void *arg) {
  const size_t i = (size_t)(uintptr_t)arg;
  (void)pthread_barrier_wait(&g_barrier);
  const long cpu = now(CLOCK_THREAD_CPUTIME_ID);
  (void)arts_db_buf_ensure(&g_db->cache, DB_SIZE);
  g_cpu_ns[i] = now(CLOCK_THREAD_CPUTIME_ID) - cpu;
  g_seen[i] = in_slot();
  return NULL;
}

static void start(pthread_t *t) {
  for (size_t i = 0; i < THREADS; i++) {
    if (pthread_create(&t[i], NULL, comes, (void *)(uintptr_t)i) != 0) {
      printf("FAIL: pthread_create\n");
      exit(1);
    }
  }
}
static void join(pthread_t *t) {
  for (int i = 0; i < THREADS; i++) {
    (void)pthread_join(t[i], NULL);
  }
}
static long draws(void) {
  return atomic_load_explicit(&g_draws, memory_order_relaxed);
}
static void all_see(void *p, const char *what) {
  bool ok = p != NULL;
  for (int i = 0; i < THREADS; i++) {
    ok = ok && g_seen[i] == p;
  }
  check(ok, what);
}

/* One thread is held in its draw, and the others have had time to come. */
static void hold(pthread_t *t) {
  atomic_store_explicit(&g_held, false, memory_order_relaxed);
  atomic_store_explicit(&g_hold, true, memory_order_release);
  start(t);
  check(until(&g_held, true), "no thread drew a buffer");
  const long end_ns = now(CLOCK_MONOTONIC) + HOLD_MS * 1000000L;
  while (now(CLOCK_MONOTONIC) < end_ns) {
    nap();
  }
}
static void let_go(void) {
  atomic_store_explicit(&g_hold, false, memory_order_release);
}

static void stuck(int sig) {
  (void)sig;
  static const char m[] = "FAIL: a thread never came back\n";
  (void)!write(STDOUT_FILENO, m, sizeof(m) - 1u);
  _exit(1);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  (void)signal(SIGALRM, stuck);
  (void)alarm(50);
  (void)pthread_barrier_init(&g_barrier, NULL, THREADS);
  pthread_t t[THREADS];

  for (int r = 0; r < ROUNDS &&
                  atomic_load_explicit(&g_failed, memory_order_relaxed) == 0u;
       r++) {
    begin();
    start(t);
    join(t);
    check(draws() == 1, "threads that came together drew several buffers");
    all_see(in_slot(), "a thread found no buffer, or another one");
    end("threads that came together");
  }

  begin();
  hold(t);
  check(draws() == 1, "a thread drew a buffer beside the one being made");
  let_go();
  join(t);
  all_see(in_slot(), "a thread that waited found no buffer, or another one");
  long most = 0;
  for (int i = 0; i < THREADS; i++) {
    most = g_cpu_ns[i] > most ? g_cpu_ns[i] : most;
  }
  check(most < HOLD_MS * 1000000L / 3, "a thread that waited did not sleep");
  end("a held draw");

  begin();
  hold(t);
  t_others = true;
  unsigned char bytes[DB_SIZE];
  memset(bytes, 0x11, sizeof(bytes));
  struct arts_db_buffer_s *other =
      arts_db_buf_install(&g_db->cache, 2u, bytes, DB_SIZE);
  t_others = false;
  /* All but the held one. */
  int back = 0;
  const long by = now(CLOCK_MONOTONIC) + WAIT_MS / 2 * 1000000L;
  bool joined[THREADS] = {false};
  while (back < THREADS - 1 && now(CLOCK_MONOTONIC) < by) {
    for (int i = 0; i < THREADS; i++) {
      if (!joined[i] && pthread_tryjoin_np(t[i], NULL) == 0) {
        joined[i] = true;
        back++;
      }
    }
    nap();
  }
  check(back == THREADS - 1,
        "a buffer that came by another way did not wake who waited");
  let_go();
  for (int i = 0; i < THREADS; i++) {
    if (!joined[i]) {
      (void)pthread_join(t[i], NULL);
    }
  }
  check(draws() == 1, "a thread drew a buffer beside the one being made");
  all_see(other, "the buffer that came by another way did not stay");
  check(atomic_load_explicit(&g_out, memory_order_relaxed) == 1,
        "the buffer made in vain was kept");
  end("a buffer by another way");

  begin();
  atomic_store_explicit(&g_refuse, 1, memory_order_relaxed);
  hold(t);
  let_go();
  join(t);
  check(draws() == 2, "after one refused draw not exactly one other was made");
  check(in_slot() != NULL, "a refused draw left the block without a buffer");
  end("a refused draw");

  begin();
  atomic_store_explicit(&g_refuse, THREADS, memory_order_relaxed);
  hold(t);
  let_go();
  join(t);
  check(draws() == THREADS, "not every thread tried for itself");
  check(in_slot() == NULL, "a buffer came from refused draws");
  check(arts_db_buf_ensure(&g_db->cache, DB_SIZE) && in_slot() != NULL,
        "refused draws closed the block to a later one");
  end("refused draws");

  const bool bad = atomic_load_explicit(&g_failed, memory_order_relaxed) != 0u;
  printf(bad ? "FAIL buffer_made_once\n" : "PASS buffer_made_once\n");
  return bad ? 1 : 0;
}

#include "arts/runtime_state.h"
#include "arts/system/shutdown.h"
#include "arts/system/threads.h"
unsigned int arts_global_rank_id = 0;
#include "counter_stubs.h"
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  exit(rc ? rc : 1);
}
bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *raddr,
                         uint64_t *rkey) {
  (void)len;
  *raddr = (uint64_t)(uintptr_t)p;
  *rkey = 1;
  return true;
}
uint64_t arts_net_rdzv_txid_next(void) { return 1; }
