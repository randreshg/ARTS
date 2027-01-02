/* SPDX-License-Identifier: Apache-2.0
 *
 * The INVALIDATE that kill-marks a fetch stores its sender's rank and its
 * round's token before the CAS that commits the mark, and the fetch's reply,
 * which reads both after its own CAS on the same word saw the mark, sends the
 * owed ack to that rank with that token.  Two threads: one runs the
 * INVALIDATE's handler on a sharer whose fetch is out, the other spins until
 * the mark is visible and then runs the fetch's reply, as two progress
 * threads of a rank dispatch an INVALIDATE and a DELIVER that arrived
 * together.  Under ThreadSanitizer a store of either word placed after the
 * marking CAS is a data race with the reply's read; the ack is also checked
 * to leave once, to the INVALIDATE's sender, with its round's token.
 *
 * The wire is stubbed (messages captured), the descriptor carries the test's
 * one reference and a counting deleter, and the test requires that reference
 * to be the last.
 */
#include "coherence/coherence.c"

#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/grant.c"
#include "coherence/grant_queue.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
#include "move_stubs.h"
#ifdef ARTS_READ_SOURCE_OWNER
#include "coherence/grant_owner.c"
#else
#include "coherence/grant_home.c"
#endif
#ifdef ARTS_RETENTION_PURGE
#include "coherence/grant_purge.c"
#else
#include "coherence/grant_retain.c"
#endif
#ifdef ARTS_VALIDITY_INV
#include "coherence/inv/directory.c"
#include "coherence/inv/engine.c"
#ifdef ARTS_READ_SOURCE_OWNER
#include "coherence/inv/owner.c"
#else
#include "coherence/inv/home.c"
#endif
#else
#ifdef ARTS_READ_SOURCE_OWNER
#include "coherence/val/owner.c"
#else
#include "coherence/val/home.c"
#endif
#endif
#include "utils/shared.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef ARTS_RETENTION_PURGE
/* The home serves the grant itself: no tenure crosses ranks. */
#define REVOKES 0
#else
#define REVOKES 1
#endif

#define HOME 0u
#define REQ 1u
#define SIZE 64u
#define GUID_SIZED arts_db_name_make(HOME, 1u, 0x61u)
/* A home token from the wire, opaque to every rank but the home's. */
#define FOREIGN_HOME_TOKEN ((uint64_t)0x40c0ffee00u)
/* A round's token from the wire, opaque to every rank but the one that runs
 * the round. */
#define FOREIGN_ROUND_TOKEN ((uint64_t)0x50c0ffee00u)

unsigned int arts_global_rank_id = HOME;
unsigned int arts_global_rank_count = 4u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL inv_owed_ack_rank_race: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL inv_owed_ack_rank_race: %s: the runtime aborted\n",
         g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

/* No scenario here starts a destroy round, so none gives a name. */
void arts_db_name_give(arts_guid_t start) {
  (void)start;
  fail("a name was given back, and no destroy round runs here");
}

void *arts_malloc(size_t n) { return malloc(n); }
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_malloc_aligned(size_t n, size_t a) {
  return aligned_alloc(a, (n + a - 1u) / a * a);
}
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = arts_malloc_aligned(n * s, a);
  if (p == NULL) {
    abort();
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }

unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}
#ifdef ARTS_DEBUG_INJECTION
void arts_sched_fuzz_point(void) {}
bool arts_dispatch_put_aside(const struct arts_msg_header_s *packet) {
  (void)packet;
  return false;
}
bool arts_net_send_held_read(int rank, const char *message,
                             unsigned int length) {
  (void)rank;
  (void)message;
  (void)length;
  return false;
}
#endif

/* Everything the scenarios never reach. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL inv_owed_ack_rank_race: %s: %s reached\n", g_scenario,      \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
UNREACHED(arts_guid_kind_t arts_guid_get_kind(arts_guid_t g))
UNREACHED(void arts_db_free(void *ptr))
UNREACHED(void arts_db_buf_ref_release_cb(void *arg))
UNREACHED(bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                                   uint64_t *k))
UNREACHED(void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                                    const void *s, uint64_t l,
                                    void (*cb)(void *), void *arg))
UNREACHED(void arts_db_miss(arts_guid_t g, const char *what))
UNREACHED(arts_shared_ptr_t arts_db_resolve(arts_guid_t g, const char *what,
                                            ooo_kind_t k, const void *a,
                                            uint32_t s))
UNREACHED(bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_set_destroyed_if(arts_guid_t key,
                                                 arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_sweep_take(arts_shared_ptr_t cb))
UNREACHED(arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                                       arts_guid_t g))
UNREACHED(bool arts_route_table_install_handle_into(arts_route_item_t *s,
                                                    arts_shared_ptr_t cb,
                                                    arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_install_or_get(
    arts_route_item_t *s, arts_shared_ptr_t cb, arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_make_handle(void *o, arts_guid_t k,
                                                         arts_guid_kind_t kind))
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t k))
UNREACHED(void arts_route_table_iterator_reset(arts_route_table_iterator_t *i,
                                               arts_route_table_t *t))
UNREACHED(
    arts_route_item_t *arts_route_table_iterate(arts_route_table_iterator_t *i))
UNREACHED(unsigned int arts_route_table_parked_count(arts_route_table_t *t))
UNREACHED(bool arts_edt_admitted(arts_shared_ptr_t h))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install(
    struct arts_db_cache_s *c, uint64_t v, const void *d, uint64_t s))
UNREACHED(void arts_db_buf_bump_inplace(struct arts_db_cache_s *c, uint64_t v))
UNREACHED(void arts_db_acquire_resolved(struct arts_edt_s *edt,
                                        unsigned int slot))
UNREACHED(struct arts_cut_s *arts_edt_queue_open_frame_cut(
    arts_guid_t obj, enum arts_cut_site_e site))
#ifdef ARTS_READ_SOURCE_OWNER
UNREACHED(bool arts_edt_queue_frame_alone(void))
#endif
UNREACHED(bool arts_edt_queue_unit(struct arts_cut_s *cut))
UNREACHED(void arts_edt_queue_continue(struct arts_cut_s *cut,
                                       arts_edt_queue_cont_t cont))

/* ---- the buffer plane: the slot is real, a landing is a heap stand-in ---- */

static int64_t g_landings; /* drawn and not yet ended */
static uint64_t g_txid;

arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  (void)cache;
  (void)db_size;
  return false;
}
uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *cache) {
  uint64_t s = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  return s != 0u ? s : arts_db_size_bound(cache->db_guid);
}
struct arts_db_buffer_s *
arts_db_buf_landing_alloc(uint64_t db_size, struct arts_rdzv_landing_s *out) {
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + db_size);
  g_landings++;
  out->addr = 0x1000u;
  out->key = 1u;
  out->txid = ++g_txid;
  out->cookie = (uint64_t)(uintptr_t)b;
  return b;
}
static void landing_end(struct arts_db_buffer_s *b) {
  if (b == NULL) {
    fail("a landing ended that was never drawn");
  }
  free(b);
  g_landings--;
}
void arts_db_buf_landing_return(struct arts_db_buffer_s *b) { landing_end(b); }
static void slot_buf_free(void *p) { free(p); }
/* The landing becomes an empty slot's buffer, and ends at any other. */
static bool landing_kept(struct arts_db_cache_s *c, uint64_t v,
                         struct arts_db_buffer_s *l) {
  arts_shared_ptr_t h = arts_shared_slot_load(&c->buffer);
  if (h != NULL) {
    arts_shared_release(&h);
    landing_end(l);
    return false;
  }
  g_landings--;
  atomic_store_explicit(&l->version, v, memory_order_relaxed);
  l->cb = arts_shared_make(l, slot_buf_free);
  arts_shared_slot_store(&c->buffer, l->cb);
  return true;
}
bool arts_db_buf_adopt_landing(struct arts_db_cache_s *c, uint64_t v,
                               struct arts_db_buffer_s *l, uint64_t s) {
  (void)s;
  return landing_kept(c, v, l);
}
struct arts_db_buffer_s *arts_db_buf_install_landed(struct arts_db_cache_s *c,
                                                    uint64_t v,
                                                    struct arts_db_buffer_s *l,
                                                    uint64_t s) {
  (void)s;
  (void)landing_kept(c, v, l);
  return NULL;
}
#ifdef ARTS_DEBUG_LANDING_BALANCE
int64_t arts_db_landings_outstanding(void) { return g_landings; }
#endif

/* ---- the rendezvous plane: the test fires a held expectation ---- */

static void (*g_expect_cb)(void *);
static void *g_expect_arg;

void arts_net_rdzv_expect(uint64_t txid, uint64_t len, void (*on_data)(void *),
                          void (*on_discard)(void *), void *arg) {
  (void)txid;
  (void)len;
  (void)on_discard;
  if (g_expect_arg != NULL) {
    fail("a second expectation while one is held");
  }
  g_expect_cb = on_data;
  g_expect_arg = arg;
}
uint64_t arts_net_rdzv_txid_next(void) { return ++g_txid; }



/* ---- the wire: messages are captured, answers built from them ---- */

#define MAXSENT 16
static struct {
  int rank;
  unsigned int type;
  _Alignas(8) char buf[256];
} g_sent[MAXSENT];
static int g_nsent;

static void capture(int rank, const char *message, unsigned int length) {
  if (g_nsent == MAXSENT || length > sizeof(g_sent[0].buf)) {
    fail("too many messages");
  }
  g_sent[g_nsent].rank = rank;
  g_sent[g_nsent].type =
      ((const struct arts_msg_header_s *)message)->message_type;
  memcpy(g_sent[g_nsent].buf, message, length);
  g_nsent++;
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  capture(rank, message, length);
}

/* GRANT_RESPONSE: its header is what the scenarios read; the trailing map is
 * the sender's to free. */
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_fn)(void *)) {
  (void)offset;
  (void)size;
  capture(rank, message, length);
  free_fn(payload);
}

static int sent_index(unsigned int type, int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == type && nth-- == 0) {
      return i;
    }
  }
  fail("an expected message did not leave");
  return -1;
}

static const void *sent(unsigned int type, int nth) {
  return g_sent[sent_index(type, nth)].buf;
}

static int count_sent(unsigned int type) {
  int n = 0;
  for (int i = 0; i < g_nsent; i++) {
    n += (g_sent[i].type == type);
  }
  return n;
}

/* ---- the EDT side: a parked waiter's EDT and its one dependence ---- */

struct fake_edt {
  struct arts_edt_s edt;
  arts_edt_dep_t depv[1];
  struct arts_dep_acq_s acq[1];
};
static struct fake_edt *g_edts[8];
static int g_nedts;
static int g_wakes;

void *arts_get_depv(void *edt_ptr) {
  return ((struct fake_edt *)edt_ptr)->depv;
}
bool arts_dep_is_serialized(const arts_edt_dep_t *depv, uint32_t i) {
  (void)depv;
  (void)i;
  return false;
}
void arts_db_fill_aliases(struct arts_edt_s *edt, unsigned int slot) {
  (void)edt;
  (void)slot;
}
bool arts_db_rw_secure(struct arts_edt_s *edt, unsigned int slot) {
  (void)edt;
  (void)slot;
  return false;
}
void arts_db_drain_resume_list(void) {}
void arts_db_acquire_account(struct arts_edt_s *edt) {
  (void)edt;
  g_wakes++;
}
#ifndef NDEBUG
void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot) {
  (void)edt;
  (void)slot;
}
#endif
#ifdef ARTS_DEBUG_WAKE_GUID
void arts_dep_waiter_check(const struct arts_edt_s *edt, arts_guid_t edt_guid,
                           unsigned int slot) {
  (void)slot;
  if (edt->guid != edt_guid) {
    fail("a waiter woke another EDT");
  }
}
#endif

/* ---- the descriptor and the oracle ---- */

static struct arts_db_s *g_db;
static int g_deleted;

static void db_deleter(void *p) {
  if (p != g_db) {
    fail("the deleter ran on another object");
  }
  g_deleted++;
  arts_db_cache_destructor(&g_db->cache);
  free(g_db);
}

/* home: the block's home descriptor of a block REQ made; otherwise REQ's
 * cache of it, a dependence's first touch.  The control block holds the
 * test's reference, which stands for the install's. */
static void begin(const char *name, bool home) {
  g_scenario = name;
  arts_global_rank_id = home ? HOME : REQ;
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->db_type = ARTS_DB;
  arts_db_cache_init(&g_db->cache, GUID_SIZED, home ? SIZE : 0u,
                     home ? ARTS_DB_INIT_HOME_RECV : ARTS_DB_INIT_STUB, REQ);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)GUID_SIZED);
  g_deleted = 0;
  g_nsent = 0;
  g_wakes = 0;
  g_nedts = 0;
  g_expect_arg = NULL;
}

static void end(int wakes) {
  if (g_wakes != wakes) {
    char m[96];
    snprintf(m, sizeof(m), "%d waiters woke, expected %d", g_wakes, wakes);
    fail(m);
  }
  if (g_expect_arg != NULL) {
    fail("an expectation left unfired");
  }
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  if (g_deleted != 1) {
    fail("a count was left behind");
  }
  if (g_landings != 0) {
    fail("a landing was not ended exactly once");
  }
  for (int i = 0; i < g_nedts; i++) {
    free(g_edts[i]);
  }
  printf("ok   %s\n", g_scenario);
}

/* An EDT acquiring the block in `mode` through the arm's acquire body. */
static void acquire(arts_db_access_mode_t mode) {
  struct fake_edt *f = (struct fake_edt *)calloc(1, sizeof(*f));
  f->edt.guid = 0xed0u + (arts_guid_t)g_nedts;
  f->edt.depc = 1u;
  f->edt.dep_acq = f->acq;
  f->depv[0].guid = g_db->cache.db_guid;
  f->depv[0].mode = mode;
  f->acq[0].pin = g_db->self_cb; /* borrowed, as the firing frame's */
  g_edts[g_nedts++] = f;
  struct arts_db_acquire_args_s a = {
      .edt = &f->edt, .db_guid = g_db->cache.db_guid, .slot = 0u};
  arts_handler_db_acquire(g_db, &a);
}

#if !defined(ARTS_VALIDITY_INV)
#error "the invalidation arm's owed ack"
#endif

#include <pthread.h>

/* The INVALIDATE's sender and its round's token: a rank other than the
 * block's home and than the sharer, as the owner of the write grant is. */
#define SENDER 2u

static uint32_t read_axis(void) {
  return INV_CACHE_RO(
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed));
}

/* The sharer's only ack: once, to `to`, naming the block, echoing `token`. */
static void sharer_acked(unsigned int to, uint64_t token) {
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != 1) {
    fail("the ack the sharer owes did not leave once");
  }
  int i = sent_index(MSG_DB_INV_INVALIDATE_ACK, 0);
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)g_sent[i].buf;
  if (g_sent[i].rank != (int)to) {
    fail("the ack left for another rank than its INVALIDATE's sender");
  }
  if (a->round_token != token || a->db_guid != GUID_SIZED) {
    fail("the ack does not echo its round's token or name the block");
  }
}

/* The reply to the sharer's read request, with no one-sided payload. */
static void reply(void) {
  const struct arts_msg_inv_request_packet_s *r =
      (const struct arts_msg_inv_request_packet_s *)sent(MSG_DB_INV_REQUEST,
                                                         0);
  struct arts_msg_inv_deliver_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = r->db_guid;
  p.data_size = SIZE;
  p.rdzv_cookie = r->rdzv.cookie;
  p.token = r->token;
  arts_handler_db_inv_deliver(&p, sizeof(p));
}

static void *reply_when_marked(void *arg) {
  (void)arg;
  while (read_axis() != INV_RO_REQ_KILL) {
  }
  reply();
  return NULL;
}

static void race_mark_reply(unsigned int iteration) {
  char name[96];
  snprintf(name, sizeof(name),
           "two threads: the mark, and the reply that reads its sender (%u)",
           iteration);
  begin(name, false);
  acquire(DB_MODE_RO);
  if (count_sent(MSG_DB_INV_REQUEST) != 1) {
    fail("the reader opened no fetch");
  }
  uint64_t token = FOREIGN_ROUND_TOKEN + 64u * iteration;
  pthread_t t;
  if (pthread_create(&t, NULL, reply_when_marked, NULL) != 0) {
    fail("no second thread");
  }
  arts_handler_db_inv_invalidate(g_db, SENDER, token, 0u);
  pthread_join(t, NULL);
  if (read_axis() != INV_RO_IDLE) {
    fail("the doomed reply did not purge the copy");
  }
  sharer_acked(SENDER, token);
  end(1);
}

int main(void) {
  for (unsigned int i = 0; i < 8u; i++) {
    race_mark_reply(i);
  }
  printf("PASS inv_owed_ack_rank_race\n");
  return 0;
}
