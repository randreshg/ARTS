/* SPDX-License-Identifier: Apache-2.0
 *
 * On EXCL each open request axis of a cache -- the read request and the
 * write request -- owns one count on the requester's descriptor: the CAS
 * that opens the axis takes it before the request leaves, and whichever frame
 * commits the transition that closes the axis drops it once, at its end
 * (coherence.h).  An answer acts on the descriptor its token names: a write
 * answer on a retired one drops that count and does nothing else, and a read
 * answer decides from owed in its own step.  Under RETAIN an EXCL_CONFIRM acts
 * under a count it takes before its CAS and drops after its actions, and the
 * home holds no count of its own for a write request or a read grant.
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
 *   both axes open on a retired descriptor: the write answer, moving no bytes,
 *   drops its own count, committing and confirming nothing; the read answer
 *   commits whatever the tag shows and decides from owed in its own step, so
 *   with no answer owed (the window between the notice's retire and its
 *   decision) it commits as on a live cache and serves its reader;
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
 *   every send is checked against what keeps a read's PUT from meeting a
 *   migration: a read FORWARD leaves the home only from its read phase (or
 *   idle), and no read DELIVER goes to the rank that sends it.  A migration's
 *   DELIVER that finds readers parked on its rank's read request wakes its
 *   writers and then them, holders under the owner bit, every one counted
 *   before the first wake and all before the CONFIRM leaves, and leaves the
 *   request out, covered; a reader that arrives at the owner is a local hit;
 *   the home forwards the request to this rank, the owner, which answers it in
 *   place, resuming nobody and moving no count, and returns the home's count by
 *   the home's token; on a retired cache with no answer owed it commits the
 *   same.  A migration away waits for the covered readers as for the writers,
 *   the bytes leave with the request out, and a reader after that joins it,
 *   opening none; the read grant serves the readers parked since, or with none
 *   is kept unmarked and goes back at once marked or overtaken by a recall.
 *   The serve judges its gate again after its drain, a writer that went live
 *   before or after the drain keeping the batch back for its release; a read
 *   grant at an owner and an own read forwarded to a rank that is not the owner
 *   are fatal; a serve-all that drains a read held in the write phase pushes it
 *   back, and stamps what it forwards from a fresh load.  The destroy's notice
 *   retires the cache, then cancels a read grant and says 1, or stores its
 *   token and records owed with the read request out, answering nothing, and
 *   then answers the reads on ro_serve GONE with their returns; each closer of
 *   the request (GONE, a read grant, the owner's own answer) decides from owed
 *   in its one CAS and sends the deferred answer, or, first, closes the request
 *   and the notice answers at once; each closer inside the notice's two
 *   windows, and the notice inside each closer's decision-to-CAS window, are
 *   forced at their hold points, and so are a reader inside a read grant's, a
 *   migration's and the own answer's.  GONE with readers parked ends the run
 *   naming the block, owed or not; at an owner its readers are holders and it
 *   closes quietly.  owed rides the self-grant, a migration's target install,
 *   the ship, both demotes of the serve (the second when the write grant came
 *   back before the drain and its writer released after it) and a recall's
 *   early token.
 *   The home's destroy: the round begins first, with the frame's unit and the
 *   retire's, which lists the home, and a second begin, the round open or
 *   ended, ends the run before the mark; the mark keeps the word's counts; the
 *   home rank's own step charges one more unit, given back unless its read
 *   request is out, whose closer (the marking frame's GONE, or its own answer's
 *   retry) consumes it, and cancels the home rank's own read grant, whose count
 *   it takes after the notices; each notice leaves charged after the mark; the
 *   reads held at the home are answered GONE, each with its counting step; the
 *   step that takes the marked word to zero counts (the mark itself, a return,
 *   a CONFIRM, a cancelled answer, a held read's GONE) retires the home inside
 *   the open round and consumes the retire's unit, and the round ends only
 *   after it.  A read request at the mark is answered GONE uncounted; a write
 *   request there ends the run, and a second destroy ends it at its begin,
 *   before the mark.  A CONFIRM at the mark takes its counting step and
 *   forwards nothing; the retired-home sweep cuts an open round and takes the
 *   marked home from its slot.  Where the teardown's walk is compiled: a
 *   request out with its reader parked is a violation, a covered one none; a
 *   marked home installed with nothing counted is one, with a count left none.
 *   db_read_held_at_mark, a scenario set of its own: a read counted before the
 *   mark and pushed after the marking frame's drain, and one a serve-all pushed
 *   back after it, answered GONE by the re-check's and the re-load's drains; a
 *   CONFIRM between the round's begin and the mark; a CONFIRM whose serve-all
 *   runs after the marking frame's GONE path ended the round, under its own
 *   count.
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
 *   counted: a destroy that finds a release still counted only marks the word,
 *   and that release begins the round, retires the block and only then tells
 *   each rank of the roster, once; a destroy that finds nothing counted does
 *   all three at once; a second destroy claims no teardown; a request on either
 *   axis that reaches the torn-down word is not counted, a read request
 *   answered GONE and a write request answered nothing, its node staying queued
 *   until the descriptor goes.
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
 * begins the round sets its word's begun bit with one unit (under RETAIN two,
 * the retire's too), the home is retired only inside its round (under PURGE
 * right after the begin, under RETAIN at its marked word's zero counts),
 * each notice is charged before it leaves (the home's token in it), and each
 * answer consumes one unit through that token; only the last unit drops the
 * round's count, begun staying set, so the descriptor and the buffer it owns
 * go with the last of the frame's finish and the answers:
 * every answer inside its send, no remote bit, a roster bit beyond the first
 * word set after the first notice, two homes answered in the opposite order;
 * (RETAIN) a CONFIRM beside the round in each order with the answers, and an
 * end that cuts both, whose per-home sweep cuts the round and takes the
 * marked home from its slot, ending it.
 * Where the tree keeps the retired-home registry, the winning frame's thread
 * lists the home before its first notice, the deleter clears the entry and
 * the prune frees it, inside each scenario's allocation balance.
 *
 * Of the transitions a correct run reaches, one is driven here alone: the
 * serve's second judgement of its gate, which needs a writer to go live or to
 * release while the serve stands between its gate and its re-judge, stalls
 * only this harness's hooks make (the ensure before the drain, the hold point
 * after it).  Write permission that serves the readers
 * parked on its rank's read request (a write turn under PURGE, a migration
 * under RETAIN, whose rank then answers its own request) also runs on a real
 * run, in db_read_parked_under_write_turn.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
/* A self-send runs its body inside this bracket, which counts the depth and
 * refuses every self-send the unit does not list. */
static void self_enter(const char *what, const void *args);
static void self_leave(void);
/* `args` is the name both self-send entries give the body's argument. */
#define ARTS_DB_ON_SELF_BODY(what, call)                                       \
  do {                                                                         \
    self_enter(what, (const void *)(args));                                    \
    call;                                                                      \
    self_leave();                                                              \
  } while (0)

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

#ifdef ARTS_DEBUG_INJECTION
/* The destroy round's hold point is a fuzz point here, as in a run, and names
 * its site to a fuzz hook that waits for another point. */
static int g_destroy_site = -1;
#define ARTS_DB_DESTROY_POINT(site, db)                                        \
  do {                                                                         \
    g_destroy_site = (int)(site);                                              \
    arts_sched_fuzz_point();                                                   \
    g_destroy_site = -1;                                                       \
  } while (0)
#endif

#include "coherence/coherence.c"
#include "coherence/cut.c"
/* The home's retire is seen at its entry (arts_db_destroy_retire, below). */
#define arts_db_destroy_retire arts_db_destroy_retire_body
bool arts_db_destroy_retire(struct arts_db_s *db);
#include "coherence/destroy.c"
#undef arts_db_destroy_retire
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
/* Where set, what the child must still hold when the check fires. */
static bool (*g_at_abort)(void);

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_expect_abort) {
    _exit(rc == 1 && (g_at_abort == NULL || g_at_abort()) ? EXPECTED_ABORT : 1);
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
#if !(defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3)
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
  /* A destroy notice: its home's round word when it left. */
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

#ifdef ARTS_RETENTION_RETAIN
static void late_put_check(int rank, unsigned int type, const void *msg);
#endif

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  if (g_nsent == MAXSENT || length > sizeof(g_sent[0].buf)) {
    fail("too many messages");
  }
  unsigned int type = ((struct arts_msg_header_s *)message)->message_type;
#ifdef ARTS_RETENTION_RETAIN
  late_put_check(rank, type, message);
#endif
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

/* The miss a scenario expects: the block, the message and the copies taken
 * before it (1 where a self-send ran under its own count, 0 where a wire
 * entry resolved the name). */
static arts_guid_t g_miss_guid;
static int g_miss_copies;
/* Set by the wire entry's resolution before it ends in the miss: a self-send
 * never resolves the name. */
static bool g_in_resolve;

/* The owner's lookup of a FORWARD: what the scenario installed, if any. */
static arts_shared_ptr_t g_lookup;
arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t guid) {
  if (g_lookup == NULL || arts_shared_tag(g_lookup) != (uint64_t)guid) {
    /* A wire entry that looks the name up itself: its miss comes by the
     * entry's path, as a resolution's does. */
    if (g_expect_abort && g_miss_what != NULL) {
      g_in_resolve = true;
    }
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

static void self_enter(const char *what, const void *args) {
#ifdef ARTS_RETENTION_RETAIN
  if (strcmp(what, "MSG_DB_EXCL_FORWARD") == 0) {
    late_put_check((int)arts_global_rank_id, MSG_DB_EXCL_FORWARD, args);
  }
#else
  (void)args;
#endif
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
arts_shared_ptr_t arts_db_resolve(arts_guid_t guid, const char *what,
                                  ooo_kind_t kind, const void *args,
                                  uint32_t args_size) {
  (void)kind;
  (void)args;
  (void)args_size;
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
/* The messages sent before each wake. */
static int g_woke_sent[MAXWAKES];
void arts_db_acquire_account(struct arts_edt_s *edt) {
  if (g_wakes < MAXWAKES) {
    g_woke[g_wakes] = edt;
    g_woke_word[g_wakes] =
        atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
    g_woke_sent[g_wakes] = g_nsent;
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
 * runs, and whether its retire found it live. */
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
/* The scenario's block was retired: a home live at its round's retire, a
 * cache detached by the route table's retire. */
static bool g_retired;
/* The sends that left before the home's retire (-1: no retire yet). */
static int g_sends_before_retire = -1;
/* The scenario's descriptor is its block's home. */
static bool g_home;
/* The scenario's block, read without its descriptor, which may be gone. */
static arts_guid_t g_guid;
/* Retires that found the block retired already. */
static int g_retire_misses;
/* The runtime's live allocations when the scenario began. */
static long g_allocs_at_begin;

/* The home's round is begun and owes at least `units` units. */
static bool round_open(struct arts_db_s *home, uint32_t units) {
  uint32_t due =
      atomic_load_explicit(&home->destroy_round.due, memory_order_relaxed);
  return (due & ARTS_DB_ROUND_BEGUN) != 0u &&
         (due & ARTS_DB_ROUND_UNITS) >= units;
}

/* The home is retired by its round's frame or step (arts_db_destroy_retire,
 * seen here at its entry), which marks it with its window tag and leaves it in
 * its route slot with the install's reference, which the test's stands for;
 * that reference leaves at the round's end, which takes the home out of its
 * slot (arts_route_table_set_destroyed_if), or is handed to the teardown's take
 * of an open round's home.  A retire that finds the home not live (its tag not
 * its name) answers false and is counted (g_retire_misses).  A cache is still
 * retired as the route table's single flight (arts_ooo_retire): the first
 * clears the tag and drops the install's reference; a home never goes that way.
 */
bool arts_db_destroy_retire(struct arts_db_s *db) {
  if (!g_teardown) {
    fail("a retire in a scenario that tears no home down");
  }
  bool live = arts_shared_tag(db->self_cb) == (uint64_t)db->cache.db_guid;
  if (g_db2 != NULL && g_deleted2 == 0 && db == g_db2) {
    if (live && !round_open(db, 1u)) {
      fail("the home retired outside its destroy round");
    }
    if (arts_db_destroy_retire_body(db) != live) {
      fail("the retire's answer is not whether the home was live");
    }
    g_retire_misses += !live;
    g_retired2 = g_retired2 || live;
    return live;
  }
  if (db != g_db || !g_home) {
    fail("a home's retire of another object");
  }
  if (live) {
#ifdef ARTS_RETENTION_RETAIN
    /* The home retires once, at its marked word's zero counts, with its
     * round open and the round's unit for this retire still owed. */
    uint64_t ls = atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
    if (LOCK_PHASE(ls) != EXCL_PHASE_MARKED || LOCK_W(ls) != 0u ||
        LOCK_R(ls) != 0u) {
      fail("the home retired other than at its marked word's zero counts");
    }
    g_sends_before_retire = g_nsent;
#endif
    /* The teardown begins the round, then retires the home, a unit owed. */
    if (!round_open(g_db, 1u)) {
      fail("the home retired outside its destroy round");
    }
    g_word_at_retire =
        atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  }
  if (arts_db_destroy_retire_body(db) != live) {
    fail("the retire's answer is not whether the home was live");
  }
  g_retire_misses += !live;
  g_retired = g_retired || live;
  return live;
}

/* The round's end takes its home out of its route slot, once: the round begun
 * with no unit left, the home retired; the install's reference leaves. */
static int g_left;
bool arts_route_table_set_destroyed_if(arts_guid_t key, arts_shared_ptr_t cb) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(cb);
  if (db == NULL || db->cache.db_guid != key ||
      !((db == g_db && g_home) || db == g_db2)) {
    fail("a route slot's removal of another object than a home");
  }
  uint32_t due =
      atomic_load_explicit(&db->destroy_round.due, memory_order_relaxed);
  if ((due & ARTS_DB_ROUND_BEGUN) == 0u || (due & ARTS_DB_ROUND_UNITS) != 0u) {
    fail("the home left its route slot before its round's end");
  }
  if (arts_shared_tag(cb) != arts_route_window_tag(key)) {
    fail("the home left its route slot before its retire");
  }
  g_left++;
  arts_shared_ptr_t r = cb;
  arts_shared_release(&r);
  return true;
}
/* The teardown's take of an open round's home, every other thread stopped:
 * it hands the install's reference to the caller. */
static int g_takes;
bool arts_route_table_sweep_take(arts_shared_ptr_t cb) {
  const struct arts_db_s *db = (const struct arts_db_s *)arts_shared_get(cb);
  if (db == NULL || !((db == g_db && g_home) || db == g_db2)) {
    fail("the sweep took another object than a home");
  }
  g_takes++;
  return true;
}

bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  if (!g_teardown) {
    fail("a retire in a scenario that tears no home down");
  }
  if ((g_db2 != NULL && g_deleted2 == 0 && cb == g_db2->self_cb) ||
      (g_home && cb == g_db->self_cb)) {
    fail("a home left its route slot at its retire");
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

/* A roster rank is told of the destroy only by the frame whose begin won the
 * block's round: under PURGE after that frame's retire, under RETAIN after
 * the mark (the home stays installed until its marked word's zero counts,
 * which a step of another thread can reach between two notices), and the
 * winning frame's thread lists the home before its first notice.  The notice
 * is recorded with the messages the wire captured, as its sender builds it,
 * beside the home's round word when it left. */
void arts_send_db_cache_destroy(unsigned int rank, arts_guid_t db_guid,
                                uint64_t home_token) {
  if (!g_teardown) {
    fail("a destroy notice in a scenario that tears no home down");
  }
  struct arts_db_s *home = home_named(db_guid);
#ifdef ARTS_RETENTION_RETAIN
  /* The round, its frame's unit and its retire's, begins before the
   * mark, and the notices leave after the mark, the home still installed
   * until its marked word's zero counts. */
  if (LOCK_PHASE(atomic_load_explicit(
          &home->lock_state, memory_order_relaxed)) != EXCL_PHASE_MARKED) {
    fail("a destroy notice left before the home's mark");
  }
  if (!round_open(home, 2u)) {
    fail("a destroy notice left outside its round, or uncharged");
  }
#else
  if (!(home == g_db2 ? g_retired2 : g_retired)) {
    fail("a destroy notice left before the block's retire");
  }
  if (!round_open(home, 2u)) {
    fail("a destroy notice left outside its round, or uncharged");
  }
#endif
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
#ifdef ARTS_RETENTION_RETAIN
  if (arts_guid_get_rank(db->cache.db_guid) == arts_global_rank_id) {
    /* The home rank's own request: the unit its destroy frame charged. */
    if (home_token != arts_db_token(db)) {
      fail("the home rank's owed unit named another round");
    }
    arts_db_destroy_finish(db);
    return;
  }
#endif
  arts_send_db_cache_destroy_ack(arts_guid_get_rank(db->cache.db_guid),
                                 db->cache.db_guid, home_token, 0u);
}

/* A requester's first-touch cache (rank REQ), or the block's home descriptor
 * (rank HOME) of a block a creator on rank `creator` made.  The control
 * block holds the test's reference, which stands for the install's. */
static void begin(const char *name, arts_guid_t guid, bool home,
                  unsigned int creator) {
  g_scenario = name;
  g_teardown = false;
  g_retired = false;
  g_home = home;
  g_guid = guid;
  g_retire_misses = 0;
  g_left = 0;
  g_takes = 0;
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
  g_sends_before_retire = -1;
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
  g_at_abort = NULL;
  g_self_gones = 0;
  g_owed_answers = 0;
  g_n_covered = 0u;
  g_n_deferred = 0u;
  g_n_remote = 0u;
  g_n_local = 0u;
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
 * drops its own request's count and nothing else, confirming nothing.  The
 * read answer commits whatever the tag shows: it decides from owed in its own
 * step, and with no answer owed (the window between the notice's retire and
 * its decision) it commits as on a live cache, serving its reader and
 * dropping its request's count.  The descriptor ends at the second answer. */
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
  check_wakes(1);
#ifdef ARTS_RETENTION_PURGE
  uint64_t live = CACHE_MAKE(CACHE_ST_REQ, CACHE_ST_GRANT, 1u, 1u);
#else
  uint64_t live = CACHE_MAKE(CACHE_ST_REQ, CACHE_ST_GRANT, 1u, 1u) |
                  CACHE_OWNER_LEASED_MASK;
#endif
  if (atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed) !=
      live) {
    fail("the read answer with no answer owed did not commit as on a live "
         "cache");
  }
  grant(DB_MODE_RW, false);
  if (count_sent(MSG_DB_EXCL_CONFIRM) != 0) {
    fail("a retired descriptor confirmed a migration");
  }
  if (g_deleted != 1) {
    fail("the write answer did not drop its own request's count");
  }
  end_destroyed(1);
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

/* The units the home's round owes; its begin set begun, which no step
 * clears. */
static uint32_t units_now(struct arts_db_s *home) {
  uint32_t due =
      atomic_load_explicit(&home->destroy_round.due, memory_order_relaxed);
  if ((due & ARTS_DB_ROUND_BEGUN) == 0u) {
    fail("the home's round word does not read begun");
  }
  return due & ARTS_DB_ROUND_UNITS;
}

/* The notices sent so far for `home`, from the `first`th on: exactly one per
 * rank of `ranks`, in that order, each naming the block and the home's token
 * and leaving with the round begun and `due[i]` units owed. */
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
    if ((g_sent[i].due & ARTS_DB_ROUND_BEGUN) == 0u ||
        (g_sent[i].due & ARTS_DB_ROUND_UNITS) != due[k]) {
      char m[160];
      snprintf(m, sizeof(m),
               "notice %d left with begun %u and %u units owed, "
               "expected begun and %u",
               k, (g_sent[i].due & ARTS_DB_ROUND_BEGUN) != 0u,
               (unsigned)(g_sent[i].due & ARTS_DB_ROUND_UNITS), due[k]);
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
 * and none is outstanding; each home left its route slot once, at its round's
 * end or by the teardown's take; their list entries read cleared and the
 * thread's prune frees them. */
static void rounds_over(unsigned int homes) {
  if (g_left + g_takes != (int)homes) {
    fail("a home did not leave its route slot once, at its round's end or by "
         "the teardown's take");
  }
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
#ifdef ARTS_RETENTION_RETAIN
  /* Until the marked word's zero counts retire the home, the round
   * also owes the retire's unit, and the install keeps the descriptor. */
  owed += g_retired ? 0u : 1u;
#endif
  if (owed == 0u ? g_deleted != 1
                 : (g_deleted != 0 || units_now(g_db) != owed)) {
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

/* ---- the destroy at a caching rank, and the acquisition census ---- */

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

#endif

#ifdef ARTS_RETENTION_RETAIN
/* ---- a read's PUT never meets a migration: checked at every send ----
 *
 * A counted read is forwarded only in the home's read phase (or from an idle
 * word, which its own count turns into one), and phase RO ends only at r == 0,
 * so no migration starts between a read's forward and its return: its PUT
 * never meets its rank holding the write permission or the bytes.  The unit
 * holds one home word, so it checks the argument's first half there: every
 * read FORWARD a home of the scenario sends, on the wire or to itself, leaves
 * from its word in phase RO or IDLE.  The second half, that a held read whose
 * rank became the owner is answered by the own-read path, which moves no
 * bytes: no read DELIVER is ever addressed to the rank that sends it. */
static void late_put_check(int rank, unsigned int type, const void *msg) {
  if (type == MSG_DB_EXCL_DELIVER) {
    const struct arts_msg_excl_deliver_packet_s *d =
        (const struct arts_msg_excl_deliver_packet_s *)msg;
    if (d->mode == DB_MODE_RO && rank == (int)arts_global_rank_id) {
      fail("late PUT: a read DELIVER addressed to the rank that sends it");
    }
    return;
  }
  if (type != MSG_DB_EXCL_FORWARD || !g_home || arts_global_rank_id != HOME) {
    return;
  }
  const struct arts_msg_excl_forward_packet_s *f =
      (const struct arts_msg_excl_forward_packet_s *)msg;
  if (f->mode != DB_MODE_RO) {
    return;
  }
  struct arts_db_s *home =
      (g_db2 != NULL && g_deleted2 == 0 && f->db_guid == g_db2->cache.db_guid)
          ? g_db2
          : g_db;
  uint32_t ph =
      LOCK_PHASE(atomic_load_explicit(&home->lock_state, memory_order_relaxed));
  if (ph != EXCL_PHASE_RO && ph != EXCL_PHASE_IDLE) {
    char m[128];
    snprintf(m, sizeof(m),
             "late PUT: a read FORWARD left the home from a word in phase %u",
             ph);
    fail(m);
  }
}

/* ---- home scenarios ---- */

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

/* A request from another rank, as the dispatcher hands it to the home:
 * under the pin of its resolution. */
static void late_request(unsigned int rank, arts_db_access_mode_t mode) {
  struct arts_db_excl_request_args_s a = far_request(rank, mode);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_excl_request(g_db, &a);
  arts_shared_release(&pin);
}

static uint64_t home_word(void) {
  return atomic_load_explicit(&g_db->lock_state, memory_order_relaxed);
}

static void check_home(uint64_t want, const char *what) {
  uint64_t s = home_word();
  if (s != want) {
    char m[200];
    snprintf(m, sizeof(m), "%s (home word=%llx, expected %llx)", what,
             (unsigned long long)s, (unsigned long long)want);
    fail(m);
  }
}

/* The home's word marked by its destroy, its counts and owner kept. */
static void check_marked(uint32_t w, uint32_t r, unsigned int owner,
                         const char *what) {
  check_home(LOCK_MAKE(EXCL_PHASE_MARKED, owner, w, r), what);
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
  uint64_t s = home_word();
  if (LOCK_R(s) != 1u || LOCK_W(s) != 0u) {
    fail("the read grant was not counted");
  }
  end(0);
}

/* A write request lifts w and forwards the migration; the CONFIRM takes w back
 * under a count of its own, taken before its CAS and dropped after its
 * actions: neither leaves a count behind. */
static void write_confirmed(void) {
  begin("a write request and its CONFIRM leave no count behind", GUID_SIZED,
        true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  const struct arts_msg_excl_forward_packet_s *f = forward(0);
  if (f->mode != DB_MODE_RW || f->target != REQ || f->token != a.token ||
      f->home_token != arts_db_token(g_db) ||
      g_sent[sent_at(MSG_DB_EXCL_FORWARD, 0)].rank != (int)OTHER) {
    fail("the migrate FORWARD did not go to the owner with the two tokens");
  }
  check_home(LOCK_MAKE(EXCL_PHASE_RW, OTHER, 1u, 0u),
             "the write request did not open the write phase");
  confirm_from(REQ);
  check_home(LOCK_MAKE(EXCL_PHASE_IDLE, REQ, 0u, 0u),
             "the CONFIRM did not end the write phase with REQ the owner");
  end(0);
}

/* The CONFIRM of the first migration forwards the next to the new owner. */
static void write_chain(void) {
  begin("two migrations in a row, the second forwarded to the first's owner",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s b = far_request(OTHER, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  arts_handler_db_excl_request(g_db, &b);
  confirm_from(REQ);
  const struct arts_msg_excl_forward_packet_s *f = forward(1);
  if (f->target != OTHER || f->token != b.token ||
      f->home_token != arts_db_token(g_db) ||
      g_sent[sent_at(MSG_DB_EXCL_FORWARD, 1)].rank != (int)REQ) {
    fail("the chained FORWARD did not go to the new owner with the two "
         "tokens");
  }
  confirm_from(OTHER);
  check_home(LOCK_MAKE(EXCL_PHASE_IDLE, OTHER, 0u, 0u),
             "the chain's last CONFIRM did not end the write phase");
  end(0);
}

/* The home is the resident owner without the write permission; its own
 * write request migrates to itself inline: the write axis closes in the
 * self-grant, and the CONFIRM it sends itself takes w back. */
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
  if (LOCK_W(home_word()) != 0u ||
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
 * count, the request self-send's copy and the FORWARD self-send's copy hold
 * the descriptor: the home holds no count of its own for w.  The CONFIRM the
 * self-grant sends itself returns w to zero under a count it takes and drops,
 * and the self-grant drops the write request's, which leaves the self-sent
 * request's own: the deleter may run only once the request's body has
 * returned.  The poison check then forbids any touch after it, the acquire's
 * after its send included, which is stricter than the walk's pin requires. */
static void self_migration_destroyed(void) {
  begin("home's own write request granted by itself, every outside "
        "reference dropped at the wake",
        GUID_SIZED, true, HOME);
  atomic_store_explicit(&g_db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  g_wake_destroys = true;
  g_wake_refs = 4;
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

/* A FORWARD reaching an owner whose cache is gone.  A migration was forwarded
 * for a write request pending at the destroy: it ends the run at its miss.  A
 * read forwarded before the destroy reached an owner the destroy's notice
 * retired since: the read's count at the home goes back by the FORWARD's
 * home token and the reader is answered GONE, from the FORWARD's own fields,
 * and the run goes on. */
static arts_db_access_mode_t g_forward_mode;
static void forward_arrives(void) {
  struct arts_msg_excl_forward_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = GUID_SIZED;
  p.mode = g_forward_mode;
  p.target = REQ;
  p.token = FAR_TOKEN;
  p.home_token = HOME_TOKEN;
  arts_handler_db_excl_forward(&p);
}
static void migration_forward_misses(void) {
  begin("a migration FORWARD that finds no block ends the run", GUID_SIZED,
        false, HOME);
  arts_global_rank_id = OTHER;
  g_forward_mode = DB_MODE_RW;
  g_miss_guid = GUID_SIZED;
  g_miss_what = "MSG_DB_EXCL_FORWARD";
  g_miss_copies = 0;
  expect_abort(forward_arrives, "a migration FORWARD that found no block did "
                                "not end the run at its miss");
  end(0);
}
static void read_forward_misses(void) {
  begin("a read FORWARD at a retired owner returns the read's count and "
        "answers its reader GONE",
        GUID_SIZED, false, HOME);
  arts_global_rank_id = OTHER;
  g_forward_mode = DB_MODE_RO;
  forward_arrives();
  arts_global_rank_id = REQ;
  if (g_nsent != 2 || count_sent(MSG_DB_EXCL_RORET) != 1 ||
      count_sent(MSG_DB_GONE) != 1) {
    fail("the missed read FORWARD did not send one return and one GONE");
  }
  const struct arts_msg_excl_roret_packet_s *ret =
      (const struct arts_msg_excl_roret_packet_s *)sent(MSG_DB_EXCL_RORET, 0);
  const struct arts_msg_gone_packet_s *gone =
      (const struct arts_msg_gone_packet_s *)sent(MSG_DB_GONE, 0);
  if (g_sent[sent_at(MSG_DB_EXCL_RORET, 0)].rank != (int)HOME ||
      ret->db_guid != GUID_SIZED || ret->home_token != HOME_TOKEN) {
    fail("the return did not go to the home by the FORWARD's home token");
  }
  if (g_sent[sent_at(MSG_DB_GONE, 0)].rank != (int)REQ ||
      gone->db_guid != GUID_SIZED || gone->token != FAR_TOKEN) {
    fail("GONE did not go to the reader with its request's token");
  }
  end(0);
}

/* The teardown sweep of a home with a write request unconfirmed finds no
 * count of the home's own: nothing counts w on the descriptor. */
static void sweep_home(void) {
  begin("the teardown sweep finds no home count for an unconfirmed write "
        "request",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* ---- the requester's two axes ---- */

#define ST_I CACHE_ST_IDLE
#define ST_Q CACHE_ST_REQ
#define ST_G CACHE_ST_GRANT
#define ST_GP CACHE_ST_GRANT_PURGE
#define OWNED(own, rws, ros, wc, rc)                                           \
  CACHE_MAKE_FULL(own, rws, ros, ARTS_EXCL_NO_TARGET, wc, rc)
#define LEASED CACHE_OWNER_LEASED_MASK
/* The cache word with the destroy's answer owed (bit 43, stated here). */
#define OWED_AT ((uint64_t)1 << 43)

static void check_cache(uint64_t want, const char *what) {
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  if (w != want) {
    char m[200];
    snprintf(m, sizeof(m), "%s (word=%llx, expected %llx)", what,
             (unsigned long long)w, (unsigned long long)want);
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

/* The home forwards this rank, the owner, a migration to `target`, or a read
 * of `target`'s, through the wire entry. */
static void forward_to_owner(arts_db_access_mode_t mode, unsigned int target) {
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = mode;
  f.target = target;
  f.token = FAR_TOKEN + target;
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
      p->db_guid != g_guid || p->home_token != token) {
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

/* Two readers park on the read request, the write request leaves beside
 * it, and a RECALL overtakes the read request's answer.  The migration's
 * DELIVER makes this rank the owner and wakes the writer and then both
 * readers, holders under the owner bit, every one counted before the first
 * wake and all before the CONFIRM leaves; the request stays out, covered, its
 * early token kept.  A reader that arrives at the owner is a local hit; the
 * writer's release keeps the sticky grant; the home forwards the read request
 * to this rank, the owner, which answers it in place: nobody resumes,
 * no count moves, the RO_RETURN goes back by the home's token and the early
 * token is cleared; a RECALL after it finds the read axis idle.  The census
 * counts the three the DELIVER served as remote, the later reader as a local
 * hit. */
static void covered_at_migration(void) {
  begin("a migration serves the readers parked on the read request; the owner "
        "answers its own request in place",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2 ||
      request_of(DB_MODE_RO)->pad != 0u || request_of(DB_MODE_RW)->pad != 0u) {
    fail("each axis did not send its own request, its pad written 0");
  }
  recall();
  check_cache(OWNED(0, ST_Q, ST_Q, 1u, 2u) | LEASED,
              "the recall did not leave its token on the read request");
  int before = g_nsent;
  grant(DB_MODE_RW, false);
  check_wakes(3);
  if (g_woke[0] != &g_edts[1]->edt) {
    fail("the migration did not wake its writer first");
  }
  for (int i = 0; i < 3; i++) {
    if (g_woke_word[i] != (OWNED(1, ST_G, ST_Q, 1u, 2u) | LEASED)) {
      fail("a waiter woke before every holder was counted under the owner "
           "bit, or the read count left the word");
    }
    if (g_woke_sent[i] != before) {
      fail("a waiter woke after the CONFIRM left");
    }
  }
  check_confirm();
  check_covered(1u, "the migration's DELIVER was not counted as a cover");
  check_census(3u, 0u, "the migration's serves were not counted remote");
  check_cache(OWNED(1, ST_G, ST_Q, 1u, 2u) | LEASED,
              "the migration did not keep the covered readers counted");
  acquire(DB_MODE_RO); /* a local hit at the owner */
  check_wakes(4);
  check_census(3u, 1u, "the reader at the owner was not a local hit");
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 3u) | LEASED,
              "the writer's release moved the read axis");
  forward_own_read();
  check_wakes(4);
  if (count_sent(MSG_DB_EXCL_RORET) != 1 ||
      count_sent(MSG_DB_EXCL_DELIVER) != 0) {
    fail("the answer did not return the home's count alone");
  }
  check_roret(0, HOME_TOKEN,
              "the owner's answer did not return by its FORWARD's home token");
  check_cache(OWNED(1, ST_G, ST_I, 0u, 3u),
              "the owner's answer moved a count, or left the request or its "
              "early token");
  recall();
  if (count_sent(MSG_DB_EXCL_RORET) != 1) {
    fail("a recall after the answer returned the count again");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_ro(&g_db->cache);
  check_cache(OWNED(1, ST_G, ST_I, 0u, 0u),
              "the readers' releases left the word");
  end(4);
}

/* The owner's answer to its own read request decides from owed
 * in its own step, reading no tag: on a cache retired with no answer owed
 * (the window between a notice's retire and its decision) it commits as on a
 * live one, sends the return and drops the request's count. */
static void own_read_on_retired(void) {
  begin("the owner's answer to its own read request on a retired cache "
        "commits as on a live one",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 0u),
              "setup: the covered request is not out at the owner");
  retire();
  drop_ref_expect_held();
  forward_own_read();
  if (count_sent(MSG_DB_EXCL_RORET) != 1) {
    fail("the answer on a retired cache did not return the home's count");
  }
  if (g_deleted != 1) {
    fail("the answer on a retired cache kept the request's count");
  }
  check_wakes(2);
  finish();
}

/* The home rank's own requests run inline: the write request migrates the
 * block here from OTHER, and the read request waits behind that write phase.
 * The DELIVER's frame wakes the writer and the covered reader, sends the
 * CONFIRM inline, whose flip forwards the held read request to this rank, the
 * owner, and the answer and its RO_RETURN run inline too. */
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
  check_cache(OWNED(1, ST_G, ST_I, 1u, 1u),
              "the inline answer did not close the covered request");
  if (home_word() != LOCK_MAKE(EXCL_PHASE_IDLE, HOME, 0u, 0u)) {
    fail("the home did not take the CONFIRM and the RO_RETURN");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  end(2);
}

/* The write permission covered the parked reader; a FORWARD of the next
 * migration arrives while the writer and the covered reader hold.  The ship
 * waits for both, the covered reader as for the writer; the bytes leave at
 * the last release with the read request still out, and a reader after that
 * joins it, opening none, and the read DELIVER serves it. */
static void covered_hold_the_bytes(void) {
  begin("a migration away waits for the covered readers; a reader after it "
        "joins the covered request",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  check_wakes(2);
  forward_to_owner(DB_MODE_RW, OTHER);
  arts_db_release_rw(&g_db->cache, NULL);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 0) {
    fail("the bytes left under a covered reader");
  }
  check_cache(CACHE_MAKE_FULL(1u, ST_G, ST_Q, OTHER, 0u, 1u),
              "the migration is not pending behind the covered reader");
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 1 ||
      g_sent[sent_at(MSG_DB_EXCL_DELIVER, 0)].rank != (int)OTHER) {
    fail("the covered reader's release did not ship the bytes");
  }
  check_cache(OWNED(0, ST_I, ST_Q, 0u, 0u),
              "the ship did not leave the covered request out");
  acquire(DB_MODE_RO); /* joins the covered request */
  if (count_sent(MSG_DB_EXCL_REQUEST) != 2) {
    fail("a reader after the ship opened a second read request");
  }
  check_wakes(2);
  grant(DB_MODE_RO, false);
  check_wakes(3);
  check_cache(OWNED(0, ST_I, ST_G, 0u, 1u) | LEASED,
              "the read grant did not serve the reader that joined");
  arts_db_release_ro(&g_db->cache);
  end(3);
}

/* The covered reader is counted as a holder before the migration's writer
 * wakes: the writer runs and releases inside its wake and the next migration
 * is forwarded there, before the DELIVER's frame drains the reader; the ship
 * waits for that reader, which then wakes, releases and lets the bytes go. */
static void writer_wake_releases(void) {
  arts_db_release_rw(&g_db->cache, NULL);
  forward_to_owner(DB_MODE_RW, OTHER);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 0) {
    fail("the bytes left before the covered reader was served");
  }
  check_cache(CACHE_MAKE_FULL(1u, ST_G, ST_Q, OTHER, 0u, 1u),
              "the covered reader was not a holder before the writer woke");
}
static void covered_before_the_wake(void) {
  begin("the covered readers hold the bytes before the migration's writer "
        "wakes",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_wake_hook = writer_wake_releases;
  grant(DB_MODE_RW, false);
  check_wakes(2);
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 1) {
    fail("the covered reader's release did not ship the bytes");
  }
  grant(DB_MODE_RO, false);
  check_cache(OWNED(0, ST_I, ST_G, 0u, 0u) | LEASED,
              "the covered request's read grant was not kept");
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
  check_cache(OWNED(1, ST_G, ST_I, 1u, 0u),
              "the writer does not hold the write grant");
  arts_db_release_rw(&g_db->cache, NULL);
  if (delivers_to(READER) != 1) {
    fail("the writer's release did not serve the read pushed back");
  }
  check_serve_tokens();
  check_cache(OWNED(1, ST_I, ST_I, 0u, 0u),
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
    check_cache(OWNED(0, ST_I, ST_GP, 0u, 1u) | LEASED,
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
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u), "the return left its debt");
  end(1);
}

/* A rank whose write permission covered its read request and then shipped the
 * bytes on: the request is still out at a rank that is not the owner, with
 * nobody on it. */
static void cover_and_ship(void) {
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  forward_to_owner(DB_MODE_RW, OTHER);
  check_cache(OWNED(0, ST_I, ST_Q, 0u, 0u),
              "setup: the covered request is not out at a rank that shipped");
}

/* The covered request's read grant finds nobody parked on it.  Unmarked,
 * it is kept: a later reader of this rank is a local hit, and it owes
 * its return.  Marked by the home, or overtaken by a recall, it is returned
 * at once, in the step that closes the request, by the home's token. */
static void grant_finds_nobody(int how) {
  static const char *names[] = {
      "a read grant that finds nobody, unmarked, is kept",
      "a read grant that finds nobody, marked by the home, goes back at once",
      "a read grant that finds nobody, overtaken by a recall, goes back at "
      "once"};
  begin(names[how], GUID_SIZED, false, HOME);
  cover_and_ship();
  if (how == 2) {
    recall();
  }
  deliver(DB_MODE_RO, false, how == 1 ? 1u : 0u);
  check_wakes(2);
  if (how == 0) {
    if (count_sent(MSG_DB_EXCL_RORET) != 0) {
      fail("a kept grant went back");
    }
    check_cache(OWNED(0, ST_I, ST_G, 0u, 0u) | LEASED,
                "the grant that found nobody was not kept with its debt");
    acquire(DB_MODE_RO);
    check_wakes(3);
    check_census(2u, 1u, "a reader under the kept grant was not a local hit");
    arts_db_release_ro(&g_db->cache);
    end(3);
    return;
  }
  if (count_sent(MSG_DB_EXCL_RORET) != 1) {
    fail("the grant that found nobody did not go back once");
  }
  check_roret(0, HOME_TOKEN, "the return did not carry the home's token");
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u),
              "the grant that went back left the request or its debt");
  end(2);
}

/* ---- the destroy at a rank whose read request is out ---- */

/* The covered request at a rank that shipped the bytes on; the block's
 * destroy is legal now.  The test's reference stands for the install's, which
 * the notice's retire drops. */
static void begin_covered(const char *name) {
  begin(name, GUID_SIZED, false, HOME);
  cover_and_ship();
  g_teardown = true;
  g_poison = true;
}

/* The covered request at the owner, which answers it itself. */
static void begin_covered_owner(const char *name) {
  begin(name, GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  arts_db_release_ro(&g_db->cache);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 0u),
              "setup: the covered request is not out at the owner");
  g_teardown = true;
  g_poison = true;
}

static void read_grant_now(void) { grant(DB_MODE_RO, false); }

/* The closers of the read request, as they reach this rank. */
enum closer { BY_GONE, BY_GRANT, BY_OWN };
static const char *const k_closer[] = {"GONE", "a read grant",
                                       "the owner's own answer"};
static void close_by(enum closer c) {
  if (c == BY_GONE) {
    gone_arrives();
  } else if (c == BY_GRANT) {
    read_grant_now();
  } else {
    forward_own_read();
  }
}
static void begin_for(enum closer c, const char *name) {
  if (c == BY_OWN) {
    begin_covered_owner(name);
  } else {
    begin_covered(name);
  }
}

/* The retire, then owed, then the closer.  The notice retires the cache,
 * stores its token and records owed, answering nothing; the request's closer
 * then closes it, admitting nothing, sends the deferred answer with that
 * token and, where it answers a grant or a forward, gives the home's count of
 * the request back by the home's token; its count is the descriptor's last. */
static void notice_then_closer(enum closer c) {
  char name[160];
  snprintf(name, sizeof(name),
           "the notice defers its answer to the covered request; %s sends it",
           k_closer[c]);
  begin_for(c, name);
  int rorets = count_sent(MSG_DB_EXCL_RORET);
  notice_arrives();
  if (!g_retired || g_deleted != 0) {
    fail("the notice did not retire the cache, or the request's count did "
         "not hold it");
  }
  check_answers(0, 0, "the notice answered with its request out");
  uint64_t covered =
      c == BY_OWN ? OWNED(1, ST_G, ST_Q, 0u, 0u) : OWNED(0, ST_I, ST_Q, 0u, 0u);
  check_cache(covered | OWED_AT,
              "the notice did not record the answer owed to the request");
  if (g_word_at_retire != covered) {
    fail("the notice decided before its retire");
  }
  if (g_db->notice_home_token != NOTICE_TOKEN || g_n_deferred != 1u) {
    fail("the notice did not leave its token, or was not counted once");
  }
  close_by(c);
  check_answers(1, 1, "the closer did not send the deferred answer once");
  if (count_sent(MSG_DB_EXCL_RORET) != rorets + (c == BY_GONE ? 0 : 1)) {
    fail("the closer did not give the home's count back exactly when it "
         "answered a grant or a forward");
  }
  if (c != BY_GONE) {
    check_roret(rorets, HOME_TOKEN,
                "the closer's return did not carry the home's token");
  }
  if (g_deleted != 1) {
    fail("the closer did not drop the request's count, the descriptor's last");
  }
  end_destroyed(2);
}

/* The closer first: GONE closes the covered request quietly, a read grant
 * that finds nobody is kept, the owner's answer closes it and gives the
 * home's count back; the notice then finds the read axis idle and answers at
 * once, or cancels the kept grant and says 1. */
static void closer_then_notice(enum closer c) {
  char name[160];
  snprintf(name, sizeof(name),
           "%s closes the covered request first; the notice answers at once",
           k_closer[c]);
  begin_for(c, name);
  close_by(c);
  check_answers(0, 0, "a closer before the notice sent an answer");
  if (g_deleted != 0) {
    fail("the closer dropped more than the request's count");
  }
  notice_arrives();
  check_answers(1, 0, "the notice did not answer at once");
  uint32_t cancelled =
      ((const struct arts_msg_cache_destroy_ack_packet_s *)sent(
           MSG_DB_CACHE_DESTROY_ACK, 0))
          ->cancelled;
  if (cancelled != (c == BY_GRANT ? 1u : 0u)) {
    fail("the notice's answer did not report exactly the kept grant it "
         "cancelled");
  }
  if (g_n_deferred != 0u || g_deleted != 1) {
    fail("the notice deferred, or the retire did not drop the last count");
  }
  end_destroyed(2);
}

#ifdef ARTS_DEBUG_INJECTION
/* The closer runs at a fuzz point of the notice's step, as another progress
 * thread would: at the first, between the token's store and the decision
 * (the retire done, nothing owed yet), or at the second, between the
 * decision that saw the request out and its CAS. */
static enum closer g_window_closer;
static int g_window_at, g_window_seen;
static bool closer_in_notice(void) {
  if (++g_window_seen < g_window_at) {
    return false;
  }
  g_fuzz_hook = NULL;
  if (!g_retired || g_db->notice_home_token != NOTICE_TOKEN ||
      (atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed) &
       OWED_AT) != 0u) {
    fail("the notice's step was entered before the retire, before its token "
         "was stored, or with owed already recorded");
  }
  close_by(g_window_closer);
  return true;
}

/* At the first point the closer commits as on a live cache and the notice
 * then decides on what it left; at the second the notice's CAS fails and its
 * retry decides again: either way it answers at once, or cancels the grant
 * the closer kept. */
static void closer_inside_notice(enum closer c, int at) {
  char name[200];
  snprintf(name, sizeof(name),
           "%s inside the notice's %s window: committed as live; the notice "
           "answers at once",
           k_closer[c], at == 1 ? "retire-to-decision" : "decision-to-CAS");
  begin_for(c, name);
  g_window_closer = c;
  g_window_at = at;
  g_window_seen = 0;
  g_fuzz_hook = closer_in_notice;
  notice_arrives();
  if (g_fuzz_hook != NULL) {
    fail("the notice's window did not open");
  }
  check_answers(1, 0, "the notice did not answer at once after the closer");
  uint32_t cancelled =
      ((const struct arts_msg_cache_destroy_ack_packet_s *)sent(
           MSG_DB_CACHE_DESTROY_ACK, 0))
          ->cancelled;
  if (cancelled != (c == BY_GRANT ? 1u : 0u)) {
    fail("the notice's answer did not report exactly the kept grant");
  }
  if (g_n_deferred != 0u || g_deleted != 1) {
    fail("the notice deferred, or the descriptor did not go");
  }
  end_destroyed(2);
}

/* The notice runs at the closer's own fuzz point, between the closer's
 * decision (no answer owed) and its CAS: the closer's CAS fails and its retry
 * finds owed, closes the request admitting nothing and sends the answer. */
static bool notice_in_closer(void) {
  g_fuzz_hook = NULL;
  notice_arrives();
  check_answers(0, 0, "the notice answered with the request out");
  return true;
}
static void notice_inside_closer(enum closer c) {
  char name[200];
  snprintf(name, sizeof(name),
           "the notice inside %s's decision-to-CAS window: the retry finds "
           "owed and sends the answer",
           k_closer[c]);
  begin_for(c, name);
  g_fuzz_hook = notice_in_closer;
  close_by(c);
  if (g_fuzz_hook != NULL) {
    fail("the closer's window did not open");
  }
  check_answers(1, 1, "the closer's retry did not send the deferred answer");
  if (g_deleted != 1) {
    fail("the closer's retry did not drop the request's count");
  }
  end_destroyed(2);
}

/* A reader arrives between a read grant's decision and its CAS: the CAS fails
 * and the retry serves the reader, whether the grant first decided to keep
 * itself or, marked, to go back. */
static bool reader_in_grant(void) {
  g_fuzz_hook = NULL;
  acquire(DB_MODE_RO);
  return true;
}
static void reader_inside_grant(bool marked) {
  begin(marked ? "a reader inside a marked read grant's decision-to-CAS window "
                 "is served by its retry"
               : "a reader inside a read grant's decision-to-CAS window is "
                 "served by its retry",
        GUID_SIZED, false, HOME);
  cover_and_ship();
  g_fuzz_hook = reader_in_grant;
  deliver(DB_MODE_RO, false, marked ? 1u : 0u);
  if (g_fuzz_hook != NULL) {
    fail("the read grant's window did not open");
  }
  check_wakes(3);
  check_cache(OWNED(0, ST_I, marked ? ST_GP : ST_G, 0u, 1u) | LEASED,
              "the retry did not serve the reader under the grant");
  if (count_sent(MSG_DB_EXCL_RORET) != 0 ||
      count_sent(MSG_DB_EXCL_REQUEST) != 2) {
    fail("the grant went back under its reader, or the reader opened a "
         "request");
  }
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_RORET) != (marked ? 1 : 0)) {
    fail("the reader's zero edge did not settle the grant by its mark");
  }
  end(3);
}

/* A reader opens the read request between a migration's decision and its
 * CAS: the retry covers it, a holder under the owner bit. */
static void reader_inside_migration(void) {
  begin("a reader inside a migration's decision-to-CAS window is covered by "
        "its retry",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RW);
  g_fuzz_hook = reader_in_grant;
  grant(DB_MODE_RW, false);
  if (g_fuzz_hook != NULL) {
    fail("the migration's window did not open");
  }
  check_wakes(2);
  check_covered(1u, "the retry did not cover the reader");
  check_cache(OWNED(1, ST_G, ST_Q, 1u, 1u),
              "the retry did not count the reader a holder");
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  forward_own_read();
  end(2);
}

/* A local reader arrives at the owner between its own answer's decision and
 * its CAS: the retry closes the request and keeps the reader's count. */
static bool reader_in_own_hook(void) {
  g_fuzz_hook = NULL;
  acquire(DB_MODE_RO);
  return true;
}
static void reader_inside_own_answer(void) {
  begin_covered_owner("a reader inside the owner's own answer's "
                      "decision-to-CAS window keeps its count");
  g_teardown = false;
  g_poison = false;
  g_fuzz_hook = reader_in_own_hook;
  forward_own_read();
  if (g_fuzz_hook != NULL) {
    fail("the own answer's window did not open");
  }
  check_wakes(3);
  check_cache(OWNED(1, ST_G, ST_I, 0u, 1u),
              "the retry dropped the local reader's count or left the "
              "request");
  arts_db_release_ro(&g_db->cache);
  end(3);
}
#endif

/* GONE with a reader parked on the request: the reader waits for a block
 * that no longer exists, so the run ends naming the block, whether the
 * destroy's answer is owed or not.  At the owner the read count is holders,
 * none parked: GONE closes the covered request quietly. */
static char g_parked_line[160];
static void gone_with_reader(void) { gone_arrives(); }
static void gone_with_reader_parked(bool owed) {
  begin(owed ? "GONE with a reader parked ends the run, the answer owed"
             : "GONE with a reader parked ends the run",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  if (owed) {
    g_teardown = true;
    notice_arrives();
    check_cache(OWNED(0, ST_I, ST_Q, 0u, 1u) | OWED_AT,
                "the notice did not record owed with the reader parked");
  }
  (void)snprintf(g_parked_line, sizeof(g_parked_line),
                 "data block %lu: a read request found no block, with readers "
                 "parked on it on rank %u",
                 (unsigned long)GUID_SIZED, REQ);
  expect_fatal_line(gone_with_reader, g_parked_line,
                    "GONE with a reader parked did not end the run");
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  arts_shared_release(&pin);
  if (owed) {
    if (g_deleted != 1) {
      fail("the sweep did not drop the request's count");
    }
    finish();
    return;
  }
  end(0);
}
static void gone_at_owner_with_holders(void) {
  begin("GONE at the owner, its covered readers holding, closes quietly",
        GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_rw(&g_db->cache, NULL);
  gone_arrives();
  check_cache(OWNED(1, ST_G, ST_I, 0u, 1u),
              "GONE at the owner did not close the request, its reader "
              "holding");
  arts_db_release_ro(&g_db->cache);
  end(2);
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
  uint32_t c = 0u;
  (void)arts_excl_notice_step(g_db, NOTICE_TOKEN, &c);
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

/* The destroy's notice at this rank, its body on the descriptor the
 * dispatcher's lookup pinned (`*pin`, which the caller releases).  Returns the
 * answer's cancelled count, after checking that the notice retired the cache
 * and was answered once, to the home, echoing it. */
static uint32_t notice_here(arts_shared_ptr_t *pin) {
  struct arts_db_cache_destroy_args_s a = {.db_guid = g_db->cache.db_guid,
                                           .home_token = NOTICE_TOKEN,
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
      p->home_token != NOTICE_TOKEN || p->pad != 0u) {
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

/* The notice retires the cache, then cancels a resting grant
 * and says 1; a recall that trails it misses and sends nothing. */
static void notice_cancels_resting(void) {
  begin("the notice retires, then cancels a resting read grant and says 1; a "
        "later recall misses",
        GUID_SIZED, false, HOME);
  g_teardown = true;
  acquire(DB_MODE_RO);
  deliver(DB_MODE_RO, false, 0u);
  arts_db_release_ro(&g_db->cache);
  arts_shared_ptr_t pin;
  if (notice_here(&pin) != 1u) {
    fail("the answer did not report the cancelled grant");
  }
  if (g_word_at_retire != (OWNED(0, ST_I, ST_G, 0u, 0u) | LEASED)) {
    fail("the cancel preceded the retire");
  }
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u), "the cancel left the grant");
  recall();
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("a cancelled read grant was returned");
  }
  end_notice(&pin, 1);
}

/* The notice retires, then cancels a marked grant whose reader still holds
 * it, keeping the reader's count, and says 1; the reader's release then sends
 * nothing. */
static void notice_cancels_marked_live(void) {
  begin("the notice retires, then cancels a marked read grant its reader "
        "holds and says 1; the release sends nothing",
        GUID_SIZED, false, HOME);
  g_teardown = true;
  acquire(DB_MODE_RO);
  deliver(DB_MODE_RO, false, 1u);
  arts_shared_ptr_t pin;
  if (notice_here(&pin) != 1u) {
    fail("the answer did not report the cancelled grant");
  }
  if (g_word_at_retire != (OWNED(0, ST_I, ST_GP, 0u, 1u) | LEASED)) {
    fail("the cancel preceded the retire");
  }
  check_cache(OWNED(0, ST_I, ST_I, 0u, 1u),
              "the cancel moved the reader count");
  arts_db_release_ro(&g_db->cache);
  if (count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("a release after the cancel returned the grant");
  }
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u),
              "the release after the cancel left the word");
  end_notice(&pin, 1);
}

/* With no read grant held and no read request out, the notice moves nothing
 * and says 0 at once: an idle cache, and a grant a recall's return closed
 * before the notice. */
static void notice_finds_no_grant(int how) {
  static const char *names[] = {
      "the notice leaves an idle cache and says 0",
      "the notice finds a grant a recall returned first and says 0"};
  begin(names[how], GUID_SIZED, false, HOME);
  g_teardown = true;
  if (how == 1) {
    acquire(DB_MODE_RO);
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
  end_notice(&pin, how == 1 ? 1 : 0);
}

/* The notice's own step: at an owner whose serve holds reads on ro_serve (a
 * read forwarded to it, its gate closed by a live writer), the notice answers
 * (or defers, its own request out) first, and then answers each read there
 * GONE, from the node's fields, and gives its count at the home back by the
 * node's home token. */
static void notice_serves_ro_serve(bool owed) {
  begin(owed ? "the notice at an owner, its own request out, answers the reads "
               "on ro_serve GONE after its step"
             : "the notice at an owner answers, then answers the reads on "
               "ro_serve GONE",
        GUID_SIZED, false, HOME);
  if (owed) {
    acquire(DB_MODE_RO);
    acquire(DB_MODE_RW);
    grant(DB_MODE_RW, false);
    arts_db_release_ro(&g_db->cache);
    check_cache(OWNED(1, ST_G, ST_Q, 1u, 0u),
                "setup: the covered request is not out under a live writer");
  } else {
    atomic_store_explicit(&g_db->cache.cache_state,
                          OWNED(1, ST_G, ST_I, 1u, 0u), memory_order_relaxed);
  }
  forward_to_owner(DB_MODE_RO, READER);
  if (count_sent(MSG_DB_EXCL_DELIVER) != 0) {
    fail("a read was served under a live writer");
  }
  g_teardown = true;
  g_poison = true;
  int before = g_nsent;
  notice_arrives();
  int ack = -1, gone = -1, ret = -1;
  for (int i = before; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_CACHE_DESTROY_ACK && ack < 0) {
      ack = i;
    } else if (g_sent[i].type == MSG_DB_GONE && gone < 0) {
      gone = i;
    } else if (g_sent[i].type == MSG_DB_EXCL_RORET && ret < 0) {
      ret = i;
    }
  }
  if (gone < 0 || ret < 0 || g_nsent != before + (owed ? 2 : 3)) {
    fail("the notice did not answer the read on ro_serve GONE with its "
         "return, once");
  }
  if (!owed && (ack < 0 || ack > gone || ack > ret)) {
    fail("the notice's own answer did not precede the ro_serve answers");
  }
  if (owed && ack >= 0) {
    fail("the notice answered with its own request out");
  }
  const struct arts_msg_gone_packet_s *g =
      (const struct arts_msg_gone_packet_s *)g_sent[gone].buf;
  const struct arts_msg_excl_roret_packet_s *r =
      (const struct arts_msg_excl_roret_packet_s *)g_sent[ret].buf;
  if (g_sent[gone].rank != (int)READER || g->token != FAR_TOKEN + READER ||
      g->db_guid != GUID_SIZED || g_sent[ret].rank != (int)HOME ||
      r->home_token != HOME_TOKEN) {
    fail("the ro_serve answers did not echo the node's fields");
  }
  if (owed) {
    arts_db_release_rw(&g_db->cache, NULL);
    forward_own_read(); /* the request's closer: the deferred answer */
    check_answers(1, 1, "the own answer did not send the deferred answer");
  }
  /* the descriptor is gone: its allocations and the node with it */
  if (g_deleted != 1 || g_live_allocs != g_allocs_at_begin) {
    fail("a read was left on ro_serve, its node not freed");
  }
  if (owed) {
    end_destroyed(2);
    return;
  }
  /* the writer's count stands for one the notice found live: the retire
   * took the descriptor's last count */
  end_destroyed(0);
}

/* Ruling 5: every transition of the cache word but the notice's and the read
 * request's closers moves only its own fields, so owed survives it.  An owner
 * whose covered request is out is notified (owed recorded), and then, by a
 * FORWARD whose lookup took the descriptor before the notice's retire or a
 * recall, it self-grants, installs a migration's target, ships, demotes for a
 * serve, or takes a recall's early token; the request's GONE then finds owed
 * and sends the answer. */
static void field_wise_forward(arts_db_access_mode_t mode,
                               unsigned int target) {
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = mode;
  f.target = target;
  f.token = FAR_TOKEN + target;
  f.home_token = HOME_TOKEN;
  excl_forward_on(g_db, &f);
}
#ifdef ARTS_DEBUG_INJECTION
/* The serve's two windows, as another thread fills them.  Before its drain
 * (the ensure): a second serve takes the batch, this rank's writer W is
 * granted by its own forward and runs, and D's read is forwarded and parked
 * behind it.  Between the drain, which takes D, and the re-judge: W releases,
 * its probe finding nothing on ro_serve, and then either the notice records
 * owed (the re-judge finds the write grant resting and demotes again) or a
 * second writer goes live (the re-judge finds the gate closed). */
static bool g_window_writer;
static void serve_window_pre_drain(void);
static bool serve_window_after_drain(void) {
  g_fuzz_hook = NULL;
  arts_db_release_rw(&g_db->cache, NULL); /* W */
  if (delivers_to(READER) != 0) {
    fail("W's release served D, which the stalled serve holds");
  }
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  if (CACHE_RW_ST(w) != ST_G || CACHE_RW_CNT(w) != 0u) {
    fail("W's release did not leave the write grant resting");
  }
  if (g_window_writer) {
    acquire(DB_MODE_RW); /* W2: a local hit under the resting grant */
  } else {
    notice_arrives();
    check_cache(OWNED(1, ST_G, ST_Q, 0u, 0u) | OWED_AT,
                "the notice did not record owed");
  }
  return true;
}
static void serve_window_pre_drain(void) {
  owner_serve_readers(&g_db->cache); /* the second serve takes C */
  if (delivers_to(OTHER) != 1) {
    fail("the second serve did not serve C");
  }
  acquire(DB_MODE_RW); /* W */
  const struct arts_msg_excl_request_packet_s *r = request_of(DB_MODE_RW);
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = r->db_guid;
  f.mode = DB_MODE_RW;
  f.target = REQ;
  f.token = r->token;
  f.home_token = HOME_TOKEN;
  excl_forward_on(g_db, &f);
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_relaxed);
  if (CACHE_OWNER(w) != 1u || CACHE_RW_ST(w) != ST_G || CACHE_RW_CNT(w) != 1u) {
    fail("W does not hold the write grant");
  }
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = DB_MODE_RO;
  f.target = READER;
  f.token = FAR_TOKEN + READER;
  f.home_token = HOME_TOKEN;
  f.tag = 1u;
  excl_forward_on(g_db, &f); /* D */
  if (delivers_to(READER) != 0) {
    fail("D was served under a live writer");
  }
  g_fuzz_hook = serve_window_after_drain;
}
/* C's forward runs the serve whose windows the hooks fill. */
static void serve_through_windows(void) {
  g_ensure_hook = serve_window_pre_drain;
  struct arts_msg_excl_forward_packet_s f;
  memset(&f, 0, sizeof(f));
  f.header.rank = HOME;
  f.db_guid = g_db->cache.db_guid;
  f.mode = DB_MODE_RO;
  f.target = OTHER;
  f.token = FAR_TOKEN + OTHER;
  f.home_token = HOME_TOKEN;
  excl_forward_on(g_db, &f); /* C */
  if (g_ensure_hook != NULL || g_fuzz_hook != NULL) {
    fail("the serve passed no hold point between its drain and its "
         "re-judge");
  }
}

/* A writer that goes live between the serve's drain and its re-judge closes
 * the gate: the batch goes back, and that writer's release serves it. */
static void serve_gate_closes_after_drain(void) {
  begin("a writer live after the serve's drain closes its gate: the batch "
        "goes back to that writer's release",
        GUID_SIZED, false, HOME);
  atomic_store_explicit(&g_db->cache.cache_state, OWNED(1, ST_G, ST_I, 0u, 0u),
                        memory_order_relaxed);
  g_window_writer = true;
  serve_through_windows();
  g_window_writer = false;
  if (delivers_to(READER) != 0) {
    fail("a read copy left while a writer of this rank was live");
  }
  check_cache(OWNED(1, ST_G, ST_I, 1u, 0u),
              "the second writer does not hold the write grant");
  arts_db_release_rw(&g_db->cache, NULL); /* W2 */
  if (delivers_to(READER) != 1) {
    fail("the second writer's release did not serve the read pushed back");
  }
  check_serve_tokens();
  check_cache(OWNED(1, ST_I, ST_I, 0u, 0u),
              "the serve did not relinquish the write grant");
  end(2);
}
#endif

static void owed_rides(int site) {
  static const char *names[] = {"owed survives the self-grant",
                                "owed survives a migration's target "
                                "install",
                                "owed survives the ship",
                                "owed survives the serve's demote",
                                "owed survives a recall's early token",
                                "owed survives the serve's second demote"};
  begin(names[site], GUID_SIZED, false, HOME);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  uint64_t start = OWNED(1, ST_G, ST_Q, 0u, 0u);
#ifdef ARTS_DEBUG_INJECTION
  if (site == 5) {
    /* the notice comes at the serve's hold point between its drain and its
     * re-judge, after the rank's writer released */
    g_teardown = true;
    g_poison = true;
    serve_through_windows();
    if (delivers_to(OTHER) != 1 || delivers_to(READER) != 1) {
      fail("the serves did not deliver C and D once each");
    }
    check_cache(OWNED(1, ST_I, ST_Q, 0u, 0u) | OWED_AT,
                "the transition did not keep owed");
    gone_arrives();
    check_answers(1, 1, "GONE did not send the answer the notice deferred");
    end_destroyed(3);
    return;
  }
#endif
  if (site == 0) {
    /* a resident rank without the permission asks for it: its writer parks
     * on its write request */
    atomic_store_explicit(&g_db->cache.cache_state,
                          OWNED(1, ST_I, ST_Q, 0u, 0u), memory_order_relaxed);
    acquire(DB_MODE_RW);
    start = OWNED(1, ST_Q, ST_Q, 1u, 0u);
  } else if (site == 1) {
    start = OWNED(1, ST_G, ST_Q, 0u, 1u); /* a covered reader holds */
  } else if (site == 4) {
    start = OWNED(0, ST_I, ST_Q, 0u, 0u); /* not the owner */
  }
  atomic_store_explicit(&g_db->cache.cache_state, start, memory_order_relaxed);
  g_teardown = true;
  g_poison = true;
  notice_arrives();
  check_cache(start | OWED_AT, "setup: the notice did not record owed");
  uint64_t want;
  if (site == 0) {
    field_wise_forward(DB_MODE_RW, REQ);
    want = OWNED(1, ST_G, ST_Q, 1u, 0u);
  } else if (site == 1) {
    field_wise_forward(DB_MODE_RW, OTHER);
    want = CACHE_MAKE_FULL(1u, ST_G, ST_Q, OTHER, 0u, 1u);
  } else if (site == 2) {
    field_wise_forward(DB_MODE_RW, OTHER);
    want = OWNED(0, ST_I, ST_Q, 0u, 0u);
  } else if (site == 3) {
    field_wise_forward(DB_MODE_RO, READER);
    want = OWNED(1, ST_I, ST_Q, 0u, 0u);
  } else {
    excl_recall_on(g_db);
    want = OWNED(0, ST_I, ST_Q, 0u, 0u) | LEASED;
  }
  check_cache(want | OWED_AT, "the transition did not keep owed");
  if (site == 0) {
    arts_db_release_rw(&g_db->cache, NULL);
  } else if (site == 1) {
    arts_db_release_ro(&g_db->cache); /* the reader's release ships */
    check_cache(OWNED(0, ST_I, ST_Q, 0u, 0u) | OWED_AT,
                "the ship after the install did not keep owed");
  }
  gone_arrives();
  check_answers(1, 1, "GONE did not send the answer the notice deferred");
  end_destroyed(site == 0 ? 3 : 2);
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
  uint64_t s = home_word();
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

#ifdef ARTS_DEBUG_INJECTION
/* A serve-all frame that drains a read held in the write phase.  The frame
 * is read request A's own serve in the read phase, stalled at its fuzz point
 * before its drain: meanwhile B's request serves A's read and its own, both
 * return, the next writer's migration opens the write phase and C's read is
 * held there.  A's frame then drains C's node and loads the write phase; at
 * its fuzz point before the push-back, the destroy runs or nothing does. */
static int g_pb_step;
static bool g_pb_destroy;
static bool pb_window(void) {
  g_pb_step++;
  if (g_pb_step == 1) {
    return false; /* A's point before its push */
  }
  if (g_pb_step == 2) {
    g_fuzz_hook = NULL;
    struct arts_db_excl_request_args_s b = far_request(READER, DB_MODE_RO);
    arts_handler_db_excl_request(g_db, &b);
    roret_from(REQ, arts_db_token(g_db));
    roret_from(READER, arts_db_token(g_db));
    struct arts_db_excl_request_args_s w = far_request(OTHER, DB_MODE_RW);
    arts_handler_db_excl_request(g_db, &w);
    struct arts_db_excl_request_args_s c = far_request(REQ, DB_MODE_RO);
    arts_handler_db_excl_request(g_db, &c);
    check_home(LOCK_MAKE(EXCL_PHASE_RW, OTHER, 1u, 1u),
               "setup: C's read is not held behind the write phase");
    g_fuzz_hook = pb_window;
    return false;
  }
  g_fuzz_hook = NULL;
  if (!arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the stalled frame did not drain the held read");
  }
  if (g_pb_destroy) {
    destroy_arrives();
    check_marked(1u, 1u, OTHER, "the destroy did not mark the held read");
    if (count_sent(MSG_DB_GONE) != 0) {
      fail("the marking frame answered a read it did not drain");
    }
  }
  return true;
}
static void pb_run(bool destroy) {
  g_pb_step = 0;
  g_pb_destroy = destroy;
  g_fuzz_hook = pb_window;
  late_request(REQ, DB_MODE_RO); /* A */
  if (g_fuzz_hook != NULL || g_pb_step != 3) {
    fail("the serve's push-back window did not open");
  }
  /* A's and B's serves, W's migration: the held read was not forwarded */
  if (count_sent(MSG_DB_EXCL_FORWARD) != 3) {
    fail("a read held in the write phase was forwarded");
  }
}

/* Nothing in the window: the frame pushes the read back and its re-load,
 * seeing the write phase, leaves it held; the CONFIRM's flip serves it. */
static void serve_meets_write_phase(void) {
  begin("a serve that drains a read held in the write phase pushes it back "
        "and forwards nothing",
        GUID_SIZED, true, OTHER);
  pb_run(false);
  check_home(LOCK_MAKE(EXCL_PHASE_RW, OTHER, 1u, 1u),
             "the held read is not counted behind the write phase");
  if (arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the pushed-back read is not on ro_waiters");
  }
  confirm_from(OTHER); /* the flip serves it */
  const struct arts_msg_excl_forward_packet_s *f = forward(3);
  if (f->mode != DB_MODE_RO || f->target != REQ) {
    fail("the flip did not serve the read pushed back");
  }
  roret_from(REQ, arts_db_token(g_db));
  end(0);
}
#endif

#ifdef ARTS_DEBUG_INJECTION
/* The serve-all stamps the batch it forwards from a fresh load after its
 * drain, never from the word its own frame committed.  REQ's read request
 * commits its count in the read phase with no writer counted and stalls at
 * its fuzz point before its push; meanwhile a write request lifts w,
 * recalling REQ's grant, and READER's read request, counted in the same read
 * phase, is served by its own frame, stamped.  REQ's frame then pushes,
 * drains its own node and forwards it stamped too: stamped from its
 * committing word (w == 0) the grant would rest unmarked at a rank the recall
 * already reached, with the writer waiting for r == 0. */
static bool writer_lifts_under_read(void) {
  g_fuzz_hook = NULL;
  late_request(HOME, DB_MODE_RW);
  late_request(READER, DB_MODE_RO);
  return true;
}
static void stamp_from_fresh_load(void) {
  begin("the serve-all stamps its batch from a fresh load after its drain",
        GUID_SIZED, true, OTHER);
  g_fuzz_hook = writer_lifts_under_read;
  late_request(REQ, DB_MODE_RO);
  if (g_fuzz_hook != NULL) {
    fail("the read request's window did not open");
  }
  check_home(LOCK_MAKE(EXCL_PHASE_RO, OTHER, 1u, 2u),
             "the two reads and the writer are not counted in the read phase");
  int served = 0;
  for (int i = 0; i < count_sent(MSG_DB_EXCL_FORWARD); i++) {
    const struct arts_msg_excl_forward_packet_s *f = forward(i);
    if (f->mode == DB_MODE_RO) {
      served++;
      if (f->tag != 1u) {
        fail("a read forwarded with a writer counted was not stamped");
      }
    }
  }
  if (served != 2 || count_sent(MSG_DB_EXCL_RECALL) != 1) {
    fail("the two reads were not forwarded, or the writer recalled no "
         "grant");
  }
  end(0);
}
#endif

/* The round's begin, alone: a CAS that sets begun with two units, the
 * frame's and the retire's, and lists the home; a second begin while the
 * round is open finds begun and ends the run naming the block, moving
 * nothing.  The round then ends as its frame and its retire end it. */
static void begin_again(void) {
  if (!arts_db_destroy_begin(g_db, 2u)) {
    arts_db_destroy_second(g_db->cache.db_guid);
  }
}
/* What a second destroy finds when it ends the run, recorded before it
 * starts: the round's word, the home's word and the messages sent.  It ends
 * the run at its begin, so it has moved none of them. */
static uint32_t g_due_before;
static uint64_t g_word_before;
static int g_sent_before;
static void second_destroy_baseline(void) {
  g_due_before =
      atomic_load_explicit(&g_db->destroy_round.due, memory_order_relaxed);
  g_word_before = home_word();
  g_sent_before = g_nsent;
}
static bool second_ends_at_begin(void) {
  return atomic_load_explicit(&g_db->destroy_round.due, memory_order_relaxed) ==
             g_due_before &&
         home_word() == g_word_before && g_nsent == g_sent_before;
}
static void begin_twice(void) {
  begin_teardown("a second begin of one round ends the run; the round ends "
                 "with its two units");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  begin_again();
  if (units_now(g_db) != 2u) {
    fail("the begin did not charge the frame's and the retire's units");
  }
  second_destroy_baseline();
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, g_db->cache.db_guid).named != 1u) {
    fail("the begin did not list the home");
  }
#endif
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "data block %lu: a second destroy of the block, on rank %u",
                 (unsigned long)GUID_SIZED, HOME);
  g_at_abort = second_ends_at_begin;
  expect_fatal_line(begin_again, line,
                    "a second begin of one round did not end the run, or not "
                    "before it moved anything");
  g_at_abort = NULL;
  if (units_now(g_db) != 2u) {
    fail("a failed begin moved the round's units");
  }
  atomic_store_explicit(&g_db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_MARKED, OTHER, 0u, 0u),
                        memory_order_relaxed);
  lock_retire_at_zero(g_db);
  if (!g_retired || units_now(g_db) != 1u) {
    fail("the zero-count retire did not consume the retire's unit");
  }
  arts_db_destroy_finish(g_db);
  end_torn_down(&held);
}

/* ---- the home's destroy: a mark on its word ---- */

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
#define RESTING_GRANT (OWNED(0, ST_I, ST_G, 0u, 0u) | LEASED)

static void check_reader_gone(void) {
  if (!g_rretired || g_rdeleted != 1) {
    fail("REQ's cache did not go with its notice");
  }
}

/* The round's begin, the mark, the notices.  Two destroys reach the home while
 * it is still held (each on its own dispatch pin).  The first begins the round,
 * its frame's unit and its retire's (the notice records that the word is marked
 * and the round open when each leaves), marks the word with nothing counted,
 * tells each roster rank once, each notice charged as it leaves (REQ answers
 * inside its own send), retires the home at once and drops its frame's unit.
 * The second finds the round begun at its begin and ends the run naming the
 * block, before the mark: it moves neither word and sends nothing. */
static void destroy_again(void) { destroy_arrives(); }
static void destroy_marks_and_tells(void) {
  begin_teardown("the destroy begins its round, marks the word, tells each "
                 "roster rank once; a second destroy ends the run");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_notice_hook = answer_first;
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){3u, 3u});
  if (!told_roster_once()) {
    fail("the destroy did not tell each roster rank exactly once, or did "
         "not retire the home at its zero counts");
  }
  check_marked(0u, 0u, OTHER, "the destroy did not mark the idle word");
  if (units_now(g_db) != 1u) {
    fail("the round does not owe exactly OTHER's answer");
  }
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "data block %lu: a second destroy of the block, on rank %u",
                 (unsigned long)GUID_SIZED, HOME);
  second_destroy_baseline();
  g_at_abort = second_ends_at_begin;
  expect_fatal_line(destroy_again, line,
                    "a second destroy inside the round did not end the run "
                    "at its begin");
  g_at_abort = NULL;
  end_torn_down(&held);
}

/* A destroy that reaches the home's descriptor after its round ended (a
 * frame still holds it): its begin finds begun, which the round's end left
 * set, and ends the run before the mark, moving neither word and sending
 * nothing. */
static void destroy_after_round(void) {
  begin_teardown("a destroy after the round ended on the retired home ends "
                 "the run");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  if (units_now(g_db) != 0u || !g_retired) {
    fail("setup: the round did not end with the home retired");
  }
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "data block %lu: a second destroy of the block, on rank %u",
                 (unsigned long)GUID_SIZED, HOME);
  second_destroy_baseline();
  g_at_abort = second_ends_at_begin;
  expect_fatal_line(destroy_again, line,
                    "a destroy after the round's end did not end the run at "
                    "its begin");
  g_at_abort = NULL;
  end_torn_down(&held);
}

/* A resting grant at REQ keeps a count on the marked word; REQ's notice
 * retires its cache, then cancels the grant, and its answer says 1: that
 * answer's step takes the marked word to zero counts and retires the home,
 * consuming the round's retire unit, before its own unit.  With the answer
 * inside its notice's send (the frame still running), or after both frames
 * let go. */
static void destroy_cancels_remote_grant(bool inside) {
  begin_teardown(inside ? "a remote grant cancelled inside its notice's send "
                          "retires the marked home"
                        : "a remote grant cancelled after the frames let go "
                          "retires the marked home");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r); /* served, resting at REQ */
  reader_begin(RESTING_GRANT);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  if (inside) {
    g_notice_hook = answer_first;
  }
  destroy_arrives();
  check_marked(0u, inside ? 0u : 1u, OTHER,
               inside ? "the answer inside its notice's send did not take its "
                        "cancelled grant"
                      : "the destroy did not mark the word with the grant "
                        "counted");
  if (g_retired != inside) {
    fail("the home retired other than at its zero counts");
  }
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

/* The return a recall sent before the notice trails the destroy: REQ's
 * answer says 0, every answer arrives, and the round stays open on its retire
 * unit, the marked home installed with r = 1; the return, acted on by its
 * token with no lookup, takes the marked word to zero counts and retires the
 * home, and the round ends after that retire: the descriptor goes exactly
 * then. */
static void return_trails_destroy(void) {
  begin_teardown("a return sent before the notice trails the destroy: it "
                 "retires the marked home and ends the round");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r);
  reader_begin(RESTING_GRANT);
  int ret = recall_at_reader();
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_marked(0u, 1u, OTHER,
               "the destroy did not mark the word, a return "
               "owed");
  answer_notice(0); /* REQ: nothing to cancel */
  if (((const struct arts_msg_cache_destroy_ack_packet_s *)sent(
           MSG_DB_CACHE_DESTROY_ACK, 0))
          ->cancelled != 0u) {
    fail("REQ's answer reported a grant its recall had returned");
  }
  answer_notice(1);
  check_reader_gone();
  if (units_now(g_db) != 1u || g_retired) {
    fail("the round did not wait for the marked home's retire");
  }
  uint64_t gives = g_gives;
  arts_shared_release(&held);
  if (g_deleted != 0 || g_gives != gives) {
    fail("the home or its name went with a return still owed");
  }
  struct arts_msg_excl_roret_packet_s p;
  memcpy(&p, g_sent[ret].buf, sizeof(p));
  g_lookup = NULL;
  arts_handler_db_excl_roret(&p);
  if (!g_retired || g_deleted != 1) {
    fail("the trailing return did not retire the home and end its round");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

/* After a destroy that found nothing counted: the frame retired the home at
 * once, which keeps it in its route slot until the round's end, and the held
 * frame's count, the round's and the install's are all that is left. */
static void destroy_retires_at_once(void) {
  begin_teardown("a destroy that finds nothing counted retires the home in "
                 "its frame");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_marked(0u, 0u, OTHER, "the destroy did not mark the idle word");
  if (!g_retired) {
    fail("the frame did not retire the home at its zero counts");
  }
#ifndef NDEBUG
  if (arts_shared_debug_refs(g_db->self_cb) != 3) {
    fail("the frame left a count beside the held frame's, the round's and "
         "the install's, or dropped the install's before the round's end");
  }
#endif
  end_torn_down(&held);
}

#ifdef ARTS_DEBUG_INJECTION
static int g_own_return_hooks;

/* Between the own read's close and its return: its readers ran at the
 * migration's DELIVER and released, the destroy runs here, every notice
 * answered inside its send: the word is marked with this read still counted
 * (r = 1), the home rank's read axis already idle (no unit kept), and the
 * round open on its retire unit alone. */
static void own_return_hook(arts_guid_t guid) {
  g_own_return_hooks++;
  if (guid != g_db->cache.db_guid) {
    fail("the own read's hook named another block");
  }
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){3u, 3u});
  check_marked(0u, 1u, HOME,
               "the destroy before the own return did not mark the word with "
               "the own read counted");
  if (units_now(g_db) != 1u || g_retired) {
    fail("the round does not wait for the own read's return alone");
  }
}

/* The home's own read request, held through the migration that makes the
 * home the owner, is covered by that migration and answered inline by the
 * CONFIRM's flip; the destroy runs between the answer's close and its
 * return.  The return then runs on the descriptor it holds, takes the marked
 * word to zero counts, retires the home and ends the round; the read
 * request's count goes after it, and the descriptor with the DELIVER frame's
 * last count. */
static void own_return_trails_teardown(void) {
  begin_teardown("the home's own read return after a destroy retires the "
                 "marked home and ends the round");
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
  g_own_return_hooks = 0;
  arts_excl_own_read_return_hook = own_return_hook;
  arts_handler_db_excl_deliver(&d, sizeof(d));
  arts_excl_own_read_return_hook = NULL;
  if (g_own_return_hooks != 1) {
    fail("the own read's answer did not pass its hook once");
  }
  if (!g_retired || g_deleted != 1) {
    fail("the home outlived the DELIVER's frame: its own return did not "
         "retire it");
  }
  if (count_notices() != 2 || count_sent(MSG_DB_EXCL_RORET) != 0) {
    fail("the destroy did not run, or the home's own return left the rank");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(2);
}
#endif

/* The home's own read grant, served by the owner OTHER and resting, is the
 * home rank's own cancel at the destroy, and its counting step follows the
 * notices; REQ's resting grant is its notice's cancel, whose answer of 1 takes
 * the marked word's last count and retires the home. */
static void own_cancel_beside_remote(void) {
  begin_teardown("the home's own cancelled grant takes its count after the "
                 "notices, beside a remote answer of 1");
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
  check_cache(OWNED(0, ST_I, ST_G, 0u, 0u) | LEASED,
              "the home's own read grant does not rest with its debt");
  reader_begin(RESTING_GRANT);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){3u, 4u});
  check_marked(0u, 1u, OTHER,
               "the home's own cancelled grant did not take its count");
  check_cache(OWNED(0, ST_I, ST_I, 0u, 0u),
              "the destroy did not cancel the home's own read grant");
  end_torn_down_woken(&held, 1);
  check_reader_gone();
}

/* A CONFIRM that trails the destroy meets the marked word: w down, the owner
 * written, nothing forwarded; the read held behind the write phase was
 * answered GONE by the marking frame's drain, its count taken with it; the
 * CONFIRM's step takes the word to zero counts and retires the home. */
static void confirm_at_mark(void) {
  begin_teardown("a CONFIRM that trails the destroy takes its counting step "
                 "and retires the marked home");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s r = far_request(READER, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &w); /* migrating to REQ */
  arts_handler_db_excl_request(g_db, &r); /* held behind the write phase */
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_marked(1u, 0u, OTHER,
               "the destroy did not mark the word, w kept and the held read "
               "answered with its count");
  if (count_sent(MSG_DB_GONE) != 1 ||
      g_sent[sent_at(MSG_DB_GONE, 0)].rank != (int)READER ||
      ((const struct arts_msg_gone_packet_s *)sent(MSG_DB_GONE, 0))->token !=
          r.token) {
    fail("the held read was not answered GONE with its token");
  }
  if (!arts_lf_stack_empty(&g_db->ro_waiters) || g_retired) {
    fail("the held read stayed queued, or the home retired with w counted");
  }
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  confirm_from(REQ);
  check_marked(0u, 0u, REQ,
               "the CONFIRM on the marked word did more than its counting "
               "step");
  if (count_sent(MSG_DB_EXCL_FORWARD) != forwards || !g_retired) {
    fail("the CONFIRM forwarded, or did not retire the home at zero counts");
  }
  end_torn_down(&held);
}

#ifdef ARTS_DEBUG_INJECTION
/* A CONFIRM that popped its requester and stalled at its fuzz point before
 * its CAS, while the destroy marks the word with its w counted: its CAS then
 * takes the marked word's counting step, forwards nothing, and retires the
 * home at zero counts. */
static bool destroy_in_confirm_window(void) {
  g_fuzz_hook = NULL;
  destroy_arrives();
  check_marked(1u, 0u, OTHER, "the destroy did not mark the word, w kept");
  if (g_retired) {
    fail("the home retired with w counted");
  }
  return true;
}
static void confirm_pops_before_mark(void) {
  begin_teardown("a CONFIRM stalled between its pop and its CAS meets the "
                 "mark and retires the home");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &w);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  g_fuzz_hook = destroy_in_confirm_window;
  confirm_from(REQ);
  if (g_fuzz_hook != NULL) {
    fail("the CONFIRM passed no fuzz point before its CAS");
  }
  check_marked(0u, 0u, REQ,
               "the CONFIRM at the mark did more than its "
               "counting step");
  if (count_sent(MSG_DB_EXCL_FORWARD) != forwards || !g_retired) {
    fail("the CONFIRM forwarded, or did not retire the home at zero counts");
  }
  end_torn_down(&held);
}
#endif

/* A read held at the home that no drain answered (an end that cut the
 * marking frame's round, or a home that ends with a write phase out): the
 * home descriptor's destructor frees its node. */
static void held_read_freed_at_end(void) {
  begin("a read held at the home when its descriptor ends is freed with it",
        GUID_SIZED, true, OTHER);
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s r = far_request(READER, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &w);
  arts_handler_db_excl_request(g_db, &r); /* held behind the write phase */
  if (arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("setup: the read is not held at the home");
  }
  end(0);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the held read's node outlived its home descriptor");
  }
}

/* The home rank's own read request, covered by the migration that
 * made the home the owner, is still held at the home when the destroy runs
 * inside its readers' wake: the frame charges one more unit and records owed
 * on the home rank's cache; the marking frame's drain answers the held read
 * GONE, inline, whose closer finds owed and consumes that unit; the CONFIRM
 * that follows takes the marked word to zero counts and retires the home. */
static void homeunit_destroy(void) {
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  /* the frame's unit and the retire's, one more for the home rank's own
   * request, then each notice's */
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){4u, 4u});
  check_marked(1u, 0u, OTHER,
               "the destroy did not mark the word, the held read answered");
  if (g_self_gones != 1 || g_n_deferred != 1u) {
    fail("the held home read was not answered GONE inline after its owed "
         "was recorded");
  }
  if (units_now(g_db) != 1u) {
    fail("the home rank's closer did not consume its unit");
  }
}
static void homeunit_writer_woke(void) { g_wake_hook = homeunit_destroy; }
static void homeunit_by_gone(void) {
  begin_teardown("the home rank's own covered request at the destroy: one "
                 "more unit, consumed by its GONE");
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  struct arts_msg_excl_deliver_packet_s d;
  memset(&d, 0, sizeof(d));
  d.header.rank = OTHER;
  d.db_guid = g_db->cache.db_guid;
  d.mode = DB_MODE_RW;
  d.token = forward(0)->token;
  d.home_token = forward(0)->home_token;
  g_lookup = NULL;
  g_wake_hook = homeunit_writer_woke;
  arts_handler_db_excl_deliver(&d, sizeof(d));
  if (!g_retired || g_deleted != 1) {
    fail("the CONFIRM after the destroy did not retire the home");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(2);
}

#ifdef ARTS_DEBUG_INJECTION
/* The same request answered by the home rank itself as the owner: the
 * CONFIRM's flip forwards it to this rank, and the destroy runs between the
 * own answer's decision and its CAS (its readers released), recording owed
 * and keeping the unit; the answer's CAS fails and its retry finds owed,
 * consumes the unit and gives the read's count back, which retires the
 * marked home and ends the round. */
static bool destroy_in_own_answer(void) {
  if (LOCK_PHASE(home_word()) != EXCL_PHASE_RO ||
      !arts_lf_stack_empty(&g_db->ro_waiters) ||
      CACHE_RO_ST(atomic_load_explicit(&g_db->cache.cache_state,
                                       memory_order_relaxed)) != ST_Q) {
    return false; /* not yet the own answer's window */
  }
  g_fuzz_hook = NULL;
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){4u, 4u});
  check_marked(0u, 1u, HOME,
               "the destroy inside the own answer did not mark the word with "
               "the read counted");
  if (g_n_deferred != 1u || units_now(g_db) != 2u) {
    fail("the destroy did not record owed and keep the home rank's unit");
  }
  return true;
}
static void homeunit_by_own_answer(void) {
  begin_teardown("the home rank's own covered request at the destroy: one "
                 "more unit, consumed by its own answer's retry");
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  struct arts_msg_excl_deliver_packet_s d;
  memset(&d, 0, sizeof(d));
  d.header.rank = OTHER;
  d.db_guid = g_db->cache.db_guid;
  d.mode = DB_MODE_RW;
  d.token = forward(0)->token;
  d.home_token = forward(0)->home_token;
  g_lookup = NULL;
  g_fuzz_hook = destroy_in_own_answer;
  arts_handler_db_excl_deliver(&d, sizeof(d));
  if (g_fuzz_hook != NULL) {
    fail("the own answer's window did not open");
  }
  if (g_owed_answers != 1 || !g_retired || g_deleted != 1) {
    fail("the own answer's retry did not consume the unit, or the return "
         "did not retire the home");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(2);
}
#endif

/* A read request that reaches the marked word is answered GONE, uncounted,
 * with its token, recalling nothing and leaving no node; a write request
 * there, an acquire issued after the destroy, ends the run. */
static void write_at_mark(void) { late_request(READER, DB_MODE_RW); }
static void requests_at_mark(void) {
  begin_teardown("a read request at the marked word is answered GONE "
                 "uncounted; a write request there ends the run");
  struct arts_db_excl_request_args_s r = far_request(REQ, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &r); /* served, resting */
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_marked(0u, 1u, OTHER, "the destroy did not mark the word, r kept");
  int recalls = count_sent(MSG_DB_EXCL_RECALL);
  int forwards = count_sent(MSG_DB_EXCL_FORWARD);
  late_request(READER, DB_MODE_RO);
  check_marked(0u, 1u, OTHER, "a read request at the mark was counted");
  if (count_sent(MSG_DB_GONE) != 1 ||
      g_sent[sent_at(MSG_DB_GONE, 0)].rank != (int)READER ||
      ((const struct arts_msg_gone_packet_s *)sent(MSG_DB_GONE, 0))->token !=
          FAR_TOKEN + READER) {
    fail("the read request at the mark was not answered GONE with its "
         "token");
  }
  if (count_sent(MSG_DB_EXCL_FORWARD) != forwards ||
      count_sent(MSG_DB_EXCL_RECALL) != recalls ||
      !arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the read request at the mark was served, recalled or queued");
  }
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "lock: data block %lu: a write request from rank %u reached "
                 "its home after the block's destroy",
                 (unsigned long)GUID_SIZED, READER);
  expect_fatal_line(write_at_mark, line,
                    "a write request at the mark did not end the run");
  roret_from(REQ, arts_db_token(g_db));
  if (!g_retired) {
    fail("the return did not retire the marked home");
  }
  end_torn_down(&held);
}

/* A write grant the home took in, whose CONFIRM trails the destroy beside the
 * round of the same marked home.  how 0: every destroy answer arrives first,
 * and the round stays open on its retire unit until the CONFIRM's step
 * retires the home.  how 1: the CONFIRM retires the home first, and the last
 * answer ends the round.  how 2: the end cuts both; the retired-home sweep
 * cuts the round, the home still installed (marked, w = 1): the walk's
 * retained home, which the process exit takes (here the test's reference). */
static void tenure_beside_round(int how) {
  static const char *names[] = {
      "a CONFIRM trailing the destroy's answers retires the home and ends "
      "the round",
      "a CONFIRM before the destroy's last answer retires the home first",
      "a CONFIRM and the answers the end cut: the sweep cuts the round and "
      "takes the marked home from its slot"};
  begin_teardown(names[how]);
  struct arts_db_excl_request_args_s a = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &a);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){3u, 4u});
  check_marked(1u, 0u, OTHER, "the destroy did not keep w on the mark");
  if (how == 0) {
    answer_notice(0);
    answer_notice(1);
    if (units_now(g_db) != 1u || g_retired) {
      fail("the round did not wait for the marked home's retire");
    }
    confirm_from(REQ);
    if (!g_retired) {
      fail("the CONFIRM did not retire the marked home");
    }
    end_torn_down(&held);
    return;
  }
  if (how == 1) {
    confirm_from(REQ);
    if (!g_retired || units_now(g_db) != 2u) {
      fail("the CONFIRM did not retire the home and take the retire unit");
    }
    end_torn_down(&held);
    return;
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("nothing held the marked home");
  }
  struct arts_db_retired_sweep_s sw = {0u, 0u, 0u};
  arts_db_retired_home_sweep(g_db, &sw);
  g_cut += sw.rounds;
  printf("     sweep: rounds %u, cut units %llu, tenure pins %u\n", sw.rounds,
         (unsigned long long)sw.cut_units, sw.tenure_pins);
  if (sw.rounds != 1u || sw.cut_units != 3u || sw.tenure_pins != 0u) {
    fail("the sweep did not cut exactly the round's units");
  }
  if (g_takes != 1 || g_left != 0 || g_deleted != 1) {
    fail("the sweep did not take the marked home from its slot once and end "
         "it with the install's and the round's counts");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
/* The walk's rows on this cell.  A request out with its reader parked is a
 * violation; a covered request, out with nobody parked, none.  A marked home
 * still installed with nothing counted is a retire that was skipped, one
 * violation; one with a count left is a round the end cut, none. */
static void walk_rows(void) {
  begin("the teardown's walk on a covered request and on a marked home",
        GUID_SIZED, false, HOME);
  atomic_store_explicit(&g_notice_answers_owed, 0, memory_order_relaxed);
  acquire(DB_MODE_RO);
  const char *out = walk_lines(true);
  if (strstr(out, "ro readers rest on an open read request") == NULL ||
      strstr(out, "QUIESCENCE-DEBUG: 1 violation(s)") == NULL) {
    printf("     the walk: %s", out);
    fail("the walk did not report, once, a request out with its reader "
         "parked");
  }
  acquire(DB_MODE_RW);
  grant(DB_MODE_RW, false);
  arts_db_release_ro(&g_db->cache);
  arts_db_release_rw(&g_db->cache, NULL);
  check_cache(OWNED(1, ST_G, ST_Q, 0u, 0u), "the request is not covered");
  out = walk_lines(true);
  if (strstr(out, "QUIESCENCE-DEBUG: guid") != NULL ||
      strstr(out, " violation(s)") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a covered request at the owner");
  }
  forward_own_read();
  end(2);

  begin("the teardown's walk on a marked home", GUID_SIZED, true, OTHER);
  atomic_store_explicit(&g_db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_MARKED, OTHER, 0u, 1u),
                        memory_order_relaxed);
  out = walk_lines(true);
  if (strstr(out, "rests marked") != NULL ||
      strstr(out, " violation(s)") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a marked home with a count left");
  }
  atomic_store_explicit(&g_db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_MARKED, OTHER, 0u, 0u),
                        memory_order_relaxed);
  out = walk_lines(true);
  if (strstr(out, "home rests marked and installed with nothing counted") ==
          NULL ||
      strstr(out, "QUIESCENCE-DEBUG: 1 violation(s)") == NULL) {
    printf("     the walk: %s", out);
    fail("the walk did not report a marked home installed with nothing "
         "counted");
  }
  atomic_store_explicit(&g_db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_IDLE, OTHER, 0u, 0u),
                        memory_order_relaxed);
  end(0);
}
#endif

/* ---- a read held at the marked home (db_read_held_at_mark) ---- */

#ifdef ARTS_DEBUG_INJECTION
/* A read request counted in the write phase before the
 * destroy's CAS; the destroy runs at its fuzz point before its push, so the
 * marking frame's drain finds nothing; the request then pushes and its
 * re-check, seeing the mark, enters the serve-all drain, which answers it
 * GONE with its counting step.  The CONFIRM then retires the home and the
 * round ends. */
static bool destroy_before_push(void) {
  uint64_t s = home_word();
  if (LOCK_R(s) != 1u || LOCK_PHASE(s) != EXCL_PHASE_RW) {
    return false; /* not yet past the read request's count */
  }
  g_fuzz_hook = NULL;
  destroy_arrives();
  check_marked(1u, 1u, OTHER, "the destroy did not mark the counted read");
  if (count_sent(MSG_DB_GONE) != 0) {
    fail("the marking frame answered a read not yet pushed");
  }
  return true;
}
static void held_read_pushed_after_drain(void) {
  begin_teardown("a read counted before the mark and pushed after the "
                 "marking frame's drain is answered GONE");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &w); /* the write phase */
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_fuzz_hook = destroy_before_push;
  late_request(READER, DB_MODE_RO);
  if (g_fuzz_hook != NULL) {
    fail("the read request's window did not open");
  }
  check_marked(1u, 0u, OTHER,
               "the read pushed after the drain was not answered with its "
               "count");
  if (count_sent(MSG_DB_GONE) != 1 ||
      g_sent[sent_at(MSG_DB_GONE, 0)].rank != (int)READER ||
      !arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the read pushed after the drain was not answered GONE");
  }
  confirm_from(REQ);
  if (!g_retired) {
    fail("the CONFIRM did not retire the marked home");
  }
  end_torn_down(&held);
}

/* The same stalled serve-all frame; at its fuzz point
 * before the push-back the destroy runs, whose drain finds nothing (the held
 * read is in the frame's hands).  The frame pushes the read back and its
 * re-load, seeing the mark, drains again and answers it GONE with its
 * counting step; the CONFIRM then retires the home. */
static void held_read_pushed_back_at_mark(void) {
  begin_teardown("a held read pushed back after the marking frame's drain is "
                 "answered GONE by the push-back's re-load");
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  pb_run(true);
  check_marked(1u, 0u, OTHER,
               "the read pushed back at the mark was not answered with its "
               "count");
  if (count_sent(MSG_DB_GONE) != 1 ||
      g_sent[sent_at(MSG_DB_GONE, 0)].rank != (int)REQ ||
      !arts_lf_stack_empty(&g_db->ro_waiters)) {
    fail("the read pushed back at the mark was not answered GONE");
  }
  confirm_from(OTHER);
  if (!g_retired) {
    fail("the CONFIRM did not retire the marked home");
  }
  end_torn_down(&held);
}

/* At the destroy's fuzz point between its round's begin
 * and the mark's CAS: the round is open with its frame's unit and the
 * retire's, the home listed, the word not yet marked.  A CONFIRM that lands
 * there takes the live row (w to zero, no retire), and the mark then finds
 * nothing counted and the frame retires the home itself.  Begun after the
 * mark, the CONFIRM's step would take the marked word to zero counts with no
 * round to consume the retire's unit.  The begin's own hold point, before its
 * CAS, comes first and is let pass. */
static int g_begin_points;
static bool confirm_at_begin(void) {
  if (g_destroy_site == (int)ARTS_DB_DESTROY_BEGIN_CAS) {
    g_begin_points++;
    return false;
  }
  g_fuzz_hook = NULL;
  if (g_begin_points < 1) {
    fail("the destroy did not pass its begin's hold point before");
  }
  if (units_now(g_db) != 2u || LOCK_PHASE(home_word()) == EXCL_PHASE_MARKED) {
    fail("the round was not begun, with its two units, before the mark");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, g_db->cache.db_guid).named != 1u) {
    fail("the home was not listed at its round's begin");
  }
#endif
  confirm_from(REQ);
  check_home(LOCK_MAKE(EXCL_PHASE_IDLE, REQ, 0u, 0u),
             "the CONFIRM before the mark did not take the live row");
  if (g_retired) {
    fail("the CONFIRM before the mark retired the home");
  }
  return true;
}
static void confirm_before_mark(void) {
  begin_teardown("the round begins before the mark: a CONFIRM between them "
                 "takes the live row");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  arts_handler_db_excl_request(g_db, &w);
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_begin_points = 0;
  g_fuzz_hook = confirm_at_begin;
  destroy_arrives();
  if (g_fuzz_hook != NULL) {
    fail("the destroy passed no fuzz point before its mark");
  }
  check_marked(0u, 0u, REQ, "the mark did not find the CONFIRM's word");
  if (!g_retired) {
    fail("the frame did not retire the home the mark found idle");
  }
  end_torn_down(&held);
}

/* A CONFIRM that ends the write phase with a read held
 * flips the home to its read phase and runs the serve-all; at its fuzz point
 * before the drain, the destroy runs: the mark finds that read counted, the
 * marking frame's drain answers it GONE and its counting step takes the word
 * to zero counts, retiring the home and ending the round.  Only the count the
 * CONFIRM took before its CAS keeps the descriptor under the rest of its
 * frame, which drops it last. */
static bool destroy_in_confirm(void) {
  if (LOCK_PHASE(home_word()) != EXCL_PHASE_RO) {
    return false;
  }
  g_fuzz_hook = NULL;
  g_notice_hook = answer_each;
  destroy_arrives();
  g_notice_hook = NULL;
  if (!g_retired || units_now(g_db) != 0u || g_deleted != 0) {
    fail("the drain's step did not retire the home and end the round, or "
         "the CONFIRM held no count");
  }
  /* the held read's counting step, its GONE, then the retire that step made */
  if (sent_at(MSG_DB_GONE, 0) >= g_sends_before_retire) {
    fail("the held read's GONE left after the retire its counting step made");
  }
  return true;
}
static void confirm_serve_after_gone(void) {
  begin_teardown("a CONFIRM's serve-all after the marking frame's GONE path "
                 "runs under its own count");
  struct arts_db_excl_request_args_s w = far_request(REQ, DB_MODE_RW);
  struct arts_db_excl_request_args_s r = far_request(READER, DB_MODE_RO);
  arts_handler_db_excl_request(g_db, &w);
  arts_handler_db_excl_request(g_db, &r); /* held */
  /* the test's reference stands for the install's, which the retire drops */
  g_fuzz_hook = destroy_in_confirm;
  confirm_from(REQ);
  if (g_fuzz_hook != NULL) {
    fail("the CONFIRM's serve-all window did not open");
  }
  if (count_sent(MSG_DB_GONE) != 1 || g_deleted != 1) {
    fail("the held read was not answered GONE, or the home did not go with "
         "the CONFIRM's count");
  }
  rounds_over(1u);
  if (g_live_allocs != g_allocs_at_begin) {
    fail("the retired home's deleter left an allocation behind");
  }
  end_destroyed(0);
}

static void held_at_mark(void) {
  held_read_pushed_after_drain();
  held_read_pushed_back_at_mark();
  confirm_before_mark();
  confirm_serve_after_gone();
}
#endif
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
 * is on its way) only marks the word: it begins no round, retires nothing
 * and tells no rank; the release that brings the count to zero begins the
 * round, retires the block and only then tells each roster rank, once.  A
 * destroy that finds nothing counted does all three at once.  A second
 * destroy, a program error, claims no teardown.  A request whose frame took
 * the descriptor before the retire and reaches the torn-down word is not
 * counted: a read request, which its rank's write permission may have
 * covered before the destroy, is answered GONE and its node freed by its
 * handler; a write request was pending at the destroy and is answered
 * nothing, its node left on the queue, which goes with the descriptor. */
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
  if (atomic_load_explicit(&g_rdb->cache.home_pub_rdzv.txid,
                           memory_order_relaxed) != g.pub.txid) {
    fail("the grant's landing was not kept for its turn's release");
  }
  check_refs(g_rdb->self_cb, 2,
             "the grant did not drop its request's count alone");
  creator_ends_turn(BY_WRITER);
  if (slot_now() != NULL) {
    fail("a release whose hold received a grant registered a continuation");
  }
  if (atomic_load_explicit(&g_rdb->cache.home_pub_rdzv.txid,
                           memory_order_relaxed) != 0u) {
    fail("the release that used its grant's landing left the landing's txid");
  }
  if (count_sent(MSG_DB_EXCL_RELEASE) != 3 || g_nputs != 3) {
    fail("the second turn's release did not PUT and release once");
  }
  const struct arts_msg_excl_release_packet_s *r =
      (const struct arts_msg_excl_release_packet_s *)g_sent[sent_at(
                                                              MSG_DB_EXCL_RELEASE,
                                                              2)]
          .buf;
  if (r->token != 0u || r->data_size != BYTES || r->rdzv_txid != g.pub.txid ||
      g_puts[2].rank != (int)HOME || g_puts[2].addr != g.pub.addr ||
      g_puts[2].key != g.pub.key || g_puts[2].txid != g.pub.txid ||
      g_puts[2].src != g_cbuf->data ||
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

/* The units a round owes beside its frame's and its notices': under RETAIN
 * the round begins with one more, for the home's retire at its marked word's
 * zero counts, which a home with nothing counted pays inside the frame. */
#ifdef ARTS_RETENTION_RETAIN
#define RU 1u
#else
#define RU 0u
#endif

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
                (const uint32_t[]){2u + RU, 2u + RU});
  if (units_now(g_db) != 0u || g_deleted != 0) {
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
  if (units_now(g_db) != 0u) {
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
                (const uint32_t[]){2u + RU, 3u + RU, 4u + RU});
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
                (const uint32_t[]){2u + RU, 3u + RU});
  check_notices(g_db2, 2, 1, (const unsigned int[]){OTHER},
                (const uint32_t[]){2u + RU});
  answer_notice(2);
  if (g_deleted2 != 1 || g_deleted != 0) {
    fail("an answer acted on another home than its token named");
  }
  /* The second home's round ended and took it out of its slot; what is left
   * is the first home's, which end_torn_down judges alone. */
  if (g_left != 1) {
    fail("the second home's round's end did not take it out of its slot");
  }
  g_left = 0;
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
#elif defined(ARTS_RETENTION_RETAIN)
  /* `held_at_mark`: the scenarios of a read held at the marked home, which
   * register as db_read_held_at_mark. */
  if (argc > 1 && strcmp(argv[1], "held_at_mark") == 0) {
#ifdef ARTS_DEBUG_INJECTION
    held_at_mark();
    printf("PASS db_read_held_at_mark\n");
    return 0;
#else
    printf("FAIL db_read_held_at_mark: the scenarios need the injection "
           "hooks\n");
    return 1;
#endif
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
  read_retained();
  write_confirmed();
  write_chain();
  self_migration();
  self_migration_destroyed();
  owner_self_grant();
  self_grant_without_request();
  migration_forward_misses();
  read_forward_misses();
  sweep_home();
  covered_at_migration();
  own_read_on_retired();
  own_read_inline_at_home();
  covered_hold_the_bytes();
  covered_before_the_wake();
  serve_rejudges_gate();
#ifdef ARTS_DEBUG_INJECTION
  serve_gate_closes_after_drain();
#endif
  stray_read_answers();
  read_keeps_token();
  read_returns_by_token(0);
  read_returns_by_token(1);
  read_returns_by_token(2);
  grant_finds_nobody(0);
  grant_finds_nobody(1);
  grant_finds_nobody(2);
  for (int c = BY_GONE; c <= BY_OWN; c++) {
    notice_then_closer((enum closer)c);
    closer_then_notice((enum closer)c);
#ifdef ARTS_DEBUG_INJECTION
    closer_inside_notice((enum closer)c, 1);
    closer_inside_notice((enum closer)c, 2);
    notice_inside_closer((enum closer)c);
#endif
  }
#ifdef ARTS_DEBUG_INJECTION
  reader_inside_grant(false);
  reader_inside_grant(true);
  reader_inside_migration();
  reader_inside_own_answer();
#endif
  gone_with_reader_parked(false);
  gone_with_reader_parked(true);
  gone_at_owner_with_holders();
  gone_without_request();
  notice_step_twice();
  notice_cancels_resting();
  notice_cancels_marked_live();
  notice_finds_no_grant(0);
  notice_finds_no_grant(1);
  notice_serves_ro_serve(false);
  notice_serves_ro_serve(true);
  for (int site = 0; site < 5; site++) {
    owed_rides(site);
  }
#ifdef ARTS_DEBUG_INJECTION
  owed_rides(5);
#endif
  serves_carry_home_token(false);
  serves_carry_home_token(true);
  return_by_token(false);
  return_by_token(true);
#ifdef ARTS_DEBUG_INJECTION
  serve_meets_write_phase();
  stamp_from_fresh_load();
#endif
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
  begin_twice();
  destroy_marks_and_tells();
  destroy_after_round();
  destroy_cancels_remote_grant(true);
  destroy_cancels_remote_grant(false);
  return_trails_destroy();
  destroy_retires_at_once();
#ifdef ARTS_DEBUG_INJECTION
  own_return_trails_teardown();
  homeunit_by_own_answer();
#endif
  own_cancel_beside_remote();
  confirm_at_mark();
#ifdef ARTS_DEBUG_INJECTION
  confirm_pops_before_mark();
#endif
  held_read_freed_at_end();
  homeunit_by_gone();
  requests_at_mark();
  tenure_beside_round(0);
  tenure_beside_round(1);
  tenure_beside_round(2);
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
  walk_rows();
#endif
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
