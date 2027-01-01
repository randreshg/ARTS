/* SPDX-License-Identifier: Apache-2.0
 *
 * A rank that holds the write grant sends no write request.  The write
 * axis's winner re-tests writer_count by the fast path's own test before it
 * asks: a positive word is a grant this rank holds, the test's +1 becomes the
 * first waiter's hold, and the winner takes the stack, puts every other
 * waiter's hold on the word in one step, wakes them and gives the axis back;
 * a grant's drain merges the writers its re-arm finds into its own chain,
 * under its own hold.  The grant plane (coherence/grant.c with the read
 * source's and the retention's halves) is compiled in with the wire and the
 * engine stubbed and driven on one thread; each scenario forces one order
 * through the fuzz points, which are this test's windows in every tree:
 *
 *   claimer_held        inside the re-arm's look of a grant's drain a late
 *                       writer (its fast path refused before the grant came)
 *                       runs its whole acquire: it pushes, wins the axis,
 *                       finds the word positive and serves its own waiter;
 *                       one request in all, its wake reads its hold, the
 *                       axis rests idle, no count is left on the descriptor
 *   rearm_held          a waiter pushed in that window whose claim lost to
 *                       the axis the grant was clearing: the re-arm merges
 *                       it, and both holds are on the word at either wake
 *   claimer_left        between the late writer's look and its re-test the
 *                       grant leaves (RETAIN: a revocation naming another
 *                       rank and the first writer's release ship it; PURGE:
 *                       the first writer's release hands it back), so the
 *                       re-test reads 0 and the second request leaves after
 *                       the ship or the hand-back, its grant serving the
 *                       writer; where a hand-back sent on its own is a
 *                       record in its releasing EDT's queue, the home's
 *                       answer comes only after that grant, and the record
 *                       stays open until it
 *   rearm_under_revocation  (RETAIN·OWNER) a revocation naming another rank,
 *                       overtaking the CONFIRM_ACK, lands in the re-arm's
 *                       window of that CONFIRM_ACK's drain together with a
 *                       late waiter: the waiter is served under the grant,
 *                       and one ship leaves, after the guard's removal and
 *                       both writers' releases
 *   tester_hold_under_revocation  between the re-test and the take a
 *                       revocation (RETAIN) and the first writer's release
 *                       land: the tester's hold keeps the word positive, its
 *                       waiter is served, and the ship or the hand-back
 *                       leaves only at that waiter's release
 *   two_testers         a third writer parks between the winner's serve and
 *                       its give-back; its claim loses to the open axis, and
 *                       the winner's look after the give-back finds it,
 *                       claims again and serves it
 *   tester_serves_two   a third writer parks between the re-test and the
 *                       take: the winner's take holds both waiters, and both
 *                       holds are on the word before either wake
 *   unconfirmed_claim_loses  (OWNER) a writer refused by the unconfirmed
 *                       install loses its claim to the request's axis and
 *                       asks nothing; the CONFIRM_ACK's drain takes it after
 *                       the marker's clear, and a late writer that claims in
 *                       that drain's re-arm window finds the grant confirmed
 *                       and serves itself
 *   home_accept_race    (PURGE, the home) the home's writer re-tests 0, and
 *                       the hand-back is accepted before it commits its
 *                       request: decided on 0 and committed on a word that
 *                       possesses, the request runs inline at the home and
 *                       its own claim's tail serves it from the queue's
 *                       front: one wake, no waiter left; the woken writer
 *                       drops every other reference, and the descriptor goes
 *                       only once the request's self-sent body returned,
 *                       read or written by no frame after
 *   rearm_merges_more   two waiters pushed in the re-arm's first window and
 *                       one at its second turn, after the merge gave the axis
 *                       back: one chain, every hold on the word before the
 *                       first wake, each waiter woken once
 *   tester_serves_before_rearm_claim  the re-arm's look finds a waiter; a late
 *                       writer then claims first and serves that waiter with
 *                       its own; the re-arm's claim then wins an empty stack
 *                       and merges nothing, and each chain is served with its
 *                       own holds
 *   rearm_under_piggyback  (RETAIN·OWNER) the CONFIRM_ACK names the next
 *                       owner, with a merged waiter or a late writer's serve
 *                       in its drain's re-arm window: every wake reads the
 *                       right still on, the piggybacked revocation
 *                       withdraws it after the drain, and one ship leaves at
 *                       the last release
 *   home_ships_on_tenure_count  (RETAIN·OWNER, the home) the home's request
 *                       revokes REQ, whose ship makes the home the new owner;
 *                       the inline CONFIRM's CONFIRM_ACK wakes the home's
 *                       writer and drops the request's count, and the
 *                       CONFIRM's advance, on the tenure's count alone,
 *                       revokes the home for OTHER, whose request came at its
 *                       look: the revocation's body ships to OTHER, and
 *                       inside that send OTHER's CONFIRM ends the tenure and
 *                       the last reference goes; no frame touches the
 *                       descriptor after its deleter ran
 *   home_accept_after_push  (PURGE, the home) the other order of
 *                       home_accept_race: the hand-back is accepted between
 *                       the home's request's push and its claim of the
 *                       baton, so the accepting tail serves that request from
 *                       its queue's front and the request's own claim finds
 *                       the queue empty: one wake, the tail at rest
 *   home_claimer_held, home_rearm_held  (PURGE, the home) the home's request
 *                       waits on its queue while REQ holds the right; REQ's
 *                       hand-back is accepted and the tail's self front
 *                       drains, its re-arm window holding a late home
 *                       writer's whole acquire or a pushed waiter: the window
 *                       is under the tail's hold, every wake reads every hold,
 *                       and the tail rests with its baton down
 *
 * Every scenario checks the requests sent, each waiter woken once, the word
 * read at each wake (the wake stub reads it), the axis and the stack at rest,
 * the counts on the descriptor (the deleter runs exactly when the test drops
 * its reference) and the counters the plane bumps (write requests, local
 * reuses, and where the census is compiled each wake's serve).  Under PURGE a
 * release off the home that takes the rank's last hold of this block, which
 * has no bytes, hands the right back from its count-dropping edge; where that
 * return is a record in the releasing EDT's queue, the releases run as one
 * EDT's, and each return must name a record of its own in that EDT's queue,
 * charged with the answer's unit before it left, which the answer's unit
 * ends, the queue drained at the scenario's end.  With arguments, only the
 * scenarios they name run.
 *
 * Under INV with the OWNER read source a grant carries its shipper's list of
 * the ranks it served, with the shipper, as rank words, and every scenario
 * runs through the install that takes it: each grant here names every rank
 * of the run, so after each install this rank's list holds every other rank
 * and not its own, whatever the late writer's order (the install's cover,
 * merge and clear precede its CONFIRM, and the CONFIRM_ACK's drain, which
 * serves the writers and merges the late ones under its guard, follows);
 * every ship of this rank leaves with the list it holds then and its own
 * rank, one word, the list empty from the ship's exchange on.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */

/* The fuzz points of the compiled sources are the scenarios' windows in every
 * tree; a tree without the injection hooks compiles them to nothing, so the
 * header's spelling is replaced before any source names it. */
#include "arts/system/schedfuzz.h"
#undef arts_sched_fuzz_point
static void lw_fuzz_point(void);
#define arts_sched_fuzz_point() lw_fuzz_point()

/* The counters the plane bumps, counted whatever the tree's counter set. */
#include "arts/counter/Preamble.h"
#include <stdint.h>
static uint64_t g_reuse, g_migrate, g_local_hits, g_remote_hits;
#undef INCREMENT_NUM_GRANT_LOCAL_REUSE_BY
#define INCREMENT_NUM_GRANT_LOCAL_REUSE_BY(v) ((void)(g_reuse += (v)))
#undef INCREMENT_NUM_GRANT_MIGRATE_BY
#define INCREMENT_NUM_GRANT_MIGRATE_BY(v) ((void)(g_migrate += (v)))
#undef INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY
#define INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(v) ((void)(g_local_hits += (v)))
#undef INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY
#define INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY(v) ((void)(g_remote_hits += (v)))

/* The home's own request runs its body inside this bracket, which counts the
 * self-sends and refuses any other. */
static void self_enter(const char *what);
static void self_leave(void);
#define ARTS_DB_ON_SELF_BODY(what, call)                                       \
  do {                                                                         \
    self_enter(what);                                                          \
    call;                                                                      \
    self_leave();                                                              \
  } while (0)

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
#if defined(ARTS_READ_SOURCE_HOME) || defined(ARTS_VALIDITY_INV)
/* Where the cell's write halves and its hand-backs sent on their own are
 * records in the releasing EDT's queue, the queue is compiled in, its steps
 * are not the scenarios' windows, and the rank's end never begins here. */
#define ARTS_EDT_QUEUE_STEP(q, step) ((void)(q), (void)(step))
#define ARTS_EDT_QUEUE_RANK_END() false
#include "edt_queue.c"
#endif
#if defined(ARTS_READ_SOURCE_HOME) && defined(ARTS_RETENTION_PURGE)
#define RETURN_RECORDS 1
#else
#define RETURN_RECORDS 0
#endif
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The grant carries the shipper's list of the ranks it served. */
#define GRANT_LISTS 1
#else
#define GRANT_LISTS 0
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define HOME 0u
#define REQ 1u
/* The rank a revocation names as the next owner. */
#define OTHER 2u
#define SIZE 64u
/* A block whose GUID bounds its size: a first touch sends a landing. */
#define GUID_SIZED arts_db_name_make(HOME, 1u, 0x51u)
/* The home's token of a revocation round and the next owner's descriptor
 * token, opaque on this rank. */
#define ROUND_HOME_TOKEN ((uint64_t)0x5e1f00u)
#define OTHER_TOKEN ((uint64_t)0x07e400u)

unsigned int arts_global_rank_id = REQ;
unsigned int arts_global_rank_count = 3u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
#if defined(ARTS_READ_SOURCE_HOME) || defined(ARTS_VALIDITY_INV)
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;
#endif

#include "arts/system/shutdown.h"
#include "counter_stubs.h"
#include "guard_stub.h"

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL grant_late_writer: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

static void expect(bool ok, const char *what) {
  if (!ok) {
    fail(what);
  }
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL grant_late_writer: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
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

/* ---- the windows: a hook acts at a fuzz point ---- */

/* A hook returns true once it acted (it may arm the next one) and false to
 * stay armed for the next point. */
static bool (*g_fuzz_hook)(void);
static void lw_fuzz_point(void) {
  bool (*h)(void) = g_fuzz_hook;
  if (h != NULL) {
    g_fuzz_hook = NULL;
    if (!h()) {
      g_fuzz_hook = h;
    }
  }
}
#ifdef ARTS_DEBUG_INJECTION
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
    printf("FAIL grant_late_writer: %s: %s reached\n", g_scenario, __func__);  \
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
UNREACHED(bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_set_destroyed_if(arts_guid_t key,
                                                 arts_shared_ptr_t cb))
UNREACHED(bool arts_route_table_sweep_take(arts_shared_ptr_t cb))
UNREACHED(void arts_db_name_give(arts_guid_t start))
UNREACHED(void arts_net_rdzv_expect(uint64_t txid, uint64_t len,
                                    void (*on_data)(void *),
                                    void (*on_discard)(void *), void *arg))
#if !defined(ARTS_READ_SOURCE_HOME) && !defined(ARTS_VALIDITY_INV)
UNREACHED(struct arts_cut_s *arts_edt_queue_open_frame_cut(
    arts_guid_t obj, enum arts_cut_site_e site))
UNREACHED(bool arts_edt_queue_unit(struct arts_cut_s *cut))
UNREACHED(void arts_edt_queue_continue(struct arts_cut_s *cut,
                                       arts_edt_queue_cont_t cont))
#endif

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
bool arts_db_buf_adopt_landing(struct arts_db_cache_s *c, uint64_t v,
                               struct arts_db_buffer_s *l, uint64_t s) {
  (void)c;
  (void)v;
  (void)s;
  landing_end(l);
  return true;
}
struct arts_db_buffer_s *arts_db_buf_install_landed(struct arts_db_cache_s *c,
                                                    uint64_t v,
                                                    struct arts_db_buffer_s *l,
                                                    uint64_t s) {
  (void)c;
  (void)v;
  (void)s;
  landing_end(l);
  return NULL;
}
#ifdef ARTS_DEBUG_LANDING_BALANCE
int64_t arts_db_landings_outstanding(void) { return g_landings; }
#endif
uint64_t arts_net_rdzv_txid_next(void) { return ++g_txid; }

/* ---- the wire: messages are captured, answers built from them ---- */

#define MAXSENT 24
static struct {
  int rank;
  unsigned int type;
  _Alignas(8) char buf[256];
} g_sent[MAXSENT];
static int g_nsent;

/* A scenario's stand-in for the other rank answering at once: called once,
 * when a message of the armed type leaves. */
static void (*g_send_hook)(void);
static unsigned int g_send_hook_type;

#if GRANT_LISTS
/* This rank's list as its last install leaves it: read at that install's
 * CONFIRM, where one leaves this rank, and carried with this rank by its next
 * ship; both checked at the send, before whatever the send causes. */
static uint64_t g_list;
static void confirm_follows_list(void);
static void ship_carries_list(const char *message, unsigned int length,
                              const char *trailer, uint64_t size);
#endif

/* A message leaves: its header, and behind it the trailer a ship sends. */
static void capture(int rank, const char *message, unsigned int length,
                    const char *trailer, uint64_t size) {
  if (g_nsent == MAXSENT || length + size > sizeof(g_sent[0].buf)) {
    fail("too many messages");
  }
  g_sent[g_nsent].rank = rank;
  g_sent[g_nsent].type =
      ((const struct arts_msg_header_s *)message)->message_type;
  memcpy(g_sent[g_nsent].buf, message, length);
  if (size != 0u) {
    memcpy(g_sent[g_nsent].buf + length, trailer, (size_t)size);
  }
  g_nsent++;
#if GRANT_LISTS
  if (g_sent[g_nsent - 1].type == MSG_DB_GRANT_CONFIRM) {
    confirm_follows_list();
  }
  if (g_sent[g_nsent - 1].type == MSG_DB_GRANT_RESPONSE) {
    ship_carries_list(message, length, trailer, size);
  }
#endif
  void (*h)(void) = g_send_hook;
  if (h != NULL && g_sent[g_nsent - 1].type == g_send_hook_type) {
    g_send_hook = NULL;
    h();
  }
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  capture(rank, message, length, NULL, 0u);
}

/* The ship of a revoked grant: the header and its trailer, which the sender
 * gives up. */
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_payload)(void *)) {
  (void)offset;
  capture(rank, message, length, payload, size);
  if (free_payload != NULL) {
    free_payload(payload);
  }
}

static const void *sent(unsigned int type, int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == type && nth-- == 0) {
      return g_sent[i].buf;
    }
  }
  fail("an expected message did not leave");
  return NULL;
}

static int count_sent(unsigned int type) {
  int n = 0;
  for (int i = 0; i < g_nsent; i++) {
    n += (g_sent[i].type == type);
  }
  return n;
}

/* The index of the nth message of `type`, or -1. */
static int sent_index(unsigned int type, int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == type && nth-- == 0) {
      return i;
    }
  }
  return -1;
}

static int requests(void) { return count_sent(MSG_DB_GRANT_REQUEST); }

/* The right leaving this rank: RETAIN ships it to the next owner, PURGE hands
 * it back to the home. */
#ifdef ARTS_RETENTION_PURGE
#define LEAVE_TYPE MSG_DB_GRANT_RETURN
#else
#define LEAVE_TYPE MSG_DB_GRANT_RESPONSE
#endif
static int leaves(void) { return count_sent(LEAVE_TYPE); }

/* The route table's liveness: a handle is live while its control block's tag
 * names the block. */
bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t g) {
  return h != NULL && arts_shared_tag(h) == (uint64_t)g;
}
static int g_copy_live_calls;
arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                             arts_guid_t g) {
  g_copy_live_calls++;
  if (!arts_route_table_live(h, g)) {
    return NULL;
  }
  return arts_shared_copy(h);
}

/* Each live self-send takes exactly one copy; only the home's own write
 * request is driven. */
static int g_dispatch_depth;
static int g_copy_live_seen;
static int g_self_requests;
static void self_enter(const char *what) {
  if (strcmp(what, "MSG_DB_GRANT_REQUEST") != 0) {
    fail("an unexpected self-send");
  }
  if (g_copy_live_calls != g_copy_live_seen + 1) {
    fail("a self-send did not take exactly one copy of the live handle");
  }
  g_copy_live_seen = g_copy_live_calls;
  g_self_requests++;
  g_dispatch_depth++;
}
static void self_leave(void) { g_dispatch_depth--; }

_Noreturn void arts_db_miss(arts_guid_t db_guid, const char *what) {
  (void)db_guid;
  (void)what;
  fail("a self-send found its descriptor retired");
  _exit(1);
}

/* ---- the EDT side: a parked waiter's EDT and its one dependence ---- */

struct fake_edt {
  struct arts_edt_s edt;
  arts_edt_dep_t depv[1];
  struct arts_dep_acq_s acq[1];
  int index;
  int wakes;
};
#define MAXEDTS 8
static struct fake_edt *g_edts[MAXEDTS];
static int g_nedts;
static struct arts_db_s *g_db;

/* Each wake, as the wake stub saw it: the EDT, the word, the local reuses
 * counted before it (the reuses of a serve are counted after its wakes, so
 * the wakes of one serve read one value), and the requests and right's
 * departures sent before it. */
#define MAXWAKES 16
static struct {
  int edt;
  unsigned int word;
  uint64_t reuse;
  int requests;
  int leaves;
} g_wake[MAXWAKES];
static int g_nwakes;

static unsigned int word(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
}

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
/* The next woken waiter's EDT destroys the block in its body and completes:
 * the test's reference, which stands for the install's and the EDT's, goes
 * at the wake. */
static bool g_wake_drops_ref;

/* The wake stub: the woken slot's last account. */
void arts_db_acquire_account(struct arts_edt_s *edt) {
  struct fake_edt *f = (struct fake_edt *)edt;
  f->wakes++;
  if (g_nwakes == MAXWAKES) {
    fail("too many wakes");
  }
  g_wake[g_nwakes].edt = f->index;
  g_wake[g_nwakes].word = word();
  g_wake[g_nwakes].reuse = g_reuse;
  g_wake[g_nwakes].requests = requests();
  g_wake[g_nwakes].leaves = leaves();
  g_nwakes++;
  if (g_wake_drops_ref) {
    g_wake_drops_ref = false;
    arts_shared_ptr_t h = g_db->self_cb;
    arts_shared_release(&h);
  }
}
void arts_db_acquire_resolved(struct arts_edt_s *edt, unsigned int slot) {
  (void)edt;
  (void)slot;
  fail("a write turn taken on the fast path");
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

/* The wake of EDT `e`: its record, failing unless it woke exactly once. */
static int wake_of(int e) {
  int at = -1;
  for (int i = 0; i < g_nwakes; i++) {
    if (g_wake[i].edt == e) {
      if (at >= 0) {
        fail("a waiter woke twice");
      }
      at = i;
    }
  }
  if (at < 0) {
    fail("a waiter never woke");
  }
  return at;
}

/* ---- the descriptor and the oracle ---- */

static int g_deleted;
static size_t g_db_bytes;
/* The scenario's descriptor is the home's. */
static bool g_home;
/* A home descriptor is a mapping of its own, of this length. */
static size_t g_home_map;
/* The deleter fills the home's descriptor and keeps its mapping with every
 * access refused instead of freeing it, so a frame that reads or writes it
 * afterwards faults, in every tree; it first records what the scenario's end
 * reads of it. */
static bool g_poison;
static unsigned char *g_poisoned;
static struct {
  unsigned int word;
  uint32_t axis;
  unsigned int parked;
  bool tail_at_rest;
} g_at_delete;
static uint32_t write_axis(void);
static unsigned int parked(void);
static bool tail_at_rest(void);

static void db_deleter(void *p) {
  if (p != g_db) {
    fail("the deleter ran on another object");
  }
  if (g_dispatch_depth != 0) {
    fail("the deleter ran inside a self-sent body");
  }
  g_deleted++;
  if (g_poison) {
    g_at_delete.word = word();
    g_at_delete.axis = write_axis();
    g_at_delete.parked = parked();
    g_at_delete.tail_at_rest = tail_at_rest();
  }
  arts_db_cache_destructor(&g_db->cache);
  if (g_home) {
    if (g_poison) {
      g_poisoned = (unsigned char *)g_db;
      memset(g_poisoned, 0xA5, g_db_bytes);
      if (mprotect(g_poisoned, g_home_map, PROT_NONE) != 0) {
        fail("the deleted descriptor could not be sealed");
      }
      return;
    }
    (void)munmap(g_db, g_home_map);
    return;
  }
  guard_stub_free(g_db);
}

#if !defined(__SANITIZE_ADDRESS__)
/* A frame that reads or writes a descriptor the deleter sealed faults here;
 * the report names the scenario (stdout is unbuffered). */
static void on_fault(int sig) {
  static const char head[] = "FAIL grant_late_writer: ";
  static const char tail[] =
      ": a frame faulted (a descriptor touched after its deleter ran)\n";
  (void)sig;
  (void)!write(1, head, sizeof(head) - 1u);
  (void)!write(1, g_scenario, strlen(g_scenario));
  (void)!write(1, tail, sizeof(tail) - 1u);
  _exit(1);
}
#endif

/* The counters at the scenario's start. */
static uint64_t g_reuse0, g_migrate0, g_local_hits0, g_remote_hits0;

#if RETURN_RECORDS
/* The EDT whose releases the scenario's releases are: a hand-back sent on
 * its own opens a record in its queue.  It holds its install's count and its
 * runnable phase's, and goes with its queue at its last count. */
static struct arts_edt_s *g_rel;
static int g_rel_freed;
/* The scenario hands the home's answer to a hand-back itself, after the
 * release returned. */
static bool g_answer_later;
static void rel_deleter(void *p) {
  if (p != g_rel) {
    fail("the releasing EDT's deleter ran on another object");
  }
  g_rel_freed++;
  arts_edt_queue_free(g_rel->q);
  free(p);
}
static void rel_begin(void) {
  g_rel = (struct arts_edt_s *)calloc(1, sizeof(*g_rel));
  g_rel->guid = 0xedfu;
  g_rel->edt_type = ARTS_EDT_CPU;
  g_rel->self_cb = arts_shared_make(g_rel, rel_deleter);
  (void)arts_shared_copy(g_rel->self_cb);
  g_rel_freed = 0;
  g_answer_later = false;
}
/* The releasing EDT's queue holds no live entry: every record it opened was
 * ended by its answer. */
static bool rel_drained(void) {
  struct arts_edt_queue_s *q = g_rel->q;
  return q == NULL ||
         q->appended == atomic_load_explicit(&q->retired, memory_order_relaxed);
}
/* The releasing EDT ends: its END claim hands the runnable phase's count to
 * the queue, whose put-down drops it, and its install's is the last. */
static void rel_end(void) {
  expect(rel_drained(), "a hand-back's record was left open");
  arts_current_edt = g_rel;
  if (arts_edt_queue_end(g_rel->q)) {
    arts_shared_ptr_t r = g_rel->self_cb;
    arts_shared_release(&r);
  }
  arts_current_edt = NULL;
  expect(g_rel_freed == 0, "the releasing EDT went before its install's "
                           "count");
  arts_shared_ptr_t h = g_rel->self_cb;
  arts_shared_release(&h);
  expect(g_rel_freed == 1, "a hand-back's record kept a count on its EDT");
}
#endif

/* REQ's first-touch cache of a block homed on HOME, or (home) the home's
 * descriptor of a block REQ created, which REQ therefore holds.  The control
 * block holds the test's reference, which stands for the install's. */
static void begin(const char *name, bool home) {
  g_scenario = name;
  g_home = home;
  arts_global_rank_id = home ? HOME : REQ;
  size_t sz =
      home ? sizeof(struct arts_db_s) : (size_t)arts_db_cache_stub_size();
  void *mem = NULL;
  if (home) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    g_home_map = (sz + page - 1u) / page * page;
    mem = mmap(NULL, g_home_map, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
      fail("no memory for the descriptor");
    }
  } else {
    mem = guard_stub_alloc(sz, _Alignof(struct arts_db_s));
    GUARD_STUB_CHECK_LAYOUT(sz);
  }
  g_db_bytes = sz;
  g_db = (struct arts_db_s *)mem;
  g_db->db_type = ARTS_DB;
  arts_db_cache_init(&g_db->cache, GUID_SIZED, home ? SIZE : 0u,
                     home ? ARTS_DB_INIT_HOME_RECV : ARTS_DB_INIT_STUB, REQ);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)GUID_SIZED);
  g_deleted = 0;
  g_nsent = 0;
#if GRANT_LISTS
  g_list = 0u;
#endif
  g_nwakes = 0;
  g_nedts = 0;
  g_self_requests = 0;
  g_fuzz_hook = NULL;
  g_send_hook = NULL;
  g_wake_drops_ref = false;
  g_poison = false;
  g_reuse0 = g_reuse;
  g_migrate0 = g_migrate;
  g_local_hits0 = g_local_hits;
  g_remote_hits0 = g_remote_hits;
#if RETURN_RECORDS
  rel_begin();
#endif
}

static uint64_t reuses(void) { return g_reuse - g_reuse0; }
static uint64_t migrations(void) { return g_migrate - g_migrate0; }

static struct fake_edt *new_edt(void) {
  if (g_nedts == MAXEDTS) {
    fail("too many EDTs");
  }
  struct fake_edt *f = (struct fake_edt *)calloc(1, sizeof(*f));
  f->edt.guid = 0xed1u + ((arts_guid_t)g_nedts << 2);
  f->edt.depc = 1u;
  f->edt.dep_acq = f->acq;
  f->depv[0].guid = g_db->cache.db_guid;
  f->depv[0].mode = DB_MODE_RW;
  /* The slot's pin, which the firing frame stores; borrowed here. */
  f->acq[0].pin = g_db->self_cb;
  f->index = g_nedts;
  g_edts[g_nedts++] = f;
  return f;
}

/* A writer through the arm's acquire body: its fast path, then the park. */
static struct fake_edt *writer(void) {
  struct fake_edt *f = new_edt();
  struct arts_db_acquire_args_s a = {
      .edt = &f->edt, .db_guid = g_db->cache.db_guid, .slot = 0u};
  arts_handler_db_acquire(g_db, &a);
  return f;
}

/* A writer whose fast path refused before a grant arrived: its park, whenever
 * the scenario runs it. */
static struct fake_edt *late_writer(void) {
  struct fake_edt *f = new_edt();
  (void)arts_db_acquire_remote_rw(&g_db->cache, &f->edt, 0u);
  return f;
}

/* A waiter pushed by a writer whose claim lost to the axis the grant was
 * about to clear: only its push is left to run. */
static struct fake_edt *pushed_waiter(void) {
  struct fake_edt *f = new_edt();
  struct arts_db_rw_waiter_s *w =
      (struct arts_db_rw_waiter_s *)arts_malloc(sizeof(*w));
  memset(w, 0, sizeof(*w));
  w->edt = &f->edt;
  ARTS_DEP_WAITER_SET(w, &f->edt);
  w->slot = 0u;
  arts_pending_rw_queue_push(&g_db->cache.pending_rw, w);
  return f;
}

/* The writers parked on the cache's stack. */
static unsigned int parked(void) {
  unsigned int n = 0u;
  for (arts_lf_link_t *l = atomic_load_explicit(&g_db->cache.pending_rw.head,
                                                memory_order_relaxed);
       l != NULL; l = atomic_load_explicit(&l->next, memory_order_relaxed)) {
    n++;
  }
  return n;
}

#ifdef ARTS_VALIDITY_VAL
#define WRITE_AXIS_IDLE VREQ_RW_IDLE
#define WRITE_AXIS_OPEN VREQ_RW_OPEN
#define WRITE_AXIS_SENT VREQ_RW_SENT
#else
#define WRITE_AXIS_IDLE INV_RW_IDLE
#define WRITE_AXIS_OPEN INV_RW_OPEN
#define WRITE_AXIS_SENT INV_RW_SENT
#endif

static uint32_t write_axis(void) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_RW(
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire));
#else
  return INV_CACHE_RW(
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire));
#endif
}

/* The home's request plane at rest: the serving baton down, the queue empty
 * and, under PURGE, the return latch empty.  A cache carries none of it. */
static bool tail_at_rest(void) {
  if (!g_home) {
    return true;
  }
  bool rest =
      atomic_load_explicit(&g_db->grant_baton, memory_order_acquire) == 0u &&
      arts_home_grantreq_queue_empty(&g_db->pending_rw);
#ifdef ARTS_RETENTION_PURGE
  rest = rest &&
         atomic_load_explicit(&g_db->pending_return_from,
                              memory_order_acquire) == ARTS_GRANT_NO_RETURNER;
#endif
  return rest;
}

/* The word holding the right and n holds. */
#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))

/* The wake of EDT e read the word w. */
static void wake_read(int e, unsigned int w, const char *what) {
  int i = wake_of(e);
  if (g_wake[i].word != w) {
    char m[192];
    snprintf(m, sizeof(m), "%s (the wake read %#x, expected %#x)", what,
             g_wake[i].word, w);
    fail(m);
  }
}

/* The wakes of a serve section: where the census is compiled, each counts a
 * local hit; elsewhere nothing tells. */
static void local_serves(uint64_t n, const char *what) {
#if ARTS_DB_CENSUS
  expect(g_local_hits - g_local_hits0 == n, what);
#else
  (void)n;
  (void)what;
#endif
}

/* The scenario's end: n wakes in all, each EDT woken once, the axis idle,
 * the stack empty, every landing ended, and no count left on the descriptor
 * or dropped twice: the deleter runs exactly when the test drops its
 * reference. */
static void end(int n) {
  if (g_nwakes != n) {
    char m[96];
    snprintf(m, sizeof(m), "%d wakes, expected %d", g_nwakes, n);
    fail(m);
  }
  for (int e = 0; e < g_nedts; e++) {
    (void)wake_of(e);
  }
  expect(g_fuzz_hook == NULL, "a window was not reached");
  expect(write_axis() == WRITE_AXIS_IDLE, "the write axis does not rest idle");
  expect(parked() == 0u, "a waiter was left on the stack");
  expect(g_landings == 0, "a landing was not ended exactly once");
#if RETURN_RECORDS
  rel_end();
#endif
  expect(g_deleted == 0, "a count was dropped that was never taken");
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  expect(g_deleted == 1, "a count was left on the descriptor");
  for (int e = 0; e < g_nedts; e++) {
    free(g_edts[e]);
  }
  printf("ok   %s\n", g_scenario);
}

/* The end of a scenario whose last reference a woken writer dropped: n
 * wakes, each EDT woken once, the deleter run exactly once with the axis
 * idle, the stack empty and the home's tail at rest, and nothing written to
 * the descriptor after it. */
static void end_dropped(int n) {
  if (g_nwakes != n) {
    char m[96];
    snprintf(m, sizeof(m), "%d wakes, expected %d", g_nwakes, n);
    fail(m);
  }
  for (int e = 0; e < g_nedts; e++) {
    (void)wake_of(e);
  }
  expect(g_fuzz_hook == NULL, "a window was not reached");
#if RETURN_RECORDS
  rel_end();
#endif
  expect(g_deleted == 1 && g_poisoned != NULL,
         "the deleter did not run once the frames let go");
  expect(g_at_delete.axis == WRITE_AXIS_IDLE && g_at_delete.parked == 0u &&
             g_at_delete.tail_at_rest,
         "the descriptor went with its axis, stack or tail not at rest");
  expect(g_landings == 0, "a landing was not ended exactly once");
  if (mprotect(g_poisoned, g_home_map, PROT_READ) != 0) {
    fail("the deleted descriptor could not be unsealed");
  }
  for (size_t i = 0; i < g_db_bytes; i++) {
    if (g_poisoned[i] != 0xA5u) {
      fail("the descriptor was written after its deleter ran");
    }
  }
  (void)munmap(g_poisoned, g_home_map);
  g_poisoned = NULL;
  g_poison = false;
  for (int e = 0; e < g_nedts; e++) {
    free(g_edts[e]);
  }
  printf("ok   %s\n", g_scenario);
}

/* ---- answers, built from the requests ---- */

/* A GRANT_RESPONSE as its shipper sends it: the header, then the cell's
 * trailer and nothing after it: a version map with no entry (its count field
 * alone), or under INV with the OWNER read source one rank word per word of
 * a rank list of the run, which the header counts, holding the shipper's
 * list with the shipper. */
struct grant_msg {
  struct arts_msg_grant_response_packet_s hdr;
#if GRANT_LISTS
  struct arts_msg_rank_word_s words[1];
#else
  uint32_t map[2];
#endif
};
#if GRANT_LISTS
/* Every rank of the run: what each shipper here served, with itself. */
#define ALL_RANKS                                                              \
  (((uint64_t)1 << HOME) | ((uint64_t)1 << REQ) | ((uint64_t)1 << OTHER))
static uint64_t list_word(void) {
  return atomic_load_explicit(&g_db->cache.served.words[0],
                              memory_order_acquire);
}
/* An install's CONFIRM leaves once the grant's list joined this rank's and
 * this rank's own bit was cleared. */
static void confirm_follows_list(void) {
  expect(list_word() == g_list,
         "the CONFIRM left before the install merged the grant's list into "
         "its rank's and cleared its own bit");
}
/* A ship of this rank: one rank word, this rank's list with its own rank,
 * and the list empty from the ship's exchange on. */
static void ship_carries_list(const char *message, unsigned int length,
                              const char *trailer, uint64_t size) {
  const struct arts_msg_grant_response_packet_s *h =
      (const struct arts_msg_grant_response_packet_s *)message;
  struct arts_msg_rank_word_s w;
  expect(length == sizeof(*h) && h->trailer_count == 1u && size == sizeof(w),
         "the ship does not carry one rank word, counted by its header");
  memcpy(&w, trailer, sizeof(w));
  expect(w.bits == (g_list | ((uint64_t)1 << arts_global_rank_id)),
         "the ship's trailer is not the list its rank held with its own "
         "rank");
  expect(list_word() == 0u, "the ship left ranks in the list it shipped");
  g_list = 0u;
}
#endif
/* The trailer of a grant `shipper` ships, and the message's size. */
static size_t grant_msg_trailer(struct grant_msg *m, unsigned int shipper) {
#if GRANT_LISTS
  expect((arts_global_rank_count + 63u) / 64u == 1u,
         "the unit's grant carries one rank word");
  m->hdr.trailer_count = 1u;
  m->words[0].bits = ALL_RANKS | ((uint64_t)1 << shipper);
#else
  (void)shipper;
  m->hdr.trailer_count = 0u;
#endif
  return sizeof(*m);
}
/* A grant is about to be installed: under INV with the OWNER read source
 * this rank's list then holds what it held with every rank the grant names,
 * and not this rank. */
static void grant_expected(void) {
#if GRANT_LISTS
  g_list = (g_list | ALL_RANKS) & ~((uint64_t)1 << arts_global_rank_id);
#endif
}

/* The grant of the nth write request, from the home, moving no payload;
 * under OWNER it installs unconfirmed and asks for the CONFIRM_ACK. */
static void write_answer(int nth) {
  const struct arts_msg_grant_request_packet_s *r =
      (const struct arts_msg_grant_request_packet_s *)sent(MSG_DB_GRANT_REQUEST,
                                                           nth);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.message_type = MSG_DB_GRANT_RESPONSE;
  m.hdr.header.rank = HOME;
  m.hdr.db_guid = r->db_guid;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_txid = 0u;
  m.hdr.rdzv_cookie = r->rdzv.cookie;
  m.hdr.token = r->token;
  size_t size = grant_msg_trailer(&m, HOME);
#ifdef ARTS_READ_SOURCE_OWNER
  int confirms = count_sent(MSG_DB_GRANT_CONFIRM);
#endif
  grant_expected();
  arts_handler_db_grant_response(&m, size);
#ifdef ARTS_READ_SOURCE_OWNER
  expect(count_sent(MSG_DB_GRANT_CONFIRM) == confirms + 1,
         "the install did not ask for its confirmation");
#endif
}

/* The CONFIRM_ACK answering the nth CONFIRM (OWNER), with no next owner. */
static void confirm_ack_at(int nth) {
#ifdef ARTS_READ_SOURCE_OWNER
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           nth);
  struct arts_msg_grant_confirm_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.db_guid = c->db_guid;
  p.token = c->token;
  p.new_owner_rank = ARTS_NO_PENDING_OWNER;
  p.new_owner_have = ARTS_GRANT_VERSION_NONE;
  arts_handler_db_grant_confirm_ack(&p);
#else
  (void)nth;
#endif
}

/* The nth grant, and under OWNER its CONFIRM_ACK. */
static void grant_arrives(int nth) {
  write_answer(nth);
  confirm_ack_at(nth);
}

#ifdef ARTS_RETENTION_PURGE
/* The home's answer to the nth hand-back, once it applied it: its unit ends
 * the releaser's wait, handled where no EDT runs. */
static void answer_hand_back(int nth) {
  const struct arts_msg_grant_return_packet_s *r =
      (const struct arts_msg_grant_return_packet_s *)sent(MSG_DB_GRANT_RETURN,
                                                          nth);
  struct arts_db_publish_ack_args_s a = {.db_guid = r->db_guid, .cut = r->cut};
#if RETURN_RECORDS
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = NULL;
#endif
  arts_handler_db_publish_ack(&a);
#if RETURN_RECORDS
  arts_current_edt = self;
#endif
}
/* The answer to the hand-back that just left, from inside its send. */
static void ack_hand_back(void) {
  answer_hand_back(count_sent(MSG_DB_GRANT_RETURN) - 1);
}
#else
/* A revocation naming OTHER as the next owner, as the home's round sends it
 * to the holder. */
static void revoked(void) {
  struct arts_db_grant_invalidate_args_s a = {
      .db_guid = g_db->cache.db_guid,
      .new_owner_rank = OTHER,
      .new_owner_rdzv = ARTS_RDZV_NO_LANDING,
      .new_owner_have = ARTS_GRANT_VERSION_NONE,
      .new_owner_token = OTHER_TOKEN,
      .home_token = ROUND_HOME_TOKEN,
  };
  arts_handler_db_grant_invalidate(g_db, &a);
}

/* The right left for OTHER: one ship, carrying the round's tokens. */
static void shipped_to_other(void) {
  int i = sent_index(MSG_DB_GRANT_RESPONSE, 0);
  expect(i >= 0 && g_sent[i].rank == (int)OTHER,
         "the grant did not ship to the next owner");
  const struct arts_msg_grant_response_packet_s *p =
      (const struct arts_msg_grant_response_packet_s *)g_sent[i].buf;
  expect(p->token == OTHER_TOKEN && p->home_token == ROUND_HOME_TOKEN,
         "the ship does not carry the round's tokens");
}
#endif

#if RETURN_RECORDS
/* The record the nth hand-back names: in the releasing EDT's queue, of its
 * own (no publish preceded it, the block having no bytes). */
static struct arts_cut_s *return_record(int nth) {
  const struct arts_msg_grant_return_packet_s *r =
      (const struct arts_msg_grant_return_packet_s *)sent(MSG_DB_GRANT_RETURN,
                                                          nth);
  struct arts_cut_s *c = (struct arts_cut_s *)(uintptr_t)r->cut;
  expect(c != NULL && c->site == ARTS_CUT_GRANT_RETURN &&
             entry_of(c)->q == g_rel->q,
         "the hand-back names no record of its releasing EDT's queue");
  return c;
}
/* At the nth hand-back's send: its record charged with the answer's unit
 * beside the frame's own, open. */
static int g_return_due_at_send[4];
static void return_sent(void) {
  int n = count_sent(MSG_DB_GRANT_RETURN) - 1;
  struct arts_cut_s *c = return_record(n);
  if (n < 4) {
    g_return_due_at_send[n] =
        (int)atomic_load_explicit(&c->due, memory_order_relaxed);
  }
  expect(atomic_load_explicit(&c->done, memory_order_relaxed) == 0u,
         "the hand-back's record was closed before its answer could exist");
  if (!g_answer_later) {
    ack_hand_back();
  }
}
#endif

/* A writer's release of its hold, the count-dropping edge; under PURGE the
 * last one hands the right back and the home's acceptance is answered, from
 * inside the send unless the scenario answers later.  Where the return is a
 * record, the release runs as the releasing EDT's, and the record must have
 * been charged with the answer's unit before it left and, once answered,
 * ended. */
static void release(void) {
#ifdef ARTS_RETENTION_PURGE
#if RETURN_RECORDS
  g_send_hook = return_sent;
#else
  g_send_hook = ack_hand_back;
#endif
  g_send_hook_type = MSG_DB_GRANT_RETURN;
#endif
#if RETURN_RECORDS
  int before = leaves();
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = g_rel;
#endif
  arts_db_grant_release_commit(&g_db->cache);
#if RETURN_RECORDS
  arts_current_edt = self;
  if (leaves() > before) {
    expect(g_send_hook == NULL, "the hand-back's send was not seen");
    struct arts_cut_s *c = return_record(before);
    expect(g_return_due_at_send[before] == 2,
           "the hand-back left before its record was charged for the "
           "answer");
    uint8_t dn = atomic_load_explicit(&c->done, memory_order_relaxed);
    expect(g_answer_later ? dn == 0u && !rel_drained()
                          : dn == 1u && rel_drained(),
           g_answer_later ? "the hand-back's record ended before its answer"
                          : "the answered hand-back's record did not end on "
                            "the release's call");
  }
#endif
  g_send_hook = NULL;
}

/* A first writer W0 parks and asks: the rank holds no right. */
static void first_writer_asks(const char *name) {
  begin(name, false);
  (void)writer();
  expect(requests() == 1 && migrations() == 1u &&
             write_axis() == WRITE_AXIS_SENT && parked() == 1u,
         "the first writer did not ask once");
}

/* ---- the drain's re-arm window ---- */

/* The re-arm's look of the first grant's drain: the stack taken, the axis
 * cleared, no waiter woken yet. */
static bool in_rearm_window(void) {
  return write_axis() == WRITE_AXIS_IDLE && parked() == 0u && g_nwakes == 0;
}

static unsigned int g_window_word;

/* claimer_held's window: a late writer's whole acquire. */
static bool late_writer_in_rearm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  g_window_word = word();
  expect((int)g_window_word > 0,
         "the re-arm's window is not on a word that holds the right");
  int before = requests();
  (void)late_writer();
  expect(requests() == before,
         "the late writer asked on a grant its rank holds");
  expect(g_edts[1]->wakes == 1, "the late writer did not serve its waiter");
  expect(write_axis() == WRITE_AXIS_IDLE,
         "the late writer did not give the axis back");
  return true;
}

static void claimer_held(void) {
  first_writer_asks("claimer_held");
  g_fuzz_hook = late_writer_in_rearm_window;
  grant_arrives(0);
  expect(requests() == 1 && migrations() == 1u, "a second request left");
  /* W1's wake read its own hold on top of the drain's; W0's wake followed. */
  wake_read(1, g_window_word + 1u,
            "the late writer's wake did not read its hold");
  expect(wake_of(1) < wake_of(0), "the drain woke its waiter before the late "
                                  "writer's own serve");
#ifdef ARTS_RETENTION_PURGE
  wake_read(0, g_window_word + 1u, "the drain's wake read another word");
#else
  wake_read(0, g_window_word + 2u, "the drain's wake read another word");
#endif
  expect(word() == HELD(2), "the word does not hold both writers");
  expect(reuses() == 1u, "the late writer's serve did not count one local "
                         "reuse");
  local_serves(1u, "the late writer's serve did not count a local hit");
  end(2);
}

/* rearm_held's window: a late waiter's push. */
static bool waiter_pushed_in_rearm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  g_window_word = word();
  (void)pushed_waiter();
  return true;
}

static void rearm_held(void) {
  first_writer_asks("rearm_held");
  g_fuzz_hook = waiter_pushed_in_rearm_window;
  grant_arrives(0);
  expect(requests() == 1 && migrations() == 1u,
         "the re-arm asked for the waiter it found");
  /* Both holds are on the word before the first wake. */
#ifdef ARTS_RETENTION_PURGE
  unsigned int both = g_window_word + 1u;
#else
  unsigned int both = g_window_word + 2u;
#endif
  wake_read(0, both, "a wake read fewer holds than the drain's waiters");
  wake_read(1, both, "a wake read fewer holds than the drain's waiters");
  expect(word() == HELD(2), "the word does not hold both writers");
  expect(reuses() == 0u, "the drain's waiters counted a local reuse");
  end(2);
}

/* ---- the late writer's windows, at its fuzz points in order ---- */

/* The word before the late writer's frame and the acts of its windows. */
static unsigned int g_pre;
static void (*g_before_retest)(void);
static void (*g_before_take)(void);
static bool g_retest_reached, g_take_reached;

/* After the late writer's re-test, before its take or its commit: the axis
 * open, its waiter still on the stack. */
static bool at_before_take(void) {
  expect(write_axis() == WRITE_AXIS_OPEN && parked() >= 1u,
         "the point after the re-test is not before the take or the commit");
  g_take_reached = true;
  g_before_take();
  return true;
}

/* Between the look and the re-test: the axis open, the waiter on the stack,
 * the word as the frame found it.  The take's window follows only where the
 * scenario acts there. */
static bool at_before_retest(void) {
  expect(write_axis() == WRITE_AXIS_OPEN && parked() >= 1u && word() == g_pre,
         "the point after the look is not before the re-test");
  g_retest_reached = true;
  if (g_before_retest != NULL) {
    g_before_retest();
  }
  g_fuzz_hook = g_before_take != NULL ? at_before_take : NULL;
  return true;
}

/* The won claim: the late writer's axis is open over its waiter. */
static bool at_won_claim(void) {
  if (write_axis() != WRITE_AXIS_OPEN || parked() != 1u) {
    return false;
  }
  g_fuzz_hook = at_before_retest;
  return true;
}

static void late_windows(void (*before_retest)(void),
                         void (*before_take)(void)) {
  g_pre = word();
  g_before_retest = before_retest;
  g_before_take = before_take;
  g_retest_reached = false;
  g_take_reached = false;
  g_fuzz_hook = at_won_claim;
}

/* claimer_left: the right leaves before the re-test. */
static void grant_leaves(void) {
#ifdef ARTS_RETENTION_PURGE
  release();
  expect(leaves() == 1, "the first writer's release did not hand the right "
                        "back");
#else
  revoked();
  expect(leaves() == 0, "the revocation shipped under a live hold");
  release();
  shipped_to_other();
#endif
  expect(word() == 0u, "the right did not leave the rank");
}

static void claimer_left(void) {
  first_writer_asks("claimer_left");
  grant_arrives(0);
  expect(word() == HELD(1), "the first grant did not hold its writer");
#if RETURN_RECORDS
  g_answer_later = true;
#endif
  late_windows(grant_leaves, NULL);
  (void)late_writer();
  expect(g_retest_reached && g_fuzz_hook == NULL,
         "the late writer's re-test window was not reached");
  expect(requests() == 2 && migrations() == 2u &&
             write_axis() == WRITE_AXIS_SENT && parked() == 1u,
         "the late writer did not ask once after the right left");
  expect(sent_index(LEAVE_TYPE, 0) < sent_index(MSG_DB_GRANT_REQUEST, 1),
         "the second request left before the right did");
  expect(g_edts[1]->wakes == 0, "the late writer was served on a word that "
                                "holds nothing");
  grant_arrives(1);
  /* The second grant's drain serves the late writer. */
#ifdef ARTS_RETENTION_PURGE
  wake_read(1, HELD(1), "the second grant's wake read another word");
#else
  wake_read(1, HELD(2), "the second grant's wake read another word");
#endif
  expect(g_wake[wake_of(1)].requests == 2,
         "the late writer was served before its request's grant");
  expect(reuses() == 0u, "a writer counted a local reuse");
  expect(word() == HELD(1), "the second grant does not hold its writer");
#if RETURN_RECORDS
  /* The first tenure's hand-back is answered only now: its record stayed
   * open across the second request and its grant, and its answer's unit
   * ends it. */
  g_answer_later = false;
  expect(!rel_drained(), "the hand-back's record ended before its answer");
  answer_hand_back(0);
  expect(rel_drained() && atomic_load_explicit(&return_record(0)->done,
                                               memory_order_relaxed) == 1u,
         "the answer did not end the hand-back's record");
#endif
  end(2);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* rearm_under_revocation's window: the revocation that overtook the
 * CONFIRM_ACK, and a late waiter's push. */
static bool revoked_and_pushed_in_rearm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  expect(word() == HELD(1), "the CONFIRM_ACK's drain does not run under the "
                            "right and the guard alone");
  revoked();
  expect(word() == 1u && leaves() == 0,
         "the revocation took more than the right");
  g_window_word = word();
  (void)pushed_waiter();
  return true;
}

static void rearm_under_revocation(void) {
  first_writer_asks("rearm_under_revocation");
  write_answer(0);
  g_fuzz_hook = revoked_and_pushed_in_rearm_window;
  confirm_ack_at(0);
  expect(requests() == 1 && migrations() == 1u,
         "the re-arm asked for the waiter it found");
  /* The guard and both waiters' holds, the right withdrawn. */
  wake_read(0, g_window_word + 2u,
            "a wake read fewer holds than the drain's waiters");
  wake_read(1, g_window_word + 2u,
            "a wake read fewer holds than the drain's waiters");
  expect(leaves() == 0 && word() == 2u,
         "the grant shipped before its writers released");
  release();
  expect(leaves() == 0, "the grant shipped while a writer held its turn");
  release();
  shipped_to_other();
  expect(leaves() == 1 && word() == 0u,
         "the last release did not ship the grant once");
  end(2);
}
#endif

/* tester_hold_under_revocation: between the re-test and the take. */
static void revocation_under_tester_hold(void) {
#ifndef ARTS_RETENTION_PURGE
  revoked();
#endif
  release();
  expect(leaves() == 0, "the right left while the late writer's re-test held "
                        "it");
}

static void tester_hold_under_revocation(void) {
  first_writer_asks("tester_hold_under_revocation");
  grant_arrives(0);
  late_windows(NULL, revocation_under_tester_hold);
  (void)late_writer();
  expect(g_take_reached && g_fuzz_hook == NULL,
         "the late writer's take window was not reached");
  expect(requests() == 1, "the late writer asked");
  /* Its wake held its own hold, and the right had not left. */
#ifdef ARTS_RETENTION_PURGE
  wake_read(1, HELD(1),
            "the late writer woke on a word that does not hold its turn");
#else
  wake_read(1, 1u,
            "the late writer woke on a word that does not hold its turn");
#endif
  expect(g_wake[wake_of(1)].leaves == 0,
         "the right left before the late writer's wake");
  expect(leaves() == 0, "the right left before the late writer released");
  release();
#ifdef ARTS_RETENTION_PURGE
  expect(leaves() == 1, "the late writer's release did not hand the right "
                        "back");
#else
  shipped_to_other();
#endif
  expect(leaves() == 1 && word() == 0u,
         "the right did not leave once, at the late writer's release");
  expect(reuses() == 1u, "the late writer's serve did not count one local "
                         "reuse");
  end(2);
}

/* two_testers: a third writer parks between the serve and the give-back. */
static bool third_parks_before_give_back(void) {
  if (write_axis() != WRITE_AXIS_OPEN || parked() != 0u ||
      g_edts[1]->wakes != 1) {
    return false;
  }
  int before = requests();
  (void)late_writer();
  expect(write_axis() == WRITE_AXIS_OPEN && parked() == 1u &&
             requests() == before,
         "the third writer's claim did not lose to the open axis");
  return true;
}

static void two_testers(void) {
  first_writer_asks("two_testers");
  grant_arrives(0);
  unsigned int pre = word();
  g_fuzz_hook = third_parks_before_give_back;
  (void)late_writer();
  expect(g_fuzz_hook == NULL, "the give-back's window was not reached");
  expect(parked() == 0u && g_edts[2]->wakes == 1,
         "the third writer was left parked");
  expect(requests() == 1 && migrations() == 1u, "a tester asked");
  /* Two serves, one waiter each, in that order. */
  int w1 = wake_of(1);
  int w2 = wake_of(2);
  expect(w1 < w2 && g_wake[w1].reuse == g_reuse0 &&
             g_wake[w2].reuse == g_reuse0 + 1u,
         "the serves did not each take one waiter");
  wake_read(1, pre + 1u, "the first serve's wake did not read its hold");
  wake_read(2, pre + 2u, "the second serve's wake did not read its hold");
  expect(reuses() == 2u, "the serves did not count two local reuses");
  local_serves(2u, "the serves did not count two local hits");
  expect(word() == HELD(3), "the word does not hold the three writers");
  end(3);
}

/* tester_serves_two: a third writer parks between the re-test and the take. */
static void third_parks_before_take(void) {
  int before = requests();
  (void)late_writer();
  expect(write_axis() == WRITE_AXIS_OPEN && parked() == 2u &&
             requests() == before,
         "the third writer's claim did not lose to the open axis");
}

static void tester_serves_two(void) {
  first_writer_asks("tester_serves_two");
  grant_arrives(0);
  late_windows(NULL, third_parks_before_take);
  (void)late_writer();
  expect(g_take_reached && g_fuzz_hook == NULL,
         "the late writer's take window was not reached");
  expect(requests() == 1, "a writer asked");
  /* Both holds on the word before the first wake. */
  wake_read(1, g_pre + 2u, "a wake read fewer holds than the serve's waiters");
  wake_read(2, g_pre + 2u, "a wake read fewer holds than the serve's waiters");
  expect(g_wake[wake_of(1)].reuse == g_wake[wake_of(2)].reuse,
         "the two waiters were not served by one take");
  expect(reuses() == 2u, "the serve did not count two local reuses");
  local_serves(2u, "the serve did not count two local hits");
  expect(word() == HELD(3), "the word does not hold the three writers");
  end(3);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* unconfirmed_claim_loses: in the CONFIRM_ACK's re-arm window, a late writer
 * claims the cleared axis. */
static bool late_claim_in_confirm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  int before = requests();
  (void)late_writer();
  expect(requests() == before, "a claim won on the unconfirmed install and "
                               "asked");
  return true;
}

static void unconfirmed_claim_loses(void) {
  first_writer_asks("unconfirmed_claim_loses");
  write_answer(0);
  expect((int)word() < 0, "the install is not unconfirmed");
  (void)writer();
  expect(requests() == 1 && write_axis() == WRITE_AXIS_SENT && parked() == 2u &&
             g_nwakes == 0,
         "the writer refused by the unconfirmed install did not lose its "
         "claim to the request");
  g_fuzz_hook = late_claim_in_confirm_window;
  confirm_ack_at(0);
  expect(requests() == 1 && migrations() == 1u, "a second request left");
  /* Every wake read a confirmed word holding its waiter. */
  for (int i = 0; i < g_nwakes; i++) {
    expect((int)g_wake[i].word > 0 &&
               (g_wake[i].word & ARTS_GRANT_UNCONFIRMED) == 0u,
           "a waiter woke on an unconfirmed install");
  }
  /* The late writer served itself on the right and the guard; the drain
   * then added its two waiters' holds. */
  wake_read(2, HELD(2), "the late writer's wake did not read its hold");
  wake_read(0, HELD(4), "a drain's wake read fewer holds than its waiters");
  wake_read(1, HELD(4), "a drain's wake read fewer holds than its waiters");
  expect(reuses() == 1u, "the late writer's serve did not count one local "
                         "reuse");
  expect(word() == HELD(3), "the word does not hold the three writers");
  end(3);
}
#endif

#ifdef ARTS_RETENTION_PURGE
/* home_accept_race: the hand-back's acceptance, after the home's writer
 * re-tested 0 and before it commits its request. */
static void accept_before_commit(void) {
  expect(word() == 0u && !arts_home_grantreq_queue_pending(&g_db->pending_rw),
         "the home's writer did not refuse a word that possesses nothing");
  struct arts_db_grant_return_reply_s reply = {
      .cut = 0u, .token = 0u, .version = 0u, .ack = false, .credit = false};
  arts_db_grant_return_arrived(g_db, REQ, &reply);
  expect(word() == ARTS_GRANT_SEED_IDLE &&
             atomic_load_explicit(&g_db->grant_baton, memory_order_acquire) ==
                 0u,
         "the acceptance did not leave the home possessing, idle");
}

static void home_accept_race(void) {
  begin("home_accept_race", true);
  expect(word() == 0u, "the home possesses the right its creator holds");
  /* The writer the self front wakes destroys the block in its body and
   * completes: only the request's count, which the tail drops, and the
   * self-send's own are left, so the deleter may run only once the request's
   * body has returned. */
  g_wake_drops_ref = true;
  g_poison = true;
  late_windows(NULL, accept_before_commit);
  (void)writer();
  expect(g_take_reached && g_fuzz_hook == NULL,
         "the window between the re-test and the commit was not reached");
  expect(g_self_requests == 1 && requests() == 0 && migrations() == 1u,
         "the home's writer did not ask once, inline");
  /* Its own hold and the tail's. */
  wake_read(0, HELD(2), "the home's writer woke on another word");
  expect(g_at_delete.word == HELD(1),
         "the home did not hold its writer when the block went");
  expect(reuses() == 0u, "the home's writer counted a local reuse");
  end_dropped(1);
}
#endif

/* ---- the re-arm's loop: a merge of two, a second turn, a tester first ---- */

/* The re-arm's second look, after its merge gave the axis back: the stack
 * merged empty, the axis idle, nothing woken. */
static bool waiter_pushed_at_second_turn(void) {
  if (write_axis() != WRITE_AXIS_IDLE || parked() != 0u || g_nwakes != 0) {
    return false;
  }
  (void)pushed_waiter();
  return true;
}

/* rearm_merges_more's first window: two late waiters, then the second
 * turn's. */
static bool two_pushed_in_rearm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  g_window_word = word();
  (void)pushed_waiter();
  (void)pushed_waiter();
  g_fuzz_hook = waiter_pushed_at_second_turn;
  return true;
}

static void rearm_merges_more(void) {
  first_writer_asks("rearm_merges_more");
  g_fuzz_hook = two_pushed_in_rearm_window;
  grant_arrives(0);
  expect(g_nwakes == 4, "a waiter the re-arm merged was not woken");
  expect(requests() == 1 && migrations() == 1u,
         "the re-arm asked for the waiters it found");
  /* Every hold on the word before the first wake: RETAIN's drain adds one
   * per waiter beside the guard, PURGE's commit drain one per waiter but the
   * commit's own. */
#ifdef ARTS_RETENTION_PURGE
  unsigned int all = g_window_word + 3u;
#else
  unsigned int all = g_window_word + 4u;
#endif
  for (int e = 0; e < 4; e++) {
    wake_read(e, all, "a wake read fewer holds than the drain's waiters");
  }
  expect(word() == HELD(4), "the word does not hold the four writers");
  expect(reuses() == 0u, "the drain's waiters counted a local reuse");
  end(4);
}

/* tester_serves_before_rearm_claim: between the re-arm's look, which found
 * a waiter, and its claim, a late writer claims first and serves that waiter
 * with its own. */
static bool tester_before_rearm_claim(void) {
  if (write_axis() != WRITE_AXIS_IDLE || parked() != 1u || g_nwakes != 0) {
    return false;
  }
  int before = requests();
  (void)late_writer();
  expect(requests() == before && parked() == 0u &&
             write_axis() == WRITE_AXIS_IDLE && g_edts[1]->wakes == 1 &&
             g_edts[2]->wakes == 1,
         "the late writer did not serve the waiter the re-arm's look found");
  return true;
}

static bool waiter_then_tester_in_rearm_window(void) {
  if (!in_rearm_window()) {
    return false;
  }
  g_window_word = word();
  (void)pushed_waiter();
  g_fuzz_hook = tester_before_rearm_claim;
  return true;
}

static void tester_serves_before_rearm_claim(void) {
  first_writer_asks("tester_serves_before_rearm_claim");
  g_fuzz_hook = waiter_then_tester_in_rearm_window;
  grant_arrives(0);
  expect(requests() == 1 && migrations() == 1u, "a second request left");
  /* The late writer's serve: its hold and one more, before either wake. */
  wake_read(1, g_window_word + 2u,
            "a wake read fewer holds than the serve's waiters");
  wake_read(2, g_window_word + 2u,
            "a wake read fewer holds than the serve's waiters");
  expect(g_wake[wake_of(1)].reuse == g_wake[wake_of(2)].reuse,
         "the two waiters were not served by one take");
  /* Then the drain, its own chain alone. */
  expect(wake_of(0) > wake_of(1) && wake_of(0) > wake_of(2),
         "the drain woke its waiter before the late writer's serve");
#ifdef ARTS_RETENTION_PURGE
  wake_read(0, g_window_word + 2u, "the drain's wake read another word");
#else
  wake_read(0, g_window_word + 3u, "the drain's wake read another word");
#endif
  expect(word() == HELD(3), "the word does not hold the three writers");
  expect(reuses() == 2u, "the late writer's serve did not count two local "
                         "reuses");
  end(3);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* The CONFIRM_ACK answering the nth CONFIRM with the round's next owner,
 * OTHER, piggybacked. */
static void confirm_ack_piggyback(int nth) {
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           nth);
  struct arts_msg_grant_confirm_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.db_guid = c->db_guid;
  p.token = c->token;
  p.new_owner_rank = OTHER;
  p.new_owner_have = ARTS_GRANT_VERSION_NONE;
  p.new_owner_token = OTHER_TOKEN;
  p.home_token = ROUND_HOME_TOKEN;
  arts_handler_db_grant_confirm_ack(&p);
}

/* rearm_under_piggyback: the CONFIRM_ACK carries the next owner, and its
 * drain's re-arm window holds a late waiter (merged) or a late writer (its
 * own serve). */
static void rearm_under_piggyback(bool tester) {
  first_writer_asks(tester ? "rearm_under_piggyback (a tester)"
                           : "rearm_under_piggyback (a merge)");
  write_answer(0);
  g_fuzz_hook =
      tester ? late_writer_in_rearm_window : waiter_pushed_in_rearm_window;
  confirm_ack_piggyback(0);
  expect(requests() == 1 && migrations() == 1u, "a second request left");
  /* Every wake read the right and the guard still on the word: the
   * piggybacked revocation withdraws the right after the drain. */
  if (tester) {
    wake_read(1, g_window_word + 1u,
              "the late writer's wake did not read its hold");
  } else {
    wake_read(1, g_window_word + 2u,
              "a wake read fewer holds than the drain's waiters");
  }
  wake_read(0, g_window_word + 2u,
            "a wake read fewer holds than the drain's waiters");
  expect(g_window_word == HELD(1), "the drain's window is not under the right "
                                   "and the guard alone");
  /* The right withdrawn and the guard removed: the two holds alone, the
   * next owner published, nothing shipped. */
  expect(word() == 2u && leaves() == 0 &&
             g_db->cache.incoming_new_owner == OTHER,
         "the piggybacked revocation did not leave the two holds alone, its "
         "target published");
  release();
  expect(leaves() == 0, "the grant shipped while a writer held its turn");
  release();
  shipped_to_other();
  expect(leaves() == 1 && word() == 0u,
         "the last release did not ship the grant once");
  expect(reuses() == (tester ? 1u : 0u), "the local reuses are off");
  end(2);
}
static void rearm_under_piggyback_merge(void) { rearm_under_piggyback(false); }
static void rearm_under_piggyback_tester(void) { rearm_under_piggyback(true); }

/* ---- the home as the new owner ships on the tenure's count alone ---- */

/* REQ's ship answering the nth revocation it got, moving no payload: the
 * grant to the rank the revocation names, with the round's tokens. */
static void holder_ships(int nth) {
  const struct arts_msg_grant_invalidate_packet_s *iv =
      (const struct arts_msg_grant_invalidate_packet_s *)sent(
          MSG_DB_GRANT_INVALIDATE, nth);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.message_type = MSG_DB_GRANT_RESPONSE;
  m.hdr.header.rank = REQ;
  m.hdr.db_guid = iv->db_guid;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_cookie = iv->new_owner_rdzv.cookie;
  m.hdr.token = iv->new_owner_token;
  m.hdr.home_token = iv->home_token;
  m.hdr.number = iv->number + 1u;
  size_t size = grant_msg_trailer(&m, REQ);
  grant_expected();
  arts_handler_db_grant_response(&m, size);
}

/* The descriptor's deleter ran inside the ship's send. */
static int g_deleted_in_send;

/* Inside the ship's send to OTHER: OTHER installs and confirms (on another
 * thread in a run), which puts the baton down and drops the tenure's count,
 * and the program's last reference goes. */
static void other_confirms_inside_ship(void) {
  int i = g_nsent - 1;
  const struct arts_msg_grant_response_packet_s *r =
      (const struct arts_msg_grant_response_packet_s *)g_sent[i].buf;
  expect(g_sent[i].rank == (int)OTHER && r->token == OTHER_TOKEN,
         "the home's ship does not go to OTHER for its request");
  struct arts_msg_grant_confirm_packet_s c;
  memset(&c, 0, sizeof(c));
  c.header.rank = OTHER;
  c.db_guid = r->db_guid;
  c.token = r->token;
  c.home_token = r->home_token;
  c.number = r->number;
  arts_handler_db_grant_confirm(&c);
  expect(g_deleted == 0, "OTHER's CONFIRM dropped a count the tenure did "
                         "not take");
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  g_deleted_in_send = g_deleted;
}

/* The CONFIRM's advance, at its look<->put-down point, the home's own writer
 * woken: that writer releases, and OTHER's request queues and claims the
 * held baton. */
static bool other_asks_before_put_down(void) {
  if (g_nwakes != 1 || write_axis() != WRITE_AXIS_IDLE ||
      atomic_load_explicit(&g_db->grant_baton, memory_order_acquire) != 1u ||
      !arts_home_grantreq_queue_empty(&g_db->pending_rw)) {
    return false;
  }
  release();
  expect(word() == HELD(0), "the home's writer did not leave the right alone");
  struct arts_db_grant_request_args_s a = {
      .requester = OTHER,
      .db_guid = g_db->cache.db_guid,
      .rdzv = {.addr = 0x2000u, .key = 2u, .txid = 0x77u, .cookie = 0u},
      .have_version = ARTS_GRANT_VERSION_NONE,
      .token = OTHER_TOKEN,
  };
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_grant_request(g_db, &a);
  arts_shared_release(&pin);
  expect(atomic_load_explicit(&g_db->grant_baton, memory_order_acquire) == 2u &&
             arts_home_grantreq_queue_pending(&g_db->pending_rw),
         "OTHER's request did not queue behind the held baton");
  g_send_hook = other_confirms_inside_ship;
  g_send_hook_type = MSG_DB_GRANT_RESPONSE;
  return true;
}

/* home_ships_on_tenure_count: the home's own request revokes REQ, whose ship
 * makes the home the new owner; its inline CONFIRM's CONFIRM_ACK wakes the
 * home's writer and drops the request's count, and the CONFIRM's advance, on
 * the tenure's count alone, revokes the home for OTHER, whose request came at
 * its look: the revocation's body ships to OTHER.  Inside that send OTHER's
 * CONFIRM ends the tenure and the last reference goes, so the descriptor
 * goes there; no frame may touch it after. */
static void home_ships_on_tenure_count(void) {
  begin("home_ships_on_tenure_count", true);
  g_poison = true;
  g_deleted_in_send = 0;
  (void)writer();
  expect(g_self_requests == 1 && requests() == 0 &&
             count_sent(MSG_DB_GRANT_INVALIDATE) == 1 &&
             g_sent[sent_index(MSG_DB_GRANT_INVALIDATE, 0)].rank == (int)REQ,
         "the home's request did not revoke REQ");
  g_fuzz_hook = other_asks_before_put_down;
  holder_ships(0);
  expect(g_deleted_in_send == 1,
         "the descriptor did not go inside the ship's send");
  expect(count_sent(MSG_DB_GRANT_RESPONSE) == 1 &&
             count_sent(MSG_DB_GRANT_CONFIRM_ACK) == 1 &&
             g_sent[sent_index(MSG_DB_GRANT_CONFIRM_ACK, 0)].rank == (int)OTHER,
         "the ship and OTHER's CONFIRM_ACK did not leave once each");
  wake_read(0, HELD(2),
            "the home's writer did not wake under the right and the guard");
  expect(g_at_delete.word == 0u, "the right did not leave the home");
  end_dropped(1);
}
#endif

#ifdef ARTS_RETENTION_PURGE
/* ---- the PURGE home's self front, its re-arm window ---- */

/* The home's writer asked while REQ holds the right: its request waits on
 * the home's queue. */
static void home_writer_asks(const char *name) {
  begin(name, true);
  (void)writer();
  expect(g_self_requests == 1 && requests() == 0 && migrations() == 1u &&
             write_axis() == WRITE_AXIS_SENT && parked() == 1u &&
             word() == 0u &&
             arts_home_grantreq_queue_pending(&g_db->pending_rw),
         "the home's writer did not ask once, its request queued");
}

/* REQ's hand-back, accepted: the tail serves the home's request from its
 * queue's front. */
static void hand_back_accepted(void) {
  struct arts_db_grant_return_reply_s reply = {
      .cut = 0u, .token = 0u, .version = 0u, .ack = false, .credit = false};
  arts_db_grant_return_arrived(g_db, REQ, &reply);
}

static void home_claimer_held(void) {
  home_writer_asks("home_claimer_held");
  g_fuzz_hook = late_writer_in_rearm_window;
  hand_back_accepted();
  expect(requests() == 0 && migrations() == 1u && g_self_requests == 1,
         "a second request left");
  /* The window is under the tail's hold; the late writer's wake read its
   * own beside it, and the self front's drain then added its waiter's. */
  expect(g_window_word == HELD(1),
         "the self front's window is not under the tail's hold alone");
  wake_read(1, g_window_word + 1u,
            "the late writer's wake did not read its hold");
  wake_read(0, g_window_word + 2u, "the self front's wake read another word");
  expect(wake_of(1) < wake_of(0), "the self front woke its waiter before the "
                                  "late writer's own serve");
  expect(word() == HELD(2), "the home does not hold both writers");
  expect(tail_at_rest(), "the home's tail does not rest with the baton down, "
                         "its queue and latch empty");
  expect(reuses() == 1u, "the late writer's serve did not count one local "
                         "reuse");
  /* Every serve of the home's own acquisitions counts a local hit. */
  local_serves(2u, "the home's serves did not count two local hits");
  end(2);
}

static void home_rearm_held(void) {
  home_writer_asks("home_rearm_held");
  g_fuzz_hook = waiter_pushed_in_rearm_window;
  hand_back_accepted();
  expect(requests() == 0 && migrations() == 1u && g_self_requests == 1,
         "the re-arm asked for the waiter it found");
  expect(g_window_word == HELD(1),
         "the self front's window is not under the tail's hold alone");
  /* The self front's drain adds a hold per waiter beside the tail's. */
  wake_read(0, g_window_word + 2u,
            "a wake read fewer holds than the self front's waiters");
  wake_read(1, g_window_word + 2u,
            "a wake read fewer holds than the self front's waiters");
  expect(word() == HELD(2), "the home does not hold both writers");
  expect(tail_at_rest(), "the home's tail does not rest with the baton down, "
                         "its queue and latch empty");
  expect(reuses() == 0u, "the self front's waiters counted a local reuse");
  end(2);
}

/* home_accept_after_push: in the home's own request's body, between the push
 * on the queue and the baton's claim, REQ's hand-back is accepted: the
 * accepting tail serves the request from its queue's front. */
static bool accept_after_push(void) {
  if (write_axis() != WRITE_AXIS_SENT ||
      !arts_home_grantreq_queue_pending(&g_db->pending_rw) || word() != 0u) {
    return false;
  }
  hand_back_accepted();
  expect(g_edts[0]->wakes == 1 && word() == HELD(1) &&
             arts_home_grantreq_queue_empty(&g_db->pending_rw) &&
             atomic_load_explicit(&g_db->grant_baton, memory_order_acquire) ==
                 0u,
         "the accepting tail did not serve the home's request from its "
         "queue's front");
  return true;
}

static void home_accept_after_push(void) {
  begin("home_accept_after_push", true);
  expect(word() == 0u, "the home possesses the right its creator holds");
  g_fuzz_hook = accept_after_push;
  (void)writer();
  expect(g_self_requests == 1 && requests() == 0 && migrations() == 1u,
         "the home's writer did not ask once, inline");
  /* Its own hold and the tail's. */
  wake_read(0, HELD(2), "the home's writer woke on another word");
  /* The request's own claim then found the queue empty and put the baton
   * down. */
  expect(tail_at_rest(), "the home's tail does not rest with the baton down, "
                         "its queue and latch empty");
  expect(word() == HELD(1), "the home does not hold its writer");
  expect(reuses() == 0u, "the home's writer counted a local reuse");
  end(1);
}
#endif

static const struct {
  const char *name;
  void (*run)(void);
} k_scenarios[] = {
    {"claimer_held", claimer_held},
    {"rearm_held", rearm_held},
    {"claimer_left", claimer_left},
#ifdef ARTS_READ_SOURCE_OWNER
    {"rearm_under_revocation", rearm_under_revocation},
#endif
    {"tester_hold_under_revocation", tester_hold_under_revocation},
    {"two_testers", two_testers},
    {"tester_serves_two", tester_serves_two},
#ifdef ARTS_READ_SOURCE_OWNER
    {"unconfirmed_claim_loses", unconfirmed_claim_loses},
#endif
#ifdef ARTS_RETENTION_PURGE
    {"home_accept_race", home_accept_race},
#endif
    {"rearm_merges_more", rearm_merges_more},
    {"tester_serves_before_rearm_claim", tester_serves_before_rearm_claim},
#ifdef ARTS_READ_SOURCE_OWNER
    {"rearm_under_piggyback_merge", rearm_under_piggyback_merge},
    {"rearm_under_piggyback_tester", rearm_under_piggyback_tester},
    {"home_ships_on_tenure_count", home_ships_on_tenure_count},
#endif
#ifdef ARTS_RETENTION_PURGE
    {"home_claimer_held", home_claimer_held},
    {"home_rearm_held", home_rearm_held},
    {"home_accept_after_push", home_accept_after_push},
#endif
};

/* Every scenario the cell compiles, or only those named. */
int main(int argc, char **argv) {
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
  const size_t n = sizeof(k_scenarios) / sizeof(k_scenarios[0]);
  for (int a = 1; a < argc; a++) {
    size_t i = 0;
    while (i < n && strcmp(argv[a], k_scenarios[i].name) != 0) {
      i++;
    }
    if (i == n) {
      g_scenario = argv[a];
      fail("no such scenario in this cell");
    }
  }
  for (size_t i = 0; i < n; i++) {
    bool run = argc < 2;
    for (int a = 1; a < argc; a++) {
      run |= strcmp(argv[a], k_scenarios[i].name) == 0;
    }
    if (run) {
      k_scenarios[i].run();
    }
  }
  printf("PASS grant_late_writer\n");
  return 0;
}
