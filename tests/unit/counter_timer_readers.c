/******************************************************************************
** Copyright 2019 Battelle Memorial Institute
** Licensed under the Apache License, Version 2.0
******************************************************************************/

/* counter_timer_readers — a timer read by other threads while its thread
 * starts and stops it.
 *
 * One thread, the owner, starts and stops a timer TURNS times, holding it a
 * few clock readings each time and leaving it stopped as long; READERS
 * threads read its value throughout.  Checked:
 *   - no value is smaller than one any reader held before the call: each
 *     reader publishes what it read, and loads the largest published value
 *     before it reads;
 *   - no value is less than what the owner had measured inside its calls,
 *     the open interval so far included, when the reading began; none exceeds
 *     the time since the test began; and after the owner's last stop none
 *     exceeds its intervals as measured outside each pair of calls.  These
 *     bounds compare clock readings of different threads, which the monotonic
 *     clock keeps in order; the first check compares none.
 *
 * Then a stop and a start of the timer between a reading's load of the count
 * and its load of the start: the two lie on two pages, each load of a page
 * taken from the process faults, and the handler of the second fault makes the
 * moves.  A reading that ignored the timer's sequence would add the time since
 * the new start to the count from before the stop, and lack the interval
 * between them.
 *
 * Then an owner held at the clock read of a start: a reading made meanwhile
 * waits, and what it returns counts nothing from before the start's clock.  A
 * start that read its clock before it marked the timer as moving would leave
 * the reading the state from before the start, to return at once.
 *
 * Then states of a counter set by hand, each of which a schedule reaches only
 * now and then:
 *   - a timer stopped with less than a reading returned while it ran, as a
 *     stop that took its clock before the reading did leaves it, and a timer
 *     whose start lies ahead of the reader's clock: a reading returns no less
 *     than the one before;
 *   - a sequence left odd, as a thread that ended inside a move of its timer
 *     leaves it: a reading comes back once the reader's wait is over, and no
 *     later, with the count or the largest value returned before.
 *
 * The timer functions need no runtime, so the checks run before arts_rt; the
 * runtime is still started, by an EDT that prints the verdict and ends the
 * run, so this registers as a runtime test.
 */

#include "arts.h"
#include "arts/counter/counter.h"
#include "arts/utils/stdatomic_compat.h"

#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "../test_failure_status.h"

#define READERS 3
#define TURNS 200000

static arts_counter_t g_timer;
static _Atomic(uint64_t) g_seen; /* its readers' word */
static _Atomic(unsigned int) g_done;
/* The largest value any reader has read; a reader raises it (release) after
 * its call and loads it (acquire) before the next. */
static _Atomic(uint64_t) g_largest;
static uint64_t g_t0;
/* The least the timer holds: the owner's intervals measured inside each pair
 * of calls, the open one up to the owner's last clock reading (release; a
 * reader's acquire load of it orders the reading after that instant). */
static _Atomic(uint64_t) g_inner;
/* The most it holds once the owner is done: the intervals measured outside
 * each pair of calls.  Written by the owner before it sets g_done (release). */
static uint64_t g_outer;

static uint64_t now_ns(void) {
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void *owner(void *arg) {
  (void)arg;
  uint64_t outer = 0;
  uint64_t inner = 0;
  for (unsigned int i = 0; i < TURNS; i++) {
    uint64_t a = now_ns();
    arts_counter_timer_start(&g_timer);
    uint64_t b = now_ns();
    for (unsigned int k = 0; k < (i & 7u); k++) {
      atomic_store_explicit(&g_inner, inner + (now_ns() - b),
                            memory_order_release);
    }
    uint64_t c = now_ns();
    arts_counter_timer_end(&g_timer);
    uint64_t d = now_ns();
    outer += d - a;
    inner += c - b;
    atomic_store_explicit(&g_inner, inner, memory_order_release);
    for (unsigned int k = 0; k < ((i >> 3) & 7u); k++) {
      (void)now_ns();
    }
  }
  g_outer = outer;
  atomic_store_explicit(&g_done, 1u, memory_order_release);
  return NULL;
}

static void *reader(void *arg) {
  unsigned long id = (unsigned long)arg;
  uint64_t last = 0;
  uint64_t reads = 0;
  for (;;) {
    unsigned int done = atomic_load_explicit(&g_done, memory_order_acquire);
    uint64_t before = atomic_load_explicit(&g_largest, memory_order_acquire);
    uint64_t inner = atomic_load_explicit(&g_inner, memory_order_acquire);
    uint64_t v = arts_counter_value(&g_timer, &g_seen);
    uint64_t t = now_ns();
    reads++;
    if (v < before) {
      printf("FAIL counter_timer_readers: reader %lu read %llu after %llu "
             "(read %llu)\n",
             id, (unsigned long long)v, (unsigned long long)before,
             (unsigned long long)reads);
      arts_test_fail();
      return NULL;
    }
    if (v < inner || v > t - g_t0) {
      printf("FAIL counter_timer_readers: reader %lu read %llu ns, %llu ns "
             "after the test began, of a timer that held %llu ns (read %llu)\n",
             id, (unsigned long long)v, (unsigned long long)(t - g_t0),
             (unsigned long long)inner, (unsigned long long)reads);
      arts_test_fail();
      return NULL;
    }
    while (before < v && !atomic_compare_exchange_weak_explicit(
                             &g_largest, &before, v, memory_order_release,
                             memory_order_relaxed)) {
    }
    last = v;
    if (done != 0u) {
      break;
    }
  }
  if (last > g_outer) {
    printf("FAIL counter_timer_readers: reader %lu's last value %llu exceeds "
           "the owner's intervals, %llu\n",
           id, (unsigned long long)last, (unsigned long long)g_outer);
    arts_test_fail();
  }
  return NULL;
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    printf("PASS counter_timer_readers\n");
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)arts_edt_create(
      finale, 0, NULL, 0, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
}

/* State of a timer, by hand: what `seq`, `start` and `count` hold. */
static void set_timer(arts_counter_t *c, uint64_t seq, uint64_t start,
                      uint64_t count) {
  atomic_store_explicit(&c->seq, seq, memory_order_relaxed);
  atomic_store_explicit(&c->start, start, memory_order_relaxed);
  atomic_store_explicit(&c->count, count, memory_order_relaxed);
}

static void check_no_less(const arts_counter_t *c, _Atomic(uint64_t) *seen,
                          uint64_t before, const char *what) {
  uint64_t v = arts_counter_value(c, seen);
  if (v < before) {
    printf("FAIL counter_timer_readers: %s read %llu after %llu\n", what,
           (unsigned long long)v, (unsigned long long)before);
    arts_test_fail();
  }
}

/* A thread sanitizer performs the atomic accesses inside its own runtime,
 * where a fault's handler cannot make more of them. */
#if defined(__SANITIZE_THREAD__)
#define FAULTING_LOADS 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define FAULTING_LOADS 0
#endif
#endif
#ifndef FAULTING_LOADS
#define FAULTING_LOADS 1
#endif

#if FAULTING_LOADS
static char *g_pages; /* the count ends the first, the rest is in the second */
static size_t g_page;
static arts_counter_t *g_split;
static volatile sig_atomic_t g_faults;

static void on_fault(int sig, siginfo_t *info, void *context) {
  (void)context;
  const char *at = (const char *)info->si_addr;
  if (g_faults == 0 && at >= g_pages && at < g_pages + g_page) {
    (void)mprotect(g_pages, g_page, PROT_READ | PROT_WRITE);
    (void)mprotect(g_pages + g_page, g_page, PROT_NONE);
  } else if (g_faults == 1 && at >= g_pages + g_page &&
             at < g_pages + 2 * g_page) {
    (void)mprotect(g_pages + g_page, g_page, PROT_READ | PROT_WRITE);
    arts_counter_timer_end(g_split);
    arts_counter_timer_start(g_split);
  } else {
    (void)signal(sig, SIG_DFL); /* no fault of this check's: it recurs */
    return;
  }
  g_faults++;
}

static void check_move_between_loads(void) {
  g_page = (size_t)sysconf(_SC_PAGESIZE);
  g_pages = mmap(NULL, 2 * g_page, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (g_pages == MAP_FAILED) {
    printf("FAIL counter_timer_readers: no two pages\n");
    arts_test_fail();
    return;
  }
  g_split =
      (arts_counter_t *)(g_pages + g_page - offsetof(arts_counter_t, start));
  struct sigaction act = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO};
  struct sigaction old;
  (void)sigemptyset(&act.sa_mask);
  (void)sigaction(SIGSEGV, &act, &old);
  arts_counter_timer_start(g_split);
  const uint64_t since = now_ns();
  uint64_t held;
  while ((held = now_ns() - since) < 1000000u) {
  }
  (void)mprotect(g_pages, g_page, PROT_NONE);
  _Atomic(uint64_t) seen = 0;
  uint64_t v = arts_counter_value(g_split, &seen);
  (void)sigaction(SIGSEGV, &old, NULL);
  if (g_faults != 2 || v < held) {
    printf("FAIL counter_timer_readers: a timer that held %llu ns and moved "
           "inside the reading read %llu (%d faults)\n",
           (unsigned long long)held, (unsigned long long)v, (int)g_faults);
    arts_test_fail();
  }
  (void)munmap(g_pages, 2 * g_page);
}
#endif

/* A thread sanitizer's runtime reads clocks of its own, so the held checks
 * run only where the faulting ones do. */
#if FAULTING_LOADS
static _Thread_local int t_owner_hold; /* this thread's next read is held */
static _Thread_local int t_reader;     /* this thread's reads are counted */
static _Atomic(unsigned int) g_held;
static _Atomic(unsigned int) g_release;
static _Atomic(unsigned int) g_reader_clocks;
static _Atomic(unsigned int) g_returned;

/* Every clock read of the process, the runtime's included. */
int clock_gettime(clockid_t clock, struct timespec *ts) {
  if (t_owner_hold != 0) {
    t_owner_hold = 0;
    atomic_store_explicit(&g_held, 1u, memory_order_release);
    while (atomic_load_explicit(&g_release, memory_order_acquire) == 0u) {
    }
  }
  if (t_reader != 0) {
    atomic_fetch_add_explicit(&g_reader_clocks, 1u, memory_order_release);
  }
  return (int)syscall(SYS_clock_gettime, clock, ts);
}

struct held_start {
  arts_counter_t timer;
  _Atomic(uint64_t) seen; /* its readers' word */
  uint64_t value;         /* what the reading returned */
};

static void *held_owner(void *arg) {
  t_owner_hold = 1;
  arts_counter_timer_start(&((struct held_start *)arg)->timer);
  return NULL;
}

static void *held_reader(void *arg) {
  struct held_start *h = (struct held_start *)arg;
  t_reader = 1;
  h->value = arts_counter_value(&h->timer, &h->seen);
  t_reader = 0;
  atomic_store_explicit(&g_returned, 1u, memory_order_release);
  return NULL;
}

static void check_held_start(void) {
  struct held_start h = {0};
  const uint64_t before = 7u; /* what the timer held before the start */
  atomic_store_explicit(&h.timer.count, before, memory_order_relaxed);
  pthread_t own;
  pthread_t read;
  (void)pthread_create(&own, NULL, held_owner, &h);
  while (atomic_load_explicit(&g_held, memory_order_acquire) == 0u) {
  }
  const uint64_t asked = now_ns();
  (void)pthread_create(&read, NULL, held_reader, &h);
  /* A waiting reading reads the clock once a turn; one that does not wait
   * returns. */
  while (atomic_load_explicit(&g_returned, memory_order_acquire) == 0u &&
         atomic_load_explicit(&g_reader_clocks, memory_order_acquire) < 3u) {
  }
  const unsigned int early =
      atomic_load_explicit(&g_returned, memory_order_acquire);
  const uint64_t released = now_ns();
  atomic_store_explicit(&g_release, 1u, memory_order_release);
  (void)pthread_join(read, NULL);
  const uint64_t after = now_ns();
  (void)pthread_join(own, NULL);
  /* A reading that waited its whole bound returns without the open interval,
   * which it may: a run whose main thread was away that long shows nothing. */
  if (early != 0u && released - asked >= ARTS_COUNTER_READ_WAIT_NS) {
    return;
  }
  if (early != 0u) {
    printf("FAIL counter_timer_readers: a reading returned %llu while the "
           "owner was held at the clock read of a start\n",
           (unsigned long long)h.value);
    arts_test_fail();
    return;
  }
  if (h.value < before || h.value - before > after - released) {
    printf("FAIL counter_timer_readers: a reading across a held start "
           "returned %llu, %llu ns after the release\n",
           (unsigned long long)h.value, (unsigned long long)(after - released));
    arts_test_fail();
  }
}
#endif

static void check_short_stop(void) {
  arts_counter_t c = {0};
  _Atomic(uint64_t) seen = 0;
  set_timer(&c, 2u, now_ns() - 1000000000ull, 5u);
  uint64_t open = arts_counter_value(&c, &seen);
  if (open < 1000000005ull) {
    printf("FAIL counter_timer_readers: a second's open interval read %llu\n",
           (unsigned long long)open);
    arts_test_fail();
  }
  set_timer(&c, 4u, 0u, 1000000000ull);
  check_no_less(&c, &seen, open, "a timer stopped short of a reading");
  set_timer(&c, 6u, now_ns() + 3600000000000ull, 1000000000ull);
  check_no_less(&c, &seen, open, "a timer started ahead of the reader's clock");
}

static void check_left_odd(void) {
  arts_counter_t c = {0};
  _Atomic(uint64_t) seen = 0;
  set_timer(&c, 1u, now_ns(), 123u);
  for (uint64_t want = 123u; want <= 456u; want += 333u) {
    uint64_t t0 = now_ns();
    uint64_t v = arts_counter_value(&c, &seen);
    uint64_t waited = now_ns() - t0;
    if (v != want || waited < ARTS_COUNTER_READ_WAIT_NS ||
        waited > 4u * ARTS_COUNTER_READ_WAIT_NS) {
      printf("FAIL counter_timer_readers: a counter left odd read %llu, not "
             "%llu, after %llu ns\n",
             (unsigned long long)v, (unsigned long long)want,
             (unsigned long long)waited);
      arts_test_fail();
    }
    atomic_store_explicit(&seen, 456u, memory_order_relaxed);
  }
}

int main(int argc, char **argv) {
  pthread_t readers[READERS];
  pthread_t own;
  g_t0 = now_ns();
  for (unsigned long r = 0; r < READERS; r++) {
    (void)pthread_create(&readers[r], NULL, reader, (void *)r);
  }
  (void)pthread_create(&own, NULL, owner, NULL);
  (void)pthread_join(own, NULL);
  for (unsigned long r = 0; r < READERS; r++) {
    (void)pthread_join(readers[r], NULL);
  }
#if FAULTING_LOADS
  check_move_between_loads();
  check_held_start();
#endif
  check_short_stop();
  check_left_odd();
  return arts_rt(argc, argv);
}
