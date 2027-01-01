/* SPDX-License-Identifier: Apache-2.0
 *
 * The store-to-load pairs of a closed grant word, raced by two threads
 * with nothing between their steps but a varying offset.  The grant plane
 * (coherence/grant.c with the retention's half and the two queues) is
 * compiled in; the write axis is the arm's own word and transitions, and the
 * wire is stubbed.
 *
 *   loop       {the write axis given back; the word read again}, in a write
 *              acquire that met a closed word, against {the word opened; the
 *              parked writers and the axis looked at}: the parked writer is
 *              woken, once, whichever side comes later
 *   give       (RETAIN) the same acquire against {the word emptied by the EDT
 *              that leaves with the right; the parked writers and the axis
 *              looked at}: the block is asked for, once, by whichever side
 *              comes later
 *   idle_edge  (PURGE, the home) {a request queued; the possession read}
 *              against {the possession set, the last hold's edge; the queue
 *              looked at}: the request is granted, once
 *   opened     (PURGE, the home) {a request of the home's own queued; the
 *              possession read} against {the right come with an EDT, the word
 *              opened; the queue looked at}: the parked writer runs beside the
 *              EDT, once
 *
 * With GRANT_LOOP_CONTROL the fences of the compiled sources are taken out.
 * The same rounds must then lose a writer or a request, in each of three
 * batches.  A control that loses none says that the loop does not reach the
 * window, and that the other program's silence is no evidence.
 *
 * On AMD64 a locked instruction orders what follows it whatever the source
 * says.  So in both programs a step on a word that nobody else can write then
 * is the release store it is to C11, and the fence alone orders it: the
 * give-back of the axis, the step that brings the right to a word that is 0
 * (opened), the one that opens a closed word, the exchange that empties it and
 * the one of the queue's tail, which has one writer a round.
 *
 * PURE test: no arts_rt, no ports.
 */
#include "arts/utils/stdatomic_compat.h"
#ifdef GRANT_LOOP_CONTROL
#undef atomic_thread_fence
#define atomic_thread_fence(order) atomic_signal_fence(order)
#endif

#include "arts/coherence/coherence.h"
#include <stdio.h>
#include <unistd.h>

/* The grant word's compare-and-swaps.  Nobody takes a hold of a closed word or
 * takes the right from it here, so the step that opens it meets no other. */
static bool word_step(_Atomic(unsigned int) *word, unsigned int *has,
                      unsigned int next) {
  if ((*has & ARTS_GRANT_CLOSED) != 0u && (next & ARTS_GRANT_CLOSED) == 0u) {
    if (atomic_load_explicit(word, memory_order_relaxed) != *has) {
      printf("FAIL grant_closed_word_loop: a closed word changed\n");
      fflush(stdout);
      _exit(1);
    }
    atomic_store_explicit(word, next, memory_order_release);
    return true;
  }
  return atomic_compare_exchange_strong_explicit(
      word, has, next, memory_order_acq_rel, memory_order_acquire);
}
#pragma push_macro("atomic_compare_exchange_strong_explicit")
#undef atomic_compare_exchange_strong_explicit
#define atomic_compare_exchange_strong_explicit(p, has, next, order, failed)   \
  word_step(p, has, next)
#include "coherence/grant.c"
#pragma pop_macro("atomic_compare_exchange_strong_explicit")
#include "coherence/grant_queue.c"
#ifdef ARTS_RETENTION_PURGE
#include "coherence/cut.c"
#include "coherence/grant_purge.c"
#else
#include "coherence/grant_retain.c"
#endif
/* An exchange as the release store it is to C11, for a word of one writer. */
#define PLAIN_EXCHANGE(p, v)                                                   \
  __extension__({                                                              \
    __typeof__(p) _p = (p);                                                    \
    __typeof__(v) _v = (v);                                                    \
    __auto_type _was = atomic_load_explicit(_p, memory_order_relaxed);         \
    atomic_store_explicit(_p, _v, memory_order_release);                       \
    _was;                                                                      \
  })
#ifndef ARTS_RETENTION_PURGE
#include "arts/coherence/move.h"
/* In both programs: the give's fence alone is then what orders its two steps.
 */
#pragma push_macro("atomic_exchange_explicit")
#undef atomic_exchange_explicit
#define atomic_exchange_explicit(p, v, order) PLAIN_EXCHANGE(p, v)
#include "coherence/grant_move.c"
#pragma pop_macro("atomic_exchange_explicit")
#endif
/* Last, since it changes what an exchange is from here on. */
#undef atomic_exchange_explicit
#define atomic_exchange_explicit(p, v, order) PLAIN_EXCHANGE(p, v)
#include "coherence/grantreq_queue.c"

#include "arts/system/shutdown.h"
#include <stdlib.h>
#include <string.h>

#include "counter_stubs.h"

#include "race_rounds.h"

#define HOME 0u
#define ASKER 1u
#ifdef GRANT_LOOP_CONTROL
#define NAME "grant_closed_word_loop_nofence"
#else
#define NAME "grant_closed_word_loop"
#endif

unsigned int arts_global_rank_id = HOME;
unsigned int arts_global_rank_count = 2u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL " NAME ": the runtime aborted\n");
  fflush(stdout);
  _exit(rc ? rc : 1);
}
void *arts_malloc(size_t n) { return malloc(n); }
void arts_free(void *p) { free(p); }
unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}
#ifdef ARTS_DEBUG_INJECTION
/* ARTS_SCHED_FUZZ, as the runtime reads it: the percentage of the points that
 * delay their thread. */
static unsigned int g_fuzz;
void arts_sched_fuzz_point(void) {
  static _Thread_local unsigned int x = 2463534242u;
  if (g_fuzz != 0u) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    if (x % 100u < g_fuzz) {
      race_spin((x >> 8) % 400u);
    }
  }
}
bool arts_dispatch_put_aside(const struct arts_msg_header_s *packet) {
  (void)packet;
  return false;
}
#endif
#if ARTS_DB_CENSUS
ARTS_THREAD_LOCAL uint8_t arts_db_census_serve;
#endif

#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL " NAME ": %s reached\n", __func__);                           \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
/* What no round reaches: a ship, a hand-back, a block with bytes and, but in
 * `give`, a writer that asks. */
UNREACHED(void *arts_db_acquire_local(struct arts_db_cache_s *c))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_landing_alloc(
    uint64_t n, struct arts_rdzv_landing_s *out))
UNREACHED(void arts_db_buf_ref_release_cb(void *arg))
#ifdef ARTS_RETENTION_PURGE
UNREACHED(uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *c))
UNREACHED(void arts_db_on_self(struct arts_db_s *db, const char *what,
                               void (*body)(void *, void *), void *args))
UNREACHED(arts_shared_ptr_t arts_shared_copy(arts_shared_ptr_t b))
#else
/* A request, which `give` alone reaches: of a block without bytes, by its home,
 * under a count of the descriptor. */
static _Atomic(uint64_t) g_asks;
uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *c) {
  (void)c;
  return 0u;
}
void arts_db_on_self(struct arts_db_s *db, const char *what,
                     void (*body)(void *, void *), void *args) {
  (void)db;
  (void)what;
  (void)body;
  (void)args;
  atomic_fetch_add_explicit(&g_asks, 1u, memory_order_relaxed);
}
arts_shared_ptr_t arts_shared_copy(arts_shared_ptr_t b) { return b; }
/* The other steps of a move. */
#ifdef ARTS_DEBUG_INJECTION
void (*arts_move_step_hook)(unsigned int, arts_guid_t, uint64_t);
#endif
UNREACHED(void arts_db_grant_cover(struct arts_db_cache_s *c))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install_landed(
    struct arts_db_cache_s *c, uint64_t v, struct arts_db_buffer_s *l,
    uint64_t n))
UNREACHED(struct arts_db_buffer_s *arts_move_landing_draw(
    uint64_t n, struct arts_msg_move_landing_s *out))
UNREACHED(void arts_move_tell_home(struct arts_move_in_s *in))
UNREACHED(void arts_move_answer(unsigned int r, arts_guid_t g, uint64_t in,
                                const struct arts_msg_move_landing_s *credit))
#ifdef ARTS_READ_SOURCE_OWNER
UNREACHED(void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int r))
#ifdef ARTS_VALIDITY_VAL
UNREACHED(bool arts_rank_u64_map_load(struct arts_rank_to_u64_map_s *m,
                                      const void *in, size_t n))
#else
UNREACHED(void arts_db_grant_list_join(struct arts_db_cache_s *c,
                                       const uint64_t *w, unsigned int n))
#endif
#else
UNREACHED(void arts_db_publish_credit(struct arts_db_s *db, unsigned int r,
                                      uint64_t *a, uint64_t *k, uint64_t *t))
#endif
#endif
UNREACHED(void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                                    const void *s, uint64_t l,
                                    void (*cb)(void *), void *arg))
UNREACHED(bool arts_rank_u64_map_advance(struct arts_rank_to_u64_map_s *m,
                                         unsigned int r, uint64_t v))
UNREACHED(size_t arts_rank_u64_map_serialize(
    const struct arts_rank_to_u64_map_s *m, void *out))
#ifndef ARTS_RETENTION_PURGE
UNREACHED(void arts_shared_release(arts_shared_ptr_t *p))
#else
/* The count of the home's own request, which the tail drops. */
void arts_shared_release(arts_shared_ptr_t *p) { (void)p; }
#endif
UNREACHED(void arts_transport_send_async(int r, char *m, unsigned int n))
#ifdef ARTS_RETENTION_PURGE
UNREACHED(struct arts_cut_s *arts_edt_queue_open_frame_cut(
    arts_guid_t obj, enum arts_cut_site_e site))
UNREACHED(void arts_edt_queue_continue(struct arts_cut_s *cut,
                                       arts_edt_queue_cont_t cont))
UNREACHED(void arts_send_db_publish_ack(unsigned int r, struct arts_db_s *db,
                                        uint64_t cut, uint64_t v, bool credit,
                                        uint64_t token))
UNREACHED(void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int r))
UNREACHED(void arts_db_buf_landing_return(struct arts_db_buffer_s *b))
uint64_t arts_db_grant_serve_version(struct arts_db_s *db) {
  (void)db;
  return 1u;
}
#else
UNREACHED(void arts_db_self_live(struct arts_db_s *db, const char *what))
UNREACHED(uint64_t arts_shared_tag(arts_shared_ptr_t h))
UNREACHED(void arts_db_buf_landing_return(struct arts_db_buffer_s *b))
UNREACHED(void arts_handler_db_grant_confirm(
    const struct arts_msg_grant_confirm_packet_s *p))
#endif
#ifndef NDEBUG
UNREACHED(void arts_dep_acq_resolve_once(struct arts_edt_s *e, uint32_t slot))
#endif
#ifdef ARTS_DEBUG_WAKE_GUID
void arts_dep_waiter_check(const struct arts_edt_s *e, arts_guid_t g,
                           unsigned int s) {
  (void)e;
  (void)g;
  (void)s;
}
#endif
#if ARTS_DB_CENSUS
ARTS_THREAD_LOCAL bool arts_db_census_held;
#endif

/* The block has no bytes. */
bool arts_db_buf_ensure(struct arts_db_cache_s *c, uint64_t size) {
  (void)c;
  (void)size;
  return false;
}
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *c) {
  (void)c;
  return NULL;
}
void arts_db_buf_release(arts_shared_ptr_t *h) { (void)h; }
void *arts_shared_get(arts_shared_ptr_t h) { return (void *)h; }

/* A grant leaves the home. */
static _Atomic(uint64_t) g_grants;
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_payload)(void *)) {
  (void)message;
  (void)length;
  (void)offset;
  (void)size;
  if (rank != (int)ASKER) {
    printf("FAIL " NAME ": a grant to a rank that never asked\n");
    _exit(1);
  }
  free_payload(payload);
  atomic_fetch_add_explicit(&g_grants, 1u, memory_order_relaxed);
}

/* ---- the write axis: the arm's word and its transitions ---- */

#ifdef ARTS_VALIDITY_VAL
#define AXIS_WORD req_state
#define AXIS_OF(s) VREQ_RW(s)
#define AXIS_FIELD VREQ_RW_FIELD
#define AXIS_AT(v) VREQ_RW_AT(v)
#define AXIS_IDLE VREQ_RW_IDLE
#define AXIS_OPEN VREQ_RW_OPEN
#define AXIS_SENT VREQ_RW_SENT
#else
#define AXIS_WORD cache_state
#define AXIS_OF(s) INV_CACHE_RW(s)
#define AXIS_FIELD INV_CACHE_RW_FIELD
#define AXIS_AT(v) INV_CACHE_RW_AT(v)
#define AXIS_IDLE INV_RW_IDLE
#define AXIS_OPEN INV_RW_OPEN
#define AXIS_SENT INV_RW_SENT
#endif

static bool axis_step(struct arts_db_cache_s *c, uint32_t from, uint32_t to) {
  uint64_t cur = atomic_load_explicit(&c->AXIS_WORD, memory_order_acquire);
  do {
    if (AXIS_OF(cur) != from) {
      return false;
    }
  } while (!atomic_compare_exchange_weak_explicit(
      &c->AXIS_WORD, &cur, (cur & ~AXIS_FIELD) | AXIS_AT(to),
      memory_order_acq_rel, memory_order_acquire));
  return true;
}
bool arts_db_rw_req_claim(struct arts_db_cache_s *c) {
  return axis_step(c, AXIS_IDLE, AXIS_OPEN);
}
void arts_db_rw_req_giveback(struct arts_db_cache_s *c) {
  if (AXIS_OF(atomic_load_explicit(&c->AXIS_WORD, memory_order_relaxed)) !=
      AXIS_OPEN) {
    printf("FAIL " NAME ": a give-back of an axis nobody holds\n");
    _exit(1);
  }
  atomic_store_explicit(&c->AXIS_WORD, (uint64_t)0, memory_order_release);
}
#ifdef ARTS_RETENTION_PURGE
UNREACHED(void arts_db_rw_req_commit(struct arts_db_cache_s *c))
#else
void arts_db_rw_req_commit(struct arts_db_cache_s *c) {
  if (!axis_step(c, AXIS_OPEN, AXIS_SENT)) {
    printf("FAIL " NAME ": a request of an axis nobody holds\n");
    _exit(1);
  }
}
#endif
#ifndef ARTS_RETENTION_PURGE
UNREACHED(void arts_db_rw_req_clear(struct arts_db_cache_s *c))
#else
void arts_db_rw_req_clear(struct arts_db_cache_s *c) {
  if (!axis_step(c, AXIS_SENT, AXIS_IDLE)) {
    printf("FAIL " NAME ": a grant's clear of an axis with no request\n");
    _exit(1);
  }
}
#endif

/* ---- what the rounds count ---- */

static _Atomic(uint64_t) g_wakes;
void arts_db_resolve_slot_cached(struct arts_edt_s *e, unsigned int s) {
  (void)e;
  (void)s;
  atomic_fetch_add_explicit(&g_wakes, 1u, memory_order_relaxed);
}

static struct arts_db_s *g_db;
static struct arts_edt_s *g_edt;

static void broken(const char *what) {
  printf("FAIL " NAME ": %s\n", what);
  fflush(stdout);
  _exit(1);
}

/* loop */
static void loop_prepare(void) {
  atomic_store_explicit(&g_db->cache.writer_count,
                        ARTS_GRANT_SEED_HOLDING | ARTS_GRANT_CLOSED,
                        memory_order_relaxed);
  atomic_store_explicit(&g_wakes, 0u, memory_order_relaxed);
}
static void loop_acquire(void) {
  (void)arts_db_acquire_remote_rw(&g_db->cache, g_edt, 0u);
}
static void loop_open(void) { arts_db_grant_reopen(&g_db->cache); }
static bool loop_settle(void) {
  struct arts_db_cache_s *c = &g_db->cache;
  uint64_t wakes = atomic_load_explicit(&g_wakes, memory_order_relaxed);
  unsigned int w = atomic_load_explicit(&c->writer_count, memory_order_relaxed);
  bool waits = arts_pending_rw_queue_pending(&c->pending_rw);
  if (AXIS_OF(atomic_load_explicit(&c->AXIS_WORD, memory_order_relaxed)) !=
      AXIS_IDLE) {
    broken("the write axis does not rest idle");
  }
  if (!waits) {
    if (wakes != 1u || w != (ARTS_GRANT_OWN | 2u)) {
      broken("the writer was not woken once, on a hold of its own");
    }
    return false;
  }
  if (wakes != 0u || w != ARTS_GRANT_SEED_HOLDING) {
    broken("a round that left its writer parked also served one");
  }
  arts_pending_rw_queue_destroy(&c->pending_rw);
  return true;
}

#ifndef ARTS_RETENTION_PURGE
/* give: nothing but the word and the look: the list that goes along has no word
 * here, whose own exchange would order the two on AMD64. */
static void give_prepare(void) {
  loop_prepare();
  atomic_store_explicit(&g_db->cache.AXIS_WORD, (uint64_t)0,
                        memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.tenure, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_asks, 0u, memory_order_relaxed);
}
static void give_leaves(void) {
  static uint64_t trailer[2];
  struct arts_msg_move_right_s right;
  memset(&right, 0, sizeof(right));
  (void)arts_db_move_give(g_db, ASKER, &right, trailer);
  if ((right.flags & ARTS_MOVE_OWN) == 0u || right.number != 1u) {
    broken("the right did not leave with the EDT");
  }
}
static bool give_settle(void) {
  struct arts_db_cache_s *c = &g_db->cache;
  uint64_t asks = atomic_load_explicit(&g_asks, memory_order_relaxed);
  uint32_t axis =
      AXIS_OF(atomic_load_explicit(&c->AXIS_WORD, memory_order_relaxed));
  if (atomic_load_explicit(&c->writer_count, memory_order_relaxed) != 0u ||
      atomic_load_explicit(&g_wakes, memory_order_relaxed) != 0u ||
      !arts_pending_rw_queue_pending(&c->pending_rw)) {
    broken("a writer ran on a word whose right left");
  }
  if (asks > 1u || axis != (asks == 1u ? AXIS_SENT : AXIS_IDLE)) {
    broken("the parked writer was asked for twice, or the axis does not rest");
  }
  arts_pending_rw_queue_destroy(&c->pending_rw);
  return asks == 0u;
}
#endif

#ifdef ARTS_RETENTION_PURGE
/* idle_edge: the block's right comes to its home with an EDT, whose release
 * is the idle edge, while another rank's request arrives. */
static void edge_prepare(void) {
  atomic_store_explicit(&g_grants, 0u, memory_order_relaxed);
}
static void edge_request(void) {
  arts_home_grantreq_queue_push(&g_db->pending_rw, ASKER, NULL,
                                ARTS_GRANT_VERSION_NONE, 0u);
  arts_db_grant_request_arrived(&g_db->cache, g_db, ASKER);
}
static void edge_release(void) {
  atomic_fetch_add_explicit(&g_db->cache.writer_count, ARTS_GRANT_SEED_HOLDING,
                            memory_order_acq_rel);
  arts_db_grant_release_commit(&g_db->cache);
}
static bool edge_settle(void) {
  struct arts_db_cache_s *c = &g_db->cache;
  uint64_t grants = atomic_load_explicit(&g_grants, memory_order_relaxed);
  unsigned int w = atomic_load_explicit(&c->writer_count, memory_order_relaxed);
  if (atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) != 0u) {
    broken("the baton does not rest down");
  }
  if (arts_home_grantreq_queue_empty(&g_db->pending_rw)) {
    if (grants != 1u || w != 0u) {
      broken("the request was not granted once");
    }
    return false;
  }
  if (grants != 0u || w != ARTS_GRANT_SEED_IDLE) {
    broken("a round that left its request queued also granted one");
  }
  unsigned int rank;
  (void)arts_home_grantreq_queue_pop_linked(&g_db->pending_rw, &rank, NULL,
                                            NULL, NULL);
  atomic_store_explicit(&c->writer_count, 0u, memory_order_relaxed);
  return true;
}
#endif

#ifdef ARTS_RETENTION_PURGE
/* opened: a writer of the home is parked and its request on the way into the
 * queue, while the right comes to the home with an EDT and the word is opened.
 * The EDT's hold stays, so no idle edge finds what the opening missed. */
static void opened_prepare(void) {
  struct arts_db_rw_waiter_s *w =
      (struct arts_db_rw_waiter_s *)arts_malloc(sizeof(*w));
  memset(w, 0, sizeof(*w));
  w->edt = g_edt;
  arts_pending_rw_queue_push(&g_db->cache.pending_rw, w);
  atomic_store_explicit(&g_db->cache.writer_count, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.AXIS_WORD, (uint64_t)AXIS_AT(AXIS_SENT),
                        memory_order_relaxed);
  atomic_store_explicit(&g_wakes, 0u, memory_order_relaxed);
}
static void opened_request(void) {
  arts_home_grantreq_queue_push(&g_db->pending_rw, HOME, NULL,
                                ARTS_GRANT_VERSION_NONE, arts_db_token(g_db));
  arts_db_grant_request_arrived(&g_db->cache, g_db, HOME);
}
static void opened_comes(void) {
  /* Both lines come here first: the right then shows late to a request that no
   * fence held back. */
  if (atomic_load_explicit(&g_db->cache.writer_count, memory_order_relaxed) !=
      0u) {
    broken("the right came to a word that is not 0");
  }
  (void)arts_home_grantreq_queue_pending(&g_db->pending_rw);
  atomic_store_explicit(&g_db->cache.writer_count,
                        ARTS_GRANT_SEED_HOLDING | ARTS_GRANT_CLOSED,
                        memory_order_release);
  arts_db_grant_reopen(&g_db->cache);
}
static bool opened_settle(void) {
  struct arts_db_cache_s *c = &g_db->cache;
  uint64_t wakes = atomic_load_explicit(&g_wakes, memory_order_relaxed);
  unsigned int w = atomic_load_explicit(&c->writer_count, memory_order_relaxed);
  uint32_t axis =
      AXIS_OF(atomic_load_explicit(&c->AXIS_WORD, memory_order_relaxed));
  if (atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) != 0u) {
    broken("the baton does not rest down");
  }
  if (arts_home_grantreq_queue_empty(&g_db->pending_rw)) {
    if (wakes != 1u || w != (ARTS_GRANT_OWN | 2u) || axis != AXIS_IDLE) {
      broken("the home's own request was not served once beside the EDT");
    }
    return false;
  }
  if (wakes != 0u || w != ARTS_GRANT_SEED_HOLDING || axis != AXIS_SENT) {
    broken("a round that left its request queued also served it");
  }
  unsigned int rank;
  (void)arts_home_grantreq_queue_pop_linked(&g_db->pending_rw, &rank, NULL,
                                            NULL, NULL);
  arts_pending_rw_queue_destroy(&c->pending_rw);
  return true;
}
#endif

int main(int argc, char **argv) {
  uint64_t rounds = argc > 2 ? strtoull(argv[2], NULL, 10) : 0u;
  if (rounds == 0u) {
    printf("FAIL " NAME " <loop|give|idle_edge|opened> <rounds>\n");
    return 1;
  }
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->home_initialized = true;
  g_edt = (struct arts_edt_s *)calloc(1, sizeof(*g_edt));
  arts_pending_rw_queue_init(&g_db->cache.pending_rw);
  arts_home_grantreq_queue_init(&g_db->pending_rw);
#ifdef ARTS_RETENTION_PURGE
  atomic_init(&g_db->pending_return_from, ARTS_GRANT_NO_RETURNER);
#endif
#ifdef ARTS_DEBUG_INJECTION
  const char *fuzz = getenv("ARTS_SCHED_FUZZ");
  g_fuzz = fuzz != NULL ? (unsigned int)atoi(fuzz) : 0u;
#endif
  void (*step[3])(void) = {loop_acquire, loop_open, loop_prepare};
  bool (*settle)(void) = loop_settle;
#ifdef ARTS_RETENTION_PURGE
  if (strcmp(argv[1], "idle_edge") == 0) {
    step[0] = edge_request;
    step[1] = edge_release;
    step[2] = edge_prepare;
    settle = edge_settle;
  } else if (strcmp(argv[1], "opened") == 0) {
    step[0] = opened_request;
    step[1] = opened_comes;
    step[2] = opened_prepare;
    settle = opened_settle;
  } else
#else
  if (strcmp(argv[1], "give") == 0) {
    step[1] = give_leaves;
    step[2] = give_prepare;
    settle = give_settle;
  } else
#endif
      if (strcmp(argv[1], "loop") != 0) {
    printf("FAIL " NAME ": no mode '%s' in this cell\n", argv[1]);
    return 1;
  }
#ifdef GRANT_LOOP_CONTROL
  /* A batch ends with the first tenth of the rounds that loses one. */
  for (int b = 0; b < 3; b++) {
    uint64_t lost = 0u, run = 0u;
    while (lost == 0u && run < 10u * rounds) {
      lost = race_rounds(rounds / 10u, step[0], step[1], step[2], settle);
      run += rounds / 10u;
    }
    printf(NAME " %s: %llu of %llu rounds lost\n", argv[1],
           (unsigned long long)lost, (unsigned long long)run);
    if (lost == 0u) {
      printf("FAIL " NAME " %s: without the fences no round was lost: the loop "
             "does not reach the window\n",
             argv[1]);
      return 1;
    }
  }
#else
  uint64_t lost = race_rounds(rounds, step[0], step[1], step[2], settle);
  printf(NAME " %s: %llu of %llu rounds lost\n", argv[1],
         (unsigned long long)lost, (unsigned long long)rounds);
  if (lost != 0u) {
    printf("FAIL " NAME " %s\n", argv[1]);
    return 1;
  }
#endif
  printf("PASS " NAME " %s\n", argv[1]);
  return 0;
}
