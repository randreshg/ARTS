/* Slot reclamation under concurrent duplicate destroy, churn, and the two
 * ingredients an identity confusion needs:
 *
 *  - duplicate destroys of one GUID (designed-in legal traffic), racing
 *    installs whose slots recycle fast (32 slots total);
 *  - RE-RESERVATIONS of already-destroyed GUIDs (a late message for a dead
 *    GUID legally re-enters the table as a value-less reservation), which is
 *    what lets a freed slot return to a previously observed key while a
 *    reader is between its value load and its identity check;
 *  - readers looking up a GUID that is being destroyed and whose slot is
 *    being recycled underneath them.
 *
 * Oracles (all derived from the public contract, none from comments):
 *  O1  a cb deleter must not run for an object whose owner never asked for a
 *      destroy                        -> "duplicate destroy freed a stranger"
 *  O2  right after an install returns a handle, lookup(g) must find that
 *      object                          -> "stale key=0 orphaned a live install"
 *  O3  lookup(g) must never return another GUID's object.
 */
#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 1;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(rc ? rc : 70);
}
void *arts_malloc(size_t s) { return malloc(s); }
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    return NULL;
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }
#ifdef ARTS_DEBUG_INJECTION
/* route_table.c's windows are scheduling-fuzz points in an injection tree. */
void arts_sched_fuzz_point(void) {}
#endif

struct arts_route_item_s;
struct arts_shared_s;
void arts_ooo_drain_on(struct arts_route_item_s *s, struct arts_shared_s *h) {
  (void)s;
  (void)h;
}
void arts_ooo_redrive_all(struct arts_route_item_s *s) { (void)s; }
void arts_ooo_free_all(struct arts_route_item_s *s) { (void)s; }

#include "../../libs/src/core/gas/guid.c"
#include "../../libs/src/core/gas/route_table.c"
#include "../../libs/src/core/utils/shared.c"

#include "counter_stubs.h"
#include "route_install_test.h"

/* Installs `obj` under `key` as the runtime's creates do: wrapped in its
 * control block, with a reference of the caller's own held across the
 * install.  A win returns that reference; a loss abandons the control block
 * (the object stays the caller's) and returns NULL. */
static arts_shared_ptr_t install_obj(void *obj, arts_guid_t key) {
  arts_shared_ptr_t cb =
      arts_route_table_make_handle(obj, key, ARTS_GUID_EVENT);
  arts_shared_ptr_t mine = arts_shared_copy(cb);
  if (install_if_absent(cb, key)) {
    return mine;
  }
  arts_shared_release(&mine);
  arts_shared_abandon(&cb);
  return NULL;
}

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

/* ---- oracles ---------------------------------------------------------- */
typedef struct {
  arts_guid_t guid;
  _Atomic(int) destroy_requested; /* owner armed a destroy for this object */
} obj_t;

static _Atomic(long) v_premature_free; /* O1 */
static _Atomic(long) v_orphaned;       /* O2 */
static _Atomic(long) v_crossguid;      /* O3 */
static _Atomic(long) n_installs;

static void test_deleter(void *p) {
  obj_t *o = (obj_t *)p;
  if (atomic_load_explicit(&o->destroy_requested, memory_order_acquire) == 0) {
    atomic_fetch_add_explicit(&v_premature_free, 1, memory_order_relaxed);
  }
  free(o);
}

/* ---- the race ---------------------------------------------------------- */
#define ROUNDS 20000
#define CHURN_THREADS 6
#define DEAD_RING 64

/* Node init of a rank whose minting threads are main (thread 0) and the
 * churners (threads 1..CHURN_THREADS), as the runtime runs it, each minting
 * thread owning its key counters.  Every route table is the one small table,
 * so every key shares its slots. */
static void rt_init(unsigned size, unsigned shift) {
  arts_thread_info.thread_id = 0;
  arts_node_info.total_thread_count = 1 + CHURN_THREADS;
  arts_node_info.keys =
      (uint64_t **)calloc(1 + CHURN_THREADS, sizeof(uint64_t *));
  arts_guid_node_geometry_init();
  arts_guid_key_generator_init();
  arts_route_table_node_init(size, shift);
  /* The tables alias one table: node cleanup would free it once per entry. */
  arts_route_table_t *table = arts_node_info.route_table[0];
  for (unsigned t = 1; t < arts_node_info.total_thread_count; t++) {
    arts_route_table_delete(arts_node_info.route_table[t]);
    arts_node_info.route_table[t] = table;
  }
}

static pthread_barrier_t bar;
static _Atomic(arts_guid_t) g_victim; /* the GUID both destroyers tear down */
static _Atomic(int) g_done;

/* Ring of recently destroyed GUIDs, fed by main (victims) and churn (a
 * sample); the late-messenger re-reserves them so dead keys keep re-entering
 * freed slots — the state a slot-word identity check cannot tell apart. */
static _Atomic(arts_guid_t) g_dead[DEAD_RING];
static _Atomic(unsigned) g_dead_w;

static void dead_push(arts_guid_t g) {
  unsigned w = atomic_fetch_add_explicit(&g_dead_w, 1, memory_order_relaxed);
  atomic_store_explicit(&g_dead[w % DEAD_RING], g, memory_order_release);
}

/* A late message for a destroyed GUID: reserve_or_lookup with no install.
 * Sweeps the ring continuously — reserving a GUID that is still live, or one
 * already re-reserved, just finds the existing slot, so the sweep keeps
 * re-reserving each ring GUID the instant its slot is returned while the
 * table's growth stays bounded by the distinct GUIDs ever pushed. */
static void *late_messenger(void *vp) {
  (void)vp;
  while (!atomic_load_explicit(&g_done, memory_order_acquire)) {
    for (int i = 0; i < DEAD_RING; i++) {
      arts_guid_t g =
          atomic_load_explicit(&g_dead[i], memory_order_acquire);
      if (g == 0) {
        continue;
      }
      arts_route_item_t *it = NULL;
      arts_route_table_reserve_or_lookup(g, &it);
    }
  }
  return NULL;
}

/* Reader racing the destroy+recycle: O3 across the full window of a lookup,
 * not only the instant after an install. */
static void *reader(void *vp) {
  (void)vp;
  while (!atomic_load_explicit(&g_done, memory_order_acquire)) {
    arts_guid_t g = atomic_load_explicit(&g_victim, memory_order_acquire);
    if (g == 0) {
      continue;
    }
    arts_shared_ptr_t h = arts_route_table_lookup(g);
    if (h) {
      obj_t *o = (obj_t *)arts_shared_get(h);
      if (o != NULL && o->guid != g) {
        atomic_fetch_add_explicit(&v_crossguid, 1, memory_order_relaxed);
      }
      arts_shared_release(&h);
    }
  }
  return NULL;
}

/* Two destroyer threads issue the SAME destroy concurrently, each a
 * key-addressed notice that looks the object up and retires the handle it
 * found.  Every duplicate CACHE_DESTROY / completion-vs-wire-destroy pair in
 * the runtime looks exactly like this. */
static void *destroyer(void *vp) {
  (void)vp;
  for (int r = 0; r < ROUNDS; r++) {
    pthread_barrier_wait(&bar);
    arts_guid_t g = atomic_load_explicit(&g_victim, memory_order_acquire);
    arts_shared_ptr_t h = arts_route_table_lookup(g);
    if (h != NULL) {
      (void)arts_route_table_set_destroyed_item(g, h);
      arts_shared_release(&h);
    }
    pthread_barrier_wait(&bar);
  }
  return NULL;
}

/* Churn: install a fresh GUID, immediately verify it is findable and is our
 * own object, then destroy it.  These are the "unrelated objects" whose slots
 * the duplicate destroy can land on. */
static void *churn(void *vp) {
  arts_thread_info.thread_id = (unsigned int)(uintptr_t)vp;
  arts_guid_key_generator_init();
  for (int r = 0; r < ROUNDS; r++) {
    pthread_barrier_wait(&bar);
    for (int k = 0; k < 4; k++) {
      arts_guid_t g = arts_guid_reserve(ARTS_GUID_EVENT, 0);
      obj_t *o = (obj_t *)calloc(1, sizeof(obj_t));
      o->guid = g;
      atomic_store_explicit(&o->destroy_requested, 0, memory_order_release);
      arts_shared_ptr_t ih = install_obj(o, g);
      if (ih == NULL) {
        free(o);
        continue;
      }
      atomic_fetch_add_explicit(&n_installs, 1, memory_order_relaxed);
      arts_shared_ptr_t h = arts_route_table_lookup(g);
      void *got = h ? arts_shared_get(h) : NULL;
      if (got == NULL) {
        atomic_fetch_add_explicit(&v_orphaned, 1, memory_order_relaxed);
      } else if (((obj_t *)got)->guid != g) {
        atomic_fetch_add_explicit(&v_crossguid, 1, memory_order_relaxed);
      }
      if (h) { arts_shared_release(&h); }
      atomic_store_explicit(&o->destroy_requested, 1, memory_order_release);
      (void)arts_route_table_set_destroyed_item(g, ih);
      arts_shared_release(&ih);
      if ((r & 15) == 0 && k == 0) {
        dead_push(g); /* sampled: keeps the reservation growth bounded */
      }
    }
    pthread_barrier_wait(&bar);
  }
  return NULL;
}

int main(void) {
  rt_init(4, 2); /* 4 buckets x 8 probes = 32 slots -> slots recycle fast */
  arts_route_table_register_deleter(ARTS_GUID_EVENT, test_deleter);

  pthread_t d[2], c[CHURN_THREADS], lm, rd[2];
  pthread_barrier_init(&bar, NULL, 2 + CHURN_THREADS + 1);
  for (int i = 0; i < 2; i++) { pthread_create(&d[i], NULL, destroyer, NULL); }
  for (int i = 0; i < CHURN_THREADS; i++) {
    pthread_create(&c[i], NULL, churn, (void *)(uintptr_t)(1 + i));
  }
  pthread_create(&lm, NULL, late_messenger, NULL);
  for (int i = 0; i < 2; i++) { pthread_create(&rd[i], NULL, reader, NULL); }

  for (int r = 0; r < ROUNDS; r++) {
    arts_guid_t g = arts_guid_reserve(ARTS_GUID_EVENT, 0);
    obj_t *o = (obj_t *)calloc(1, sizeof(obj_t));
    o->guid = g;
    atomic_store_explicit(&o->destroy_requested, 1, memory_order_release);
    arts_shared_ptr_t h = install_obj(o, g);
    arts_shared_release(&h);
    atomic_store_explicit(&g_victim, g, memory_order_release);
    /* Into the ring BEFORE it dies: the sweep then re-reserves this GUID the
     * moment the destroyers return its slot, while the readers are still
     * looking it up — the exact overlap an identity check must survive. */
    dead_push(g);
    pthread_barrier_wait(&bar);   /* destroyers + churn go */
    pthread_barrier_wait(&bar);   /* round end */
  }
  for (int i = 0; i < 2; i++) { pthread_join(d[i], NULL); }
  for (int i = 0; i < CHURN_THREADS; i++) { pthread_join(c[i], NULL); }
  atomic_store_explicit(&g_done, 1, memory_order_release);
  pthread_join(lm, NULL);
  for (int i = 0; i < 2; i++) { pthread_join(rd[i], NULL); }

  long p = atomic_load_explicit(&v_premature_free, memory_order_relaxed);
  long o2 = atomic_load_explicit(&v_orphaned, memory_order_relaxed);
  long x = atomic_load_explicit(&v_crossguid, memory_order_relaxed);
  for (unsigned t = 0; t <= CHURN_THREADS; t++) {
    free(arts_node_info.keys[t]);
  }
  free(arts_node_info.keys);
  arts_node_info.keys = NULL;
  arts_guid_generator_cleanup();
  printf("installs=%ld  O1 premature_free=%ld  O2 orphaned_install=%ld  "
         "O3 crossguid=%ld\n",
         atomic_load_explicit(&n_installs, memory_order_relaxed), p, o2, x);
  if (p || o2 || x) {
    printf("FAIL route_table_reclaim_dupdestroy\n");
    return 1;
  }
  printf("PASS route_table_reclaim_dupdestroy\n");
  return 0;
}
