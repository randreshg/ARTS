/* SPDX-License-Identifier: Apache-2.0
 *
 * On EXCL each open request axis of a cache -- the read request and the
 * write request -- owns one count on the requester's descriptor: the CAS
 * that opens the axis takes it before the request leaves, and whichever frame
 * commits the transition that closes the axis drops it once, at its end
 * (coherence.h).  An answer acts on the descriptor its token names, and on a
 * retired one drops that count and does nothing else.  Under RETAIN the home
 * also holds one count on its own descriptor while a write request it took in
 * is unconfirmed (w != 0): every write request takes it before its CAS and
 * gives it back unless that CAS lifted w off zero, and the EXCL_CONFIRM whose
 * CAS returns w to zero drops it; a read grant the home serves holds none.
 *
 * Pairing oracle.  Each scenario builds a descriptor whose control block
 * carries the test's one reference and a counting deleter, drives the
 * transitions through the real code (the arm's acquire, the home's request
 * body and teardown, the answers' entries, the rendezvous callbacks, the
 * teardown sweep), then drops its reference and requires the deleter to run
 * exactly then: a count left behind keeps it from running, a count dropped
 * twice runs it before.  The wire is stubbed: a request is captured, and its
 * answer is built from it, so every answer echoes the token its request
 * carried.  A request to this rank's own home runs its body inline under a
 * count of its own, as the wire's runs under the dispatcher's pin: where the
 * last reference goes inside such a body, the deleter may run only once the
 * body has returned, and nothing may touch the descriptor afterwards.  Two
 * scenarios remove, inside such a body, every reference but the self-sends'
 * own, the walk's slot pin included, which the runtime holds across the send.
 * They check that the copies alone keep the bodies, not a schedule the runtime
 * can reach, so their poison check forbids the acquire from touching the
 * descriptor after its send, which is stricter than its pin requires.
 *
 * Scenarios, in every EXCL cell:
 *   read axis   closed by its grant;
 *   write axis  closed by its grant (under RETAIN the migration's DELIVER,
 *               whose CONFIRM echoes the home's token);
 *   both axes open on a retired descriptor: each answer that moves no bytes
 *   drops its own count, the write answer alone, committing and confirming
 *   nothing; the read answer too under RETAIN, while under PURGE it reads no
 *   tag and decides from owed in its own step, so with no answer owed (the
 *   window between the notice's retire and its decision) it commits as on a
 *   live cache and serves its reader;
 *   a one-sided answer's pairing callback, live and retired, and a pairing
 *   the teardown discards (the count is then the sweep's), where answers
 *   carry bytes; bytes in flight to a requester already retired: the count
 *   goes after they land, or with the discard, which owns it;
 *   the teardown sweep: one count per open axis;
 *   where grants carry a payload, the home's refusal of a request from
 *   another rank that advertises no landing for a block with bytes, on either
 *   axis, ending the run with the plane's line, and its own write request
 *   taken in without one; where they carry none (the CXL store), such
 *   requests granted.
 * RETAIN:
 *   the two requests of a rank are independent: a migration's DELIVER wakes
 *   the writers alone and sets the readers parked on the read request aside,
 *   a reader that arrives at the owner is a local hit, and the home forwards
 *   the read request to this rank, the owner, which answers it in place:
 *   exactly the readers set aside resume and the RO_RETURN goes back, a
 *   RECALL before it marking nothing and one after it finding the read axis
 *   idle; the same on the home rank, the CONFIRM, the forward to itself and
 *   the answer inline in the DELIVER's frame, so the readers must be set
 *   aside before the CONFIRM; the readers set aside before the migration's
 *   writer wakes, so a release, a migration away and a read DELIVER inside
 *   that wake find them; readers set aside leave with the bytes and the
 *   next owner's read DELIVER returns them with the ones that parked since;
 *   the serve judges its gate again after its drain and pushes the batch
 *   back when a writer went live while it stood between its gate and its
 *   drain; a read DELIVER at an owner and a forward of a rank's own read
 *   request to a rank that is not its owner are fatal.
 *   A read grant the home serves, retained and never recalled, holds no home
 *   count; w 0->1 takes one and the EXCL_CONFIRM releases it, through a chain
 *   of two migrations too; a CONFIRM on a retired home takes the counting
 *   step and releases, and serves none of the read requests held there; the
 *   count is held before the CAS that lifts w, so a migration another frame
 *   starts and confirms at that point cannot free the home under the request
 *   frame (injection trees); the home's own write request granted by itself,
 *   as the resident owner, inline, and again with every reference held
 *   outside the self-sent bodies removed at the wake inside the request's
 *   body; a resident owner's own request granted by its FORWARD, the
 *   migration's landing and tokens consumed; a self-grant with no write
 *   request out is fatal; a FORWARD that finds no block is dropped; the
 *   sweep's w row.
 *   The home's teardown: a destroy retires the block and only then tells
 *   each rank of its roster, once; a second destroy of the same home tells no
 *   rank again.
 *   A read grant's debt and its home's token: a cache starts with no token,
 *   and a read DELIVER keeps the one it carries before its readers wake; the
 *   zero edge of a marked grant, a recall that retires an idle grant and one
 *   that overtook the grant it marked return it with that token.  The
 *   destroy's notice cancels a read grant before its retire, retained or
 *   marked with its reader live, and its answer says 1, a later release and a
 *   later recall sending nothing; on a pending read request, with or without
 *   the early token, on an idle cache and on a grant a recall returned first
 *   it moves nothing and says 0.  The home puts its token on every serve
 *   FORWARD and on the read DELIVER it sends as the owner, and a return acts
 *   on the descriptor its token names, with no lookup: on the live word by
 *   the live rows.  The teardown tears the word after the home's own cancel
 *   and the count for the debts, dropped at once when no grant is owed; at
 *   the fuzz point before the torn CAS that count is held and a return takes
 *   the live row (injection trees).  Otherwise the count goes with whichever
 *   closes the last debt: an answer that cancelled a grant (inside its
 *   notice's send, or after both frames let go), a return that trails the
 *   teardown (a recall's, sent before the notice), the home's own read return
 *   after a destroy run inside its readers' wake, the home's own answer for
 *   its own cancelled grant beside a remote one, or the retired-home sweep.
 *   A CONFIRM on the torn word takes its counting step alone; a second
 *   destroy takes no second count; requests that reach the torn word are
 *   counted nowhere and recall nothing, their nodes queued until the
 *   descriptor goes.
 * PURGE:
 *   the two requests of a rank are independent, and a rank that holds the
 *   write turn serves every local acquire: a write grant that finds readers
 *   parked on the read request serves them with its writers, the writers
 *   woken first, every one counted as a holder of the turn before the first
 *   wake, so the turn ends only with the last writer or reader, whichever
 *   releases last (inside the wakes too), and a reader that arrives under it
 *   is a local hit; the read request stays out, covered, and a reader after
 *   the turn joins it, opening none; its later read grant serves the readers
 *   parked since or, with none, is returned at once in the step that closes
 *   it; two turns cover one request; a holder of the write turn that becomes
 *   a reader while the request is out; a read grant under the rank's write
 *   grant and a second read grant are fatal.  The census counts a covered
 *   reader as a serve by the permission that came from the home, a reader
 *   under the turn as a local hit.
 *   The destroy at a rank whose covered request is out, through the notice's
 *   body and the answers' entries: the notice retires the cache, stores its
 *   home token and then records owed, answering nothing; the request's GONE
 *   closes it and sends the deferred answer with that token, after the
 *   retire; GONE first closes it quietly and the notice then answers at once.
 *   At the notice's fuzz point, between its token's store and its decision,
 *   GONE or a read grant commits as on a live cache and the notice answers at
 *   once; a read grant after the notice's decision ends the run.  GONE with a
 *   reader parked ends the run naming the block, with or without the answer
 *   owed; GONE with no request out and a second notice on one descriptor end
 *   the run.  The home rank's own read request on a retired home is answered
 *   GONE inline, which with its reader parked ends the run.  Where the
 *   teardown's walk is compiled: a request out with its reader parked is a
 *   violation, a covered one none, the deferred answer an information line.
 *   On the CXL store: the write grant fetches before its step admits anyone,
 *   a read grant that finds readers fetches once, one that finds none
 *   fetches nothing, a reader that arrives during a fetch is served by it,
 *   and no reader is served under a read grant whose step found none.
 *   The home: its own write request served by its self-grant when the
 *   creator's write turn comes back, and, that turn back first, granted inside
 *   its self-sent body with every reference held outside that body removed at
 *   the wake; its own read request granted from the read drain that return
 *   opens; a read request granted into an open read phase although its
 *   rank's write request waits; a read request held through its rank's write
 *   turn and granted when the turn comes back, with no other answer; a read
 *   request that reaches the torn-down home is answered GONE, its node freed.
 *   The home's teardown, at the edge where its word is marked with nothing
 *   counted: a destroy that finds a release still counted only marks the
 *   word, and that release retires the block and only then tells each rank of
 *   the roster, once; a destroy that finds nothing counted does both at once;
 *   a second destroy claims no teardown; a request on either axis that
 *   reaches the torn-down word is not counted, a read request answered GONE
 *   and a write request answered nothing, its node staying queued until the
 *   descriptor goes.
 * PURGE in rank memory, a creator's release on another rank than the home
 * whose hold never received a grant (the turn its create seeded, with no
 * landing in the home's copy): before its announce leaves, naming the
 * descriptor, the release takes one count on the descriptor and registers
 * its buffer reference in the cache's slot, and it returns; the home answers
 * the announce, at a marked word too, with a PUBLISH_CTS naming a landing in
 * its copy and transitions nothing; the CTS's handler takes the slot, PUTs
 * the bytes under that landing with the slot's reference handed to the PUT's
 * local completion, sends the commit leg and drops the count last, once per
 * registration.  The CTS is handed inside the announce's send and after the
 * release returned; the turn ends by a write release, by the creator's
 * downgraded read hold and by a local reader's read release; the PUT's local
 * completion runs before and after the count's drop.  A destroy that reaches
 * the home before the announce only marks the word; the commit leg, handed to
 * the home inside its own send, lands there, the home tears down and its
 * notice retires the creator's cache before the continuation goes on: the
 * count keeps the descriptor, and the drop frees it.  The creator's rank's
 * next write turn, granted and released between the commit leg and the
 * drop, carries the grant's landing, so nothing registers again.  A
 * registration the end overtook is released by the teardown sweep, and a CTS
 * that finds no registration ends the run.
 *
 * The home's destroy round, at either retention's teardown: the frame that
 * retires the block owes one unit, charges each notice before it leaves (the
 * home's token in it), and each answer consumes one unit through that token;
 * only the last unit drops the round's count, so the descriptor and the
 * buffer it owns go with the last of the frame's finish and the answers: one
 * answer inside its notice's send and the other after both destroys let go,
 * every answer inside its send, no remote bit, a roster bit beyond the first
 * word set after the first notice, two homes answered in the opposite order;
 * (RETAIN) w beside the round, each order of the EXCL_CONFIRM and the last
 * answer, then the per-home sweep dropping exactly the count still owed.
 * Where the tree keeps the retired-home registry, the winning frame's thread
 * lists the home before its first notice, the deleter clears the entry and
 * the prune frees it, inside each scenario's allocation balance.
 *
 * Of the transitions a correct run reaches, one is driven here alone: the
 * serve's second judgement of its gate, which needs a writer to go live while
 * the serve stands between its gate and its drain, a stall only this
 * harness's ensure hook makes.  A write turn that serves the readers parked
 * on its rank's read request (PURGE) and an owner's answer to its own read
 * request held through the write phase (RETAIN) also run on a real run, in
 * db_read_parked_under_write_turn.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
/* A self-send runs its body inside this bracket, which counts the depth and
 * refuses every self-send the unit does not list. */
static void self_enter(const char *what);
static void self_leave(void);
#define ARTS_DB_ON_SELF_BODY(what, call)                                       \
  do {                                                                         \
    self_enter(what);                                                          \
    call;                                                                      \
    self_leave();                                                              \
  } while (0)

#ifdef ARTS_RETENTION_PURGE
/* The counters of a covered read request and of the destroy's deferred
 * answer, and the acquire census, counted whatever the tree's counter set. */
#include "arts/counter/Preamble.h"
#include <stdint.h>
static uint64_t g_n_covered, g_n_deferred;
static uint64_t g_n_remote, g_n_local;
#undef INCREMENT_NUM_DB_READ_COVERED_BY
#define INCREMENT_NUM_DB_READ_COVERED_BY(v) ((void)(g_n_covered += (v)))
#undef INCREMENT_NUM_DB_NOTICE_DEFERRED_BY
#define INCREMENT_NUM_DB_NOTICE_DEFERRED_BY(v) ((void)(g_n_deferred += (v)))
#undef INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY
#define INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY(v) ((void)(g_n_remote += (v)))
#undef INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY
#define INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(v) ((void)(g_n_local += (v)))
#endif

#include "coherence/coherence.c"
#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/excl/directory.c"
#include "coherence/grantreq_queue.c"
#include "coherence/rank_bitset.c"
#ifdef ARTS_RETENTION_RETAIN
#include "coherence/excl/retain.c"
#else
#include "coherence/excl/purge.c"
#endif
/* PURGE in rank memory: a release whose hold never received a grant leaves
 * its continuation on its descriptor. */
#if defined(ARTS_RETENTION_PURGE) && !defined(ARTS_USE_CXL)
#define CONT 1
#else
#define CONT 0
#endif
/* The destroy notice's body at a caching rank. */
#include "coherence/handlers.c"
#include "utils/shared.c"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#endif

#if defined(ARTS_RETENTION_RETAIN) || !defined(ARTS_USE_CXL)
#define PAIRS 1 /* answers can carry one-sided bytes */
#else
#define PAIRS 0
#endif

#define HOME 0u
#define REQ 1u
#define OTHER 2u
#define READER 3u
/* A block whose GUID bounds no bytes: a request sends no landing. */
#define GUID_SIZED arts_db_name_make(HOME, 0u, 0x61u)
/* A block of BYTES bytes, whose GUID bounds that size. */
#define BYTES 64u
#define GUID_BYTES arts_db_name_make(HOME, 1u, 0x63u)
/* A requester's token on another rank, opaque to the home. */
#define FAR_TOKEN ((uint64_t)0xfa400u)

unsigned int arts_global_rank_id = REQ;
unsigned int arts_global_rank_count = 4u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"
#include "guard_stub.h"

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL token_pairing_excl: %s: %s\n", g_scenario, what);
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
  printf("FAIL token_pairing_excl: %s: the runtime aborted\n", g_scenario);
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

/* Runs once at the next allocation: a step another thread takes inside a
 * window of the code under test. */
static void (*g_malloc_hook)(void);
/* The runtime's allocations not yet freed. */
static long g_live_allocs;
void *arts_malloc(size_t n) {
  void (*hook)(void) = g_malloc_hook;
  g_malloc_hook = NULL;
  if (hook != NULL) {
    hook();
  }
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
void arts_free(void *p) {
  g_live_allocs -= (p != NULL);
  free(p);
}

unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}
#ifdef ARTS_DEBUG_INJECTION
/* Runs at the next fuzz point where its own test says so: the steps another
 * thread takes at a decision-commit point of the code under test. */
static bool (*g_fuzz_hook)(void);
void arts_sched_fuzz_point(void) {
  bool (*hook)(void) = g_fuzz_hook;
  if (hook != NULL && hook()) {
    g_fuzz_hook = NULL;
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

/* Everything the scenarios never reach. */
#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL token_pairing_excl: %s: %s reached\n", g_scenario, __func__); \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
#if !(defined(ARTS_RETENTION_PURGE) && defined(ARTS_DEBUG_TEARDOWN) &&         \
      ARTS_LOG_LEVEL >= 3)
UNREACHED(arts_guid_kind_t arts_guid_get_kind(arts_guid_t g))
UNREACHED(void arts_route_table_iterator_reset(arts_route_table_iterator_t *i,
                                               arts_route_table_t *t))
UNREACHED(
    arts_route_item_t *arts_route_table_iterate(arts_route_table_iterator_t *i))
UNREACHED(unsigned int arts_route_table_parked_count(arts_route_table_t *t))
#endif
UNREACHED(void arts_db_free(void *ptr))
#if !CONT
UNREACHED(void arts_db_buf_ref_release_cb(void *arg))
UNREACHED(void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                                    const void *s, uint64_t l,
                                    void (*cb)(void *), void *arg))
#endif
UNREACHED(bool arts_route_table_install_handle_into(arts_route_item_t *s,
                                                    arts_shared_ptr_t cb,
                                                    arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_install_or_get(
    arts_route_item_t *s, arts_shared_ptr_t cb, arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_make_handle(void *o, arts_guid_t k,
                                                         arts_guid_kind_t kind))
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t k))
UNREACHED(bool arts_edt_admitted(arts_shared_ptr_t h))
UNREACHED(void arts_db_buf_write_inplace(struct arts_db_cache_s *c,
                                         const void *d, uint64_t n))
#ifdef ARTS_USE_CXL
UNREACHED(void *arts_cxl_store_alloc(size_t bytes))
UNREACHED(bool arts_cxl_store_contains(const void *p))
#endif

/* ---- the buffer plane: no block in these scenarios has bytes, but for the
 * home's own request of one that has, whose forward places the home's
 * landing (g_place_landing) ---- */

arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  return arts_shared_slot_load(&cache->buffer);
}
void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }
/* Runs once at the next ensure: a step another thread takes while a server
 * stands between its gate and its drain. */
static void (*g_ensure_hook)(void);
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  (void)cache;
  (void)db_size;
  void (*hook)(void) = g_ensure_hook;
  g_ensure_hook = NULL;
  if (hook != NULL) {
    hook();
  }
  return false;
}
static bool g_place_landing;
static void landing_free(void *p) { free(p); }
void arts_db_buf_prepare_inplace(struct arts_db_cache_s *cache, uint64_t n) {
  if (!g_place_landing) {
    fail("a request placed a landing for a block with no bytes");
  }
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + n);
  b->cb = arts_shared_make(b, landing_free);
  arts_shared_slot_store(&cache->buffer, b->cb);
}
uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *cache) {
  uint64_t s = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  return s != 0u ? s : arts_db_size_bound(cache->db_guid);
}
bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                         uint64_t *k) {
  (void)p;
  (void)len;
  *a = 0x1000u;
  *k = 1u;
  return true;
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
int64_t arts_db_landings_outstanding(void) { return 0; }
#endif

/* ---- the rendezvous plane: an expectation is held for the test to fire ----
 */

static uint64_t g_txid;
static void (*g_expect_cb)(void *);
static void (*g_expect_discard)(void *);
static void *g_expect_arg;
static uint64_t g_expect_txid;

void arts_net_rdzv_expect(uint64_t txid, uint64_t len, void (*on_data)(void *),
                          void (*on_discard)(void *), void *arg) {
  (void)len;
  if (g_expect_arg != NULL) {
    fail("a second expectation while one is held");
  }
  g_expect_txid = txid;
  g_expect_cb = on_data;
  g_expect_discard = on_discard;
  g_expect_arg = arg;
}
uint64_t arts_net_rdzv_txid_next(void) { return ++g_txid; }

#if PAIRS
static void pairing_fire(bool data) {
  void *arg = g_expect_arg;
  void (*f)(void *) = data ? g_expect_cb : g_expect_discard;
  g_expect_arg = NULL;
  if (arg == NULL || f == NULL) {
    fail("no expectation to fire");
  }
  f(arg);
}
#endif

/* ---- the wire: messages are captured, answers built from them ---- */

#define MAXSENT 16
static struct {
  int rank;
  unsigned int type;
  unsigned int len;
  /* A destroy notice: the units its home owed when it left. */
  uint32_t due;
  _Alignas(8) char buf[256];
} g_sent[MAXSENT];
static int g_nsent;

/* Runs once inside the next send of a message of type g_send_hook_type,
 * after it is recorded and before the sender goes on: what the receiving
 * ranks do with it, and answer, while the sending frame is still in its
 * send. */
static void (*g_send_hook)(void);
static unsigned int g_send_hook_type;

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  if (g_nsent == MAXSENT || length > sizeof(g_sent[0].buf)) {
    fail("too many messages");
  }
  unsigned int type = ((struct arts_msg_header_s *)message)->message_type;
  g_sent[g_nsent].rank = rank;
  g_sent[g_nsent].type = type;
  g_sent[g_nsent].len = length;
  memcpy(g_sent[g_nsent].buf, message, length);
  g_nsent++;
  void (*hook)(void) = g_send_hook;
  if (hook != NULL && type == g_send_hook_type) {
    g_send_hook = NULL;
    hook();
  }
}

#if CONT
/* A one-sided PUT, recorded among the messages in the order it was posted,
 * its local completion held for the test to run. */
#define MSG_PUT 0xfff0u
#define MAXPUTS 4
static struct put_rec {
  int rank;
  uint64_t addr, key, txid;
  const char *src;
  uint64_t len;
  void (*cb)(void *);
  void *arg;
  const char *call; /* the driven call the PUT was posted on */
  bool landed, done;
} g_puts[MAXPUTS];
static int g_nputs;
static bool g_puts_on;
static const char *g_call = "";

void arts_net_put_payload(int r, uint64_t a, uint64_t k, uint64_t t,
                          const void *s, uint64_t l, void (*cb)(void *),
                          void *arg) {
  if (!g_puts_on) {
    fail("arts_net_put_payload reached");
  }
  if (g_nputs == MAXPUTS || g_nsent == MAXSENT) {
    fail("too many PUTs");
  }
  g_puts[g_nputs] = (struct put_rec){.rank = r,
                                     .addr = a,
                                     .key = k,
                                     .txid = t,
                                     .src = (const char *)s,
                                     .len = l,
                                     .cb = cb,
                                     .arg = arg,
                                     .call = g_call};
  g_sent[g_nsent].rank = r;
  g_sent[g_nsent].type = MSG_PUT;
  g_sent[g_nsent].len = 0u;
  g_nsent++;
  g_nputs++;
}

void arts_db_buf_ref_release_cb(void *arg) {
  if (!g_puts_on) {
    fail("arts_db_buf_ref_release_cb reached");
  }
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}
#endif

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

static int sent_at(unsigned int type, int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == type && nth-- == 0) {
      return i;
    }
  }
  fail("an expected message did not leave");
  return -1;
}

/* Installed: the descriptor's control block names its GUID; a retired one is
 * answered with NULL, as the route table's. */
static size_t g_db_bytes;
static const char *g_miss_what;
static int g_copy_live_calls;
static arts_shared_ptr_t live_copy(arts_shared_ptr_t h, arts_guid_t key) {
  return (h != NULL && arts_shared_tag(h) == (uint64_t)key)
             ? arts_shared_copy(h)
             : NULL;
}
arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                             arts_guid_t key) {
  g_copy_live_calls++;
  arts_shared_ptr_t own = live_copy(h, key);
  if (own != NULL) {
    return own;
  }
  /* The caller reads nothing of the descriptor once the copy is refused: the
   * fill stands for its release. */
  if (h != NULL && g_expect_abort && g_miss_what != NULL) {
    memset(arts_shared_get(h), 0xA5, g_db_bytes);
  }
  return NULL;
}

/* The owner's lookup of a FORWARD: what the scenario installed, if any. */
static arts_shared_ptr_t g_lookup;
arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t guid) {
  if (g_lookup == NULL || arts_shared_tag(g_lookup) != (uint64_t)guid) {
    return NULL;
  }
  return arts_shared_copy(g_lookup);
}

#ifdef ARTS_RETENTION_RETAIN
/* A live handle is borrowed; otherwise the lookup's copy, which the caller
 * releases (the recall's). */
void *arts_route_table_borrow_or_lookup(arts_shared_ptr_t h, arts_guid_t guid,
                                        arts_shared_ptr_t *looked) {
  *looked = NULL;
  if (h != NULL && arts_shared_tag(h) == (uint64_t)guid) {
    return arts_shared_get(h);
  }
  *looked = arts_route_table_lookup_db(guid);
  return arts_shared_get(*looked);
}
#endif

/* The depth tells the deleter whether it runs inside a self-sent body.  Each
 * live self-send takes exactly one copy of the live handle, and only the
 * messages the unit drives are accepted. */
static int g_dispatch_depth;
static int g_copy_live_seen;

static void self_enter(const char *what) {
  if (strcmp(what, "MSG_DB_EXCL_REQUEST") != 0
#ifdef ARTS_RETENTION_RETAIN
      && strcmp(what, "MSG_DB_EXCL_FORWARD") != 0
#endif
  ) {
    fail("an unexpected self-send");
  }
  if (g_copy_live_calls != g_copy_live_seen + 1) {
    fail("a self-send did not take exactly one copy of the live handle");
  }
  g_copy_live_seen = g_copy_live_calls;
  g_dispatch_depth++;
}

static void self_leave(void) { g_dispatch_depth--; }

/* The miss a scenario expects: the block, the message and the copies taken
 * before it (1 where a self-send ran under its own count, 0 where a wire
 * entry resolved the name). */
static arts_guid_t g_miss_guid;
static int g_miss_copies;
/* Set by the wire entry's resolution before it ends in the miss: a self-send
 * never resolves the name. */
static bool g_in_resolve;

_Noreturn void arts_db_miss(arts_guid_t db_guid, const char *what) {
  if (!g_expect_abort || g_miss_what == NULL) {
    fail("a miss no scenario expected");
  }
  if (db_guid != g_miss_guid) {
    fail("the miss named another block");
  }
  if (strcmp(what, g_miss_what) != 0) {
    fail("the miss named another message");
  }
  if (g_copy_live_calls - g_copy_live_seen != g_miss_copies) {
    fail("the miss followed another number of copies than the entry's");
  }
  if (g_in_resolve != (g_miss_copies == 0)) {
    fail("the miss came by another path than the entry's");
  }
  g_miss_what = NULL;
  arts_exit(1, ARTS_EXIT_RUNTIME_ERROR);
}

#ifdef ARTS_RETENTION_RETAIN
/* The FORWARD wire entry's resolution: what the scenario installed, else the
 * miss. */
arts_shared_ptr_t arts_db_resolve(arts_guid_t guid, const char *what) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(guid);
  if (h == NULL) {
    g_in_resolve = true;
    arts_db_miss(guid, what);
  }
  return h;
}
#endif

/* ---- the EDT side: a parked waiter's EDT and its one dependence ---- */

struct fake_edt {
  struct arts_edt_s edt;
  arts_edt_dep_t depv[1];
  struct arts_dep_acq_s acq[1];
};
static struct fake_edt *g_edts[8];
static int g_nedts;
static int g_wakes;
/* At the next wake the block is retired and the test's reference goes.  That
 * reference stands for every reference held outside the self-sent bodies: the
 * install's and the acquiring EDT's slot pin, which the runtime holds across
 * the walk's send, so no schedule the runtime can reach drops it there; the
 * wake inside a self-sent body checks that the copies alone keep the body.
 * Where g_wake_refs is set, the descriptor must carry exactly that many
 * references just before: each frame around the wake holds its own count. */
static bool g_wake_destroys;
static int64_t g_wake_refs;
static struct arts_db_s *g_db;
/* Runs once inside the next wake: what the woken EDT and the ranks it
 * messages do before the waking frame goes on. */
static void (*g_wake_hook)(void);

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
/* Each wake in order: the EDT, and the cache word of the scenario's block as
 * the woken EDT finds it. */
#define MAXWAKES 16
static struct arts_edt_s *g_woke[MAXWAKES];
static uint64_t g_woke_word[MAXWAKES];
void arts_db_acquire_account(struct arts_edt_s *edt) {
  if (g_wakes < MAXWAKES) {
    g_woke[g_wakes] = edt;
    g_woke_word[g_wakes] =
        atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  }
  g_wakes++;
  void (*hook)(void) = g_wake_hook;
  g_wake_hook = NULL;
  if (hook != NULL) {
    hook();
  }
  if (g_wake_destroys) {
    g_wake_destroys = false;
#ifndef NDEBUG
    if (g_wake_refs != 0 &&
        arts_shared_debug_refs(g_db->self_cb) != g_wake_refs) {
      char m[96];
      snprintf(m, sizeof(m), "%lld references at the wake, expected %lld",
               (long long)arts_shared_debug_refs(g_db->self_cb),
               (long long)g_wake_refs);
      fail(m);
    }
#endif
    arts_shared_set_tag(g_db->self_cb, 0u);
    arts_shared_ptr_t h = g_db->self_cb;
    arts_shared_release(&h);
  }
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

static int g_deleted;
/* A second home on this rank, in the scenario that runs two: its deleter's
 * runs, and whether its retire detached it. */
static struct arts_db_s *g_db2;
static int g_deleted2;
static bool g_retired2;
/* A buffer the scenario's home owns, counted by its own deleter. */
static int g_buf_deleted;
static bool g_buf_counted;
/* The deleter fills the descriptor and keeps it (poisoned under the address
 * sanitizer) instead of freeing it, so a frame that writes it afterwards is
 * caught by the fill check, and one that reads it by the sanitizer. */
static bool g_poison;
static unsigned char *g_poisoned;

static void db_deleter(void *p) {
  if (p != g_db) {
    fail("the deleter ran on another object");
  }
  if (g_dispatch_depth != 0) {
    fail("the deleter ran inside a self-sent body");
  }
  g_deleted++;
  arts_db_cache_destructor(&g_db->cache);
  if (g_poison) {
    g_poisoned = (unsigned char *)g_db;
    memset(g_poisoned, 0xA5, g_db_bytes);
#if defined(__SANITIZE_ADDRESS__)
    ASAN_POISON_MEMORY_REGION(g_poisoned, g_db_bytes);
#endif
    return;
  }
  guard_stub_free(g_db);
}

static void db2_deleter(void *p) {
  if (p != g_db2) {
    fail("the deleter ran on another object");
  }
  g_deleted2++;
  arts_db_cache_destructor(&g_db2->cache);
  free(g_db2);
}

/* A caching rank's descriptor of the scenario's block beside its home, in
 * the scenarios whose notice runs its real body at that rank: its deleter's
 * runs, and whether its retire detached it. */
static struct arts_db_s *g_rdb;
static int g_rdeleted;
static bool g_rretired;
/* The cache word of the descriptor the last retire detached, read just
 * before it. */
static uint64_t g_word_at_retire;
#if CONT
/* Where set, the caching rank's deleter fills its stub and keeps it
 * (poisoned under the address sanitizer), as g_poison does the home's. */
static bool g_rpoison;
static unsigned char *g_rpoisoned;
static size_t g_rdb_bytes;
#endif

static void rdb_deleter(void *p) {
  if (p != g_rdb) {
    fail("the deleter ran on another object");
  }
  g_rdeleted++;
  arts_db_cache_destructor(&g_rdb->cache);
#if CONT
  if (g_rpoison) {
    g_rpoisoned = (unsigned char *)g_rdb;
    memset(g_rpoisoned, 0xA5, g_rdb_bytes);
#if defined(__SANITIZE_ADDRESS__)
    ASAN_POISON_MEMORY_REGION(g_rpoisoned, g_rdb_bytes);
#endif
    return;
  }
#endif
  guard_stub_free(g_rdb);
}

/* ---- the home's teardown: the retire and the roster's notices ---- */

/* Set by a scenario that tears its home down: no other reaches the retire
 * or sends a notice. */
static bool g_teardown;
/* A retire through the engine detached the scenario's block. */
static bool g_retired;
/* Retires that found the block retired already. */
static int g_retire_misses;
/* The runtime's live allocations when the scenario began. */
static long g_allocs_at_begin;

/* The home's teardown retires the descriptor as the route table's single
 * flight does: the first retire clears the tag and drops the install's
 * reference, which the test's stands for; a retire that finds the object's
 * tag cleared detaches nothing, releases nothing and answers false.  Those
 * answers are counted (g_retire_misses). */
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  if (!g_teardown) {
    fail("a retire in a scenario that tears no home down");
  }
  if (g_db2 != NULL && g_deleted2 == 0 && cb == g_db2->self_cb) {
    if (arts_shared_tag(cb) != (uint64_t)key) {
      g_retire_misses++;
      return false;
    }
    arts_shared_set_tag(cb, 0u);
    g_retired2 = true;
    arts_shared_ptr_t h = cb;
    arts_shared_release(&h);
    return true;
  }
  if (g_rdb != NULL && g_rdeleted == 0 && cb == g_rdb->self_cb) {
    if (arts_shared_tag(cb) != (uint64_t)key) {
      g_retire_misses++;
      return false;
    }
    g_word_at_retire =
        atomic_load_explicit(&g_rdb->cache.cache_state, memory_order_relaxed);
    arts_shared_set_tag(cb, 0u);
    g_rretired = true;
    arts_shared_ptr_t h = cb;
    arts_shared_release(&h);
    return true;
  }
  if (cb != g_db->self_cb) {
    fail("a retire of another object");
  }
  if (arts_shared_tag(cb) != (uint64_t)key) {
    g_retire_misses++;
    return false;
  }
  g_word_at_retire =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  arts_shared_set_tag(cb, 0u);
  g_retired = true;
  arts_shared_ptr_t h = cb;
  arts_shared_release(&h);
  return true;
}

static struct arts_db_s *home_named(arts_guid_t guid) {
  if (g_db2 != NULL && g_deleted2 == 0 && g_db2->cache.db_guid == guid) {
    return g_db2;
  }
  if (g_db->cache.db_guid != guid) {
    fail("a notice names a block no scenario made");
  }
  return g_db;
}

/* Runs inside the send of the notice just recorded, before the sender
 * returns: the rank answering at once, or the roster changing under the
 * walk. */
static void (*g_notice_hook)(void);

/* A roster rank is told of the destroy only by the frame whose retire
 * detached the block, so no notice precedes that retire, and the winning
 * frame's thread lists the home before its first notice.  The notice is
 * recorded with the messages the wire captured, as its sender builds it,
 * beside the units the home owed when it left. */
void arts_send_db_cache_destroy(unsigned int rank, arts_guid_t db_guid,
                                uint64_t home_token) {
  if (!g_teardown) {
    fail("a destroy notice in a scenario that tears no home down");
  }
  struct arts_db_s *home = home_named(db_guid);
  if (!(home == g_db2 ? g_retired2 : g_retired)) {
    fail("a destroy notice left before the block's retire");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, db_guid).named != 1u) {
    fail("a destroy notice left before its home was listed");
  }
#endif
  if (g_nsent == MAXSENT) {
    fail("too many messages");
  }
  struct arts_msg_cache_destroy_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CACHE_DESTROY);
  p.db_guid = db_guid;
  p.home_token = home_token;
  g_sent[g_nsent].rank = (int)rank;
  g_sent[g_nsent].type = MSG_DB_CACHE_DESTROY;
  g_sent[g_nsent].len = sizeof(p);
  g_sent[g_nsent].due =
      atomic_load_explicit(&home->destroy_round.due, memory_order_relaxed);
  memcpy(g_sent[g_nsent].buf, &p, sizeof(p));
  g_nsent++;
  void (*hook)(void) = g_notice_hook;
  g_notice_hook = NULL;
  if (hook != NULL) {
    hook();
  }
}

/* A caching rank's answer to a destroy notice, recorded with the messages the
 * wire captured as its sender builds it: the round's token echoed and, under
 * RETAIN, the read grants the notice cancelled. */
void arts_send_db_cache_destroy_ack(unsigned int home_rank, arts_guid_t db_guid,
                                    uint64_t home_token, uint32_t cancelled) {
  if (home_rank == arts_global_rank_id) {
    fail("a rank answered its own notice");
  }
  struct arts_msg_cache_destroy_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CACHE_DESTROY_ACK);
  p.db_guid = db_guid;
  p.home_token = home_token;
#ifdef ARTS_RETENTION_RETAIN
  p.cancelled = cancelled;
#else
  if (cancelled != 0u) {
    fail("a notice's answer reported a cancelled read grant under PURGE");
  }
#endif
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

#ifdef ARTS_RETENTION_PURGE
/* GONE, recorded with the messages the wire captured as its sender builds
 * it: the request's token echoed, and no cookie (an EXCL request's landing is
 * its stable buffer, which the token names).  To this rank's own request the
 * answer runs inline, as the sender runs it, and is counted, not recorded. */
static int g_self_gones;
void arts_send_db_gone(unsigned int requester_rank, arts_guid_t db_guid,
                       uint64_t token, uint64_t cookie) {
  if (cookie != 0u) {
    fail("a GONE echoed a cookie on EXCL");
  }
  struct arts_msg_gone_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GONE);
  p.db_guid = db_guid;
  p.token = token;
  if (requester_rank == arts_global_rank_id) {
    g_self_gones++;
    arts_handler_db_gone(&p);
    return;
  }
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
}
/* The destroy's answer a read request's closer owes: to the block's home with
 * the token the notice left, as its sender builds it, and counted, so that a
 * scenario tells it from the answer a notice sends itself. */
static int g_owed_answers;
void arts_send_db_notice_owed(struct arts_db_s *db, uint64_t home_token) {
  g_owed_answers++;
  arts_send_db_cache_destroy_ack(arts_guid_get_rank(db->cache.db_guid),
                                 db->cache.db_guid, home_token, 0u);
}
#endif

/* A requester's first-touch cache (rank REQ), or the block's home descriptor
 * (rank HOME) of a block a creator on rank `creator` made.  The control
 * block holds the test's reference, which stands for the install's. */
static void begin(const char *name, arts_guid_t guid, bool home,
                  unsigned int creator) {
  g_scenario = name;
  g_teardown = false;
  g_retired = false;
  g_retire_misses = 0;
  g_allocs_at_begin = g_live_allocs;
  arts_global_rank_id = home ? HOME : REQ;
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  if (home) {
    g_db = (struct arts_db_s *)aligned_alloc(64, sz);
    memset(g_db, 0, sz);
  } else {
    sz = (size_t)arts_db_cache_stub_size();
    g_db = (struct arts_db_s *)guard_stub_alloc(sz, _Alignof(struct arts_db_s));
    GUARD_STUB_CHECK_LAYOUT(sz);
  }
  g_db_bytes = sz;
  g_db->db_type = ARTS_DB;
  arts_db_init_kind_t kind = ARTS_DB_INIT_STUB;
  if (home) {
    kind = creator == HOME ? ARTS_DB_INIT_CREATOR_HOME : ARTS_DB_INIT_HOME_RECV;
  }
  arts_db_cache_init(&g_db->cache, guid, 0u, kind, creator);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)guid);
  g_deleted = 0;
  g_nsent = 0;
  g_wakes = 0;
  g_nedts = 0;
  g_expect_arg = NULL;
  g_lookup = NULL;
  g_malloc_hook = NULL;
  g_wake_destroys = false;
  g_wake_refs = 0;
  g_wake_hook = NULL;
  g_ensure_hook = NULL;
  g_poison = false;
  g_notice_hook = NULL;
  g_buf_counted = false;
  g_db2 = NULL;
  g_deleted2 = 0;
  g_retired2 = false;
  g_rdb = NULL;
  g_rdeleted = 0;
  g_rretired = false;
  g_word_at_retire = 0u;
  g_send_hook = NULL;
  g_expect_txid = 0u;
#if CONT
  g_rpoison = false;
  g_rpoisoned = NULL;
  g_puts_on = false;
  g_nputs = 0;
  g_call = "";
#endif
#ifdef ARTS_DEBUG_INJECTION
  g_fuzz_hook = NULL;
#endif
#ifdef ARTS_RETENTION_PURGE
  g_self_gones = 0;
  g_owed_answers = 0;
  g_n_covered = 0u;
  g_n_deferred = 0u;
  g_n_remote = 0u;
  g_n_local = 0u;
#endif
}

/* The block's retire, as the route table's: its control block's tag goes. */
static void retire(void) { arts_shared_set_tag(g_db->self_cb, 0u); }

static void check_wakes(int wakes) {
  if (g_wakes != wakes) {
    char m[96];
    snprintf(m, sizeof(m), "%d waiters woke, expected %d", g_wakes, wakes);
    fail(m);
  }
}

static void finish(void) {
  if (g_retire_misses != 0) {
    fail("a retire found the block retired already");
  }
  for (int i = 0; i < g_nedts; i++) {
    free(g_edts[i]);
  }
  printf("ok   %s\n", g_scenario);
}

static void end(int wakes) {
  check_wakes(wakes);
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
  finish();
}

/* The test's reference goes while the descriptor is retired, and the count
 * the scenario's last step drops must be the one that frees it. */
static void drop_ref_expect_held(void) {
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  if (g_deleted != 0) {
    fail("no count held the descriptor");
  }
}

/* After a scenario whose last reference the woken writer's destroy dropped:
 * the deleter ran once the frames let go, and nothing wrote the descriptor
 * after it. */
static void end_destroyed(int wakes) {
  check_wakes(wakes);
  if (g_wake_destroys) {
    fail("no waiter woke to destroy the block");
  }
  if (g_expect_arg != NULL) {
    fail("an expectation left unfired");
  }
  if (g_deleted != 1 || g_poisoned == NULL) {
    fail("the deleter did not run once the frames let go");
  }
#if defined(__SANITIZE_ADDRESS__)
  ASAN_UNPOISON_MEMORY_REGION(g_poisoned, g_db_bytes);
#endif
  for (size_t i = 0; i < g_db_bytes; i++) {
    if (g_poisoned[i] != 0xA5u) {
      fail("the descriptor was written after its deleter ran");
    }
  }
  guard_stub_free(g_poisoned);
  g_poisoned = NULL;
  g_poison = false;
  finish();
}

/* An EDT acquiring `db`'s block in `mode` through the arm's acquire body. */
static void acquire_on(struct arts_db_s *db, arts_db_access_mode_t mode) {
  struct fake_edt *f = (struct fake_edt *)calloc(1, sizeof(*f));
  f->edt.guid = 0xed0u + (arts_guid_t)g_nedts;
  f->edt.depc = 1u;
  f->edt.dep_acq = f->acq;
  f->depv[0].guid = db->cache.db_guid;
  f->depv[0].mode = mode;
  /* The slot's pin, which the firing frame stores; borrowed here, never
   * dropped. */
  f->acq[0].pin = db->self_cb;
  g_edts[g_nedts++] = f;
  struct arts_db_acquire_args_s a = {
      .edt = &f->edt, .db_guid = db->cache.db_guid, .slot = 0u};
  arts_handler_db_acquire(db, &a);
}
static void acquire(arts_db_access_mode_t mode) { acquire_on(g_db, mode); }

/* ---- the requests this rank sent, and their answers ---- */

static const struct arts_msg_excl_request_packet_s *request(int nth) {
  return (const struct arts_msg_excl_request_packet_s *)sent(
      MSG_DB_EXCL_REQUEST, nth);
}

static const struct arts_msg_excl_request_packet_s *
request_of(arts_db_access_mode_t mode) {
  for (int i = 0;; i++) {
    const struct arts_msg_excl_request_packet_s *r = request(i);
    if ((arts_db_access_mode_t)r->mode == mode) {
      if (r->token != arts_db_token(g_db)) {
        fail("a request did not name its descriptor");
      }
      return r;
    }
  }
}

#ifdef ARTS_RETENTION_RETAIN
/* The home's token, opaque to a rank that is not the home. */
#define HOME_TOKEN ((uint64_t)0x40e00u)
/* The answer, from the owner the home forwarded the request to: no payload,
 * or a one-sided one; a read grant marked for return when `tag` is set.
 * Either mode carries the home's token. */
static void deliver(arts_db_access_mode_t mode, bool payload, uint32_t tag) {
  const struct arts_msg_excl_request_packet_s *r = request_of(mode);
  struct arts_msg_excl_deliver_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_EXCL_DELIVER;
  p.header.rank = OTHER;
  p.db_guid = r->db_guid;
  p.mode = r->mode;
  p.tag = tag;
  p.data_size = 0u;
  p.rdzv_txid = payload ? 0x77u : 0u;
  p.token = r->token;
  p.home_token = HOME_TOKEN;
  arts_handler_db_excl_deliver(&p, sizeof(p));
}
static void grant(arts_db_access_mode_t mode, bool payload) {
  deliver(mode, payload, 0u);
}

/* A migration's landing and tokens are consumed by whoever grants it. */
static void check_migrate_consumed(void) {
  const struct arts_db_cache_s *c = &g_db->cache;
  if (c->migrate_rdzv.addr != 0u || c->migrate_rdzv.key != 0u ||
      c->migrate_rdzv.txid != 0u || c->migrate_token != 0u ||
      c->migrate_home_token != 0u) {
    fail("the self-grant left the migration's landing or tokens behind");
  }
}

/* A migration's CONFIRM names the home by the token its DELIVER carried. */
static void check_confirm(void) {
  const struct arts_msg_excl_confirm_packet_s *c =
      (const struct arts_msg_excl_confirm_packet_s *)sent(MSG_DB_EXCL_CONFIRM,
                                                          0);
  if (c->home_token != HOME_TOKEN) {
    fail("the CONFIRM did not echo the home's token");
  }
}
#else
static void grant(arts_db_access_mode_t mode, bool payload) {
  const struct arts_msg_excl_request_packet_s *r = request_of(mode);
  struct arts_msg_excl_grant_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_EXCL_GRANT;
  p.header.rank = HOME;
  p.db_guid = r->db_guid;
  p.mode = r->mode;
  p.data_size = 0u;
  p.rdzv_txid = payload ? 0x77u : 0u;
  p.token = r->token;
  arts_handler_db_excl_grant(&p, sizeof(p));
}

static void check_confirm(void) {}
#endif

/* ---- requester scenarios ---- */

static void read_granted(void) {
  begin("read axis closed by its grant", GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  grant(DB_MODE_RO, false);
  end(1);
}

static void write_granted(void) {
  begin("write axis closed by its grant", GUID_SIZED, false, HOME);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  check_confirm();
  end(1);
}

/* With both axes open, the block is retired and the install's reference
 * goes: the write answer, moving no bytes, finds the descriptor retired and
 * drops its own request's count and nothing else, confirming nothing.  Under
 * RETAIN the read answer does the same.  Under PURGE the read answer reads no
 * tag: it decides from owed in its own step, and with no answer owed (the
 * window between the notice's retire and its decision) it commits as on a
 * live cache, serving its reader and dropping its request's count.  Either
 * way the descriptor ends at the second answer. */
static void answer_retired(void) {
  begin("answers on a retired descriptor, both axes open", GUID_SIZED, false,
        HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  retire();
  drop_ref_expect_held();
  g_poison = true;
  grant(DB_MODE_RO, false);
  if (g_deleted != 0) {
    fail("the read answer dropped more than its own request's count");
  }
#ifdef ARTS_RETENTION_PURGE
  check_wakes(1);
  if (atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed) !=
      CACHE_MAKE(CACHE_ST_REQ, CACHE_ST_GRANT, 1u, 1u)) {
    fail("the read answer with no answer owed did not commit as on a live "
         "cache");
  }
#endif
  grant(DB_MODE_RW, false);
  if (count_sent(MSG_DB_EXCL_CONFIRM) != 0) {
    fail("a retired descriptor confirmed a migration");
  }
  if (g_deleted != 1) {
    fail("the write answer did not drop its own request's count");
  }
#ifdef ARTS_RETENTION_PURGE
  end_destroyed(1);
#else
  end_destroyed(0);
#endif
}

#if PAIRS
/* An answer whose bytes are still in flight to a retired descriptor's own
 * buffer: the count goes only once they have landed, or, when the teardown
 * finds they never did, with the discard, which owns it (no sweep reaches a
 * retired descriptor). */
static void retired_in_flight(bool landed) {
  begin(landed ? "retired requester keeps its count until the bytes land"
               : "retired requester's pairing discarded at teardown",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RW);
  retire();
  grant(DB_MODE_RW, true);
  drop_ref_expect_held();
  pairing_fire(landed);
  if (g_deleted != 1) {
    fail("the pairing did not release the count it owns");
  }
  if (count_sent(MSG_DB_EXCL_CONFIRM) != 0) {
    fail("a retired descriptor confirmed a migration");
  }
  finish();
}
#endif

#if PAIRS
static void paired(int how) {
  static const char *names[] = {
      "pairing callback closes the write axis",
      "pairing callback on a retired descriptor",
      "pairing discarded at teardown, the count the sweep's"};
  begin(names[how], GUID_SIZED, false, HOME);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, true);
  if (how == 1) {
    retire();
  }
  if (how == 2) {
    /* Teardown order: the sweep releases through the word, the discard ends
     * only its own context. */
    arts_db_sweep_open_items(g_db, g_db->self_cb);
    pairing_fire(false);
  } else {
    pairing_fire(true);
  }
  if (how == 0) {
    check_confirm();
  }
  end(how == 0 ? 1 : 0);
}
#endif

static void sweep_rows(void) {
  begin("teardown sweep drops one count per open axis", GUID_SIZED, false,
        HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* Runs `body` in a child and requires the runtime's fatal exit from it. */
static void expect_abort(void (*body)(void), const char *what) {
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    /* The fatal line the check prints is the expected outcome, not a verdict
     * of this test's run. */
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDOUT_FILENO);
    (void)dup2(devnull, STDERR_FILENO);
    g_expect_abort = true;
    body();
    _exit(0);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT) {
    fail(what);
  }
}

/* The home descriptor of a block of BYTES bytes a creator on OTHER made. */
static void begin_bytes(const char *name) {
  begin(name, GUID_BYTES, true, OTHER);
  atomic_store_explicit(&g_db->cache.db_size, BYTES, memory_order_relaxed);
}

/* A request from another rank that advertises no landing, as the engine
 * hands it to the home: under the dispatcher's pin. */
static void bare_request(unsigned int rank, arts_db_access_mode_t mode) {
  struct arts_db_excl_request_args_s a;
  memset(&a, 0, sizeof(a));
  a.requester = rank;
  a.db_guid = g_db->cache.db_guid;
  a.mode = (uint32_t)mode;
  a.token = FAR_TOKEN + rank;
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_request(g_db, &a);
  arts_shared_release(&pin);
}

/* Runs `body` in a child and requires the runtime's fatal exit from it with
 * `line` among what it wrote to its standard error. */
static void expect_fatal_line(void (*body)(void), const char *line,
                              const char *what) {
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe for the child's report");
  }
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[0]);
    g_expect_abort = true;
    body();
    _exit(0);
  }
  (void)close(fds[1]);
  char out[1024];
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
      WEXITSTATUS(status) != EXPECTED_ABORT || strstr(out, line) == NULL) {
    fail(what);
  }
}

#ifndef ARTS_USE_CXL
static void bare_write_far(void) { bare_request(REQ, DB_MODE_RW); }
static void bare_read_far(void) { bare_request(REQ, DB_MODE_RO); }
/* An acquire on the home rank: its request runs inline and advertises no
 * landing (where another rank owns the block the home draws one as it
 * forwards). */
static void own_write_acquire(void) {
  g_place_landing = true;
  acquire(DB_MODE_RW);
}

/* Runs `body` in a child and requires the home's refusal of a request that
 * advertised no landing for a block of BYTES bytes, from REQ. */
static void expect_refused(void (*body)(void), const char *what) {
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "excl: guid %lu: a request from rank %u advertised no "
                 "landing for a block of %u bytes",
                 (unsigned long)g_db->cache.db_guid, REQ, BYTES);
  expect_fatal_line(body, line, what);
}

/* Runs `body` in a child and requires it to return, the run going on, and
 * to leave what `served` requires of it. */
static void expect_served(void (*body)(void), bool (*served)(void),
                          const char *what) {
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDOUT_FILENO);
    (void)dup2(devnull, STDERR_FILENO);
    g_expect_abort = true;
    body();
    _exit(served() ? 0 : 1);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 0) {
    fail(what);
  }
}

/* Every requester on another rank sizes its landing from the block's name,
 * so one that advertises none for a block with bytes is refused where the
 * home takes it in, on either axis, ending the run with the plane's line. */
static void landing_less_refused(int axis) {
  begin_bytes(axis == 0
                  ? "landing-less write request from another rank refused"
                  : "landing-less read request from another rank refused");
  expect_refused(axis == 0 ? bare_write_far : bare_read_far,
                 "the home took in a landing-less request");
  end(0);
}

/* The home took its own write request in.  The creator, OTHER, holds the
 * block: under RETAIN, as its owner, the home's FORWARD asks it to migrate
 * the block to the home, into the landing the home drew as it forwarded;
 * under PURGE the request waits behind the creator's write turn, counted and
 * at the front of the queue, and nothing leaves or wakes. */
static bool own_request_taken(void) {
#ifdef ARTS_RETENTION_RETAIN
  if (g_nsent != 1 || g_sent[0].type != MSG_DB_EXCL_FORWARD ||
      g_sent[0].rank != (int)OTHER) {
    return false;
  }
  const struct arts_msg_excl_forward_packet_s *f =
      (const struct arts_msg_excl_forward_packet_s *)g_sent[0].buf;
  return f->mode == DB_MODE_RW && f->target == HOME &&
         f->token == arts_db_token(g_db) &&
         f->home_token == arts_db_token(g_db) && f->rdzv.txid != 0u;
#else
  unsigned int rank = ~0u;
  uint64_t token = 0u;
  return g_nsent == 0 && g_wakes == 0 &&
         EXCL_STATE_W(atomic_load_explicit(&g_db->lock_state,
                                           memory_order_relaxed)) == 2u &&
         arts_home_grantreq_queue_peek_linked(&g_db->rw_waiters, &rank, NULL,
                                              NULL, &token) &&
         rank == HOME && token == arts_db_token(g_db);
#endif
}

/* The home's own request advertises no landing for a block with bytes, and
 * the home takes it in. */
static void own_request_taken_in(void) {
  begin_bytes("home's own landing-less write request taken in");
  expect_served(own_write_acquire, own_request_taken,
                "the home refused its own request, or did not take it in");
  end(0);
}
#endif

#ifdef ARTS_RETENTION_RETAIN
static void set_one_reader_aside(void) {
  arts_excl_set_readers_aside(&g_db->cache, 1u);
}

/* The readers a serving transition sets aside go back into the cache word's
 * read field with the answer, so the add takes a count that fills the field
 * and refuses one past it. */
static void readers_aside_field_limit(void) {
  begin("readers set aside past the read field are fatal", GUID_SIZED, false,
        HOME);
  uint64_t limit = CACHE_OWNER_RC_MASK;
  uint64_t serving = CACHE_MAKE_FULL(1u, CACHE_ST_GRANT, CACHE_ST_REQ,
                                     ARTS_EXCL_NO_TARGET, 1u, 0u);
  uint64_t seed =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.cache_state, serving,
                        memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.ro_aside, (uint32_t)(limit - 1u),
                        memory_order_relaxed);
  set_one_reader_aside();
  if (atomic_load_explicit(&g_db->cache.ro_aside, memory_order_relaxed) !=
      (uint32_t)limit) {
    fail("the add did not fill the read field");
  }
  expect_abort(set_one_reader_aside,
               "a count set aside past the read field did not abort");
  atomic_store_explicit(&g_db->cache.ro_aside, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.cache_state, seed, memory_order_relaxed);
  end(0);
}
#endif

/* ---- the home's teardown ---- */

/* A destroy at the home, as the engine runs it: under the dispatcher's
 * pin. */
static void destroy_arrives(void) {
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_db_destroy_arrived(g_db);
  arts_shared_release(&pin);
}

/* The home descriptor of a block a creator on OTHER made and REQ cached: its
 * roster names both. */
static void round_baseline(void);
static void begin_teardown(const char *name) {
  begin(name, GUID_SIZED, true, OTHER);
  g_teardown = true;
  arts_rank_bitset_note(&g_db->cached_ranks, REQ);
  g_poison = true;
  round_baseline();
}

/* The home retired its block and sent, in all, one notice to OTHER and one to
 * REQ, each naming the block and carrying the home's token. */
static bool told_roster_once(void) {
  int to_req = 0, to_other = 0;
  for (int i = 0; i < g_nsent; i++) {
    const struct arts_msg_cache_destroy_packet_s *p =
        (const struct arts_msg_cache_destroy_packet_s *)g_sent[i].buf;
    if (g_sent[i].type != MSG_DB_CACHE_DESTROY ||
        p->db_guid != g_db->cache.db_guid ||
        p->home_token != arts_db_token(g_db)) {
      return false;
    }
    to_req += g_sent[i].rank == (int)REQ;
    to_other += g_sent[i].rank == (int)OTHER;
  }
  return g_retired && g_nsent == 2 && to_req == 1 && to_other == 1;
}

/* ---- the home's destroy round: its answers and its end ---- */

static int notice_index(int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_CACHE_DESTROY && nth-- == 0) {
      return i;
    }
  }
  fail("an expected destroy notice did not leave");
  return -1;
}

/* Whether each notice was answered. */
static bool g_answered[MAXSENT];

/* A notice reaches rank REQ, whose descriptor is g_rdb: the dispatcher's
 * lookup pins it while it is installed, and the notice's body runs on it (or
 * on a miss) and answers.  Returns the answer's cancelled count (none under
 * PURGE), after checking that the answer went to the home with the round's
 * token. */
static uint32_t notice_at_reader(arts_guid_t guid, uint64_t token) {
  unsigned int rank = arts_global_rank_id;
  arts_global_rank_id = REQ;
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = guid, .home_token = token, .sender = HOME};
  arts_shared_ptr_t pin =
      g_rdeleted == 0 ? live_copy(g_rdb->self_cb, guid) : NULL;
  int before = g_nsent;
  arts_handler_db_cache_destroy(arts_shared_get(pin), &a);
  arts_shared_release(&pin);
  arts_global_rank_id = rank;
  if (g_nsent != before + 1 ||
      g_sent[before].type != MSG_DB_CACHE_DESTROY_ACK ||
      g_sent[before].rank != (int)HOME ||
      g_sent[before].len !=
          sizeof(struct arts_msg_cache_destroy_ack_packet_s)) {
    fail("the notice at the caching rank was not answered once, to the home");
  }
  const struct arts_msg_cache_destroy_ack_packet_s *p =
      (const struct arts_msg_cache_destroy_ack_packet_s *)g_sent[before].buf;
  if (p->header.rank != REQ || p->db_guid != guid || p->home_token != token) {
    fail("the answer did not echo its notice");
  }
#ifdef ARTS_RETENTION_RETAIN
  if (p->pad != 0u) {
    fail("the answer did not echo its notice");
  }
  return p->cancelled;
#else
  return 0u;
#endif
}

/* The answer to the nth notice, as the rank it named sends it, echoing what
 * the notice carried, through the home's answer body.  Where the scenario
 * keeps rank REQ's descriptor, REQ's answer is the one its notice's body
 * sends, with the read grants it cancelled; every other answer cancelled
 * none. */
static void answer_notice(int nth) {
  int i = notice_index(nth);
  if (g_answered[i]) {
    fail("a notice answered twice");
  }
  g_answered[i] = true;
  const struct arts_msg_cache_destroy_packet_s *p =
      (const struct arts_msg_cache_destroy_packet_s *)g_sent[i].buf;
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = p->db_guid,
      .home_token = p->home_token,
      .sender = (unsigned int)g_sent[i].rank,
  };
  if (g_rdb != NULL && g_sent[i].rank == (int)REQ) {
    a.cancelled = notice_at_reader(p->db_guid, p->home_token);
  }
  arts_handler_db_cache_destroy_ack(&a);
}

/* A buffer the home's descriptor owns, with a deleter of its own. */
static void buf_free_counted(void *p) {
  g_buf_deleted++;
  free(p);
}
static void home_buffer_counted(void) {
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + BYTES);
  b->cb = arts_shared_make(b, buf_free_counted);
  arts_shared_slot_store(&g_db->cache.buffer, b->cb);
  g_buf_deleted = 0;
  g_buf_counted = true;
}

static int count_notices(void) {
  int n = 0;
  for (int i = 0; i < g_nsent; i++) {
    n += g_sent[i].type == MSG_DB_CACHE_DESTROY;
  }
  return n;
}

/* Inside the send of a notice: its rank answers at once. */
static void answer_first(void) { answer_notice(0); }
static void answer_each(void) {
  answer_notice(count_notices() - 1);
  g_notice_hook = answer_each;
}

static uint32_t due_now(struct arts_db_s *home) {
  return atomic_load_explicit(&home->destroy_round.due, memory_order_relaxed);
}

/* The notices sent so far for `home`, from the `first`th on: exactly one per
 * rank of `ranks`, in that order, each naming the block and the home's token
 * and leaving with `due[i]` units owed. */
static void check_notices(struct arts_db_s *home, int first, int n,
                          const unsigned int *ranks, const uint32_t *due) {
  if (count_notices() < first + n) {
    fail("a roster rank was not told");
  }
  for (int k = 0; k < n; k++) {
    int i = notice_index(first + k);
    const struct arts_msg_cache_destroy_packet_s *p =
        (const struct arts_msg_cache_destroy_packet_s *)g_sent[i].buf;
    if (g_sent[i].rank != (int)ranks[k] || p->db_guid != home->cache.db_guid ||
        p->home_token != arts_db_token(home)) {
      fail("the notices did not reach exactly the roster with the home's "
           "token");
    }
    if (g_sent[i].due != due[k]) {
      char m[128];
      snprintf(m, sizeof(m), "notice %d left with %u units owed, expected %u",
               k, g_sent[i].due, due[k]);
      fail(m);
    }
  }
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
static uint64_t g_started0;
#endif
static void round_baseline(void) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_started0 = arts_db_destroy_rounds_started();
#endif
  g_gives0 = g_gives;
  memset(g_answered, 0, sizeof(g_answered));
}

/* The scenario's `homes` rounds are over: each was counted as started once
 * and none is outstanding; their list entries read cleared and the thread's
 * prune frees them. */
static void rounds_over(unsigned int homes) {
  gives_check(homes);
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_destroy_rounds_started() != g_started0 + homes ||
      arts_db_destroy_rounds_outstanding() != 0) {
    fail("the rounds started or outstanding are off");
  }
#endif
#ifdef ARTS_RETIRED_HOME_REGISTRY
  struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(0u, 0u);
  if (p.nodes != homes || p.cleared != homes) {
    fail("a gone home's list entry does not read cleared");
  }
  arts_db_retired_home_prune();
  if (arts_db_retired_home_probe(0u, 0u).nodes != 0u) {
    fail("the prune left a cleared entry on the list");
  }
#else
  (void)homes;
#endif
}

/* The frames that still held the retired home let go, which leaves it to
 * the answers its notices still owe: the deleter runs with the last of them,
 * once, and frees everything the home allocated; `wakes` waiters woke in
 * all. */
static void end_torn_down_woken(arts_shared_ptr_t *held, int wakes) {
  if (g_deleted != 0) {
    fail("the descriptor went while a frame still held it");
  }
  arts_shared_release(held);
  int n = count_notices();
  uint32_t owed = 0u;
  for (int k = 0; k < n; k++) {
    owed += !g_answered[notice_index(k)];
  }
  if (owed == 0u ? g_deleted != 1 : (g_deleted != 0 || due_now(g_db) != owed)) {
    fail("the descriptor's end does not follow its round's last unit");
  }
  if (g_buf_counted && owed != 0u && g_buf_deleted != 0) {
    fail("the home's buffer went with an answer still owed");
  }
  for (int k = n - 1; k >= 0; k--) {
    if (!g_answered[notice_index(k)]) {
      answer_notice(k);
    }
  }
  if (g_deleted != 1) {
    fail("the descriptor did not go with the last of its round's answers "
         "and the frames");
  }
  if (g_buf_counted && g_buf_deleted != 1) {
    fail("the home's buffer did not go with its descriptor");
  }
  g_buf_counted = false;
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(wakes);
}
static void end_torn_down(arts_shared_ptr_t *held) {
  end_torn_down_woken(held, 0);
}

#ifdef ARTS_RETENTION_RETAIN
/* ---- home scenarios ---- */

/* Two destroys reach the home while it is still held (each on its own
 * dispatch pin), the second a program error.  The first retires the block
 * and only then tells each roster rank, once (a notice that precedes the
 * retire is refused where it is recorded); the second's retire detaches
 * nothing, so it tells no rank again. */
static void home_teardown_once(void) {
  begin_teardown("the home's teardown tells each roster rank once");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  /* REQ answers inside its own notice's send, before the walk reaches
   * OTHER; OTHER only once both frames let go. */
  g_notice_hook = answer_first;
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 2u});
  if (!told_roster_once()) {
    fail("the destroy did not retire the block and tell each roster rank "
         "exactly once");
  }
  destroy_arrives();
  printf("     notices 2 then %d, retires that found the block retired %d\n",
         g_nsent - 2, g_retire_misses);
  if (g_nsent != 2) {
    fail("a second destroy told the roster again");
  }
  g_retire_misses = 0;
  end_torn_down(&held);
}

static struct arts_db_excl_request_args_s far_request(unsigned int rank,
                                                          uint32_t mode) {
  struct arts_db_excl_request_args_s a;
  memset(&a, 0, sizeof(a));
  a.requester = rank;
  a.db_guid = g_db->cache.db_guid;
  a.mode = (arts_db_access_mode_t)mode;
  a.token = FAR_TOKEN + rank;
  return a;
}

static const struct arts_msg_excl_forward_packet_s *forward(int nth) {
  return (const struct arts_msg_excl_forward_packet_s *)sent(
      MSG_DB_EXCL_FORWARD, nth);
}

static void confirm_from(unsigned int rank) {
  struct arts_msg_excl_confirm_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = rank;
  p.db_guid = g_db->cache.db_guid;
  p.home_token = arts_db_token(g_db);
  arts_handler_db_excl_confirm(&p);
}

static void read_retained(void) {
  begin("read grant served and retained holds no home count", GUID_SIZED, true,
        OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &a);
  const struct arts_msg_excl_forward_packet_s *f = forward(0);
  if (f->mode != DB_MODE_RO || f->target != REQ || f->token != a.token ||
      f->home_token != arts_db_token(g_db)) {
    fail("the serve FORWARD did not carry the reader's token and the home's");
  }
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (LOCK_R(s) != 1u || LOCK_W(s) != 0u) {
    fail("the read grant was not counted");
  }
  end(0);
}

static void write_confirmed(bool retired) {
  begin(retired ? "CONFIRM on a retired home takes w-- and releases"
                : "w 0->1 takes the home count, its CONFIRM releases it",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  const struct arts_msg_excl_forward_packet_s *f = forward(0);
  if (f->mode != DB_MODE_RW || f->target != REQ || f->token != a.token ||
      f->home_token != arts_db_token(g_db)) {
    fail("the migrate FORWARD did not carry the two tokens");
  }
  if (retired) {
    retire();
    drop_ref_expect_held();
    confirm_from(REQ);
    if (g_deleted != 1) {
      fail("the CONFIRM on the retired home kept its count");
    }
    finish();
    return;
  }
  confirm_from(REQ);
  end(0);
}

static void write_chain(void) {
  begin("two migrations in a row hold one home count", GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s b = far_request(OTHER, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  arts_handler_db_excl_request(g_db, &b);
  confirm_from(REQ);
  /* The chain's next migration leaves for the new owner. */
  const struct arts_msg_excl_forward_packet_s *f = forward(1);
  if (f->target != OTHER || f->token != b.token ||
      f->home_token != arts_db_token(g_db)) {
    fail("the chained FORWARD did not carry the two tokens");
  }
  retire();
  drop_ref_expect_held();
  confirm_from(OTHER);
  if (g_deleted != 1) {
    fail("the chain's last CONFIRM kept the home count");
  }
  finish();
}

/* The home is the resident owner without the write permission; its own
 * write request migrates to itself inline: the write axis closes in the
 * self-grant and the home count in the CONFIRM it sends itself. */
static void self_migration(void) {
  begin("home's own write request granted by itself", GUID_SIZED, true, HOME);
  atomic_store_explicit(&g_db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  acquire(DB_MODE_RW);
  if (g_nsent != 0) {
    fail("the home's own request left the rank");
  }
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (LOCK_W(s) != 0u ||
      CACHE_RW_ST(atomic_load_explicit(
          &g_db->cache.cache_state, memory_order_relaxed)) != CACHE_ST_GRANT) {
    fail("the self-grant did not commit and confirm");
  }
  check_migrate_consumed();
  end(1);
}

/* The same self-migration, with every reference held outside the self-sent
 * bodies removed at the self-grant's wake: the block is retired, and the
 * test's reference goes, which stands for the install's and the walk's slot
 * pin (held across the send by the runtime, so this checks the copies, not a
 * reachable schedule).  At the wake the test's reference, the write request's
 * count, the request self-send's copy, the home's count and the FORWARD
 * self-send's copy hold the descriptor.  The CONFIRM the self-grant sends
 * itself finds the home retired, returns w to zero and drops the home's
 * count, and the self-grant drops the write request's, which leaves the
 * self-sent request's own: the deleter may run only once the request's body
 * has returned.  The poison check then forbids any touch after it, the
 * acquire's after its send included, which is stricter than the walk's pin
 * requires. */
static void self_migration_destroyed(void) {
  begin("home's own write request granted by itself, every outside "
        "reference dropped at the wake",
        GUID_SIZED, true, HOME);
  atomic_store_explicit(&g_db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  g_wake_destroys = true;
  g_wake_refs = 5;
  g_poison = true;
  acquire(DB_MODE_RW);
  if (g_nsent != 0) {
    fail("the home's own request left the rank");
  }
  end_destroyed(1);
}

/* A resident owner on another rank than the home, without the write
 * permission, is forwarded its own write request: the FORWARD's landing and
 * tokens are stashed, consumed by the grant it makes itself, and the home's
 * token goes back on the CONFIRM. */
static void owner_self_grant(void) {
  begin("resident owner's own write request granted by its FORWARD", GUID_SIZED,
        false, HOME);
  atomic_store_explicit(&g_db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  acquire(DB_MODE_RW);
  const struct arts_msg_excl_request_packet_s *r = request_of(DB_MODE_RW);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = r->db_guid;
  f.mode = DB_MODE_RW;
  f.target = REQ;
  f.rdzv.addr = 0x2000u;
  f.rdzv.key = 2u;
  f.rdzv.txid = 0x99u;
  f.token = r->token;
  f.home_token = HOME_TOKEN;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_forward(&f);
  check_confirm();
  check_migrate_consumed();
  end(1);
}

/* A FORWARD naming this resident rank as its own migration target while it
 * has no write request out is a grant for no request: fatal. */
static void self_grant_without_request(void) {
  begin("self-grant with no write request out is fatal", GUID_SIZED, false,
        HOME);
  atomic_store_explicit(&g_db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    /* The fatal line the check prints is the expected outcome, not a verdict
     * of this test's run. */
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDOUT_FILENO);
    (void)dup2(devnull, STDERR_FILENO);
    g_expect_abort = true;
    struct arts_msg_excl_forward_packet_s f;
    memset(&f, 0, sizeof(f));
    f.db_guid = g_db->cache.db_guid;
    f.mode = DB_MODE_RW;
    f.target = REQ;
    f.token = arts_db_token(g_db);
    f.home_token = HOME_TOKEN;
    g_lookup = g_db->self_cb;
    arts_handler_db_excl_forward(&f);
    _exit(0);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT) {
    fail("the self-grant without a write request out did not abort");
  }
  end(0);
}

#ifdef ARTS_DEBUG_INJECTION
/* At the decision-commit point right after a write request's CAS lifts w off
 * zero inside a read phase, another frame's read return flips the phase and
 * starts this migration, the new owner's writers run and the block is
 * destroyed, and the new owner's CONFIRM lands on the retired home.  The
 * home count must already be held: the descriptor outlives the CONFIRM, and
 * the request frame's own count (the engine's pin here) is the last. */
static bool migration_in_take_window(void) {
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (LOCK_W(s) != 1u || LOCK_R(s) != 1u) {
    return false; /* not yet past the write request's CAS */
  }
  g_fuzz_hook = NULL;
  struct arts_msg_excl_roret_packet_s ret;
  memset(&ret, 0, sizeof(ret));
  ret.header.rank = READER;
  ret.db_guid = g_db->cache.db_guid;
  ret.home_token = arts_db_token(g_db);
  arts_handler_db_excl_roret(&ret); /* the flip: FORWARD(migrate) to REQ */
  retire();
  arts_shared_ptr_t install = g_db->self_cb;
  arts_shared_release(&install); /* the teardown's drop of the install */
  confirm_from(REQ);
  if (g_deleted != 0) {
    fail("the home was freed under its request frame");
  }
  return true;
}

static void take_before_cas(void) {
  begin("home count taken before the CAS that lifts w", GUID_SIZED, true,
        OTHER);
  struct arts_db_excl_request_args_s rd = far_request(READER, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &rd); /* the read phase, r = 1 */
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  g_fuzz_hook = migration_in_take_window;
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_request(g_db, &a);
  if (g_fuzz_hook != NULL) {
    fail("the request frame passed no fuzz point after its CAS");
  }
  if (count_sent(MSG_DB_EXCL_FORWARD) != 2) {
    fail("the flip did not start the migration");
  }
  arts_shared_release(&pin);
  if (g_deleted != 1) {
    fail("the request frame's count was not the last");
  }
  finish();
}
#endif

/* A FORWARD that finds no block continues a request whose waiters still wait:
 * it ends the run at the wire entry's resolution. */
static arts_db_access_mode_t g_forward_mode;
static void forward_arrives(void) {
  struct arts_msg_excl_forward_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = GUID_SIZED;
  p.mode = g_forward_mode;
  p.target = REQ;
  p.token = FAR_TOKEN;
  p.home_token = g_forward_mode == DB_MODE_RW ? arts_db_token(g_db) : 0u;
  arts_handler_db_excl_forward(&p);
}
static void forward_missed(arts_db_access_mode_t mode) {
  begin(mode == DB_MODE_RO ? "read FORWARD that finds no block ends the run"
                           : "write FORWARD that finds no block ends the run",
        GUID_SIZED, false, HOME);
  arts_global_rank_id = OTHER;
  g_forward_mode = mode;
  g_miss_guid = GUID_SIZED;
  g_miss_what = "MSG_DB_EXCL_FORWARD";
  g_miss_copies = 0;
  expect_abort(forward_arrives, "a FORWARD that found no block did not end the "
                                "run at its miss");
  end(0);
}

/* A CONFIRM that finds the home retired takes its counting step and serves
 * none of the read requests held behind the write phase it ends: each was
 * pending at the destroy, and the home's teardown frees its node. */
static void retired_confirm_serves_nothing(void) {
  begin("CONFIRM on a retired home serves no held read", GUID_SIZED, true,
        OTHER);
  struct arts_db_excl_request_args_s w = far_request(OTHER, DB_MODE_RW);
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  struct arts_db_excl_request_args_s r2 = far_request(READER, DB_MODE_RO);
  struct arts_db_excl_request_args_s rw = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &w);
  arts_handler_db_excl_request(g_db, &r);  /* held behind the write phase */
  arts_handler_db_excl_request(g_db, &r2); /* held too */
  arts_handler_db_excl_request(g_db, &rw); /* queued behind OTHER's turn */
  confirm_from(OTHER);                     /* chains the turn to REQ */
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  retire();
  drop_ref_expect_held();
  confirm_from(REQ);
  if (count_sent(MSG_DB_EXCL_FORWARD) != forwards) {
    fail("the retired home answered a held read");
  }
  if (g_deleted != 1) {
    fail("the last CONFIRM kept the home count");
  }
  finish();
}

/* ---- the requester's two axes ---- */

#define ST_I CACHE_ST_IDLE
#define ST_Q CACHE_ST_REQ
#define ST_G CACHE_ST_GRANT
#define ST_GP CACHE_ST_GRANT_PURGE
#define OWNED(own, rws, ros, wc, rc)                                           \
  CACHE_MAKE_FULL(own, rws, ros, ARTS_EXCL_NO_TARGET, wc, rc)

static void check_cache(uint64_t want, uint32_t want_aside, const char *what) {
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  uint32_t a =
      atomic_load_explicit(&g_db->cache.ro_aside, memory_order_relaxed);
  if (w != want || a != want_aside) {
    char m[200];
    snprintf(m, sizeof(m), "%s (word=%llx aside=%u, expected %llx and %u)",
             what, (unsigned long long)w, a, (unsigned long long)want,
             want_aside);
    fail(m);
  }
}

/* The home forwards this rank its own read request: the token its request
 * carried and the home's, a landing the owner moves no bytes into. */
static void forward_own_read(void) {
  const struct arts_msg_excl_request_packet_s *r = request_of(DB_MODE_RO);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = r->db_guid;
  f.mode = DB_MODE_RO;
  f.target = arts_global_rank_id;
  f.rdzv = r->rdzv;
  f.token = r->token;
  f.home_token = HOME_TOKEN;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_forward(&f);
}

/* The nth return this rank sent: its own packet, to the home, naming the
 * block and carrying `token`. */
static void check_roret(int nth, uint64_t token, const char *what) {
  int at = -1;
  for (int i = 0, k = nth; i < g_nsent && at < 0; i++) {
    if (g_sent[i].type == MSG_DB_EXCL_RORET && k-- == 0) {
      at = i;
    }
  }
  if (at < 0) {
    fail(what);
  }
  const struct arts_msg_excl_roret_packet_s *p =
      (const struct arts_msg_excl_roret_packet_s *)g_sent[at].buf;
  if (g_sent[at].rank != (int)HOME || g_sent[at].len != sizeof(*p) ||
      p->db_guid != g_db->cache.db_guid || p->home_token != token) {
    fail(what);
  }
}

static void recall(void) {
  struct arts_msg_excl_recall_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_recall(&p);
}

/* Two readers park on the read request, the write request leaves beside it,
 * and a RECALL overtakes the read request's answer.  The migration's DELIVER
 * wakes the writer alone and sets both readers aside; a reader that arrives
 * at the owner is a local hit; the writer's release keeps the sticky grant;
 * the home forwards the read request to this rank, the owner: exactly the
 * two resume, the RO_RETURN goes back and the early token is cleared; a
 * RECALL after it finds the read axis idle. */
static void own_read_after_migration(void) {
  begin("the owner answers its own read request held through its migration",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2 ||
      request_of(DB_MODE_RO)->pad != 0u || request_of(DB_MODE_RW)->pad != 0u) {
    fail("each axis did not send its own request, its pad written 0");
  }
  recall();
  check_cache(OWNED(0, ST_Q, ST_Q, 1u, 2u) | CACHE_OWNER_LEASED_MASK, 0u,
              "the recall did not leave its token on the read request");
  grant(DB_MODE_RW, false);
  check_wakes(1);
  check_confirm();
  check_cache(OWNED(1, ST_G, ST_Q, 1u, 0u) | CACHE_OWNER_LEASED_MASK, 2u,
              "the migration did not set the parked readers aside");
  acquire(DB_MODE_RO); /* a local hit at the owner */
  check_wakes(2);
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 1u) | CACHE_OWNER_LEASED_MASK, 2u,
              "the writer's release moved the read axis");
  forward_own_read();
  check_wakes(4);
  if (count_sent(MSG_DB_EXCL_RORET) != 1 ||
      count_sent(MSG_DB_EXCL_DELIVER) != 0) {
    fail("the answer did not return the home's count alone");
  }
  check_roret(0, HOME_TOKEN,
              "the owner's answer did not return by its FORWARD's home token");
  check_cache(OWNED(1, ST_G, ST_I, 0u, 3u), 0u,
              "the answer did not return the readers set aside");
  recall();
  if (count_sent(MSG_DB_EXCL_RORET) != 1) {
    fail("a recall after the answer returned the count again");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  check_cache(OWNED(1, ST_G, ST_I, 0u, 0u), 0u,
              "the readers' releases left the word");
  end(4);
}

/* The owner's answer to its own read request is an answer like any other:
 * it acts on the descriptor the request's token names, whose block's slot a
 * retire has emptied, and there it commits nothing, resumes and sends
 * nothing, and drops the request's count. */
static void own_read_on_retired(void) {
  begin("the owner's answer to its own read request on a retired descriptor "
        "drops the count alone",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 0u), 1u,
              "the migration did not set the parked reader aside");
  int sent = g_nsent;
  retire();
  drop_ref_expect_held();
  forward_own_read();
  if (g_nsent != sent) {
    fail("the answer on a retired descriptor sent something");
  }
  if (g_deleted != 1) {
    fail("the answer on a retired descriptor kept the request's count");
  }
  check_wakes(1);
  finish();
}

/* The home rank's own requests run inline: the write request migrates the
 * block here from OTHER, and the read request waits behind that write phase.
 * The DELIVER's frame sends the CONFIRM inline, the CONFIRM's flip forwards
 * the held read request to this rank, the owner, and the answer and its
 * RO_RETURN run inline too: the readers must already be set aside. */
static void own_read_inline_at_home(void) {
  begin("the home answers its own read request inside its DELIVER's frame",
        GUID_SIZED, true, OTHER);
  acquire(DB_MODE_RW); /* a migration to this rank, FORWARD to OTHER */
  acquire(DB_MODE_RO); /* held behind the write phase */
  if (count_sent(MSG_DB_EXCL_FORWARD) != 1 || g_nsent != 1) {
    fail("the home's own requests left the rank");
  }
  struct arts_msg_excl_deliver_packet_s d;
  memset(&d, 0, sizeof(d));
  d.header.rank = OTHER;
  d.db_guid = g_db->cache.db_guid;
  d.mode = DB_MODE_RW;
  d.token = forward(0)->token;
  d.home_token = forward(0)->home_token;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_deliver(&d, sizeof(d));
  check_wakes(2);
  check_cache(OWNED(1, ST_G, ST_I, 1u, 1u), 0u,
              "the inline answer did not return the reader set aside");
  uint64_t ls = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (LOCK_W(ls) != 0u || LOCK_R(ls) != 0u ||
      LOCK_PHASE(ls) != EXCL_PHASE_IDLE || LOCK_OWNER(ls) != HOME) {
    fail("the home did not take the CONFIRM and the RO_RETURN");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  end(2);
}

/* The bytes leave this rank while its readers are set aside (their request
 * has not been counted at the home yet); a reader that arrives after parks
 * on the request, and the next owner's read DELIVER returns all of them. */
static void readers_aside_leave_with_the_bytes(void) {
  begin("readers set aside leave with the bytes and come back with the read "
        "grant",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  check_wakes(1);
  arts_db_release_rw(&g_db->cache, NULL);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = DB_MODE_RW;
  f.target = OTHER;
  f.rdzv.txid = 0u;
  f.token = FAR_TOKEN;
  f.home_token = HOME_TOKEN;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_forward(&f);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 1) {
    fail("the sticky owner did not ship to the next writer");
  }
  check_cache(OWNED(0, ST_I, ST_Q, 0u, 0u), 1u,
              "the ship took the readers set aside");
  acquire(DB_MODE_RO); /* parks on the read request */
  check_wakes(1);
  grant(DB_MODE_RO, false);
  check_wakes(3);
  check_cache(OWNED(0, ST_I, ST_G, 0u, 2u) | CACHE_OWNER_LEASED_MASK, 0u,
              "the read grant did not return the readers set aside");
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  end(3);
}

/* The writer a migration's DELIVER wakes runs and releases at once, the
 * home forwards the next migration and the bytes leave for OTHER, and
 * OTHER's read DELIVER of this rank's read request comes back, all before
 * the DELIVER's frame goes on: the parked reader was set aside before the
 * wake, so the read grant finds it. */
static void migration_ends_in_wake(void) {
  arts_db_release_rw(&g_db->cache, NULL);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = DB_MODE_RW;
  f.target = OTHER;
  f.token = FAR_TOKEN;
  f.home_token = HOME_TOKEN;
  g_lookup = g_db->self_cb;
  arts_handler_db_excl_forward(&f);
  check_cache(OWNED(0, ST_I, ST_Q, 0u, 0u), 1u,
              "the reader was not set aside before the writer woke");
  grant(DB_MODE_RO, false);
}

static void readers_aside_before_the_wake(void) {
  begin("readers are set aside before the migration wakes a writer", GUID_SIZED,
        false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_wake_hook = migration_ends_in_wake;
  grant(DB_MODE_RW, false);
  check_wakes(2);
  check_cache(OWNED(0, ST_I, ST_G, 0u, 1u) | CACHE_OWNER_LEASED_MASK, 0u,
              "the read grant did not return the reader set aside");
  arts_db_release_ro(&g_db->cache);
  end(2);
}

/* The serve's gate holds for the batch it drains.  The owner, its write
 * grant sticky, is forwarded C's read: thread A passes the gate and demotes,
 * and stalls before its drain.  Meanwhile thread B serves C, a local writer
 * W asks for the write turn and the home grants it to this resident rank, W
 * runs, and D's read is forwarded and parked behind W.  A then drains D's
 * node: it must judge the gate again on a later word and push D back, and
 * W's release serves D. */
static void serve_stall(void) {
  /* B */
  owner_serve_readers(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 1) {
    fail("the second server did not serve C");
  }
  /* W */
  acquire(DB_MODE_RW);
  const struct arts_msg_excl_request_packet_s *r = request_of(DB_MODE_RW);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = r->db_guid;
  f.mode = DB_MODE_RW;
  f.target = REQ;
  f.token = r->token;
  f.home_token = HOME_TOKEN;
  arts_handler_db_excl_forward(&f);
  check_confirm();
  check_wakes(1);
  /* D */
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = r->db_guid;
  f.mode = DB_MODE_RO;
  f.target = READER;
  f.token = FAR_TOKEN + READER;
  f.home_token = HOME_TOKEN;
  f.tag = 1u;
  arts_handler_db_excl_forward(&f);
}

static int delivers_to(unsigned int rank) {
  int n = 0;
  for (int i = 0; i < g_nsent; i++) {
    n += g_sent[i].type == MSG_DB_EXCL_DELIVER && g_sent[i].rank == (int)rank;
  }
  return n;
}

/* Every read DELIVER the owner sent carries the home's token its serve
 * FORWARD named. */
static void check_serve_tokens(void) {
  for (int i = 0; i < g_nsent; i++) {
    const struct arts_msg_excl_deliver_packet_s *d =
        (const struct arts_msg_excl_deliver_packet_s *)g_sent[i].buf;
    if (g_sent[i].type == MSG_DB_EXCL_DELIVER && d->mode == DB_MODE_RO &&
        d->home_token != HOME_TOKEN) {
      fail("a read DELIVER did not carry the home's token its serve named");
    }
  }
}

static void serve_rejudges_gate(void) {
  begin("the serve judges its gate again after its drain", GUID_SIZED, false,
        HOME);
  atomic_store_explicit(&g_db->cache.cache_state, OWNED(1, ST_G, ST_I, 0u, 0u),
                        memory_order_relaxed);
  g_lookup = g_db->self_cb;
  g_ensure_hook = serve_stall;
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = DB_MODE_RO;
  f.target = OTHER;
  f.token = FAR_TOKEN + OTHER;
  f.home_token = HOME_TOKEN;
  arts_handler_db_excl_forward(&f); /* A */
  if (g_ensure_hook != NULL) {
    fail("the serve never reached its drain");
  }
  if (delivers_to(OTHER) != 1 || delivers_to(READER) != 0) {
    fail("a read copy left while a writer of this rank was live");
  }
  check_serve_tokens();
  check_cache(OWNED(1, ST_G, ST_I, 1u, 0u), 0u,
              "the writer does not hold the write grant");
  arts_db_release_rw(&g_db->cache, NULL);
  if (delivers_to(READER) != 1) {
    fail("the writer's release did not serve the read pushed back");
  }
  check_serve_tokens();
  check_cache(OWNED(1, ST_I, ST_I, 0u, 0u), 0u,
              "the serve did not relinquish the write grant");
  end(1);
}

static void read_grant_at_owner(void) { grant(DB_MODE_RO, false); }

static void own_read_not_owner(void) { forward_own_read(); }

/* A read DELIVER never meets this rank resident, and the home forwards a
 * rank its own read request only when it names that rank the owner. */
static void stray_read_answers(void) {
  begin("a read grant at an owner, and its own read forwarded to a rank that "
        "is not the owner, are fatal",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  expect_abort(own_read_not_owner,
               "the owner's answer at a rank that is not the owner did not "
               "abort");
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  expect_abort(read_grant_at_owner, "a read grant at an owner did not abort");
  forward_own_read();
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  end(2);
}

static void sweep_home(void) {
  begin("teardown sweep drops the home count of an unconfirmed write request",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* ---- a read grant's debt and its home's token: the reader ---- */

static void token_at_wake(void) {
  if (atomic_load_explicit(&g_db->cache.ro_home_token, memory_order_relaxed) !=
      HOME_TOKEN) {
    fail("a reader woke before its grant kept the home's token");
  }
}

/* A cache starts with no home token; the read DELIVER keeps the one it
 * carries before any reader it serves wakes, and the retained grant's zero
 * edge sends nothing. */
static void read_keeps_token(void) {
  begin("a read grant keeps the home's token before its readers wake",
        GUID_SIZED, false, HOME);
  if (atomic_load_explicit(&g_db->cache.ro_home_token, memory_order_relaxed) !=
      0u) {
    fail("a new cache holds a home's token");
  }
  acquire(DB_MODE_RO);
  g_wake_hook = token_at_wake;
  deliver(DB_MODE_RO, false, 0u);
  check_wakes(1);
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("a retained read grant returned at its zero edge");
  }
  end(1);
}

/* A grant marked for return, by the home or by a recall that overtook it,
 * returns at its zero edge, and a resting grant to the recall that retires
 * it; each return carries the token the grant kept. */
static void read_returns_by_token(int how) {
  static const char *names[] = {
      "a marked read grant's zero edge returns it by the home's token",
      "a recall that retires a resting read grant returns it by the home's "
      "token",
      "a read grant a recall overtook returns at its zero edge by the home's "
      "token"};
  begin(names[how], GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  if (how == 2) {
    recall();
  }
  deliver(DB_MODE_RO, false, how == 0 ? 1u : 0u);
  if (how == 2) {
    check_cache(OWNED(0, ST_I, ST_GP, 0u, 1u) | CACHE_OWNER_LEASED_MASK, 0u,
                "the grant the recall overtook was not marked for return");
  }
  arts_db_release_ro(&g_db->cache);
  if (how == 1) {
    if (count_sent(MSG_DB_EXCL_RORET) != 0) {
      fail("a retained read grant returned at its zero edge");
    }
    recall();
  }
  if (count_sent(MSG_DB_EXCL_RORET) != 1) {
    fail("the read grant was not returned once");
  }
  check_roret(0, HOME_TOKEN, "the return did not carry the home's token");
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u), 0u, "the return left its debt");
  end(1);
}

/* The destroy round's token, which a notice carries and its answer echoes. */
#define ROUND_TOKEN ((uint64_t)0x40e40u)

/* The destroy's notice at this rank, its body on the descriptor the
 * dispatcher's lookup pinned (`*pin`, which the caller releases).  Returns the
 * answer's cancelled count, after checking that the notice retired the cache
 * and was answered once, to the home, echoing it. */
static uint32_t notice_here(arts_shared_ptr_t *pin) {
  struct arts_db_cache_destroy_args_s a = {.db_guid = g_db->cache.db_guid,
                                           .home_token = ROUND_TOKEN,
                                           .sender = HOME};
  *pin = arts_shared_copy(g_db->self_cb);
  int before = g_nsent;
  arts_handler_db_cache_destroy(g_db, &a);
  if (!g_retired) {
    fail("the notice did not retire the cache");
  }
  if (g_nsent != before + 1 ||
      g_sent[before].type != MSG_DB_CACHE_DESTROY_ACK ||
      g_sent[before].rank != (int)HOME ||
      g_sent[before].len !=
          sizeof(struct arts_msg_cache_destroy_ack_packet_s)) {
    fail("the notice was not answered once, to the home");
  }
  const struct arts_msg_cache_destroy_ack_packet_s *p =
      (const struct arts_msg_cache_destroy_ack_packet_s *)g_sent[before].buf;
  if (p->header.rank != REQ || p->db_guid != g_db->cache.db_guid ||
      p->home_token != ROUND_TOKEN || p->pad != 0u) {
    fail("the answer did not echo its notice");
  }
  return p->cancelled;
}

/* The retired cache goes with the notice's pin, the last count on it. */
static void end_notice(arts_shared_ptr_t *pin, int wakes) {
  check_wakes(wakes);
  if (g_deleted != 0) {
    fail("the retired cache went under the notice's pin");
  }
  arts_shared_release(pin);
  if (g_deleted != 1) {
    fail("the retired cache did not go with the notice's pin");
  }
  finish();
}

/* The notice cancels a resting grant before its retire and says 1; a recall
 * that trails it misses and sends nothing. */
static void notice_cancels_resting(void) {
  begin("the notice cancels a resting read grant and says 1; a later recall "
        "misses",
        GUID_SIZED, false, HOME);
  g_teardown = true;
  acquire(DB_MODE_RO);
  deliver(DB_MODE_RO, false, 0u);
  arts_db_release_ro(&g_db->cache);
  arts_shared_ptr_t pin;
  if (notice_here(&pin) != 1u) {
    fail("the answer did not report the cancelled grant");
  }
  if (g_word_at_retire != OWNED(0, ST_I, ST_I, 0u, 0u)) {
    fail("the cancel did not precede the retire");
  }
  recall();
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("a cancelled read grant was returned");
  }
  end_notice(&pin, 1);
}

/* The notice cancels a marked grant whose reader still holds it, keeping the
 * reader's count, and says 1; the reader's release then sends nothing. */
static void notice_cancels_marked_live(void) {
  begin("the notice cancels a marked read grant its reader holds and says 1; "
        "the release sends nothing",
        GUID_SIZED, false, HOME);
  g_teardown = true;
  acquire(DB_MODE_RO);
  deliver(DB_MODE_RO, false, 1u);
  arts_shared_ptr_t pin;
  if (notice_here(&pin) != 1u) {
    fail("the answer did not report the cancelled grant");
  }
  if (g_word_at_retire != OWNED(0, ST_I, ST_I, 0u, 1u)) {
    fail("the cancel did not precede the retire, or moved the reader count");
  }
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("a release after the cancel returned the grant");
  }
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u), 0u,
              "the release after the cancel left the word");
  end_notice(&pin, 1);
}

/* With no read grant held, the notice moves nothing and says 0: a pending
 * read request, with or without the early token (its count keeps the retired
 * cache until its answer), an idle cache, and a grant a recall's return
 * closed before the notice. */
static void notice_finds_no_grant(int how) {
  static const char *names[] = {
      "the notice leaves a pending read request and says 0",
      "the notice leaves a pending read request with the early token and says "
      "0",
      "the notice leaves an idle cache and says 0",
      "the notice finds a grant a recall returned first and says 0"};
  begin(names[how], GUID_SIZED, false, HOME);
  g_teardown = true;
  if (how != 2) {
    acquire(DB_MODE_RO);
  }
  if (how == 1) {
    recall();
  }
  if (how == 3) {
    deliver(DB_MODE_RO, false, 0u);
    arts_db_release_ro(&g_db->cache);
    recall();
    check_roret(0, HOME_TOKEN, "the recall did not return by the home's token");
  }
  uint64_t before =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  arts_shared_ptr_t pin;
  if (notice_here(&pin) != 0u) {
    fail("the answer reported a grant the notice did not cancel");
  }
  if (g_word_at_retire != before ||
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed) !=
          before) {
    fail("the notice moved a word that holds no read grant");
  }
  if (how == 0 || how == 1) {
    arts_shared_release(&pin);
    if (g_deleted != 0) {
      fail("the open read request's count did not keep the retired cache");
    }
    deliver(DB_MODE_RO, false, 0u);
    if (g_deleted != 1) {
      fail("the read answer on the retired cache kept its request's count");
    }
    check_wakes(0);
    finish();
    return;
  }
  end_notice(&pin, how == 3 ? 1 : 0);
}

/* ---- a read grant's debt and its home's token: the home ---- */

/* A return at the home, its packet built as its sender builds it: acted on by
 * the token it carries, with no lookup to find the home. */
static void roret_from(unsigned int rank, uint64_t token) {
  struct arts_msg_excl_roret_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_RORET);
  p.header.rank = rank;
  p.db_guid = g_db->cache.db_guid;
  p.home_token = token;
  g_lookup = NULL;
  arts_handler_db_excl_roret(&p);
}

/* The home's token on every serve FORWARD (here the flip's drain of a read
 * held through a write phase) and on the read DELIVER the home rank sends as
 * the owner. */
static void serves_carry_home_token(bool owner_home) {
  if (!owner_home) {
    begin("the flip's serve FORWARD carries the home's token", GUID_SIZED, true,
          OTHER);
    struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
    struct arts_db_excl_request_args_s r = far_request(READER, DB_MODE_RO);
    arts_handler_db_excl_request(g_db, &w);
    arts_handler_db_excl_request(g_db, &r); /* held behind the write phase */
    confirm_from(REQ);                      /* the flip serves it */
    const struct arts_msg_excl_forward_packet_s *f = forward(1);
    if (f->mode != DB_MODE_RO || f->target != READER || f->token != r.token ||
        f->home_token != arts_db_token(g_db)) {
      fail("the flip's serve FORWARD did not carry the reader's token and the "
           "home's");
    }
    end(0);
    return;
  }
  begin("the read DELIVER the home sends as the owner carries its token",
        GUID_SIZED, true, HOME);
  arts_db_release_rw(&g_db->cache, NULL); /* the creator's hold: sticky */
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &a);
  const struct arts_msg_excl_deliver_packet_s *d =
      (const struct arts_msg_excl_deliver_packet_s *)g_sent[0].buf;
  if (g_nsent != 1 || g_sent[0].type != MSG_DB_EXCL_DELIVER ||
      g_sent[0].rank != (int)REQ || d->mode != DB_MODE_RO ||
      d->token != a.token || d->home_token != arts_db_token(g_db)) {
    fail("the owner's read DELIVER did not carry the reader's token and the "
         "home's");
  }
  end(0);
}

/* A return by the home's token, with no lookup, on the live word: it ends
 * the read phase, or flips it to the queued writer, whose migration leaves. */
static void return_by_token(bool writer) {
  begin(writer ? "a return by the home's token flips the read phase to the "
                 "queued writer"
               : "a return by the home's token ends the read phase",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  if (writer) {
    struct arts_db_excl_request_args_s w = far_request(READER, DB_MODE_RW);
    arts_handler_db_excl_request(g_db, &w);
    if (count_sent(MSG_DB_EXCL_RECALL) != 1) {
      fail("the writer did not recall the resting read grant");
    }
  }
  roret_from(REQ, arts_db_token(g_db));
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (!writer) {
    if (s != LOCK_MAKE(EXCL_PHASE_IDLE, OTHER, 0u, 0u)) {
      fail("the return by token did not end the read phase");
    }
    end(0);
    return;
  }
  if (s != LOCK_MAKE(EXCL_PHASE_RW, OTHER, 1u, 0u)) {
    fail("the return by token did not flip to the queued writer");
  }
  const struct arts_msg_excl_forward_packet_s *f = forward(1);
  if (f->mode != DB_MODE_RW || f->target != READER ||
      f->home_token != arts_db_token(g_db)) {
    fail("the flip did not migrate the block to the writer");
  }
  confirm_from(READER);
  end(0);
}

/* Rank REQ's descriptor of the scenario's block beside its home: a stub whose
 * word is `word`, keeping the home's token where it holds a read grant.  Its
 * control block holds the test's reference, which stands for REQ's
 * install. */
static void reader_begin(uint64_t word) {
  size_t sz = (size_t)arts_db_cache_stub_size();
  g_rdb = (struct arts_db_s *)guard_stub_alloc(sz, _Alignof(struct arts_db_s));
  g_rdb->db_type = ARTS_DB;
  unsigned int rank = arts_global_rank_id;
  arts_global_rank_id = REQ;
  arts_db_cache_init(&g_rdb->cache, g_db->cache.db_guid, 0u, ARTS_DB_INIT_STUB,
                     OTHER);
  arts_global_rank_id = rank;
  atomic_store_explicit(&g_rdb->cache.cache_state, word, memory_order_relaxed);
  if (CACHE_GRANTED(word)) {
    atomic_store_explicit(&g_rdb->cache.ro_home_token, arts_db_token(g_db),
                          memory_order_relaxed);
  }
  g_rdb->self_cb = arts_shared_make(g_rdb, rdb_deleter);
  arts_shared_set_tag(g_rdb->self_cb, (uint64_t)g_db->cache.db_guid);
}

/* A read grant resting at REQ, its debt owed to the home. */
#define RESTING_GRANT (OWNED(0, ST_I, ST_G, 0u, 0u) | CACHE_OWNER_LEASED_MASK)

static void check_torn(uint32_t w, uint32_t r, unsigned int owner,
                       const char *what) {
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (s != LOCK_MAKE(EXCL_PHASE_TORN, owner, w, r)) {
    char m[200];
    snprintf(m, sizeof(m), "%s (word=%llx, expected torn w=%u r=%u owner=%u)",
             what, (unsigned long long)s, w, r, owner);
    fail(m);
  }
}

static void check_reader_gone(void) {
  if (!g_rretired || g_rdeleted != 1) {
    fail("REQ's cache did not go with its notice");
  }
}

/* A resting grant at REQ is cancelled by REQ's notice, whose answer says 1:
 * that answer takes the torn word's r to zero and drops the count for the
 * debts, and the descriptor goes with the last of it, the round's last unit
 * and the frames: with the answer inside its notice's send, or after both
 * frames let go. */
static void teardown_cancels_remote_grant(bool inside) {
  begin_teardown(inside ? "a remote grant cancelled inside its notice's send "
                          "drops the count for the debts"
                        : "a remote grant cancelled after the frames let go "
                          "drops the count for the debts");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r); /* served, resting at REQ */
  reader_begin(RESTING_GRANT);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  if (inside) {
    g_notice_hook = answer_first;
  }
  destroy_arrives();
  check_torn(0u, inside ? 0u : 1u, OTHER,
             inside ? "the answer inside its notice's send did not take its "
                      "cancelled grant"
                    : "the teardown did not tear the word with the grant owed");
  end_torn_down(&held);
  check_reader_gone();
}

/* REQ's recall at REQ: its resting grant is retired and the return leaves
 * for the home, carrying the token the grant kept.  Returns where the return
 * was recorded. */
static int recall_at_reader(void) {
  unsigned int rank = arts_global_rank_id;
  arts_global_rank_id = REQ;
  struct arts_msg_excl_recall_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_RECALL);
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  g_lookup = g_rdb->self_cb;
  int at = g_nsent;
  arts_handler_db_excl_recall(&p);
  g_lookup = NULL;
  arts_global_rank_id = rank;
  const struct arts_msg_excl_roret_packet_s *ret =
      (const struct arts_msg_excl_roret_packet_s *)g_sent[at].buf;
  if (g_nsent != at + 1 || g_sent[at].type != MSG_DB_EXCL_RORET ||
      g_sent[at].rank != (int)HOME || g_sent[at].len != sizeof(*ret) ||
      ret->header.rank != REQ || ret->db_guid != g_db->cache.db_guid ||
      ret->home_token != arts_db_token(g_db)) {
    fail("the recall did not return the grant by the home's token");
  }
  return at;
}

/* The return a recall sent before the notice trails the teardown: REQ's
 * answer says 0, the round ends with the descriptor kept by the count for
 * the debts, torn with r = 1, and the return, acted on by its token with no
 * lookup, drops that count: the descriptor goes exactly then. */
static void return_trails_teardown(void) {
  begin_teardown("a return sent before the notice trails the teardown: the "
                 "torn word takes it by its token and the home goes with it");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  reader_begin(RESTING_GRANT);
  int ret = recall_at_reader();
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(0u, 1u, OTHER,
             "the teardown did not tear the word, a return owed");
  answer_notice(0); /* REQ: nothing to cancel */
  if (((const struct arts_msg_cache_destroy_ack_packet_s *)sent(
           MSG_DB_CACHE_DESTROY_ACK, 0))
          ->cancelled != 0u) {
    fail("REQ's answer reported a grant its recall had returned");
  }
  answer_notice(1);
  check_reader_gone();
  if (due_now(g_db) != 0u) {
    fail("the round did not end with its answers");
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("the home went with its round, a return still owed");
  }
  check_torn(0u, 1u, OTHER, "the round's end moved the torn word");
  struct arts_msg_excl_roret_packet_s p;
  memcpy(&p, g_sent[ret].buf, sizeof(p));
  g_lookup = NULL;
  arts_handler_db_excl_roret(&p);
  if (g_deleted != 1) {
    fail("the trailing return did not drop the count for the debts");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

/* After a teardown that left r at zero: the held frame's count and the
 * round's are all that is left, the count for the debts dropped once. */
static void check_refs_after_tear(void) {
#ifndef NDEBUG
  int64_t refs = arts_shared_debug_refs(g_db->self_cb);
  if (refs != 2) {
    char m[160];
    snprintf(m, sizeof(m),
             "%lld references after the teardown, expected 2 (the held "
             "frame's and the round's)",
             (long long)refs);
    fail(m);
  }
#endif
}

/* With no read grant owed, the teardown drops the count for the debts at
 * once: the held frame and the round's count are all it leaves. */
static void teardown_drops_at_once(void) {
  begin_teardown("a teardown with no read grant owed drops the count for the "
                 "debts at once");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(0u, 0u, OTHER, "the teardown did not tear the idle word");
  check_refs_after_tear();
  end_torn_down(&held);
}

#if defined(ARTS_DEBUG_INJECTION) && !defined(NDEBUG)
static int64_t g_refs_at_entry;

/* At the teardown's fuzz point before its torn CAS: the round's count and the
 * count for the debts are held, the install's is gone; a return that lands
 * there takes the live row, the word not yet torn. */
static bool return_before_tear(void) {
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (!g_retired || LOCK_PHASE(s) == EXCL_PHASE_TORN) {
    return false;
  }
  g_fuzz_hook = NULL;
  int64_t refs = arts_shared_debug_refs(g_db->self_cb);
  if (refs != g_refs_at_entry - 1 + 2) {
    char m[160];
    snprintf(m, sizeof(m),
             "%lld references before the torn CAS, expected %lld: the count "
             "for the debts is not taken before it",
             (long long)refs, (long long)(g_refs_at_entry + 1));
    fail(m);
  }
  roret_from(REQ, arts_db_token(g_db));
  if (atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) !=
      LOCK_MAKE(EXCL_PHASE_IDLE, OTHER, 0u, 0u)) {
    fail("the return before the torn CAS did not take the live row");
  }
  return true;
}

/* The count for the debts is taken before the torn CAS; a return in that
 * window takes the live row and drops nothing, and the torn CAS, finding r at
 * zero, drops the count at once. */
static void count_before_tear(void) {
  begin_teardown("the count for the debts is taken before the torn CAS; a "
                 "return in that window takes the live row");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  g_refs_at_entry = arts_shared_debug_refs(g_db->self_cb);
  g_fuzz_hook = return_before_tear;
  arts_db_destroy_arrived(g_db);
  arts_shared_release(&pin);
  if (g_fuzz_hook != NULL) {
    fail("the teardown passed no fuzz point before its torn CAS");
  }
  check_torn(0u, 0u, OTHER,
             "the torn CAS did not see the return the window took");
  check_refs_after_tear();
  end_torn_down(&held);
}
#endif

#ifdef ARTS_DEBUG_INJECTION
static int g_own_return_hooks;

/* Between the own read's resume and its return: the destroy ran in the
 * readers' wake, so the word is torn with this read owed, and the home is
 * kept by the counts still out (the write request's and w's, the read
 * request's, the debts'). */
static void own_return_hook(arts_guid_t guid) {
  g_own_return_hooks++;
  if (guid != g_db->cache.db_guid) {
    fail("the own read's hook named another block");
  }
  check_torn(0u, 1u, HOME,
             "the destroy in the readers' wake did not tear the word with "
             "the own read owed");
  if (g_deleted != 0) {
    fail("the home went before its own read's return");
  }
#ifndef NDEBUG
  if (arts_shared_debug_refs(g_db->self_cb) != 4) {
    fail("the counts out at the own read's return are not the four it "
         "expects");
  }
#endif
}
#endif

/* Inside the read answer's wake the readers and the writer release and the
 * block is destroyed, each notice answered inside its send. */
static void own_readers_destroy(void) {
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 2u});
  check_torn(0u, 1u, HOME,
             "the destroy in the readers' wake did not tear the word with the "
             "own read owed");
}
static void own_writer_woke(void) { g_wake_hook = own_readers_destroy; }

/* The home's own read request, held through the migration that makes the
 * home the owner, is answered inline inside the DELIVER's frame; the destroy
 * runs inside that answer's wake and tears the word with the read owed.  The
 * answer's return then runs on the descriptor it holds, takes the torn row
 * and drops the count for the debts, and the read request's count goes after
 * it; the descriptor goes with the DELIVER frame's last count. */
static void own_return_trails_teardown(void) {
  begin_teardown("the home's own read return after a destroy in its readers' "
                 "wake drops the count for the debts on the held descriptor");
  acquire(DB_MODE_RW); /* a migration to this rank, FORWARD to OTHER */
  acquire(DB_MODE_RO); /* held behind the write phase */
  struct arts_msg_excl_deliver_packet_s d;
  memset(&d, 0, sizeof(d));
  d.header.rank = OTHER;
  d.db_guid = g_db->cache.db_guid;
  d.mode = DB_MODE_RW;
  d.token = forward(0)->token;
  d.home_token = forward(0)->home_token;
  g_lookup = NULL;
  g_wake_hook = own_writer_woke;
#ifdef ARTS_DEBUG_INJECTION
  g_own_return_hooks = 0;
  arts_excl_own_read_return_hook = own_return_hook;
#endif
  arts_handler_db_excl_deliver(&d, sizeof(d));
#ifdef ARTS_DEBUG_INJECTION
  arts_excl_own_read_return_hook = NULL;
  if (g_own_return_hooks != 1) {
    fail("the own read's answer did not pass its hook once");
  }
#endif
  if (g_deleted != 1) {
    fail("the home outlived the DELIVER's frame: its own return did not drop "
         "the count for the debts");
  }
  if (count_notices() != 2) {
    fail("the destroy in the readers' wake did not run");
  }
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("the home's own return left the rank");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(2);
}

/* The home's own read grant, served by the owner OTHER and resting, is the
 * home's own cancel at the teardown, and its own answer takes it from r;
 * REQ's resting grant is its notice's cancel, whose answer of 1 takes the
 * last unit of r and drops the count for the debts. */
static void own_cancel_beside_remote(void) {
  begin_teardown("the home's own cancelled grant is its own answer's, beside "
                 "a remote answer of 1");
  acquire(DB_MODE_RO); /* served by the owner OTHER */
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r); /* served, resting at REQ */
  const struct arts_msg_excl_forward_packet_s *f = forward(0);
  if (f->mode != DB_MODE_RO || f->target != HOME ||
      f->home_token != arts_db_token(g_db)) {
    fail("the home's own read was not forwarded to the owner with its token");
  }
  struct arts_msg_excl_deliver_packet_s d;
  memset(&d, 0, sizeof(d));
  d.header.rank = OTHER;
  d.db_guid = g_db->cache.db_guid;
  d.mode = DB_MODE_RO;
  d.token = f->token;
  d.home_token = f->home_token;
  arts_handler_db_excl_deliver(&d, sizeof(d));
  check_wakes(1);
  arts_db_release_ro(&g_db->cache); /* the grant rests */
  check_cache(OWNED(0, ST_I, ST_G, 0u, 0u) | CACHE_OWNER_LEASED_MASK, 0u,
              "the home's own read grant does not rest with its debt");
  reader_begin(RESTING_GRANT);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(0u, 1u, OTHER,
             "the home's own answer did not take its own cancelled grant");
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u), 0u,
              "the teardown did not cancel the home's own read grant");
  end_torn_down_woken(&held, 1);
  check_reader_gone();
}

/* A CONFIRM that trails the teardown meets the torn word: w down, the owner
 * written, r and the phase kept, nothing forwarded, and w's count dropped;
 * the count for the debts stays with the read still counted. */
static void confirm_on_torn_word(void) {
  begin_teardown("a CONFIRM that trails the teardown takes only its counting "
                 "step on the torn word");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s r = far_request(READER, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &w); /* migrating to REQ */
  arts_handler_db_excl_request(g_db, &r); /* held behind the write phase */
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(1u, 1u, OTHER, "the teardown did not tear the word, w and r kept");
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  confirm_from(REQ);
  check_torn(0u, 1u, REQ,
             "the CONFIRM on the torn word did more than its counting step");
  if (count_sent(MSG_DB_EXCL_FORWARD) != forwards) {
    fail("the CONFIRM on the torn word forwarded");
  }
  for (int k = 0; k < count_notices(); k++) {
    answer_notice(k);
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("the home went with a read still counted");
  }
  struct arts_db_retired_sweep_s sw = {0u, 0u, 0u};
  arts_db_retired_home_sweep(g_db, &sw);
  g_cut += sw.rounds;
  if (sw.rounds != 0u || sw.tenure_pins != 1u || g_deleted != 1) {
    fail("the CONFIRM left a count beside the count for the debts");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

/* A torn home a cut left with a read grant owed: the per-home sweep drops
 * the count for the debts as a tenure pin, and the descriptor goes in it. */
static void sweep_drops_debts(void) {
  begin_teardown("the retired-home sweep drops the count for the debts of a "
                 "torn word with a grant owed");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(0u, 1u, OTHER, "the teardown did not tear the word, a grant owed");
  answer_notice(0);
  answer_notice(1);
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("the home went with its round, a grant still owed");
  }
  struct arts_db_retired_sweep_s sw = {0u, 0u, 0u};
  arts_db_retired_home_sweep(g_db, &sw);
  g_cut += sw.rounds;
  printf("     sweep: rounds %u, cut units %llu, tenure pins %u\n", sw.rounds,
         (unsigned long long)sw.cut_units, sw.tenure_pins);
  if (sw.rounds != 0u || sw.cut_units != 0u || sw.tenure_pins != 1u) {
    fail("the sweep did not drop exactly the count for the debts");
  }
  if (g_deleted != 1) {
    fail("the deleter did not run inside the sweep");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

/* A second destroy of the torn home wins no retire and takes no second
 * count: the return the home still owes is its last. */
static void second_destroy_takes_nothing(void) {
  begin_teardown("a second destroy of a torn home takes no second count for "
                 "the debts");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(0u, 1u, OTHER, "the teardown did not tear the word, a grant owed");
#ifndef NDEBUG
  int64_t refs = arts_shared_debug_refs(g_db->self_cb);
#endif
  destroy_arrives();
  if (g_retire_misses != 1 || count_notices() != 2) {
    fail("a second destroy retired the home or told the roster again");
  }
  check_torn(0u, 1u, OTHER, "a second destroy moved the torn word");
#ifndef NDEBUG
  if (arts_shared_debug_refs(g_db->self_cb) != refs) {
    fail("a second destroy took a count");
  }
#endif
  g_retire_misses = 0;
  answer_notice(0);
  answer_notice(1);
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("the home went with its round, a grant still owed");
  }
  roret_from(REQ, arts_db_token(g_db));
  if (g_deleted != 1) {
    fail("the last return did not free the home");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

static bool retainer_bit(unsigned int rank) {
  return ((atomic_load_explicit(&g_db->ro_retainers.words[rank / 64u],
                                memory_order_relaxed) >>
           (rank % 64u)) &
          1u) != 0u;
}

/* A request whose frame took the home before its retire, under that frame's
 * own pin. */
static void late_request(unsigned int rank, arts_db_access_mode_t mode) {
  struct arts_db_excl_request_args_s a = far_request(rank, mode);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_request(g_db, &a);
  arts_shared_release(&pin);
}

/* Requests that reach the torn word are refused: the word is left as it is,
 * the write request's count goes back, no RECALL leaves and the resting
 * grant's roster bit stays, the read request's re-check forwards nothing, and
 * both nodes stay queued until the descriptor goes.  Then the last debt's
 * close frees it, the nodes with it.  With a write grant still unconfirmed
 * (w = 1) a CAS that refused the request still shows w = 1 beside r > 0. */
static void torn_word_refuses(bool writing) {
  begin_teardown(writing ? "requests on a torn word with a write grant "
                           "unconfirmed are refused and recall nothing"
                         : "requests on a torn word are refused, counted "
                           "nowhere and recall nothing");
  unsigned int retainer = writing ? OTHER : REQ;
  struct arts_db_excl_request_args_s r =
      far_request(writing ? READER : REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r); /* served, resting */
  if (writing) {
    struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
    arts_handler_db_excl_request(g_db, &w); /* waits; recalls READER */
    struct arts_db_excl_request_args_s r2 = far_request(OTHER, DB_MODE_RO);
    arts_handler_db_excl_request(g_db, &r2); /* joins the read phase */
  }
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_torn(writing ? 1u : 0u, writing ? 2u : 1u, OTHER,
             "the teardown did not tear the word with its counts kept");
  for (int k = 0; k < count_notices(); k++) {
    answer_notice(k);
  }
  if (!retainer_bit(retainer)) {
    fail("setup: the resting grant's roster bit is not set");
  }
  int recalls = count_sent(MSG_DB_EXCL_RECALL);
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  uint64_t word = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
#ifndef NDEBUG
  int64_t refs = arts_shared_debug_refs(g_db->self_cb);
#endif
  late_request(writing ? READER : OTHER, DB_MODE_RW);
  if (atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) != word) {
    fail("a write request moved the torn word");
  }
#ifndef NDEBUG
  if (arts_shared_debug_refs(g_db->self_cb) != refs) {
    fail("a refused write request kept the home's count");
  }
#endif
  if (count_sent(MSG_DB_EXCL_RECALL) != recalls || !retainer_bit(retainer)) {
    fail("a refused write request recalled a resting grant");
  }
  late_request(READER, DB_MODE_RO);
  if (atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) != word ||
      count_sent(MSG_DB_EXCL_FORWARD) != forwards) {
    fail("a read request on the torn word was counted or served");
  }
  unsigned int rank = ~0u;
  uint64_t token = 0u;
  if (!arts_home_grantreq_queue_peek_linked(&g_db->rw_waiters, &rank, NULL,
                                            NULL, &token) ||
      rank != (writing ? REQ : OTHER) ||
      arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the refused requests' nodes are not queued");
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("the home went with its round, a grant still owed");
  }
  if (writing) {
    struct arts_db_retired_sweep_s sw = {0u, 0u, 0u};
    arts_db_retired_home_sweep(g_db, &sw);
  g_cut += sw.rounds;
    if (sw.rounds != 0u || sw.tenure_pins != 2u) {
      fail("the sweep did not find w's count and the count for the debts");
    }
  } else {
    roret_from(REQ, arts_db_token(g_db));
  }
  if (g_deleted != 1) {
    fail("the last debt's close did not free the home");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the refused requests' nodes did not go with the descriptor");
  }
  end_destroyed(0);
}
#else
/* The creator on another rank holds the write turn; the home's own write
 * request queues behind it and is served by the home's self-grant when the
 * creator's release comes back. */
static void self_grant(void) {
  begin("home's own write request served by its self-grant", GUID_SIZED, true,
        OTHER);
  acquire(DB_MODE_RW);
  if (g_nsent != 0) {
    fail("the home's own request left the rank");
  }
  check_wakes(0);
  struct arts_db_excl_release_args_s r;
  memset(&r, 0, sizeof(r));
  r.releaser = OTHER;
  r.db_guid = g_db->cache.db_guid;
  r.mode = DB_MODE_RW;
  arts_handler_db_excl_release(g_db, &r);
  end(1);
}

/* The creator's write turn comes back with nothing queued, so the home's own
 * write request is granted inside its self-sent body.  At the grant's wake
 * every reference held outside that body is removed: the block is retired,
 * and the test's reference goes, which stands for the install's and the walk's
 * slot pin (held across the send by the runtime, so this checks the copy, not
 * a reachable schedule).  At the wake the test's reference, the request's
 * count and the self-send's copy hold the descriptor; then the grant drops the
 * request's count, which leaves the self-send's own: the deleter may run only
 * once the request's body has returned.  The poison check then forbids any
 * touch after it, the acquire's after its send included, which is stricter
 * than the walk's pin requires. */
static void self_grant_in_body(void) {
  begin("home's own write request granted inside its self-sent body",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_release_args_s r;
  memset(&r, 0, sizeof(r));
  r.releaser = OTHER;
  r.db_guid = g_db->cache.db_guid;
  r.mode = DB_MODE_RW;
  arts_handler_db_excl_release(g_db, &r);
  if (EXCL_STATE_W(atomic_load_explicit(&g_db->lock_state,
                                        memory_order_relaxed)) != 0u) {
    fail("the creator's write turn did not come back");
  }
  g_wake_destroys = true;
  g_wake_refs = 3;
  g_poison = true;
  acquire(DB_MODE_RW);
  if (g_nsent != 0) {
    fail("the home's own request left the rank");
  }
  end_destroyed(1);
}

/* ---- the home's side of requests from other ranks ---- */

static void far_request(unsigned int rank, arts_db_access_mode_t mode) {
  struct arts_db_excl_request_args_s a;
  memset(&a, 0, sizeof(a));
  a.requester = rank;
  a.db_guid = g_db->cache.db_guid;
  a.mode = (uint32_t)mode;
  a.token = FAR_TOKEN + rank;
  arts_handler_db_excl_request(g_db, &a);
}

static void far_release(unsigned int rank, arts_db_access_mode_t mode) {
  struct arts_db_excl_release_args_s r;
  memset(&r, 0, sizeof(r));
  r.releaser = rank;
  r.db_guid = g_db->cache.db_guid;
  r.mode = (uint32_t)mode;
  arts_handler_db_excl_release(g_db, &r);
}

/* The nth grant the home sent: to `rank`, in `mode`, echoing that rank's
 * token. */
static void check_far_grant(int nth, unsigned int rank,
                            arts_db_access_mode_t mode) {
  const struct arts_msg_excl_grant_packet_s *g =
      (const struct arts_msg_excl_grant_packet_s *)sent(MSG_DB_EXCL_GRANT, nth);
  int at = 0;
  for (int i = 0, k = nth; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_EXCL_GRANT && k-- == 0) {
      at = i;
    }
  }
  if (g_sent[at].rank != (int)rank || g->mode != (uint32_t)mode ||
      g->token != FAR_TOKEN + rank) {
    fail("a grant did not answer the request it was owed to");
  }
}

static void check_lock(uint32_t w, uint32_t r, const char *what) {
  uint64_t s = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
  if (EXCL_STATE_TEARDOWN(s) != 0u || EXCL_STATE_W(s) != w ||
      EXCL_STATE_R(s) != r) {
    fail(what);
  }
}

/* A read phase is open and another rank's write request waits behind it.
 * That rank's read request is granted into the phase, and the write turn
 * follows both readers' releases. */
static void read_joins_open_phase(void) {
  begin("read request granted into an open read phase, its rank's write "
        "request waiting",
        GUID_SIZED, true, OTHER);
  far_release(OTHER, DB_MODE_RW); /* the creator's hold */
  far_request(READER, DB_MODE_RO);
  check_far_grant(0, READER, DB_MODE_RO);
  far_request(REQ, DB_MODE_RW);
  if (count_sent(MSG_DB_EXCL_GRANT) != 1) {
    fail("a write request was granted into a read phase");
  }
  far_request(REQ, DB_MODE_RO);
  check_far_grant(1, REQ, DB_MODE_RO);
  check_lock(1u, 2u,
             "the read request was not counted beside the "
             "waiting writer");
  far_release(READER, DB_MODE_RO);
  if (count_sent(MSG_DB_EXCL_GRANT) != 2) {
    fail("the write turn did not wait for the second reader");
  }
  far_release(REQ, DB_MODE_RO);
  check_far_grant(2, REQ, DB_MODE_RW);
  far_release(REQ, DB_MODE_RW);
  check_lock(0u, 0u, "the turns did not all come back");
  if (g_nsent != 3) {
    fail("the home sent something other than the three grants");
  }
  end(0);
}

/* A rank's read request arrives while that rank holds the write turn: it is
 * counted, held, and granted as a read once the turn has come back.  The
 * home answers it with nothing else. */
static void read_held_through_own_write_turn(void) {
  begin("read request held through its rank's write turn", GUID_SIZED, true,
        OTHER);
  far_release(OTHER, DB_MODE_RW);
  far_request(REQ, DB_MODE_RW);
  check_far_grant(0, REQ, DB_MODE_RW);
  far_request(REQ, DB_MODE_RO);
  check_lock(1u, 1u, "the held read request was not counted");
  if (g_nsent != 1) {
    fail("the home answered a read request under its rank's write turn");
  }
  far_release(REQ, DB_MODE_RW);
  check_far_grant(1, REQ, DB_MODE_RO);
  far_release(REQ, DB_MODE_RO);
  check_lock(0u, 0u, "the turns did not all come back");
  if (g_nsent != 2) {
    fail("the home sent something other than the two grants");
  }
  end(0);
}

/* A read request that reaches a torn-down home was pending at the destroy:
 * it is neither counted nor answered. */
static void tear_down(void) {
  atomic_store_explicit(&g_db->lock_state, LOCK_MAKE_STATE_TD(1u, 0u, 0u, 0u),
                        memory_order_relaxed);
}

/* The GONE the home sent the nth time, to `rank`, echoing that rank's
 * token. */
static void check_far_gone(int nth, unsigned int rank) {
  int i = sent_at(MSG_DB_GONE, nth);
  const struct arts_msg_gone_packet_s *g =
      (const struct arts_msg_gone_packet_s *)g_sent[i].buf;
  if (g_sent[i].rank != (int)rank || g_sent[i].len != sizeof(*g) ||
      g->db_guid != g_db->cache.db_guid || g->token != FAR_TOKEN + rank ||
      g->header.rank != HOME) {
    fail("a GONE did not answer the read request it was owed to");
  }
}

static void refused_read(void) {
  begin("read request refused by a torn-down home is answered GONE", GUID_SIZED,
        true, OTHER);
  long allocs = g_live_allocs;
  g_malloc_hook = tear_down; /* the read's queue node */
  far_request(REQ, DB_MODE_RO);
  if (g_nsent != 1 || count_sent(MSG_DB_GONE) != 1) {
    fail("the torn-down home did not answer the read request GONE, alone");
  }
  check_far_gone(0, REQ);
  if (atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) !=
      LOCK_MAKE_STATE_TD(1u, 0u, 0u, 0u)) {
    fail("the torn-down home counted a read request");
  }
  if (g_live_allocs != allocs) {
    fail("the refused read request's node was not freed");
  }
  end(0);
}

/* The home's teardown runs where its word reaches "marked, nothing counted".
 * A destroy that finds a write turn still out (the creator's, whose release
 * is on its way) only marks the word: it retires nothing and tells no rank;
 * the release that brings the count to zero retires the block and only then
 * tells each roster rank, once.  A destroy that finds nothing counted does
 * both at once.  A second destroy, a program error, claims no teardown.  A
 * request whose frame took the descriptor before the retire and reaches the
 * torn-down word is not counted: a read request, which its rank's write
 * permission may have covered before the destroy, is answered GONE and its
 * node freed by its handler; a write request was pending at the destroy and
 * is answered nothing, its node left on the queue, which goes with the
 * descriptor. */
static void home_teardown(bool release_out) {
  begin_teardown(release_out
                     ? "a destroy with a release out marks the home; the "
                       "release tears it down, telling each roster rank once"
                     : "a destroy with nothing out tears the home down at "
                       "once, telling each roster rank once");
  /* The pins of the frames that run on the home after its retire. */
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  if (!release_out) {
    far_release(OTHER, DB_MODE_RW); /* the creator's hold */
  }
  destroy_arrives();
  if (release_out) {
    if (g_retired || g_nsent != 0) {
      fail("a destroy tore the home down while a release was still counted");
    }
    if (atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) !=
        LOCK_MAKE_STATE_TD(1u, 0u, 1u, 0u)) {
      fail("the destroy did not mark the home's word and leave its count");
    }
    far_release(OTHER, DB_MODE_RW);
  }
  if (!told_roster_once()) {
    fail("the teardown did not retire the block and tell each roster rank "
         "exactly once");
  }
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 3u});
  const uint64_t torn = LOCK_MAKE_STATE_TD(1u, 0u, 0u, 0u);
  destroy_arrives();
  if (g_nsent != 2 || g_retire_misses != 0 ||
      atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) != torn) {
    fail("a second destroy claimed a teardown");
  }
  long allocs = g_live_allocs;
  far_request(REQ, DB_MODE_RO);
  if (g_nsent != 3 || count_sent(MSG_DB_GONE) != 1 ||
      atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) != torn) {
    fail("the torn-down home counted a read request, or did not answer it "
         "GONE alone");
  }
  check_far_gone(0, REQ);
  if (g_live_allocs != allocs) {
    fail("the refused read request's node was not freed");
  }
  far_request(REQ, DB_MODE_RW);
  if (g_nsent != 3 ||
      atomic_load_explicit(&g_db->lock_state, memory_order_relaxed) != torn) {
    fail("the torn-down home counted or answered a write request");
  }
  unsigned int rank = ~0u;
  uint64_t token = 0u;
  if (g_live_allocs != allocs + 1 ||
      !arts_home_grantreq_queue_peek_linked(&g_db->rw_waiters, &rank, NULL,
                                            NULL, &token) ||
      rank != REQ || token != FAR_TOKEN + REQ) {
    fail("the refused write request's node is not the one left on the queue");
  }
  end_torn_down(&held);
}

/* ---- the requester's two axes ---- */

static void check_cache(uint64_t want, const char *what) {
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  if (w != want) {
    char m[160];
    snprintf(m, sizeof(m), "%s (word=%llx, expected %llx)", what,
             (unsigned long long)w, (unsigned long long)want);
    fail(m);
  }
}

static void check_released(int n, arts_db_access_mode_t last) {
  if (count_sent(MSG_DB_EXCL_RELEASE) != n) {
    fail("a turn's end sent no release, or one was sent early");
  }
  if (n != 0 && ((const struct arts_msg_excl_release_packet_s *)sent(
                     MSG_DB_EXCL_RELEASE, n - 1))
                        ->mode != (uint32_t)last) {
    fail("a turn's end returned the other axis's grant");
  }
}

#define ST_I CACHE_ST_IDLE
#define ST_Q CACHE_ST_REQ
#define ST_G CACHE_ST_GRANT
/* The cache word with the destroy's answer owed (bit 59, stated here). */
#define OWED_AT ((uint64_t)1 << 59)

/* The acquisitions the census counted since the scenario began: served by
 * what came from the home (remote) and served by what this rank held (local
 * hits).  Where the tree compiles no census, nothing is counted. */
static void check_census(uint64_t remote, uint64_t local, const char *what) {
#if ARTS_DB_CENSUS
  if (g_n_remote != remote || g_n_local != local) {
    char m[200];
    snprintf(m, sizeof(m),
             "%s (census: %llu remote, %llu local; expected "
             "%llu and %llu)",
             what, (unsigned long long)g_n_remote,
             (unsigned long long)g_n_local, (unsigned long long)remote,
             (unsigned long long)local);
    fail(m);
  }
#else
  (void)remote;
  (void)local;
  (void)what;
#endif
}

static void check_covered(uint64_t n, const char *what) {
  if (g_n_covered != n) {
    char m[160];
    snprintf(m, sizeof(m),
             "%s (%llu write grants served readers, expected "
             "%llu)",
             what, (unsigned long long)g_n_covered, (unsigned long long)n);
    fail(m);
  }
}

/* The write grant arrives while the read request is out, two readers parked
 * on it: it serves the writer and both readers, the writer woken first and
 * every one counted as a holder of the turn before the first wake.  A reader
 * that arrives under the turn is a local hit.  The turn ends only with its
 * last holder, a covered reader here, and the read request stays out: a
 * reader after the turn joins it, opening none, and the request's grant
 * serves that reader. */
static void covered_readers(void) {
  begin("a write grant serves the readers parked on the read request, holders "
        "of its turn",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2 ||
      request_of(DB_MODE_RO)->pad != 0u || request_of(DB_MODE_RW)->pad != 0u) {
    fail("each axis did not send its own request, its pad written 0");
  }
  check_cache(CACHE_MAKE(ST_Q, ST_Q, 1u, 2u), "the requests did not count");
  grant(DB_MODE_RW, false);
  check_wakes(3);
  if (g_woke[0] != &g_edts[2]->edt ||
      !((g_woke[1] == &g_edts[0]->edt && g_woke[2] == &g_edts[1]->edt) ||
        (g_woke[1] == &g_edts[1]->edt && g_woke[2] == &g_edts[0]->edt))) {
    fail("the write grant did not wake its writer first and then each parked "
         "reader once");
  }
  if (g_woke_word[0] != CACHE_MAKE(ST_G, ST_Q, 1u, 2u)) {
    fail("the first woken EDT did not find every holder of the turn counted");
  }
  check_cache(CACHE_MAKE(ST_G, ST_Q, 1u, 2u),
              "the write grant did not keep the parked readers as holders of "
              "the turn with the read request out");
  check_covered(1u, "the write grant's cover was not counted once");
  check_census(3u, 0u,
               "the writer and the covered readers were not served "
               "by what came from the home");
  acquire(DB_MODE_RO); /* a local hit under the turn */
  check_wakes(4);
  check_census(3u, 1u, "a reader under the turn was not a local hit");
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2) {
    fail("a reader under the turn sent a request");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(0, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_G, ST_Q, 0u, 2u),
              "the writer's release ended the turn its covered readers hold");
  arts_db_release_ro(&g_db->cache);
  check_released(0, DB_MODE_RW);
  arts_db_release_ro(&g_db->cache);
  check_released(1, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u),
              "the last covered reader did not end the turn, its request "
              "still out");
  acquire(DB_MODE_RO); /* joins the covered request */
  check_wakes(4);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2) {
    fail("a reader after the turn sent a second read request");
  }
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 1u),
              "a reader after the turn did not join the covered request");
  grant(DB_MODE_RO, false);
  check_wakes(5);
  check_cache(CACHE_MAKE(ST_I, ST_G, 0u, 1u),
              "the read grant did not serve the reader that joined");
  check_census(4u, 1u, "the reader the read grant served was not remote");
  arts_db_release_ro(&g_db->cache);
  check_released(2, DB_MODE_RO);
  check_covered(1u, "a read grant was counted as a cover");
  end(5);
}

/* The covered reader releases first and the writer ends the turn; the read
 * request's grant, after the turn, finds nobody parked: its step closes the
 * request and the grant goes back at once, waking nothing, and the request's
 * count goes with it. */
static void late_grant_returned(void) {
  begin("a read grant that finds no reader closes its request and goes back "
        "at once",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  check_wakes(2);
  arts_db_release_ro(&g_db->cache);
  check_released(0, DB_MODE_RW);
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(1, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u),
              "the writer did not end the turn, the covered request out");
  grant(DB_MODE_RO, false);
  check_wakes(2);
  check_released(2, DB_MODE_RO);
  check_cache(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
              "the read grant that found nobody did not close its request");
  check_covered(1u, "the cover was not counted once");
  end(2);
}

/* The woken holders release inside their wakes: the writer first, inside its
 * own wake, which does not end the turn, since the covered reader is counted
 * before any wake; then the reader, inside its wake, which ends it; the home
 * then answers the read request inside that wake, and the grant, finding
 * nobody, goes back at once. */
static void reader_wake_ends_turn(void);
static void writer_releases_in_wake(void) {
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(0, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_G, ST_Q, 0u, 1u),
              "the writer's release inside its wake ended the turn before the "
              "covered reader was counted");
  g_wake_hook = reader_wake_ends_turn;
}
static void reader_wake_ends_turn(void) {
  arts_db_release_ro(&g_db->cache);
  check_released(1, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u),
              "the covered reader's release inside its wake did not end the "
              "turn");
  grant(DB_MODE_RO, false);
}

static void write_turn_ends_inside_wake(void) {
  begin("every holder of the turn is counted before the write grant wakes "
        "one",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_wake_hook = writer_releases_in_wake;
  grant(DB_MODE_RW, false);
  check_wakes(2);
  check_released(2, DB_MODE_RO);
  check_cache(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
              "the read grant inside the wake did not close its request");
  end(2);
}

/* A holder of the write turn becomes a reader while the covered request is
 * out: it holds on beside the covered reader, and the turn ends at the last
 * of their releases; the request's grant then finds nobody and goes back. */
static void downgrade_with_read_request_out(void) {
  begin("downgrade while the read request is out", GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  check_wakes(2);
  arts_db_join_read(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(0, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_G, ST_Q, 0u, 2u),
              "the joined reader and the covered one do not hold the turn");
  arts_db_release_ro(&g_db->cache);
  check_released(0, DB_MODE_RW);
  arts_db_release_ro(&g_db->cache);
  check_released(1, DB_MODE_RW);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u),
              "the turn did not end at the last reader's release");
  grant(DB_MODE_RO, false);
  check_wakes(2);
  check_released(2, DB_MODE_RO);
  end(2);
}

/* Two write turns cover one read request: the second serves the reader that
 * joined the request after the first turn ended. */
static void two_covers(void) {
  begin("two write turns cover one read request", GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  check_released(1, DB_MODE_RW);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 3) {
    fail("the second turn did not send its write request alone");
  }
  check_cache(CACHE_MAKE(ST_Q, ST_Q, 1u, 1u),
              "the reader did not join the covered request");
  grant(DB_MODE_RW, false);
  check_wakes(4);
  check_covered(2u, "each cover was not counted once");
  check_cache(CACHE_MAKE(ST_G, ST_Q, 1u, 1u),
              "the second write grant did not serve the reader that joined");
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(2, DB_MODE_RW);
  grant(DB_MODE_RO, false);
  check_released(3, DB_MODE_RO);
  check_cache(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
              "the read grant after two covers did not close its request");
  check_wakes(4);
  end(4);
}

static void read_grant_now(void) { grant(DB_MODE_RO, false); }

/* The home grants a read request only once no write turn is out, so a read
 * grant that meets the rank's write grant answers nothing; nor does a second
 * grant of one request, once the first closed it. */
static void stray_read_grants(void) {
  begin("read grant under the rank's write grant is fatal", GUID_SIZED, false,
        HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  expect_abort(read_grant_now,
               "a read grant under the write grant did not abort");
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  grant(DB_MODE_RO, false);
  expect_abort(read_grant_now, "a second read grant did not abort");
  end(2);
}

/* ---- the destroy at a rank whose read request is out ---- */

#define NOTICE_TOKEN ((uint64_t)0x7e0c0u)

/* The destroy's notice reaches this rank (REQ) as the dispatcher hands it
 * over: under the pin of the descriptor its name resolves to, or on a miss
 * with none, the home's token in it. */
static void notice_arrives(void) {
  struct arts_db_cache_destroy_args_s a = {.db_guid = g_db->cache.db_guid,
                                           .home_token = NOTICE_TOKEN,
                                           .sender = HOME};
  arts_shared_ptr_t pin = live_copy(g_db->self_cb, g_db->cache.db_guid);
  arts_handler_db_cache_destroy(arts_shared_get(pin), &a);
  arts_shared_release(&pin);
}

/* GONE reaches this rank as the dispatcher hands an answer over: no lookup,
 * the descriptor its token names. */
static void gone_arrives(void) {
  struct arts_msg_gone_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_GONE;
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  p.token = arts_db_token(g_db);
  arts_handler_db_gone(&p);
}

/* The destroy's answers this rank sent so far: n, each to the home with the
 * notice's token, `owed` of them by a read request's closer.  It reads
 * nothing of the descriptor, which may be gone. */
static void check_answers(int n, int owed, const char *what) {
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != n || g_owed_answers != owed) {
    fail(what);
  }
  for (int k = 0; k < n; k++) {
    int i = sent_at(MSG_DB_CACHE_DESTROY_ACK, k);
    const struct arts_msg_cache_destroy_ack_packet_s *p =
        (const struct arts_msg_cache_destroy_ack_packet_s *)g_sent[i].buf;
    if (g_sent[i].rank != (int)HOME || p->db_guid != GUID_SIZED ||
        p->home_token != NOTICE_TOKEN || p->header.rank != REQ) {
      fail("a destroy answer did not go to the home with the notice's token");
    }
  }
}

/* A rank whose write permission covered its read request: the turn ended
 * and the request is still out, with nobody on it.  The block's destroy is
 * legal now; the test's reference stands for the install's, which the
 * notice's retire drops. */
static void begin_covered(const char *name) {
  begin(name, GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u),
              "setup: the request is not out and covered");
  g_teardown = true;
  g_poison = true;
}

/* The notice first: it retires the cache, stores its token and records owed,
 * answering nothing; the request's GONE closes it and sends the answer with
 * that token, after the retire, and drops the request's count, the
 * descriptor's last. */
static void notice_then_gone(void) {
  begin_covered("the notice defers its answer to the covered request, whose "
                "GONE sends it");
  notice_arrives();
  if (!g_retired || g_deleted != 0) {
    fail("the notice did not retire the cache, or the request's count did "
         "not hold it");
  }
  check_answers(0, 0, "the notice answered with its request out");
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u) | OWED_AT,
              "the notice did not record the answer owed to the request");
  if (g_db->notice_home_token != NOTICE_TOKEN || g_n_deferred != 1u) {
    fail("the notice did not leave its token, or was not counted once");
  }
  gone_arrives();
  check_answers(1, 1, "GONE did not send the deferred answer once");
  if (g_deleted != 1) {
    fail("GONE did not drop the request's count, the descriptor's last");
  }
  end_destroyed(2);
}

/* GONE first: it closes the covered request quietly; the notice then finds
 * no request out and answers at once. */
static void gone_then_notice(void) {
  begin_covered("GONE closes the covered request quietly; the notice then "
                "answers at once");
  gone_arrives();
  check_answers(0, 0, "a quiet GONE sent an answer");
  check_cache(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
              "GONE did not close the covered request");
  if (g_deleted != 0) {
    fail("GONE dropped more than the request's count");
  }
  notice_arrives();
  check_answers(1, 0, "the notice did not answer at once");
  if (g_n_deferred != 0u || g_deleted != 1) {
    fail("the notice deferred, or the retire did not drop the last count");
  }
  end_destroyed(2);
}

#ifdef ARTS_DEBUG_INJECTION
/* At the notice's fuzz point, between its token's store and its decision:
 * the cache is retired, the token in place and nothing owed yet; the closer
 * the scenario names runs there, as another progress thread would. */
static void (*g_window_closer)(void);
static bool g_window_ran;
static bool closer_in_window(void) {
  g_fuzz_hook = NULL;
  if (!g_retired || g_db->notice_home_token != NOTICE_TOKEN ||
      (atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed) &
       OWED_AT) != 0u) {
    fail("the notice's step was entered before the retire, before its token "
         "was stored, or with owed already recorded");
  }
  g_window_ran = true;
  g_window_closer();
  return false;
}

/* The closer runs inside the notice's window: it commits as on a live cache
 * (no answer owed yet), and the notice then finds no request out and answers
 * at once. */
static void closer_inside_notice(bool by_gone) {
  begin_covered(by_gone ? "GONE inside the notice's window closes quietly; "
                          "the notice answers at once"
                        : "a read grant inside the notice's window commits "
                          "as live; the notice answers at once");
  g_window_closer = by_gone ? gone_arrives : read_grant_now;
  g_window_ran = false;
  g_fuzz_hook = closer_in_window;
  notice_arrives();
  if (!g_window_ran) {
    fail("the notice's window did not open");
  }
  check_answers(1, 0, "the notice did not answer at once after the closer");
  check_released(by_gone ? 1 : 2, by_gone ? DB_MODE_RW : DB_MODE_RO);
  if (g_n_deferred != 0u || g_deleted != 1) {
    fail("the notice deferred, or the descriptor did not go");
  }
  end_destroyed(2);
}

/* The read grant after the notice's decision finds owed in its step: a grant
 * the home could not have sent (its notice follows that grant's return), so
 * the run ends. */
static void read_grant_on_owed(void) {
  begin_covered("a read grant on a request whose destroy answer is owed ends "
                "the run");
  notice_arrives();
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "lock: guid %lu got a read grant after its destroy's notice",
                 (unsigned long)GUID_SIZED);
  expect_fatal_line(read_grant_now, line,
                    "a read grant on owed did not end the run");
  gone_arrives();
  check_answers(1, 1, "GONE did not send the deferred answer");
  end_destroyed(2);
}
#endif

/* GONE with a reader parked on the request: the reader waits for a block
 * that no longer exists, so the run ends naming the block, whether the
 * destroy's answer is owed or not. */
static char g_parked_line[160];
static void gone_with_reader(void) { gone_arrives(); }
static void gone_with_reader_parked(bool owed) {
  begin(owed ? "GONE with a reader parked ends the run, the answer owed"
             : "GONE with a reader parked ends the run",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  if (owed) {
    g_teardown = true;
    arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
    notice_arrives();
    check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 1u) | OWED_AT,
                "the notice did not record owed with the reader parked");
    (void)snprintf(g_parked_line, sizeof(g_parked_line),
                   "data block %lu: a read request found no block, with "
                   "readers parked on it on rank %u",
                   (unsigned long)GUID_SIZED, REQ);
    expect_fatal_line(gone_with_reader, g_parked_line,
                      "GONE with a reader parked did not end the run");
    arts_db_sweep_open_items(g_db, g_db->self_cb);
    arts_shared_release(&pin);
    if (g_deleted != 1) {
      fail("the sweep did not drop the request's count");
    }
    finish();
    return;
  }
  (void)snprintf(g_parked_line, sizeof(g_parked_line),
                 "data block %lu: a read request found no block, with readers "
                 "parked on it on rank %u",
                 (unsigned long)GUID_SIZED, REQ);
  expect_fatal_line(gone_with_reader, g_parked_line,
                    "GONE with a reader parked did not end the run");
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* GONE with no read request out answers nothing this rank sent. */
static void gone_without_request(void) {
  begin("GONE with no read request out ends the run", GUID_SIZED, false, HOME);
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "lock: guid %lu got GONE with no read request out",
                 (unsigned long)GUID_SIZED);
  expect_fatal_line(gone_with_reader, line,
                    "GONE with no request out did not end the run");
  end(0);
}

/* The step after the retire runs once per descriptor: a second one, with
 * the answer still owed, ends the run. */
static void second_step(void) {
  (void)arts_db_notice_defer(g_db, NOTICE_TOKEN);
}
static void notice_step_twice(void) {
  begin_covered("a second notice step on one descriptor ends the run");
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  notice_arrives();
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "lock: guid %lu was told of its destroy twice",
                 (unsigned long)GUID_SIZED);
  expect_fatal_line(second_step, line, "a second notice did not end the run");
  gone_arrives();
  check_answers(1, 1, "GONE did not send the deferred answer once");
  if (g_deleted != 0) {
    fail("the descriptor went while a frame still held it");
  }
  arts_shared_release(&pin);
  end_destroyed(2);
}

/* The home rank's own read request, sent with the home already retired (a
 * request no legal run sends: the home rank's request is its opener's own
 * frame, counted before the destroy): answered GONE to its own request,
 * inline, with its token, after the one copy of the live handle its send
 * attempts, and no body runs; its reader parked on it ends the run naming the
 * block. */
static void own_read_on_retired(void) {
  retire();
  acquire(DB_MODE_RO);
}
static void home_read_on_retired_home(void) {
  begin("the home rank's own read request on a retired home is answered "
        "GONE",
        GUID_SIZED, true, OTHER);
  (void)snprintf(g_parked_line, sizeof(g_parked_line),
                 "data block %lu: a read request found no block, with readers "
                 "parked on it on rank %u",
                 (unsigned long)GUID_SIZED, HOME);
  expect_fatal_line(own_read_on_retired, g_parked_line,
                    "the home rank's own read request on a retired home was "
                    "not answered GONE with its reader parked");
  end(0);
}

#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
/* ---- the teardown's walk ----
 *
 * The route table as the walk reads it once every other thread stopped: one
 * slot holding the scenario's descriptor, or none, and nothing parked.  The
 * walk's lines go to stderr, which the scenario captures. */
static bool g_walking;
static bool g_walk_listed;
static arts_route_item_t g_walk_item;
static void walk_only(const char *what) {
  if (!g_walking) {
    printf("FAIL token_pairing_excl: %s: %s reached\n", g_scenario, what);
    fflush(stdout);
    _exit(1);
  }
}
arts_guid_kind_t arts_guid_get_kind(arts_guid_t g) {
  (void)g;
  walk_only(__func__);
  return ARTS_GUID_DB;
}
void arts_route_table_iterator_reset(arts_route_table_iterator_t *i,
                                     arts_route_table_t *t) {
  walk_only(__func__);
  i->index = 0u;
  i->table = t;
}
arts_route_item_t *arts_route_table_iterate(arts_route_table_iterator_t *i) {
  walk_only(__func__);
  return i->index++ == 0u && g_walk_listed ? &g_walk_item : NULL;
}
unsigned int arts_route_table_parked_count(arts_route_table_t *t) {
  (void)t;
  walk_only(__func__);
  return 0u;
}

/* The walk over the scenario's descriptor (listed) or over a table that no
 * longer holds it, after a quiescent shutdown; what it printed. */
static char g_walk_out[16384];
static const char *walk_lines(bool listed) {
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe for the walk's lines");
  }
  fflush(stderr);
  int saved = dup(STDERR_FILENO);
  (void)dup2(fds[1], STDERR_FILENO);
  (void)close(fds[1]);
  arts_route_table_t *tables[1] = {NULL};
  arts_route_table_t **prev_tables = arts_node_info.route_table;
  uint64_t prev_count = arts_guid_table_count;
  arts_node_info.route_table = tables;
  arts_guid_table_count = 1u;
  if (listed) {
    atomic_store_explicit(&g_walk_item.key, g_db->cache.db_guid,
                          memory_order_relaxed);
    arts_shared_slot_store(&g_walk_item.value, arts_shared_copy(g_db->self_cb));
  }
  g_walk_listed = listed;
  g_walking = true;
  arts_db_debug_quiescence_check(NULL, 0u, 0u, 0u);
  g_walking = false;
  g_walk_listed = false;
  if (listed) {
    arts_shared_slot_store(&g_walk_item.value, NULL);
  }
  arts_node_info.route_table = prev_tables;
  arts_guid_table_count = prev_count;
  (void)dup2(saved, STDERR_FILENO);
  (void)close(saved);
  size_t n = 0;
  ssize_t r;
  while (n < sizeof(g_walk_out) - 1u &&
         (r = read(fds[0], g_walk_out + n, sizeof(g_walk_out) - 1u - n)) > 0) {
    n += (size_t)r;
  }
  g_walk_out[n] = '\0';
  (void)close(fds[0]);
  return g_walk_out;
}

/* At a quiescent end the walk finds the rank's read request out on a live
 * descriptor.  With a reader still parked on it, an acquire never finished,
 * and the walk reports it, once.  Once write permission served that reader
 * and its turn ended, the request out with nobody on it is a covered one,
 * whose answer may still have been in flight when the network stopped, and
 * the walk reports nothing.  Once the notice deferred its answer to the
 * request (the descriptor retired, so the table no longer holds it), the walk
 * reports that answer as still deferred, information only; once GONE sent
 * it, nothing. */
static void walk_on_covered_request(void) {
  begin("the teardown's walk on a covered request and on the destroy answer "
        "deferred to it",
        GUID_SIZED, false, HOME);
  /* The rank's count of deferred answers: an earlier scenario whose run ended
   * at a GONE left its own, which this one does not judge. */
  atomic_store_explicit(&g_notice_answers_owed, 0, memory_order_relaxed);
  acquire(DB_MODE_RO);
  const char *out = walk_lines(true);
  if (strstr(out, "ro readers rest on an open read request") == NULL ||
      strstr(out, "QUIESCENCE-DEBUG: 1 violation(s)") == NULL) {
    printf("     the walk: %s", out);
    fail("the walk did not report, once, a request out with its reader "
         "still parked on it");
  }
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(CACHE_MAKE(ST_I, ST_Q, 0u, 0u), "the request is not covered");
  out = walk_lines(true);
  if (strstr(out, "QUIESCENCE-DEBUG: guid") != NULL ||
      strstr(out, " violation(s)") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a covered request on a live descriptor");
  }
  g_teardown = true;
  g_poison = true;
  notice_arrives();
  out = walk_lines(false);
  if (strstr(out, "TEARDOWN-INFO: 1 destroy answer(s) still deferred to a "
                  "read request out") == NULL) {
    printf("     the walk: %s", out);
    fail("the walk did not report the destroy answer deferred to the "
         "covered request");
  }
  gone_arrives();
  out = walk_lines(false);
  if (strstr(out, "destroy answer") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a destroy answer GONE sent");
  }
  end_destroyed(2);
}
#endif

#ifdef ARTS_USE_CXL
/* Where grants carry no payload a request advertises no landing whatever the
 * block's size, and the home grants it, on either axis. */
static void landing_less_granted(void) {
  begin_bytes("landing-less requests granted where grants carry no payload");
  far_release(OTHER, DB_MODE_RW); /* the creator's hold */
  bare_request(REQ, DB_MODE_RW);
  check_far_grant(0, REQ, DB_MODE_RW);
  far_release(REQ, DB_MODE_RW);
  bare_request(REQ, DB_MODE_RO);
  check_far_grant(1, REQ, DB_MODE_RO);
  far_release(REQ, DB_MODE_RO);
  check_lock(0u, 0u, "the turns did not all come back");
  if (g_nsent != 2) {
    fail("the home sent something other than the two grants");
  }
  end(0);
}
#endif

#ifdef ARTS_USE_CXL
/* ---- the CXL store: a grant brings the block's bytes before it admits ----
 *
 * A block of BYTES bytes whose slot is the test's: a grant names it, and a
 * fetch copies it into the working copy (STAGED) or flushes it (DIRECT)
 * before the step that admits anyone; the turn's zero edge purges the working
 * copy back.  The store's flushes are counted. */
static unsigned char g_slot[BYTES];
static struct arts_db_buffer_s *g_wbuf;
static int g_consumer_flushes, g_producer_flushes;
static bool g_store_on;
void arts_cxl_store_flush(const void *p, size_t bytes, bool producer) {
  if (!g_store_on) {
    fail("arts_cxl_store_flush reached");
  }
  if (bytes != BYTES) {
    fail("a flush did not cover the whole block");
  }
  (void)p;
  if (producer) {
    g_producer_flushes++;
  } else {
    g_consumer_flushes++;
  }
}

static void wbuf_free(void *p) { free(p); }
static void begin_store(const char *name) {
  begin(name, GUID_BYTES, false, HOME);
  atomic_store_explicit(&g_db->cache.db_size, BYTES, memory_order_relaxed);
  atomic_store_explicit(&g_db->cache.cxl_addr, (uint64_t)(uintptr_t)g_slot,
                        memory_order_relaxed);
  g_wbuf = (struct arts_db_buffer_s *)calloc(1, sizeof(*g_wbuf) + BYTES);
  g_wbuf->cb = arts_shared_make(g_wbuf, wbuf_free);
  arts_shared_slot_store(&g_db->cache.buffer, g_wbuf->cb);
  for (size_t i = 0; i < BYTES; i++) {
    g_slot[i] = (unsigned char)(0x51u + i);
  }
  g_store_on = true;
  g_consumer_flushes = 0;
  g_producer_flushes = 0;
}
/* Each EDT a wake served holds a reference on the working copy, which its
 * end drops. */
static void end_store(int wakes) {
  g_store_on = false;
  for (int i = 0; i < g_wakes; i++) {
    arts_shared_ptr_t b = g_wbuf->cb;
    arts_shared_release(&b);
  }
  end(wakes);
}

static uint64_t fetches_now(void) {
  return atomic_load_explicit(&arts_cxl_fetches, memory_order_relaxed);
}

/* The grant as the home sends it on this arm: the slot and the size, no
 * payload. */
static void store_grant(arts_db_access_mode_t mode) {
  const struct arts_msg_excl_request_packet_s *r = request_of(mode);
  struct arts_msg_excl_grant_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_EXCL_GRANT;
  p.header.rank = HOME;
  p.db_guid = r->db_guid;
  p.mode = r->mode;
  p.data_size = BYTES;
  p.pub.addr = (uint64_t)(uintptr_t)g_slot;
  p.token = r->token;
  arts_handler_db_excl_grant(&p, sizeof(p));
}
static void store_read_grant(void) { store_grant(DB_MODE_RO); }

/* Inside a fetch, before it copies: nothing is admitted yet, the granted
 * axis still at its request. */
static uint64_t g_word_in_fetch;
static void fetch_sees_word(void) {
  g_word_in_fetch =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
}
/* Inside a fetch: a reader arrives and joins the request being granted. */
static void reader_joins_in_fetch(void) {
  fetch_sees_word();
  acquire(DB_MODE_RO);
}

/* The write grant fetches once, before its step admits the writer and the
 * covered reader; the turn's end purges once; the read grant that then finds
 * nobody fetches nothing and goes back; a reader that joins the covered
 * request is served by a later grant, which fetches once; one that arrives
 * during that fetch is served by it too. */
static void store_copy_in(void) {
  begin_store("on the store a grant fetches only for a step that admits, a "
              "read grant that finds nobody none");
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  uint64_t f0 = fetches_now();
  g_ensure_hook = fetch_sees_word;
  store_grant(DB_MODE_RW);
  check_wakes(2);
  if (fetches_now() != f0 + 1u || g_consumer_flushes != 1 ||
      g_word_in_fetch != CACHE_MAKE(ST_Q, ST_Q, 1u, 1u)) {
    fail("the write grant did not fetch once, before its step admitted");
  }
#ifdef ARTS_CXL_STAGED
  if (memcmp(g_wbuf->data, g_slot, BYTES) != 0) {
    fail("the write grant's fetch did not copy the slot in");
  }
#endif
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_released(1, DB_MODE_RW);
  if (g_producer_flushes != 1) {
    fail("the turn's zero edge did not purge once");
  }
  g_ensure_hook = NULL;
  store_grant(DB_MODE_RO);
  if (fetches_now() != f0 + 1u || g_consumer_flushes != 1) {
    fail("a read grant that found nobody fetched");
  }
  check_released(2, DB_MODE_RO);
  check_cache(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
              "the read grant that found nobody did not close its request");
  acquire(DB_MODE_RO);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 3) {
    fail("a reader after the closed request did not open one of its own");
  }
  g_ensure_hook = reader_joins_in_fetch;
  store_grant(DB_MODE_RO);
  if (fetches_now() != f0 + 2u || g_consumer_flushes != 2 ||
      g_word_in_fetch != CACHE_MAKE(ST_I, ST_Q, 0u, 1u)) {
    fail("the read grant did not fetch once, before its step admitted");
  }
  check_wakes(4);
  check_cache(CACHE_MAKE(ST_I, ST_G, 0u, 2u),
              "the reader that arrived during the fetch was not served by it");
  if (count_sent(MSG_DB_EXCL_REQUEST) != 3) {
    fail("the reader that arrived during the fetch sent a request");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  check_released(3, DB_MODE_RO);
  if (g_producer_flushes != 1) {
    fail("a read turn purged");
  }
  end_store(4);
}

#ifdef ARTS_DEBUG_INJECTION
/* Any step of a read grant that finds nobody, a reader arrives (at every
 * fuzz point it meets): it must not be served by that grant, whose step
 * fetched nothing; it opens a request of its own, or joins the one the grant
 * has not closed yet and is served by a fetch. */
static bool reader_at_fuzz(void) {
  g_fuzz_hook = NULL;
  acquire(DB_MODE_RO);
  return false;
}
static void store_no_reader_on_unfetched(void) {
  begin_store("on the store no reader is served under a read grant whose step "
              "found nobody");
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  store_grant(DB_MODE_RW);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  uint64_t f = fetches_now();
  int w = g_wakes;
  g_fuzz_hook = reader_at_fuzz;
  store_grant(DB_MODE_RO);
  g_fuzz_hook = NULL;
  if (g_wakes != w && fetches_now() == f) {
    fail("a reader was served under a read grant that fetched nothing");
  }
  uint64_t cw =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  if (CACHE_RO_ST(cw) == ST_Q && CACHE_RO_CNT(cw) == 1u) {
    store_grant(DB_MODE_RO); /* the arrival's own request, answered */
    check_wakes(w + 1);
    arts_db_release_ro(&g_db->cache);
  }
  end_store(g_wakes);
}
#endif
#endif /* ARTS_USE_CXL */

/* The home's own read request waits behind the creator's write turn and is
 * granted from the read drain the turn's return opens, its node carrying the
 * home's token. */
static void self_read_grant(void) {
  begin("home's own read request granted from the read drain", GUID_SIZED, true,
        OTHER);
  acquire(DB_MODE_RO);
  check_wakes(0);
  struct arts_db_excl_release_args_s r;
  memset(&r, 0, sizeof(r));
  r.releaser = OTHER;
  r.db_guid = g_db->cache.db_guid;
  r.mode = DB_MODE_RW;
  arts_handler_db_excl_release(g_db, &r);
  end(1);
}

#if CONT
/* ---- a release that found no landing: its continuation on the descriptor
 *
 * The block, of BYTES bytes, is homed on this rank (g_db) and was made by a
 * create on REQ, whose descriptor g_rdb is a cache-only stub, as every remote
 * creator's: the create seeded REQ's write turn, which the home counts
 * (w = 1), and REQ holds no landing in the home's copy.  The test's reference
 * on g_rdb stands for REQ's install, and REQ's buffer holds the bytes its EDT
 * wrote.  Every step runs on one thread, as the rank it names. */

static struct arts_db_buffer_s *g_cbuf;
static int g_cbuf_deleted;
static unsigned char *g_cbuf_dead;
/* The pin of the EDT whose release ended the turn, dropped as it ends, and
 * whether that EDT was served a reference on the buffer by its acquire. */
static arts_shared_ptr_t g_release_pin;
static bool g_edt_buf;
static bool g_hook_ran;

static unsigned char pattern_at(size_t i) {
  return (unsigned char)(0x3cu + 7u * (unsigned int)i);
}

static void check_pattern(const char *p, const char *what) {
  for (size_t i = 0; i < BYTES; i++) {
    if ((unsigned char)p[i] != pattern_at(i)) {
      fail(what);
    }
  }
}

/* The creator's buffer is filled and kept (poisoned under the address
 * sanitizer) when its last reference goes, so a PUT whose source went before
 * its local completion finds the fill. */
static void cbuf_deleter(void *p) {
  if (p != g_cbuf) {
    fail("the deleter ran on another object");
  }
  g_cbuf_deleted++;
  g_cbuf_dead = (unsigned char *)p;
  memset(g_cbuf_dead, 0xA5, sizeof(struct arts_db_buffer_s) + BYTES);
#if defined(__SANITIZE_ADDRESS__)
  ASAN_POISON_MEMORY_REGION(g_cbuf_dead, sizeof(struct arts_db_buffer_s) + BYTES);
#endif
}

static void cbuf_free(void) {
  if (g_cbuf_deleted != 1 || g_cbuf_dead == NULL) {
    fail("the creator's buffer did not go once");
  }
#if defined(__SANITIZE_ADDRESS__)
  ASAN_UNPOISON_MEMORY_REGION(g_cbuf_dead,
                              sizeof(struct arts_db_buffer_s) + BYTES);
#endif
  for (size_t i = 0; i < sizeof(struct arts_db_buffer_s) + BYTES; i++) {
    if (g_cbuf_dead[i] != 0xA5u) {
      fail("the creator's buffer was written after its last reference went");
    }
  }
  free(g_cbuf_dead);
  g_cbuf_dead = NULL;
  g_cbuf = NULL;
}

static unsigned int on_rank(unsigned int rank) {
  unsigned int was = arts_global_rank_id;
  arts_global_rank_id = rank;
  return was;
}

/* The references beside a slot's hold, which the count leaves out: for the
 * creator's buffer, those beside its cache's. */
static void check_refs(arts_shared_ptr_t cb, int64_t want, const char *what) {
#ifndef NDEBUG
  int64_t got = arts_shared_debug_refs(cb);
  if (got != want) {
    char m[256];
    snprintf(m, sizeof(m), "%s (%lld references, expected %lld)", what,
             (long long)got, (long long)want);
    fail(m);
  }
#else
  (void)cb;
  (void)want;
  (void)what;
#endif
}

static arts_shared_ptr_t slot_now(void) {
  return atomic_load_explicit(&g_rdb->cache.announce_source,
                              memory_order_relaxed);
}

static uint64_t lock_now(void) {
  return atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
}

static void check_creator_word(uint64_t want, const char *what) {
  if (atomic_load_explicit(&g_rdb->cache.cache_state, memory_order_relaxed) !=
      want) {
    fail(what);
  }
}

/* The home, with a buffer of its own, and the creator's descriptor holding
 * the turn its create seeded, with the bytes its EDT wrote. */
static void cont_begin(const char *name, bool destroys) {
  begin(name, GUID_BYTES, true, REQ);
  atomic_store_explicit(&g_db->cache.db_size, BYTES, memory_order_relaxed);
  home_buffer_counted();
  if (destroys) {
    g_teardown = true;
    g_poison = true;
    round_baseline();
  }
  g_puts_on = true;
  g_cbuf_deleted = 0;
  g_cbuf_dead = NULL;
  g_release_pin = NULL;
  g_edt_buf = false;
  g_hook_ran = false;
  unsigned int was = on_rank(REQ);
  size_t sz = (size_t)arts_db_cache_stub_size();
  g_rdb = (struct arts_db_s *)guard_stub_alloc(sz, _Alignof(struct arts_db_s));
  GUARD_STUB_CHECK_LAYOUT(sz);
  g_rdb_bytes = sz;
  g_rdb->db_type = ARTS_DB;
  arts_db_cache_init(&g_rdb->cache, GUID_BYTES, BYTES,
                     ARTS_DB_INIT_CREATOR_REMOTE, REQ);
  g_rdb->self_cb = arts_shared_make(g_rdb, rdb_deleter);
  arts_shared_set_tag(g_rdb->self_cb, (uint64_t)GUID_BYTES);
  g_cbuf = (struct arts_db_buffer_s *)calloc(1, sizeof(*g_cbuf) + BYTES);
  g_cbuf->cb = arts_shared_make(g_cbuf, cbuf_deleter);
  for (size_t i = 0; i < BYTES; i++) {
    g_cbuf->data[i] = (char)pattern_at(i);
  }
  arts_shared_slot_store(&g_rdb->cache.buffer, g_cbuf->cb);
  arts_global_rank_id = was;
  if (lock_now() != LOCK_MAKE_STATE(0u, 1u, 0u)) {
    fail("setup: the home does not count the creator's turn");
  }
  check_creator_word(CACHE_MAKE(ST_G, ST_I, 1u, 0u),
                     "setup: the create did not seed its rank's write turn");
  if (slot_now() != NULL) {
    fail("setup: a descriptor starts with a registration");
  }
  check_refs(g_rdb->self_cb, 1, "setup: the creator's descriptor");
  check_refs(g_cbuf->cb, 0, "setup: the creator's buffer");
}

enum turn_end { BY_WRITER, BY_DOWNGRADE, BY_READER };

/* The release that ends the creator-seeded turn, on REQ, by an EDT that holds
 * its slot's pin across its runtime calls: the creator's write release; or,
 * its hold downgraded, its read release after its write release; or, with a
 * reader of REQ that acquired under the turn (a local hit), that reader's
 * read release after the creator's write release.  Only the release that
 * takes the turn's last hold sends anything. */
static void creator_ends_turn(enum turn_end how) {
  unsigned int was = on_rank(REQ);
  const char *outer = g_call;
  struct arts_db_cache_s *c = &g_rdb->cache;
  if (how == BY_READER) {
    int wakes = g_wakes;
    acquire_on(g_rdb, DB_MODE_RO);
    if (g_wakes != wakes + 1 || g_nsent != 0) {
      fail("a reader under the creator's turn was not served at once");
    }
    check_creator_word(CACHE_MAKE(ST_G, ST_I, 1u, 1u),
                       "a reader under the creator's turn did not join it");
    g_edt_buf = true;
  }
  g_release_pin = arts_shared_copy(g_rdb->self_cb);
  int before = g_nsent;
  g_call = "release";
  if (how == BY_DOWNGRADE) {
    arts_db_join_read(c);
  }
  arts_db_release_rw(c, NULL);
  if (how != BY_WRITER) {
    if (g_nsent != before || slot_now() != NULL) {
      fail("a write release ended the turn while a reader still held it");
    }
    check_creator_word(CACHE_MAKE(ST_G, ST_I, 0u, 1u),
                       "the turn did not stay with its reader");
    arts_db_release_ro(c);
  }
  g_call = outer;
  arts_global_rank_id = was;
}

/* The releasing EDT ends: its slot's pin goes, and, for an EDT its acquire
 * served, the buffer reference that acquire took. */
static void creator_edt_ends(void) {
  arts_shared_release(&g_release_pin);
  if (g_edt_buf) {
    g_edt_buf = false;
    arts_shared_ptr_t b = g_cbuf->cb;
    arts_shared_release(&b);
  }
}

/* The turn ended on a release that found no landing: its announce left
 * alone, to the home, naming the releaser's descriptor and the bytes it
 * holds; the slot holds the buffer; the descriptor holds the install's count,
 * the releasing EDT's pin and the continuation's count, the buffer its cache's
 * reference, the slot's and a served reader's; the word is idle, and nothing
 * was PUT. */
static void check_registered(void) {
  if (g_nsent != 1 || g_sent[0].type != MSG_DB_EXCL_RELEASE ||
      g_sent[0].rank != (int)HOME) {
    fail("the release did not send its announce alone, to the home");
  }
  const struct arts_msg_excl_release_packet_s *p =
      (const struct arts_msg_excl_release_packet_s *)g_sent[0].buf;
  if (p->header.rank != REQ || p->db_guid != GUID_BYTES ||
      p->mode != (uint32_t)DB_MODE_RW || p->pad != 0u ||
      p->token != arts_db_token(g_rdb) || p->data_size != BYTES ||
      p->rdzv_txid != 0u) {
    fail("the announce did not name the releaser's descriptor and the bytes "
         "it holds");
  }
  if (slot_now() != g_cbuf->cb) {
    fail("the release did not register the buffer its bytes are in");
  }
  check_refs(g_rdb->self_cb, 3,
             "the release did not take one count on its descriptor");
  check_refs(g_cbuf->cb, g_edt_buf ? 2 : 1,
             "the slot does not hold a reference of its own on the buffer");
  check_creator_word(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
                     "the turn did not end at its last release");
  if (g_nputs != 0) {
    fail("the release PUT its bytes before the home named a landing");
  }
}

/* The nth EXCL_RELEASE reaches the home, as the dispatcher hands it over:
 * under the pin of the descriptor its name resolves to. */
static void home_takes_release(int nth) {
  int i = sent_at(MSG_DB_EXCL_RELEASE, nth);
  if (g_sent[i].rank != (int)HOME) {
    fail("a release left for another rank than the home");
  }
  const struct arts_msg_excl_release_packet_s *p =
      (const struct arts_msg_excl_release_packet_s *)g_sent[i].buf;
  struct arts_db_excl_release_args_s a = {
      .releaser = p->header.rank,
      .db_guid = p->db_guid,
      .mode = (arts_db_access_mode_t)p->mode,
      .data_size = p->data_size,
      .token = p->token,
      .rdzv_txid = p->rdzv_txid,
  };
  unsigned int was = on_rank(HOME);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_release(g_db, &a);
  arts_shared_release(&pin);
  arts_global_rank_id = was;
}

/* The nth EXCL_REQUEST reaches the home, under the same pin. */
static void home_takes_request(int nth) {
  int i = sent_at(MSG_DB_EXCL_REQUEST, nth);
  if (g_sent[i].rank != (int)HOME) {
    fail("a request left for another rank than the home");
  }
  const struct arts_msg_excl_request_packet_s *r =
      (const struct arts_msg_excl_request_packet_s *)g_sent[i].buf;
  struct arts_db_excl_request_args_s a;
  memset(&a, 0, sizeof(a));
  a.requester = r->header.rank;
  a.db_guid = r->db_guid;
  a.mode = (arts_db_access_mode_t)r->mode;
  a.rdzv.addr = r->rdzv.addr;
  a.rdzv.key = r->rdzv.key;
  a.rdzv.txid = r->rdzv.txid;
  a.token = r->token;
  unsigned int was = on_rank(HOME);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_request(g_db, &a);
  arts_shared_release(&pin);
  arts_global_rank_id = was;
}

/* The announce at the home is answered at once, by one PUBLISH_CTS to its
 * releaser naming a landing in the home's copy and echoing the releaser's
 * token; the home's word does not move and the home awaits nothing. */
static void home_answers_announce(void) {
  uint64_t word = lock_now();
  int before = g_nsent;
  home_takes_release(0);
  if (g_nsent != before + 1 || g_sent[before].type != MSG_DB_PUBLISH_CTS ||
      g_sent[before].rank != (int)REQ) {
    fail("the home did not answer the announce with one PUBLISH_CTS to its "
         "releaser");
  }
  const struct arts_msg_publish_cts_packet_s *c =
      (const struct arts_msg_publish_cts_packet_s *)g_sent[before].buf;
  if (c->header.rank != HOME || c->db_guid != GUID_BYTES ||
      c->landing.addr != 0x1000u || c->landing.key != 1u ||
      c->landing.txid == 0u || c->token != arts_db_token(g_rdb)) {
    fail("the PUBLISH_CTS did not name a landing in the home's copy and echo "
         "the releaser's token");
  }
  if (lock_now() != word || g_expect_arg != NULL || g_retired) {
    fail("the announce moved the home's word, or the home awaits a write");
  }
}

/* The nth PUBLISH_CTS reaches the creator's rank: its handler runs on the
 * descriptor the token names, with no lookup.  PUTs posted inside are
 * recorded as posted on `call`. */
static void creator_takes_cts(int nth, const char *call) {
  struct arts_msg_publish_cts_packet_s p;
  memcpy(&p, g_sent[sent_at(MSG_DB_PUBLISH_CTS, nth)].buf, sizeof(p));
  unsigned int was = on_rank(REQ);
  const char *outer = g_call;
  g_call = call;
  arts_handler_db_excl_cts(&p);
  g_call = outer;
  arts_global_rank_id = was;
}

/* The continuation's sends, in order: the PUT of the registered buffer's
 * bytes under the landing the CTS named, posted on `call` and handing the
 * slot's reference to its local completion, then the commit leg for that
 * landing. */
static void check_continuation(int cts_nth, int put_i, int commit_nth,
                               const char *call) {
  const struct arts_msg_publish_cts_packet_s *c =
      (const struct arts_msg_publish_cts_packet_s *)g_sent[sent_at(
                                                              MSG_DB_PUBLISH_CTS,
                                                              cts_nth)]
          .buf;
  if (put_i >= g_nputs) {
    fail("the continuation PUT nothing");
  }
  const struct put_rec *p = &g_puts[put_i];
  if (p->rank != (int)HOME || p->addr != c->landing.addr ||
      p->key != c->landing.key || p->txid != c->landing.txid ||
      p->src != g_cbuf->data || p->len != BYTES ||
      p->cb != arts_db_buf_ref_release_cb || p->arg != (void *)g_cbuf->cb) {
    fail("the continuation's PUT did not carry the registered bytes under the "
         "CTS's landing, handing the buffer to its completion");
  }
  if (strcmp(p->call, call) != 0) {
    char m[160];
    snprintf(m, sizeof(m), "the continuation ran on the %s call, expected %s",
             p->call, call);
    fail(m);
  }
  int ci = sent_at(MSG_DB_EXCL_RELEASE, commit_nth);
  const struct arts_msg_excl_release_packet_s *r =
      (const struct arts_msg_excl_release_packet_s *)g_sent[ci].buf;
  if (g_sent[ci].rank != (int)HOME || r->header.rank != REQ ||
      r->mode != (uint32_t)DB_MODE_RW || r->token != 0u ||
      r->data_size != BYTES || r->rdzv_txid != c->landing.txid) {
    fail("the commit leg did not name the CTS's landing and the bytes");
  }
  if (sent_at(MSG_PUT, put_i) > ci) {
    fail("the commit leg left before its PUT");
  }
}

/* The ith PUT's bytes land in the home's copy, and the home's pairing of the
 * commit leg with the write completion runs. */
static void land_at_home(int i) {
  struct put_rec *p = &g_puts[i];
  if (p->rank != (int)HOME || p->landed) {
    fail("a PUT landed twice, or on another rank than the home");
  }
  if (g_expect_arg == NULL || g_expect_txid != p->txid) {
    fail("the home awaits no write completion for the PUT's landing");
  }
  check_pattern(p->src, "a PUT's source did not hold the release's bytes");
  arts_shared_ptr_t h = arts_db_buf_acquire(&g_db->cache);
  memcpy(((struct arts_db_buffer_s *)arts_shared_get(h))->data, p->src, p->len);
  arts_shared_release(&h);
  p->landed = true;
  unsigned int was = on_rank(HOME);
  pairing_fire(true);
  arts_global_rank_id = was;
}

/* The ith PUT, a grant's, lands in the creator's buffer in place, and that
 * rank's pairing of the grant with the write completion runs. */
static void land_at_creator(int i) {
  struct put_rec *p = &g_puts[i];
  if (p->rank != (int)REQ || p->landed) {
    fail("a PUT landed twice, or on another rank than the creator's");
  }
  if (g_expect_arg == NULL || g_expect_txid != p->txid) {
    fail("the creator's rank awaits no write completion for the grant");
  }
  memcpy(g_cbuf->data, p->src, p->len);
  p->landed = true;
  unsigned int was = on_rank(REQ);
  pairing_fire(true);
  arts_global_rank_id = was;
}

/* The ith PUT's local completion: its source still holds the bytes it was
 * posted with, and the completion releases the reference the PUT holds. */
static void complete_put(int i) {
  struct put_rec *p = &g_puts[i];
  if (p->done || p->cb == NULL) {
    fail("a PUT completed twice, or holds nothing for its completion");
  }
  check_pattern(p->src,
                "a PUT's source changed or went before its local completion");
  p->done = true;
  p->cb(p->arg);
}

/* The end of a scenario with no destroy: every PUT completed and nothing is
 * awaited; the slot is empty and the install's count is the creator's
 * descriptor's last, which takes its buffer with it; then the home's.
 * Nothing the runtime allocated is left. */
static void cont_end(int wakes) {
  for (int i = 0; i < g_nputs; i++) {
    if (!g_puts[i].done) {
      fail("a PUT never completed");
    }
  }
  if (g_expect_arg != NULL) {
    fail("an expectation left unfired");
  }
  if (slot_now() != NULL) {
    fail("a registration was left in the slot");
  }
  if (g_rdeleted != 0 || g_cbuf_deleted != 0) {
    fail("the creator's descriptor or buffer went while installed");
  }
  check_refs(g_rdb->self_cb, 1,
             "the creator's descriptor keeps a count beside its install's");
  check_refs(g_cbuf->cb, 0,
             "the creator's buffer keeps a reference beside its cache's");
  arts_shared_set_tag(g_rdb->self_cb, 0u);
  arts_shared_ptr_t h = g_rdb->self_cb;
  arts_shared_release(&h);
  if (g_rdeleted != 1) {
    fail("the creator's descriptor did not go with its install");
  }
  g_rdb = NULL;
  cbuf_free();
  check_wakes(wakes);
  if (g_deleted != 0) {
    fail("a count was dropped on the home that was never taken");
  }
  h = g_db->self_cb;
  arts_shared_release(&h);
  if (g_deleted != 1 || g_buf_deleted != 1) {
    fail("the home and its buffer did not go with the test's reference");
  }
  g_buf_counted = false;
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the runtime left an allocation behind");
  }
  finish();
}

/* Inside the announce's send, before the release's frame goes on: the home
 * answers, and the CTS's handler runs the continuation on that call. */
static void cts_inside_announce(void) {
  home_answers_announce();
  creator_takes_cts(0, "release");
  if (slot_now() != NULL) {
    fail("the CTS's take left the registration in the slot");
  }
  check_refs(g_rdb->self_cb, 2,
             "the continuation inside the announce's send did not drop the "
             "count it took, and only it");
  check_refs(g_cbuf->cb, 1,
             "the continuation's PUT does not hold the slot's reference");
  g_hook_ran = true;
}

static void cont_inside_announce(void) {
  cont_begin("the CTS handled inside the announce's send, before the release "
             "returns",
             false);
  g_send_hook_type = MSG_DB_EXCL_RELEASE;
  g_send_hook = cts_inside_announce;
  creator_ends_turn(BY_WRITER);
  if (!g_hook_ran) {
    fail("the release sent no announce");
  }
  if (g_nsent != 4 || g_sent[0].type != MSG_DB_EXCL_RELEASE ||
      g_sent[1].type != MSG_DB_PUBLISH_CTS || g_sent[2].type != MSG_PUT ||
      g_sent[3].type != MSG_DB_EXCL_RELEASE) {
    fail("the release's call did not send the announce, then the "
         "continuation's PUT and commit leg");
  }
  check_continuation(0, 0, 1, "release");
  if (slot_now() != NULL) {
    fail("the release's frame registered again after its continuation ran");
  }
  check_refs(g_rdb->self_cb, 2,
             "after the release returned the descriptor holds more than the "
             "install's count and the EDT's pin");
  check_creator_word(CACHE_MAKE(ST_I, ST_I, 0u, 0u),
                     "the turn did not end at its release");
  creator_edt_ends();
  home_takes_release(1);
  land_at_home(0);
  check_lock(0u, 0u, "the commit leg's landing did not return the turn");
  complete_put(0);
  cont_end(0);
}

/* Inside the commit leg's send: the slot was taken, the PUT left first, and
 * the continuation's count is still held. */
static void at_commit_send(void) {
  if (slot_now() != NULL) {
    fail("the CTS's take left the registration in the slot");
  }
  check_continuation(0, 0, 1, "cts");
  check_refs(g_rdb->self_cb, 2,
             "the continuation's count was not held across its commit leg's "
             "send");
  check_refs(g_cbuf->cb, 1,
             "the continuation's PUT does not hold the slot's reference");
  g_hook_ran = true;
}

/* What every turn's end shares once its announce left and its EDT ended: the
 * CTS after the release returned, the count dropped after the commit leg,
 * the commit at the home, the PUT's local completion last. */
static void cont_tail(int wakes) {
  check_refs(g_rdb->self_cb, 2, "the EDT's end took more than its pin");
  home_answers_announce();
  g_send_hook_type = MSG_DB_EXCL_RELEASE;
  g_send_hook = at_commit_send;
  creator_takes_cts(0, "cts");
  if (!g_hook_ran) {
    fail("the continuation sent no commit leg");
  }
  if (g_nsent != 4 || g_sent[2].type != MSG_PUT ||
      g_sent[3].type != MSG_DB_EXCL_RELEASE) {
    fail("the continuation did not send its PUT and commit leg alone");
  }
  check_refs(g_rdb->self_cb, 1,
             "the continuation did not drop the count it took");
  check_refs(g_cbuf->cb, 1,
             "the PUT does not hold its reference until its completion");
  home_takes_release(1);
  land_at_home(0);
  check_lock(0u, 0u, "the commit leg's landing did not return the turn");
  complete_put(0);
  cont_end(wakes);
}

static void cont_after_return(void) {
  cont_begin("the CTS handled after the release returned and its EDT ended",
             false);
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  cont_tail(0);
}

static void cont_by_downgrade(void) {
  cont_begin("the creator's downgraded read hold ends the turn and registers",
             false);
  creator_ends_turn(BY_DOWNGRADE);
  check_registered();
  creator_edt_ends();
  cont_tail(0);
}

static void cont_by_local_reader(void) {
  cont_begin("a local reader under the creator's turn ends it and registers",
             false);
  creator_ends_turn(BY_READER);
  check_registered();
  creator_edt_ends();
  cont_tail(1);
}

/* The PUT's local completion inside the commit leg's send, before the
 * count's drop: the reference it held goes with it, the cache's stays. */
static void complete_at_commit_send(void) {
  at_commit_send();
  complete_put(0);
  check_refs(g_cbuf->cb, 0,
             "the PUT's completion did not release the reference it held");
}

static void cont_put_completes_first(void) {
  cont_begin("the PUT's local completion before the count's drop", false);
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  home_answers_announce();
  g_send_hook_type = MSG_DB_EXCL_RELEASE;
  g_send_hook = complete_at_commit_send;
  creator_takes_cts(0, "cts");
  if (!g_hook_ran) {
    fail("the continuation sent no commit leg");
  }
  check_refs(g_rdb->self_cb, 1,
             "the continuation did not drop the count it took");
  check_refs(g_cbuf->cb, 0, "the buffer keeps a reference the PUT took");
  home_takes_release(1);
  land_at_home(0);
  check_lock(0u, 0u, "the commit leg's landing did not return the turn");
  cont_end(0);
}

/* Inside the commit leg's send, with the destroy's mark on the home's word:
 * the commit leg reaches the home at once and pairs with the PUT's landing,
 * so the home commits the creator's turn, reaches the zero edge of the marked
 * word, tears down and sends its notice; the notice reaches the creator
 * before the continuation goes on and retires its cache, whose descriptor
 * the continuation's count alone keeps. */
static bool g_complete_inside;
static void at_mark_commit_send(void) {
  at_commit_send();
  home_takes_release(1);
  if (g_retired || count_notices() != 0) {
    fail("the home tore down before the commit leg's bytes landed");
  }
  land_at_home(0);
  if (!g_retired || count_notices() != 1 ||
      g_sent[notice_index(0)].rank != (int)REQ) {
    fail("the commit at the marked word did not tear the home down and tell "
         "the creator");
  }
  if (lock_now() != LOCK_MAKE_STATE_TD(1u, 0u, 0u, 0u)) {
    fail("the commit did not leave the home's word torn, nothing counted");
  }
  if (g_complete_inside) {
    complete_put(0);
    check_refs(g_cbuf->cb, 0,
               "the PUT's completion did not release the reference it held");
  }
  unsigned int was = on_rank(HOME);
  answer_notice(0);
  arts_global_rank_id = was;
  if (!g_rretired) {
    fail("the notice did not retire the creator's cache");
  }
  if (g_rdeleted != 0) {
    fail("the notice freed the creator's descriptor while the continuation "
         "held its count");
  }
  check_refs(g_rdb->self_cb, 1,
             "after the notice the continuation's count is not the "
             "descriptor's only one");
}

static void announce_at_mark(bool complete_inside) {
  cont_begin(complete_inside
                 ? "announce at the mark, the PUT completed before the drop"
                 : "announce at the mark: the notice inside the commit leg's "
                   "send, the drop frees the creator's descriptor",
             true);
  g_rpoison = true;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  /* The destroy reaches the home before the creator's announce; the
   * creator's turn is counted, so it only marks the word. */
  destroy_arrives();
  if (g_retired || g_nsent != 0 ||
      lock_now() != LOCK_MAKE_STATE_TD(1u, 0u, 1u, 0u)) {
    fail("a destroy tore the home down while the creator's turn was counted");
  }
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  home_answers_announce();
  g_complete_inside = complete_inside;
  g_send_hook_type = MSG_DB_EXCL_RELEASE;
  g_send_hook = at_mark_commit_send;
  creator_takes_cts(0, "cts");
  if (!g_hook_ran) {
    fail("the continuation sent no commit leg");
  }
  if (g_rdeleted != 1) {
    fail("the continuation's drop did not end the creator's descriptor");
  }
  if (!complete_inside) {
    if (g_cbuf_deleted != 0) {
      fail("the buffer went before its PUT's local completion");
    }
    complete_put(0);
  }
  if (g_cbuf_deleted != 1) {
    fail("the buffer did not go with the last of its descriptor and its PUT");
  }
#if defined(__SANITIZE_ADDRESS__)
  ASAN_UNPOISON_MEMORY_REGION(g_rpoisoned, g_rdb_bytes);
#endif
  for (size_t i = 0; i < g_rdb_bytes; i++) {
    if (g_rpoisoned[i] != 0xA5u) {
      fail("the creator's descriptor was written after its deleter ran");
    }
  }
  guard_stub_free(g_rpoisoned);
  g_rpoisoned = NULL;
  g_rpoison = false;
  g_rdb = NULL;
  cbuf_free();
  end_torn_down(&held);
}

/* Between the commit leg's send and the count's drop the commit lands at the
 * home, which grants the creator's rank the next write turn, queued behind
 * the creator's: that grant carries a landing in the home's copy, so the
 * woken writer's release PUTs under it and sends its own release, and
 * nothing registers again. */
static void turn_at_commit_send(void) {
  if (slot_now() != NULL) {
    fail("the CTS's take left the registration in the slot");
  }
  check_continuation(0, 0, 1, "cts");
  check_refs(g_rdb->self_cb, 3,
             "inside the commit leg's send the descriptor does not hold the "
             "install's count, the continuation's and the request's");
  home_takes_release(1);
  land_at_home(0);
  check_lock(1u, 0u, "the commit did not hand the turn to the queued writer");
  int gi = sent_at(MSG_DB_EXCL_GRANT, 0);
  struct arts_msg_excl_grant_packet_s g;
  memcpy(&g, g_sent[gi].buf, sizeof(g));
  if (g_sent[gi].rank != (int)REQ || g.mode != (uint32_t)DB_MODE_RW ||
      g.token != arts_db_token(g_rdb) || g.pub.txid == 0u ||
      g.rdzv_txid == 0u || g_nputs != 2 || g_puts[1].rank != (int)REQ ||
      g_puts[1].txid != g.rdzv_txid) {
    fail("the home's grant of the next turn did not carry its bytes and a "
         "landing in its copy");
  }
  unsigned int was = on_rank(REQ);
  arts_handler_db_excl_grant(&g, sizeof(g));
  arts_global_rank_id = was;
  land_at_creator(1);
  check_wakes(1);
  g_edt_buf = true;
  if (g_rdb->cache.home_pub_rdzv.txid != g.pub.txid) {
    fail("the grant's landing was not kept for its turn's release");
  }
  check_refs(g_rdb->self_cb, 2,
             "the grant did not drop its request's count alone");
  creator_ends_turn(BY_WRITER);
  if (slot_now() != NULL) {
    fail("a release whose hold received a grant registered a continuation");
  }
  if (count_sent(MSG_DB_EXCL_RELEASE) != 3 || g_nputs != 3) {
    fail("the second turn's release did not PUT and release once");
  }
  const struct arts_msg_excl_release_packet_s *r =
      (const struct arts_msg_excl_release_packet_s *)g_sent[sent_at(
                                                              MSG_DB_EXCL_RELEASE,
                                                              2)]
          .buf;
  if (r->token != 0u || r->data_size != BYTES ||
      r->rdzv_txid != g.pub.txid || g_puts[2].rank != (int)HOME ||
      g_puts[2].txid != g.pub.txid || g_puts[2].src != g_cbuf->data ||
      sent_at(MSG_PUT, 2) > sent_at(MSG_DB_EXCL_RELEASE, 2)) {
    fail("the second turn's release did not PUT under its grant's landing "
         "ahead of its release");
  }
  check_refs(g_rdb->self_cb, 3,
             "the second turn's release took a count on its descriptor");
  creator_edt_ends();
  g_hook_ran = true;
}

static void cont_turn_in_window(void) {
  cont_begin("the next write turn granted and released between the commit "
             "leg and the drop registers nothing",
             false);
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  /* A writer of the creator's rank asks for the next turn, which the home
   * queues behind the creator's. */
  unsigned int was = on_rank(REQ);
  acquire_on(g_rdb, DB_MODE_RW);
  arts_global_rank_id = was;
  if (count_sent(MSG_DB_EXCL_REQUEST) != 1 ||
      request(0)->token != arts_db_token(g_rdb) ||
      request(0)->rdzv.txid == 0u) {
    fail("the writer did not ask for the next turn with its landing");
  }
  check_refs(g_rdb->self_cb, 3, "the write request did not take its count");
  home_takes_request(0);
  check_lock(2u, 0u,
             "the home did not count the request behind the creator's turn");
  if (count_sent(MSG_DB_EXCL_GRANT) != 0) {
    fail("the home granted a turn while the creator's was counted");
  }
  home_answers_announce();
  g_send_hook_type = MSG_DB_EXCL_RELEASE;
  g_send_hook = turn_at_commit_send;
  creator_takes_cts(0, "cts");
  if (!g_hook_ran) {
    fail("the continuation sent no commit leg");
  }
  check_refs(g_rdb->self_cb, 1,
             "the continuation did not drop the count it took");
  home_takes_release(2);
  land_at_home(2);
  check_lock(0u, 0u, "the second turn's release did not return it");
  complete_put(0);
  complete_put(1);
  complete_put(2);
  cont_end(1);
}

/* The end overtakes the CTS: once every other thread stopped, the teardown
 * sweep runs on the creator's descriptor while its install's count is held,
 * beside an open write request of its rank. */
static void cont_swept(void) {
  cont_begin("a registration the end overtook is released by the teardown "
             "sweep",
             false);
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  unsigned int was = on_rank(REQ);
  acquire_on(g_rdb, DB_MODE_RW);
  check_refs(g_rdb->self_cb, 3, "the write request did not take its count");
  arts_db_sweep_open_items(g_rdb, g_rdb->self_cb);
  arts_global_rank_id = was;
  if (slot_now() != NULL) {
    fail("the sweep left the registration in the slot");
  }
  check_refs(g_rdb->self_cb, 1,
             "the sweep did not drop the continuation's count and the "
             "request's");
  check_refs(g_cbuf->cb, 0,
             "the sweep did not release the registered buffer reference");
  if (g_nputs != 0 || g_nsent != 2) {
    fail("the sweep sent or PUT something");
  }
  cont_end(0);
}

/* A PUBLISH_CTS naming the creator's descriptor, which registered nothing. */
static void stray_cts(void) {
  struct arts_msg_publish_cts_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_CTS);
  p.header.rank = HOME;
  p.db_guid = GUID_BYTES;
  p.landing.addr = 0x1000u;
  p.landing.key = 1u;
  p.landing.txid = 0x5au;
  p.token = arts_db_token(g_rdb);
  unsigned int was = on_rank(REQ);
  arts_handler_db_excl_cts(&p);
  arts_global_rank_id = was;
}
static void second_cts(void) { creator_takes_cts(0, "cts"); }

static void cont_cts_unregistered(void) {
  cont_begin("a CTS that finds no registration ends the run", false);
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "excl: guid %lu: a PUBLISH_CTS from rank %u answers no "
                 "landing-less release of this rank",
                 (unsigned long)GUID_BYTES, HOME);
  expect_fatal_line(stray_cts, line,
                    "a CTS before any registration did not end the run with "
                    "its line");
  creator_ends_turn(BY_WRITER);
  check_registered();
  creator_edt_ends();
  home_answers_announce();
  creator_takes_cts(0, "cts");
  expect_fatal_line(second_cts, line,
                    "a second CTS of one registration did not end the run "
                    "with its line");
  home_takes_release(1);
  land_at_home(0);
  check_lock(0u, 0u, "the commit leg's landing did not return the turn");
  complete_put(0);
  cont_end(0);
}
#endif /* CONT */
#endif

/* ---- the home's destroy round, at either retention's teardown ---- */

/* A rank beyond the first 64, whose roster bit lies in the second word, in
 * the one scenario that runs that many ranks. */
#define FAR 66u
#define FAR_RANKS 70u
/* A second block of the same home, in the scenario that runs two. */
#define GUID_SECOND arts_db_name_make(HOME, 0u, 0x65u)

/* The home at the edge where a destroy tears it down at once: under PURGE
 * its creator's write turn has come back. */
static void creator_released(struct arts_db_s *db) {
#ifdef ARTS_RETENTION_PURGE
  struct arts_db_excl_release_args_s r;
  memset(&r, 0, sizeof(r));
  r.releaser = OTHER;
  r.db_guid = db->cache.db_guid;
  r.mode = DB_MODE_RW;
  arts_handler_db_excl_release(db, &r);
#else
  (void)db;
#endif
}

/* Every answer arrives inside its own notice's send: the frame's finish
 * takes the last unit, and the descriptor goes once the frame lets go. */
static void home_round_inline(void) {
  begin_teardown("every destroy answer inside its notice's send");
  creator_released(g_db);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 2u});
  if (due_now(g_db) != 0u || g_deleted != 0) {
    fail("the frame's finish did not end the round");
  }
  end_torn_down(&held);
}

/* A home its own rank made, idle, that no other rank touched: the roster
 * holds no remote bit, no notice leaves, and the frame's own unit is the
 * round's last. */
static void home_round_empty(void) {
  begin("a destroy round with no remote bit", GUID_SIZED, true, HOME);
  g_teardown = true;
  g_poison = true;
  round_baseline();
#ifdef ARTS_RETENTION_PURGE
  /* A create that took no hold leaves the home idle. */
  atomic_store_explicit(&g_db->lock_state, LOCK_MAKE_STATE(0u, 0u, 0u),
                        memory_order_relaxed);
#endif
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  if (g_nsent != 0 || !g_retired) {
    fail("a home with no remote bit told a rank or kept its slot");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, GUID_SIZED).named != 1u) {
    fail("a home with no remote bit was not listed");
  }
#endif
  if (due_now(g_db) != 0u) {
    fail("the frame's finish did not end the round");
  }
  end_torn_down(&held);
}

/* A roster bit in the second word, which the walk has yet to read, set after
 * the first notice left: the walk reaches it, charges it and tells that rank
 * too, and the round ends only after its answer. */
static void set_far(void) { arts_rank_bitset_note(&g_db->cached_ranks, FAR); }
static void home_round_late_bit(void) {
  arts_global_rank_count = FAR_RANKS;
  begin_teardown("a roster bit beyond the first word set after the first "
                 "notice");
  creator_released(g_db);
  home_buffer_counted();
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_notice_hook = set_far;
  destroy_arrives();
  check_notices(g_db, 0, 3, (const unsigned int[]){REQ, OTHER, FAR},
                (const uint32_t[]){2u, 3u, 4u});
  end_torn_down(&held);
  arts_global_rank_count = 4u;
}

/* Two homes on this rank, each retired with an answer owed, answered in the
 * opposite order: each answer acts on the home its token names. */
static void two_home_rounds(void) {
  begin_teardown("two homes' rounds answered in the opposite order");
  creator_released(g_db);
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db2 = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db2, 0, sz);
  g_db2->db_type = ARTS_DB;
  arts_db_cache_init(&g_db2->cache, GUID_SECOND, 0u, ARTS_DB_INIT_HOME_RECV,
                     OTHER);
  g_db2->self_cb = arts_shared_make(g_db2, db2_deleter);
  arts_shared_set_tag(g_db2->self_cb, (uint64_t)GUID_SECOND);
  creator_released(g_db2);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  arts_shared_ptr_t pin2 = arts_shared_copy(g_db2->self_cb);
  arts_db_destroy_arrived(g_db2);
  arts_shared_release(&pin2);
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 3u});
  check_notices(g_db2, 2, 1, (const unsigned int[]){OTHER},
                (const uint32_t[]){2u});
  answer_notice(2);
  if (g_deleted2 != 1 || g_deleted != 0) {
    fail("an answer acted on another home than its token named");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  /* The second home's entry reads cleared and the prune frees it; the first
   * home's, still owed its answers, stays. */
  struct arts_db_retired_home_probe_s p = arts_db_retired_home_probe(0u, 0u);
  if (p.nodes != 2u || p.cleared != 1u ||
      arts_db_retired_home_probe(0u, g_db->cache.db_guid).named != 1u) {
    fail("the list entries do not follow the two homes");
  }
  arts_db_retired_home_prune();
#endif
#ifdef ARTS_DEBUG_LANDING_BALANCE
  /* Both rounds started; what is left is the first home's, which
   * end_torn_down judges alone. */
  g_started0++;
#endif
  g_gives0++; /* the second home's round ended and gave its name */
  end_torn_down(&held);
}

#ifdef ARTS_RETENTION_RETAIN
/* A write grant the home took in, whose EXCL_CONFIRM can trail the teardown,
 * beside the destroy round of the same retired home.  Order 1: every destroy
 * answer arrives and the round ends, the CONFIRM held.  Order 2: the CONFIRM
 * returns w to zero first, the last destroy answer held.  The test then lets
 * its own reference go and runs the per-home sweep, which drops exactly what
 * is still owed: the home's count for w in order 1, the round's in order
 * 2. */
static void tenure_beside_round(bool answers_first) {
  begin_teardown(answers_first
                     ? "w outlasting its home's destroy round: the sweep "
                       "drops the home's count"
                     : "a destroy round outlasting its home's w: the sweep "
                       "cuts the round");
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  if (LOCK_W(atomic_load_explicit(&g_db->lock_state, memory_order_relaxed)) !=
      1u) {
    fail("the write request did not lift w");
  }
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 3u});
  if (answers_first) {
    answer_notice(0);
    answer_notice(1);
    if (due_now(g_db) != 0u) {
      fail("the round did not end beside the held CONFIRM");
    }
  } else {
    confirm_from(REQ);
    answer_notice(0);
    if (due_now(g_db) != 1u ||
        LOCK_W(atomic_load_explicit(&g_db->lock_state, memory_order_relaxed)) !=
            0u) {
      fail("w did not return to zero beside the held round");
    }
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("nothing held the retired home");
  }
  struct arts_db_retired_sweep_s sw = {0u, 0u, 0u};
  arts_db_retired_home_sweep(g_db, &sw);
  g_cut += sw.rounds;
  printf("     sweep: rounds %u, cut units %llu, tenure pins %u\n", sw.rounds,
         (unsigned long long)sw.cut_units, sw.tenure_pins);
  if (answers_first
          ? (sw.rounds != 0u || sw.cut_units != 0u || sw.tenure_pins != 1u)
          : (sw.rounds != 1u || sw.cut_units != 1u || sw.tenure_pins != 0u)) {
    fail("the sweep did not drop exactly what the home still owed");
  }
  if (g_deleted != 1) {
    fail("the deleter did not run inside the sweep");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}
#endif

/* ---- a self-send on a retired home descriptor ends the run ----
 *
 * The caller holds the home's descriptor, which a destroy retired: the
 * self-send reaches arts_db_miss naming the block and its message after the
 * one copy attempt its own count makes, and neither looks the name up nor runs
 * the body.  The miss cannot return, so each runs in a child. */

static void miss_excl_request(void) {
  retire();
  arts_send_db_excl_request(&g_db->cache, DB_MODE_RW);
}
#ifdef ARTS_RETENTION_RETAIN
static void miss_excl_forward(void) {
  retire();
  arts_send_db_excl_forward(g_db, HOME, DB_MODE_RW, REQ, 0u, NULL, FAR_TOKEN,
                            0u);
}
#endif

static void self_send_misses(const char *name, const char *what,
                             void (*step)(void)) {
  begin(name, GUID_SIZED, true, HOME);
  g_miss_guid = GUID_SIZED;
  g_miss_what = what;
  g_miss_copies = 1;
  expect_abort(step, "a self-send on a retired descriptor did not end the run "
                     "at its miss");
  end(0);
}

int main(int argc, char **argv) {
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(1u);
#endif
#if CONT
  /* A scenario named on the command line runs alone. */
  const char *only = argc > 1 ? argv[1] : NULL;
#define CONT_RUN(key, call)                                                    \
  do {                                                                         \
    if (only == NULL || strcmp(only, key) == 0) {                              \
      call;                                                                    \
    }                                                                          \
  } while (0)
  CONT_RUN("inside_announce", cont_inside_announce());
  CONT_RUN("after_return", cont_after_return());
  CONT_RUN("downgrade", cont_by_downgrade());
  CONT_RUN("local_reader", cont_by_local_reader());
  CONT_RUN("put_first", cont_put_completes_first());
  CONT_RUN("announce_at_mark", announce_at_mark(false));
  CONT_RUN("announce_at_mark", announce_at_mark(true));
  CONT_RUN("turn_in_window", cont_turn_in_window());
  CONT_RUN("swept", cont_swept());
  CONT_RUN("cts_unregistered", cont_cts_unregistered());
  if (only != NULL) {
    printf("PASS token_pairing_excl %s\n", only);
    return 0;
  }
#else
  (void)argc;
  (void)argv;
#endif
  read_granted();
  write_granted();
  answer_retired();
#ifndef ARTS_USE_CXL
  landing_less_refused(0);
  landing_less_refused(1);
  own_request_taken_in();
#endif
#if PAIRS
  paired(0);
  paired(1);
  paired(2);
  retired_in_flight(true);
  retired_in_flight(false);
#endif
  sweep_rows();
#ifdef ARTS_RETENTION_RETAIN
  readers_aside_field_limit();
  read_retained();
  write_confirmed(false);
  write_confirmed(true);
  write_chain();
  self_migration();
  self_migration_destroyed();
  owner_self_grant();
  self_grant_without_request();
#ifdef ARTS_DEBUG_INJECTION
  take_before_cas();
#endif
  forward_missed(DB_MODE_RO);
  forward_missed(DB_MODE_RW);
  retired_confirm_serves_nothing();
  sweep_home();
  home_teardown_once();
  own_read_after_migration();
  own_read_on_retired();
  own_read_inline_at_home();
  readers_aside_leave_with_the_bytes();
  readers_aside_before_the_wake();
  serve_rejudges_gate();
  stray_read_answers();
  read_keeps_token();
  read_returns_by_token(0);
  read_returns_by_token(1);
  read_returns_by_token(2);
  notice_cancels_resting();
  notice_cancels_marked_live();
  notice_finds_no_grant(0);
  notice_finds_no_grant(1);
  notice_finds_no_grant(2);
  notice_finds_no_grant(3);
  serves_carry_home_token(false);
  serves_carry_home_token(true);
  return_by_token(false);
  return_by_token(true);
#else
  covered_readers();
  late_grant_returned();
  write_turn_ends_inside_wake();
  downgrade_with_read_request_out();
  two_covers();
  stray_read_grants();
  notice_then_gone();
  gone_then_notice();
#ifdef ARTS_DEBUG_INJECTION
  closer_inside_notice(true);
  closer_inside_notice(false);
  read_grant_on_owed();
#endif
  gone_with_reader_parked(false);
  gone_with_reader_parked(true);
  gone_without_request();
  notice_step_twice();
  home_read_on_retired_home();
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
  walk_on_covered_request();
#endif
#ifdef ARTS_USE_CXL
  landing_less_granted();
  store_copy_in();
#ifdef ARTS_DEBUG_INJECTION
  store_no_reader_on_unfetched();
#endif
#endif
  self_grant();
  self_grant_in_body();
  self_read_grant();
  read_joins_open_phase();
  read_held_through_own_write_turn();
  refused_read();
  home_teardown(true);
  home_teardown(false);
#endif
  home_round_inline();
  home_round_empty();
  home_round_late_bit();
  two_home_rounds();
#ifdef ARTS_RETENTION_RETAIN
  tenure_beside_round(true);
  tenure_beside_round(false);
  teardown_cancels_remote_grant(true);
  teardown_cancels_remote_grant(false);
  return_trails_teardown();
  teardown_drops_at_once();
#if defined(ARTS_DEBUG_INJECTION) && !defined(NDEBUG)
  count_before_tear();
#endif
  own_return_trails_teardown();
  own_cancel_beside_remote();
  confirm_on_torn_word();
  sweep_drops_debts();
  second_destroy_takes_nothing();
  torn_word_refuses(false);
  torn_word_refuses(true);
#endif
  self_send_misses("an EXCL request on a retired descriptor",
                   "MSG_DB_EXCL_REQUEST", miss_excl_request);
#ifdef ARTS_RETENTION_RETAIN
  self_send_misses("an EXCL forward on a retired descriptor",
                   "MSG_DB_EXCL_FORWARD", miss_excl_forward);
#endif
  printf("PASS token_pairing_excl\n");
  return 0;
}
