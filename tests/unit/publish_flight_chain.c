/* SPDX-License-Identifier: Apache-2.0
 *
 * The publish flight of a write half whose record lies in the releasing EDT's
 * queue, each order of its answers forced on one thread.  A write half off
 * the block's home, holding bytes, opens one record in the EDT's queue, pins
 * the block's descriptor for it and registers its waiter at the bumped
 * version before it looks at the flight; it claims the idle flight or joins
 * the one in the air.  A claimer registers the flight's gate; with a credit
 * it PUTs and sends the commit, without one it keeps the flight's buffer in
 * the record, charges the record's CTS counter for itself and for the CTS
 * before the announce leaves, and sends the announce.  Last the frame drops
 * its own units and returns.  A unit is charged before the push or the send
 * that lets its answer exist.  Whichever of the CTS's unit and the frame's
 * own drop takes the CTS counter to zero sends the PUT and the commit leg,
 * once.  The acknowledgement's handler stores the refilled credit, lands the
 * flight or relaunches it for the waiters at later versions, and only then
 * takes the units of the records it covered.  The unit that takes a record's
 * count to zero runs the release's continuation once: the count-dropping
 * edge for a release and a downgrade's write release (never for a publish),
 * with the ship of the write right when that edge is the zero edge a
 * revocation armed; then the record's held counts go, the record closes and
 * the EDT's operations parked behind it run in program order on that thread.
 * Every PUT hands a count of its own on the buffer it reads to its local
 * completion.
 *
 * The flight's, the arm's, the grant plane's, the queue's and the record's
 * sources are compiled in, and so is the transport's dispatcher, through
 * which the home's answers are handed; the wire is stubbed.  A send is
 * recorded where the wire sender would build it, with the counters and the
 * words its answer's handler acts on at that moment, and an answer is built
 * from the message it answers and dispatched either after the call that sent
 * it returned or from inside the send, before the sender's next step; a
 * PUT's local completion is run by the test, once.  A thread that hands an
 * answer runs no EDT, as a progress thread.  Where the injection hooks are
 * compiled, the flight's step hook checks at the handler's LOOKED, LANDED and
 * RELAUNCHED steps that no record the acknowledgement covers has lost a unit
 * yet, and the fuzz point and the step hook place another EDT's whole write
 * half, or another answer, inside a frame's or a handler's window.
 * Scenarios, by the order each forces:
 *   - a claimer with a credit: the acknowledgement after the frame's drop,
 *     with a synchronizing operation and the EDT's end parked behind the
 *     record; the acknowledgement inside the commit's send;
 *   - a claimer with no credit: the CTS after the frame's drop, taking the
 *     counter's zero itself, and inside the announce's send, the frame's own
 *     drop taking it; the acknowledgement after the commit the zero-taker
 *     sends and inside that commit's send; both answers inside their sends;
 *   - (injection hooks) two EDTs' records covered by one acknowledgement:
 *     the second EDT's write half claims inside the first one's push-to-look
 *     window, the first joins, both EDTs ended before the acknowledgement;
 *   - a joiner at a later version: the acknowledgement relaunches the flight
 *     before it takes the covered record's units, and the relaunch's own
 *     acknowledgement, after it or from inside the relaunch's commit send,
 *     covers the joiner; (injection hooks) a join inside the handler's window
 *     between its drain and its landing, which only a re-examination finds;
 *   - (injection hooks) a claimer whose waiter another EDT's flight covered
 *     before it looked: it claims a flight of its own, and its record waits
 *     for that flight's acknowledgement through its gate;
 *   - a release, a downgrade's write release and a publish, of a slot hold
 *     and of a created hold: the edge once, once and never;
 *   - a revocation armed before the acknowledgement: the edge at the zero
 *     count ships the right on the handler's call, after the landing and the
 *     record's unit, before the record closes and before the EDT's parked
 *     operation runs; a revocation after the acknowledgement ships on its
 *     own call;
 *   - a second write half of the block parked behind the first: run at its
 *     turn after the first record closed, by the acknowledgement's handler
 *     and by the EDT's own thread as the holder, opening its record in its
 *     own entry and claiming a flight of its own;
 *   - each PUT's own count on its buffer against the record's, the local
 *     completion before and after the acknowledgement, the caller's count
 *     and the slot's gone;
 *   - records whose answers the end cut, swept, with and without a credit;
 *   - the write halves that open no record: on the home rank, of a
 *     zero-size block, and with no hold to drop;
 *   - a relaunch whose acknowledgement refilled no credit, in a forked child
 *     that must end the run with the flight's own line.
 * Every scenario ends with nothing the runtime allocated left.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#if !defined(ARTS_VALIDITY_VAL) || !defined(ARTS_RETENTION_RETAIN) ||          \
    !defined(ARTS_READ_SOURCE_HOME)
#error "the cell of queued publish records that hands no grant back"
#endif

#include "coherence/coherence.c"
#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/grant.c"
#include "coherence/grant_home.c"
#include "coherence/grant_queue.c"
#include "coherence/grant_retain.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
#include "coherence/val/home.c"
/* The queue's decision points call the scenario's hook when it set one, and
 * the rank's end begins only where a scenario says. */
static bool g_rank_end;
static void (*g_qstep_hook)(int step);
#define ARTS_EDT_QUEUE_STEP(q, step)                                           \
  ((void)(q), g_qstep_hook != NULL ? g_qstep_hook((int)(step)) : (void)0)
#define ARTS_EDT_QUEUE_RANK_END() (g_rank_end)
#include "edt_queue.c"
#include "transport/dispatcher.c"

#include "move_stubs.h"
#include "utils/shared.c"

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef ARTS_READ_SOURCE_HOME
#error "this cell's write halves are queued records under the HOME read source"
#endif

#define HOME 0u
#define RELEASER 1u
#define NEXT_OWNER 2u
#define SIZE 64u
#define GUID_X arts_db_name_make(HOME, 1u, 0x91u)
#define GUID_Z arts_db_name_make(HOME, 0u, 0x93u)
#define CRED_ADDR 0x6100000ull
#define CRED_KEY 0x61ull
#define CTS_ADDR 0x6200000ull
#define CTS_KEY 0x62ull
#define CTS_COOKIE 0x6262ull
/* The credits the home mints: the one a scenario starts with, the CTS's, and
 * the refills its acknowledgements carry; each distinct. */
#define T_START 11u
#define T_CTS 21u
#define T_ACK1 31u
#define T_ACK2 41u
#define T_ACK3 51u

unsigned int arts_global_rank_id = RELEASER;
unsigned int arts_global_rank_count = 3u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"

static const char *g_scenario = "setup";

static _Noreturn void fail_at(const char *what, int line) {
  printf("FAIL publish_flight_chain: %s: %s (line %d)\n", g_scenario, what,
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

/* Set in a child a check forks to see the run end. */
static bool g_expect_abort;
#define EXPECTED_ABORT 42

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_expect_abort) {
    fflush(stdout);
    _exit(rc == 1 ? EXPECTED_ABORT : 1);
  }
  printf("FAIL publish_flight_chain: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

#if !defined(__SANITIZE_ADDRESS__)
#include <signal.h>
/* A frame that follows a pointer out of freed, filled memory faults; the
 * report names the scenario (stdout is unbuffered). */
static void on_fault(int sig) {
  static const char head[] = "FAIL publish_flight_chain: ";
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

/* The slot, as the cache keeps it. */
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }

/* A PUT's local completion: drops the count the PUT took on its source. */
void arts_db_buf_ref_release_cb(void *arg) {
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}

#ifdef ARTS_DEBUG_INJECTION
/* A scenario acts inside a frame's window through a hook, which stays armed
 * until it reports that it acted. */
static bool (*g_fuzz_hook)(void);
void arts_sched_fuzz_point(void) {
  bool (*h)(void) = g_fuzz_hook;
  if (h != NULL) {
    g_fuzz_hook = NULL;
    if (!h()) {
      g_fuzz_hook = h;
    }
  }
}
bool arts_net_send_held_read(int rank, const char *message,
                             unsigned int length) {
  (void)rank;
  (void)message;
  (void)length;
  return false;
}
#endif

/* Everything a write half's flight never reaches. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL publish_flight_chain: %s: %s reached\n", g_scenario,          \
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
UNREACHED(bool arts_db_buf_ensure(struct arts_db_cache_s *cache,
                                  uint64_t db_size))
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
UNREACHED(arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                                       arts_guid_t g))
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t g))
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
/* The dispatcher's other cases. */
UNREACHED(void arts_edt_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e, uint32_t n))
UNREACHED(void arts_event_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e))
UNREACHED(
    void arts_handler_db_create(const struct arts_msg_db_create_packet_s *p))
UNREACHED(void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p))
UNREACHED(void arts_handler_db_name_refill(
    const struct arts_msg_name_refill_packet_s *p))
UNREACHED(void arts_handler_db_name_batch(
    const struct arts_msg_name_batch_packet_s *p))
UNREACHED(void arts_handler_time_sync_request(void *p))
UNREACHED(void arts_handler_time_sync_response(void *p))
UNREACHED(void arts_steal_receive(const struct arts_msg_header_s *p))
UNREACHED(void arts_ooo_dispatch_or_defer_guid(arts_guid_t g, ooo_kind_t k,
                                               const void *a, uint32_t n))
UNREACHED(arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t g))

/* ---- the block, its buffers and the releasing EDTs ---- */

static struct arts_db_s *g_db;
static int g_db_deleted;
/* The hold's buffer, and a second one a scenario installs in the slot. */
static struct arts_db_buffer_s *g_buf;
static int g_buf_deleted;
static struct arts_db_buffer_s *g_buf2;
static int g_buf2_deleted;
#define MAXEDT 3
static struct arts_edt_s *g_edt[MAXEDT];
static int g_edt_freed[MAXEDT];
/* Whether a scenario's EDT still holds the count its install took. */
static bool g_edt_installed[MAXEDT];

static void db_deleter(void *p) {
  CHECK(p == g_db);
  g_db_deleted++;
  arts_db_cache_destructor(&g_db->cache);
  quarantine(p);
}

static void buf_deleter(void *p) {
  if (p == g_buf) {
    g_buf_deleted++;
  } else {
    CHECK(p == g_buf2);
    g_buf2_deleted++;
  }
  quarantine(p);
}

/* An EDT and, with it, its queue block, chunks and records, at its last
 * count. */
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
static uint64_t credit(void) {
  return atomic_load_explicit(&g_db->cache.home_pub_txid, memory_order_relaxed);
}
/* The word with the right, which stays at the last release, and n holds. */
#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))
static unsigned int wc(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_relaxed);
}
static unsigned int flight(void) {
  return atomic_load_explicit(&g_db->cache.pub_flight, memory_order_relaxed);
}
static uint64_t version(void) {
  return atomic_load_explicit(&g_buf->version, memory_order_relaxed);
}

static struct arts_db_buffer_s *make_buffer(void (*deleter)(void *),
                                            unsigned int seed) {
  size_t bz = (sizeof(struct arts_db_buffer_s) + SIZE + 63u) & ~(size_t)63u;
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)aligned_alloc(64, bz);
  memset(b, 0, bz);
  atomic_init(&b->version, (uint64_t)1);
  for (unsigned int i = 0; i < SIZE; i++) {
    b->data[i] = (char)(seed + i);
  }
  b->cb = arts_shared_make(b, deleter);
  return b;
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

/* The block held for writing on this rank, which is not its home, by `holds`
 * EDTs: the right and one count a hold.  The slot holds the hold's
 * buffer with a count of its own; the test's own counts stand for those a run
 * holds: on the descriptor, its install's; on the buffer, the hold's; on each
 * EDT, its install's and the runnable phase's. */
static void make_block(unsigned int holds, uint64_t start_credit) {
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->db_type = ARTS_DB;
  arts_db_cache_init(&g_db->cache, GUID_X, SIZE, ARTS_DB_INIT_CREATOR_REMOTE,
                     RELEASER);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)GUID_X);
  g_db_deleted = 0;
  atomic_store_explicit(&g_db->cache.writer_count, HELD(holds),
                        memory_order_relaxed);
  g_buf = make_buffer(buf_deleter, 0xA0u);
  g_buf_deleted = 0;
  g_buf2 = NULL;
  g_buf2_deleted = 0;
  arts_shared_slot_store(&g_db->cache.buffer, arts_shared_copy(g_buf->cb));
  atomic_store_explicit(&g_db->cache.payload_pending, (uint8_t)0,
                        memory_order_relaxed);
  if (start_credit != 0u) {
    atomic_store_explicit(&g_db->cache.home_pub_addr, (uint64_t)CRED_ADDR,
                          memory_order_relaxed);
    atomic_store_explicit(&g_db->cache.home_pub_rkey, (uint64_t)CRED_KEY,
                          memory_order_relaxed);
    atomic_store_explicit(&g_db->cache.home_pub_txid, start_credit,
                          memory_order_relaxed);
  }
  for (int i = 0; i < MAXEDT; i++) {
    g_edt[i] = NULL;
  }
  make_edt(0);
}

/* ---- the wire ---- */

enum msg_kind { M_PUT = 1, M_ANNOUNCE, M_COMMIT, M_GRANT };
#define MAXMSG 24
static struct {
  enum msg_kind kind;
  uint64_t version;
  uint64_t txid;
  uint64_t addr;
  uint64_t key;
  uint64_t cut;
  uint64_t data_size;
  uint64_t token;
  unsigned int rank;
  /* What the answer's handler will act on, at the send: the record whose
   * node tops the waiter stack (a claimer's gate, pushed just before its
   * sends), its counters and whether that node is its gate. */
  struct arts_cut_s *top;
  bool top_is_gate;
  uint32_t top_due;
  uint32_t top_cts;
  uint8_t top_done;
  /* The announce's own record: its counters and held buffer. */
  uint32_t cut_due;
  uint32_t cut_cts;
  arts_shared_ptr_t cut_source;
  unsigned int flight;
  unsigned int wc;
  int64_t src_refs;
  unsigned int stamp; /* operations run before the send */
} g_msg[MAXMSG];
static int g_nmsg;

/* An answer handed to its handler from inside the send of the message it
 * answers, before the sender's next step; NULL: the answer comes later. */
static void (*g_inside_announce)(void);
static void (*g_inside_commit)(void);

static unsigned int g_stamp;

static int record(enum msg_kind k) {
  CHECK(g_nmsg < MAXMSG);
  int i = g_nmsg++;
  memset(&g_msg[i], 0, sizeof(g_msg[i]));
  g_msg[i].kind = k;
  arts_lf_link_t *head =
      atomic_load_explicit(&g_db->cache.pub_waiters.head, memory_order_relaxed);
  if (head != NULL) {
    struct arts_db_pub_waiter_s *w = (struct arts_db_pub_waiter_s *)head;
    g_msg[i].top = w->cut;
    g_msg[i].top_is_gate = w == &w->cut->q.gate;
    g_msg[i].top_due = atomic_load_explicit(&w->cut->due, memory_order_relaxed);
    g_msg[i].top_cts = atomic_load_explicit(&w->cut->cts, memory_order_relaxed);
    g_msg[i].top_done =
        atomic_load_explicit(&w->cut->done, memory_order_relaxed);
  }
  g_msg[i].flight = flight();
  g_msg[i].wc = wc();
  g_msg[i].stamp = g_stamp;
  return i;
}

/* The PUTs' local completions, each run by the test once: until it runs,
 * the provider may still read the PUT's source. */
#define MAXPUT 8
static struct {
  void (*cb)(void *);
  void *arg;
  struct arts_db_buffer_s *buf;
  bool ran;
} g_put[MAXPUT];
static int g_nput;

static int puts_pending(struct arts_db_buffer_s *b) {
  int n = 0;
  for (int i = 0; i < g_nput; i++) {
    n += !g_put[i].ran && g_put[i].buf == b;
  }
  return n;
}

static void complete_put(int i) {
  CHECK(i >= 0 && i < g_nput && !g_put[i].ran);
  g_put[i].ran = true;
  g_put[i].cb(g_put[i].arg);
}

static void complete_puts(void) {
  for (int i = 0; i < g_nput; i++) {
    if (!g_put[i].ran) {
      complete_put(i);
    }
  }
}

/* The PUT reads the flight's bytes and hands a count of its own on their
 * buffer to its local completion. */
void arts_net_put_payload(int r, uint64_t addr, uint64_t key, uint64_t txid,
                          const void *src, uint64_t len, void (*cb)(void *),
                          void *arg) {
  CHECK(r == (int)HOME && len == SIZE);
  struct arts_db_buffer_s *b = arts_db_buf_from_data((void *)(uintptr_t)src);
  CHECK(b == g_buf);
  for (unsigned int i = 0; i < SIZE; i++) {
    CHECK(b->data[i] == (char)(0xA0u + i));
  }
  CHECK(cb == arts_db_buf_ref_release_cb && arg == (void *)g_buf->cb);
  CHECK(g_nput < MAXPUT);
  g_put[g_nput].cb = cb;
  g_put[g_nput].arg = arg;
  g_put[g_nput].buf = b;
  g_put[g_nput].ran = false;
  g_nput++;
  int i = record(M_PUT);
  g_msg[i].txid = txid;
  g_msg[i].addr = addr;
  g_msg[i].key = key;
  g_msg[i].rank = (unsigned int)r;
  g_msg[i].src_refs = refs(g_buf->cb);
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  (void)length;
  struct arts_msg_header_s *h = (struct arts_msg_header_s *)message;
  CHECK(h->message_type == MSG_DB_PUBLISH);
  CHECK(rank == (int)HOME);
  struct arts_msg_publish_packet_s *p =
      (struct arts_msg_publish_packet_s *)message;
  CHECK(p->db_guid == GUID_X && p->header.rank == RELEASER);
  CHECK(p->flags == 0u);
  CHECK(p->token == arts_db_token(g_db));
  bool announce = p->rdzv_txid == 0u;
  CHECK(p->data_size == SIZE);
  int i = record(announce ? M_ANNOUNCE : M_COMMIT);
  g_msg[i].version = p->version;
  g_msg[i].txid = p->rdzv_txid;
  g_msg[i].cut = p->cut;
  g_msg[i].data_size = p->data_size;
  g_msg[i].token = p->token;
  g_msg[i].rank = (unsigned int)rank;
  if (announce) {
    struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)p->cut;
    CHECK(c != NULL);
    g_msg[i].cut_due = atomic_load_explicit(&c->due, memory_order_relaxed);
    g_msg[i].cut_cts = atomic_load_explicit(&c->cts, memory_order_relaxed);
    g_msg[i].cut_source = c->q.held.source;
    if (g_inside_announce != NULL) {
      void (*answer)(void) = g_inside_announce;
      g_inside_announce = NULL;
      answer();
    }
    return;
  }
  /* A commit names no record: its acknowledgement completes the flight. */
  CHECK(p->cut == 0u);
  if (g_inside_commit != NULL) {
    void (*answer)(void) = g_inside_commit;
    g_inside_commit = NULL;
    answer();
  }
}

/* The ship of the write right: a GRANT_RESPONSE to the next owner, which
 * moves no bytes here (the next owner advertised no landing). */
static void (*g_on_grant)(int i);
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_fn)(void *)) {
  (void)length;
  (void)offset;
  (void)size;
  struct arts_msg_grant_response_packet_s *p =
      (struct arts_msg_grant_response_packet_s *)message;
  CHECK(p->header.message_type == MSG_DB_GRANT_RESPONSE);
  CHECK(rank == (int)NEXT_OWNER && p->db_guid == GUID_X);
  CHECK(p->rdzv_txid == 0u && p->data_size == SIZE);
  int i = record(M_GRANT);
  g_msg[i].version = p->version;
  g_msg[i].rank = (unsigned int)rank;
  g_msg[i].token = p->token;
  free_fn(payload);
  if (g_on_grant != NULL) {
    g_on_grant(i);
  }
}

static int find_msg(enum msg_kind k, int nth) {
  for (int i = 0; i < g_nmsg; i++) {
    if (g_msg[i].kind == k && nth-- == 0) {
      return i;
    }
  }
  fail_at("an expected message did not leave", __LINE__);
}
static int count_msg(enum msg_kind k) {
  int n = 0;
  for (int i = 0; i < g_nmsg; i++) {
    n += g_msg[i].kind == k;
  }
  return n;
}
static int last_msg(enum msg_kind k) {
  for (int i = g_nmsg; i-- > 0;) {
    if (g_msg[i].kind == k) {
      return i;
    }
  }
  fail_at("no such message was sent", __LINE__);
}

/* ---- the flight's steps (where the injection hooks are compiled) ---- */

/* An acknowledgement's expectation, set by the test before it hands it: the
 * records its version covers and each one's count when it was handed.  At
 * the handler's LOOKED, LANDED and RELAUNCHED steps every one keeps that
 * count and is open: the units come after the landing or the relaunch. */
#define MAXREC 4
struct ack_expect {
  uint64_t version;
  struct arts_cut_s *rec[MAXREC];
  uint32_t due[MAXREC];
  int n;
};
#define MAXNEST 4
static struct ack_expect g_expect[MAXNEST];
static int g_nexpect;
/* The step log: (step, version) in the order the steps came. */
#define MAXSTEP 48
static struct {
  unsigned int step;
  uint64_t version;
  unsigned int stamp;
} g_step[MAXSTEP];
static int g_nstep;
/* Checks the step hook made, so a scenario can require them. */
static int g_q5_checks;
/* A scenario's action at one step: called after the step is logged. */
static void (*g_on_step)(unsigned int step, uint64_t version);

#ifdef ARTS_DEBUG_INJECTION
static void step_hook(arts_guid_t db, unsigned int step, uint64_t v,
                      bool last) {
  CHECK(db == GUID_X);
  CHECK(!last);
  CHECK(g_nstep < MAXSTEP);
  g_step[g_nstep].step = step;
  g_step[g_nstep].version = v;
  g_step[g_nstep].stamp = g_stamp;
  g_nstep++;
  if (step == ARTS_DB_PUBLISH_STEP_LOOKED ||
      step == ARTS_DB_PUBLISH_STEP_LANDED ||
      step == ARTS_DB_PUBLISH_STEP_RELAUNCHED) {
    struct ack_expect *x = NULL;
    for (int k = g_nexpect; k-- > 0;) {
      if (g_expect[k].version == v) {
        x = &g_expect[k];
        break;
      }
    }
    CHECK(x != NULL);
    for (int r = 0; r < x->n; r++) {
      uint32_t d = atomic_load_explicit(&x->rec[r]->due, memory_order_relaxed);
      uint8_t dn = atomic_load_explicit(&x->rec[r]->done, memory_order_relaxed);
      if (d != x->due[r] || dn != 0u) {
        printf("at %s of the acknowledgement of version %llu, covered record "
               "%d owes %u unit(s) (%u when it was handed) and is %s\n",
               step == ARTS_DB_PUBLISH_STEP_LOOKED   ? "LOOKED"
               : step == ARTS_DB_PUBLISH_STEP_LANDED ? "LANDED"
                                                     : "RELAUNCHED",
               (unsigned long long)v, r, (unsigned int)d,
               (unsigned int)x->due[r], dn != 0u ? "done" : "open");
        fail_at("a covered record lost a unit before the handler's "
                "transition",
                __LINE__);
      }
    }
    g_q5_checks++;
  }
  if (g_on_step != NULL) {
    g_on_step(step, v);
  }
}
#endif

/* The steps of the log, as a string of letters: P pushed, A ack, L looked,
 * D landed, R relaunched. */
static const char *steps(void) {
  static char s[MAXSTEP + 1];
  static const char letter[] = "PALDR";
  for (int i = 0; i < g_nstep; i++) {
    s[i] = g_step[i].step < 5u ? letter[g_step[i].step] : '?';
  }
  s[g_nstep] = '\0';
  return s;
}
#ifdef ARTS_DEBUG_INJECTION
#define STEPS(expected)                                                        \
  do {                                                                         \
    if (strcmp(steps(), expected) != 0) {                                      \
      printf("steps %s, expected %s\n", steps(), expected);                    \
      fail_at("the flight's steps came in another order", __LINE__);           \
    }                                                                          \
  } while (0)
#else
#define STEPS(expected) ((void)steps())
#endif

/* ---- the home's answers, through the dispatcher, on a thread that runs no
 * EDT ---- */

static void as_handler(void (*f)(void *), void *arg) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  arts_current_edt = NULL;
  tl_turn = NULL;
  f(arg);
  CHECK(tl_turn == NULL);
  tl_turn = turn;
  arts_current_edt = self;
}

static void dispatch(void *packet) {
  arts_transport_dispatch_packet((struct arts_msg_header_s *)packet);
}

static void hand_cts(struct arts_cut_s *cut, uint64_t txid) {
  struct arts_msg_publish_cts_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_CTS);
  p.header.rank = HOME;
  p.db_guid = GUID_X;
  p.landing.addr = CTS_ADDR;
  p.landing.key = CTS_KEY;
  p.landing.txid = txid;
  p.landing.cookie = CTS_COOKIE;
  p.cut = (uint64_t)(uintptr_t)cut;
  as_handler(dispatch, &p);
}

/* The acknowledgement of the flight stamped `v`, refilling `next`, whose
 * covered records are `recs`. */
static void hand_ack_covering(uint64_t v, uint64_t next,
                              struct arts_cut_s *const *recs, int n) {
  CHECK(g_nexpect < MAXNEST && n <= MAXREC);
  struct ack_expect *x = &g_expect[g_nexpect++];
  x->version = v;
  x->n = n;
  for (int r = 0; r < n; r++) {
    x->rec[r] = recs[r];
    x->due[r] = atomic_load_explicit(&recs[r]->due, memory_order_relaxed);
  }
  struct arts_msg_publish_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_ACK);
  p.header.rank = HOME;
  p.db_guid = GUID_X;
  p.cut = 0u;
  p.version = v;
  p.credit_addr = next != 0u ? CRED_ADDR : 0u;
  p.credit_rkey = next != 0u ? CRED_KEY : 0u;
  p.credit_txid = next;
  p.token = arts_db_token(g_db);
  as_handler(dispatch, &p);
  g_nexpect--;
}
static void hand_ack1(uint64_t v, uint64_t next, struct arts_cut_s *r) {
  hand_ack_covering(v, next, &r, 1);
}

/* ---- the EDTs' operations ---- */

/* An operation an EDT issues after a write half.  At its run it records its
 * order, whether it ran at the call, which EDT the thread ran and what the
 * continuation left: the records' states, the write count, the counts on the
 * descriptor and the buffer, and how many messages had left. */
#define MAXOPS 8
static struct {
  unsigned int stamp;
  bool at_call;
  struct arts_edt_s *current;
  uint8_t done[MAXREC];
  unsigned int wc;
  int64_t db_refs;
  int64_t buf_refs;
  int nmsg;
  uint64_t credit;
} g_op[MAXOPS];
static struct arts_cut_s *g_watch[MAXREC];

static void op_run(struct arts_edt_queue_entry_s *turn, void *args) {
  int id;
  memcpy(&id, args, sizeof(id));
  CHECK(id >= 0 && id < MAXOPS && g_op[id].stamp == 0u);
  g_op[id].stamp = ++g_stamp;
  g_op[id].at_call = turn == NULL;
  g_op[id].current = arts_current_edt;
  for (int r = 0; r < MAXREC; r++) {
    g_op[id].done[r] =
        g_watch[r] != NULL
            ? atomic_load_explicit(&g_watch[r]->done, memory_order_relaxed)
            : 0u;
  }
  g_op[id].wc = wc();
  g_op[id].db_refs = refs(g_db->self_cb);
  g_op[id].buf_refs = refs(g_buf->cb) - puts_pending(g_buf);
  g_op[id].nmsg = g_nmsg;
  g_op[id].credit = credit();
}

/* A synchronizing operation of EDT e (a satisfy, say), by the admission's
 * own entry. */
static void issue_sync(int e, int id) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  arts_edt_queue_issue(g_edt[e]->q, ARTS_EDT_QUEUE_SYNC_OP,
                       (arts_guid_t)0x4001u, op_run, &id, sizeof(id));
  arts_current_edt = self;
}

/* The EDT's own retire at its end: the count its install held goes, as the
 * route table's retire drops it. */
static void retire_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  int e;
  memcpy(&e, args, sizeof(e));
  CHECK(g_edt_installed[e]);
  g_edt_installed[e] = false;
  arts_shared_ptr_t h = g_edt[e]->self_cb;
  arts_shared_release(&h);
}

/* EDT e ends: with `retire`, its own retire first (it drops the install's
 * count, so the EDT is freed by whichever drop is last), then its END
 * claim. */
static void end_edt(int e, bool retire) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  if (retire) {
    struct arts_edt_queue_s *q = g_edt[e]->q;
    if (arts_edt_queue_at_call(q, ARTS_EDT_QUEUE_OWN_RETIRE,
                               (arts_guid_t)g_edt[e]->guid)) {
      retire_run(NULL, &e);
    } else {
      arts_edt_queue_append(q, (arts_guid_t)g_edt[e]->guid, retire_run, &e,
                            sizeof(e));
    }
  }
  if (arts_edt_queue_end(g_edt[e]->q)) {
    arts_shared_ptr_t r = g_edt[e]->self_cb;
    arts_shared_release(&r);
  }
  arts_current_edt = self;
}

/* The record EDT e's at-call write half appended last. */
static struct arts_cut_s *last_record(int e) {
  struct arts_edt_queue_s *q = g_edt[e]->q;
  CHECK(q != NULL && q->tail_link != &q->first);
  struct arts_edt_queue_entry_s *last =
      (struct arts_edt_queue_entry_s *)q->tail_link;
  CHECK(last->obj == GUID_X && last->u.cut.site == ARTS_CUT_PUBLISH);
  return &last->u.cut;
}

/* EDT e's write halves at the call, as a dependence slot's release, a
 * downgrade's write release and a publish run them. */
static void release_by(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  CHECK(tl_turn == NULL);
  arts_db_release_rw(&g_db->cache, g_buf->data);
  CHECK(tl_turn == NULL);
  arts_current_edt = self;
}
static void publish_by(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  arts_db_publish_rw(&g_db->cache, g_buf->data);
  arts_current_edt = self;
}
static void downgrade_by(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  arts_db_join_read(&g_db->cache);
  arts_db_release_rw(&g_db->cache, g_buf->data);
  arts_current_edt = self;
}

/* A write half of the block issued while one of its records is open, which
 * the admission parks: its frame runs at its turn on whichever thread holds
 * the EDT's queue. */
static int g_turn_runs;
static struct arts_edt_queue_entry_s *g_turn_entry;
static struct arts_edt_s *g_turn_current;
static unsigned int g_turn_stamp;
static void release_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)args;
  g_turn_runs++;
  g_turn_entry = turn;
  g_turn_current = arts_current_edt;
  g_turn_stamp = ++g_stamp;
  CHECK(turn != NULL && tl_turn == turn);
  arts_db_release_rw(&g_db->cache, g_buf->data);
}
static void issue_release(int e) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  int dummy = 0;
  arts_edt_queue_issue(g_edt[e]->q, ARTS_EDT_QUEUE_DATA_OP, GUID_X, release_run,
                       &dummy, sizeof(dummy));
  arts_current_edt = self;
}

/* ---- per-scenario frame ---- */

static long g_allocs0;
static uint64_t g_live0;
/* Whether the test still holds its count on the hold's buffer. */
static bool g_buf_owned;

static void begin(const char *name) {
  g_scenario = name;
  g_nmsg = 0;
  g_inside_announce = NULL;
  g_inside_commit = NULL;
  g_on_grant = NULL;
  g_stamp = 0u;
  memset(g_op, 0, sizeof(g_op));
  memset(g_watch, 0, sizeof(g_watch));
  g_turn_runs = 0;
  g_turn_entry = NULL;
  g_turn_current = NULL;
  g_turn_stamp = 0u;
  g_rank_end = false;
  g_nput = 0;
  g_qstep_hook = NULL;
  g_on_step = NULL;
  g_nstep = 0;
  g_nexpect = 0;
  g_q5_checks = 0;
  g_buf_owned = true;
  g_allocs0 = g_live_allocs;
#ifdef ARTS_DEBUG_INJECTION
  g_fuzz_hook = NULL;
  arts_db_publish_step_hook = step_hook;
#endif
#ifdef ARTS_DEBUG_TEARDOWN
  g_live0 = arts_edt_queue_entries_live();
#endif
}

/* The entries linked and not retired since the scenario began. */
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
static uint32_t cts(struct arts_cut_s *c) {
  return atomic_load_explicit(&c->cts, memory_order_relaxed);
}
static bool done(struct arts_cut_s *c) {
  return atomic_load_explicit(&c->done, memory_order_relaxed) == 1u;
}

/* The flight is at rest: nothing in the air, nothing waiting. */
static void expect_flight_idle(void) {
  CHECK(flight() == 0u);
  CHECK(atomic_load_explicit(&g_db->cache.pub_waiters.head,
                             memory_order_relaxed) == NULL);
  CHECK(atomic_load_explicit(&g_db->cache.pub_parked, memory_order_relaxed) ==
        NULL);
}

/* The scenario's EDTs end, their counts go, then the descriptor's and the
 * buffers': each goes exactly at its last count, and nothing the runtime
 * allocated is left. */
static void finish(void) {
  CHECK(live() == 0u);
  CHECK(puts_pending(g_buf) == 0 &&
        (g_buf2 == NULL || puts_pending(g_buf2) == 0));
  expect_flight_idle();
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
  if (g_buf_owned) {
    CHECK(g_buf_deleted == 0);
    h = g_buf->cb;
    arts_shared_release(&h);
  }
  CHECK(g_buf_deleted == 1);
  CHECK(g_buf2 == NULL || g_buf2_deleted == 1);
  quarantine_flush();
  CHECK(g_live_allocs == g_allocs0);
#ifdef ARTS_DEBUG_INJECTION
  arts_db_publish_step_hook = NULL;
#endif
  printf("ok   %s\n", g_scenario);
}

/* A record of EDT e as its frame left it: in the EDT's queue, naming the
 * block, holding a pin on the descriptor, its edge as its write half's. */
static void expect_record(int e, struct arts_cut_s *c, bool edge) {
  CHECK(c->site == ARTS_CUT_PUBLISH);
  struct arts_edt_queue_entry_s *en = entry_of(c);
  CHECK(en->q == g_edt[e]->q && en->obj == GUID_X);
  CHECK(c->q.held.pin == g_db->self_cb);
  CHECK(c->edge == edge);
  CHECK(c->q.waiter.cut == c && c->q.gate.cut == c);
}

/* ---- a claimer with a credit ---- */

/* The frame bumps the version, opens its record, registers its waiter,
 * claims the idle flight, registers the gate at the flight's stamp, PUTs
 * under the credit and sends the commit, each with the waiter's and the
 * gate's units already charged, then drops its own and returns with the
 * record open.  A synchronizing operation and the EDT's end park behind it.
 * The acknowledgement, handled after, stores the refill and lands the flight
 * before it takes the record's two units; the last one runs the release's
 * edge, drops the record's counts and closes it, and the parked operation and
 * the end run on that call, in program order, after it. */
static void credit_ack_after(void) {
  begin("credit held; the acknowledgement after the frame's drop");
  make_block(1u, T_START);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  expect_record(0, r, true);
  CHECK(version() == 2u && wc() == HELD(1u));
  CHECK(g_nmsg == 2 && g_msg[0].kind == M_PUT && g_msg[1].kind == M_COMMIT);
  CHECK(g_msg[0].txid == T_START && g_msg[0].addr == CRED_ADDR &&
        g_msg[0].key == CRED_KEY);
  /* The hold's count and the PUT's (a slot's own hold is not a count these
   * read): the record holds none on the credit path. */
  CHECK(g_msg[0].src_refs == 2);
  CHECK(g_msg[1].txid == T_START && g_msg[1].version == 2u &&
        g_msg[1].data_size == SIZE);
  for (int i = 0; i < 2; i++) {
    CHECK(g_msg[i].top == r && g_msg[i].top_is_gate && g_msg[i].top_due == 3u &&
          g_msg[i].top_cts == 0u && g_msg[i].flight == ARTS_PUB_FLYING);
  }
  CHECK(r->q.held.source == NULL && r->q.gate.version == 2u &&
        r->q.waiter.version == 2u);
  CHECK(due(r) == 2u && !done(r) && credit() == 0u);
  /* The test's, the flight's and the record's. */
  CHECK(refs(g_db->self_cb) == 3);
  CHECK(refs(g_edt[0]->self_cb) == 3);
  CHECK(live() == 1u);
  issue_sync(0, 0);
  CHECK(g_op[0].stamp == 0u && live() == 2u);
  end_edt(0, false);
  CHECK(g_edt_freed[0] == 0 && live() == 2u);
  STEPS("P");
  hand_ack1(2u, T_ACK1, r);
  STEPS("PALD");
#ifdef ARTS_DEBUG_INJECTION
  CHECK(g_q5_checks == 2);
#endif
  CHECK(g_nmsg == 2 && credit() == T_ACK1 && flight() == 0u);
  CHECK(due(r) == 0u && done(r));
  CHECK(r->q.held.pin == NULL && r->q.held.source == NULL);
  CHECK(wc() == HELD(0u));
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].current == NULL &&
        g_op[0].done[0] == 1u && g_op[0].wc == HELD(0u) &&
        g_op[0].db_refs == 1 && g_op[0].credit == T_ACK1);
  /* The END claim passed the runnable phase's count to the queue, whose
   * FINAL put-down on this call dropped it. */
  CHECK(refs(g_edt[0]->self_cb) == 1 && g_edt_freed[0] == 0);
  CHECK(atomic_load_explicit(&g_edt[0]->q->qw, memory_order_relaxed) ==
        (ARTS_EDT_QUEUE_FINAL | ARTS_EDT_QUEUE_END));
  CHECK(g_nput == 1 && puts_pending(g_buf) == 1 && refs(g_buf->cb) == 2);
  complete_put(0);
  CHECK(refs(g_buf->cb) == 1);
  finish();
}

/* The acknowledgement is handled inside the commit's send, before the
 * frame's drop: it lands the flight and only then takes the two units, which
 * leave the frame's, so nothing runs there; the frame's drop runs the
 * continuation on the release's own call.  The record is closed and retired
 * when the release returns, and an operation issued after it runs at its
 * call. */
static struct arts_cut_s *g_inside_rec;
static void ack1_inside(void) {
  struct arts_cut_s *r = g_msg[last_msg(M_COMMIT)].top;
  g_inside_rec = r;
  hand_ack1(g_msg[last_msg(M_COMMIT)].version, T_ACK1, r);
}
static void credit_ack_inside(void) {
  begin("credit held; the acknowledgement inside the commit's send");
  make_block(1u, T_START);
  g_inside_commit = ack1_inside;
  release_by(0);
  CHECK(g_inside_commit == NULL);
  struct arts_cut_s *r = last_record(0);
  CHECK(r == g_inside_rec);
  CHECK(g_nmsg == 2 && g_msg[1].kind == M_COMMIT && g_msg[1].top_due == 3u);
  STEPS("PALD");
  CHECK(due(r) == 0u && done(r) && credit() == T_ACK1 && flight() == 0u);
  CHECK(wc() == HELD(0u) && r->q.held.pin == NULL);
  CHECK(live() == 0u && refs(g_db->self_cb) == 1);
  g_watch[0] = r;
  issue_sync(0, 0);
  CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- a claimer with no credit: the CTS's own counter ---- */

static void expect_announce(int i, struct arts_cut_s *r) {
  CHECK(g_msg[i].kind == M_ANNOUNCE && g_msg[i].cut == (uint64_t)(uintptr_t)r);
  CHECK(g_msg[i].txid == 0u && g_msg[i].data_size == SIZE);
  /* The waiter's, the gate's and the frame's units on the record; the
   * frame's and the CTS's on its CTS counter; the flight's buffer already
   * the record's, before the announce lets the CTS exist. */
  CHECK(g_msg[i].cut_due == 3u && g_msg[i].cut_cts == 2u);
  CHECK(g_msg[i].cut_source == g_buf->cb);
  CHECK(g_msg[i].flight == ARTS_PUB_FLYING);
}

/* The PUT and the commit the CTS counter's zero-taker sends, under the CTS's
 * landing: the PUT under a count of its own beside the hold's and the
 * record's, the commit at the gate's stamp, both while the waiter's and
 * the gate's units are still owed. */
static void expect_cleared(int put, struct arts_cut_s *r, int64_t src_refs) {
  CHECK(g_msg[put].kind == M_PUT && g_msg[put + 1].kind == M_COMMIT);
  CHECK(g_msg[put].txid == T_CTS && g_msg[put].addr == CTS_ADDR &&
        g_msg[put].key == CTS_KEY && g_msg[put].src_refs == src_refs);
  CHECK(g_msg[put + 1].txid == T_CTS &&
        g_msg[put + 1].version == r->q.gate.version);
  CHECK(r->landing.cookie == CTS_COOKIE);
}

/* The frame charges the CTS counter twice, sends the announce and drops its
 * unit there (reading 2: nothing to send) and on the record, returning with
 * the record open and nothing PUT.  The CTS, handled after, writes the
 * landing and takes the counter's last unit: on its own call it PUTs and
 * sends the commit; the record stays open, the gate's unit owed to that
 * commit's acknowledgement, and an operation parked before the CTS waits
 * across it.  The acknowledgement closes the record. */
static void cts_after_ack_after(void) {
  begin("no credit; the CTS after the frame's drop, the acknowledgement "
        "after");
  make_block(1u, 0u);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  expect_record(0, r, true);
  CHECK(g_nmsg == 1);
  expect_announce(0, r);
  CHECK(due(r) == 2u && cts(r) == 1u && !done(r));
  CHECK(r->q.held.source == g_buf->cb);
  /* The hold's and the record's. */
  CHECK(refs(g_buf->cb) == 2);
  issue_sync(0, 0);
  CHECK(live() == 2u);
  hand_cts(r, T_CTS);
  CHECK(g_nmsg == 3);
  expect_cleared(1, r, 3);
  CHECK(g_msg[2].top == r && g_msg[2].top_is_gate && g_msg[2].top_due == 2u &&
        g_msg[2].top_cts == 0u);
  CHECK(due(r) == 2u && cts(r) == 0u && !done(r) && g_op[0].stamp == 0u);
  CHECK(credit() == 0u);
  hand_ack1(2u, T_ACK1, r);
  STEPS("PALD");
  CHECK(due(r) == 0u && done(r) && credit() == T_ACK1 && wc() == HELD(0u));
  CHECK(r->q.held.source == NULL && r->q.held.pin == NULL);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].done[0] == 1u &&
        g_op[0].wc == HELD(0u));
  /* The hold's and the PUT's. */
  CHECK(refs(g_buf->cb) == 2 && puts_pending(g_buf) == 1);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* The CTS is handled inside the announce's send: its unit reads 2 and sends
 * nothing, and the frame's own drop on the counter takes the zero and sends
 * the PUT and the commit on the release's call.  The acknowledgement, after,
 * closes the record. */
static void cts1_inside(void) {
  hand_cts(g_msg[last_msg(M_ANNOUNCE)].top, T_CTS);
  /* The frame's unit keeps the counter above zero: nothing left. */
  CHECK(g_nmsg == 1);
}
static void cts_inside_ack_after(void) {
  begin("no credit; the CTS inside the announce's send, the acknowledgement "
        "after");
  make_block(1u, 0u);
  g_inside_announce = cts1_inside;
  release_by(0);
  CHECK(g_inside_announce == NULL);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  expect_announce(0, r);
  CHECK(g_nmsg == 3);
  expect_cleared(1, r, 3);
  CHECK(g_msg[2].top_due == 3u);
  CHECK(due(r) == 2u && cts(r) == 0u && !done(r));
  issue_sync(0, 0);
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && credit() == T_ACK1 && wc() == HELD(0u));
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].done[0] == 1u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* The CTS after the frame's drop, and the acknowledgement inside the commit
 * that the CTS's zero sends: the acknowledgement lands the flight, then takes
 * the two units, the last of which closes the record and runs the parked
 * operation, inside that send on the CTS's call. */
static void cts_after_ack_inside(void) {
  begin("no credit; the CTS after the frame's drop, the acknowledgement "
        "inside the commit's send");
  make_block(1u, 0u);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  issue_sync(0, 0);
  g_inside_commit = ack1_inside;
  hand_cts(r, T_CTS);
  CHECK(g_inside_commit == NULL && g_inside_rec == r);
  CHECK(g_nmsg == 3);
  expect_cleared(1, r, 3);
  STEPS("PALD");
  CHECK(due(r) == 0u && done(r) && credit() == T_ACK1 && wc() == HELD(0u));
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].done[0] == 1u &&
        g_op[0].current == NULL);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* Both answers inside their sends: the frame's drop on the CTS counter
 * sends the commit, inside which the acknowledgement takes the two units
 * while the frame's own still keeps the record; the frame's drop then runs
 * the continuation on the release's call. */
static void both_inside(void) {
  begin("no credit; both answers inside their sends");
  make_block(1u, 0u);
  g_inside_announce = cts1_inside;
  g_inside_commit = ack1_inside;
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  CHECK(g_inside_rec == r && g_nmsg == 3);
  expect_cleared(1, r, 3);
  CHECK(g_msg[2].top_due == 3u);
  CHECK(due(r) == 0u && done(r) && live() == 0u && wc() == HELD(0u));
  g_watch[0] = r;
  issue_sync(0, 0);
  CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- two EDTs' records, one acknowledgement ---- */

#ifdef ARTS_DEBUG_INJECTION
/* Inside E0's window between its push and its look at the flight, E1's whole
 * write half runs: E1 bumps, pushes and finds the flight idle, so E1 claims;
 * the stamp it takes covers E0's version too. */
static int g_inner;
static bool inner_release(void) {
  release_by(g_inner);
  return true;
}

/* E0 joins the flight E1 claimed inside E0's window, so one acknowledgement
 * covers both records; both EDTs ended before it, each with its own retire
 * parked.  The handler's landing CAS finds the join's mark and looks again,
 * then lands, and only then takes the records' units: each closes, its edge
 * runs once, its EDT's parked operation and end run, and the EDT is freed on
 * that call while the handler still has the other record's unit to take. */
static void two_edts_one_ack(void) {
  begin("two EDTs' records covered by one acknowledgement");
  make_block(2u, T_START);
  make_edt(1);
  g_inner = 1;
  g_fuzz_hook = inner_release;
  release_by(0);
  CHECK(g_fuzz_hook == NULL);
  struct arts_cut_s *r0 = last_record(0);
  struct arts_cut_s *r1 = last_record(1);
  g_watch[0] = r0;
  g_watch[1] = r1;
  expect_record(0, r0, true);
  expect_record(1, r1, true);
  CHECK(version() == 3u && r0->q.waiter.version == 2u &&
        r1->q.waiter.version == 3u && r1->q.gate.version == 3u);
  CHECK(g_nmsg == 2 && g_msg[1].kind == M_COMMIT && g_msg[1].version == 3u &&
        g_msg[1].top == r1 && g_msg[1].top_due == 3u);
  CHECK(flight() == (ARTS_PUB_FLYING | ARTS_PUB_DIRTY));
  /* E0 joined: its waiter's unit alone; E1 claimed: its waiter's and its
   * gate's. */
  CHECK(due(r0) == 1u && due(r1) == 2u);
  issue_sync(0, 0);
  issue_sync(1, 1);
  end_edt(0, true);
  end_edt(1, true);
  CHECK(live() == 6u && g_edt_freed[0] == 0 && g_edt_freed[1] == 0);
  struct arts_cut_s *both[2] = {r0, r1};
  hand_ack_covering(3u, T_ACK1, both, 2);
  STEPS("PPALLD");
  CHECK(g_q5_checks == 3);
  CHECK(g_edt_freed[0] == 1 && g_edt_freed[1] == 1);
  CHECK(wc() == HELD(0u) && credit() == T_ACK1 && flight() == 0u);
  CHECK(g_op[0].stamp != 0u && g_op[1].stamp != 0u);
  CHECK(!g_op[0].at_call && !g_op[1].at_call);
  CHECK(g_op[0].done[0] == 1u && g_op[1].done[1] == 1u);
  CHECK(live() == 0u && refs(g_db->self_cb) == 1);
  complete_puts();
  finish();
}

/* The second record's unit taken at the handler's first look: G's write half
 * runs inside the window between the handler's drain and its landing CAS. */
static bool g_join_armed;
static void join_on_look(unsigned int step, uint64_t v) {
  (void)v;
  if (!g_join_armed || step != ARTS_DB_PUBLISH_STEP_LOOKED) {
    return;
  }
  g_join_armed = false;
  release_by(1);
}

/* G joins inside the handler's window between its drain and its landing:
 * the CAS finds the join's mark, the handler looks again, finds G's waiter
 * at a later version and relaunches under the refill it stored, and only
 * then takes E's units; the relaunch's acknowledgement covers G. */
static void join_at_look(void) {
  begin("a join between the handler's drain and its landing");
  make_block(2u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *r0 = last_record(0);
  g_watch[0] = r0;
  issue_sync(0, 0);
  g_join_armed = true;
  g_on_step = join_on_look;
  hand_ack1(2u, T_ACK1, r0);
  CHECK(!g_join_armed);
  g_on_step = NULL;
  struct arts_cut_s *r1 = last_record(1);
  g_watch[1] = r1;
  STEPS("PALPLR");
  CHECK(g_q5_checks == 3);
  CHECK(r1->q.waiter.version == 3u && due(r1) == 1u && !done(r1));
  /* The relaunch: its PUT and commit under the refill, at version 3, while
   * E's two units were still owed. */
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == T_ACK1 && g_msg[3].txid == T_ACK1 &&
        g_msg[3].version == 3u);
  CHECK(due(r0) == 0u && done(r0) && g_op[0].stamp == 1u);
  CHECK(flight() == ARTS_PUB_FLYING && credit() == 0u && wc() == HELD(1u));
  hand_ack1(3u, T_ACK2, r1);
  CHECK(done(r1) && wc() == HELD(0u) && credit() == T_ACK2);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* E's waiter is covered before E looks at the flight: inside E's window, F's
 * write half claims, and F's acknowledgement, handed inside F's commit's
 * send, lands F's flight and takes E's waiter's unit and F's.  E then finds
 * the flight idle and claims a flight of its own, whose gate keeps E's record
 * open until that flight's acknowledgement. */
static void f_ack_inside(void) {
  struct arts_cut_s *f = g_msg[last_msg(M_COMMIT)].top;
  struct arts_cut_s *e = g_watch[0];
  struct arts_cut_s *both[2] = {e, f};
  hand_ack_covering(g_msg[last_msg(M_COMMIT)].version, T_ACK1, both, 2);
}
static bool inner_release_acked(void) {
  g_inside_commit = f_ack_inside;
  release_by(1);
  CHECK(g_inside_commit == NULL);
  return true;
}
static struct arts_cut_s *g_e_rec;
static void capture_e(unsigned int step, uint64_t v) {
  (void)v;
  if (step == ARTS_DB_PUBLISH_STEP_PUSHED && g_watch[0] == NULL) {
    struct arts_db_pub_waiter_s *w =
        (struct arts_db_pub_waiter_s *)atomic_load_explicit(
            &g_db->cache.pub_waiters.head, memory_order_relaxed);
    g_watch[0] = w->cut;
    /* The record holds its pin on the descriptor once its waiter is
     * exposed. */
    CHECK(w->cut->q.held.pin == g_db->self_cb);
    CHECK(due(w->cut) == 2u);
  }
}
static void covered_then_claims(void) {
  begin("a claimer whose waiter another flight covered before it looked");
  make_block(2u, T_START);
  make_edt(1);
  g_on_step = capture_e;
  g_fuzz_hook = inner_release_acked;
  release_by(0);
  g_on_step = NULL;
  struct arts_cut_s *e = last_record(0);
  struct arts_cut_s *f = last_record(1);
  CHECK(e == g_watch[0]);
  g_watch[1] = f;
  STEPS("PPALD");
  /* F's flight landed and its record closed on F's own call; E's waiter's
   * unit was taken there too.  E then claimed: its gate at the buffer's
   * stamp, its PUT and commit under the refill F's acknowledgement left. */
  CHECK(done(f) && !done(e));
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == T_ACK1 && g_msg[3].version == 3u &&
        g_msg[3].top == e && g_msg[3].top_is_gate);
  /* E's frame's unit and its gate's at the send, its waiter's already
   * taken; after the drop the gate's alone. */
  CHECK(g_msg[3].top_due == 2u && due(e) == 1u);
  CHECK(e->q.gate.version == 3u && flight() == ARTS_PUB_FLYING);
  CHECK(wc() == HELD(1u));
  issue_sync(0, 0);
  CHECK(g_op[0].stamp == 0u);
  hand_ack1(3u, T_ACK2, e);
  CHECK(done(e) && wc() == HELD(0u) && g_op[0].stamp == 1u &&
        g_op[0].wc == HELD(0u));
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}
#endif /* ARTS_DEBUG_INJECTION */

/* ---- a joiner at a later version: the relaunch ---- */

/* E claims; F, after E's frame returned, bumps and joins the flight in the
 * air.  E's acknowledgement covers E's waiter and gate and not F's waiter:
 * the handler parks F's, relaunches the flight at the buffer's version under
 * the refill it stored, and only after the relaunch left takes E's units,
 * whose last closes E's record and runs E's parked operation.  The
 * relaunch's acknowledgement covers F. */
static void joiner_relaunch(void) {
  begin("a joiner at a later version: the acknowledgement relaunches");
  make_block(2u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *e = last_record(0);
  release_by(1);
  struct arts_cut_s *f = last_record(1);
  g_watch[0] = e;
  g_watch[1] = f;
  CHECK(g_nmsg == 2 && due(e) == 2u && due(f) == 1u);
  CHECK(f->q.waiter.version == 3u &&
        flight() == (ARTS_PUB_FLYING | ARTS_PUB_DIRTY));
  issue_sync(0, 0);
  issue_sync(1, 1);
  hand_ack1(2u, T_ACK1, e);
  STEPS("PPALR");
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == T_ACK1 && g_msg[3].txid == T_ACK1 &&
        g_msg[3].version == 3u);
  /* The relaunch left before E's units: E's record still owed both. */
  CHECK(g_msg[2].stamp == 0u && g_msg[3].stamp == 0u);
  CHECK(!g_msg[3].top_is_gate);
  CHECK(done(e) && !done(f) && due(f) == 1u);
  CHECK(g_op[0].stamp == 1u && g_op[1].stamp == 0u && g_op[0].wc == HELD(1u));
  CHECK(flight() == ARTS_PUB_FLYING && credit() == 0u);
  CHECK(atomic_load_explicit(&g_db->cache.pub_parked, memory_order_relaxed) ==
        &f->q.waiter.link);
  hand_ack1(3u, T_ACK2, f);
  STEPS("PPALRALD");
  CHECK(done(f) && wc() == HELD(0u) && credit() == T_ACK2);
  CHECK(g_op[1].stamp == 2u && g_op[1].done[1] == 1u && g_op[1].wc == HELD(0u));
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* The relaunch's acknowledgement handed from inside the relaunch's own
 * commit send, while the first acknowledgement's handler is still in its
 * relaunch: the second handler lands the flight and closes F's record first,
 * its edge leaving E's hold on the word, and only then does the first report
 * its relaunch and take E's units.  Each handler takes its own records'
 * units after its own transition, and the flight is at rest when both
 * returned. */
static void ack2_inside_relaunch(void) {
  hand_ack1(g_msg[last_msg(M_COMMIT)].version, T_ACK2, g_watch[1]);
}
static void joiner_relaunch_acked_inside(void) {
  begin("a joiner at a later version: the relaunch's acknowledgement inside "
        "the relaunch's commit send");
  make_block(2u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *e = last_record(0);
  release_by(1);
  struct arts_cut_s *f = last_record(1);
  g_watch[0] = e;
  g_watch[1] = f;
  CHECK(due(e) == 2u && due(f) == 1u);
  issue_sync(0, 0);
  issue_sync(1, 1);
  g_inside_commit = ack2_inside_relaunch;
  hand_ack1(2u, T_ACK1, e);
  CHECK(g_inside_commit == NULL);
  STEPS("PPALALDR");
  CHECK(g_nmsg == 4 && g_msg[3].kind == M_COMMIT && g_msg[3].version == 3u &&
        g_msg[3].txid == T_ACK1);
  /* F's record closed first, inside the relaunch's send, E's hold still on
   * the word; E's after the first handler's relaunch report. */
  CHECK(done(e) && done(f));
  CHECK(g_op[1].stamp == 1u && g_op[1].done[1] == 1u && g_op[1].done[0] == 0u &&
        g_op[1].wc == HELD(1u));
  CHECK(g_op[0].stamp == 2u && g_op[0].done[0] == 1u && g_op[0].wc == HELD(0u));
  CHECK(flight() == 0u && credit() == T_ACK2 && wc() == HELD(0u));
  CHECK(refs(g_db->self_cb) == 1);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* ---- the edge: once, once, never ---- */

enum half {
  H_RELEASE,
  H_DOWNGRADE,
  H_PUBLISH,
  H_CREATED_RELEASE,
  H_CREATED_PUBLISH
};
static void edge_of(enum half h) {
  static const char *const name[] = {
      "a release takes the edge once",
      "a downgrade's write release takes "
      "the edge once",
      "a publish takes no edge", "a created hold's release takes the edge once",
      "a created hold's publish takes no edge"};
  begin(name[h]);
  make_block(1u, T_START);
  arts_current_edt = g_edt[0];
  switch (h) {
  case H_RELEASE:
    arts_db_release_rw(&g_db->cache, g_buf->data);
    break;
  case H_DOWNGRADE:
    arts_db_join_read(&g_db->cache);
    arts_db_release_rw(&g_db->cache, g_buf->data);
    break;
  case H_PUBLISH:
    arts_db_publish_rw(&g_db->cache, g_buf->data);
    break;
  case H_CREATED_RELEASE:
    arts_db_release_created(&g_db->cache);
    break;
  case H_CREATED_PUBLISH:
    arts_db_publish_created(&g_db->cache);
    break;
  }
  arts_current_edt = NULL;
  bool edge = h != H_PUBLISH && h != H_CREATED_PUBLISH;
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  expect_record(0, r, edge);
  CHECK(wc() == HELD(1u) && version() == 2u);
  /* A created hold's write half loads the slot for its bump and lets it go
   * after: the hold's and the PUT's. */
  CHECK(refs(g_buf->cb) == 2);
  issue_sync(0, 0);
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && g_op[0].stamp == 1u);
  CHECK(wc() == HELD(edge ? 0u : 1u) && g_op[0].wc == wc());
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- the edge's ship at the zero count ---- */

/* The revocation: the home's GRANT_INVALIDATE naming the next owner, through
 * its handler's body, which publishes the target and withdraws the
 * right; the next owner advertised no landing. */
static void revoke_right(void) {
  struct arts_db_grant_invalidate_args_s a;
  memset(&a, 0, sizeof(a));
  a.db_guid = GUID_X;
  a.new_owner_rank = NEXT_OWNER;
  a.new_owner_rdzv = ARTS_RDZV_NO_LANDING;
  a.new_owner_have = ARTS_GRANT_VERSION_NONE;
  a.new_owner_token = 0x7700u;
  a.home_token = 0x7711u;
  arts_handler_db_grant_invalidate(g_db, &a);
}

/* At the ship: the flight landed, the edge took the count to zero, the
 * record's unit is taken and its continuation runs (the record not closed),
 * its pin still held, and the EDT's parked operation has not run. */
static void at_ship(int i) {
  CHECK(g_msg[i].flight == 0u && g_msg[i].wc == 0u);
  CHECK(due(g_watch[0]) == 0u && !done(g_watch[0]));
  CHECK(g_watch[0]->q.held.pin == g_db->self_cb);
  CHECK(g_op[0].stamp == 0u);
  CHECK(g_msg[i].token == 0x7700u);
}

/* A revocation handled after the frame's drop withdraws the right: the
 * hold's count remains.  The acknowledgement lands the flight, takes the
 * record's units, and the last runs the edge, which takes the count to zero
 * and ships the right to the next owner on the handler's call; then the
 * record closes and the EDT's parked operation runs, after the ship. */
static void edge_ships(void) {
  begin("the edge at the zero count ships the right on the handler's call");
  make_block(1u, T_START);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  issue_sync(0, 0);
  revoke_right();
  CHECK(wc() == 1u && count_msg(M_GRANT) == 0);
  g_on_grant = at_ship;
  hand_ack1(2u, T_ACK1, r);
  CHECK(count_msg(M_GRANT) == 1);
  int ship = find_msg(M_GRANT, 0);
  CHECK(g_msg[ship].version == 2u);
  CHECK(done(r) && wc() == 0u);
  CHECK(g_db->cache.incoming_new_owner == ARTS_NO_PENDING_OWNER);
  CHECK(g_op[0].stamp == 1u && g_op[0].nmsg == ship + 1 && g_op[0].wc == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* A revocation after the acknowledgement: the record's edge left the right
 * alone, so the revocation's own withdrawal reaches the zero edge and ships
 * on its call. */
static void revocation_after(void) {
  begin("a revocation after the acknowledgement ships on its own call");
  make_block(1u, T_START);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && wc() == HELD(0u) && count_msg(M_GRANT) == 0);
  revoke_right();
  CHECK(count_msg(M_GRANT) == 1 && wc() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- a second write half of the block, parked ---- */

static void expect_second_claims(struct arts_cut_s *first,
                                 struct arts_cut_s *second, uint64_t refill) {
  CHECK(second == &g_turn_entry->u.cut && second != first);
  CHECK(atomic_load_explicit(&g_turn_entry->stage, memory_order_relaxed) ==
        ARTS_EDT_QUEUE_CUT);
  CHECK(second->edge && second->q.held.pin == g_db->self_cb);
  /* It claimed a flight of its own after the first landed: its PUT and
   * commit under the refill the first acknowledgement stored, its gate on
   * top at the commit with its frame's unit still held. */
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == refill && g_msg[3].txid == refill &&
        g_msg[3].version == 3u);
  CHECK(g_msg[3].top == second && g_msg[3].top_is_gate &&
        g_msg[3].top_due == 3u);
  CHECK(done(first) && !done(second) && due(second) == 2u);
}

/* E publishes the block, keeping its hold, and then releases it: the release
 * parks behind the publish's record, and so does a synchronizing operation
 * after it.  The publish's acknowledgement lands the flight, then closes the
 * record with no edge, and its thread runs the parked release at its turn:
 * the frame opens its record in the entry it runs, finds the flight landed,
 * claims, PUTs and commits under the refill, and the operation behind it
 * stays parked until that record's acknowledgement, after which the edge has
 * run. */
static void second_by_handler(void) {
  begin("a second write half parked, run at its turn by the handler");
  make_block(1u, T_START);
  publish_by(0);
  struct arts_cut_s *first = last_record(0);
  expect_record(0, first, false);
  g_watch[0] = first;
  issue_release(0);
  issue_sync(0, 0);
  CHECK(g_turn_runs == 0 && g_nmsg == 2 && live() == 3u);
  uint64_t appended = g_edt[0]->q->appended;
  hand_ack1(2u, T_ACK1, first);
  STEPS("PALDP");
  CHECK(g_turn_runs == 1 && g_turn_current == NULL);
  CHECK(g_edt[0]->q->appended == appended);
  struct arts_cut_s *second = (struct arts_cut_s *)g_msg[3].top;
  g_watch[1] = second;
  expect_second_claims(first, second, T_ACK1);
  CHECK(wc() == HELD(1u) && g_op[0].stamp == 0u && live() == 2u);
  hand_ack1(3u, T_ACK2, second);
  CHECK(done(second) && wc() == HELD(0u) && credit() == T_ACK2);
  CHECK(g_op[0].stamp == 2u && g_op[0].done[1] == 1u &&
        g_op[0].wc == HELD(0u) && g_op[0].current == NULL);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* The EDT's own thread as the holder: at the first record's continuation,
 * after its close and before its claim, the EDT issues a synchronizing
 * operation, whose claim finds the baton free; the EDT's own thread advances,
 * retires the first record and runs the parked release at its turn with the
 * EDT current: the frame opens its record in the entry it runs, appending
 * nothing, and both synchronizing operations wait for its
 * acknowledgement. */
static bool g_hold_armed;
static int g_hold_fired;
static void producer_claims_first(int step) {
  if (!g_hold_armed || step != ARTS_EDT_QUEUE_STEP_C2_CLAIM) {
    return;
  }
  g_hold_armed = false;
  g_hold_fired++;
  CHECK(done(g_watch[0]));
  issue_sync(0, 1);
}
static void second_by_producer(void) {
  begin("a second write half parked, run at its turn by the EDT's own "
        "thread");
  make_block(1u, T_START);
  publish_by(0);
  struct arts_cut_s *first = last_record(0);
  g_watch[0] = first;
  issue_release(0);
  issue_sync(0, 0);
  uint64_t appended = g_edt[0]->q->appended;
  g_hold_armed = true;
  g_hold_fired = 0;
  g_qstep_hook = producer_claims_first;
  hand_ack1(2u, T_ACK1, first);
  g_qstep_hook = NULL;
  CHECK(g_hold_fired == 1 && g_turn_runs == 1 && g_turn_current == g_edt[0]);
  CHECK(g_edt[0]->q->appended == appended + 1u);
  struct arts_cut_s *second = (struct arts_cut_s *)g_msg[3].top;
  g_watch[1] = second;
  expect_second_claims(first, second, T_ACK1);
  CHECK(g_op[0].stamp == 0u && g_op[1].stamp == 0u && live() == 3u);
  hand_ack1(3u, T_ACK2, second);
  CHECK(done(second) && wc() == HELD(0u));
  CHECK(g_op[0].stamp == 2u && g_op[1].stamp == 3u);
  for (int k = 0; k < 2; k++) {
    CHECK(!g_op[k].at_call && g_op[k].done[1] == 1u && g_op[k].wc == HELD(0u) &&
          g_op[k].current == NULL);
  }
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- each PUT's own count on its buffer ---- */

/* The slot takes another buffer, as a later install would, letting go of its
 * count on the hold's. */
static void slot_replaced(void) {
  g_buf2 = make_buffer(buf_deleter, 0x10u);
  arts_shared_ptr_t old =
      arts_shared_slot_exchange(&g_db->cache.buffer, g_buf2->cb);
  CHECK(old == g_buf->cb);
  arts_shared_release(&old);
}
static void caller_lets_go(void) {
  arts_shared_ptr_t h = g_buf->cb;
  arts_shared_release(&h);
  g_buf_owned = false;
}
static void bytes_intact(void) {
  CHECK(g_buf_deleted == 0);
  for (unsigned int i = 0; i < SIZE; i++) {
    CHECK(g_buf->data[i] == (char)(0xA0u + i));
  }
}

/* With a credit the PUT's count is the flight's slot load and the record
 * holds none; without one the record keeps the flight's buffer until its
 * continuation and the PUT takes a count of its own.  The caller's count goes
 * once the release returned and the slot's once a later install replaced it;
 * the PUT's local completion runs after the acknowledgement, the bytes
 * intact until it, or before, the record's count (no credit) keeping them
 * until the acknowledgement. */
static void put_count(bool with_credit, bool completion_first) {
  static char name[160];
  snprintf(name, sizeof(name),
           "%s; the PUT's completion %s the acknowledgement, the caller's and "
           "the slot's counts gone",
           with_credit ? "credit held" : "no credit",
           completion_first ? "before" : "after");
  begin(name);
  make_block(1u, with_credit ? T_START : 0u);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  caller_lets_go();
  if (!with_credit) {
    hand_cts(r, T_CTS);
    CHECK(r->q.held.source == g_buf->cb);
  }
  CHECK(g_nput == 1);
  if (completion_first) {
    complete_put(0);
    /* The record's without a credit; none with one (the slot's own hold
     * is not a count these read). */
    CHECK(refs(g_buf->cb) == (with_credit ? 0 : 1));
  }
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && r->q.held.source == NULL);
  slot_replaced();
  if (completion_first) {
    CHECK(g_buf_deleted == 1);
  } else {
    /* The PUT's alone. */
    CHECK(refs(g_buf->cb) == 1);
    bytes_intact();
    complete_put(0);
    CHECK(g_buf_deleted == 1);
  }
  end_edt(0, false);
  finish();
}

/* ---- the run's end ---- */

/* A record whose acknowledgement (or CTS) the end cut, with an operation
 * parked behind it: the queue's sweep releases what the continuation would
 * have, the held counts and the record's reference on the EDT, and runs
 * nothing; the flight's own count is the descriptor's sweep row. */
static void swept(bool with_credit) {
  begin(with_credit ? "a record whose acknowledgement the end cut is swept"
                    : "a record whose CTS the end cut is swept");
  make_block(1u, with_credit ? T_START : 0u);
  release_by(0);
  struct arts_cut_s *r = last_record(0);
  g_watch[0] = r;
  issue_sync(0, 0);
  g_rank_end = true;
  CHECK(refs(g_db->self_cb) == 3 && refs(g_edt[0]->self_cb) == 3);
  /* The hold's, and the PUT's or the record's. */
  CHECK(refs(g_buf->cb) == 2);
  arts_edt_queue_sweep(g_edt[0]->q);
  CHECK(refs(g_db->self_cb) == 2 && refs(g_edt[0]->self_cb) == 2);
  CHECK(r->q.held.pin == NULL && r->q.held.source == NULL);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  CHECK(refs(g_db->self_cb) == 1);
  CHECK(g_op[0].stamp == 0u && !done(r) && live() == 2u);
  complete_puts();
  CHECK(refs(g_buf->cb) == 1);
  /* The run's end drops the install's count and the runnable phase's; the
   * flight's words go with the descriptor. */
  arts_shared_ptr_t h = g_edt[0]->self_cb;
  arts_shared_release(&h);
  h = g_edt[0]->self_cb;
  arts_shared_release(&h);
  CHECK(g_edt_freed[0] == 1);
  atomic_store_explicit(&g_db->cache.pub_flight, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.pub_waiters.head, NULL,
                        memory_order_relaxed);
  h = g_db->self_cb;
  arts_shared_release(&h);
  h = g_buf->cb;
  arts_shared_release(&h);
  CHECK(g_db_deleted == 1 && g_buf_deleted == 1);
  quarantine_flush();
  CHECK(g_live_allocs == g_allocs0);
  g_rank_end = false;
#ifdef ARTS_DEBUG_INJECTION
  arts_db_publish_step_hook = NULL;
#endif
  printf("ok   %s\n", g_scenario);
}

/* ---- write halves that open no record ---- */

/* On the block's home rank a write half publishes nothing, and a block with
 * no bytes has nothing to publish: the release takes its edge on the call,
 * no message leaves and no queue is made.  With no hold to drop a write
 * half does nothing at all. */
static void no_record(void) {
  begin("a write half on the home rank, of a zero-size block, or with no "
        "hold, opens no record");
  make_block(1u, T_START);
  arts_global_rank_id = HOME;
  release_by(0);
  arts_global_rank_id = RELEASER;
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == HELD(0u) &&
        version() == 2u);
  /* The right with no writer is no hold: neither call sends or drops. */
  publish_by(0);
  release_by(0);
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == HELD(0u) &&
        version() == 2u);
  /* A block with no bytes: the slot empty. */
  arts_shared_ptr_t old = arts_shared_slot_exchange(&g_db->cache.buffer, NULL);
  arts_current_edt = g_edt[0];
  atomic_store_explicit(&g_db->cache.writer_count, HELD(1u),
                        memory_order_relaxed);
  arts_db_release_created(&g_db->cache);
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == HELD(0u));
  arts_db_publish_created(&g_db->cache);
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == HELD(0u));
  arts_shared_slot_store(&g_db->cache.buffer, old);
  /* No hold: the word holds nothing. */
  atomic_store_explicit(&g_db->cache.writer_count, 0u, memory_order_relaxed);
  arts_db_release_rw(&g_db->cache, g_buf->data);
  arts_db_publish_rw(&g_db->cache, g_buf->data);
  arts_current_edt = NULL;
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == 0u && version() == 2u);
  end_edt(0, false);
  finish();
}

/* ---- a relaunch with no credit ends the run ---- */

static void relaunch_no_credit_child(void) {
  make_block(2u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *e = last_record(0);
  release_by(1);
  printf("releases returned\n");
  fflush(stdout);
  hand_ack1(2u, 0u, e);
}

static void relaunch_no_credit(void) {
  begin("a relaunch whose acknowledgement refilled no credit ends the run");
  int fds[2];
  CHECK(pipe(fds) == 0);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    (void)close(fds[0]);
    (void)dup2(fds[1], STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    g_expect_abort = true;
    relaunch_no_credit_child();
    _exit(0);
  }
  (void)close(fds[1]);
  char out[4096];
  size_t n = 0;
  ssize_t rd;
  while (n < sizeof(out) - 1u &&
         (rd = read(fds[0], out + n, sizeof(out) - 1u - n)) > 0) {
    n += (size_t)rd;
  }
  out[n] = '\0';
  (void)close(fds[0]);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT) {
    printf("%s", out);
    fail_at("the relaunch with no credit did not end the run", __LINE__);
  }
  CHECK(strstr(out, "releases returned") != NULL);
  CHECK(strstr(out, "a publish relaunch found no credit") != NULL);
  printf("ok   %s\n", g_scenario);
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
  credit_ack_after();
  credit_ack_inside();
  cts_after_ack_after();
  cts_inside_ack_after();
  cts_after_ack_inside();
  both_inside();
#ifdef ARTS_DEBUG_INJECTION
  two_edts_one_ack();
  join_at_look();
  covered_then_claims();
#endif
  joiner_relaunch();
  joiner_relaunch_acked_inside();
  edge_of(H_RELEASE);
  edge_of(H_DOWNGRADE);
  edge_of(H_PUBLISH);
  edge_of(H_CREATED_RELEASE);
  edge_of(H_CREATED_PUBLISH);
  edge_ships();
  revocation_after();
  second_by_handler();
  second_by_producer();
  put_count(true, false);
  put_count(true, true);
  put_count(false, false);
  put_count(false, true);
  swept(true);
  swept(false);
  no_record();
  relaunch_no_credit();
  printf("PASS publish_flight_chain\n");
  return 0;
}
