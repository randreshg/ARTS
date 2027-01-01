/* SPDX-License-Identifier: Apache-2.0
 *
 * FLUSH's write-back as a cut in the releasing EDT's queue, each order of its
 * answers forced on one thread.  A write-back off the block's home opens one
 * record in the EDT's queue, takes for it a pin on the block's descriptor and
 * a reference on the buffer the PUT reads, and takes the rank's credit by
 * exchange; with a credit it PUTs, charges the ACK's unit and sends the
 * commit, without one it charges the CTS's unit and sends the announce, and
 * last it drops its own unit and returns.  A unit is charged before the
 * message that lets its answer exist leaves.  The unit that takes the
 * record's count to zero runs the phase's continuation, once: an answer's
 * handler, or the frame (or the CTS phase's continuation) whose own drop
 * finds its answer already taken.  The CTS phase's continuation learns the
 * line, charges the record again for the next phase, PUTs, charges the ACK's
 * unit, sends the commit and drops its own unit; a CTS with no credit ends
 * the run there.  The ACK phase's continuation stores the refilled credit and
 * drops the record's buffer reference and its pin; then the record closes and
 * the EDT's operations parked behind it run in program order on that thread,
 * and the record's reference on the EDT goes last.  Every PUT hands a count
 * of its own on the buffer it reads to its local completion, which the
 * fabric does not order against the home's ACK: the bytes stay until both the
 * record's count and the PUT's are gone.
 *
 * The arm's source, the queue's and the cut record's are compiled in; the
 * wire is stubbed.  A send is recorded where the wire sender would build it,
 * with the record's count at that moment, and an answer is built from the
 * message it answers and handed to the real handler, either after the call
 * that sent it returned or from inside the send, before the sender's next
 * step; a PUT's local completion is run by the test, once, before or after
 * the ACK.  A thread that hands an answer runs no EDT, as a progress thread.
 * Scenarios, by the order each forces:
 *   - credit held: the ACK after the frame's drop, with a synchronizing
 *     operation parked behind the record and the EDT's end; the ACK inside
 *     the commit's send, before the frame's drop; the PUT's completion after
 *     the ACK's continuation, with the caller's count on the buffer gone, and
 *     before the ACK;
 *   - no credit: the CTS after the frame's drop and the ACK after the chain's
 *     drop, with an operation parked before the CTS and one between the CTS
 *     and the ACK; the CTS inside the announce's send; the ACK inside the
 *     commit's send that the CTS phase's continuation makes; both answers
 *     inside their sends;
 *   - the EDT's own thread as the holder: between the first ACK's close and
 *     its claim the EDT issues a synchronizing operation, whose claim finds
 *     the baton free and runs the parked second write-back's frame at its
 *     turn, with the EDT current: the frame opens its record in the entry it
 *     runs, and nothing parked behind it runs before its ACK;
 *   - a second write-back of the block issued while the first's record is
 *     open: parked, its frame runs at its turn on the first ACK's thread and
 *     opens its record in the entry it runs, and its ACK, handed inside its
 *     commit's send, closes the record inside the holder's run, which retires
 *     it and runs the operation parked behind it on the same call;
 *   - a created hold's release: the slot empties at the call, and the
 *     record's count and the PUT's keep the bytes the PUT reads; a created
 *     hold's publish: the slot keeps them;
 *   - a record whose answer the run's end cut, swept: its held counts and its
 *     reference on the EDT go;
 *   - a CTS with no credit, after the frame's drop and inside the announce's
 *     send: in a forked child that must end through arts_exit with status 1
 *     after the plane's own line, on the call that ran the continuation;
 *   - a write-back issued by no EDT (no current EDT, no turn) and by a GPU
 *     EDT: each in a forked child that must end the same way with the
 *     queue's own line.
 * Every scenario ends with nothing the runtime allocated left.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#include "coherence/cut.c"
#include "coherence/flush/flush.c"
/* The queue's decision points call the scenario's hook when it set one, and
 * the rank's end begins only where a scenario says. */
static bool g_rank_end;
static void (*g_step_hook)(int step);
#define ARTS_EDT_QUEUE_STEP(q, step)                                           \
  ((void)(q), g_step_hook != NULL ? g_step_hook((int)(step)) : (void)0)
#define ARTS_EDT_QUEUE_RANK_END() (g_rank_end)
#include "edt_queue.c"
#include "utils/shared.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define HOME 0u
#define RELEASER 1u
#define SIZE 64u
#define GUID_X arts_db_name_make(HOME, 1u, 0x81u)
#define LINE_ADDR 0x5100000ull
#define LINE_KEY 0x77ull
#define CTS_ADDR 0x5200000ull
#define CTS_KEY 0x78ull
/* The credits the home mints: the one a scenario starts with, the CTS's, and
 * the refills its ACKs carry; each distinct, as the home's counter makes
 * them. */
#define T_START 11u
#define T_CTS 21u
#define T_ACK1 31u
#define T_ACK2 41u

unsigned int arts_global_rank_id = RELEASER;
unsigned int arts_global_rank_count = 2u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"

static const char *g_scenario = "setup";

static _Noreturn void fail_at(const char *what, int line) {
  printf("FAIL flush_write_back_chain: %s: %s (line %d)\n", g_scenario, what,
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
  printf("FAIL flush_write_back_chain: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

/* The runtime's allocations not yet freed. */
static long g_live_allocs;
void *arts_malloc(size_t n) {
  g_live_allocs++;
  return malloc(n);
}
void *arts_calloc(size_t n, size_t s) {
  g_live_allocs++;
  return calloc(n, s);
}
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a, n * s) != 0) {
    abort();
  }
  memset(p, 0, n * s);
  g_live_allocs++;
  return p;
}
void arts_free(void *p) {
  g_live_allocs -= (p != NULL);
  free(p);
}

unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}

/* A created hold's slot, as the cache keeps it. */
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }

/* Everything a write-back never reaches. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL flush_write_back_chain: %s: %s reached\n", g_scenario,        \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
/* The arm's part of a moving EDT is driven by no case here. */
#ifdef ARTS_DEBUG_INJECTION
void (*arts_move_step_hook)(unsigned int step, arts_guid_t object,
                            uint64_t value) = NULL;
#endif
UNREACHED(struct arts_db_buffer_s *arts_move_landing_draw(
    uint64_t size, struct arts_msg_move_landing_s *out))
UNREACHED(
    arts_shared_ptr_t arts_db_buf_landing_own(struct arts_db_buffer_s *landing))
UNREACHED(void arts_move_tell_home(struct arts_move_in_s *in))
UNREACHED(void arts_move_answer(unsigned int rank, arts_guid_t db_guid,
                                uint64_t in,
                                const struct arts_msg_move_landing_s *credit))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install(
    struct arts_db_cache_s *c, uint64_t v, const void *d, uint64_t s))
UNREACHED(arts_shared_ptr_t arts_db_buf_detached(uint64_t size,
                                                 struct arts_db_buffer_s **out))
UNREACHED(bool arts_db_buf_ensure(struct arts_db_cache_s *cache,
                                  uint64_t db_size))
UNREACHED(uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *c))
UNREACHED(uint64_t arts_net_rdzv_txid_next(void))
UNREACHED(bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                                   uint64_t *k))
UNREACHED(void arts_net_rdzv_expect(uint64_t txid, uint64_t len,
                                    void (*on_data)(void *),
                                    void (*on_discard)(void *), void *arg))
#ifdef ARTS_DEBUG_INJECTION
UNREACHED(bool arts_net_send_held_read(int rank, const char *message,
                                       unsigned int length))
#endif
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t k))
UNREACHED(void arts_db_resolve_slot(struct arts_edt_s *edt, unsigned int slot,
                                    arts_shared_ptr_t buf_h))
UNREACHED(void arts_db_acquire_resolved(struct arts_edt_s *edt,
                                        unsigned int slot))
UNREACHED(void *arts_db_acquire_local(struct arts_db_cache_s *cache))
UNREACHED(void arts_db_destroy_round_init(struct arts_db_s *db))
UNREACHED(bool arts_db_destroy_begin(struct arts_db_s *db, uint32_t units))
UNREACHED(bool arts_db_destroy_retire(struct arts_db_s *db))
UNREACHED(uint64_t arts_db_destroy_charge(struct arts_db_s *db))
UNREACHED(void arts_db_destroy_finish(struct arts_db_s *db))
UNREACHED(void arts_send_db_cache_destroy(unsigned int sharer_rank,
                                          arts_guid_t db_guid,
                                          uint64_t home_token))
UNREACHED(void arts_db_retired_home_clear(struct arts_db_s *db))
#ifndef NDEBUG
UNREACHED(void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot))
#endif
#ifdef ARTS_DEBUG_WAKE_GUID
UNREACHED(void arts_dep_waiter_check(const struct arts_edt_s *edt,
                                     arts_guid_t edt_guid, unsigned int slot))
#endif
#if ARTS_DB_CENSUS
ARTS_THREAD_LOCAL uint8_t arts_db_census_serve;
#endif

/* A PUT's local completion: drops the count the PUT took on its source. */
void arts_db_buf_ref_release_cb(void *arg) {
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}

/* ---- the block, its buffer and the releasing EDT ---- */

static struct arts_db_s *g_db;
static int g_db_deleted;
static struct arts_db_buffer_s *g_buf;
static int g_buf_deleted;
static struct arts_edt_s *g_edt;
static int g_edt_freed;

static void db_deleter(void *p) {
  CHECK(p == g_db);
  g_db_deleted++;
  arts_db_cache_destructor(&g_db->cache);
  free(p);
}

static void buf_deleter(void *p) {
  CHECK(p == g_buf);
  g_buf_deleted++;
  free(p);
}

/* The EDT and, with it, its queue block, chunks and records, at its last
 * count. */
static void edt_deleter(void *p) {
  CHECK(p == g_edt);
  g_edt_freed++;
  arts_edt_queue_free(g_edt->q);
  free(p);
}

static int64_t refs(arts_shared_ptr_t h) { return arts_shared_debug_refs(h); }
static uint64_t credit(void) {
  return atomic_load_explicit(&g_db->cache.flush_txid, memory_order_relaxed);
}

/* The test's own counts stand for those a run holds: on the descriptor, its
 * install's; on the buffer, the hold's; on the EDT, its install's and the
 * runnable phase's.  The block is held on this rank, which is not its home. */
static void make_block(arts_db_init_kind_t kind, uint64_t start_credit) {
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->db_type = ARTS_DB;
  arts_db_cache_init(&g_db->cache, GUID_X, SIZE, kind, RELEASER);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  g_db_deleted = 0;
  size_t bz = (sizeof(struct arts_db_buffer_s) + SIZE + 63u) & ~(size_t)63u;
  g_buf = (struct arts_db_buffer_s *)aligned_alloc(64, bz);
  memset(g_buf, 0, bz);
  for (unsigned int i = 0; i < SIZE; i++) {
    g_buf->data[i] = (char)(0xA0u + i);
  }
  g_buf->cb = arts_shared_make(g_buf, buf_deleter);
  g_buf_deleted = 0;
  atomic_store_explicit(&g_db->cache.home_line_addr, (uint64_t)LINE_ADDR,
                        memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.home_line_rkey, (uint64_t)LINE_KEY,
                        memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.flush_txid, start_credit,
                        memory_order_relaxed);
  g_edt = (struct arts_edt_s *)calloc(1, sizeof(*g_edt));
  g_edt->edt_type = ARTS_EDT_CPU;
  g_edt->self_cb = arts_shared_make(g_edt, edt_deleter);
  (void)arts_shared_copy(g_edt->self_cb); /* the runnable phase's */
  g_edt_freed = 0;
}

/* ---- the wire ---- */

enum msg_kind { M_PUT = 1, M_ANNOUNCE, M_COMMIT };
#define MAXMSG 16
static struct {
  enum msg_kind kind;
  uint64_t txid;
  uint64_t addr;
  uint64_t key;
  uint64_t cut;
  uint32_t due; /* the record's count when the message left */
  int64_t src_refs;
} g_msg[MAXMSG];
static int g_nmsg;
/* The record the scenario watches: the one its first send names. */
static struct arts_cut_s *g_cut;

/* An answer handed to its handler from inside the send of the message it
 * answers, before the sender's next step; NULL: the answer comes later. */
static void (*g_inside_announce)(void);
static void (*g_inside_commit)(void);

static void record(enum msg_kind k, uint64_t txid, uint64_t addr,
                   uint64_t key, uint64_t cut, int64_t src_refs) {
  CHECK(g_nmsg < MAXMSG);
  struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)cut;
  g_msg[g_nmsg].kind = k;
  g_msg[g_nmsg].txid = txid;
  g_msg[g_nmsg].addr = addr;
  g_msg[g_nmsg].key = key;
  g_msg[g_nmsg].cut = cut;
  g_msg[g_nmsg].due =
      c != NULL ? atomic_load_explicit(&c->due, memory_order_relaxed) : 0u;
  g_msg[g_nmsg].src_refs = src_refs;
  g_nmsg++;
}

/* The PUTs' local completions, each run by the test once: until it runs,
 * the provider may still read the PUT's source. */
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

/* The PUT reads the hold's bytes, which the record keeps beside the hold,
 * and hands a count of its own on their buffer to its local completion. */
void arts_net_put_payload(int r, uint64_t addr, uint64_t key, uint64_t txid,
                          const void *src, uint64_t len, void (*cb)(void *),
                          void *arg) {
  CHECK(r == (int)HOME && len == SIZE);
  struct arts_db_buffer_s *b =
      arts_db_buf_from_data((void *)(uintptr_t)src);
  CHECK(b == g_buf);
  CHECK(memcmp(src, g_buf->data, SIZE) == 0);
  CHECK(cb == arts_db_buf_ref_release_cb && arg == (void *)g_buf->cb);
  CHECK(g_nput < MAXPUT);
  g_put[g_nput].cb = cb;
  g_put[g_nput].arg = arg;
  g_put[g_nput].ran = false;
  g_nput++;
  record(M_PUT, txid, addr, key, 0u, refs(g_buf->cb));
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  (void)length;
  CHECK(rank == (int)HOME);
  struct arts_msg_header_s *h = (struct arts_msg_header_s *)message;
  if (h->message_type == MSG_DB_FLUSH_ANNOUNCE) {
    struct arts_msg_flush_announce_packet_s *p =
        (struct arts_msg_flush_announce_packet_s *)message;
    CHECK(p->db_guid == GUID_X && p->header.rank == RELEASER);
    record(M_ANNOUNCE, 0u, 0u, 0u, p->cut, 0);
    if (g_cut == NULL) {
      g_cut = (struct arts_cut_s *)(uintptr_t)p->cut;
    }
    if (g_inside_announce != NULL) {
      void (*answer)(void) = g_inside_announce;
      g_inside_announce = NULL;
      answer();
    }
    return;
  }
  if (h->message_type == MSG_DB_FLUSH_COMMIT) {
    struct arts_msg_flush_commit_packet_s *p =
        (struct arts_msg_flush_commit_packet_s *)message;
    CHECK(p->db_guid == GUID_X && p->header.rank == RELEASER);
    record(M_COMMIT, p->txid, 0u, 0u, p->cut, 0);
    if (g_cut == NULL) {
      g_cut = (struct arts_cut_s *)(uintptr_t)p->cut;
    }
    if (g_inside_commit != NULL) {
      void (*answer)(void) = g_inside_commit;
      g_inside_commit = NULL;
      answer();
    }
    return;
  }
  fail_at("a message a write-back never sends", __LINE__);
}

/* The home's answers, on a thread that runs no EDT.  A holder that ran a
 * frame at its turn has given the turn back when the handler returns, so the
 * thread's next frame opens its record where the thread's own state says. */
static void hand_cts(struct arts_cut_s *cut, uint64_t txid) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  arts_current_edt = NULL;
  struct arts_db_flush_cts_args_s a = {.cut = (uint64_t)(uintptr_t)cut,
                                       .line_addr = CTS_ADDR,
                                       .line_rkey = CTS_KEY,
                                       .txid = txid};
  arts_handler_db_flush_cts(&a);
  CHECK(tl_turn == turn);
  arts_current_edt = self;
}
static void hand_ack(struct arts_cut_s *cut, uint64_t next) {
  struct arts_edt_s *self = arts_current_edt;
  struct arts_edt_queue_entry_s *turn = tl_turn;
  arts_current_edt = NULL;
  struct arts_db_flush_ack_args_s a = {.cut = (uint64_t)(uintptr_t)cut,
                                       .next_txid = next};
  arts_handler_db_flush_ack(&a);
  CHECK(tl_turn == turn);
  arts_current_edt = self;
}
/* The commit names the record its ACK answers; the last commit sent is the
 * one an inside answer answers. */
static struct arts_cut_s *last_cut(enum msg_kind k) {
  for (int i = g_nmsg; i-- > 0;) {
    if (g_msg[i].kind == k) {
      return (struct arts_cut_s *)(uintptr_t)g_msg[i].cut;
    }
  }
  fail_at("no such message was sent", __LINE__);
}
static void cts_now(void) { hand_cts(last_cut(M_ANNOUNCE), T_CTS); }
static void ack1_now(void) { hand_ack(last_cut(M_COMMIT), T_ACK1); }
static void cts_zero_now(void) { hand_cts(last_cut(M_ANNOUNCE), 0u); }
static void ack2_now(void) { hand_ack(last_cut(M_COMMIT), T_ACK2); }

/* ---- the EDT's operations ---- */

/* An operation the EDT issues after a write-back.  At its run it records its
 * order and on which thread role it ran, and the state the ACK phase's
 * continuation leaves, which every synchronizing operation and every
 * operation on the block must find. */
#define MAXOPS 8
static struct {
  unsigned int stamp;
  bool at_call;
  bool record_done;
  uint64_t credit;
  int64_t buf_refs;
  int64_t db_refs;
} g_op[MAXOPS];
static unsigned int g_stamp;
static struct arts_cut_s *g_watch;

static void op_run(struct arts_edt_queue_entry_s *turn, void *args) {
  int id;
  memcpy(&id, args, sizeof(id));
  CHECK(id >= 0 && id < MAXOPS && g_op[id].stamp == 0u);
  g_op[id].stamp = ++g_stamp;
  g_op[id].at_call = turn == NULL;
  g_op[id].record_done =
      g_watch != NULL &&
      atomic_load_explicit(&g_watch->done, memory_order_relaxed) == 1u;
  g_op[id].credit = credit();
  g_op[id].buf_refs = refs(g_buf->cb) - puts_pending();
  g_op[id].db_refs = refs(g_db->self_cb);
}

/* A synchronizing operation of the EDT (a satisfy, say), by the admission's
 * own entry. */
static void issue_sync(int id) {
  CHECK(arts_current_edt == g_edt);
  arts_edt_queue_issue(g_edt->q, ARTS_EDT_QUEUE_SYNC_OP, (arts_guid_t)0x4001u,
                       op_run, &id, sizeof(id));
}

/* The hold's write release, as a dependence's slot releases it, at the
 * call. */
static void release_dep(void) {
  CHECK(arts_current_edt == g_edt && tl_turn == NULL);
  arts_db_release_rw(&g_db->cache, g_buf->data);
  CHECK(tl_turn == NULL);
}

/* A second write release of the block, which the admission parks while an
 * entry naming the block is live: its frame runs at its turn, on whichever
 * thread holds the EDT's queue. */
static int g_turn_runs;
static struct arts_edt_queue_entry_s *g_turn_entry;
static struct arts_edt_s *g_turn_current;
static void release_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)args;
  g_turn_runs++;
  g_turn_entry = turn;
  g_turn_current = arts_current_edt;
  arts_db_release_rw(&g_db->cache, g_buf->data);
}

/* ---- per-scenario frame ---- */

static long g_allocs0;
static uint64_t g_live0;
/* The test holds a count on the buffer, standing for the hold's, until a
 * scenario lets it go as the slot's release does after the frame returns. */
static bool g_buf_owned;

static void begin(const char *name) {
  g_scenario = name;
  g_nmsg = 0;
  g_cut = NULL;
  g_watch = NULL;
  g_inside_announce = NULL;
  g_inside_commit = NULL;
  g_stamp = 0u;
  memset(g_op, 0, sizeof(g_op));
  g_turn_runs = 0;
  g_turn_entry = NULL;
  g_turn_current = NULL;
  g_rank_end = false;
  g_nput = 0;
  g_step_hook = NULL;
  g_buf_owned = true;
  g_allocs0 = g_live_allocs;
#ifdef ARTS_DEBUG_TEARDOWN
  g_live0 = arts_edt_queue_entries_live();
#endif
}

/* The entries linked and not retired since the scenario began. */
static uint64_t live(void) {
#ifdef ARTS_DEBUG_TEARDOWN
  return arts_edt_queue_entries_live() - g_live0;
#else
  struct arts_edt_queue_s *q = g_edt->q;
  return q == NULL ? 0u
                   : q->appended -
                         atomic_load_explicit(&q->retired, memory_order_relaxed);
#endif
}

static uint32_t due(void) {
  return atomic_load_explicit(&g_cut->due, memory_order_relaxed);
}
static bool done(void) {
  return atomic_load_explicit(&g_cut->done, memory_order_relaxed) == 1u;
}

/* While the record is open it holds one count on each of the descriptor, the
 * buffer and the EDT beyond the test's own; once its last continuation ran,
 * none.  Each PUT whose local completion has not run holds one more on the
 * buffer. */
static void expect_held(bool open) {
  CHECK(refs(g_db->self_cb) == (open ? 2 : 1));
  CHECK(refs(g_buf->cb) == (open ? 2 : 1) + puts_pending());
  CHECK(refs(g_edt->self_cb) == (open ? 3 : 2));
  CHECK(g_db_deleted == 0 && g_buf_deleted == 0 && g_edt_freed == 0);
}

/* The record lies in the EDT's queue: the entry the queue links, the only
 * one at the call, naming the block. */
static void expect_record_entry(void) {
  CHECK(g_cut != NULL);
  struct arts_edt_queue_entry_s *e = entry_of(g_cut);
  CHECK(e->q == g_edt->q && e->obj == GUID_X);
}

/* The EDT ends: its producer's END claim, then the count its install held. */
static void end_edt(void) {
  arts_current_edt = g_edt;
  if (arts_edt_queue_end(g_edt->q)) {
    arts_shared_ptr_t r = g_edt->self_cb;
    arts_shared_release(&r);
  }
  arts_current_edt = NULL;
}

/* The EDT ended (its FINAL put-down dropped the runnable phase's count):
 * the counts the test holds are the last. */
static void finish(void) {
  CHECK(live() == 0u);
  CHECK(puts_pending() == 0);
  arts_shared_ptr_t h = g_edt->self_cb;
  arts_shared_release(&h);
  CHECK(g_edt_freed == 1);
  h = g_db->self_cb;
  arts_shared_release(&h);
  CHECK(g_db_deleted == 1);
  if (g_buf_owned) {
    CHECK(g_buf_deleted == 0);
    h = g_buf->cb;
    arts_shared_release(&h);
  }
  CHECK(g_buf_deleted == 1);
  CHECK(g_live_allocs == g_allocs0);
  printf("ok   %s\n", g_scenario);
}

/* ---- scenarios: a credit held, one phase ---- */

/* The frame PUTs, charges the ACK's unit and sends the commit, then drops its
 * own unit and returns with the record open.  A synchronizing operation
 * issued after it parks, and so does the EDT's end.  The ACK, handled after,
 * takes the last unit: its continuation stores the refill, drops the
 * record's counts and closes the record, and the parked operation and the
 * end run on that call, in program order, after it. */
static void credit_ack_after(void) {
  begin("credit held; the ACK after the frame's drop");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  CHECK(g_nmsg == 2 && g_msg[0].kind == M_PUT && g_msg[1].kind == M_COMMIT);
  CHECK(g_msg[0].txid == T_START && g_msg[0].addr == LINE_ADDR &&
        g_msg[0].key == LINE_KEY && g_msg[0].src_refs == 3);
  CHECK(g_msg[1].txid == T_START && g_msg[1].due == 2u);
  expect_record_entry();
  g_watch = g_cut;
  CHECK(due() == 1u && !done());
  CHECK(credit() == 0u);
  expect_held(true);
  CHECK(live() == 1u);
  issue_sync(0);
  CHECK(g_op[0].stamp == 0u && live() == 2u);
  arts_current_edt = NULL;
  end_edt();
  CHECK(g_edt_freed == 0 && live() == 2u);
  hand_ack(g_cut, T_ACK1);
  CHECK(g_nmsg == 2);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].record_done);
  CHECK(g_op[0].credit == T_ACK1);
  CHECK(g_op[0].buf_refs == 1 && g_op[0].db_refs == 1);
  CHECK(credit() == T_ACK1);
  CHECK(due() == 0u && done());
  /* The END claim passed the runnable phase's count to the queue, whose
   * FINAL put-down on this call dropped it. */
  CHECK(refs(g_edt->self_cb) == 1 && g_edt_freed == 0);
  uint64_t qw = atomic_load_explicit(&g_edt->q->qw, memory_order_relaxed);
  CHECK(qw == (ARTS_EDT_QUEUE_FINAL | ARTS_EDT_QUEUE_END));
  /* The PUT's local completion, after the ACK's continuation: its count is
   * the one beside the test's, and the bytes are intact until it runs. */
  CHECK(g_nput == 1 && puts_pending() == 1);
  CHECK(refs(g_db->self_cb) == 1 && refs(g_buf->cb) == 2);
  complete_put(0);
  CHECK(refs(g_buf->cb) == 1);
  finish();
}

/* The caller lets its count on the buffer go once the release returned, as a
 * slot's release does: the record's and the PUT's counts keep the bytes.  The
 * ACK's continuation drops the record's; the buffer stays, its bytes intact,
 * until the PUT's local completion, which comes after it. */
static void put_done_after_ack(void) {
  begin("credit held; the PUT's completion after the ACK's continuation, "
        "the caller's count gone");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  CHECK(g_nmsg == 2 && g_nput == 1 && g_msg[0].src_refs == 3);
  arts_shared_ptr_t h = g_buf->cb;
  arts_shared_release(&h);
  g_buf_owned = false;
  CHECK(refs(g_buf->cb) == 2 && g_buf_deleted == 0);
  arts_current_edt = NULL;
  hand_ack(g_cut, T_ACK1);
  CHECK(done() && credit() == T_ACK1);
  CHECK(g_buf_deleted == 0 && refs(g_buf->cb) == 1);
  for (unsigned int i = 0; i < SIZE; i++) {
    CHECK(g_buf->data[i] == (char)(0xA0u + i));
  }
  complete_put(0);
  CHECK(g_buf_deleted == 1);
  end_edt();
  finish();
}

/* The PUT's local completion before the ACK: the record's count keeps the
 * bytes until the ACK's continuation, which lets them go. */
static void put_done_before_ack(void) {
  begin("credit held; the PUT's completion before the ACK, the caller's "
        "count gone");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  CHECK(g_nmsg == 2 && g_nput == 1);
  arts_shared_ptr_t h = g_buf->cb;
  arts_shared_release(&h);
  g_buf_owned = false;
  complete_put(0);
  CHECK(g_buf_deleted == 0 && refs(g_buf->cb) == 1);
  CHECK(due() == 1u && !done());
  arts_current_edt = NULL;
  hand_ack(g_cut, T_ACK1);
  CHECK(done() && credit() == T_ACK1);
  CHECK(g_buf_deleted == 1);
  end_edt();
  finish();
}

/* The ACK is handled inside the commit's send, before the frame's drop: its
 * unit leaves the frame's, so nothing runs there, and the frame's drop runs
 * the continuation on the release's own call.  The record is closed and
 * retired when the release returns, and an operation issued after it runs at
 * its call. */
static void credit_ack_inside(void) {
  begin("credit held; the ACK inside the commit's send");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  g_inside_commit = ack1_now;
  release_dep();
  CHECK(g_nmsg == 2 && g_msg[0].kind == M_PUT && g_msg[1].kind == M_COMMIT);
  CHECK(g_msg[1].due == 2u);
  expect_record_entry();
  CHECK(due() == 0u && done());
  CHECK(credit() == T_ACK1);
  expect_held(false);
  CHECK(live() == 0u);
  g_watch = g_cut;
  issue_sync(0);
  CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  arts_current_edt = NULL;
  complete_puts();
  end_edt();
  finish();
}

/* ---- scenarios: no credit, the CTS phase chained to the ACK phase ---- */

/* The frame charges the CTS's unit, sends the announce and returns with the
 * record open; nothing is PUT.  An operation parked before the CTS and one
 * issued between the CTS and the ACK both wait: the record stays live across
 * its phases.  The CTS, handled after the frame's drop, takes the last unit:
 * its continuation learns the line, charges the record again, PUTs under the
 * CTS's credit, charges the ACK's unit and sends the commit, and its own drop
 * leaves the ACK's unit, so the record stays open and the CTS's credit is
 * not this rank's next one.  The ACK, handled after that drop, closes the
 * record: both operations then run on its call, in order. */
static void cts_after_ack_after(void) {
  begin("no credit; the CTS after the frame's drop, the ACK after the "
        "chain's");
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  release_dep();
  CHECK(g_nmsg == 1 && g_msg[0].kind == M_ANNOUNCE && g_msg[0].due == 2u);
  expect_record_entry();
  g_watch = g_cut;
  CHECK(due() == 1u && !done());
  expect_held(true);
  issue_sync(0);
  CHECK(g_op[0].stamp == 0u && live() == 2u);
  arts_current_edt = NULL;
  hand_cts(g_cut, T_CTS);
  CHECK(g_nmsg == 3 && g_msg[1].kind == M_PUT && g_msg[2].kind == M_COMMIT);
  CHECK(g_msg[1].txid == T_CTS && g_msg[1].addr == CTS_ADDR &&
        g_msg[1].key == CTS_KEY && g_msg[1].src_refs == 3);
  CHECK(g_msg[2].txid == T_CTS && g_msg[2].due == 2u &&
        g_msg[2].cut == (uint64_t)(uintptr_t)g_cut);
  CHECK(atomic_load_explicit(&g_db->cache.home_line_addr,
                             memory_order_relaxed) == CTS_ADDR &&
        atomic_load_explicit(&g_db->cache.home_line_rkey,
                             memory_order_relaxed) == CTS_KEY);
  CHECK(due() == 1u && !done());
  CHECK(credit() == 0u);
  expect_held(true);
  CHECK(g_op[0].stamp == 0u);
  arts_current_edt = g_edt;
  issue_sync(1);
  CHECK(g_op[1].stamp == 0u && live() == 3u);
  arts_current_edt = NULL;
  hand_ack(g_cut, T_ACK1);
  CHECK(g_nmsg == 3);
  CHECK(due() == 0u && done() && credit() == T_ACK1);
  expect_held(false);
  CHECK(g_op[0].stamp == 1u && g_op[1].stamp == 2u);
  for (int i = 0; i < 2; i++) {
    CHECK(!g_op[i].at_call && g_op[i].record_done &&
          g_op[i].credit == T_ACK1 && g_op[i].buf_refs == 1 &&
          g_op[i].db_refs == 1);
  }
  CHECK(live() == 0u);
  /* One PUT, the CTS phase's, whose local completion runs last. */
  CHECK(g_nput == 1);
  complete_puts();
  end_edt();
  finish();
}

/* The CTS is handled inside the announce's send: its unit leaves the
 * frame's, and the frame's drop runs the CTS phase's continuation on the
 * release's call, which PUTs and sends the commit; the record stays open
 * until the ACK, handled after. */
static void cts_inside_ack_after(void) {
  begin("no credit; the CTS inside the announce's send, the ACK after");
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  g_inside_announce = cts_now;
  release_dep();
  CHECK(g_nmsg == 3 && g_msg[0].kind == M_ANNOUNCE && g_msg[0].due == 2u &&
        g_msg[1].kind == M_PUT && g_msg[2].kind == M_COMMIT);
  CHECK(g_msg[1].txid == T_CTS && g_msg[2].txid == T_CTS &&
        g_msg[2].due == 2u);
  expect_record_entry();
  g_watch = g_cut;
  CHECK(due() == 1u && !done() && credit() == 0u);
  expect_held(true);
  issue_sync(0);
  CHECK(g_op[0].stamp == 0u);
  arts_current_edt = NULL;
  hand_ack(g_cut, T_ACK1);
  CHECK(done() && credit() == T_ACK1);
  expect_held(false);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].record_done &&
        g_op[0].credit == T_ACK1);
  /* One PUT, the CTS phase's, whose local completion runs last. */
  CHECK(g_nput == 1);
  complete_puts();
  end_edt();
  finish();
}

/* The CTS is handled after the frame's drop, and the ACK inside the commit's
 * send its continuation makes: the ACK's unit leaves the chain's, whose drop
 * then runs the ACK phase's continuation on the CTS's call, and the parked
 * operation runs there. */
static void cts_after_ack_inside(void) {
  begin("no credit; the CTS after the frame's drop, the ACK inside the "
        "commit's send");
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  release_dep();
  expect_record_entry();
  g_watch = g_cut;
  CHECK(g_nmsg == 1 && due() == 1u);
  issue_sync(0);
  arts_current_edt = NULL;
  g_inside_commit = ack1_now;
  hand_cts(g_cut, T_CTS);
  CHECK(g_nmsg == 3 && g_msg[1].kind == M_PUT && g_msg[2].kind == M_COMMIT &&
        g_msg[2].due == 2u);
  CHECK(due() == 0u && done() && credit() == T_ACK1);
  expect_held(false);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].record_done &&
        g_op[0].credit == T_ACK1 && g_op[0].buf_refs == 1);
  CHECK(live() == 0u);
  /* One PUT, the CTS phase's, whose local completion runs last. */
  CHECK(g_nput == 1);
  complete_puts();
  end_edt();
  finish();
}

/* Both answers inside their sends: the frame's drop runs the CTS phase's
 * continuation, whose drop runs the ACK phase's, all on the release's call;
 * the record is closed when it returns. */
static void both_inside(void) {
  begin("no credit; both answers inside their sends");
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  g_inside_announce = cts_now;
  g_inside_commit = ack1_now;
  release_dep();
  CHECK(g_nmsg == 3 && g_msg[0].kind == M_ANNOUNCE && g_msg[0].due == 2u &&
        g_msg[1].kind == M_PUT && g_msg[2].kind == M_COMMIT &&
        g_msg[2].due == 2u);
  expect_record_entry();
  CHECK(due() == 0u && done() && credit() == T_ACK1);
  expect_held(false);
  CHECK(live() == 0u);
  g_watch = g_cut;
  issue_sync(0);
  CHECK(g_op[0].stamp == 1u && g_op[0].at_call);
  arts_current_edt = NULL;
  /* One PUT, the CTS phase's, whose local completion runs last. */
  CHECK(g_nput == 1);
  complete_puts();
  end_edt();
  finish();
}

/* ---- a write-back at its turn ---- */

/* The EDT's own thread as the holder: at the first ACK's continuation, after
 * the record's close and before its claim, the EDT issues a synchronizing
 * operation; its claim finds the baton free, so the EDT's own thread advances,
 * retires the closed record and runs the parked write-back's frame at its
 * turn, with the EDT current. */
static bool g_hold_armed;
static int g_hold_fired;
static void producer_claims_first(int step) {
  if (!g_hold_armed || step != ARTS_EDT_QUEUE_STEP_C2_CLAIM) {
    return;
  }
  g_hold_armed = false;
  g_hold_fired++;
  CHECK(done());
  struct arts_edt_s *was = arts_current_edt;
  arts_current_edt = g_edt;
  issue_sync(1);
  arts_current_edt = was;
}

/* A write-back parked behind the block's first record runs at its turn on the
 * EDT's own thread, which holds the queue: its frame opens its record in the
 * entry it runs, appending nothing, and the synchronizing operations parked
 * before it and issued by that thread wait for its ACK, then run in program
 * order on the ACK's call. */
static void producer_holds_turn(void) {
  begin("the EDT's own thread holds the queue and runs the parked write-back "
        "at its turn");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  expect_record_entry();
  struct arts_cut_s *first = g_cut;
  int dummy = 0;
  arts_edt_queue_issue(g_edt->q, ARTS_EDT_QUEUE_DATA_OP, GUID_X, release_run,
                       &dummy, sizeof(dummy));
  issue_sync(0);
  CHECK(g_turn_runs == 0 && g_nmsg == 2 && live() == 3u);
  uint64_t appended = g_edt->q->appended;
  arts_current_edt = NULL;
  g_hold_armed = true;
  g_hold_fired = 0;
  g_step_hook = producer_claims_first;
  hand_ack(first, T_ACK1);
  g_step_hook = NULL;
  CHECK(g_hold_fired == 1 && g_turn_runs == 1 && g_turn_current == g_edt);
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == T_ACK1 && g_msg[3].txid == T_ACK1 &&
        g_msg[3].due == 2u);
  struct arts_cut_s *second = (struct arts_cut_s *)(uintptr_t)g_msg[3].cut;
  CHECK(second == &g_turn_entry->u.cut && second != first);
  CHECK(atomic_load_explicit(&g_turn_entry->stage, memory_order_relaxed) ==
        ARTS_EDT_QUEUE_CUT);
  CHECK(g_edt->q->appended == appended + 1u);
  CHECK(g_op[0].stamp == 0u && g_op[1].stamp == 0u);
  CHECK(live() == 3u && credit() == 0u);
  expect_held(true);
  g_watch = second;
  hand_ack(second, T_ACK2);
  CHECK(credit() == T_ACK2);
  expect_held(false);
  CHECK(g_op[0].stamp == 1u && g_op[1].stamp == 2u);
  for (int k = 0; k < 2; k++) {
    CHECK(!g_op[k].at_call && g_op[k].record_done &&
          g_op[k].credit == T_ACK2 && g_op[k].buf_refs == 1 &&
          g_op[k].db_refs == 1);
  }
  CHECK(live() == 0u && g_nput == 2);
  complete_puts();
  end_edt();
  finish();
}

/* The second record's ACK, handed inside its commit's send, with the record
 * watched. */
static void ack2_watched_now(void) {
  g_watch = last_cut(M_COMMIT);
  hand_ack(g_watch, T_ACK2);
}

/* A second write release of the block, issued while the first's record is
 * open, parks; nothing of it leaves.  The first's ACK closes that record, and
 * its thread runs the parked release at its turn: the frame opens its record
 * in the entry it runs, adding no entry, and sends under the refill the first
 * ACK stored.  That record's ACK comes inside its commit's send: the frame's
 * drop runs the ACK phase's continuation inside the holder's run, whose claim
 * meets the holder's own baton, so the holder's own loop retires the record
 * when the frame returns and runs the synchronizing operation parked behind
 * it, on the first ACK's call. */
static void write_back_at_turn(void) {
  begin("a second write-back at its turn on the first ACK's thread, its ACK "
        "inside its commit's send");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  expect_record_entry();
  struct arts_cut_s *first = g_cut;
  CHECK(g_nmsg == 2);
  int dummy = 0;
  arts_edt_queue_issue(g_edt->q, ARTS_EDT_QUEUE_DATA_OP, GUID_X, release_run,
                       &dummy, sizeof(dummy));
  CHECK(g_turn_runs == 0 && g_nmsg == 2 && live() == 2u);
  issue_sync(0);
  CHECK(live() == 3u);
  uint64_t appended = g_edt->q->appended;
  arts_current_edt = NULL;
  g_inside_commit = ack2_watched_now;
  hand_ack(first, T_ACK1);
  CHECK(g_inside_commit == NULL);
  CHECK(g_turn_runs == 1 && g_turn_entry != NULL && g_turn_current == NULL);
  CHECK(g_nmsg == 4 && g_msg[2].kind == M_PUT && g_msg[3].kind == M_COMMIT);
  CHECK(g_msg[2].txid == T_ACK1 && g_msg[3].txid == T_ACK1);
  struct arts_cut_s *second = (struct arts_cut_s *)(uintptr_t)g_msg[3].cut;
  CHECK(second == &g_turn_entry->u.cut && second != first);
  CHECK(g_msg[3].due == 2u);
  CHECK(g_edt->q->appended == appended);
  CHECK(atomic_load_explicit(&first->done, memory_order_relaxed) == 1u);
  CHECK(atomic_load_explicit(&second->done, memory_order_relaxed) == 1u);
  CHECK(atomic_load_explicit(&g_turn_entry->stage, memory_order_relaxed) ==
        ARTS_EDT_QUEUE_RETIRED);
  CHECK(credit() == T_ACK2);
  /* Both records' counts went on this call; the parked operation ran after
   * the second's continuation, on it. */
  expect_held(false);
  CHECK(g_op[0].stamp == 1u && !g_op[0].at_call && g_op[0].record_done &&
        g_op[0].credit == T_ACK2 && g_op[0].buf_refs == 1);
  CHECK(live() == 0u);
  /* A thread that ran a frame at its turn runs the next one at its call: a
   * third write-back of the EDT appends its record. */
  arts_current_edt = g_edt;
  release_dep();
  CHECK(g_nmsg == 6 && g_msg[4].kind == M_PUT && g_msg[5].kind == M_COMMIT &&
        g_msg[4].txid == T_ACK2 && g_msg[5].due == 2u);
  struct arts_cut_s *third = (struct arts_cut_s *)(uintptr_t)g_msg[5].cut;
  CHECK(third != second && g_edt->q->appended == appended + 1u);
  CHECK(live() == 1u);
  arts_current_edt = NULL;
  hand_ack(third, T_ACK1);
  CHECK(credit() == T_ACK1 && live() == 0u);
  expect_held(false);
  CHECK(g_nput == 3);
  complete_puts();
  end_edt();
  finish();
}

/* ---- created holds ---- */

/* A created hold's release empties the slot at the call, so the record's
 * count and the PUT's keep the bytes the PUT reads, the record's until the
 * ACK and the PUT's until its completion; its publish keeps them in the
 * slot. */
static void created_hold(bool publish) {
  begin(publish ? "a created hold's publish keeps its copy in the slot"
                : "a created hold's release: the record and the PUT keep "
                  "the copy");
  make_block(ARTS_DB_INIT_CREATOR_REMOTE, T_START);
  /* The slot holds a count of its own, which the reference counts below do
   * not include. */
  arts_shared_slot_store(&g_db->cache.buffer, arts_shared_copy(g_buf->cb));
  atomic_store_explicit(&g_db->cache.payload_pending, (uint8_t)0,
                        memory_order_relaxed);
  CHECK(refs(g_buf->cb) == 1);
  arts_current_edt = g_edt;
  if (publish) {
    arts_db_publish_created(&g_db->cache);
  } else {
    arts_db_release_created(&g_db->cache);
  }
  CHECK(g_nmsg == 2 && g_msg[0].kind == M_PUT && g_msg[1].kind == M_COMMIT);
  expect_record_entry();
  CHECK(due() == 1u);
  CHECK(arts_shared_slot_empty(&g_db->cache.buffer) == !publish);
  CHECK(atomic_load_explicit(&g_db->cache.payload_pending,
                             memory_order_relaxed) == (publish ? 0u : 1u));
  CHECK(g_cut->q.held.source == g_buf->cb &&
        g_cut->q.held.pin == g_db->self_cb);
  CHECK(g_nput == 1 && refs(g_buf->cb) == 3);
  arts_current_edt = NULL;
  hand_ack(g_cut, T_ACK1);
  CHECK(credit() == T_ACK1 && done());
  CHECK(g_cut->q.held.source == NULL && g_cut->q.held.pin == NULL);
  CHECK(refs(g_buf->cb) == 2);
  complete_puts();
  CHECK(refs(g_buf->cb) == 1);
  CHECK(arts_shared_slot_empty(&g_db->cache.buffer) == !publish);
  CHECK(refs(g_db->self_cb) == 1 && refs(g_edt->self_cb) == 2);
  end_edt();
  finish();
}

/* ---- the run's end ---- */

/* A record whose ACK the end cut, with an operation parked behind it: the
 * queue's sweep releases what the ACK phase's continuation would have, the
 * held counts and the record's reference on the EDT, and runs nothing. */
static void swept(void) {
  begin("a record whose answer the end cut is swept");
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = g_edt;
  release_dep();
  expect_record_entry();
  issue_sync(0);
  arts_current_edt = NULL;
  g_rank_end = true;
  expect_held(true);
  arts_edt_queue_sweep(g_edt->q);
  CHECK(refs(g_db->self_cb) == 1 && refs(g_buf->cb) == 1 + puts_pending() &&
        refs(g_edt->self_cb) == 2);
  complete_puts();
  CHECK(g_op[0].stamp == 0u && !done());
  CHECK(live() == 2u);
  /* The run's end drops the install's count and the runnable phase's. */
  arts_shared_ptr_t h = g_edt->self_cb;
  arts_shared_release(&h);
  h = g_edt->self_cb;
  arts_shared_release(&h);
  CHECK(g_edt_freed == 1);
  h = g_db->self_cb;
  arts_shared_release(&h);
  h = g_buf->cb;
  arts_shared_release(&h);
  CHECK(g_db_deleted == 1 && g_buf_deleted == 1);
  CHECK(g_live_allocs == g_allocs0);
  g_rank_end = false;
  printf("ok   %s\n", g_scenario);
}

/* ---- a CTS with no credit ends the run ---- */

/* In a child: `step` must end the run, and the plane's line `expect` must be
 * among what it printed; `marker`, printed by the child once the release
 * returned, must be in it exactly when the continuation ran on a later call. */
static void expect_ends(void (*step)(void), const char *expect,
                        bool marker_expected, const char *what) {
  int fds[2];
  CHECK(pipe(fds) == 0);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    (void)close(fds[0]);
    (void)dup2(fds[1], STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    g_expect_abort = true;
    step();
    _exit(0);
  }
  (void)close(fds[1]);
  char out[4096];
  size_t n = 0;
  ssize_t r;
  while (n < sizeof(out) - 1u &&
         (r = read(fds[0], out + n, sizeof(out) - 1u - n)) > 0) {
    n += (size_t)r;
  }
  out[n] = '\0';
  (void)close(fds[0]);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT) {
    printf("%s", out);
    fail_at(what, __LINE__);
  }
  if (strstr(out, expect) == NULL) {
    printf("%s", out);
    fail_at("the run ended without the plane's own line", __LINE__);
  }
  if ((strstr(out, "release returned") != NULL) != marker_expected) {
    printf("%s", out);
    fail_at("the run ended on another call than the continuation's",
            __LINE__);
  }
}

static void zero_cts_after(void) {
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  release_dep();
  printf("release returned\n");
  fflush(stdout);
  arts_current_edt = NULL;
  hand_cts(g_cut, 0u);
}

static void zero_cts_inside(void) {
  make_block(ARTS_DB_INIT_STUB, 0u);
  arts_current_edt = g_edt;
  g_inside_announce = cts_zero_now;
  release_dep();
  printf("release returned\n");
  fflush(stdout);
}

/* A write-back whose frame runs at no turn and on a thread that runs no EDT,
 * or runs the end of a GPU EDT, has no queue to wait in. */
static void write_back_by_no_edt(void) {
  make_block(ARTS_DB_INIT_STUB, T_START);
  arts_current_edt = NULL;
  arts_db_release_rw(&g_db->cache, g_buf->data);
  printf("release returned\n");
  fflush(stdout);
}

static void write_back_by_gpu_edt(void) {
  make_block(ARTS_DB_INIT_STUB, T_START);
  g_edt->edt_type = ARTS_EDT_GPU;
  arts_current_edt = g_edt;
  arts_db_release_rw(&g_db->cache, g_buf->data);
  printf("release returned\n");
  fflush(stdout);
}

static void write_back_with_no_queue(void) {
  begin("a write-back by no EDT, or by a GPU EDT's end, ends the run");
  expect_ends(write_back_by_no_edt,
              "an operation that awaits another rank was issued by no EDT's "
              "body or end",
              false, "a write-back issued by no EDT did not end the run");
  expect_ends(write_back_by_gpu_edt,
              "an operation that awaits another rank was issued by no EDT's "
              "body or end",
              false, "a GPU EDT's write-back did not end the run");
  printf("ok   %s\n", g_scenario);
}

static void zero_credit_cts(void) {
  begin("a CTS with no credit ends the run in the CTS phase's continuation");
  expect_ends(zero_cts_after,
              "the home answered a write-back's announce with no credit", true,
              "a CTS with no credit handled after the frame's drop did not "
              "end the run");
  expect_ends(zero_cts_inside,
              "the home answered a write-back's announce with no credit",
              false,
              "a CTS with no credit handled inside the announce's send did "
              "not end the run");
  printf("ok   %s\n", g_scenario);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  credit_ack_after();
  put_done_after_ack();
  put_done_before_ack();
  credit_ack_inside();
  cts_after_ack_after();
  cts_inside_ack_after();
  cts_after_ack_inside();
  both_inside();
  producer_holds_turn();
  write_back_at_turn();
  created_hold(false);
  created_hold(true);
  swept();
  zero_credit_cts();
  write_back_with_no_queue();
  printf("PASS flush_write_back_chain\n");
  return 0;
}
