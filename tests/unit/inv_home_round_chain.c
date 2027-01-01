/* SPDX-License-Identifier: Apache-2.0
 *
 * A write half on its block's home rank under INV with the HOME read source,
 * where the invalidation round runs inside the releasing call, its record in
 * the releasing EDT's queue, each order forced on one thread.  The release
 * that takes the block's last write hold while another rank's write request
 * waits at the home serves that request at its count-dropping edge (where the
 * home revokes the right, the ship to the requester the right's withdrawal
 * named; where the right comes back to the home, the idle edge's serve of the
 * queued request), and the edge is its record's continuation, run by the
 * thread that takes the record's last unit:
 *   - a round that finds no copy to retire finishes inside the release's own
 *     call, so its acknowledgement takes the record's waiter's and gate's
 *     units there and the frame's own drop, after the round ended, takes the
 *     last and runs the edge in that call;
 *   - a round whose roster names a copy on another rank is armed and the call
 *     returns, its frame's unit dropped; the handler of the round's last
 *     INVALIDATE_ACK finishes it, and its acknowledgement takes the record's
 *     last units and runs the edge inside the round's hold.
 * Either way the grant leaves exactly once, after the round stamped the
 * release's version on the home's publication axis and after the record's
 * last unit, and the requester is served.  The releasing call can itself run
 * inside another block's round: a release parked behind a record that the
 * other block's round closes on a worker runs at its turn there, its own round
 * finishes in its frame, and its edge runs on that worker with the other
 * block's round still held.  An operation of the block that the closing
 * thread runs for an EDT's queue while it holds the round (a release parked
 * behind its EDT's publish, or behind another EDT's write half covered by the
 * same acknowledgement) finds the round held, pushes its entry and returns,
 * its record owing its acknowledgement's units, and the finish's loop takes
 * the entry on the same call; the round's hold is released once nothing is
 * left, and nothing waits.
 *
 * The flight's, the arm's, the round's, the grant plane's (with the cell's
 * retention), the queue's and the record's sources are compiled in; the wire
 * is stubbed.  A send is recorded where the wire sender would build it, with
 * the call it left on, the round word, the publication axis and the counters
 * of the records the scenario watches; an answer from the other rank (its
 * write request, its INVALIDATE_ACK, its CONFIRM where the home revokes) is
 * handed on a call of its own that runs no EDT, as a progress thread does.
 * Each round's run is logged with its call and the round word it found.
 * The flight's step hook names the record whose edge serves, from its push,
 * checks at every acknowledgement's LOOKED, LANDED and RELAUNCHED steps that
 * no record it drained has lost a unit yet, and records each
 * acknowledgement's call and the units its flight's own record owed at its
 * entry.  Every scenario ends with no live entry, no allocation left and
 * each count dropped once.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_HOME)
#error "the cells whose invalidation round runs inside the releasing call"
#endif
#ifndef ARTS_DEBUG_INJECTION
#error "the flight's step hook names the records each scenario watches"
#endif

/* Each round's run and each flight's drive, observed where they start. */
#include "arts/counter/Preamble.h"
#include <stdint.h>
struct arts_db_s;
static void round_ran(struct arts_db_s *db);
static void drive_began(void);
#undef INCREMENT_NUM_INVALIDATE_ROUND_BY
#define INCREMENT_NUM_INVALIDATE_ROUND_BY(v) round_ran(runner)
#undef INCREMENT_NUM_PUB_FLIGHT_BY
#define INCREMENT_NUM_PUB_FLIGHT_BY(v) drive_began()

#include "coherence/coherence.c"

#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/grant.c"
#include "coherence/grant_home.c"
#include "move_stubs.h"
#ifdef ARTS_RETENTION_PURGE
#include "coherence/grant_purge.c"
#else
#include "coherence/grant_retain.c"
#endif
#include "coherence/grant_queue.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/inv/directory.c"
#include "coherence/inv/engine.c"
#include "coherence/inv/home.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
#define ARTS_EDT_QUEUE_RANK_END() (false)
#include "edt_queue.c"
#include "utils/shared.c"

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef ARTS_READ_SOURCE_HOME
#error "this cell's write halves are queued records under the HOME read source"
#endif

#define HOME 0u
#define REQ 1u
#define SIZE 64u
#define GUID_X arts_db_name_make(HOME, 1u, 0x95u)
#define GUID_Y arts_db_name_make(HOME, 1u, 0x96u)
#define REQ_ADDR 0x7100000ull
#define REQ_KEY 0x71ull
#define REQ_TXID 61u
#define REQ_COOKIE 0x7171ull
#define REQ_TOKEN 0x5500ull
#define REQ_DB_TOKEN 0x5600ull

#ifdef ARTS_RETENTION_PURGE
#define REVOKES 0
/* The home's word with its possession and n holds. */
#define WC_HOLDS(n) (ARTS_GRANT_OWN | (n))
#else
#define REVOKES 1
/* The home's word with the right withdrawn for the requester and n holds;
 * before the request, ARTS_GRANT_OWN stands beside them. */
#define WC_HOLDS(n) (n)
#endif

unsigned int arts_global_rank_id = HOME;
unsigned int arts_global_rank_count = 2u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"

static const char *g_scenario = "setup";

static _Noreturn void fail_at(const char *what, int line) {
  printf("FAIL inv_home_round_chain: %s: %s (line %d)\n", g_scenario, what,
         line);
  fflush(stdout);
  _exit(1);
}
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fail_at(#c, __LINE__);                                                   \
    }                                                                          \
  } while (0)

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL inv_home_round_chain: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

#if !defined(__SANITIZE_ADDRESS__)
#include <signal.h>
static void on_fault(int sig) {
  static const char head[] = "FAIL inv_home_round_chain: ";
  static const char tail[] = ": a frame faulted\n";
  (void)sig;
  (void)!write(1, head, sizeof(head) - 1u);
  (void)!write(1, g_scenario, strlen(g_scenario));
  (void)!write(1, tail, sizeof(tail) - 1u);
  _exit(1);
}
#endif

/* The runtime's allocations not yet freed.  A freed block is filled and kept
 * until the scenario's end, so a frame that reads one after its free follows
 * the fill. */
static long g_live_allocs;
#define QUARANTINE 64
static void *g_quarantine[QUARANTINE];
static int g_nquarantine;
static void quarantine(void *p) {
  if (p == NULL) {
    return;
  }
  memset(p, 0xA5, malloc_usable_size(p));
  if (g_nquarantine == QUARANTINE) {
    fail_at("too many frees in one scenario", __LINE__);
  }
  g_quarantine[g_nquarantine++] = p;
}
static void quarantine_flush(void) {
  while (g_nquarantine > 0) {
    free(g_quarantine[--g_nquarantine]);
  }
}
void *arts_malloc(size_t n) {
  g_live_allocs++;
  return malloc(n);
}
void *arts_calloc(size_t n, size_t s) {
  g_live_allocs++;
  return calloc(n, s);
}
void *arts_malloc_aligned(size_t n, size_t a) {
  g_live_allocs++;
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
void arts_free(void *p) {
  g_live_allocs -= (p != NULL);
  quarantine(p);
}

unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}

arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }
/* The home's stable buffer exists from the block's create on. */
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  (void)cache;
  (void)db_size;
  return false;
}
void arts_db_buf_ref_release_cb(void *arg) {
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}

/* The route table's liveness: a descriptor is live while its tag names the
 * block. */
arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                             arts_guid_t g) {
  if (h == NULL || arts_shared_tag(h) != (uint64_t)g) {
    return NULL;
  }
  return arts_shared_copy(h);
}
bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t g) {
  return h != NULL && arts_shared_tag(h) == (uint64_t)g;
}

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

/* Everything the home's write halves, its round and its serve never reach. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL inv_home_round_chain: %s: %s reached\n", g_scenario,          \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
UNREACHED(arts_guid_kind_t arts_guid_get_kind(arts_guid_t g))
UNREACHED(void arts_db_free(void *ptr))
UNREACHED(bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                                   uint64_t *k))
UNREACHED(arts_shared_ptr_t arts_db_resolve(arts_guid_t g, const char *what,
                                            ooo_kind_t k, const void *a,
                                            uint32_t s))
UNREACHED(bool arts_route_table_install_handle_into(arts_route_item_t *s,
                                                    arts_shared_ptr_t cb,
                                                    arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_install_or_get(
    arts_route_item_t *s, arts_shared_ptr_t cb, arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_make_handle(void *o, arts_guid_t k,
                                                         arts_guid_kind_t kind))
UNREACHED(void arts_route_table_iterator_reset(arts_route_table_iterator_t *i,
                                               arts_route_table_t *t))
UNREACHED(
    arts_route_item_t *arts_route_table_iterate(arts_route_table_iterator_t *i))
UNREACHED(unsigned int arts_route_table_parked_count(arts_route_table_t *t))
UNREACHED(bool arts_edt_admitted(arts_shared_ptr_t h))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install(
    struct arts_db_cache_s *c, uint64_t v, const void *d, uint64_t s))
UNREACHED(void arts_db_buf_bump_inplace(struct arts_db_cache_s *c, uint64_t v))
UNREACHED(uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *c))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_landing_alloc(
    uint64_t db_size, struct arts_rdzv_landing_s *out))
UNREACHED(void arts_db_buf_landing_return(struct arts_db_buffer_s *b))
UNREACHED(bool arts_db_buf_adopt_landing(struct arts_db_cache_s *c, uint64_t v,
                                         struct arts_db_buffer_s *l,
                                         uint64_t s))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install_landed(
    struct arts_db_cache_s *c, uint64_t v, struct arts_db_buffer_s *l,
    uint64_t s))
UNREACHED(void arts_net_rdzv_expect(uint64_t txid, uint64_t len,
                                    void (*on_data)(void *),
                                    void (*on_discard)(void *), void *arg))
UNREACHED(uint64_t arts_net_rdzv_txid_next(void))
UNREACHED(bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_set_destroyed_if(arts_guid_t key,
                                                 arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_sweep_take(arts_shared_ptr_t cb))
UNREACHED(void arts_db_name_give(arts_guid_t start))
UNREACHED(void *arts_get_depv(void *edt_ptr))
UNREACHED(bool arts_dep_is_serialized(const arts_edt_dep_t *depv, uint32_t i))
UNREACHED(void arts_db_fill_aliases(struct arts_edt_s *edt, unsigned int slot))
UNREACHED(bool arts_db_rw_secure(struct arts_edt_s *edt, unsigned int slot))
UNREACHED(void arts_db_drain_resume_list(void))
UNREACHED(void arts_db_acquire_account(struct arts_edt_s *edt))
UNREACHED(void arts_db_acquire_resolved(struct arts_edt_s *edt,
                                        unsigned int slot))
#ifndef NDEBUG
UNREACHED(void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot))
#endif
#ifdef ARTS_DEBUG_WAKE_GUID
UNREACHED(void arts_dep_waiter_check(const struct arts_edt_s *edt,
                                     arts_guid_t edt_guid, unsigned int slot))
#endif
#ifdef ARTS_DEBUG_LANDING_BALANCE
UNREACHED(int64_t arts_db_landings_outstanding(void))
#endif
_Noreturn void arts_db_miss(arts_guid_t db_guid, const char *what) {
  (void)db_guid;
  (void)what;
  fail_at("a miss", __LINE__);
}

/* ---- the calls: which call each send, round and continuation ran on ---- */

static int g_call;
static int g_ncall;
static int call_enter(void) {
  int outer = g_call;
  g_call = ++g_ncall;
  return outer;
}
static void call_leave(int outer) { g_call = outer; }

/* ---- the block, its buffer and the EDTs ---- */

/* X, and Y where a scenario makes a second block homed here. */
static struct arts_db_s *g_db;
static int g_db_deleted;
static struct arts_db_buffer_s *g_buf;
static int g_buf_deleted;
static struct arts_db_s *g_dby;
static int g_dby_deleted;
static struct arts_db_buffer_s *g_bufy;
static int g_bufy_deleted;
#define MAXEDT 2
static struct arts_edt_s *g_edt[MAXEDT];
static int g_edt_freed[MAXEDT];
static bool g_edt_installed[MAXEDT];

static void db_deleter(void *p) {
  CHECK(p == g_db || (p == g_dby && g_dby != NULL));
  if (p == g_db) {
    g_db_deleted++;
  } else {
    g_dby_deleted++;
  }
  arts_db_cache_destructor(&((struct arts_db_s *)p)->cache);
  quarantine(p);
}
static void buf_deleter(void *p) {
  CHECK(p == g_buf || (p == g_bufy && g_bufy != NULL));
  if (p == g_buf) {
    g_buf_deleted++;
  } else {
    g_bufy_deleted++;
  }
  quarantine(p);
}
static struct arts_db_s *blk(arts_guid_t g) {
  CHECK(g == GUID_X || (g == GUID_Y && g_dby != NULL));
  return g == GUID_X ? g_db : g_dby;
}
static void edt_deleter(void *p) {
  for (int i = 0; i < MAXEDT; i++) {
    if (p == g_edt[i]) {
      g_edt_freed[i]++;
      arts_edt_queue_free(g_edt[i]->q);
      quarantine(p);
      return;
    }
  }
  fail_at("the deleter ran on another object", __LINE__);
}

static int64_t refs(arts_shared_ptr_t h) { return arts_shared_debug_refs(h); }
static unsigned int wc(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_relaxed);
}
static unsigned int flight(void) {
  return atomic_load_explicit(&g_db->cache.pub_flight, memory_order_relaxed);
}
static uint64_t version(void) {
  return atomic_load_explicit(&g_buf->version, memory_order_relaxed);
}
static uint64_t hver(void) {
  return atomic_load_explicit(&g_db->hver, memory_order_relaxed);
}
static uintptr_t round_word_of(struct arts_db_s *d) {
  return atomic_load_explicit(&d->round.round_queue, memory_order_relaxed);
}
static uintptr_t round_word(void) { return round_word_of(g_db); }
static uint32_t round_acks(void) {
  return atomic_load_explicit(&g_db->round.round_acks, memory_order_relaxed);
}
static uint64_t baton(void) {
  return atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed);
}
static bool request_queued(void) {
  return arts_home_grantreq_queue_pending(&g_db->pending_rw);
}

static struct arts_edt_s *make_edt(int i) {
  struct arts_edt_s *e = (struct arts_edt_s *)calloc(1, sizeof(*e));
  e->guid = 0xed0u + (arts_guid_t)i;
  e->edt_type = ARTS_EDT_CPU;
  e->self_cb = arts_shared_make(e, edt_deleter);
  (void)arts_shared_copy(e->self_cb); /* the runnable phase's */
  g_edt[i] = e;
  g_edt_freed[i] = 0;
  g_edt_installed[i] = true;
  return e;
}

/* The block X, made on its home, which is this rank: the home holds the
 * write right with `holds` writers under it, one per EDT the scenario makes,
 * and its stable buffer at version 1, which the publication axis stamps.
 * The test's count on the descriptor stands for its install's, its count on
 * the buffer for the create's. */
static struct arts_db_s *make_db(arts_guid_t guid, unsigned int holds,
                                 struct arts_db_buffer_s **bufp) {
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  struct arts_db_s *d = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(d, 0, sz);
  d->db_type = ARTS_DB;
  arts_db_cache_init(&d->cache, guid, SIZE, ARTS_DB_INIT_CREATOR_HOME, HOME);
  d->self_cb = arts_shared_make(d, db_deleter);
  arts_shared_set_tag(d->self_cb, (uint64_t)guid);
  CHECK(atomic_load_explicit(&d->cache.writer_count, memory_order_relaxed) ==
        ARTS_GRANT_SEED_HOLDING);
  atomic_store_explicit(&d->cache.writer_count,
                        ARTS_GRANT_SEED_HOLDING + (holds - 1u),
                        memory_order_relaxed);
  size_t bz = (sizeof(struct arts_db_buffer_s) + SIZE + 63u) & ~(size_t)63u;
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)aligned_alloc(64, bz);
  memset(b, 0, bz);
  atomic_init(&b->version, (uint64_t)1);
  for (unsigned int i = 0; i < SIZE; i++) {
    b->data[i] = (char)(0xC0u + i);
  }
  *bufp = b;
  b->cb = arts_shared_make(b, buf_deleter);
  arts_shared_slot_store(&d->cache.buffer, arts_shared_copy(b->cb));
  atomic_store_explicit(&d->cache.payload_pending, (uint8_t)0,
                        memory_order_relaxed);
  CHECK(atomic_load_explicit(&d->hver, memory_order_relaxed) == 1u &&
        round_word_of(d) == 0u);
  return d;
}
static void make_block(unsigned int holds) {
  g_db_deleted = 0;
  g_buf_deleted = 0;
  g_db = make_db(GUID_X, holds, &g_buf);
  for (int i = 0; i < MAXEDT; i++) {
    g_edt[i] = NULL;
  }
  for (unsigned int i = 0; i < holds; i++) {
    make_edt((int)i);
  }
}
/* Y, a second block homed here, held for writing by one EDT. */
static void make_block_y(void) {
  g_dby_deleted = 0;
  g_bufy_deleted = 0;
  g_dby = make_db(GUID_Y, 1u, &g_bufy);
}

/* ---- the wire ---- */

enum msg_kind { M_INVALIDATE = 1, M_RESPONSE, M_PUT };
#define MAXMSG 16
static struct {
  enum msg_kind kind;
  arts_guid_t guid;
  unsigned int rank;
  int call;
  uint64_t version;
  uint64_t round_token; /* an INVALIDATE's */
  uint64_t home_token;  /* a GRANT_RESPONSE's */
  uint32_t number;      /* a GRANT_RESPONSE's */
  uint64_t token;
  uint64_t txid;
  uint64_t cookie;
  uint64_t data_size;
  /* At the send: the round word and its acks, the publication axis, the
   * home's word, and the counters of the record the scenario watches. */
  uintptr_t round;
  uintptr_t round_x; /* X's round word, whatever the message's block */
  uint32_t acks;
  uint64_t hver;
  unsigned int wc;
  uint32_t watch_due;
  uint8_t watch_done;
  int rounds_run;
} g_msg[MAXMSG];
static int g_nmsg;
/* The record whose edge serves: the one whose waiter is pushed at the
 * scenario's version of the scenario's block. */
static arts_guid_t g_watch_guid;
static uint64_t g_watch_version;
static struct arts_cut_s *g_watch;
static int g_rounds_run;

static int record(enum msg_kind k, unsigned int rank, arts_guid_t guid) {
  CHECK(g_nmsg < MAXMSG);
  struct arts_db_s *d = blk(guid);
  int i = g_nmsg++;
  memset(&g_msg[i], 0, sizeof(g_msg[i]));
  g_msg[i].kind = k;
  g_msg[i].guid = guid;
  g_msg[i].rank = rank;
  g_msg[i].call = g_call;
  g_msg[i].round = round_word_of(d);
  g_msg[i].round_x = round_word();
  g_msg[i].acks =
      atomic_load_explicit(&d->round.round_acks, memory_order_relaxed);
  g_msg[i].hver = atomic_load_explicit(&d->hver, memory_order_relaxed);
  g_msg[i].wc =
      atomic_load_explicit(&d->cache.writer_count, memory_order_relaxed);
  g_msg[i].watch_due =
      g_watch != NULL
          ? atomic_load_explicit(&g_watch->due, memory_order_relaxed)
          : UINT32_MAX;
  g_msg[i].watch_done =
      g_watch != NULL
          ? atomic_load_explicit(&g_watch->done, memory_order_relaxed)
          : 0xFFu;
  g_msg[i].rounds_run = g_rounds_run;
  return i;
}

/* The grant's PUT of the home's bytes into the requester's landing: its
 * local completion is run by the test. */
static void (*g_put_cb)(void *);
static void *g_put_arg;
void arts_net_put_payload(int r, uint64_t addr, uint64_t key, uint64_t txid,
                          const void *src, uint64_t len, void (*cb)(void *),
                          void *arg) {
  CHECK(r == (int)REQ && addr == REQ_ADDR && key == REQ_KEY &&
        txid == REQ_TXID && len == SIZE);
  struct arts_db_buffer_s *b = arts_db_buf_from_data((void *)(uintptr_t)src);
  CHECK(b == g_buf || (b == g_bufy && g_bufy != NULL));
  CHECK(cb == arts_db_buf_ref_release_cb && g_put_cb == NULL);
  g_put_cb = cb;
  g_put_arg = arg;
  (void)record(M_PUT, (unsigned int)r, b == g_buf ? GUID_X : GUID_Y);
}
static void complete_put(void) {
  if (g_put_cb != NULL) {
    void (*cb)(void *) = g_put_cb;
    g_put_cb = NULL;
    cb(g_put_arg);
  }
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  (void)length;
  struct arts_msg_header_s *h = (struct arts_msg_header_s *)message;
  CHECK(h->message_type == MSG_DB_INV_INVALIDATE && rank == (int)REQ);
  struct arts_msg_inv_invalidate_packet_s *p =
      (struct arts_msg_inv_invalidate_packet_s *)message;
  int i = record(M_INVALIDATE, (unsigned int)rank, p->db_guid);
  g_msg[i].round_token = p->round_token;
}

/* The grant, the home's GRANT_RESPONSE to the requester; the trailing map is
 * the sender's to free. */
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_fn)(void *)) {
  (void)length;
  (void)offset;
  (void)size;
  struct arts_msg_grant_response_packet_s *p =
      (struct arts_msg_grant_response_packet_s *)message;
  CHECK(p->header.message_type == MSG_DB_GRANT_RESPONSE && rank == (int)REQ);
  int i = record(M_RESPONSE, (unsigned int)rank, p->db_guid);
  g_msg[i].version = p->version;
  g_msg[i].home_token = p->home_token;
  g_msg[i].number = p->number;
  g_msg[i].token = p->token;
  g_msg[i].txid = p->rdzv_txid;
  g_msg[i].cookie = p->rdzv_cookie;
  g_msg[i].data_size = p->data_size;
  free_fn(payload);
}

static int count_msg_of(enum msg_kind k, arts_guid_t g) {
  int n = 0;
  for (int i = 0; i < g_nmsg; i++) {
    n += g_msg[i].kind == k && g_msg[i].guid == g;
  }
  return n;
}
static int count_msg(enum msg_kind k) { return count_msg_of(k, GUID_X); }
static int find_msg_of(enum msg_kind k, arts_guid_t g) {
  for (int i = 0; i < g_nmsg; i++) {
    if (g_msg[i].kind == k && g_msg[i].guid == g) {
      return i;
    }
  }
  fail_at("an expected message did not leave", __LINE__);
}
static int find_msg(enum msg_kind k) { return find_msg_of(k, GUID_X); }

/* ---- the rounds and the drives ---- */

#define MAXROUND 8
static struct {
  arts_guid_t guid;
  int call;
  uintptr_t word;   /* the round word as the run found it */
  uintptr_t word_x; /* X's round word then */
} g_round[MAXROUND];
static void (*g_on_drive)(void);

static void round_ran(struct arts_db_s *db) {
  CHECK(g_rounds_run < MAXROUND);
  g_round[g_rounds_run].guid = db->cache.db_guid;
  g_round[g_rounds_run].call = g_call;
  g_round[g_rounds_run].word = round_word_of(db);
  g_round[g_rounds_run].word_x = round_word();
  g_rounds_run++;
}
/* A scenario acts inside a claimer's drive, after its claim and before its
 * stamp, through a hook that runs once. */
static void drive_began(void) {
  void (*h)(void) = g_on_drive;
  if (h != NULL) {
    g_on_drive = NULL;
    h();
  }
}

/* ---- the flight's steps ---- */

#define MAXSTEP 32
static struct {
  arts_guid_t guid;
  unsigned int step;
  uint64_t version;
  int call;
  struct arts_cut_s *pushed; /* PUSHED: the record whose waiter it pushed */
  uint32_t pushed_due;       /* ACK: the pushed record of that version */
  uint32_t watch_due;        /* ACK: the watched record */
} g_step[MAXSTEP];
static int g_nstep;
static int g_q5_checks;
/* The acknowledgement of a flight a release claimed while its EDT's queue
 * was run inside the round's hold, and the units its record must owe there:
 * its waiter's and its gate's, its frame having returned once it pushed its
 * entry on the held round. */
static uint64_t g_pushed_v;
static uint32_t g_pushed_owes;
/* The records an acknowledgement drained, with their counters at its entry;
 * one acknowledgement of a block runs at a time on a call. */
#define MAXREC 4
static struct arts_cut_s *g_ack_rec[MAXREC];
static uint32_t g_ack_due[MAXREC];
static int g_nack_rec;

static void ack_note(arts_lf_link_t *n) {
  for (; n != NULL; n = atomic_load_explicit(&n->next, memory_order_relaxed)) {
    struct arts_cut_s *c = ((struct arts_db_pub_waiter_s *)n)->cut;
    bool seen = false;
    for (int k = 0; k < g_nack_rec; k++) {
      seen = seen || g_ack_rec[k] == c;
    }
    if (!seen) {
      CHECK(g_nack_rec < MAXREC);
      g_ack_rec[g_nack_rec] = c;
      g_ack_due[g_nack_rec] =
          atomic_load_explicit(&c->due, memory_order_relaxed);
      g_nack_rec++;
    }
  }
}

/* The record a PUSHED step of `version` of block g reported. */
static struct arts_cut_s *pushed_record(arts_guid_t g, uint64_t v) {
  for (int i = 0; i < g_nstep; i++) {
    if (g_step[i].step == ARTS_DB_PUBLISH_STEP_PUSHED && g_step[i].guid == g &&
        g_step[i].version == v) {
      return g_step[i].pushed;
    }
  }
  return NULL;
}

static void step_hook(arts_guid_t db, unsigned int step, uint64_t v,
                      bool last) {
  struct arts_db_s *d = blk(db);
  CHECK(!last);
  CHECK(g_nstep < MAXSTEP);
  int i = g_nstep++;
  g_step[i].guid = db;
  g_step[i].step = step;
  g_step[i].version = v;
  g_step[i].call = g_call;
  g_step[i].pushed = NULL;
  g_step[i].pushed_due = UINT32_MAX;
  g_step[i].watch_due =
      g_watch != NULL
          ? atomic_load_explicit(&g_watch->due, memory_order_relaxed)
          : UINT32_MAX;
  if (step == ARTS_DB_PUBLISH_STEP_PUSHED) {
    /* The frame's own waiter tops the stack. */
    struct arts_db_pub_waiter_s *w =
        (struct arts_db_pub_waiter_s *)atomic_load_explicit(
            &d->cache.pub_waiters.head, memory_order_relaxed);
    CHECK(w != NULL && w == &w->cut->q.waiter && w->version == v);
    g_step[i].pushed = w->cut;
    if (db == g_watch_guid && v == g_watch_version) {
      CHECK(g_watch == NULL);
      g_watch = w->cut;
    }
    return;
  }
  if (step == ARTS_DB_PUBLISH_STEP_ACK) {
    /* Inside the round's hold, before the drain. */
    CHECK((round_word_of(d) & INV_ROUND_OPEN) != 0u);
    g_nack_rec = 0;
    ack_note(atomic_load_explicit(&d->cache.pub_parked, memory_order_relaxed));
    ack_note(
        atomic_load_explicit(&d->cache.pub_waiters.head, memory_order_relaxed));
    struct arts_cut_s *own = pushed_record(db, v);
    if (own != NULL) {
      g_step[i].pushed_due =
          atomic_load_explicit(&own->due, memory_order_relaxed);
    }
    if (db == GUID_X && v == g_pushed_v &&
        g_step[i].pushed_due != g_pushed_owes) {
      printf("the acknowledgement of version %llu found its record owing %u "
             "unit(s)\n",
             (unsigned long long)v, (unsigned int)g_step[i].pushed_due);
      fail_at("a release run inside the round's hold was acknowledged before "
              "its frame returned: it did not push its entry on the held "
              "round",
              __LINE__);
    }
    return;
  }
  /* LOOKED, LANDED, RELAUNCHED: the acknowledgement's transition has not
   * taken any unit of a record it drained. */
  for (int k = 0; k < g_nack_rec; k++) {
    uint32_t d = atomic_load_explicit(&g_ack_rec[k]->due, memory_order_relaxed);
    if (d != g_ack_due[k]) {
      printf("at step %u of the acknowledgement of version %llu a drained "
             "record owes %u unit(s), %u at the acknowledgement's entry\n",
             step, (unsigned long long)v, (unsigned int)d,
             (unsigned int)g_ack_due[k]);
      fail_at("a covered record lost a unit before the handler's transition",
              __LINE__);
    }
  }
  g_q5_checks++;
}

/* Block g's steps in the log, as letters: P pushed, A ack, L looked, D
 * landed, R relaunched. */
static const char *steps_of(arts_guid_t g) {
  static char s[MAXSTEP + 1];
  static const char letter[] = "PALDR";
  int n = 0;
  for (int i = 0; i < g_nstep; i++) {
    if (g_step[i].guid == g) {
      s[n++] = g_step[i].step < 5u ? letter[g_step[i].step] : '?';
    }
  }
  s[n] = '\0';
  return s;
}
#define STEPS_OF(g, expected)                                                  \
  do {                                                                         \
    if (strcmp(steps_of(g), expected) != 0) {                                  \
      printf("steps %s, expected %s\n", steps_of(g), expected);                \
      fail_at("the flight's steps came in another order", __LINE__);           \
    }                                                                          \
  } while (0)
#define STEPS(expected) STEPS_OF(GUID_X, expected)
/* Block g's nth ACK step. */
static int ack_step_of(arts_guid_t g, int nth) {
  for (int i = 0; i < g_nstep; i++) {
    if (g_step[i].guid == g && g_step[i].step == ARTS_DB_PUBLISH_STEP_ACK &&
        nth-- == 0) {
      return i;
    }
  }
  fail_at("no such acknowledgement", __LINE__);
}
static int ack_step(int nth) { return ack_step_of(GUID_X, nth); }

/* ---- the other rank's messages, each on a call that runs no EDT ---- */

static int as_handler(void (*f)(void *), void *arg) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  arts_current_edt = NULL;
  tl_turn = NULL;
  int outer = call_enter();
  int id = g_call;
  f(arg);
  call_leave(outer);
  CHECK(tl_turn == NULL);
  tl_turn = turn;
  arts_current_edt = self;
  return id;
}

static void request_body(void *arg) {
  struct arts_db_grant_request_args_s *a =
      (struct arts_db_grant_request_args_s *)arg;
  arts_handler_db_grant_request(blk(a->db_guid), a);
}
/* The requester's write request of block g, advertising its landing. */
static int hand_request_on(arts_guid_t g) {
  struct arts_db_grant_request_args_s a;
  memset(&a, 0, sizeof(a));
  a.requester = REQ;
  a.db_guid = g;
  a.rdzv.addr = REQ_ADDR;
  a.rdzv.key = REQ_KEY;
  a.rdzv.txid = REQ_TXID;
  a.rdzv.cookie = REQ_COOKIE;
  a.have_version = ARTS_GRANT_VERSION_NONE;
  a.token = REQ_TOKEN;
  return as_handler(request_body, &a);
}
static int hand_request(void) { return hand_request_on(GUID_X); }

static void ack_body(void *arg) {
  arts_handler_db_inv_invalidate_ack(
      (const struct arts_msg_inv_invalidate_ack_packet_s *)arg);
}
/* The requester's acknowledgement of block g's round's INVALIDATE, echoing
 * its round token. */
static int hand_invalidate_ack_on(arts_guid_t g) {
  int i = find_msg_of(M_INVALIDATE, g);
  CHECK(g_msg[i].round_token == arts_db_token(blk(g)));
  struct arts_msg_inv_invalidate_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_INVALIDATE_ACK);
  p.header.rank = REQ;
  p.db_guid = g;
  p.round_token = g_msg[i].round_token;
  return as_handler(ack_body, &p);
}
static int hand_invalidate_ack(void) { return hand_invalidate_ack_on(GUID_X); }

#if REVOKES
static void confirm_body(void *arg) {
  arts_handler_db_grant_confirm(
      (const struct arts_msg_grant_confirm_packet_s *)arg);
}
/* The new owner's CONFIRM of block g, which ends the home's tenure. */
static void hand_confirm_on(arts_guid_t g) {
  int i = find_msg_of(M_RESPONSE, g);
  struct arts_msg_grant_confirm_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GRANT_CONFIRM);
  p.header.rank = REQ;
  p.db_guid = g;
  p.token = REQ_DB_TOKEN;
  p.home_token = g_msg[i].home_token;
  p.number = g_msg[i].number;
  (void)as_handler(confirm_body, &p);
}
static void hand_confirm(void) { hand_confirm_on(GUID_X); }
#endif

/* ---- the EDTs' operations ---- */

static int g_sync_runs;
static int g_sync_call;
static void sync_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  (void)args;
  g_sync_runs++;
  g_sync_call = g_call;
}
/* A synchronizing operation of EDT e, by the admission's own entry. */
static void issue_sync(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  int dummy = 0;
  arts_edt_queue_issue(g_edt[e]->q, ARTS_EDT_QUEUE_SYNC_OP,
                       (arts_guid_t)0x4001u, sync_run, &dummy, sizeof(dummy));
  arts_current_edt = self;
}

static void end_edt(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  if (arts_edt_queue_end(g_edt[e]->q)) {
    arts_shared_ptr_t r = g_edt[e]->self_cb;
    arts_shared_release(&r);
  }
  arts_current_edt = self;
}

/* The record of block g EDT e's at-call frame appended last. */
static struct arts_cut_s *last_pub_on(int e, arts_guid_t g) {
  struct arts_edt_queue_s *q = g_edt[e]->q;
  CHECK(q != NULL && q->tail_link != &q->first);
  struct arts_edt_queue_entry_s *last =
      (struct arts_edt_queue_entry_s *)q->tail_link;
  CHECK(last->obj == g && last->u.cut.site == ARTS_CUT_PUBLISH);
  return &last->u.cut;
}
static struct arts_cut_s *last_pub(int e) { return last_pub_on(e, GUID_X); }

static void *payload_of(arts_guid_t g) {
  return g == GUID_X ? g_buf->data : g_bufy->data;
}

/* EDT e's write half of block g at the call; returns its call's number. */
static int as_edt_on(int e, arts_guid_t g,
                     void (*f)(struct arts_db_cache_s *, void *)) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  CHECK(tl_turn == NULL);
  int outer = call_enter();
  int id = g_call;
  f(&blk(g)->cache, payload_of(g));
  call_leave(outer);
  CHECK(tl_turn == NULL);
  arts_current_edt = self;
  return id;
}
static int as_edt(int e, void (*f)(struct arts_db_cache_s *, void *)) {
  return as_edt_on(e, GUID_X, f);
}
static int release_by(int e) { return as_edt(e, arts_db_release_rw); }
static int publish_by(int e) { return as_edt(e, arts_db_publish_rw); }

/* A release of X issued behind a live entry of its EDT naming X, which the
 * admission parks: its frame runs at its turn on whichever thread holds the
 * EDT's queue. */
static int g_turn_runs;
static int g_turn_call;
static struct arts_cut_s *g_turn_rec;
static void release_run(struct arts_edt_queue_entry_s *turn, void *args) {
  arts_guid_t g;
  memcpy(&g, args, sizeof(g));
  g_turn_runs++;
  g_turn_call = g_call;
  CHECK(turn != NULL && tl_turn == turn);
  arts_db_release_rw(&blk(g)->cache, payload_of(g));
  g_turn_rec = &turn->u.cut;
  CHECK(atomic_load_explicit(&turn->stage, memory_order_relaxed) ==
        ARTS_EDT_QUEUE_CUT);
}
static void issue_release_on(int e, arts_guid_t g) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  arts_edt_queue_issue(g_edt[e]->q, ARTS_EDT_QUEUE_DATA_OP, g, release_run, &g,
                       sizeof(g));
  arts_current_edt = self;
}
static void issue_release(int e) { issue_release_on(e, GUID_X); }

/* ---- per-scenario frame ---- */

static long g_allocs0;
static uint64_t g_live0;

static void begin(const char *name, uint64_t watch_version) {
  g_scenario = name;
  g_nmsg = 0;
  g_watch_guid = GUID_X;
  g_watch_version = watch_version;
  g_watch = NULL;
  g_dby = NULL;
  g_bufy = NULL;
  g_rounds_run = 0;
  g_on_drive = NULL;
  g_call = 0;
  g_ncall = 0;
  g_nstep = 0;
  g_q5_checks = 0;
  g_pushed_v = 0u;
  g_pushed_owes = 0u;
  g_nack_rec = 0;
  g_sync_runs = 0;
  g_sync_call = 0;
  g_turn_runs = 0;
  g_turn_call = 0;
  g_turn_rec = NULL;
  g_put_cb = NULL;
  g_allocs0 = g_live_allocs;
  arts_db_publish_step_hook = step_hook;
#ifdef ARTS_DEBUG_TEARDOWN
  g_live0 = arts_edt_queue_entries_live();
#else
  g_live0 = 0u;
#endif
}

static uint64_t live(void) {
#ifdef ARTS_DEBUG_TEARDOWN
  return arts_edt_queue_entries_live() - g_live0;
#else
  uint64_t n = 0;
  for (int i = 0; i < MAXEDT; i++) {
    struct arts_edt_queue_s *q =
        g_edt[i] != NULL && g_edt_freed[i] == 0 ? g_edt[i]->q : NULL;
    if (q != NULL) {
      n +=
          q->appended - atomic_load_explicit(&q->retired, memory_order_relaxed);
    }
  }
  return n;
#endif
}

static uint32_t due(struct arts_cut_s *c) {
  return atomic_load_explicit(&c->due, memory_order_relaxed);
}
static bool done(struct arts_cut_s *c) {
  return atomic_load_explicit(&c->done, memory_order_relaxed) == 1u;
}

/* The block's request waits at the home, revocation armed or request
 * queued, with `holds` writers under the right. */
static void expect_waiting(unsigned int holds) {
  CHECK(wc() == WC_HOLDS(holds));
#if REVOKES
  CHECK(g_db->cache.incoming_new_owner == REQ && baton() == 1u);
#else
  CHECK(request_queued() && baton() == 0u);
#endif
  CHECK(count_msg(M_RESPONSE) == 0);
}

/* The grant left once, to the requester, with the home's bytes at the
 * version the release stamped, after the round's stamp (`stamp`) and after
 * the watched record's last unit, on call `call`, the round word then
 * `round`; and the requester is served: the home holds the right no more,
 * nothing is queued, the baton is down once the tenure ended. */
static void expect_served(uint64_t stamp, int call, uintptr_t round) {
  CHECK(count_msg(M_RESPONSE) == 1 && count_msg(M_PUT) == 1);
  int p = find_msg(M_PUT);
  int r = find_msg(M_RESPONSE);
  CHECK(p < r && g_msg[r].rank == REQ && g_msg[r].call == call);
  CHECK(g_msg[r].version == stamp && g_msg[r].txid == REQ_TXID &&
        g_msg[r].cookie == REQ_COOKIE && g_msg[r].token == REQ_TOKEN &&
        g_msg[r].data_size == SIZE);
  CHECK(g_msg[r].hver >= stamp);
  CHECK(g_msg[r].watch_due == 0u && g_msg[r].watch_done == 0u);
  CHECK(g_msg[r].round == round);
  CHECK(g_msg[r].wc == 0u);
#if REVOKES
  CHECK(g_msg[r].home_token == arts_db_token(g_db));
  CHECK(g_db->cache.incoming_new_owner == ARTS_NO_PENDING_OWNER);
  CHECK(baton() == 1u);
  hand_confirm();
  CHECK(arts_db_holder_rank(atomic_load_explicit(&g_db->rw_holder,
                                                 memory_order_relaxed)) == REQ);
#else
  CHECK(g_msg[r].home_token == 0u);
  CHECK(!request_queued());
#endif
  CHECK(baton() == 0u && wc() == 0u);
  complete_put();
}

/* The scenario's EDTs end, their counts go, then the descriptor's and the
 * buffer's: each goes exactly at its last count, and nothing the runtime
 * allocated is left. */
static void finish(void) {
  CHECK(live() == 0u);
  CHECK(g_put_cb == NULL);
  CHECK(flight() == 0u && round_word() == 0u && round_acks() == 0u);
  CHECK(atomic_load_explicit(&g_db->cache.pub_waiters.head,
                             memory_order_relaxed) == NULL);
  CHECK(atomic_load_explicit(&g_db->cache.pub_parked, memory_order_relaxed) ==
        NULL);
  for (int i = 0; i < MAXEDT; i++) {
    if (g_edt[i] == NULL || g_edt_freed[i] != 0) {
      continue;
    }
    if (g_edt_installed[i]) {
      g_edt_installed[i] = false;
      arts_shared_ptr_t h = g_edt[i]->self_cb;
      arts_shared_release(&h);
    }
    CHECK(g_edt_freed[i] == 1);
  }
  CHECK(g_db_deleted == 0 && refs(g_db->self_cb) == 1);
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  CHECK(g_db_deleted == 1);
  CHECK(g_buf_deleted == 0);
  h = g_buf->cb;
  arts_shared_release(&h);
  CHECK(g_buf_deleted == 1);
  if (g_dby != NULL) {
    CHECK(round_word_of(g_dby) == 0u &&
          atomic_load_explicit(&g_dby->round.round_acks,
                               memory_order_relaxed) == 0u &&
          atomic_load_explicit(&g_dby->cache.pub_flight,
                               memory_order_relaxed) == 0u);
    CHECK(g_dby_deleted == 0 && refs(g_dby->self_cb) == 1);
    h = g_dby->self_cb;
    arts_shared_release(&h);
    CHECK(g_dby_deleted == 1 && g_bufy_deleted == 0);
    h = g_bufy->cb;
    arts_shared_release(&h);
    CHECK(g_bufy_deleted == 1);
  }
  quarantine_flush();
  CHECK(g_live_allocs == g_allocs0);
  arts_db_publish_step_hook = NULL;
  printf("ok   %s\n", g_scenario);
}

/* ---- the edge on the releasing worker ---- */

/* E holds X alone and the requester's write request waits at the home; no
 * other rank holds a copy.  E's release bumps X to version 2, claims the
 * flight, and the flight's publish runs the round inside the call: it
 * stamps version 2, finds no target and finishes there, and its
 * acknowledgement takes the record's waiter's and gate's units after the
 * landing.  The round's hold ends; the frame's own drop then takes the last
 * unit and runs the edge on E's call, after the round: the grant leaves
 * once, to the requester. */
static void edge_on_worker(void) {
  begin("the release's edge on its own call, the round with no target", 2u);
  make_block(1u);
  (void)hand_request();
  expect_waiting(1u);
  CHECK(g_nmsg == 0);
  int rel = release_by(0);
  CHECK(g_watch == last_pub(0) && done(g_watch));
  STEPS("PALD");
  CHECK(version() == 2u && hver() == 2u);
  CHECK(g_rounds_run == 1 && g_round[0].call == rel &&
        g_round[0].word == INV_ROUND_OPEN);
  CHECK(g_step[ack_step(0)].call == rel && g_step[ack_step(0)].watch_due == 3u);
  CHECK(count_msg(M_INVALIDATE) == 0);
  CHECK(live() == 0u);
  end_edt(0);
  expect_served(2u, rel, 0u);
  CHECK(g_msg[find_msg(M_RESPONSE)].rounds_run == 1);
  CHECK(g_q5_checks == 2);
  finish();
}

/* F, a second writer of X on the home, publishes inside E's flight, after
 * E's claim and before its stamp, and joins it; F's release and a
 * synchronizing operation of F's park behind F's publish.  E's
 * acknowledgement covers F's publish and closes its record on E's call,
 * inside the round's hold, which runs F's parked release there: it claims
 * the landed flight, its publish finds the round held and pushes its entry,
 * and its frame returns with its record owing that flight's units; the
 * round's loop takes the entry on E's call, and that acknowledgement closes
 * F's release's record, whose edge drops F's hold, E's still under the
 * right; F's parked operation runs after it.  The round's hold ends; E's
 * frame's drop runs E's edge, which finds the last hold and serves the
 * requester once, after both rounds' stamps. */
static struct arts_cut_s *g_f_pub;
static void f_publishes_inside(void) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  tl_turn = NULL;
  (void)publish_by(1);
  g_f_pub = last_pub(1);
  CHECK(due(g_f_pub) == 1u && !done(g_f_pub));
  issue_release(1);
  issue_sync(1);
  CHECK(g_turn_runs == 0 && g_sync_runs == 0);
  tl_turn = turn;
  arts_current_edt = self;
}
static void edge_on_worker_parked(void) {
  begin("the release's edge on its own call after another EDT's parked "
        "release pushed on the held round",
        2u);
  make_block(2u);
  (void)hand_request();
  expect_waiting(2u);
  g_f_pub = NULL;
  g_on_drive = f_publishes_inside;
  g_pushed_v = 4u;
  g_pushed_owes = 2u;
  int rel = release_by(0);
  CHECK(g_on_drive == NULL && g_f_pub != NULL);
  CHECK(g_watch == last_pub(0) && done(g_watch));
  /* E bumped to 2, F's publish to 3 inside E's drive, F's parked release to
   * 4. */
  CHECK(version() == 4u && hver() == 4u);
  /* E's push; F's push, which joined; E's acknowledgement, which looks again
   * on F's join; F's release's push at its turn and its flight's
   * acknowledgement. */
  STEPS("PPALLDPALD");
  CHECK(g_turn_runs == 1 && g_turn_call == rel && g_turn_rec != NULL);
  CHECK(done(g_f_pub) && done(g_turn_rec));
  CHECK(g_sync_runs == 1 && g_sync_call == rel);
  /* Two rounds on E's call, under its hold: E's own, then the entry F's
   * release pushed on the held round, which the loop took. */
  CHECK(g_rounds_run == 2);
  CHECK(g_round[0].call == rel && g_round[0].word == INV_ROUND_OPEN);
  CHECK(g_round[1].call == rel && g_round[1].word == INV_ROUND_OPEN);
  /* E's flight's acknowledgement, stamped at F's publish's version, came
   * inside E's call, before E's frame's drop, and found F's publish's record
   * owing its waiter's unit alone; F's release's found its record owing
   * that flight's units alone: its frame had returned before the round ran
   * it. */
  CHECK(g_step[ack_step(0)].call == rel && g_step[ack_step(0)].version == 3u &&
        g_step[ack_step(0)].watch_due == 3u &&
        g_step[ack_step(0)].pushed_due == 1u);
  CHECK(g_step[ack_step(1)].call == rel && g_step[ack_step(1)].version == 4u &&
        g_step[ack_step(1)].pushed_due == 2u);
  CHECK(live() == 0u);
  end_edt(0);
  end_edt(1);
  expect_served(4u, rel, 0u);
  CHECK(g_msg[find_msg(M_RESPONSE)].rounds_run == 2);
  CHECK(g_q5_checks == 5);
  finish();
}

/* A zero edge on the worker that holds another block's round.  Y, a second
 * block homed here, is held by F alone, the requester caches it and its
 * write request on Y waits at the home.  F publishes Y: Y's round targets
 * the copy and is armed, F's record of Y open.  Inside E's flight of X, after
 * E's claim and before its stamp, F publishes X and joins that flight, F's
 * release of Y parks behind F's publish of Y, and Y's INVALIDATE_ACK, handed
 * then on a call of its own, closes F's publish of Y there; F's queue stops at
 * its open publish of X.  E's acknowledgement of X, on E's call inside X's
 * round, closes F's publish of X and runs F's parked release of Y at its turn:
 * Y's round, its copy retired, has no target and finishes inside that frame,
 * and the frame's own drop, after Y's round ended, takes the record's last
 * unit and runs Y's edge, which finds Y's last hold and serves the requester
 * once, on E's call, X's round still held. */
static struct arts_cut_s *g_f_pub_y;
static void f_publishes_x_parks_y(void) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  tl_turn = NULL;
  (void)publish_by(1);
  g_f_pub = last_pub(1);
  CHECK(due(g_f_pub) == 1u && !done(g_f_pub));
  issue_release_on(1, GUID_Y);
  CHECK(g_turn_runs == 0);
  (void)hand_invalidate_ack_on(GUID_Y);
  CHECK(done(g_f_pub_y) && !done(g_f_pub) && g_turn_runs == 0);
  tl_turn = turn;
  arts_current_edt = self;
}
static void edge_on_worker_nested(void) {
  begin("another block's edge on the worker that holds this block's round", 3u);
  g_watch_guid = GUID_Y;
  make_block(2u);
  make_block_y();
  CHECK(arts_rank_bitset_set(&g_dby->roster, REQ));
  (void)hand_request_on(GUID_Y);
  struct arts_db_s *y = g_dby;
  CHECK(atomic_load_explicit(&y->cache.writer_count, memory_order_relaxed) ==
        WC_HOLDS(1u));
  int puby = as_edt_on(1, GUID_Y, arts_db_publish_rw);
  g_f_pub_y = last_pub_on(1, GUID_Y);
  CHECK(due(g_f_pub_y) == 2u && round_word_of(y) == INV_ROUND_OPEN &&
        count_msg_of(M_INVALIDATE, GUID_Y) == 1);
  g_f_pub = NULL;
  g_on_drive = f_publishes_x_parks_y;
  int rel = release_by(0);
  CHECK(g_on_drive == NULL && g_f_pub != NULL && done(g_f_pub));
  CHECK(g_turn_runs == 1 && g_turn_call == rel && g_turn_rec != NULL &&
        done(g_turn_rec) && g_watch == g_turn_rec);
  STEPS("PPALLD");
  STEPS_OF(GUID_Y, "PALDPALD");
  /* Y's second round ran on E's call, X's round held, and finished there. */
  CHECK(g_rounds_run == 3);
  CHECK(g_round[0].guid == GUID_Y && g_round[0].call == puby);
  CHECK(g_round[1].guid == GUID_X && g_round[1].call == rel);
  CHECK(g_round[2].guid == GUID_Y && g_round[2].call == rel &&
        g_round[2].word == INV_ROUND_OPEN &&
        g_round[2].word_x == INV_ROUND_OPEN);
  /* Y's grant: once, on E's call, after Y's second stamp and its record's
   * last unit, with X's round held and Y's ended. */
  CHECK(count_msg_of(M_RESPONSE, GUID_Y) == 1 &&
        count_msg_of(M_PUT, GUID_Y) == 1 && count_msg(M_RESPONSE) == 0 &&
        count_msg(M_INVALIDATE) == 0);
  int r = find_msg_of(M_RESPONSE, GUID_Y);
  CHECK(find_msg_of(M_PUT, GUID_Y) < r);
  CHECK(g_msg[r].call == rel && g_msg[r].rank == REQ &&
        g_msg[r].version == 3u && g_msg[r].hver == 3u &&
        g_msg[r].watch_due == 0u && g_msg[r].watch_done == 0u &&
        g_msg[r].round == 0u && g_msg[r].round_x == INV_ROUND_OPEN &&
        g_msg[r].wc == 0u && g_msg[r].txid == REQ_TXID &&
        g_msg[r].token == REQ_TOKEN);
#if REVOKES
  CHECK(g_msg[r].home_token == arts_db_token(y));
  CHECK(y->cache.incoming_new_owner == ARTS_NO_PENDING_OWNER);
  hand_confirm_on(GUID_Y);
  CHECK(arts_db_holder_rank(
            atomic_load_explicit(&y->rw_holder, memory_order_relaxed)) == REQ);
#else
  CHECK(g_msg[r].home_token == 0u &&
        !arts_home_grantreq_queue_pending(&y->pending_rw));
#endif
  CHECK(atomic_load_explicit(&y->grant_baton, memory_order_relaxed) == 0u);
  complete_put();
  /* F, still holding X, releases it at its call. */
  (void)release_by(1);
  STEPS("PPALLDPALD");
  CHECK(count_msg(M_RESPONSE) == 0);
  CHECK(live() == 0u);
  end_edt(0);
  end_edt(1);
  finish();
}

/* ---- the edge on the round's closer, a progress thread ---- */

/* The requester holds a copy of X (on the roster) and its write request
 * waits at the home.  E's release runs the round inside its call: it stamps
 * version 2, finds the copy and arms, sending the INVALIDATE, and the call
 * returns with E's frame's unit dropped and the record owing its waiter's
 * and gate's units; a synchronizing operation and E's end park behind it.
 * The INVALIDATE_ACK, handed on a call of its own, finishes the round there:
 * the acknowledgement lands the flight and takes both units, and the
 * continuation runs the edge on that call, inside the round's hold, which
 * serves the requester once; then the parked operation runs and the hold
 * ends. */
static void edge_on_progress(void) {
  begin("the release's edge on the round's last acknowledgement, inside the "
        "round's hold",
        2u);
  make_block(1u);
  CHECK(arts_rank_bitset_set(&g_db->roster, REQ));
  (void)hand_request();
  expect_waiting(1u);
  int rel = release_by(0);
  struct arts_cut_s *r = last_pub(0);
  CHECK(g_watch == r);
  STEPS("P");
  CHECK(version() == 2u && hver() == 2u);
  CHECK(g_rounds_run == 1 && g_round[0].call == rel);
  CHECK(count_msg(M_INVALIDATE) == 1 && count_msg(M_RESPONSE) == 0);
  CHECK(g_msg[find_msg(M_INVALIDATE)].call == rel);
  CHECK(due(r) == 2u && !done(r) && round_word() == INV_ROUND_OPEN &&
        round_acks() == 1u);
  expect_waiting(1u);
  issue_sync(0);
  end_edt(0);
  CHECK(g_sync_runs == 0 && live() == 2u);
  int ack = hand_invalidate_ack();
  STEPS("PALD");
  CHECK(g_step[ack_step(0)].call == ack &&
        g_step[ack_step(0)].pushed_due == 2u &&
        g_step[ack_step(0)].watch_due == 2u);
  CHECK(done(r) && g_sync_runs == 1 && g_sync_call == ack);
  CHECK(g_rounds_run == 1);
  expect_served(2u, ack, INV_ROUND_OPEN);
  CHECK(g_msg[find_msg(M_RESPONSE)].acks == 0u);
  CHECK(live() == 0u);
  CHECK(g_q5_checks == 2);
  finish();
}

/* The same round armed by E's publish; E's release is parked behind the
 * publish's record.  The INVALIDATE_ACK's call finishes the round and its
 * acknowledgement closes the publish's record there, inside the round's
 * hold, which runs E's parked release at its turn: its publish finds the
 * round held and pushes its entry, and its frame returns with its record
 * owing its flight's units.  The round's loop takes the entry on the same
 * call; the copy is retired, so that round has no target, and its
 * acknowledgement closes the release's record, whose edge finds the last
 * hold and serves the requester once, inside the round's hold, after the
 * second stamp.  E's parked synchronizing operation runs after it, and the
 * hold ends. */
static void edge_on_progress_parked(void) {
  begin("a parked release's edge inside the round its own publish pushed "
        "on",
        3u);
  make_block(1u);
  CHECK(arts_rank_bitset_set(&g_db->roster, REQ));
  (void)hand_request();
  expect_waiting(1u);
  int pub = publish_by(0);
  struct arts_cut_s *p = last_pub(0);
  CHECK(due(p) == 2u && round_word() == INV_ROUND_OPEN && round_acks() == 1u);
  CHECK(g_rounds_run == 1 && g_round[0].call == pub);
  issue_release(0);
  issue_sync(0);
  end_edt(0);
  CHECK(g_turn_runs == 0 && g_sync_runs == 0 && live() == 3u);
  g_pushed_v = 3u;
  g_pushed_owes = 2u;
  int ack = hand_invalidate_ack();
  CHECK(g_turn_runs == 1 && g_turn_call == ack && g_turn_rec != NULL);
  CHECK(g_watch == g_turn_rec);
  CHECK(done(p) && done(g_turn_rec));
  CHECK(version() == 3u && hver() == 3u);
  STEPS("PALDPALD");
  CHECK(g_rounds_run == 2 && g_round[1].call == ack &&
        g_round[1].word == INV_ROUND_OPEN);
  CHECK(g_step[ack_step(1)].call == ack && g_step[ack_step(1)].version == 3u &&
        g_step[ack_step(1)].pushed_due == 2u);
  CHECK(g_sync_runs == 1 && g_sync_call == ack);
  expect_served(3u, ack, INV_ROUND_OPEN);
  CHECK(g_msg[find_msg(M_RESPONSE)].rounds_run == 2);
  CHECK(live() == 0u);
  CHECK(g_q5_checks == 4);
  finish();
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
#if !defined(__SANITIZE_ADDRESS__)
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_fault;
  (void)sigaction(SIGSEGV, &sa, NULL);
  (void)sigaction(SIGBUS, &sa, NULL);
#endif
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(1u);
#endif
  edge_on_worker();
  edge_on_worker_parked();
  edge_on_worker_nested();
  edge_on_progress();
  edge_on_progress_parked();
  printf("PASS inv_home_round_chain\n");
  return 0;
}
