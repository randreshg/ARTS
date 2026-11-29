/* SPDX-License-Identifier: Apache-2.0
 *
 * The home's destroy round under real threads (coherence.h).  Every unit a
 * round owes is consumed by one decrement of its due word, made by the frame
 * that started the round or by the frame of an answer.  The decrement that
 * takes the word from 1 to 0 ends the round and drops its count of the
 * descriptor, which can be the descriptor's last; a decrement that leaves the
 * word above zero is its frame's last use of the descriptor, because the
 * last unit can be consumed at once on another thread.
 *
 * The round's own source is compiled in (its begin, charge and finish, the
 * answer's body, the settle counts and, where the tree keeps one, the
 * retired-home registry), with the control block's.  The retire is the route
 * table's single flight on one descriptor.  A home's deleter does what a full
 * home's destructor does for the registry, then fills the descriptor.
 *
 * Rendezvous.  The frame thread starts a round with two notices, consumes its
 * own unit and lets go of the descriptor, so the round's count is the only
 * one left and the round owes exactly the two answers.  Two answer threads,
 * both parked on one word, are let go by one store and consume the last two
 * units against each other.  One of them ends the round: the deleter runs
 * once, on that thread, inside its frame, and no other step ends it.  The
 * deleter fills the descriptor and keeps it (poisoned under the address
 * sanitizer) until both answers returned, when the fill must be whole: the
 * other answer's frame wrote nothing after its decrement, and a read it made
 * there is a race with the fill, which the thread sanitizer reports whatever
 * the order the two ran in.  A decrement that lost the other's leaves the
 * round open, so the deleter never runs.
 *
 * Stress.  Two frame threads start rounds of zero to three notices each and
 * hand the tokens to answer threads through a queue (a message's delivery is
 * happens-before); the answers and the frame's own finish race for each
 * round's last unit while the frame still holds its own count, as a destroy
 * frame does.  The deleter fills the descriptor and frees it.
 *
 * At the end every home's deleter ran exactly once, the settle counts are
 * balanced, every list entry reads cleared and its own thread's prune frees
 * it, and no runtime allocation is left.
 *
 * Arguments: [rendezvous rounds [stress rounds per frame thread [answer
 * threads]]] (4000, 20000, 3).
 *
 * PURE test: no arts_rt, no ports.
 */
#include "coherence/destroy.c"
#include "utils/shared.c"

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#endif

unsigned int arts_global_rank_id = 0u;
unsigned int arts_global_rank_count = 4u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"

static void fail(const char *what) {
  printf("FAIL destroy_round_mt: %s\n", what);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL destroy_round_mt: the runtime aborted\n");
  fflush(stdout);
  _exit(rc ? rc : 1);
}

/* The runtime's allocations not yet freed. */
static _Atomic(long) g_live_allocs;
void *arts_malloc(size_t n) {
  (void)atomic_fetch_add_explicit(&g_live_allocs, 1, memory_order_relaxed);
  return malloc(n);
}
void *arts_calloc(size_t n, size_t s) {
  (void)atomic_fetch_add_explicit(&g_live_allocs, 1, memory_order_relaxed);
  return calloc(n, s);
}
void arts_free(void *p) {
  if (p != NULL) {
    (void)atomic_fetch_sub_explicit(&g_live_allocs, 1, memory_order_relaxed);
  }
  free(p);
}

#if !defined(ARTS_VALIDITY_FLUSH)
/* The homes here start no round but the destroy's. */
unsigned int arts_db_home_open_rows(struct arts_db_s *db) {
  (void)db;
  return 0u;
}
#endif

/* The route table's single flight on one descriptor: the first retire clears
 * the control block's tag and drops the install's reference. */
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  if (arts_shared_tag(cb) != (uint64_t)key) {
    return false;
  }
  arts_shared_set_tag(cb, 0u);
  arts_shared_ptr_t r = cb;
  arts_shared_release(&r);
  return true;
}

/* Thread ids.  A frame thread lists the homes whose round it started on its
 * own list; an answer thread starts no round. */
#define RENDEZVOUS_FRAME 0u
#define STRESS_FRAMES 2u
#define STRESS_FRAME_FIRST 1u
#define LISTS (STRESS_FRAME_FIRST + STRESS_FRAMES)
#define ANSWER_FIRST 16u

#define FILL 0xA5

static _Atomic(uint64_t) g_deleted;

/* A home as its install leaves it: the control block's first reference is the
 * install's, which the retire drops, and *pin is the count the frame that
 * destroys it runs under. */
static struct arts_db_s *home_make(arts_guid_t guid, void (*deleter)(void *),
                                   arts_shared_ptr_t *pin) {
  void *mem = NULL;
  if (posix_memalign(&mem, 64, sizeof(struct arts_db_s)) != 0) {
    fail("no memory for a descriptor");
  }
  struct arts_db_s *db = (struct arts_db_s *)mem;
  memset(db, 0, sizeof(*db));
  db->db_type = ARTS_DB;
  db->cache.db_guid = guid;
  arts_db_destroy_round_init(db);
  arts_shared_ptr_t cb = arts_shared_make(db, deleter);
  arts_shared_set_tag(cb, (uint64_t)guid);
  db->self_cb = cb;
  *pin = arts_shared_copy(cb);
  return db;
}

static void home_ended(struct arts_db_s *db) {
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_clear(db);
#endif
  (void)atomic_fetch_add_explicit(&g_deleted, 1u, memory_order_relaxed);
  memset(db, FILL, sizeof(*db));
}

static void spin(unsigned int *spins) {
  if (++*spins == 1024u) {
    *spins = 0u;
    (void)sched_yield();
  }
}

/* ---- the rendezvous ---- */

/* The round the two answers race on.  The frame thread writes the token and
 * the name, then release-stores the round's number into g_go; an answer
 * thread acquire-loads g_go and reads them.  Each answer thread adds one to
 * g_answered (release) once its frame returned, and the frame thread
 * acquire-loads it, so what both answers did is ordered before what the
 * frame thread then reads. */
#define RENDEZVOUS_STOP UINT64_MAX
static _Atomic(uint64_t) g_go;
static uint64_t g_round_token;
static arts_guid_t g_round_guid;
static _Atomic(uint64_t) g_parked;
static _Atomic(uint64_t) g_answered;
/* The descriptor the deleter filled and kept, and the thread it ran on. */
static _Atomic(struct arts_db_s *) g_kept;
static _Atomic(unsigned int) g_kept_by;

static void rendezvous_deleter(void *p) {
  struct arts_db_s *db = (struct arts_db_s *)p;
  home_ended(db);
#if defined(__SANITIZE_ADDRESS__)
  ASAN_POISON_MEMORY_REGION(db, sizeof(*db));
#endif
  atomic_store_explicit(&g_kept_by, arts_thread_info.thread_id,
                        memory_order_relaxed);
  if (atomic_exchange_explicit(&g_kept, db, memory_order_acq_rel) != NULL) {
    fail("rendezvous: a second deleter ran before the round was judged");
  }
}

static void *rendezvous_answerer(void *arg) {
  arts_thread_info.thread_id = (unsigned int)(uintptr_t)arg;
  (void)atomic_fetch_add_explicit(&g_parked, 1u, memory_order_release);
  uint64_t seen = 0u;
  for (;;) {
    uint64_t go;
    unsigned int spins = 0u;
    while ((go = atomic_load_explicit(&g_go, memory_order_acquire)) == seen) {
      spin(&spins);
    }
    if (go == RENDEZVOUS_STOP) {
      return NULL;
    }
    seen = go;
    struct arts_db_cache_destroy_args_s a = {
        .db_guid = g_round_guid,
        .home_token = g_round_token,
        .sender = 1u,
    };
    arts_handler_db_cache_destroy_ack(&a);
    (void)atomic_fetch_add_explicit(&g_answered, 1u, memory_order_release);
  }
}

static void rendezvous(unsigned int rounds) {
  pthread_t t[2];
  unsigned int last_by[2] = {0u, 0u};
  unsigned int spins = 0u;
  arts_thread_info.thread_id = RENDEZVOUS_FRAME;
  for (unsigned int i = 0; i < 2u; i++) {
    if (pthread_create(&t[i], NULL, rendezvous_answerer,
                       (void *)(uintptr_t)(ANSWER_FIRST + i)) != 0) {
      fail("rendezvous: no answer thread");
    }
  }
  while (atomic_load_explicit(&g_parked, memory_order_acquire) != 2u) {
    spin(&spins);
  }
  for (uint64_t n = 1u; n <= rounds; n++) {
    arts_guid_t guid =
        ARTS_GUID_MAKE(ARTS_GUID_DB, 0u, ARTS_GUID_DB_KEY(1u, n));
    arts_shared_ptr_t pin;
    struct arts_db_s *db = home_make(guid, rendezvous_deleter, &pin);
    if (!arts_db_destroy_begin(db)) {
      fail("rendezvous: the only retire lost");
    }
    uint64_t token = arts_db_destroy_charge(db);
    if (arts_db_destroy_charge(db) != token) {
      fail("rendezvous: a home's token changed between two charges");
    }
    arts_db_destroy_finish(db);
    arts_shared_release(&pin);
    /* The round's count keeps the descriptor: two answers are owed. */
    if (atomic_load_explicit(&db->destroy_round.due, memory_order_relaxed) !=
            2u ||
        atomic_load_explicit(&g_deleted, memory_order_relaxed) != n - 1u) {
      fail("rendezvous: the frame's finish did not leave the two answers' "
           "units");
    }
#ifdef ARTS_RETIRED_HOME_REGISTRY
    if (arts_db_retired_home_probe(RENDEZVOUS_FRAME, guid).named != 1u) {
      fail("rendezvous: the open round's home is not listed");
    }
#endif
    g_round_token = token;
    g_round_guid = guid;
    atomic_store_explicit(&g_go, n, memory_order_release);
    while (atomic_load_explicit(&g_answered, memory_order_acquire) != 2u * n) {
      spin(&spins);
    }
    struct arts_db_s *kept =
        atomic_exchange_explicit(&g_kept, NULL, memory_order_acq_rel);
    if (kept == NULL) {
      fail("rendezvous: two answers consumed the last two units and the round "
           "did not end");
    }
    if (kept != db ||
        atomic_load_explicit(&g_deleted, memory_order_relaxed) != n) {
      fail("rendezvous: the deleter did not run exactly once on the round's "
           "home");
    }
    unsigned int by = atomic_load_explicit(&g_kept_by, memory_order_relaxed);
    if (by != ANSWER_FIRST && by != ANSWER_FIRST + 1u) {
      fail("rendezvous: the round's count was dropped outside an answer's "
           "frame");
    }
    last_by[by - ANSWER_FIRST]++;
    unsigned char *bytes = (unsigned char *)kept;
#if defined(__SANITIZE_ADDRESS__)
    ASAN_UNPOISON_MEMORY_REGION(bytes, sizeof(*kept));
#endif
    for (size_t k = 0; k < sizeof(*kept); k++) {
      if (bytes[k] != FILL) {
        fail("rendezvous: a frame wrote the descriptor after its last count "
             "was dropped");
      }
    }
    free(kept);
#ifdef ARTS_DEBUG_LANDING_BALANCE
    if (arts_db_destroy_rounds_started() != n ||
        arts_db_destroy_rounds_outstanding() != 0) {
      fail("rendezvous: the rounds started or outstanding are off");
    }
#endif
#ifdef ARTS_RETIRED_HOME_REGISTRY
    struct arts_db_retired_home_probe_s p =
        arts_db_retired_home_probe(RENDEZVOUS_FRAME, guid);
    if (p.nodes != 1u || p.cleared != 1u || p.named != 0u) {
      fail("rendezvous: the gone home's list entry does not read cleared");
    }
    arts_db_retired_home_prune();
    if (arts_db_retired_home_probe(RENDEZVOUS_FRAME, guid).nodes != 0u) {
      fail("rendezvous: the prune left a cleared entry on the list");
    }
#endif
  }
  atomic_store_explicit(&g_go, RENDEZVOUS_STOP, memory_order_release);
  for (unsigned int i = 0; i < 2u; i++) {
    (void)pthread_join(t[i], NULL);
  }
  printf("     rendezvous: %u rounds, the last unit taken by one answer "
         "thread %u times and by the other %u times\n",
         rounds, last_by[0], last_by[1]);
}

/* ---- the stress ---- */

static void stress_deleter(void *p) {
  struct arts_db_s *db = (struct arts_db_s *)p;
  home_ended(db);
  free(db);
}

/* The wire: tokens in flight, each delivered once. */
#define WIRE_CAP 4096u
static struct {
  uint64_t token;
  arts_guid_t guid;
} g_wire[WIRE_CAP];
static unsigned int g_wire_head, g_wire_tail;
static bool g_wire_closed;
static pthread_mutex_t g_wire_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wire_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_wire_space = PTHREAD_COND_INITIALIZER;

static void wire_send(uint64_t token, arts_guid_t guid) {
  (void)pthread_mutex_lock(&g_wire_lock);
  while (g_wire_tail - g_wire_head == WIRE_CAP) {
    (void)pthread_cond_wait(&g_wire_space, &g_wire_lock);
  }
  g_wire[g_wire_tail % WIRE_CAP].token = token;
  g_wire[g_wire_tail % WIRE_CAP].guid = guid;
  g_wire_tail++;
  (void)pthread_cond_signal(&g_wire_ready);
  (void)pthread_mutex_unlock(&g_wire_lock);
}

static void *stress_answerer(void *arg) {
  arts_thread_info.thread_id = (unsigned int)(uintptr_t)arg;
  for (;;) {
    (void)pthread_mutex_lock(&g_wire_lock);
    while (g_wire_head == g_wire_tail && !g_wire_closed) {
      (void)pthread_cond_wait(&g_wire_ready, &g_wire_lock);
    }
    if (g_wire_head == g_wire_tail) {
      (void)pthread_mutex_unlock(&g_wire_lock);
      return NULL;
    }
    struct arts_db_cache_destroy_args_s a = {
        .db_guid = g_wire[g_wire_head % WIRE_CAP].guid,
        .home_token = g_wire[g_wire_head % WIRE_CAP].token,
        .sender = 1u,
    };
    g_wire_head++;
    (void)pthread_cond_signal(&g_wire_space);
    (void)pthread_mutex_unlock(&g_wire_lock);
    arts_handler_db_cache_destroy_ack(&a);
  }
}

struct stress_frame_s {
  unsigned int thread_id;
  unsigned int rounds;
};

static void *stress_framer(void *arg) {
  const struct stress_frame_s *f = (const struct stress_frame_s *)arg;
  arts_thread_info.thread_id = f->thread_id;
  for (unsigned int i = 0; i < f->rounds; i++) {
    arts_guid_t guid = ARTS_GUID_MAKE(
        ARTS_GUID_DB, 0u,
        ARTS_GUID_DB_KEY(1u, ((uint64_t)f->thread_id << 32) + i + 1u));
    /* The frame's own count, held across its finish. */
    arts_shared_ptr_t pin;
    struct arts_db_s *db = home_make(guid, stress_deleter, &pin);
    if (!arts_db_destroy_begin(db)) {
      fail("stress: the only retire lost");
    }
    for (unsigned int r = 0; r < i % 4u; r++) {
      wire_send(arts_db_destroy_charge(db), guid);
    }
    arts_db_destroy_finish(db);
    arts_shared_release(&pin);
  }
  return NULL;
}

#define MAX_ANSWERERS 16u

static void stress(unsigned int rounds, unsigned int answerers) {
  pthread_t f[STRESS_FRAMES], a[MAX_ANSWERERS];
  struct stress_frame_s fa[STRESS_FRAMES];
  for (unsigned int i = 0; i < answerers; i++) {
    if (pthread_create(&a[i], NULL, stress_answerer,
                       (void *)(uintptr_t)(ANSWER_FIRST + i)) != 0) {
      fail("stress: no answer thread");
    }
  }
  for (unsigned int i = 0; i < STRESS_FRAMES; i++) {
    fa[i].thread_id = STRESS_FRAME_FIRST + i;
    fa[i].rounds = rounds;
    if (pthread_create(&f[i], NULL, stress_framer, &fa[i]) != 0) {
      fail("stress: no frame thread");
    }
  }
  for (unsigned int i = 0; i < STRESS_FRAMES; i++) {
    (void)pthread_join(f[i], NULL);
  }
  (void)pthread_mutex_lock(&g_wire_lock);
  g_wire_closed = true;
  (void)pthread_cond_broadcast(&g_wire_ready);
  (void)pthread_mutex_unlock(&g_wire_lock);
  for (unsigned int i = 0; i < answerers; i++) {
    (void)pthread_join(a[i], NULL);
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  /* The joins order each list's last link before this thread, which prunes
   * it in its owner's place. */
  for (unsigned int i = 0; i < STRESS_FRAMES; i++) {
    unsigned int t = STRESS_FRAME_FIRST + i;
    struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(t, 0u);
    if (p.nodes != p.cleared) {
      fail("stress: a gone home's list entry does not read cleared");
    }
    arts_thread_info.thread_id = t;
    arts_db_retired_home_prune();
    if (arts_db_retired_home_probe(t, 0u).nodes != 0u) {
      fail("stress: the prune left a cleared entry on a list");
    }
  }
  arts_thread_info.thread_id = RENDEZVOUS_FRAME;
#endif
}

int main(int argc, char **argv) {
  unsigned int rendezvous_rounds =
      argc > 1 ? (unsigned int)strtoul(argv[1], NULL, 10) : 4000u;
  unsigned int stress_rounds =
      argc > 2 ? (unsigned int)strtoul(argv[2], NULL, 10) : 20000u;
  unsigned int answerers =
      argc > 3 ? (unsigned int)strtoul(argv[3], NULL, 10) : 3u;
  if (answerers == 0u || answerers > MAX_ANSWERERS) {
    fail("the answer threads are 1 to 16");
  }
  setvbuf(stdout, NULL, _IONBF, 0);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(LISTS);
#endif
  rendezvous(rendezvous_rounds);
  stress(stress_rounds, answerers);
  uint64_t homes =
      (uint64_t)rendezvous_rounds + STRESS_FRAMES * (uint64_t)stress_rounds;
  uint64_t deleted = atomic_load_explicit(&g_deleted, memory_order_relaxed);
  if (deleted != homes) {
    printf("FAIL destroy_round_mt: %llu deleters ran for %llu homes\n",
           (unsigned long long)deleted, (unsigned long long)homes);
    return 1;
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_started() != homes ||
      arts_db_destroy_rounds_outstanding() != 0) {
    printf("FAIL destroy_round_mt: %llu rounds started for %llu homes, %lld "
           "outstanding\n",
           (unsigned long long)arts_db_destroy_rounds_started(),
           (unsigned long long)homes,
           (long long)arts_db_destroy_rounds_outstanding());
    return 1;
  }
#endif
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_reclaim();
#endif
  long live = atomic_load_explicit(&g_live_allocs, memory_order_relaxed);
  if (live != 0) {
    printf("FAIL destroy_round_mt: %ld runtime allocations left\n", live);
    return 1;
  }
  printf("PASS destroy_round_mt: %u rendezvous rounds, %u stress rounds on "
         "each of %u frame threads, %u answer threads\n",
         rendezvous_rounds, stress_rounds, STRESS_FRAMES, answerers);
  return 0;
}
