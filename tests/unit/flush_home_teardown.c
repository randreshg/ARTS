/* SPDX-License-Identifier: Apache-2.0
 *
 * FLUSH's home teardown and its destroy round.  A destroy at a block's home
 * begins the round first, and only the destroy whose begin won it goes on:
 * the round's word reads begun with one unit, its frame's, and the round
 * holds one count on the home's descriptor; then the frame retires the home,
 * which marks it with its window tag and keeps it in its route slot, and for
 * each sharer charges one unit before it sends that sharer its notice, which
 * carries the home's token.  Each answer echoes the token and consumes one
 * unit, the frame's finish consumes its own, and only the step that consumes
 * the last unit ends the round: it takes the home out of its route slot, with
 * the install's count, then drops the round's count, begun staying set.  A
 * second destroy of the same home (a program error) finds begun at its begin:
 * it reaches no retire, starts no round and tells no rank again.  The
 * descriptor, and the home line it owns, stay until every frame that entered
 * a destroy on it has let go and every notice has been answered; its deleter
 * then runs once and frees the roster.
 *
 * The arm's source is compiled in and driven through arts_db_destroy_arrived
 * on home descriptors whose sharers are other ranks; the retire is seen at its
 * entry and the slot's removal is a stub, the notices are recorded where the
 * wire sender would build them, and each answer is built from its notice and
 * delivered through the real answer body.  Scenarios: two destroys, the first
 * answer inside its own send and the other after both frames let go; every
 * answer inside its send; no sharer at all, on a zero-size block; a sharer's
 * bit that appears beyond the first roster word after the first notice left;
 * two homes on one rank whose answers arrive in the opposite order.  Where
 * the tree keeps the retired-home registry, the winning frame's thread lists
 * the home before its first notice, the deleter clears the node, and the
 * thread's prune frees it.
 *
 * One check ends the run, in a forked child that must exit through arts_exit
 * with status 1 after the plane's own line: the home's announce handler on a
 * block whose line it cannot name, before any CTS leaves.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#include "coherence/cut.c"
/* The home's retire is seen at its entry (arts_db_destroy_retire, below). */
#define arts_db_destroy_retire arts_db_destroy_retire_body
#include "coherence/destroy.c"
#undef arts_db_destroy_retire
bool arts_db_destroy_retire(struct arts_db_s *db);
#include "coherence/flush/flush.c"
#include "utils/shared.c"
#ifdef ARTS_DEBUG_INJECTION
/* The begin's hold point, a no-op here. */
void arts_sched_fuzz_point(void) {}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define HOME 0u
#define CREATOR 1u
#define READER 2u
#define BYSTANDER 3u
/* A rank beyond the first 64: its sharer bit lies in the roster's second
 * word. */
#define FAR 66u
#define NRANKS 70u
#define SIZE 64u
#define GUID_A arts_db_name_make(HOME, 1u, 0x71u)
#define GUID_B arts_db_name_make(HOME, 1u, 0x72u)
#define GUID_EMPTY arts_db_name_make(HOME, 0u, 0x73u)

unsigned int arts_global_rank_id = HOME;
unsigned int arts_global_rank_count = 4u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"
#include "guard_stub.h"

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL flush_home_teardown: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

/* Set in a child a scenario forks to see a fatal check fire. */
static bool g_expect_abort;
#define EXPECTED_ABORT 42

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_expect_abort) {
    _exit(rc == 1 ? EXPECTED_ABORT : 1);
  }
  printf("FAIL flush_home_teardown: %s: the runtime aborted\n", g_scenario);
  fflush(stdout);
  _exit(rc ? rc : 1);
}

/* The name a destroy round's last unit gives back is recorded, never reused;
 * the round is still counted outstanding when it is given. */
static uint64_t g_gives, g_gives0, g_cut;
void arts_db_name_give(arts_guid_t start) {
  (void)start;
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_outstanding() < 1u) {
    fail("a name was given after its round ended");
  }
#endif
  g_gives++;
}

/* Every round the scenario's frames ended gave its name once; a round the
 * retired-home sweep cut gave none. */
static void gives_check(unsigned int homes) {
  if (g_gives - g_gives0 != (uint64_t)homes - g_cut) {
    char m[160];
    snprintf(m, sizeof(m), "%llu names were given for %u rounds, %llu of "
             "them cut by a sweep",
             (unsigned long long)(g_gives - g_gives0), homes,
             (unsigned long long)g_cut);
    fail(m);
  }
  g_cut = 0u;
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

/* Everything a destroy never reaches. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL flush_home_teardown: %s: %s reached\n", g_scenario,           \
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
UNREACHED(uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *c))
UNREACHED(uint64_t arts_net_rdzv_txid_next(void))
UNREACHED(void arts_net_rdzv_expect(uint64_t txid, uint64_t len,
                                    void (*on_data)(void *),
                                    void (*on_discard)(void *), void *arg))
UNREACHED(void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                                    const void *s, uint64_t l,
                                    void (*cb)(void *), void *arg))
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
UNREACHED(void arts_db_buf_ref_release_cb(void *arg))
UNREACHED(struct arts_cut_s *arts_edt_queue_open_frame_cut(
    arts_guid_t obj, enum arts_cut_site_e site))
UNREACHED(bool arts_edt_queue_unit(struct arts_cut_s *cut))
UNREACHED(void arts_edt_queue_continue(struct arts_cut_s *cut,
                                       arts_edt_queue_cont_t cont))
UNREACHED(void arts_transport_send_async(int rank, char *message,
                                         unsigned int length))
UNREACHED(void arts_send_db_cache_destroy_ack(unsigned int home_rank,
                                              arts_guid_t db_guid,
                                              uint64_t home_token,
                                              uint32_t cancelled))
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

/* ---- the calls only the ending check reaches ----
 *
 * Every one is reached from nowhere else, and a child that reaches one
 * outside its mode fails.  A child sets the mode before it acts. */

enum child_mode {
  MODE_NONE,
  MODE_ANNOUNCE /* the home's handler: nothing may leave */
};
static enum child_mode g_mode;

static void reached(const char *fn) {
  printf("FAIL flush_home_teardown: %s: %s reached\n", g_scenario, fn);
  fflush(stdout);
  _exit(1);
}

/* The home's line is registered nowhere: the handler cannot name it. */
bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                         uint64_t *k) {
  (void)p;
  (void)len;
  (void)a;
  (void)k;
  if (g_mode != MODE_ANNOUNCE) {
    reached(__func__);
  }
  return false;
}
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  (void)cache;
  (void)db_size;
  if (g_mode != MODE_ANNOUNCE) {
    reached(__func__);
  }
  return false;
}
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  if (g_mode != MODE_ANNOUNCE) {
    reached(__func__);
  }
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) {
  if (g_mode != MODE_ANNOUNCE) {
    reached(__func__);
  }
  arts_shared_release(h);
}

/* ---- the homes, their retire and the notices ---- */

struct home_s {
  struct arts_db_s *db;
  arts_guid_t guid;
  int deleted;
  /* The home line the descriptor owns, and its own deleter's runs. */
  struct arts_db_buffer_s *line;
  int line_deleted;
  bool retired;
  int retire_misses;
  /* Its removals from its route slot, and the teardown's takes of it. */
  int left;
  int taken;
};
static struct home_s g_home[2];
/* Destroys whose frame is on a descriptor. */
static int g_in_destroy;

static struct home_s *home_of_object(const void *p) {
  for (int i = 0; i < 2; i++) {
    if (g_home[i].db == p) {
      return &g_home[i];
    }
  }
  fail("an object no scenario made");
  return NULL;
}

static struct home_s *home_of_guid(arts_guid_t g) {
  for (int i = 0; i < 2; i++) {
    if (g_home[i].db != NULL && g_home[i].guid == g) {
      return &g_home[i];
    }
  }
  fail("a block no scenario made");
  return NULL;
}

static uint32_t due_of(const struct home_s *h) {
  return atomic_load_explicit(&h->db->destroy_round.due, memory_order_relaxed);
}
/* The units a round word owes, and whether a begin set its begun bit. */
static uint32_t units_in(uint32_t due) { return due & ARTS_DB_ROUND_UNITS; }
static bool begun_in(uint32_t due) { return (due & ARTS_DB_ROUND_BEGUN) != 0u; }

static void line_deleter(void *p) {
  for (int i = 0; i < 2; i++) {
    if (g_home[i].line == p) {
      if (g_home[i].deleted != 1) {
        fail("the home line went before its descriptor");
      }
      g_home[i].line_deleted++;
      free(p);
      return;
    }
  }
  fail("the deleter of a line no scenario made");
}

static void db_deleter(void *p) {
  struct home_s *h = home_of_object(p);
  if (g_in_destroy != 0) {
    fail("the descriptor went inside a destroy's frame");
  }
  h->deleted++;
  arts_db_cache_destructor(&h->db->cache);
  free(h->db);
}

/* The home's retire (arts_db_destroy_retire, seen here at its entry): only
 * after its round began, with its frame's unit still owed; it marks the home
 * with its window tag, says whether the home was live and leaves it in its
 * route slot with the install's reference, which the test's stands for; a
 * retire that finds the home not live (its tag not its name) answers false and
 * is counted.  A home never leaves its slot at its retire (arts_ooo_retire). */
bool arts_db_destroy_retire(struct arts_db_s *db) {
  struct home_s *h = home_of_object(db);
  if (!begun_in(due_of(h)) || units_in(due_of(h)) < 1u) {
    fail("the home was retired outside its destroy round");
  }
  bool live = arts_shared_tag(db->self_cb) == (uint64_t)h->guid;
  if (arts_db_destroy_retire_body(db) != live) {
    fail("the retire's answer is not whether the home was live");
  }
  h->retire_misses += !live;
  h->retired = h->retired || live;
  return live;
}
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  (void)key;
  (void)cb;
  fail("a home left its route slot at its retire");
  return false;
}

/* The round's end takes its home out of its route slot, once: the round begun
 * with no unit left, the home retired; the install's reference leaves.  The
 * teardown's take of an open round's home hands that reference to the
 * caller. */
bool arts_route_table_set_destroyed_if(arts_guid_t key, arts_shared_ptr_t cb) {
  struct home_s *h = home_of_guid(key);
  if (cb != h->db->self_cb) {
    fail("a route slot's removal of another object");
  }
  if (!begun_in(due_of(h)) || units_in(due_of(h)) != 0u) {
    fail("the home left its route slot before its round's end");
  }
  if (!h->retired || arts_shared_tag(cb) != arts_route_window_tag(key)) {
    fail("the home left its route slot before its retire");
  }
  if (h->left++ != 0) {
    fail("the home left its route slot twice");
  }
  arts_shared_ptr_t r = cb;
  arts_shared_release(&r);
  return true;
}
bool arts_route_table_sweep_take(arts_shared_ptr_t cb) {
  home_of_object(arts_shared_get(cb))->taken++;
  return true;
}

/* A notice as the wire sender would build it, with the round's word as the
 * home held it at the moment the notice left. */
#define MAXN 8
static struct {
  unsigned int rank;
  arts_guid_t guid;
  uint64_t token;
  uint32_t due;
  bool answered;
} g_notice[MAXN];
static int g_nnotices;
/* Runs inside the send of the notice just recorded, before the sender
 * returns: the rank answering at once, or the roster changing under the
 * walk. */
static void (*g_send_hook)(int idx);

/* A sharer is told of the destroy only by the frame whose begin won the
 * block's round, after that frame's retire, so no notice precedes the begin
 * or the retire, and its home is listed before the first notice leaves. */
void arts_send_db_cache_destroy(unsigned int rank, arts_guid_t db_guid,
                                uint64_t home_token) {
  struct home_s *h = home_of_guid(db_guid);
  if (!h->retired) {
    fail("a destroy notice left before the block's retire");
  }
  if (!begun_in(due_of(h))) {
    fail("a destroy notice left outside its round");
  }
  if (rank >= arts_global_rank_count || rank == HOME) {
    fail("a destroy notice names no sharer");
  }
  if (g_nnotices == MAXN) {
    fail("too many notices");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  struct arts_db_retired_home_probe_s p =
      arts_db_retired_home_probe(0u, db_guid);
  if (p.named != 1u || h->db->destroy_round.registry == NULL ||
      atomic_load_explicit(&h->db->destroy_round.registry->db,
                           memory_order_relaxed) != h->db) {
    fail("a notice left before its home was listed");
  }
#endif
  int i = g_nnotices++;
  g_notice[i].rank = rank;
  g_notice[i].guid = db_guid;
  g_notice[i].token = home_token;
  g_notice[i].due = due_of(h);
  g_notice[i].answered = false;
  if (g_send_hook != NULL) {
    g_send_hook(i);
  }
}

/* The sharer's answer to notice i, echoing what it carried, through the
 * home's answer body. */
static void answer(int i) {
  if (g_notice[i].answered) {
    fail("a notice answered twice");
  }
  g_notice[i].answered = true;
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = g_notice[i].guid,
      .home_token = g_notice[i].token,
      .sender = g_notice[i].rank,
  };
  arts_handler_db_cache_destroy_ack(&a);
}

static void answer_inline(int i) { answer(i); }
static void answer_first_inline(int i) {
  if (i == 0) {
    answer(i);
  }
}

/* A destroy's frame on the home, as the engine runs it: on the descriptor
 * its dispatch pinned, the pin dropped when the body has returned. */
static void destroy_on(struct home_s *h, arts_shared_ptr_t *pin) {
  g_in_destroy++;
  arts_db_destroy_arrived(h->db);
  g_in_destroy--;
  arts_shared_release(pin);
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
static uint64_t g_started0;
#endif

/* The home descriptor of a block `creator` made, with `size` bytes in a
 * home line it owns when size is not 0; the control block holds the test's
 * reference, which stands for the install's. */
static struct home_s *make_home(int slot, arts_guid_t guid, uint64_t size,
                                unsigned int creator) {
  struct home_s *h = &g_home[slot];
  memset(h, 0, sizeof(*h));
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  h->db = (struct arts_db_s *)aligned_alloc(64, sz);
  h->guid = guid;
  memset(h->db, 0, sz);
  h->db->db_type = ARTS_DB;
  arts_db_cache_init(&h->db->cache, guid, size,
                     creator == HOME ? ARTS_DB_INIT_CREATOR_HOME
                                     : ARTS_DB_INIT_HOME_RECV,
                     creator);
  h->db->self_cb = arts_shared_make(h->db, db_deleter);
  arts_shared_set_tag(h->db->self_cb, (uint64_t)guid);
  if (size != 0u) {
    h->line = (struct arts_db_buffer_s *)calloc(1, sizeof(*h->line) + size);
    h->line->cb = arts_shared_make(h->line, line_deleter);
    arts_shared_slot_store(&h->db->cache.buffer, h->line->cb);
  }
  return h;
}

static void begin(const char *name, unsigned int nranks) {
  g_scenario = name;
  arts_global_rank_count = nranks;
  g_nnotices = 0;
  g_send_hook = NULL;
  memset(g_home, 0, sizeof(g_home));
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_started0 = arts_db_destroy_rounds_started();
#endif
  g_gives0 = g_gives;
}

/* The notices sent so far are exactly one per rank of `ranks`, in that
 * order, each naming its block and the home's token, each leaving with the
 * round begun and `due[i]` units owed. */
static void check_notices(const struct home_s *h, int first, int n,
                          const unsigned int *ranks, const uint32_t *due) {
  if (g_nnotices < first + n) {
    fail("a sharer was not told");
  }
  for (int i = 0; i < n; i++) {
    if (g_notice[first + i].rank != ranks[i]) {
      fail("the notices did not reach exactly the roster");
    }
    if (g_notice[first + i].guid != h->guid ||
        g_notice[first + i].token != arts_db_token(h->db)) {
      fail("a notice did not carry its block and the home's token");
    }
    if (!begun_in(g_notice[first + i].due) ||
        units_in(g_notice[first + i].due) != due[i]) {
      char m[160];
      snprintf(m, sizeof(m),
               "notice %d left with begun %u and %u units owed, "
               "expected begun and %u",
               i, begun_in(g_notice[first + i].due),
               units_in(g_notice[first + i].due), due[i]);
      fail(m);
    }
  }
}

/* The descriptor is still held: no deleter ran, the home line is still the
 * descriptor's, its round is begun and owes `due` units, and its list entry
 * still names it. */
static void check_held(const struct home_s *h, uint32_t due) {
  if (h->deleted != 0 || h->line_deleted != 0) {
    fail("the descriptor or its home line went with an answer still owed");
  }
  if (h->line != NULL) {
    arts_shared_ptr_t l = arts_shared_slot_load(&h->db->cache.buffer);
    bool kept = arts_shared_get(l) == h->line;
    arts_shared_release(&l);
    if (!kept) {
      fail("the home line left its descriptor with an answer still owed");
    }
  }
  if (h->left != 0) {
    fail("the home left its route slot with an answer still owed");
  }
  if (!begun_in(due_of(h)) || units_in(due_of(h)) != due) {
    char m[128];
    snprintf(m, sizeof(m), "begun %u and %u units owed, expected begun and %u",
             begun_in(due_of(h)), units_in(due_of(h)), due);
    fail(m);
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, h->guid).named != 1u) {
    fail("a home with an answer still owed is not listed");
  }
#endif
}

/* The deleter ran once, the home line with it, and the round's end took the
 * home out of its route slot, once. */
static void check_gone(const struct home_s *h) {
  if (h->deleted != 1) {
    fail("the deleter did not run once the last unit was consumed");
  }
  if (h->left != 1 || h->taken != 0) {
    fail("the round's end did not take the home out of its route slot, once");
  }
  if (h->line != NULL && h->line_deleted != 1) {
    fail("the home line did not go with its descriptor");
  }
}

/* The scenario's homes are gone: their list entries read cleared, the
 * thread's prune frees them, and nothing the runtime allocated is left. */
static void end(long allocs, unsigned int homes) {
  gives_check(homes);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(0u, 0u);
  if (p.nodes != homes || p.cleared != homes) {
    fail("a gone home's list entry does not read cleared");
  }
  arts_db_retired_home_prune();
  p = arts_db_retired_home_probe(0u, 0u);
  if (p.nodes != 0u) {
    fail("the prune left a cleared entry on the list");
  }
#endif
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_started() != g_started0 + homes ||
      arts_db_destroy_rounds_outstanding() != 0) {
    fail("the rounds started or outstanding are off");
  }
#else
  (void)homes;
#endif
  if (g_live_allocs != allocs) {
    fail("the deleter left an allocation behind");
  }
  printf("ok   %s\n", g_scenario);
}

/* Two destroys reach the home while it is installed, each dispatched on its
 * own pin; the second is a program error, whose begin finds the round begun
 * and which so reaches no retire.  The creator's answer arrives inside its
 * own notice's send, before the walk reaches the reader; the reader's after
 * both frames let go, and only it ends the round. */
static void two_destroys(long allocs) {
  begin("two destroys; one answer inside its send, the other after", 4u);
  struct home_s *h = make_home(0, GUID_A, SIZE, CREATOR);
  sharers_mark(h->db, READER);
  if (!sharers_test(h->db, CREATOR) || !sharers_test(h->db, READER) ||
      sharers_test(h->db, BYSTANDER) || sharers_test(h->db, HOME)) {
    fail("the roster does not name the creator and the reader alone");
  }
  arts_shared_ptr_t first = arts_shared_copy(h->db->self_cb);
  arts_shared_ptr_t second = arts_shared_copy(h->db->self_cb);
  g_send_hook = answer_first_inline;
  destroy_on(h, &first);
  g_send_hook = NULL;
  /* The creator's answer was consumed inside its send, so the reader's
   * notice left owing the frame's unit and its own. */
  check_notices(h, 0, 2, (const unsigned int[]){CREATOR, READER},
                (const uint32_t[]){2u, 2u});
  if (!g_notice[0].answered || g_notice[1].answered) {
    fail("the answers were not delivered as scheduled");
  }
  check_held(h, 1u);
  destroy_on(h, &second);
  printf("     notices 2 then %d, retires that found the block retired %d\n",
         g_nnotices - 2, h->retire_misses);
  if (g_nnotices != 2) {
    fail("a second destroy told the sharers again");
  }
  if (h->retire_misses != 0) {
    fail("a second destroy went past its begin to the retire");
  }
  check_held(h, 1u);
  answer(1);
  check_gone(h);
  end(allocs, 1u);
}

/* Every answer arrives inside its own notice's send: the frame's finish
 * consumes the last unit, and the descriptor goes once the frame lets go. */
static void every_answer_inline(long allocs) {
  begin("every answer inside its send", 4u);
  struct home_s *h = make_home(0, GUID_A, SIZE, CREATOR);
  sharers_mark(h->db, READER);
  arts_shared_ptr_t pin = arts_shared_copy(h->db->self_cb);
  arts_shared_ptr_t held = arts_shared_copy(h->db->self_cb);
  g_send_hook = answer_inline;
  destroy_on(h, &pin);
  g_send_hook = NULL;
  check_notices(h, 0, 2, (const unsigned int[]){CREATOR, READER},
                (const uint32_t[]){2u, 2u});
  if (!begun_in(due_of(h)) || units_in(due_of(h)) != 0u || h->deleted != 0) {
    fail("the frame's finish did not end the round, begun kept");
  }
  arts_shared_release(&held);
  check_gone(h);
  end(allocs, 1u);
}

/* A zero-size block its home rank made itself: no sharer, no notice, and
 * the frame's own unit is the round's last. */
static void no_sharer(long allocs) {
  begin("no sharer, a zero-size block", 4u);
  struct home_s *h = make_home(0, GUID_EMPTY, 0u, HOME);
  arts_shared_ptr_t pin = arts_shared_copy(h->db->self_cb);
  arts_shared_ptr_t held = arts_shared_copy(h->db->self_cb);
  destroy_on(h, &pin);
  if (g_nnotices != 0 || !h->retired) {
    fail("a home with no sharer told a rank or kept its slot");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, h->guid).named != 1u) {
    fail("a home with no sharer was not listed");
  }
#endif
  if (!begun_in(due_of(h)) || units_in(due_of(h)) != 0u || h->deleted != 0) {
    fail("the frame's finish did not end the round, begun kept");
  }
  arts_shared_release(&held);
  check_gone(h);
  end(allocs, 1u);
}

/* A bit in the roster's second word, which the walk has yet to read, set
 * after the first notice left: the walk reaches it, charges it and tells
 * that rank too, and the round ends only after its answer. */
static void set_far(int idx) {
  if (idx == 0) {
    sharers_mark(g_home[0].db, FAR);
  }
}
static void late_far_bit(long allocs) {
  begin("a sharer bit beyond the first word set after the first notice",
        NRANKS);
  struct home_s *h = make_home(0, GUID_A, SIZE, CREATOR);
  sharers_mark(h->db, READER);
  arts_shared_ptr_t pin = arts_shared_copy(h->db->self_cb);
  g_send_hook = set_far;
  destroy_on(h, &pin);
  g_send_hook = NULL;
  check_notices(h, 0, 3, (const unsigned int[]){CREATOR, READER, FAR},
                (const uint32_t[]){2u, 3u, 4u});
  check_held(h, 3u);
  answer(2);
  answer(1);
  check_held(h, 1u);
  answer(0);
  check_gone(h);
  end(allocs, 1u);
}

/* Two homes on this rank, both retired with an answer owed, answered in the
 * opposite order: each answer acts on the home its token names. */
static void two_homes(long allocs) {
  begin("two homes on one rank, answered in the opposite order", 4u);
  struct home_s *a = make_home(0, GUID_A, SIZE, CREATOR);
  struct home_s *b = make_home(1, GUID_B, SIZE, READER);
  arts_shared_ptr_t pa = arts_shared_copy(a->db->self_cb);
  arts_shared_ptr_t pb = arts_shared_copy(b->db->self_cb);
  destroy_on(a, &pa);
  destroy_on(b, &pb);
  check_notices(a, 0, 1, (const unsigned int[]){CREATOR},
                (const uint32_t[]){2u});
  check_notices(b, 1, 1, (const unsigned int[]){READER},
                (const uint32_t[]){2u});
  if (g_notice[0].token == g_notice[1].token) {
    fail("two homes share a token");
  }
  check_held(a, 1u);
  check_held(b, 1u);
  answer(1);
  check_gone(b);
  check_held(a, 1u);
  answer(0);
  check_gone(a);
  end(allocs, 2u);
}

static int g_stub_deleted;
static void stub_deleter(void *p) {
  g_stub_deleted++;
  arts_db_cache_destructor(&((struct arts_db_s *)p)->cache);
  guard_stub_free(p);
}

/* A cache-only descriptor, initialised and ended through the real init and
 * destructor, lists nothing and allocates nothing: the home's round fields
 * lie beyond its span, so ending it must never read them. */
static void cache_only(long allocs, arts_db_init_kind_t kind,
                       const char *name) {
  begin(name, 4u);
  size_t span = (size_t)arts_db_cache_stub_size();
  struct arts_db_s *db =
      (struct arts_db_s *)guard_stub_alloc(span, _Alignof(struct arts_db_s));
  GUARD_STUB_CHECK_LAYOUT(span);
  db->db_type = ARTS_DB;
  arts_db_cache_init(&db->cache, GUID_A, SIZE, kind, CREATOR);
  db->self_cb = arts_shared_make(db, stub_deleter);
  g_stub_deleted = 0;
  arts_shared_ptr_t r = db->self_cb;
  arts_shared_release(&r);
  if (g_stub_deleted != 1) {
    fail("the cache-only descriptor did not end with its last count");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, 0u).nodes != 0u) {
    fail("a cache-only descriptor was listed in the retired-home registry");
  }
#endif
  end(allocs, 0u);
}

/* In a child: `step` must end the run, and the plane's line `expect` must be
 * among what it printed. */
static void expect_ends(void (*step)(void), const char *expect,
                        const char *what) {
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe");
  }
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
  char out[2048];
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
    fail(what);
  }
  if (strstr(out, expect) == NULL) {
    fail("the run ended without the plane's own line");
  }
}

static void announce_without_line(void) {
  g_mode = MODE_ANNOUNCE;
  struct home_s *h = make_home(0, GUID_A, SIZE, CREATOR);
  struct arts_db_flush_announce_args_s a = {
      .releaser = CREATOR, .db_guid = GUID_A, .cut = 0u};
  arts_handler_db_flush_announce(h->db, &a);
}

/* The home's announce handler on a block whose line it cannot name ends the
 * run with the fetch's own error before any CTS leaves. */
static void ending_checks(void) {
  begin("an announce at a home that cannot name its line ends the run", 4u);
  expect_ends(announce_without_line,
              "home line is not fabric-registered",
              "the announce handler did not end the run before a CTS");
  printf("ok   %s\n", g_scenario);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(1u);
#endif
  long allocs = g_live_allocs;
  two_destroys(allocs);
  every_answer_inline(allocs);
  no_sharer(allocs);
  late_far_bit(allocs);
  two_homes(allocs);
  cache_only(allocs, ARTS_DB_INIT_STUB,
             "a first-touch cache-only descriptor ends without reading a home "
             "field");
  cache_only(allocs, ARTS_DB_INIT_CREATOR_REMOTE,
             "a remote creator's cache-only descriptor ends without reading a "
             "home field");
  ending_checks();
  printf("PASS flush_home_teardown\n");
  return 0;
}
