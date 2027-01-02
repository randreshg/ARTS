/* SPDX-License-Identifier: Apache-2.0
 *
 * A round a rank starts for answers it waits on owns one count on that
 * rank's descriptor, and its answers reach that descriptor through the token
 * its messages carry (coherence.h): the INV invalidation round, whose
 * INVALIDATEs carry the round's token (its count taken just before its ack
 * count is armed, dropped by the ack that ends the round, after the finish),
 * and, where the home revokes the write right, the baton's tenure, whose
 * messages carry the home token (its count taken by the claim that lifts the
 * baton off zero, carried across every pop of the tenure, dropped by the
 * put-down that ends it).  The invalidation round is the home's under the
 * HOME read source and, under OWNER, the round of whichever rank holds the
 * write grant, on that rank's cache.  An answer that finds the round's
 * descriptor retired takes the round's counting step and nothing else, and
 * the step that ends the round drops the count.  Every ack of an INVALIDATE
 * goes to the rank that sent the INVALIDATE.
 *
 * Pairing oracle.  Each scenario builds a descriptor whose control block
 * carries the test's one reference and a counting deleter, drives the round
 * through the real code (the publish that submits a release, the request
 * arrival that claims the baton, the answers' entries, the teardown sweep),
 * then drops its reference and requires the deleter to run exactly then: a
 * count left behind keeps it from running, a count dropped twice runs it
 * before.  The wire is stubbed: a message is captured, and its answer is
 * built from it, so every answer echoes the token its message carried.
 *
 * Scenarios.
 *   INV (every cell): a round ended by its last ack; acks on a retired
 *     descriptor, which decrement without a finish, the last dropping the
 *     count; a round re-armed inside the finish, which takes its own count;
 *     the sweep's row for an armed round; a sharer's
 *     ack, sent to the INVALIDATE's sender (a rank other than the block's
 *     home here) with the round's token, at once when the sharer holds no
 *     copy or purges a valid one, or, owed to a kill-marked fetch, kept with
 *     the sender's rank until the doomed reply sends it there, a later
 *     round's mark keeping its own sender's rank.
 *   INV under the OWNER read source: those rounds run on a rank that is not
 *     the block's home and holds the write grant, started by a writer's
 *     release, whose record in its EDT's queue the round's finish closes:
 *     the INVALIDATEs go to the ranks of that rank's list, which its grant
 *     brought, and carry its token, the home's among them over the wire;
 *     the release's hold is dropped by its record's continuation, at the
 *     last ack; on a retired descriptor the last ack leaves the round held
 *     and the record open, whose pin the queue's sweep releases; a release
 *     of another EDT pushed on the armed round is covered by the round the
 *     finish runs next, which serves the rank that read meanwhile; the
 *     sweep's row counts an armed round on a rank that is not the home.  The
 *     home's copy is a target like any other: the home, the block's creator,
 *     ships the grant with its own rank in the trailer, and the owner's
 *     INVALIDATE then purges the copy its create seeded and is acked over
 *     the wire to the owner.
 *   VAL and INV where the home revokes: a tenure that pops nothing; a tenure
 *     ended by its CONFIRM; a tenure carried across a second pop (HOME:
 *     the next INVALIDATE; OWNER: the CONFIRM_ACK's piggyback); a CONFIRM
 *     that trails the home's teardown, which puts the baton down and ends
 *     the tenure; the sweep's row for a held baton; the home token riding
 *     the holder's GRANT_RESPONSE, given by the INVALIDATE or, under OWNER,
 *     the CONFIRM_ACK's piggyback, and the new owner's CONFIRM (the
 *     one-sided pairing included).  The holder word: each CONFIRM's flip
 *     names the new owner and, under INV with the OWNER read source,
 *     advances the word's number by one, which the home then sends on a
 *     read's redirect; a tenure that pops nothing and a CONFIRM on a retired
 *     home leave the word as it was; on every other cell the word is the
 *     holder's rank and its number reads 0.
 *
 * PURE test: no arts_rt, no ports, no threads.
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
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The rank that holds the write grant runs the invalidation round, and a
 * release is a record in its EDT's queue, which is compiled in; the rank's
 * end never begins here. */
#define OWNER_ROUNDS 1
#define ARTS_EDT_QUEUE_RANK_END() false
#include "edt_queue.c"
#else
#define OWNER_ROUNDS 0
#endif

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
  printf("FAIL token_home_rounds_valinv: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL token_home_rounds_valinv: %s: the runtime aborted\n",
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
    printf("FAIL token_home_rounds_valinv: %s: %s reached\n", g_scenario,      \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
UNREACHED(arts_guid_kind_t arts_guid_get_kind(arts_guid_t g))
UNREACHED(void arts_db_free(void *ptr))
void arts_db_buf_ref_release_cb(void *arg) {
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}
UNREACHED(bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                                   uint64_t *k))
void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                          const void *s, uint64_t l, void (*cb)(void *),
                          void *arg) {
  (void)r;
  (void)a;
  (void)k;
  (void)t;
  (void)s;
  (void)l;
  cb(arg);
}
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
#if !OWNER_ROUNDS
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
static void slot_buf_free(void *p) { free(p); }
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  arts_shared_ptr_t h = arts_shared_slot_load(&cache->buffer);
  if (h != NULL || db_size == 0u) {
    arts_shared_release(&h);
    return false;
  }
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + db_size);
  b->cb = arts_shared_make(b, slot_buf_free);
  arts_shared_slot_store(&cache->buffer, b->cb);
  return true;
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

#if REVOKES
static void pairing_fire(void) {
  void *arg = g_expect_arg;
  g_expect_arg = NULL;
  if (arg == NULL) {
    fail("no expectation to fire");
  }
  g_expect_cb(arg);
}
#endif

/* ---- the wire: messages are captured, answers built from them ---- */

#define MAXSENT 16
static struct {
  int rank;
  unsigned int type;
  _Alignas(8) char buf[256];
} g_sent[MAXSENT];
static int g_nsent;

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
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  capture(rank, message, length, NULL, 0u);
}

/* GRANT_RESPONSE: its header, and behind it the trailer, which is the
 * sender's to free. */
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_fn)(void *)) {
  (void)offset;
  capture(rank, message, length, payload, size);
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

/* home: the block's home descriptor of a block `creator` made (REQ, or the
 * home itself, which then holds the write grant and its create's hold);
 * otherwise REQ's cache of it, a dependence's first touch.  The control block
 * holds the test's reference, which stands for the install's. */
static void begin_as(const char *name, bool home, unsigned int creator) {
  g_scenario = name;
  arts_global_rank_id = home ? HOME : REQ;
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->db_type = ARTS_DB;
  arts_db_init_kind_t kind = ARTS_DB_INIT_STUB;
  if (home) {
    kind = creator == HOME ? ARTS_DB_INIT_CREATOR_HOME : ARTS_DB_INIT_HOME_RECV;
  }
  arts_db_cache_init(&g_db->cache, GUID_SIZED, home ? SIZE : 0u, kind, creator);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)GUID_SIZED);
  g_deleted = 0;
  g_nsent = 0;
  g_wakes = 0;
  g_nedts = 0;
  g_expect_arg = NULL;
}

static void begin(const char *name, bool home) { begin_as(name, home, REQ); }

/* The block's retire, as the route table's: its control block's tag goes. */
static void retire(void) { arts_shared_set_tag(g_db->self_cb, 0u); }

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
    struct arts_db_buffer_s *b = arts_db_buf_from_data(g_edts[i]->acq[0].ptr);
    if (b != NULL) {
      arts_shared_ptr_t held = b->cb;
      arts_shared_release(&held);
    }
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

/* A GRANT_RESPONSE as its shipper sends it: the header, then the cell's
 * trailer and nothing after it: a version map with no entry (its count field
 * alone), or under INV with the OWNER read source one rank word per word of
 * a rank list of the run, which the header counts, holding the shipper's
 * list with the shipper. */
struct grant_msg {
  struct arts_msg_grant_response_packet_s hdr;
#if OWNER_ROUNDS
  struct arts_msg_rank_word_s words[1];
#else
  uint32_t map[2];
#endif
};
/* The trailer of a grant `shipper` ships after serving the ranks of `served`,
 * and the message's size. */
static size_t grant_msg_trailer(struct grant_msg *m, unsigned int shipper,
                                uint64_t served) {
#if OWNER_ROUNDS
  if ((arts_global_rank_count + 63u) / 64u != 1u) {
    fail("the unit's grant carries one rank word");
  }
  m->hdr.trailer_count = 1u;
  m->words[0].bits = served | ((uint64_t)1 << shipper);
#else
  (void)shipper;
  (void)served;
  m->hdr.trailer_count = 0u;
#endif
  return sizeof(*m);
}

#ifdef ARTS_VALIDITY_INV
/* ===== the invalidation round ========================================== */

/* The round of the rank the scenario plays: the home's under the HOME read
 * source, the cache's under OWNER. */
static struct arts_db_inv_round_s *the_round(void) {
#ifdef ARTS_READ_SOURCE_HOME
  return &g_db->round;
#else
  return &g_db->cache.round;
#endif
}

/* The sharer's ack to the nth INVALIDATE, echoing its round token. */
static void ack(int nth) {
  int i = sent_index(MSG_DB_INV_INVALIDATE, nth);
  const struct arts_msg_inv_invalidate_packet_s *inv =
      (const struct arts_msg_inv_invalidate_packet_s *)g_sent[i].buf;
  if (inv->round_token != arts_db_token(g_db)) {
    fail("an INVALIDATE does not carry the round's token");
  }
#ifdef ARTS_READ_SOURCE_HOME
  if (inv->version != atomic_load_explicit(&g_db->hver, memory_order_relaxed)) {
    fail("an INVALIDATE does not carry the version the home published");
  }
#endif
  struct arts_msg_inv_invalidate_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_INV_INVALIDATE_ACK;
  p.header.rank = (unsigned int)g_sent[i].rank;
  p.db_guid = inv->db_guid;
  p.round_token = inv->round_token;
  arts_handler_db_inv_invalidate_ack(&p);
}

static uint32_t acks_out(void) {
  return atomic_load_explicit(&the_round()->round_acks, memory_order_relaxed);
}

static uintptr_t round_word(void) {
  return atomic_load_explicit(&the_round()->round_queue, memory_order_relaxed);
}

#ifdef ARTS_READ_SOURCE_HOME
/* A data-less release of `releaser` reaching the home: the publish body
 * submits its entry to the round. */
static void release_at_home(unsigned int releaser, uint64_t version) {
  struct arts_db_publish_args_s a = {
      .releaser = releaser,
      .db_guid = GUID_SIZED,
      .version = version,
      .cut = 0u,
      .data_size = 0u,
      .rdzv_txid = 0u,
      .rdzv_cookie = 0u,
      .returns_grant = 0u,
      .token = 0x7000u + releaser,
  };
  arts_handler_db_publish(g_db, &a);
}

static void round_last_ack(void) {
  begin("a round ended by its last ack drops its count once", true);
  arts_rank_bitset_set(&g_db->roster, 1u);
  arts_rank_bitset_set(&g_db->roster, 2u);
  release_at_home(3u, 1u);
  if (acks_out() != 2u || count_sent(MSG_DB_INV_INVALIDATE) != 2) {
    fail("the round did not arm for its two sharers");
  }
  ack(0);
  if (count_sent(MSG_DB_PUBLISH_ACK) != 0 || round_word() == 0u) {
    fail("the round ended before its last ack");
  }
  ack(1);
  if (acks_out() != 0u || round_word() != 0u ||
      count_sent(MSG_DB_PUBLISH_ACK) != 1) {
    fail("the last ack did not finish the round");
  }
  end(0);
}

static void round_retired(void) {
  begin("acks on a retired home decrement without a finish", true);
  arts_rank_bitset_set(&g_db->roster, 1u);
  arts_rank_bitset_set(&g_db->roster, 2u);
  release_at_home(3u, 1u);
  retire();
  ack(0);
  if (acks_out() != 1u) {
    fail("an ack on a retired home took no step");
  }
  ack(1);
  /* The round's count went with the last step; the round itself is left as
   * the teardown finds it: held, its batch the destructor's. */
  if (acks_out() != 0u || round_word() == 0u ||
      count_sent(MSG_DB_PUBLISH_ACK) != 0) {
    fail("a retired home's round was finished");
  }
  end(0);
}

static void round_rearmed(void) {
  begin("a round re-armed inside the finish takes its own count", true);
  arts_rank_bitset_set(&g_db->roster, 1u);
  arts_rank_bitset_set(&g_db->roster, 2u);
  release_at_home(2u, 1u); /* retires rank 1's copy; rank 2 stays a sharer */
  release_at_home(3u, 2u); /* queued behind the held round */
  if (count_sent(MSG_DB_INV_INVALIDATE) != 1) {
    fail("a release behind the held round ran a round of its own");
  }
  ack(0);
  /* The finish woke rank 2, took rank 3's release and armed its round, which
   * retires rank 2's copy. */
  if (count_sent(MSG_DB_PUBLISH_ACK) != 1 ||
      count_sent(MSG_DB_INV_INVALIDATE) != 2 || acks_out() != 1u) {
    fail("the finish did not run the queued release's round");
  }
  ack(1);
  if (count_sent(MSG_DB_PUBLISH_ACK) != 2 || round_word() != 0u) {
    fail("the second round did not finish");
  }
  end(0);
}

static void round_swept(void) {
  begin("the sweep drops an armed round's count", true);
  arts_rank_bitset_set(&g_db->roster, 1u);
  release_at_home(2u, 1u);
  if (acks_out() != 1u) {
    fail("the round did not arm");
  }
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

#endif /* ARTS_READ_SOURCE_HOME */

#if OWNER_ROUNDS
/* ---- the round of the rank that holds the write grant ---- */

#define RANK_BIT(r) ((uint64_t)1 << (r))

/* The EDTs whose queues hold the scenarios' release records, each with its
 * install's count and its runnable phase's; an EDT and its queue block go at
 * its last count. */
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;
#define QEDTS 2
static struct arts_edt_s *g_qedt[QEDTS];
static int g_qedt_freed[QEDTS];
static void qedt_deleter(void *p) {
  for (int i = 0; i < QEDTS; i++) {
    if (p == g_qedt[i]) {
      g_qedt_freed[i]++;
      arts_edt_queue_free(g_qedt[i]->q);
      free(p);
      return;
    }
  }
  fail("an EDT's deleter ran on another object");
}
static void qedt_begin(int i) {
  g_qedt[i] = (struct arts_edt_s *)calloc(1, sizeof(*g_qedt[i]));
  g_qedt[i]->edt_type = ARTS_EDT_CPU;
  g_qedt[i]->self_cb = arts_shared_make(g_qedt[i], qedt_deleter);
  (void)arts_shared_copy(g_qedt[i]->self_cb);
  g_qedt_freed[i] = 0;
}
/* The EDT's last two counts go, the install's last. */
static void qedt_counts_go(int i, bool phase) {
  if (phase) {
    arts_shared_ptr_t r = g_qedt[i]->self_cb;
    arts_shared_release(&r);
  }
  if (g_qedt_freed[i] != 0) {
    fail("an EDT went before its install's count");
  }
  arts_shared_ptr_t h = g_qedt[i]->self_cb;
  arts_shared_release(&h);
  if (g_qedt_freed[i] != 1) {
    fail("an EDT's queue kept a count on it");
  }
}
/* The EDT ends, every record of its queue closed: its END claim puts the
 * runnable phase's count down. */
static void qedt_end(int i) {
  arts_current_edt = g_qedt[i];
  bool never_cut = arts_edt_queue_end(g_qedt[i]->q);
  arts_current_edt = NULL;
  qedt_counts_go(i, never_cut);
}
/* The EDT as the run's end leaves it, a record still open: the queue's sweep
 * releases what that record holds, its pin on the descriptor and its count on
 * the EDT. */
static void qedt_swept(int i) {
  arts_edt_queue_sweep(g_qedt[i]->q);
  qedt_counts_go(i, true);
}

/* The record the EDT's release left in its queue. */
static struct arts_edt_queue_entry_s *release_record(int i) {
  struct arts_edt_queue_entry_s *e =
      g_qedt[i]->q == NULL
          ? NULL
          : atomic_load_explicit(&g_qedt[i]->q->first, memory_order_relaxed);
  if (e == NULL || e->obj != GUID_SIZED ||
      e->u.cut.site != ARTS_CUT_INV_ROUND) {
    fail("a release left no round record on its block in its EDT's queue");
  }
  return e;
}
static bool release_open(int i) {
  struct arts_edt_queue_entry_s *e = release_record(i);
  return atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) == 0u &&
         atomic_load_explicit(&e->u.cut.due, memory_order_relaxed) == 1u &&
         e->u.cut.q.held.pin != NULL;
}
static bool release_closed(int i) {
  struct arts_edt_queue_entry_s *e = release_record(i);
  return atomic_load_explicit(&e->stage, memory_order_relaxed) ==
             ARTS_EDT_QUEUE_RETIRED &&
         atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) == 1u &&
         e->u.cut.q.held.pin == NULL;
}

static uint64_t list(void) {
  return atomic_load_explicit(&g_db->cache.served.words[0],
                              memory_order_acquire);
}
static unsigned int holds(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
}

/* `writers` writers of REQ ask, once, and the grant arrives from the home,
 * which served the ranks of `served`; the home's CONFIRM_ACK wakes them.
 * REQ then holds the grant with their holds, its list the home and those
 * ranks, without its own. */
static void owner_takes_grant(uint64_t served, int writers) {
  for (int w = 0; w < writers; w++) {
    acquire(DB_MODE_RW);
  }
  if (count_sent(MSG_DB_GRANT_REQUEST) != 1) {
    fail("the rank's writers did not ask once");
  }
  const struct arts_msg_grant_request_packet_s *w =
      (const struct arts_msg_grant_request_packet_s *)sent(MSG_DB_GRANT_REQUEST,
                                                           0);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.rank = HOME;
  m.hdr.db_guid = w->db_guid;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_cookie = w->rdzv.cookie;
  m.hdr.token = w->token;
  m.hdr.home_token = FOREIGN_HOME_TOKEN;
  size_t size = grant_msg_trailer(&m, HOME, served | RANK_BIT(REQ));
  arts_handler_db_grant_response(&m, size);
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           0);
  struct arts_msg_grant_confirm_ack_packet_s ca;
  memset(&ca, 0, sizeof(ca));
  ca.db_guid = c->db_guid;
  ca.token = c->token;
  ca.new_owner_rank = ARTS_NO_PENDING_OWNER;
  ca.new_owner_have = ARTS_GRANT_VERSION_NONE;
  arts_handler_db_grant_confirm_ack(&ca);
  if (g_wakes != writers ||
      holds() != (ARTS_GRANT_OWN | (unsigned int)writers) ||
      list() != (served | RANK_BIT(HOME))) {
    fail("the rank does not hold the grant with its writers' holds and the "
         "list its grant brought, without its own rank");
  }
}

/* A writer's release of its hold, through the arm, as its EDT's. */
static void owner_releases(int i) {
  arts_current_edt = g_qedt[i];
  arts_db_release_rw(&g_db->cache, NULL);
  arts_current_edt = NULL;
}

/* The round's INVALIDATEs so far went to exactly the ranks of `targets`, one
 * each, from this rank, and nothing was published to the home. */
static void round_targeted(uint64_t targets) {
  uint64_t seen = 0u;
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type != MSG_DB_INV_INVALIDATE) {
      continue;
    }
    const struct arts_msg_inv_invalidate_packet_s *inv =
        (const struct arts_msg_inv_invalidate_packet_s *)g_sent[i].buf;
    if ((seen & RANK_BIT(g_sent[i].rank)) != 0u || inv->header.rank != REQ ||
        inv->db_guid != GUID_SIZED) {
      fail("a rank was sent two INVALIDATEs, or one not this rank's");
    }
    seen |= RANK_BIT(g_sent[i].rank);
  }
  if (seen != targets) {
    fail("the round's INVALIDATEs did not go to the ranks its list named");
  }
  if (count_sent(MSG_DB_PUBLISH) != 0 || count_sent(MSG_DB_PUBLISH_ACK) != 0) {
    fail("a release published to the home");
  }
}

/* The grant brought REQ a list of two ranks, the home among them.  Its
 * writer's release runs REQ's round: an INVALIDATE to each, over the wire,
 * with REQ's token, the list left empty, the record open and the hold still
 * counted.  The first ack ends nothing; the last closes the record, whose
 * continuation drops the hold, ends the round and drops its count. */
static void owner_round_last_ack(void) {
  begin("an owner's round ended by its last ack closes its release and "
        "drops its count once",
        false);
  owner_takes_grant(RANK_BIT(2u), 1);
  qedt_begin(0);
  owner_releases(0);
  round_targeted(RANK_BIT(HOME) | RANK_BIT(2u));
  if (acks_out() != 2u || list() != 0u ||
      count_sent(MSG_DB_INV_INVALIDATE_ACK)) {
    fail("the round did not take its list and arm for its two acks, none "
         "counted before it arrives");
  }
  if (!release_open(0) || holds() != ARTS_GRANT_SEED_HOLDING) {
    fail("the release's record closed, or its hold went, before the round's "
         "acks");
  }
  ack(0);
  if (round_word() == 0u || !release_open(0) ||
      holds() != ARTS_GRANT_SEED_HOLDING) {
    fail("the round ended before its last ack");
  }
  ack(1);
  if (acks_out() != 0u || round_word() != 0u || !release_closed(0) ||
      holds() != ARTS_GRANT_SEED_IDLE) {
    fail("the last ack did not finish the round and close the release, "
         "dropping its hold");
  }
  qedt_end(0);
  end(1);
}

/* Acks on a retired descriptor take the counting step alone: the last drops
 * the round's count and finishes nothing, so the round is left held and the
 * release's record open, its hold still counted.  The record's pin is the
 * queue's, which the end's sweep of the queue releases. */
static void owner_round_retired(void) {
  begin("acks on a retired owner decrement without a finish", false);
  owner_takes_grant(RANK_BIT(2u), 1);
  qedt_begin(0);
  owner_releases(0);
  retire();
  ack(0);
  if (acks_out() != 1u) {
    fail("an ack on a retired owner took no step");
  }
  ack(1);
  if (acks_out() != 0u || round_word() == 0u || !release_open(0) ||
      holds() != ARTS_GRANT_SEED_HOLDING) {
    fail("a retired owner's round was finished");
  }
  qedt_swept(0);
  end(1);
}

/* Rank 3's read, redirected by the home to REQ, the holder: REQ records the
 * reader in its list and serves it. */
static void owner_serves(unsigned int reader) {
  struct arts_db_inv_redirect_args_s a = {
      .requester = reader,
      .number = 1u,
      .db_guid = GUID_SIZED,
      .rdzv = {.addr = 0x2000u, .key = 2u, .txid = 0x77u, .cookie = 0x3000u},
      .token = 0x9900u + reader,
  };
  int delivers = count_sent(MSG_DB_INV_DELIVER);
  arts_handler_db_inv_redirect(g_db, &a);
  if (count_sent(MSG_DB_INV_DELIVER) != delivers + 1 ||
      (list() & RANK_BIT(reader)) == 0u) {
    fail("the holder did not serve the redirected read and record its "
         "reader");
  }
}

/* A second writer's release reaches the round while it is armed: it is pushed
 * and sends nothing.  The last ack's finish closes the first release, takes
 * the second and runs its round, over the rank that read meanwhile, which
 * arms again and takes a count of its own; the first round's count goes with
 * its ack's frame.  The second round's ack closes the second release. */
static void owner_round_rearmed(void) {
  begin("an owner's round re-armed inside the finish takes its own count",
        false);
  owner_takes_grant(0u, 2);
  qedt_begin(0);
  qedt_begin(1);
  owner_releases(0);
  round_targeted(RANK_BIT(HOME));
  owner_serves(3u);
  owner_releases(1);
  if (count_sent(MSG_DB_INV_INVALIDATE) != 1 || !release_open(0) ||
      !release_open(1) || holds() != (ARTS_GRANT_OWN | 2u)) {
    fail("a release behind the armed round ran a round of its own, or closed "
         "before one covered it");
  }
  ack(0);
  round_targeted(RANK_BIT(HOME) | RANK_BIT(3u));
  if (!release_closed(0) || !release_open(1) || acks_out() != 1u ||
      holds() != ARTS_GRANT_SEED_HOLDING || list() != 0u) {
    fail("the finish did not close the first release and run the queued "
         "release's round over the rank served since");
  }
  ack(1);
  if (!release_closed(1) || round_word() != 0u ||
      holds() != ARTS_GRANT_SEED_IDLE) {
    fail("the second round did not finish");
  }
  qedt_end(0);
  qedt_end(1);
  end(2);
}

/* The sweep's row for an armed round, on the cache of a rank that is not the
 * block's home; the record's pin is the queue's sweep's. */
static void owner_round_swept(void) {
  begin("the sweep drops an armed round's count on a rank that is not the "
        "home",
        false);
  owner_takes_grant(0u, 1);
  qedt_begin(0);
  owner_releases(0);
  if (acks_out() != 1u || g_db->home_initialized) {
    fail("the round did not arm on a cache that is no home");
  }
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  qedt_swept(0);
  end(1);
}

/* The home's copy is a target of the owner's round like any other.  The
 * home, the block's creator, holds the grant and the copy its create seeded;
 * its writer releases and a revocation names REQ, so it ships, its own rank
 * in the trailer and no other.  REQ's round then sends the home an INVALIDATE
 * over the wire: the copy is purged and the ack leaves, over the wire, for
 * REQ, the INVALIDATE's sender, with the round's token. */
static uint32_t read_axis(void);
static void sharer_acked(int nth, unsigned int to, uint64_t token);
static void round_home_sharer(void) {
  begin_as("the home's copy is retired by the owner's INVALIDATE over the "
           "wire, acked to the owner",
           true, HOME);
  if (holds() != ARTS_GRANT_SEED_HOLDING || read_axis() != INV_RO_VALID) {
    fail("the creator's home does not hold the grant and a valid copy");
  }
  arts_db_grant_release_commit(&g_db->cache);
  struct arts_db_grant_invalidate_args_s inv = {
      .db_guid = GUID_SIZED,
      .new_owner_rank = REQ,
      .new_owner_rdzv = {0, 0, 0, 0},
      .new_owner_have = ARTS_GRANT_VERSION_NONE,
      .new_owner_token = 0x9000u + REQ,
      .home_token = arts_db_token(g_db),
  };
  arts_handler_db_grant_invalidate(g_db, &inv);
  int i = sent_index(MSG_DB_GRANT_RESPONSE, 0);
  const struct grant_msg *ship = (const struct grant_msg *)g_sent[i].buf;
  if (g_sent[i].rank != (int)REQ || ship->hdr.trailer_count != 1u ||
      ship->words[0].bits != RANK_BIT(HOME) || holds() != 0u) {
    fail("the home did not ship the grant with its own rank, alone, in the "
         "trailer");
  }
  if (read_axis() != INV_RO_VALID) {
    fail("the ship retired the shipper's copy");
  }
  int before = g_nsent;
  arts_handler_db_inv_invalidate(g_db, REQ, FOREIGN_ROUND_TOKEN, 0u);
  if (read_axis() != INV_RO_IDLE) {
    fail("the owner's INVALIDATE did not purge the home's copy");
  }
  if (g_nsent != before + 1) {
    fail("the home's ack did not leave as one message");
  }
  sharer_acked(0, REQ, FOREIGN_ROUND_TOKEN);
  end(0);
}
#endif /* OWNER_ROUNDS */

/* ---- the sharer's ack ---- */

/* The handler takes the INVALIDATE's sender as it came, and every ack of the
 * INVALIDATE goes to that rank.  The senders here are ranks other than the
 * block's home, which the block's name resolves to, and other than the
 * sharer. */
#define SENDER 2u
#define LATER_SENDER 3u

static uint32_t read_axis(void) {
  return INV_CACHE_RO(
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed));
}

/* The sharer's nth ack: the nth to leave, to `to`, naming the block and
 * echoing `token`. */
static void sharer_acked(int nth, unsigned int to, uint64_t token) {
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != nth + 1) {
    fail("an ack the sharer owes did not leave once");
  }
  int i = sent_index(MSG_DB_INV_INVALIDATE_ACK, nth);
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)g_sent[i].buf;
  if (g_sent[i].rank != (int)to) {
    fail("an ack left for another rank than its INVALIDATE's sender");
  }
  if (a->round_token != token || a->db_guid != GUID_SIZED) {
    fail("an ack does not echo its round's token or name the block");
  }
}

/* The home's reply to the sharer's nth read request, with no one-sided
 * payload. */
static void reply(int nth) {
  const struct arts_msg_inv_request_packet_s *r =
      (const struct arts_msg_inv_request_packet_s *)sent(MSG_DB_INV_REQUEST,
                                                         nth);
  struct arts_msg_inv_deliver_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = r->db_guid;
  p.data_size = SIZE;
  p.rdzv_cookie = r->rdzv.cookie;
  p.token = r->token;
  arts_handler_db_inv_deliver(&p, sizeof(p));
}

/* A sharer that holds no copy, and one whose valid copy the INVALIDATE
 * purges, ack at once, each to its INVALIDATE's sender with that round's
 * token. */
static void sharer_acks_at_once(void) {
  begin("a sharer acks at once to the INVALIDATE's sender with the round's "
        "token",
        false);
  if (read_axis() != INV_RO_IDLE) {
    fail("the sharer starts with a copy or a fetch");
  }
  arts_handler_db_inv_invalidate(g_db, SENDER, FOREIGN_ROUND_TOKEN, 0u);
  sharer_acked(0, SENDER, FOREIGN_ROUND_TOKEN);
  acquire(DB_MODE_RO);
  reply(0);
  if (read_axis() != INV_RO_VALID) {
    fail("the reply left no valid copy");
  }
  arts_handler_db_inv_invalidate(g_db, LATER_SENDER, FOREIGN_ROUND_TOKEN + 64u,
                                 0u);
  if (read_axis() != INV_RO_IDLE) {
    fail("the INVALIDATE did not purge the valid copy");
  }
  sharer_acked(1, LATER_SENDER, FOREIGN_ROUND_TOKEN + 64u);
  end(1);
}

/* This rank's buffer, at `version`. */
static void slot_version(uint64_t version) {
  (void)arts_db_buf_ensure(&g_db->cache, SIZE);
  arts_shared_ptr_t h = arts_shared_slot_load(&g_db->cache.buffer);
  atomic_store_explicit(
      &((struct arts_db_buffer_s *)arts_shared_get(h))->version, version,
      memory_order_relaxed);
  arts_shared_release(&h);
}
static bool slot_empty(void) {
  arts_shared_ptr_t h = arts_shared_slot_load(&g_db->cache.buffer);
  const bool empty = h == NULL;
  arts_shared_release(&h);
  return empty;
}

/* The slot of a sharer whose copy an INVALIDATE ends: a copy older than the
 * version the INVALIDATE names goes, one at it stays; and that of a marked
 * fetch goes behind its one serve and the ack it owes. */
static void retired_copy_leaves_slot(void) {
  begin("a copy older than its round leaves the slot, one at its version stays",
        false);
  acquire(DB_MODE_RO);
  slot_version(2u);
  reply(0);
  arts_handler_db_inv_invalidate(g_db, SENDER, FOREIGN_ROUND_TOKEN, 2u);
  if (read_axis() != INV_RO_IDLE || slot_empty()) {
    fail("a copy at its round's version left the slot, or stayed valid");
  }
  acquire(DB_MODE_RO);
  reply(1);
  arts_handler_db_inv_invalidate(g_db, SENDER, FOREIGN_ROUND_TOKEN + 64u, 3u);
  if (read_axis() != INV_RO_IDLE || !slot_empty()) {
    fail("a copy older than its round stayed in the slot");
  }
  acquire(DB_MODE_RO);
  slot_version(3u);
  arts_handler_db_inv_invalidate(g_db, SENDER, FOREIGN_ROUND_TOKEN + 128u, 4u);
  if (slot_empty()) {
    fail("an INVALIDATE emptied the slot of a rank whose fetch is out");
  }
  reply(2);
  if (read_axis() != INV_RO_IDLE || !slot_empty() ||
      count_sent(MSG_DB_INV_INVALIDATE_ACK) != 3) {
    fail("a marked fetch's copy outlived its one serve");
  }
  end(3);
}

/* The sharer's fetch out meets an INVALIDATE: it is kill-marked, and the ack
 * is owed, so none leaves. */
static void sharer_marked(unsigned int sender, uint64_t token) {
  int before = count_sent(MSG_DB_INV_INVALIDATE_ACK);
  arts_handler_db_inv_invalidate(g_db, sender, token, 0u);
  if (read_axis() != INV_RO_REQ_KILL) {
    fail("the INVALIDATE did not kill-mark the fetch out");
  }
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != before) {
    fail("an ack owed to a kill-marked fetch left at once");
  }
}

/* The kill-marked fetch's reply (here the home's) serves its reader, purges
 * the copy and sends the owed ack to the INVALIDATE's sender with the round's
 * token.  A block runs one round at a time, so the next round's INVALIDATE
 * follows that ack; when it marks a later fetch, the ack goes to its own
 * sender. */
static void sharer_owed_deliver(void) {
  begin("a kill-marked fetch's reply sends the owed ack to the INVALIDATE's "
        "sender with the round's token",
        false);
  acquire(DB_MODE_RO);
  sharer_marked(SENDER, FOREIGN_ROUND_TOKEN);
  reply(0);
  if (read_axis() != INV_RO_IDLE) {
    fail("the doomed reply did not purge the copy");
  }
  sharer_acked(0, SENDER, FOREIGN_ROUND_TOKEN);
  acquire(DB_MODE_RO);
  sharer_marked(LATER_SENDER, FOREIGN_ROUND_TOKEN + 64u);
  reply(1);
  sharer_acked(1, LATER_SENDER, FOREIGN_ROUND_TOKEN + 64u);
  end(2);
}

#endif /* ARTS_VALIDITY_INV */

#if REVOKES
/* ===== the baton's tenure ============================================== */

static const struct arts_rdzv_landing_s g_no_landing = {0};

static uint64_t requester_token(unsigned int rank) { return 0x9000u + rank; }

/* A write request of `rank` reaching the home: queued, then the claim. */
static void request_at_home(unsigned int rank) {
  arts_home_grantreq_queue_push(&g_db->pending_rw, rank, &g_no_landing,
                                ARTS_GRANT_VERSION_NONE, requester_token(rank));
  arts_db_grant_request_arrived(&g_db->cache, g_db, rank);
}

static uint64_t baton(void) {
  return atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed);
}

static unsigned int holder(void) {
  return arts_db_holder_rank(
      atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed));
}

/* The holder word names `rank` in the tenure `flips` CONFIRMs of this home
 * came to, from the 0 the descriptor starts with. */
static bool holder_is(unsigned int rank, unsigned int flips) {
  unsigned int word =
      atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed);
  return word == arts_db_holder_word(rank, flips) &&
         arts_db_holder_rank(word) == rank &&
         arts_db_holder_number(word) == flips;
}

#if OWNER_ROUNDS
/* A read request of `reader` at the home is sent on to the rank the word
 * names, with the word's number. */
static void redirected_with_number(unsigned int reader, unsigned int to,
                                   unsigned int number) {
  struct arts_db_inv_request_args_s a = {
      .requester = reader,
      .db_guid = GUID_SIZED,
      .mode = DB_MODE_RO,
      .rdzv = {.addr = 0x2000u, .key = 2u, .txid = 0x77u, .cookie = 0x3000u},
      .token = 0x9900u + reader,
  };
  int before = g_nsent;
  arts_handler_db_inv_request(g_db, &a);
  const struct arts_msg_inv_redirect_packet_s *r =
      (const struct arts_msg_inv_redirect_packet_s *)g_sent[g_nsent - 1].buf;
  if (g_nsent != before + 1 ||
      g_sent[g_nsent - 1].type != MSG_DB_INV_REDIRECT ||
      g_sent[g_nsent - 1].rank != (int)to || r->requester != reader ||
      r->number != number || r->token != 0x9900u + reader) {
    fail("the home did not send the read on to the holder its word names, "
         "with the word's number");
  }
}
#endif

static const struct arts_msg_grant_invalidate_packet_s *invalidate(int nth) {
  return (const struct arts_msg_grant_invalidate_packet_s *)sent(
      MSG_DB_GRANT_INVALIDATE, nth);
}

/* The new owner's CONFIRM once it installed, built from what the round sent
 * it: its own token, the transfer's home token and its tenure, one after the
 * holder's that the order was sent under. */
static void confirm(unsigned int new_owner, uint64_t token, uint64_t home_token,
                    unsigned int number) {
  struct arts_msg_grant_confirm_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_GRANT_CONFIRM;
  p.header.rank = new_owner;
  p.db_guid = GUID_SIZED;
  p.token = token;
  p.home_token = home_token;
  p.number = number + 1u;
  arts_handler_db_grant_confirm(&p);
}

static void confirm_round(int nth) {
  const struct arts_msg_grant_invalidate_packet_s *i = invalidate(nth);
  if (i->home_token != arts_db_token(g_db) ||
      i->new_owner_token != requester_token(i->new_owner_rank)) {
    fail("an INVALIDATE does not carry the transfer's tokens");
  }
  if (i->number != arts_db_holder_number(atomic_load_explicit(
                       &g_db->rw_holder, memory_order_relaxed))) {
    fail("an INVALIDATE does not carry its holder's tenure");
  }
  confirm(i->new_owner_rank, i->new_owner_token, i->home_token, i->number);
}

static void tenure_pops_nothing(void) {
  /* The claim of a request an earlier tenure already served: it lifts the
   * baton off zero and finds the FIFO empty. */
  begin("a tenure that pops nothing drops its count at once", true);
  if (!holder_is(REQ, 0u)) {
    fail("the home does not start naming the block's creator, at number 0");
  }
  arts_db_grant_request_arrived(&g_db->cache, g_db, 2u);
  if (baton() != 0u || g_nsent != 0) {
    fail("the empty tenure did not put the baton down at once");
  }
  if (!holder_is(REQ, 0u)) {
    fail("a tenure that popped nothing changed the holder word");
  }
  end(0);
}

static void tenure_confirmed(void) {
  begin("a tenure ended by its CONFIRM drops its count once", true);
  request_at_home(2u);
  if (baton() != 1u || count_sent(MSG_DB_GRANT_INVALIDATE) != 1) {
    fail("the claim did not start the transfer");
  }
#if OWNER_ROUNDS
  redirected_with_number(3u, REQ, 0u);
#endif
  confirm_round(0);
  if (baton() != 0u || holder() != 2u) {
    fail("the CONFIRM did not end the tenure");
  }
  if (!holder_is(2u, 1u)) {
    fail("the CONFIRM's flip did not name the new owner, its number one "
         "above the word's");
  }
#ifdef ARTS_READ_SOURCE_OWNER
  const struct arts_msg_grant_confirm_ack_packet_s *ca =
      (const struct arts_msg_grant_confirm_ack_packet_s *)sent(
          MSG_DB_GRANT_CONFIRM_ACK, 0);
  if (ca->new_owner_rank != ARTS_NO_PENDING_OWNER || ca->home_token != 0u ||
      ca->token != requester_token(2u)) {
    fail("the plain CONFIRM_ACK is not the new owner's answer alone");
  }
#endif
#if OWNER_ROUNDS
  redirected_with_number(3u, 2u, 1u);
#endif
  end(0);
}

static void tenure_carried(void) {
  begin("a tenure carries its count across a second pop", true);
  request_at_home(2u);
  request_at_home(3u); /* a claim behind the held baton: no tenure of its own */
  if (baton() != 2u || count_sent(MSG_DB_GRANT_INVALIDATE) != 1) {
    fail("the second claim did not queue behind the tenure");
  }
  confirm_round(0);
  if (baton() == 0u) {
    fail("the tenure ended with a request still queued");
  }
#ifdef ARTS_READ_SOURCE_OWNER
  /* The next transfer rides the CONFIRM_ACK, with the home's token. */
  const struct arts_msg_grant_confirm_ack_packet_s *ca =
      (const struct arts_msg_grant_confirm_ack_packet_s *)sent(
          MSG_DB_GRANT_CONFIRM_ACK, 0);
  if (ca->new_owner_rank != 3u || ca->home_token != arts_db_token(g_db) ||
      ca->new_owner_token != requester_token(3u)) {
    fail("the piggybacked transfer does not carry its tokens");
  }
  if (ca->number != 1u) {
    fail("the piggybacked order does not carry its holder's tenure");
  }
  confirm(ca->new_owner_rank, ca->new_owner_token, ca->home_token, ca->number);
#else
  if (count_sent(MSG_DB_GRANT_INVALIDATE) != 2 ||
      invalidate(1)->new_owner_rank != 3u) {
    fail("the CONFIRM did not revoke for the next requester");
  }
  confirm_round(1);
#endif
  if (baton() != 0u || holder() != 3u) {
    fail("the last CONFIRM did not end the tenure");
  }
  if (!holder_is(3u, 2u)) {
    fail("the tenure's two flips did not leave the word naming its last "
         "owner, its number advanced twice");
  }
#if OWNER_ROUNDS
  redirected_with_number(2u, 3u, 2u);
#endif
  end(0);
}

static void tenure_confirm_retired(void) {
  begin("a CONFIRM trailing the home's teardown ends the tenure", true);
  request_at_home(2u);
  int before = g_nsent;
  retire();
  confirm_round(0);
  if (baton() != 0u || holder() != REQ || g_nsent != before) {
    fail("the CONFIRM on a retired home did more than put the baton down");
  }
  if (!holder_is(REQ, 0u)) {
    fail("the CONFIRM on a retired home changed the holder word");
  }
  end(0);
}

static void tenure_swept(void) {
  begin("the sweep drops a held baton's count", true);
  request_at_home(2u);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* ---- the home token on its way to the CONFIRM ---- */

/* The holder ships to the target its INVALIDATE named, with both tokens. */
static void holder_ships_home_token(void) {
  begin("the holder's GRANT_RESPONSE carries the home token", false);
  /* Holding the right, every writer gone: the INVALIDATE's withdrawal is
   * the zero edge. */
  atomic_store_explicit(&g_db->cache.writer_count, ARTS_GRANT_SEED_IDLE,
                        memory_order_relaxed);
  struct arts_db_grant_invalidate_args_s inv = {
      .db_guid = GUID_SIZED,
      .new_owner_rank = 2u,
      .new_owner_rdzv = {0, 0, 0, 0},
      .new_owner_have = ARTS_GRANT_VERSION_NONE,
      .new_owner_token = requester_token(2u),
      .home_token = FOREIGN_HOME_TOKEN,
      .number = 4u,
  };
  atomic_store_explicit(&g_db->cache.tenure, 4u, memory_order_relaxed);
  arts_handler_db_grant_invalidate(g_db, &inv);
  const struct arts_msg_grant_response_packet_s *r =
      (const struct arts_msg_grant_response_packet_s *)sent(
          MSG_DB_GRANT_RESPONSE, 0);
  if (g_sent[sent_index(MSG_DB_GRANT_RESPONSE, 0)].rank != 2 ||
      r->token != requester_token(2u) || r->home_token != FOREIGN_HOME_TOKEN ||
      r->number != 5u) {
    fail("the ship does not carry the transfer's tokens and the next "
         "tenure's number");
  }
  if (g_db->cache.incoming_new_owner_home_token != 0u) {
    fail("the ship left the home token armed");
  }
  end(0);
}

/* The new owner's CONFIRM echoes the home token its grant carried. */
static void new_owner_confirms(bool payload) {
  begin(payload ? "a one-sided grant's CONFIRM echoes the home token"
                : "a grant's CONFIRM echoes the home token",
        false);
  acquire(DB_MODE_RW);
  const struct arts_msg_grant_request_packet_s *w =
      (const struct arts_msg_grant_request_packet_s *)sent(MSG_DB_GRANT_REQUEST,
                                                           0);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.rank = HOME;
  m.hdr.db_guid = w->db_guid;
  m.hdr.version = payload ? 3u : 0u;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_txid = payload ? w->rdzv.txid : 0u;
  m.hdr.rdzv_cookie = w->rdzv.cookie;
  m.hdr.token = w->token;
  m.hdr.home_token = FOREIGN_HOME_TOKEN;
  m.hdr.number = 7u;
  size_t size = grant_msg_trailer(&m, HOME, 0u);
  arts_handler_db_grant_response(&m, size);
  if (payload) {
    pairing_fire();
  }
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           0);
  if (c->home_token != FOREIGN_HOME_TOKEN || c->token != w->token ||
      c->number != 7u ||
      atomic_load_explicit(&g_db->cache.tenure, memory_order_relaxed) != 7u) {
    fail("the CONFIRM does not echo the transfer's home token and the "
         "tenure's number");
  }
#ifdef ARTS_READ_SOURCE_OWNER
  struct arts_msg_grant_confirm_ack_packet_s ca;
  memset(&ca, 0, sizeof(ca));
  ca.db_guid = c->db_guid;
  ca.token = c->token;
  ca.new_owner_rank = ARTS_NO_PENDING_OWNER;
  ca.new_owner_have = ARTS_GRANT_VERSION_NONE;
  arts_handler_db_grant_confirm_ack(&ca);
#endif
  end(1);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* The CONFIRM_ACK that carries the next transfer hands its home token to the
 * new owner, whose ship at the zero edge carries it on. */
static void piggyback_ships_home_token(void) {
  begin("a piggybacked transfer's GRANT_RESPONSE carries the home token",
        false);
  acquire(DB_MODE_RW);
  const struct arts_msg_grant_request_packet_s *w =
      (const struct arts_msg_grant_request_packet_s *)sent(MSG_DB_GRANT_REQUEST,
                                                           0);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.rank = HOME;
  m.hdr.db_guid = w->db_guid;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_cookie = w->rdzv.cookie;
  m.hdr.token = w->token;
  m.hdr.home_token = FOREIGN_HOME_TOKEN;
  size_t size = grant_msg_trailer(&m, HOME, 0u);
  arts_handler_db_grant_response(&m, size);
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           0);
  struct arts_msg_grant_confirm_ack_packet_s ca;
  memset(&ca, 0, sizeof(ca));
  ca.db_guid = c->db_guid;
  ca.token = c->token;
  ca.new_owner_rank = 2u;
  ca.new_owner_have = ARTS_GRANT_VERSION_NONE;
  ca.new_owner_token = requester_token(2u);
  ca.home_token = c->home_token;
  arts_handler_db_grant_confirm_ack(&ca);
  if (count_sent(MSG_DB_GRANT_RESPONSE) != 0) {
    fail("the transfer left while the woken writer held the right");
  }
  /* The woken writer's release reaches the zero edge, which ships. */
  arts_db_grant_release_commit(&g_db->cache);
  int i = sent_index(MSG_DB_GRANT_RESPONSE, 0);
  const struct arts_msg_grant_response_packet_s *r =
      (const struct arts_msg_grant_response_packet_s *)g_sent[i].buf;
  if (g_sent[i].rank != 2 || r->token != requester_token(2u) ||
      r->home_token != FOREIGN_HOME_TOKEN) {
    fail("the piggybacked transfer's ship does not carry its tokens");
  }
  if (g_db->cache.incoming_new_owner_home_token != 0u) {
    fail("the ship left the home token armed");
  }
  end(1);
}
#endif
#endif /* REVOKES */

int main(void) {
#ifdef ARTS_VALIDITY_INV
#ifdef ARTS_READ_SOURCE_HOME
  round_last_ack();
  round_retired();
  round_rearmed();
  round_swept();
#else
  owner_round_last_ack();
  owner_round_retired();
  owner_round_rearmed();
  owner_round_swept();
  round_home_sharer();
#endif
  sharer_acks_at_once();
  retired_copy_leaves_slot();
  sharer_owed_deliver();
#endif
#if REVOKES
  tenure_pops_nothing();
  tenure_confirmed();
  tenure_carried();
  tenure_confirm_retired();
  tenure_swept();
  holder_ships_home_token();
  new_owner_confirms(false);
  new_owner_confirms(true);
#ifdef ARTS_READ_SOURCE_OWNER
  piggyback_ships_home_token();
#endif
#endif
  printf("PASS token_home_rounds_valinv\n");
  return 0;
}
