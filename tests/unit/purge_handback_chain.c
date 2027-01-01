/* SPDX-License-Identifier: Apache-2.0
 *
 * The hand-back of the write right under PURGE, where a write half's record
 * and a hand-back sent on its own lie in the releasing EDT's queue, each
 * order of its answers forced on one thread.  Off the block's home, a
 * release that takes its rank's last hold takes the whole right in one CAS
 * and owes the hand-back; it notes that in its record before its waiter's
 * push.  If it then claims the idle flight, that flight's commit leg carries
 * the hand-back, and no other leg does: not a relaunch, not a flight another
 * release claimed.  If it joins a flight in the air, its record's
 * continuation, run after its waiter's unit, charges the record again for the
 * answer and sends GRANT_RETURN, whose answer's unit ends the record.  A
 * release that took no claim takes its count-dropping edge in that
 * continuation instead: one fewer hold, or, at the rank's last, the same
 * standalone return chained the same way.  A record's held counts stay until
 * its last phase.  A block with no bytes publishes nothing: its release takes
 * the edge in its frame, and at the rank's last hold its GRANT_RETURN leaves
 * from a record of its own, whose one answer ends it.  A publish takes no
 * claim and has no edge; a downgrade's write release is a release.
 *
 * The flight's, the arm's, the grant plane's (with the PURGE retention), the
 * queue's and the record's sources are compiled in, and so is the
 * transport's dispatcher, through which the home's answers are handed; the
 * wire is stubbed.  A send is recorded where the wire sender would build it,
 * with the counters and words its answer acts on, the hand-back counters and
 * the call it left on; an answer is built from the message it answers and
 * dispatched after the call that sent it returned or from inside the send.
 * A thread that hands an answer runs no EDT, as a progress thread.  The
 * queue's steps log each continuation and each close with the EDT and the
 * call it ran on.  Where the injection hooks are compiled, the flight's step
 * hook checks at the handler's LOOKED, LANDED and RELAUNCHED steps that no
 * covered record has lost a unit yet, and reports which pushes won the claim;
 * the fuzz point places another EDT's whole release inside a frame's window.
 * Scenarios, by the order each forces:
 *   - the rider on the claimer's own commit leg: with a credit, the
 *     acknowledgement (the home's reply to its accept) after the frame's drop
 *     and inside the commit's send; with no credit, the CTS's unit and the
 *     frame's own drop each taking the CTS counter's zero, and the
 *     acknowledgement after and inside the commit's send;
 *   - a release that won the claim joins the previous tenure's flight: the
 *     relaunch for its waiter carries nothing, and the standalone return
 *     leaves from its continuation after its waiter's unit, the record charged
 *     again before the send, its answer after the continuation returned and
 *     from inside the send;
 *   - a release that took no claim at the rank's last-but-one hold, whose
 *     count edge finds the last after its acknowledgement and chains the
 *     return: after the relaunch for a later joiner, and (injection hooks)
 *     with another EDT's whole release inside its window, whose own flight
 *     covered it, so that it then claims a flight that carries nothing;
 *   - (injection hooks) two EDTs' records closed by one acknowledgement, the
 *     one whose units come last chaining the return, with a credit and
 *     without one, where that record keeps the flight's buffer until the
 *     return's answer;
 *   - a block with no bytes: the return from a record of its own, its answer
 *     after the frame's drop and inside the send; not at the last hold,
 *     nothing at all;
 *   - a release that owes nothing; a publish; a downgrade's write release and
 *     a created hold's release and publish;
 *   - a later operation of the EDT parked behind the record, run only after
 *     the record's last phase: a release run at its turn by the handler,
 *     claiming the idle flight and carrying the rider; a synchronizing
 *     operation run by the return's answer's handler, and by the EDT's own
 *     thread holding its queue as the record closes;
 *   - a record the end cut in each phase (the CTS's, the acknowledgement's,
 *     the standalone return's, a no-bytes record's), swept, its counts
 *     released once.
 * Every scenario ends with nothing the runtime allocated left.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#if !defined(ARTS_VALIDITY_VAL) || !defined(ARTS_RETENTION_PURGE) ||           \
    !defined(ARTS_READ_SOURCE_HOME)
#error "the cell whose releases hand the write right back through records"
#endif

/* The hand-back's counters, counted whatever the tree's counter set. */
#include "arts/counter/Preamble.h"
#include <stdint.h>
static uint64_t g_n_rider, g_n_standalone, g_n_returns;
#undef INCREMENT_NUM_GRANT_PURGE_FLAG_BY
#define INCREMENT_NUM_GRANT_PURGE_FLAG_BY(v) ((void)(g_n_rider += (v)))
#undef INCREMENT_NUM_GRANT_PURGE_RETURN_BY
#define INCREMENT_NUM_GRANT_PURGE_RETURN_BY(v) ((void)(g_n_standalone += (v)))
#undef INCREMENT_NUM_PURGE_RETURN_BY
#define INCREMENT_NUM_PURGE_RETURN_BY(v) ((void)(g_n_returns += (v)))

#include "coherence/coherence.c"
#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/grant.c"
#include "coherence/grant_home.c"
#include "coherence/grant_purge.c"
#include "coherence/grant_queue.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
#include "coherence/val/home.c"
/* The queue's decision points log themselves with the call they ran on, and
 * the rank's end begins only where a scenario says. */
static bool g_rank_end;
static void qstep(struct arts_edt_queue_s *q, int step);
#define ARTS_EDT_QUEUE_STEP(q, step) qstep((q), (int)(step))
#define ARTS_EDT_QUEUE_RANK_END() (g_rank_end)
#include "edt_queue.c"
#include "transport/dispatcher.c"

#include "move_stubs.h"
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
#define RELEASER 1u
#define SIZE 64u
#define GUID_X arts_db_name_make(HOME, 1u, 0x91u)
#define GUID_Z arts_db_name_make(HOME, 0u, 0x93u)
#define CRED_ADDR 0x6100000ull
#define CRED_KEY 0x61ull
#define CTS_ADDR 0x6200000ull
#define CTS_KEY 0x62ull
#define CTS_COOKIE 0x6262ull
#define T_START 11u
#define T_CTS 21u
#define T_ACK1 31u
#define T_ACK2 41u
#define T_ACK3 51u
/* The rank's possession of the right, and its holds under it. */
#define OWN ARTS_GRANT_OWN
#define RIDER ARTS_PUBLISH_FLAG_GRANT_RETURN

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
  printf("FAIL purge_handback_chain: %s: %s (line %d)\n", g_scenario, what,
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
  printf("FAIL purge_handback_chain: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

#if !defined(__SANITIZE_ADDRESS__)
#include <signal.h>
/* A frame that follows a pointer out of freed, filled memory faults; the
 * report names the scenario (stdout is unbuffered). */
static void on_fault(int sig) {
  static const char head[] = "FAIL purge_handback_chain: ";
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

/* Everything a releaser's flight and its hand-back never reach. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL purge_handback_chain: %s: %s reached\n", g_scenario,          \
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
UNREACHED(void arts_transport_send_payload_async_free(
    int rank, char *message, unsigned int length, char *payload,
    unsigned int offset, uint64_t size, void (*free_fn)(void *)))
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

/* ---- the calls: which call each send, continuation and operation ran on ----
 */

/* Every call the test makes (an EDT's write half, an answer's handler) gets
 * a number; a call made inside another's send gets its own, and the outer
 * one's is current again once it returned. */
static int g_call;
static int g_ncall;
static int call_enter(void) {
  int outer = g_call;
  g_call = ++g_ncall;
  return outer;
}
static void call_leave(int outer) { g_call = outer; }

/* ---- the block, its buffer and the releasing EDTs ---- */

static struct arts_db_s *g_db;
static int g_db_deleted;
static struct arts_db_buffer_s *g_buf; /* NULL for a block with no bytes */
static int g_buf_deleted;
#define MAXEDT 3
static struct arts_edt_s *g_edt[MAXEDT];
static int g_edt_freed[MAXEDT];
static bool g_edt_installed[MAXEDT];

static void db_deleter(void *p) {
  CHECK(p == g_db);
  g_db_deleted++;
  arts_db_cache_destructor(&g_db->cache);
  quarantine(p);
}

static void buf_deleter(void *p) {
  CHECK(p == g_buf);
  g_buf_deleted++;
  quarantine(p);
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
static uint64_t credit(void) {
  return atomic_load_explicit(&g_db->cache.home_pub_txid, memory_order_relaxed);
}
static unsigned int wc(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_relaxed);
}
static unsigned int flight(void) {
  return atomic_load_explicit(&g_db->cache.pub_flight, memory_order_relaxed);
}
static uint64_t version(void) {
  return atomic_load_explicit(&g_buf->version, memory_order_relaxed);
}
static bool waiters_empty(void) {
  return atomic_load_explicit(&g_db->cache.pub_waiters.head,
                              memory_order_relaxed) == NULL;
}

static struct arts_db_buffer_s *make_buffer(unsigned int seed) {
  size_t bz = (sizeof(struct arts_db_buffer_s) + SIZE + 63u) & ~(size_t)63u;
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)aligned_alloc(64, bz);
  memset(b, 0, bz);
  atomic_init(&b->version, (uint64_t)1);
  for (unsigned int i = 0; i < SIZE; i++) {
    b->data[i] = (char)(seed + i);
  }
  b->cb = arts_shared_make(b, buf_deleter);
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

/* The block held for writing on this rank, which is not its home: the
 * rank's possession of the right and `holds` holds under it.  With bytes
 * (`size`), the slot holds the holds' buffer with a count of its own and the
 * test's count stands for the holds' own; with none, the slot is empty.  The
 * test's count on the descriptor stands for its install's; each EDT's, for its
 * install's and its runnable phase's. */
static void make_block_sized(unsigned int holds, uint64_t start_credit,
                             bool sized) {
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->db_type = ARTS_DB;
  arts_guid_t guid = sized ? GUID_X : GUID_Z;
  arts_db_cache_init(&g_db->cache, guid, sized ? SIZE : 0u,
                     ARTS_DB_INIT_CREATOR_REMOTE, RELEASER);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)guid);
  g_db_deleted = 0;
  atomic_store_explicit(&g_db->cache.writer_count, OWN | holds,
                        memory_order_relaxed);
  g_buf = NULL;
  g_buf_deleted = 0;
  if (sized) {
    g_buf = make_buffer(0xA0u);
    arts_shared_slot_store(&g_db->cache.buffer, arts_shared_copy(g_buf->cb));
  }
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
static void make_block(unsigned int holds, uint64_t start_credit) {
  make_block_sized(holds, start_credit, true);
}

/* ---- the wire ---- */

enum msg_kind { M_PUT = 1, M_ANNOUNCE, M_COMMIT, M_RETURN };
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
  uint64_t flags;
  unsigned int rank;
  int call;
  /* What the answer's handler will act on, at the send: the record whose
   * node tops the waiter stack, its counters and whether that node is its
   * gate. */
  struct arts_cut_s *top;
  bool top_is_gate;
  uint32_t top_due;
  uint32_t top_cts;
  uint8_t top_done;
  /* The record an announce or a GRANT_RETURN names: its counters, what it
   * holds and what it owes. */
  uint32_t cut_due;
  uint32_t cut_cts;
  uint8_t cut_done;
  uint8_t cut_site;
  uint8_t cut_hand_back;
  bool cut_edge;
  arts_shared_ptr_t cut_source;
  arts_shared_ptr_t cut_pin;
  unsigned int flight;
  unsigned int wc;
  bool waiters_empty;
  int64_t src_refs;
  uint64_t n_rider;
  uint64_t n_standalone;
  uint64_t n_returns;
  unsigned int stamp; /* operations run before the send */
} g_msg[MAXMSG];
static int g_nmsg;

/* An answer handed from inside the send of the message it answers, before
 * the sender's next step; NULL: the answer comes later. */
static void (*g_inside_announce)(void);
static void (*g_inside_commit)(void);
static void (*g_inside_return)(void);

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
  g_msg[i].waiters_empty = head == NULL;
  g_msg[i].call = g_call;
  g_msg[i].n_rider = g_n_rider;
  g_msg[i].n_standalone = g_n_standalone;
  g_msg[i].n_returns = g_n_returns;
  g_msg[i].stamp = g_stamp;
  return i;
}

static void record_cut(int i, struct arts_cut_s *c) {
  g_msg[i].cut_due = atomic_load_explicit(&c->due, memory_order_relaxed);
  g_msg[i].cut_cts = atomic_load_explicit(&c->cts, memory_order_relaxed);
  g_msg[i].cut_done = atomic_load_explicit(&c->done, memory_order_relaxed);
  g_msg[i].cut_site = c->site;
  g_msg[i].cut_hand_back = c->hand_back;
  g_msg[i].cut_edge = c->edge;
  g_msg[i].cut_source = c->q.held.source;
  g_msg[i].cut_pin = c->q.held.pin;
}

/* The PUTs' local completions, each run by the test once. */
#define MAXPUT 8
static struct {
  void (*cb)(void *);
  void *arg;
  bool ran;
} g_put[MAXPUT];
static int g_nput;

static int puts_pending(void) {
  int n = 0;
  for (int i = 0; i < g_nput; i++) {
    n += !g_put[i].ran;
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

void arts_net_put_payload(int r, uint64_t addr, uint64_t key, uint64_t txid,
                          const void *src, uint64_t len, void (*cb)(void *),
                          void *arg) {
  CHECK(r == (int)HOME && len == SIZE && g_buf != NULL);
  struct arts_db_buffer_s *b = arts_db_buf_from_data((void *)(uintptr_t)src);
  CHECK(b == g_buf);
  for (unsigned int i = 0; i < SIZE; i++) {
    CHECK(b->data[i] == (char)(0xA0u + i));
  }
  CHECK(cb == arts_db_buf_ref_release_cb && arg == (void *)g_buf->cb);
  CHECK(g_nput < MAXPUT);
  g_put[g_nput].cb = cb;
  g_put[g_nput].arg = arg;
  g_put[g_nput].ran = false;
  g_nput++;
  int i = record(M_PUT);
  g_msg[i].txid = txid;
  g_msg[i].addr = addr;
  g_msg[i].key = key;
  g_msg[i].rank = (unsigned int)r;
  g_msg[i].src_refs = refs(g_buf->cb);
}

static void answer_inside(void (**slot)(void)) {
  if (*slot != NULL) {
    void (*answer)(void) = *slot;
    *slot = NULL;
    answer();
  }
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  (void)length;
  struct arts_msg_header_s *h = (struct arts_msg_header_s *)message;
  CHECK(rank == (int)HOME);
  if (h->message_type == MSG_DB_GRANT_RETURN) {
    struct arts_msg_grant_return_packet_s *p =
        (struct arts_msg_grant_return_packet_s *)message;
    CHECK(p->db_guid == g_db->cache.db_guid && p->header.rank == RELEASER);
    struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)p->cut;
    CHECK(c != NULL);
    int i = record(M_RETURN);
    g_msg[i].cut = p->cut;
    g_msg[i].rank = (unsigned int)rank;
    record_cut(i, c);
    answer_inside(&g_inside_return);
    return;
  }
  CHECK(h->message_type == MSG_DB_PUBLISH);
  struct arts_msg_publish_packet_s *p =
      (struct arts_msg_publish_packet_s *)message;
  CHECK(p->db_guid == GUID_X && p->header.rank == RELEASER);
  CHECK(p->flags == 0u || p->flags == RIDER);
  CHECK(p->token == arts_db_token(g_db));
  bool announce = p->rdzv_txid == 0u;
  CHECK(p->data_size == SIZE);
  int i = record(announce ? M_ANNOUNCE : M_COMMIT);
  g_msg[i].version = p->version;
  g_msg[i].txid = p->rdzv_txid;
  g_msg[i].cut = p->cut;
  g_msg[i].data_size = p->data_size;
  g_msg[i].token = p->token;
  g_msg[i].flags = p->flags;
  g_msg[i].rank = (unsigned int)rank;
  if (announce) {
    struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)p->cut;
    CHECK(c != NULL);
    record_cut(i, c);
    answer_inside(&g_inside_announce);
    return;
  }
  /* A commit names no record: its acknowledgement completes the flight. */
  CHECK(p->cut == 0u);
  answer_inside(&g_inside_commit);
}

static int count_msg(enum msg_kind k) {
  int n = 0;
  for (int i = 0; i < g_nmsg; i++) {
    n += g_msg[i].kind == k;
  }
  return n;
}
static int find_msg(enum msg_kind k, int nth) {
  for (int i = 0; i < g_nmsg; i++) {
    if (g_msg[i].kind == k && nth-- == 0) {
      return i;
    }
  }
  fail_at("an expected message did not leave", __LINE__);
}
static int last_msg(enum msg_kind k) {
  for (int i = g_nmsg; i-- > 0;) {
    if (g_msg[i].kind == k) {
      return i;
    }
  }
  fail_at("no such message was sent", __LINE__);
}

/* No commit leg carries the hand-back but the one at index `rider` (-1:
 * none does), and every announce carries none. */
static void riders_only(int rider) {
  for (int i = 0; i < g_nmsg; i++) {
    if (g_msg[i].kind == M_ANNOUNCE) {
      CHECK(g_msg[i].flags == 0u);
    } else if (g_msg[i].kind == M_COMMIT) {
      CHECK(g_msg[i].flags == (i == rider ? RIDER : 0u));
    }
  }
}

/* ---- the queue's steps ---- */

#define MAXQ 96
static struct {
  int step;
  int edt;
  int call;
} g_q[MAXQ];
static int g_nq;
/* A scenario's action at a queue step: called after the step is logged. */
static void (*g_on_qstep)(int step, int edt);
static void qstep(struct arts_edt_queue_s *q, int step) {
  int e = -1;
  for (int i = 0; i < MAXEDT; i++) {
    if (g_edt[i] != NULL && g_edt_freed[i] == 0 && g_edt[i]->q == q) {
      e = i;
    }
  }
  if (g_nq < MAXQ) {
    g_q[g_nq].step = step;
    g_q[g_nq].edt = e;
    g_q[g_nq].call = g_call;
    g_nq++;
  }
  if (g_on_qstep != NULL) {
    g_on_qstep(step, e);
  }
}
/* EDT e's continuations (C2_CONT) or closes (C2_DONE): their number, and
 * the call the nth ran on. */
static int q_count(int step, int e) {
  int n = 0;
  for (int i = 0; i < g_nq; i++) {
    n += g_q[i].step == step && g_q[i].edt == e;
  }
  return n;
}
static int q_call(int step, int e, int nth) {
  for (int i = 0; i < g_nq; i++) {
    if (g_q[i].step == step && g_q[i].edt == e && nth-- == 0) {
      return g_q[i].call;
    }
  }
  fail_at("no such queue step", __LINE__);
}
#define CONT ARTS_EDT_QUEUE_STEP_C2_CONT
#define CLOSE ARTS_EDT_QUEUE_STEP_C2_DONE

/* ---- the flight's steps (where the injection hooks are compiled) ---- */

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
#define MAXSTEP 48
static struct {
  unsigned int step;
  uint64_t version;
  bool last;
} g_step[MAXSTEP];
static int g_nstep;
static int g_q5_checks;
static void (*g_on_step)(unsigned int step, uint64_t version);

#ifdef ARTS_DEBUG_INJECTION
static void step_hook(arts_guid_t db, unsigned int step, uint64_t v,
                      bool last) {
  CHECK(db == GUID_X);
  CHECK(!last || step == ARTS_DB_PUBLISH_STEP_PUSHED);
  CHECK(g_nstep < MAXSTEP);
  g_step[g_nstep].step = step;
  g_step[g_nstep].version = v;
  g_step[g_nstep].last = last;
  g_nstep++;
  if (step == ARTS_DB_PUBLISH_STEP_PUSHED) {
    /* The frame's own waiter tops the stack, and its record already says
     * what the release owes: the claim is noted before the push exposes it. */
    struct arts_db_pub_waiter_s *w =
        (struct arts_db_pub_waiter_s *)atomic_load_explicit(
            &g_db->cache.pub_waiters.head, memory_order_relaxed);
    CHECK(w != NULL && w == &w->cut->q.waiter && w->version == v);
    CHECK(w->cut->hand_back ==
          (uint8_t)(last ? ARTS_CUT_HAND_BACK_OWED : ARTS_CUT_HAND_BACK_NONE));
  }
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
        printf("at step %u of the acknowledgement of version %llu, covered "
               "record %d owes %u unit(s) (%u when it was handed) and is %s\n",
               step, (unsigned long long)v, r, (unsigned int)d,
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

/* The steps of the log, as letters: P pushed (W when the push won the
 * claim), A ack, L looked, D landed, R relaunched. */
static const char *steps(void) {
  static char s[MAXSTEP + 1];
  static const char letter[] = "PALDR";
  for (int i = 0; i < g_nstep; i++) {
    s[i] = g_step[i].step < 5u ? letter[g_step[i].step] : '?';
    if (g_step[i].last) {
      s[i] = 'W';
    }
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

/* ---- the home's answers, through the dispatcher ---- */

static void as_handler(void (*f)(void *), void *arg) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  arts_current_edt = NULL;
  tl_turn = NULL;
  int outer = call_enter();
  f(arg);
  call_leave(outer);
  CHECK(tl_turn == NULL);
  tl_turn = turn;
  arts_current_edt = self;
}

static void dispatch(void *packet) {
  arts_transport_dispatch_packet((struct arts_msg_header_s *)packet);
}

/* The number the last answer handed got. */
static int g_last_answer;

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
  g_last_answer = g_ncall + 1;
  as_handler(dispatch, &p);
}

/* The acknowledgement of the flight stamped `v`, refilling `next`, whose
 * covered records are `recs`: for a flight that carried the hand-back, the
 * home's reply to its accept.  Returns the call's number. */
static int hand_ack_covering(uint64_t v, uint64_t next,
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
  int id = g_ncall + 1;
  g_last_answer = id;
  as_handler(dispatch, &p);
  g_nexpect--;
  return id;
}
static int hand_ack1(uint64_t v, uint64_t next, struct arts_cut_s *r) {
  return hand_ack_covering(v, next, &r, 1);
}

/* The home's answer to a GRANT_RETURN, once it applied the hand-back: a
 * PUBLISH_ACK naming the returner's record, with no version, credit or
 * token.  Returns the call's number. */
static int hand_return_answer(struct arts_cut_s *cut) {
  struct arts_msg_publish_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_ACK);
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  p.cut = (uint64_t)(uintptr_t)cut;
  int id = g_ncall + 1;
  g_last_answer = id;
  as_handler(dispatch, &p);
  return id;
}

/* ---- the EDTs' operations ---- */

#define MAXOPS 8
static struct {
  unsigned int stamp;
  bool at_call;
  struct arts_edt_s *current;
  int call;
  uint8_t done[MAXREC];
  unsigned int wc;
  int64_t db_refs;
  int nmsg;
} g_op[MAXOPS];
static struct arts_cut_s *g_watch[MAXREC];

static void op_run(struct arts_edt_queue_entry_s *turn, void *args) {
  int id;
  memcpy(&id, args, sizeof(id));
  CHECK(id >= 0 && id < MAXOPS && g_op[id].stamp == 0u);
  g_op[id].stamp = ++g_stamp;
  g_op[id].at_call = turn == NULL;
  g_op[id].current = arts_current_edt;
  g_op[id].call = g_call;
  for (int r = 0; r < MAXREC; r++) {
    g_op[id].done[r] =
        g_watch[r] != NULL
            ? atomic_load_explicit(&g_watch[r]->done, memory_order_relaxed)
            : 0u;
  }
  g_op[id].wc = wc();
  g_op[id].db_refs = refs(g_db->self_cb);
  g_op[id].nmsg = g_nmsg;
}

/* A synchronizing operation of EDT e, by the admission's own entry. */
static void issue_sync(int e, int id) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  arts_edt_queue_issue(g_edt[e]->q, ARTS_EDT_QUEUE_SYNC_OP,
                       (arts_guid_t)0x4001u, op_run, &id, sizeof(id));
  arts_current_edt = self;
}

/* The EDT's own retire at its end: the count its install held goes. */
static void retire_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  int e;
  memcpy(&e, args, sizeof(e));
  CHECK(g_edt_installed[e]);
  g_edt_installed[e] = false;
  arts_shared_ptr_t h = g_edt[e]->self_cb;
  arts_shared_release(&h);
}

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

/* The record EDT e's at-call frame appended last. */
static struct arts_cut_s *last_record(int e, enum arts_cut_site_e site) {
  struct arts_edt_queue_s *q = g_edt[e]->q;
  CHECK(q != NULL && q->tail_link != &q->first);
  struct arts_edt_queue_entry_s *last =
      (struct arts_edt_queue_entry_s *)q->tail_link;
  CHECK(last->obj == g_db->cache.db_guid && last->u.cut.site == site);
  return &last->u.cut;
}
static struct arts_cut_s *last_pub(int e) {
  return last_record(e, ARTS_CUT_PUBLISH);
}

/* EDT e's write halves at the call; each returns its call's number. */
static int as_edt(int e, void (*f)(struct arts_db_cache_s *, void *)) {
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_edt[e];
  CHECK(tl_turn == NULL);
  int outer = call_enter();
  int id = g_call;
  f(&g_db->cache, g_buf != NULL ? g_buf->data : NULL);
  call_leave(outer);
  CHECK(tl_turn == NULL);
  arts_current_edt = self;
  return id;
}
static void downgrade_rw(struct arts_db_cache_s *c, void *payload) {
  arts_db_join_read(c);
  arts_db_release_rw(c, payload);
}
static void release_created(struct arts_db_cache_s *c, void *payload) {
  (void)payload;
  arts_db_release_created(c);
}
static void publish_created(struct arts_db_cache_s *c, void *payload) {
  (void)payload;
  arts_db_publish_created(c);
}
static int release_by(int e) { return as_edt(e, arts_db_release_rw); }
static int publish_by(int e) { return as_edt(e, arts_db_publish_rw); }

/* A release of the block issued while one of its records is open, which the
 * admission parks: its frame runs at its turn on whichever thread holds the
 * EDT's queue. */
static int g_turn_runs;
static struct arts_edt_queue_entry_s *g_turn_entry;
static int g_turn_call;
static struct arts_edt_s *g_turn_current;
static void release_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)args;
  g_turn_runs++;
  g_turn_entry = turn;
  g_turn_call = g_call;
  g_turn_current = arts_current_edt;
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
static bool g_buf_owned;
static uint64_t g_rider0, g_standalone0, g_returns0;

static void begin(const char *name) {
  g_scenario = name;
  g_nmsg = 0;
  g_inside_announce = NULL;
  g_inside_commit = NULL;
  g_inside_return = NULL;
  g_stamp = 0u;
  g_call = 0;
  g_ncall = 0;
  g_last_answer = 0;
  memset(g_op, 0, sizeof(g_op));
  memset(g_watch, 0, sizeof(g_watch));
  g_turn_runs = 0;
  g_turn_entry = NULL;
  g_turn_call = 0;
  g_turn_current = NULL;
  g_rank_end = false;
  g_nput = 0;
  g_nq = 0;
  g_on_qstep = NULL;
  g_on_step = NULL;
  g_nstep = 0;
  g_nexpect = 0;
  g_q5_checks = 0;
  g_buf_owned = true;
  g_allocs0 = g_live_allocs;
  g_rider0 = g_n_rider;
  g_standalone0 = g_n_standalone;
  g_returns0 = g_n_returns;
#ifdef ARTS_DEBUG_INJECTION
  g_fuzz_hook = NULL;
  arts_db_publish_step_hook = step_hook;
#endif
#ifdef ARTS_DEBUG_TEARDOWN
  g_live0 = arts_edt_queue_entries_live();
#endif
}

/* The hand-backs counted since the scenario began: riders, standalone
 * returns, and both together. */
static uint64_t riders(void) { return g_n_rider - g_rider0; }
static uint64_t standalones(void) { return g_n_standalone - g_standalone0; }
static uint64_t returns(void) { return g_n_returns - g_returns0; }
/* A message's counts, since the scenario began. */
static uint64_t msg_riders(int i) { return g_msg[i].n_rider - g_rider0; }
static uint64_t msg_standalones(int i) {
  return g_msg[i].n_standalone - g_standalone0;
}
static uint64_t msg_returns(int i) { return g_msg[i].n_returns - g_returns0; }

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

static void expect_flight_idle(void) {
  CHECK(flight() == 0u);
  CHECK(waiters_empty());
  CHECK(atomic_load_explicit(&g_db->cache.pub_parked, memory_order_relaxed) ==
        NULL);
}

/* The scenario's EDTs end, their counts go, then the descriptor's and the
 * buffer's: each goes exactly at its last count, and nothing the runtime
 * allocated is left. */
static void finish(void) {
  CHECK(live() == 0u);
  CHECK(puts_pending() == 0);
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
  if (g_buf != NULL) {
    if (g_buf_owned) {
      CHECK(g_buf_deleted == 0);
      h = g_buf->cb;
      arts_shared_release(&h);
    }
    CHECK(g_buf_deleted == 1);
  }
  quarantine_flush();
  CHECK(g_live_allocs == g_allocs0);
#ifdef ARTS_DEBUG_INJECTION
  arts_db_publish_step_hook = NULL;
#endif
  printf("ok   %s\n", g_scenario);
}

/* A publish record of EDT e as its frame left it: in the EDT's queue, naming
 * the block, its pin on the descriptor, its edge and what it owes. */
static void expect_record(int e, struct arts_cut_s *c, bool edge,
                          enum arts_cut_hand_back_e hb) {
  CHECK(c->site == ARTS_CUT_PUBLISH);
  struct arts_edt_queue_entry_s *en = entry_of(c);
  CHECK(en->q == g_edt[e]->q && en->obj == GUID_X);
  CHECK(c->q.held.pin == g_db->self_cb);
  CHECK(c->edge == edge && c->hand_back == (uint8_t)hb);
  CHECK(c->q.waiter.cut == c && c->q.gate.cut == c);
}

/* ---- the rider on the claimer's own commit leg ---- */

/* One hold, the rank's last, with a credit: the release takes the whole
 * right in one CAS (the word 0 before anything leaves), notes in its record
 * that it owes the hand-back, pushes its waiter (the push reports the won
 * claim), claims the idle flight and marks the record carried, counts the
 * rider and PUTs and commits with the hand-back on the commit leg, the
 * waiter's and the gate's units charged.  A synchronizing operation and the
 * EDT's end park behind the record.  The acknowledgement, the home's reply
 * to its accept, handed after: the landing, then the units, the last of
 * which runs the continuation once, which sends nothing more and leaves the
 * word at 0; then the held counts go, the record closes, and the parked
 * operations run on that call. */
static void rider_credit_ack_after(void) {
  begin("the rider on the claimer's commit leg; the acknowledgement after "
        "the frame's drop");
  make_block(1u, T_START);
  int rel = release_by(0);
  struct arts_cut_s *r = last_pub(0);
  g_watch[0] = r;
  expect_record(0, r, true, ARTS_CUT_HAND_BACK_CARRIED);
  CHECK(version() == 2u && wc() == 0u);
  CHECK(g_nmsg == 2 && g_msg[0].kind == M_PUT && g_msg[1].kind == M_COMMIT);
  CHECK(g_msg[0].txid == T_START && g_msg[1].txid == T_START &&
        g_msg[1].version == 2u);
  riders_only(1);
  for (int i = 0; i < 2; i++) {
    CHECK(g_msg[i].top == r && g_msg[i].top_is_gate && g_msg[i].top_due == 3u &&
          g_msg[i].flight == ARTS_PUB_FLYING && g_msg[i].wc == 0u &&
          g_msg[i].call == rel);
  }
  /* Counted before the leg left. */
  CHECK(msg_riders(1) == 1u && msg_returns(1) == 1u &&
        msg_standalones(1) == 0u);
  CHECK(due(r) == 2u && !done(r) && credit() == 0u);
  CHECK(refs(g_db->self_cb) == 3 && refs(g_edt[0]->self_cb) == 3);
  issue_sync(0, 0);
  end_edt(0, false);
  CHECK(g_op[0].stamp == 0u && live() == 2u);
  STEPS("W");
  int ack = hand_ack1(2u, T_ACK1, r);
  STEPS("WALD");
#ifdef ARTS_DEBUG_INJECTION
  CHECK(g_q5_checks == 2);
#endif
  CHECK(g_nmsg == 2 && count_msg(M_RETURN) == 0);
  CHECK(due(r) == 0u && done(r) && wc() == 0u && credit() == T_ACK1);
  CHECK(r->q.held.pin == NULL && r->q.held.source == NULL);
  CHECK(q_count(CONT, 0) == 1 && q_call(CONT, 0, 0) == ack);
  CHECK(q_count(CLOSE, 0) == 1 && q_call(CLOSE, 0, 0) == ack);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].current == NULL &&
        g_op[0].call == ack && g_op[0].done[0] == 1u && g_op[0].wc == 0u &&
        g_op[0].db_refs == 1);
  CHECK(riders() == 1u && standalones() == 0u && returns() == 1u);
  CHECK(refs(g_edt[0]->self_cb) == 1);
  complete_puts();
  finish();
}

/* The acknowledgement handed inside the commit's send, before the frame's
 * drop: the landing, then the two units, which leave the frame's; the
 * frame's drop runs the continuation on the release's call, which sends
 * nothing, and the record is closed when the release returns. */
static void ack_inside_commit(void) {
  int i = last_msg(M_COMMIT);
  hand_ack1(g_msg[i].version, T_ACK1, g_msg[i].top);
}
static void rider_credit_ack_inside(void) {
  begin("the rider on the claimer's commit leg; the acknowledgement inside "
        "the commit's send");
  make_block(1u, T_START);
  g_inside_commit = ack_inside_commit;
  int rel = release_by(0);
  struct arts_cut_s *r = last_pub(0);
  CHECK(g_inside_commit == NULL);
  CHECK(g_nmsg == 2 && g_msg[1].kind == M_COMMIT && g_msg[1].top_due == 3u);
  riders_only(1);
  STEPS("WALD");
  CHECK(due(r) == 0u && done(r) && wc() == 0u && count_msg(M_RETURN) == 0);
  CHECK(q_count(CONT, 0) == 1 && q_call(CONT, 0, 0) == rel);
  CHECK(q_count(CLOSE, 0) == 1 && q_call(CLOSE, 0, 0) == rel);
  CHECK(live() == 0u && refs(g_db->self_cb) == 1);
  g_watch[0] = r;
  issue_sync(0, 0);
  CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  CHECK(riders() == 1u && standalones() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* With no credit: the announce carries no hand-back and names the record,
 * already marked carried, whose CTS counter holds the frame's unit and the
 * CTS's; the PUT and the commit leg, with the hand-back, are sent by
 * whichever unit takes that counter to zero. */
static void expect_announce(int i, struct arts_cut_s *r) {
  CHECK(g_msg[i].kind == M_ANNOUNCE && g_msg[i].cut == (uint64_t)(uintptr_t)r);
  CHECK(g_msg[i].flags == 0u && g_msg[i].txid == 0u);
  CHECK(g_msg[i].cut_due == 3u && g_msg[i].cut_cts == 2u);
  CHECK(g_msg[i].cut_source == g_buf->cb);
  CHECK(g_msg[i].cut_hand_back == (uint8_t)ARTS_CUT_HAND_BACK_CARRIED);
  CHECK(g_msg[i].flight == ARTS_PUB_FLYING && g_msg[i].wc == 0u);
  CHECK(msg_riders(i) == 1u);
}
static void expect_cleared(int put, struct arts_cut_s *r, int call) {
  CHECK(g_msg[put].kind == M_PUT && g_msg[put + 1].kind == M_COMMIT);
  CHECK(g_msg[put].txid == T_CTS && g_msg[put].addr == CTS_ADDR &&
        g_msg[put].key == CTS_KEY);
  CHECK(g_msg[put + 1].txid == T_CTS &&
        g_msg[put + 1].version == r->q.gate.version);
  CHECK(g_msg[put].call == call && g_msg[put + 1].call == call);
  riders_only(put + 1);
}

static void cts_inside_announce(void) {
  hand_cts(g_msg[last_msg(M_ANNOUNCE)].top, T_CTS);
  /* The frame's unit keeps the counter above zero: nothing left. */
  CHECK(g_nmsg == 1);
}

/* order: 0 the CTS and the acknowledgement after; 1 the CTS inside the
 * announce's send (the frame's own CTS drop takes the zero), the
 * acknowledgement after; 2 the CTS after, the acknowledgement inside the
 * commit the CTS's unit sends; 3 both inside. */
static void rider_no_credit(int order) {
  static const char *const name[] = {
      "the rider after the CTS's unit took the zero; the acknowledgement "
      "after",
      "the rider after the frame's CTS drop took the zero; the "
      "acknowledgement after",
      "the rider after the CTS's unit took the zero; the acknowledgement "
      "inside the commit's send",
      "the rider after the frame's CTS drop took the zero; the "
      "acknowledgement inside the commit's send"};
  begin(name[order]);
  make_block(1u, 0u);
  bool cts_in = order == 1 || order == 3;
  bool ack_in = order >= 2;
  if (cts_in) {
    g_inside_announce = cts_inside_announce;
  }
  if (ack_in && cts_in) {
    g_inside_commit = ack_inside_commit;
  }
  int rel = release_by(0);
  struct arts_cut_s *r = last_pub(0);
  g_watch[0] = r;
  if (cts_in && ack_in) {
    /* Closed on the release's call: what it holds is gone already. */
    CHECK(r->edge && r->hand_back == (uint8_t)ARTS_CUT_HAND_BACK_CARRIED);
  } else {
    expect_record(0, r, true, ARTS_CUT_HAND_BACK_CARRIED);
  }
  expect_announce(0, r);
  CHECK(wc() == 0u);
  int cleared_on = rel;
  if (!cts_in) {
    CHECK(g_nmsg == 1 && due(r) == 2u && cts(r) == 1u);
    issue_sync(0, 0);
    if (ack_in) {
      g_inside_commit = ack_inside_commit;
    }
    hand_cts(r, T_CTS);
    cleared_on = g_last_answer;
    if (ack_in) {
      /* The acknowledgement inside the commit's send got the number after
       * the CTS's. */
      cleared_on = g_last_answer - 1;
    }
  }
  CHECK(g_nmsg == 3);
  expect_cleared(1, r, cleared_on);
  CHECK(g_msg[2].top == r && g_msg[2].top_is_gate && g_msg[2].wc == 0u);
  if (!ack_in) {
    CHECK(due(r) == 2u && cts(r) == 0u && !done(r));
    if (cts_in) {
      issue_sync(0, 0);
    }
    CHECK(g_op[0].stamp == 0u);
    int ack = hand_ack1(2u, T_ACK1, r);
    CHECK(q_call(CONT, 0, 0) == ack && q_call(CLOSE, 0, 0) == ack);
    CHECK(g_op[0].stamp == 1u && g_op[0].call == ack && !g_op[0].at_call);
  } else if (!cts_in) {
    /* The acknowledgement inside the commit the CTS's call sent: the record
     * closed on the acknowledgement's call, inside the CTS's. */
    CHECK(q_call(CLOSE, 0, 0) == cleared_on + 1);
    CHECK(g_op[0].stamp == 1u && g_op[0].call == cleared_on + 1);
  } else {
    /* Both inside: the frame's own drop on due ran the continuation. */
    CHECK(q_call(CONT, 0, 0) == rel && q_call(CLOSE, 0, 0) == rel);
    issue_sync(0, 0);
    CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  }
  CHECK(done(r) && due(r) == 0u && wc() == 0u && count_msg(M_RETURN) == 0);
  CHECK(q_count(CONT, 0) == 1 && q_count(CLOSE, 0) == 1);
  CHECK(r->q.held.source == NULL && r->q.held.pin == NULL);
  CHECK(riders() == 1u && standalones() == 0u && returns() == 1u);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- a won claim that joins: the standalone return ---- */

#define OWED_BYTE ((uint8_t)ARTS_CUT_HAND_BACK_OWED)

/* Tenure 1: A's release takes the rank's last hold, claims the idle flight
 * and carries the hand-back on its commit leg (version 2).  The home accepts
 * it and grants the rank again before that flight's acknowledgement is
 * handled here: the word holds the possession and B's one hold.  B's release
 * takes the whole right again, notes that it owes the hand-back, pushes its
 * waiter at version 3 and joins the flight still in the air.  Returns B's
 * record. */
static struct arts_cut_s *won_claim_joins(void) {
  make_block(1u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *a = last_pub(0);
  g_watch[0] = a;
  CHECK(wc() == 0u && a->hand_back == (uint8_t)ARTS_CUT_HAND_BACK_CARRIED);
  atomic_store_explicit(&g_db->cache.writer_count, OWN | 1u,
                        memory_order_relaxed);
  release_by(1);
  struct arts_cut_s *b = last_pub(1);
  g_watch[1] = b;
  expect_record(1, b, true, ARTS_CUT_HAND_BACK_OWED);
  CHECK(wc() == 0u && version() == 3u && b->q.waiter.version == 3u);
  CHECK(g_nmsg == 2 && flight() == (ARTS_PUB_FLYING | ARTS_PUB_DIRTY));
  CHECK(due(a) == 2u && due(b) == 1u);
  /* The won claim counted no hand-back yet: B's is owed, not sent. */
  CHECK(riders() == 1u && standalones() == 0u && returns() == 1u);
  STEPS("WW");
  return b;
}

/* A's acknowledgement covers A's waiter and gate and not B's waiter: it
 * relaunches for B, under the refill it stored, at version 3, with no
 * hand-back on the relaunch's commit leg, and only then takes A's units,
 * whose continuation sends nothing.  B's record waits, owing. */
static int relaunch_for_b(struct arts_cut_s *b) {
  struct arts_cut_s *a = g_watch[0];
  int ack1 = hand_ack1(2u, T_ACK1, a);
  STEPS("WWALR");
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[3].txid == T_ACK1 && g_msg[3].version == 3u &&
        !g_msg[3].top_is_gate && g_msg[3].call == ack1);
  riders_only(1);
  CHECK(done(a) && q_count(CLOSE, 0) == 1 && q_call(CLOSE, 0, 0) == ack1);
  CHECK(!done(b) && due(b) == 1u && b->hand_back == OWED_BYTE);
  CHECK(count_msg(M_RETURN) == 0 && wc() == 0u && flight() == ARTS_PUB_FLYING);
  CHECK(q_count(CONT, 1) == 0);
  return ack1;
}

/* The standalone return as it left: on the call of the acknowledgement that
 * covered B's waiter, after the landing and after the waiter's unit (its
 * node off the stack), the record charged again for the answer (its due the
 * continuation's unit and the answer's), its pin still held, the right not
 * back here, and the standalone return counted before it left. */
static void expect_return_after_waiter(int i, struct arts_cut_s *b, int ack2) {
  CHECK(g_msg[i].kind == M_RETURN && g_msg[i].cut == (uint64_t)(uintptr_t)b);
  CHECK(g_msg[i].call == ack2);
  CHECK(g_msg[i].cut_site == (uint8_t)ARTS_CUT_PUBLISH);
  CHECK(g_msg[i].cut_due == 2u && g_msg[i].cut_done == 0u);
  CHECK(g_msg[i].cut_pin == g_db->self_cb);
  CHECK(g_msg[i].flight == 0u && g_msg[i].waiters_empty);
  CHECK(g_msg[i].wc == 0u);
  CHECK(msg_standalones(i) == 1u && msg_returns(i) == 2u &&
        msg_riders(i) == 1u);
}

static void joined_answer_after(void) {
  begin("a won claim that joined: the relaunch carries nothing, the return "
        "after its waiter's unit, the answer after");
  struct arts_cut_s *b = won_claim_joins();
  issue_sync(1, 1);
  relaunch_for_b(b);
  CHECK(g_op[1].stamp == 0u);
  int ack2 = hand_ack1(3u, T_ACK2, b);
  STEPS("WWALRALD");
  int i = last_msg(M_RETURN);
  CHECK(count_msg(M_RETURN) == 1 && i == 4);
  expect_return_after_waiter(i, b, ack2);
  /* The continuation's unit dropped: the answer's alone is owed, and the
   * record keeps its pin and its place; nothing parked behind it ran. */
  CHECK(due(b) == 1u && !done(b) && b->q.held.pin == g_db->self_cb);
  CHECK(q_count(CONT, 1) == 1 && q_call(CONT, 1, 0) == ack2 &&
        q_count(CLOSE, 1) == 0);
  CHECK(g_op[1].stamp == 0u && live() == 2u);
  CHECK(refs(g_db->self_cb) == 2 && refs(g_edt[1]->self_cb) == 3);
  int ans = hand_return_answer(b);
  CHECK(done(b) && due(b) == 0u && b->q.held.pin == NULL);
  CHECK(q_count(CONT, 1) == 2 && q_call(CONT, 1, 1) == ans &&
        q_count(CLOSE, 1) == 1 && q_call(CLOSE, 1, 0) == ans);
  CHECK(g_op[1].stamp == 1u && g_op[1].call == ans && !g_op[1].at_call &&
        g_op[1].current == NULL && g_op[1].done[1] == 1u && g_op[1].wc == 0u &&
        g_op[1].db_refs == 1);
  CHECK(g_nmsg == 5 && wc() == 0u);
  CHECK(riders() == 1u && standalones() == 1u && returns() == 2u);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* The answer handed from inside the GRANT_RETURN's send: its unit leaves the
 * continuation's, whose drop then ends the record on the acknowledgement's
 * call, which runs the parked operation. */
static void return_answer_inside(void) {
  hand_return_answer(
      (struct arts_cut_s *)(uintptr_t)g_msg[last_msg(M_RETURN)].cut);
}
static void joined_answer_inside(void) {
  begin("a won claim that joined: the answer inside the return's send");
  struct arts_cut_s *b = won_claim_joins();
  issue_sync(1, 1);
  relaunch_for_b(b);
  g_inside_return = return_answer_inside;
  int ack2 = hand_ack1(3u, T_ACK2, b);
  CHECK(g_inside_return == NULL);
  int i = last_msg(M_RETURN);
  expect_return_after_waiter(i, b, ack2);
  CHECK(done(b) && due(b) == 0u && b->q.held.pin == NULL);
  /* The answer's unit was not the last: the record's two phases ran on the
   * acknowledgement's call, and so did the close. */
  CHECK(q_count(CONT, 1) == 1 && q_call(CONT, 1, 0) == ack2);
  CHECK(q_count(CLOSE, 1) == 1 && q_call(CLOSE, 1, 0) == ack2);
  CHECK(g_op[1].stamp == 1u && g_op[1].call == ack2);
  CHECK(live() == 0u && refs(g_db->self_cb) == 1);
  CHECK(riders() == 1u && standalones() == 1u);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* The EDT's own thread holds its queue as the record closes: at the close's
 * claim, inside the answer's handler, the EDT issues a synchronizing
 * operation, whose claim finds the queue free; the EDT's thread then runs
 * both parked operations, after the record's last phase, and the closer's
 * claim leaves them to it. */
static bool g_own_armed;
static int g_own_fired;
static void own_thread_claims(int step, int e) {
  if (!g_own_armed || step != ARTS_EDT_QUEUE_STEP_C2_CLAIM || e != 1) {
    return;
  }
  g_own_armed = false;
  g_own_fired++;
  CHECK(done(g_watch[1]));
  issue_sync(1, 2);
}
static void joined_answer_by_own_thread(void) {
  begin("a won claim that joined: the parked operations run by the EDT's "
        "own thread after the answer");
  struct arts_cut_s *b = won_claim_joins();
  issue_sync(1, 1);
  relaunch_for_b(b);
  hand_ack1(3u, T_ACK2, b);
  CHECK(!done(b) && g_op[1].stamp == 0u);
  g_own_armed = true;
  g_own_fired = 0;
  g_on_qstep = own_thread_claims;
  int ans = hand_return_answer(b);
  g_on_qstep = NULL;
  CHECK(g_own_fired == 1 && done(b));
  for (int k = 1; k <= 2; k++) {
    CHECK(g_op[k].stamp != 0u && g_op[k].current == g_edt[1] &&
          g_op[k].done[1] == 1u && g_op[k].wc == 0u);
  }
  CHECK(g_op[1].stamp < g_op[2].stamp);
  CHECK(q_call(CLOSE, 1, 0) == ans);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* ---- the count edge that finds the rank's last hold ---- */

/* Two holds.  E0's release takes no claim (E1 holds), claims the flight and
 * carries nothing (version 2); E1's release takes none either (E0's edge has
 * not run) and joins at version 3.  E0's acknowledgement relaunches for E1,
 * with nothing on the relaunch's leg, and E0's edge, after the relaunch,
 * leaves one hold.  E1's acknowledgement: E1's edge finds the last hold,
 * takes the word to 0 and chains the standalone return on E1's record, on
 * that call. */
static void edge_chains_after_relaunch(void) {
  begin("a release that took no claim: its edge finds the last hold after a "
        "relaunch and chains the return");
  make_block(2u, T_START);
  make_edt(1);
  release_by(0);
  struct arts_cut_s *e0 = last_pub(0);
  release_by(1);
  struct arts_cut_s *e1 = last_pub(1);
  g_watch[0] = e0;
  g_watch[1] = e1;
  expect_record(0, e0, true, ARTS_CUT_HAND_BACK_NONE);
  expect_record(1, e1, true, ARTS_CUT_HAND_BACK_NONE);
  CHECK(wc() == (OWN | 2u) && riders() == 0u);
  STEPS("PP");
  issue_sync(1, 1);
  int ack1 = hand_ack1(2u, T_ACK1, e0);
  STEPS("PPALR");
  CHECK(done(e0) && wc() == (OWN | 1u) && count_msg(M_RETURN) == 0);
  CHECK(q_call(CONT, 0, 0) == ack1);
  int ack2 = hand_ack1(3u, T_ACK2, e1);
  STEPS("PPALRALD");
  riders_only(-1);
  int i = last_msg(M_RETURN);
  CHECK(count_msg(M_RETURN) == 1 && g_msg[i].cut == (uint64_t)(uintptr_t)e1);
  CHECK(g_msg[i].call == ack2 && g_msg[i].cut_due == 2u &&
        g_msg[i].cut_hand_back == (uint8_t)ARTS_CUT_HAND_BACK_NONE &&
        g_msg[i].cut_pin == g_db->self_cb && g_msg[i].wc == 0u &&
        g_msg[i].flight == 0u && msg_standalones(i) == 1u);
  CHECK(!done(e1) && due(e1) == 1u && g_op[1].stamp == 0u);
  int ans = hand_return_answer(e1);
  CHECK(done(e1) && e1->q.held.pin == NULL && q_call(CLOSE, 1, 0) == ans);
  CHECK(q_count(CONT, 1) == 2 && q_call(CONT, 1, 0) == ack2 &&
        q_call(CONT, 1, 1) == ans);
  CHECK(g_op[1].stamp == 1u && g_op[1].call == ans && g_op[1].wc == 0u);
  CHECK(riders() == 0u && standalones() == 1u && returns() == 1u);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

#ifdef ARTS_DEBUG_INJECTION
/* Inside E0's window between its push and its look, E1's whole release runs
 * and its flight's acknowledgement comes inside E1's commit send, covering
 * both waiters. */
static void ack_inside_inner_commit(void) {
  int i = last_msg(M_COMMIT);
  struct arts_cut_s *both[2] = {g_watch[0], g_msg[i].top};
  hand_ack_covering(g_msg[i].version, T_ACK1, both, 2);
}
static bool inner_release_acked(void) {
  g_inside_commit = ack_inside_inner_commit;
  release_by(1);
  CHECK(g_inside_commit == NULL);
  return true;
}
static void capture_e0(unsigned int step, uint64_t v) {
  (void)v;
  if (step == ARTS_DB_PUBLISH_STEP_PUSHED && g_watch[0] == NULL) {
    struct arts_db_pub_waiter_s *w =
        (struct arts_db_pub_waiter_s *)atomic_load_explicit(
            &g_db->cache.pub_waiters.head, memory_order_relaxed);
    g_watch[0] = w->cut;
    /* What it owes is noted before its waiter is exposed. */
    CHECK(w->cut->hand_back == (uint8_t)ARTS_CUT_HAND_BACK_NONE);
  }
}

/* Two holds.  Inside E0's window (E0 took no claim: E1 holds), E1's whole
 * release takes no claim either, claims the flight at version 3, and its
 * acknowledgement, inside its commit's send, takes E0's waiter's unit and
 * E1's; E1's frame's drop runs E1's edge on E1's call, leaving one hold.
 * E0 then finds the flight idle and claims a flight of its own: the rank's
 * last hold is E0's, and still its commit leg carries nothing, since its
 * claim was not won.  E0's flight's acknowledgement takes its gate's unit:
 * E0's edge finds the last hold and chains the standalone return on E0's
 * record. */
static void edge_chains_after_other_release(void) {
  begin("a release that took no claim: another EDT's release in its window, "
        "its own flight carries nothing, its edge chains the return");
  make_block(2u, T_START);
  make_edt(1);
  g_on_step = capture_e0;
  g_fuzz_hook = inner_release_acked;
  int rel0 = release_by(0);
  g_on_step = NULL;
  CHECK(g_fuzz_hook == NULL);
  struct arts_cut_s *e0 = last_pub(0);
  struct arts_cut_s *e1 = last_pub(1);
  CHECK(e0 == g_watch[0]);
  g_watch[1] = e1;
  STEPS("PPALD");
  /* E1's edge ran on E1's own call, inside E0's. */
  CHECK(done(e1) && q_count(CONT, 1) == 1 && q_call(CONT, 1, 0) == rel0 + 1);
  CHECK(g_nmsg == 4 && g_msg[3].kind == M_COMMIT && g_msg[3].top == e0 &&
        g_msg[3].top_is_gate && g_msg[3].wc == (OWN | 1u) &&
        g_msg[3].call == rel0);
  riders_only(-1);
  CHECK(!done(e0) && due(e0) == 1u && wc() == (OWN | 1u));
  issue_sync(0, 0);
  int ack = hand_ack1(3u, T_ACK2, e0);
  int i = last_msg(M_RETURN);
  CHECK(count_msg(M_RETURN) == 1 && g_msg[i].cut == (uint64_t)(uintptr_t)e0 &&
        g_msg[i].call == ack && g_msg[i].cut_due == 2u && g_msg[i].wc == 0u &&
        g_msg[i].flight == 0u);
  CHECK(!done(e0) && g_op[0].stamp == 0u);
  int ans = hand_return_answer(e0);
  CHECK(done(e0) && q_call(CLOSE, 0, 0) == ans && g_op[0].call == ans);
  CHECK(riders() == 0u && standalones() == 1u);
  complete_puts();
  end_edt(0, false);
  end_edt(1, false);
  finish();
}

/* Inside E0's window E1's whole release claims the flight at version 3 and
 * E0 joins it; both EDTs end, each with its retire parked.  One
 * acknowledgement covers both records: after the landing it takes E0's unit
 * first, whose edge leaves one hold, and E0's operations and end run and E0
 * is freed on that call; then E1's two, whose edge finds the last hold and
 * chains the return on E1's record, which stays open, E1 not freed, until
 * the answer. */
static bool inner_release(void) {
  release_by(1);
  return true;
}
/* With no credit E1's flight announces, E1's record keeping the flight's
 * buffer for the PUT, and the CTS sends the PUT and the commit: E1's record,
 * which chains the return, still holds that buffer and the pin when the
 * return leaves, and lets both go only at the answer. */
static void two_edts_one_ack_one_owing(bool with_credit) {
  begin(with_credit ? "two EDTs' records closed by one acknowledgement, the "
                      "last one chaining the return"
                    : "two EDTs' records closed by one acknowledgement, no "
                      "credit: the chaining record keeps the flight's buffer "
                      "until the answer");
  make_block(2u, with_credit ? T_START : 0u);
  make_edt(1);
  g_fuzz_hook = inner_release;
  release_by(0);
  CHECK(g_fuzz_hook == NULL);
  struct arts_cut_s *r0 = last_pub(0);
  struct arts_cut_s *r1 = last_pub(1);
  g_watch[0] = r0;
  g_watch[1] = r1;
  expect_record(0, r0, true, ARTS_CUT_HAND_BACK_NONE);
  expect_record(1, r1, true, ARTS_CUT_HAND_BACK_NONE);
  if (with_credit) {
    CHECK(g_nmsg == 2 && g_msg[1].version == 3u && g_msg[1].top == r1);
  } else {
    CHECK(g_nmsg == 1 && g_msg[0].kind == M_ANNOUNCE &&
          g_msg[0].cut == (uint64_t)(uintptr_t)r1 && g_msg[0].version == 3u);
    CHECK(r1->q.held.source == g_buf->cb && r0->q.held.source == NULL);
    hand_cts(r1, T_CTS);
    CHECK(g_nmsg == 3 && g_msg[2].kind == M_COMMIT && g_msg[2].version == 3u);
  }
  riders_only(-1);
  CHECK(due(r0) == 1u && due(r1) == 2u);
  issue_sync(0, 0);
  issue_sync(1, 1);
  end_edt(0, true);
  end_edt(1, true);
  CHECK(live() == 6u);
  int64_t buf0 = refs(g_buf->cb);
  struct arts_cut_s *both[2] = {r0, r1};
  int ack = hand_ack_covering(3u, T_ACK1, both, 2);
  STEPS("PPALLD");
  CHECK(g_edt_freed[0] == 1 && g_edt_freed[1] == 0);
  CHECK(g_op[0].call == ack && g_op[1].stamp == 0u);
  int i = last_msg(M_RETURN);
  CHECK(count_msg(M_RETURN) == 1 && g_msg[i].cut == (uint64_t)(uintptr_t)r1 &&
        g_msg[i].call == ack && g_msg[i].cut_due == 2u && g_msg[i].wc == 0u &&
        g_msg[i].cut_pin == g_db->self_cb &&
        g_msg[i].cut_source == (with_credit ? NULL : g_buf->cb));
  CHECK(!done(r1) && live() == 3u && refs(g_buf->cb) == buf0);
  int ans = hand_return_answer(r1);
  CHECK(g_edt_freed[1] == 1 && g_op[1].call == ans && g_op[1].wc == 0u);
  CHECK(refs(g_buf->cb) == buf0 - (with_credit ? 0 : 1));
  CHECK(riders() == 0u && standalones() == 1u);
  complete_puts();
  finish();
}
#endif /* ARTS_DEBUG_INJECTION */

/* ---- a block with no bytes ---- */

/* The rank's last hold of a block with no bytes: nothing is published; the
 * edge runs in the frame, takes the word to 0 and opens a record of its own
 * in the EDT's queue (no held counts), charged with the answer's unit before
 * the GRANT_RETURN that names it leaves on the release's call.  answer_in:
 * the answer inside that send, so the frame's own drop ends the record on
 * the release's call; else after, its unit ending the record and running
 * the operation parked behind it. */
static void no_bytes_return(bool answer_in) {
  begin(answer_in ? "a block with no bytes: the return from a record of its "
                    "own, the answer inside its send"
                  : "a block with no bytes: the return from a record of its "
                    "own, the answer after");
  make_block_sized(1u, 0u, false);
  if (answer_in) {
    g_inside_return = return_answer_inside;
  }
  int rel = release_by(0);
  CHECK(g_nmsg == 1 && g_msg[0].kind == M_RETURN && g_msg[0].call == rel);
  struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)g_msg[0].cut;
  CHECK(g_msg[0].cut_site == (uint8_t)ARTS_CUT_GRANT_RETURN);
  CHECK(g_msg[0].cut_due == 2u && g_msg[0].cut_pin == NULL &&
        g_msg[0].cut_source == NULL && !g_msg[0].cut_edge &&
        g_msg[0].cut_hand_back == (uint8_t)ARTS_CUT_HAND_BACK_NONE);
  CHECK(g_msg[0].wc == 0u && msg_standalones(0) == 1u);
  CHECK(wc() == 0u && refs(g_db->self_cb) == 1);
  g_watch[0] = c;
  if (answer_in) {
    CHECK(done(c) && live() == 0u);
    CHECK(q_count(CONT, 0) == 1 && q_call(CONT, 0, 0) == rel &&
          q_call(CLOSE, 0, 0) == rel);
    issue_sync(0, 0);
    CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  } else {
    CHECK(c == last_record(0, ARTS_CUT_GRANT_RETURN));
    CHECK(!done(c) && due(c) == 1u && live() == 1u);
    CHECK(refs(g_edt[0]->self_cb) == 3);
    issue_sync(0, 0);
    CHECK(g_op[0].stamp == 0u);
    int ans = hand_return_answer(c);
    CHECK(done(c) && live() == 0u);
    CHECK(q_count(CONT, 0) == 1 && q_call(CONT, 0, 0) == ans &&
          q_call(CLOSE, 0, 0) == ans);
    CHECK(g_op[0].stamp == 1u && g_op[0].call == ans && g_op[0].wc == 0u);
  }
  CHECK(riders() == 0u && standalones() == 1u && returns() == 1u);
  end_edt(0, false);
  finish();
}

/* Not the rank's last hold, and a publish: no record, no message, one fewer
 * hold and nothing. */
static void no_bytes_not_last(void) {
  begin("a block with no bytes: not the last hold, and a publish, open no "
        "record");
  make_block_sized(2u, 0u, false);
  release_by(0);
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == (OWN | 1u));
  publish_by(0);
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == (OWN | 1u));
  CHECK(returns() == 0u);
  /* The last hold's, on the home rank: the home keeps the right. */
  arts_global_rank_id = HOME;
  release_by(0);
  arts_global_rank_id = RELEASER;
  CHECK(g_nmsg == 0 && g_edt[0]->q == NULL && wc() == OWN);
  atomic_store_explicit(&g_db->cache.writer_count, 0u, memory_order_relaxed);
  end_edt(0, false);
  finish();
}

/* ---- releases that owe nothing; a publish; the other write halves ---- */

/* Two holds: the release takes no claim, its record owes nothing, and its
 * edge, after the acknowledgement, leaves one hold and sends nothing. */
static void owes_nothing(void) {
  begin("a release that is not the last hold owes nothing");
  make_block(2u, T_START);
  release_by(0);
  struct arts_cut_s *r = last_pub(0);
  g_watch[0] = r;
  expect_record(0, r, true, ARTS_CUT_HAND_BACK_NONE);
  riders_only(-1);
  STEPS("P");
  CHECK(wc() == (OWN | 2u));
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && wc() == (OWN | 1u) && g_nmsg == 2 && returns() == 0u);
  CHECK(q_count(CONT, 0) == 1 && q_count(CLOSE, 0) == 1);
  atomic_store_explicit(&g_db->cache.writer_count, 0u, memory_order_relaxed);
  complete_puts();
  end_edt(0, false);
  finish();
}

enum half {
  H_RELEASE,
  H_DOWNGRADE,
  H_PUBLISH,
  H_CREATED_RELEASE,
  H_CREATED_PUBLISH
};
/* The rank's last hold: a release, a downgrade's write release and a created
 * hold's release take the claim and carry the hand-back on their own
 * flight; a publish, of either hold, takes no claim, has no edge and leaves
 * the hold. */
static void half_at_last_hold(enum half h) {
  static const char *const name[] = {
      "a release at the last hold carries the hand-back",
      "a downgrade's write release at the last hold carries the hand-back",
      "a publish at the last hold takes no claim and has no edge",
      "a created hold's release at the last hold carries the hand-back",
      "a created hold's publish at the last hold takes no claim"};
  static void (*const f[])(struct arts_db_cache_s *, void *) = {
      arts_db_release_rw, downgrade_rw, arts_db_publish_rw, release_created,
      publish_created};
  begin(name[h]);
  make_block(1u, T_START);
  as_edt(0, f[h]);
  bool releasing = h != H_PUBLISH && h != H_CREATED_PUBLISH;
  struct arts_cut_s *r = last_pub(0);
  g_watch[0] = r;
  expect_record(0, r, releasing,
                releasing ? ARTS_CUT_HAND_BACK_CARRIED
                          : ARTS_CUT_HAND_BACK_NONE);
  STEPS(releasing ? "W" : "P");
  riders_only(releasing ? 1 : -1);
  CHECK(wc() == (releasing ? 0u : (OWN | 1u)) && version() == 2u);
  issue_sync(0, 0);
  hand_ack1(2u, T_ACK1, r);
  CHECK(done(r) && g_op[0].stamp == 1u && count_msg(M_RETURN) == 0);
  CHECK(wc() == (releasing ? 0u : (OWN | 1u)) && g_op[0].wc == wc());
  CHECK(riders() == (releasing ? 1u : 0u) && standalones() == 0u);
  if (!releasing) {
    atomic_store_explicit(&g_db->cache.writer_count, 0u, memory_order_relaxed);
  }
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- a release parked behind its EDT's publish ---- */

/* E publishes, keeping its hold (the rank's last), then releases: the
 * release parks behind the publish's record, and a synchronizing operation
 * behind it.  The publish's acknowledgement closes that record and runs the
 * parked release at its turn on the handler's call: it takes the claim,
 * opens its record in the entry it runs, finds the flight landed, claims it
 * and carries the hand-back on its commit leg under the refill; the
 * synchronizing operation stays parked until that flight's acknowledgement. */
static void parked_release_carries(void) {
  begin("a release parked behind its EDT's publish carries the hand-back at "
        "its turn");
  make_block(1u, T_START);
  publish_by(0);
  struct arts_cut_s *first = last_pub(0);
  expect_record(0, first, false, ARTS_CUT_HAND_BACK_NONE);
  g_watch[0] = first;
  issue_release(0);
  issue_sync(0, 0);
  CHECK(g_turn_runs == 0 && g_nmsg == 2 && live() == 3u && wc() == (OWN | 1u));
  int ack1 = hand_ack1(2u, T_ACK1, first);
  STEPS("PALDW");
  CHECK(g_turn_runs == 1 && g_turn_current == NULL && g_turn_call == ack1);
  struct arts_cut_s *second = (struct arts_cut_s *)g_msg[3].top;
  g_watch[1] = second;
  CHECK(second == &g_turn_entry->u.cut && second != first);
  CHECK(second->edge &&
        second->hand_back == (uint8_t)ARTS_CUT_HAND_BACK_CARRIED);
  CHECK(g_nmsg == 4 && g_msg[3].kind == M_COMMIT && g_msg[3].txid == T_ACK1 &&
        g_msg[3].version == 3u && g_msg[3].top_is_gate &&
        g_msg[3].call == ack1 && g_msg[3].wc == 0u);
  riders_only(3);
  CHECK(done(first) && !done(second) && g_op[0].stamp == 0u);
  int ack2 = hand_ack1(3u, T_ACK2, second);
  CHECK(done(second) && wc() == 0u && count_msg(M_RETURN) == 0);
  CHECK(g_op[0].stamp == 1u && g_op[0].call == ack2 && g_op[0].done[1] == 1u);
  CHECK(riders() == 1u && standalones() == 0u);
  CHECK(live() == 0u);
  complete_puts();
  end_edt(0, false);
  finish();
}

/* ---- the claim's guard ---- */

/* The claim takes the whole right in one CAS only off the block's home, with
 * bytes to publish, in a run of more than one rank, from the word that holds
 * the possession and one hold; on the home it takes nothing whatever it is
 * asked, and neither does a word with another hold. */
static void claim_guard(void) {
  begin("the claim takes the whole right only off the home, with a publish, "
        "at the last hold");
  make_block(1u, 0u);
  struct arts_db_cache_s *c = &g_db->cache;
  arts_global_rank_id = HOME;
  CHECK(!arts_db_grant_release_claim(c, true) && wc() == (OWN | 1u));
  arts_global_rank_id = RELEASER;
  CHECK(!arts_db_grant_release_claim(c, false) && wc() == (OWN | 1u));
  arts_global_rank_count = 1u;
  CHECK(!arts_db_grant_release_claim(c, true) && wc() == (OWN | 1u));
  arts_global_rank_count = 3u;
  atomic_store_explicit(&c->writer_count, OWN | 2u, memory_order_relaxed);
  CHECK(!arts_db_grant_release_claim(c, true) && wc() == (OWN | 2u));
  atomic_store_explicit(&c->writer_count, OWN | 1u, memory_order_relaxed);
  CHECK(arts_db_grant_release_claim(c, true) && wc() == 0u);
  CHECK(g_nmsg == 0 && returns() == 0u);
  end_edt(0, false);
  finish();
}

/* ---- the run's end ---- */

enum phase { PH_CTS, PH_ACK, PH_RETURN, PH_NO_BYTES };
/* A record the end cut in one phase, with an operation parked behind it:
 * the queue's sweep releases what the record still holds, once, and its
 * reference on the EDT, and runs nothing; the flight's own count, while a
 * flight is in the air, is the descriptor's sweep row. */
static void swept(enum phase ph) {
  static const char *const name[] = {
      "a carried hand-back's record whose CTS the end cut is swept",
      "a carried hand-back's record whose acknowledgement the end cut is "
      "swept",
      "a record whose standalone return's answer the end cut is swept",
      "a no-bytes record whose answer the end cut is swept"};
  begin(name[ph]);
  struct arts_cut_s *r = NULL;
  int e = 0;
  int64_t db_held = 0; /* the record's counts on the descriptor */
  int64_t buf_held = 0;
  bool flying = false;
  switch (ph) {
  case PH_CTS:
    make_block(1u, 0u);
    release_by(0);
    r = last_pub(0);
    db_held = 1;
    buf_held = 1;
    flying = true;
    break;
  case PH_ACK:
    make_block(1u, T_START);
    release_by(0);
    r = last_pub(0);
    db_held = 1;
    flying = true;
    break;
  case PH_RETURN:
    make_block(2u, T_START);
    make_edt(1);
    release_by(0);
    release_by(1);
    hand_ack1(2u, T_ACK1, last_pub(0));
    r = last_pub(1);
    hand_ack1(3u, T_ACK2, r);
    CHECK(count_msg(M_RETURN) == 1 && !done(r) && due(r) == 1u);
    e = 1;
    db_held = 1;
    break;
  case PH_NO_BYTES:
    make_block_sized(1u, 0u, false);
    release_by(0);
    r = last_record(0, ARTS_CUT_GRANT_RETURN);
    break;
  }
  g_watch[0] = r;
  issue_sync(e, 0);
  g_rank_end = true;
  int64_t db0 = refs(g_db->self_cb);
  int64_t edt0 = refs(g_edt[e]->self_cb);
  int64_t buf0 = g_buf != NULL ? refs(g_buf->cb) : 0;
  arts_edt_queue_sweep(g_edt[e]->q);
  CHECK(refs(g_db->self_cb) == db0 - db_held);
  CHECK(refs(g_edt[e]->self_cb) == edt0 - 1);
  if (g_buf != NULL) {
    CHECK(refs(g_buf->cb) == buf0 - buf_held);
  }
  CHECK(r->q.held.pin == NULL && r->q.held.source == NULL);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  CHECK(refs(g_db->self_cb) == db0 - db_held - (flying ? 1 : 0));
  CHECK(refs(g_db->self_cb) == 1);
  CHECK(g_op[0].stamp == 0u && !done(r));
  complete_puts();
  /* The run's end drops the EDTs' install and runnable-phase counts, the
   * flight's words go with the descriptor. */
  for (int i = 0; i < MAXEDT; i++) {
    if (g_edt[i] != NULL && g_edt_freed[i] == 0) {
      int64_t n = refs(g_edt[i]->self_cb);
      while (n-- > 0) {
        arts_shared_ptr_t h = g_edt[i]->self_cb;
        arts_shared_release(&h);
      }
      CHECK(g_edt_freed[i] == 1);
    }
  }
  atomic_store_explicit(&g_db->cache.pub_flight, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.pub_waiters.head, NULL,
                        memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.pub_parked, NULL, memory_order_relaxed);
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  CHECK(g_db_deleted == 1);
  if (g_buf != NULL) {
    h = g_buf->cb;
    arts_shared_release(&h);
    CHECK(g_buf_deleted == 1);
  }
  quarantine_flush();
  CHECK(g_live_allocs == g_allocs0);
  g_rank_end = false;
#ifdef ARTS_DEBUG_INJECTION
  arts_db_publish_step_hook = NULL;
#endif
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
  rider_credit_ack_after();
  rider_credit_ack_inside();
  rider_no_credit(0);
  rider_no_credit(1);
  rider_no_credit(2);
  rider_no_credit(3);
  joined_answer_after();
  joined_answer_inside();
  joined_answer_by_own_thread();
  edge_chains_after_relaunch();
#ifdef ARTS_DEBUG_INJECTION
  edge_chains_after_other_release();
  two_edts_one_ack_one_owing(true);
  two_edts_one_ack_one_owing(false);
#endif
  no_bytes_return(false);
  no_bytes_return(true);
  no_bytes_not_last();
  owes_nothing();
  half_at_last_hold(H_RELEASE);
  half_at_last_hold(H_DOWNGRADE);
  half_at_last_hold(H_PUBLISH);
  half_at_last_hold(H_CREATED_RELEASE);
  half_at_last_hold(H_CREATED_PUBLISH);
  parked_release_carries();
  claim_guard();
  swept(PH_CTS);
  swept(PH_ACK);
  swept(PH_RETURN);
  swept(PH_NO_BYTES);
  printf("PASS purge_handback_chain\n");
  return 0;
}
