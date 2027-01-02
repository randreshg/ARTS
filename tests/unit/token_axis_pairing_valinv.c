/* SPDX-License-Identifier: Apache-2.0
 *
 * On VAL and INV each open request axis of a cache -- the read request, the
 * write request and the publish flight -- owns one count on the requester's
 * descriptor: the CAS that opens the axis takes it before the request leaves,
 * and whichever frame commits the transition that closes the axis drops it
 * once, at its end (coherence.h).  An answer acts on the descriptor its token
 * names.  A write answer on a retired one drops that count and does nothing
 * else; a read request's closer (its answer, the answer's pairing callback,
 * GONE) reads no tag: it installs, then decides from the destroy's owed
 * answer in the pre-image of its own closing CAS on the word that holds the
 * read axis.
 *
 * Pairing oracle.  Each scenario builds a descriptor whose control block
 * carries the test's one reference and a counting deleter, drives the
 * transitions through the real code (the arm's acquire, the grant plane, the
 * answers' entries, the rendezvous callbacks, the home's teardown, the
 * teardown sweep), then drops its reference and requires the deleter to run
 * exactly then: a count left behind keeps it from running, a count dropped
 * twice runs it before.  The wire is stubbed: a request is captured, and its
 * answer is built from it, so every answer echoes the token its request
 * carried.  Every landing a request draws is ended exactly once, and every
 * buffer hold a woken EDT's slot takes is dropped by the release the scenario
 * stands in for.
 *
 * Scenarios, in every VAL and INV cell:
 *   read axis   closed by its answer; an answer on a descriptor retired with
 *               no answer owed, which commits as on a live one; a one-sided
 *               answer's pairing callback, on a live descriptor and on one
 *               retired with no answer owed, and a pairing the teardown
 *               discards (the
 *               count is then the sweep's); opened while the rank's write
 *               request is out, and then an answer that moves no bytes, or a
 *               one-sided one, at the write holder, the holder's buffer
 *               staying; a reply of each kind (one that moves no bytes,
 *               one-sided) arriving with no request out is fatal;
 *     VAL:      the write grant's install covers that request: it serves
 *               the readers parked on the window and on its next window
 *               against the installed copy before it wakes the first writer
 *               (HOME: before the drain; PURGE: before the commit's drain;
 *               OWNER: before the CONFIRM), the one-sided grant's as the
 *               one that moves no bytes, counts one cover and each covered
 *               reader as a remote serve, and leaves the
 *               window out with nobody on it, whose answer then serves
 *               nobody and ends its landing; a reader under the installed
 *               permission is a local hit; the permission leaves and a
 *               reader joins the covered window's next window, opening no
 *               request, and a second permission covers it (with nobody
 *               there, writes nothing); a reader that parks once the first
 *               writer released and the permission left, inside the
 *               install's frame at the earliest point the cell allows, is
 *               not served by that cover but by its own window; a reader
 *               whose exchange parks while the cover serves joins the next
 *               window and is served by it; a reader whose test of the right
 *               ran before the install and that parks after a cover that
 *               found nobody opens its own request, or joins a covered
 *               window's next window, and is served by its request's answer
 *               (OWNER: the holder's own) while the writer holds the turn,
 *               counted as no cover; a covered window's answer that opens
 *               the next window before a second permission covers it: one
 *               request per window, each reader served once;
 *     INV:      the write grant's install covers the fetch out: it serves
 *               the readers parked on it against the installed copy before
 *               it wakes the first writer (RETAIN·HOME: before the drain;
 *               PURGE: before the commit's drain; OWNER: before the
 *               CONFIRM), the one-sided grant's as the one that moves no
 *               bytes, counts one cover and each covered reader as a remote
 *               serve, and leaves the fetch out with nobody parked on it,
 *               whose reply then serves nobody, offers its bytes at a
 *               version not above the holder's and its landing only as a
 *               hole the holder's buffer already fills, and ends that
 *               landing; a reader that parks once the first writer released
 *               and the permission left, inside the install's frame at the
 *               earliest point the cell allows, joins the covered fetch and
 *               is served by its reply, not by that cover; once the
 *               permission left, a reader joins the covered fetch, opening
 *               no request, and is served by its reply or, where the right
 *               comes back to the rank first (PURGE; under RETAIN·HOME only
 *               for a block with no bytes, whose releases start no round to
 *               kill-mark the fetch; never under OWNER, where every release
 *               joins its rank's round), by a second permission's cover,
 *               which with nobody parked writes nothing; a reader whose test
 *               of the right ran before the install and that parks after the
 *               cover joins the covered fetch, or opens a fetch at the
 *               holder (OWNER: answered by this rank itself), and is served
 *               by its reply while the writer holds the turn, counted as no
 *               cover; a reader that parks while the cover serves the
 *               readers it took joins the covered fetch and is served by its
 *               reply; once the permission left, the next holder's round
 *               kill-marks the covered fetch, whose doomed reply installs
 *               nothing over the buffer the rank kept, serves whoever joined
 *               since the cover (nobody, or each joiner once, from that
 *               buffer), then purges and acks last;
 *     INV, OWNER read source: the grant carries its shipper's list of the
 *               ranks it served, with the shipper, as one rank word per word
 *               of a rank list; the install runs in the order install,
 *               cover, merge of that list into this rank's, clear of this
 *               rank's own bit, CONFIRM, read at the wake of a covered
 *               reader (the word the unconfirmed install, no CONFIRM out,
 *               the list still as it was) and at the CONFIRM's send (the
 *               list with the shipper and without this rank, every covered
 *               reader woken, no writer); a reader that arrives while the
 *               install awaits its confirmation is a local hit on the
 *               installed copy, opening no fetch and counted as a local
 *               serve, and no writer wakes before the CONFIRM_ACK, which
 *               wakes the writer once;
 *     INV:      a fetch opened while the write request is out, kill-marked
 *               by a round, whose reply serves once, purges and acks the
 *               round before the grant, which then finds nobody parked; a
 *               reader that arrives while a fetch's reply installs, before
 *               its closing exchange, parks on the fetch and is served after
 *               the install, never from the copy that preceded it;
 *   write axis  closed by its answer (HOME: the grant; OWNER: the
 *               CONFIRM_ACK its CONFIRM asks for); a grant and (OWNER) a
 *               CONFIRM_ACK on a retired descriptor; a
 *               one-sided grant's pairing, live and retired; a writer that
 *               parked after a grant's take merged into that grant's drain
 *               by its rearm, which opens no request; claimed by a writer
 *               whose waiter a grant took inside its push window, which
 *               gives the axis back when the stack is empty and, when
 *               another writer parked since, re-tests the word, finds the
 *               confirmed grant its rank holds and serves that writer,
 *               opening no request (the three where the fuzz points exist);
 *               the home's own request, its grant run on the home (under
 *               PURGE served from the front of its queue) while the writer
 *               it wakes drops every other reference; a home writer that
 *               parked while the right was away, which finds it idle at the
 *               home when it claims the axis and serves itself in its own
 *               call, with no request;
 *   the home's teardown: a destroy begins the round, retires the block and
 *               only then tells each rank of its roster, once; a second
 *               destroy of the same home finds the round begun and tells no
 *               rank again;
 *   the home's destroy round: the frame owes one unit, each notice is
 *               charged before it leaves and carries the home's token, each
 *               answer consumes one unit through that token, and only the
 *               last unit drops the round's count, so the descriptor and the
 *               buffer it owns go with the last of the frame's finish and the
 *               answers: one answer inside its notice's send and the other
 *               after both destroys let go, every answer inside its send, no
 *               remote bit on a zero-size block, a roster bit beyond the
 *               first word set after the first notice, two homes answered in
 *               the opposite order; (RETAIN·HOME) a tenure beside the round,
 *               each order of the CONFIRM and the last answer, then the
 *               per-home sweep dropping exactly the count still owed; the
 *               winning frame's thread lists the home before its first
 *               notice, the deleter clears the entry and the prune frees it
 *               (where the tree keeps the retired-home registry);
 *   the notice at a caching rank: the arm's step and the retire run on the
 *               cache the lookup pinned, and only then does the answer leave
 *               for the home, echoing its token; a lookup that misses is
 *               answered all the same;
 *   the notice at a rank whose read request is out: the retire, then owed
 *               recorded and nothing answered; each closer of the request
 *               (the answer that moves no bytes, the one-sided answer's
 *               pairing callback, under INV·OWNER the holder's self-serve,
 *               and GONE on a request out with nobody parked on it, which a
 *               write permission's cover makes) installs or (GONE) ends
 *               the landing the request advertised, closes the request,
 *               wakes nobody, sends the deferred answer once, to the home
 *               with the notice's token and only after the retire, and drops
 *               the request's count once, the notice run before the closer or
 *               inside its install; the same on a covered request, and,
 *               where the teardown runs its walk, the
 *               deferral counted for its information line until its closer
 *               sends it; a closer run at the retire's entry or
 *               inside the notice's window (the fuzz point between the retire
 *               and the decision) commits as on a live descriptor (serving
 *               nobody on a covered request) and the
 *               notice then answers at once, once: a kill-marked fetch
 *               committing so sends its round the INVALIDATE ack it owes
 *               (INV), and a window committing so opens the next window for
 *               the reader parked since, on which the notice then defers
 *               (VAL); GONE with no answer owed closes the request and sends
 *               nothing, and GONE with cookie 0, a request that advertised no
 *               landing, ends none; a kill-marked fetch closing on owed or
 *               meeting GONE sends no INVALIDATE ack (INV); a second notice
 *               while the answer is owed, GONE with no request out and GONE
 *               with readers parked (owed or not, naming the block) end the
 *               run, each GONE having ended the landing it names first;
 *   (OWNER) the home rank's own read request at its block's destroy: the
 *               frame charges one more unit before its decision, which defers
 *               that unit to the request's closer (the answer, or GONE, from
 *               the holder or sent by this rank to itself) or gives it back
 *               when no request is out or a closer ran inside the window;
 *               the round ends once, and never before the home rank's
 *               closer; (VAL·OWNER) the next window a window's answer opens
 *               for a reader parked meanwhile, its reader served by the cover
 *               of the home rank's own write permission (the holder's ship
 *               answering the revocation its writer's request caused) and
 *               its block destroyed before the window's request is sent,
 *               the home rank's unit deferred to it: the send finds
 *               the home retired and is answered GONE inline, ending the
 *               landing it drew, closing quietly and consuming the deferred
 *               unit, the round ending there, once, and the descriptor's
 *               last count dropped inside the send;
 *   the counters: one GONE per GONE this rank sends, its own included, and
 *               one deferral per answer deferred, the home rank's included;
 *               none on a notice with no request out; one cover per install
 *               that served readers, none for one that found none;
 *   the teardown's walk (where the teardown runs it): a request out with
 *               its reader still parked on it is reported, once; one with
 *               nobody parked on it on a live descriptor, which a cover
 *               leaves and which the word does not tell from any other, is
 *               accepted; a destroy answer deferred to a request out and not
 *               sent is reported as information;
 *   the home's refusal of a request from another rank that advertises no
 *               landing for a block with bytes, on either axis, ending the
 *               run with the plane's line; a zero-size block's request from
 *               a rank that holds no right, and the home's own write
 *               request, taken in without one;
 *   publish flight (where releases publish) closed by its ACK; an ACK on a
 *               retired descriptor; the home's flight relaunched by its ACK
 *               and landed inside the relaunched publish (INV: by its own
 *               round's ACK, which arrives while the round is still
 *               sending); where a write half's record lies in its EDT's
 *               queue, its pin is dropped by the continuation that the
 *               ACK's unit runs after the landing, and the record closes;
 *   write half (INV, OWNER read source: no flight; the rank that holds the
 *               write grant runs the round): a publish and a release of a
 *               holder that served no rank each bump the version, send
 *               nothing and leave no record in the EDT's queue, the release
 *               dropping its hold in its call and the round left idle; a
 *               release of a holder that served a rank
 *               sends that rank an INVALIDATE with the holder's token and
 *               nothing to the home, its record open with the pin held and
 *               the hold still counted, so that a revocation meanwhile ships
 *               nothing; the round's last ack closes the record, whose
 *               continuation drops the hold and, at that zero edge, ships
 *               the grant with its one rank word to the rank the revocation
 *               named; with the test's reference dropped while the round is
 *               armed, the last ack's frame closes the record, ends the
 *               round and drops the descriptor's last count, in that order;
 *   the teardown sweep: one count per open axis, a covered request's one;
 *   a self-send on a retired home descriptor (the grant request, the
 *               publish and the grant invalidate, as the cell compiles them;
 *               no rank sends itself an INV invalidate, since a round's
 *               targets never include the rank that runs it):
 *               the run ends at arts_db_miss naming the
 *               block and the message, after the one copy its own count takes
 *               (the grant request and the publish) or none for a liveness
 *               check (the bodies that borrow their caller's count), with no
 *               lookup of the name and no body run; a read request takes the
 *               wire's rule instead: VAL·OWNER's redirect of another rank's
 *               read request to the home's own rank, a hop, is answered GONE
 *               to that rank, echoing the request's token and landing, and
 *               (OWNER) a read request the home rank sends itself, opened by
 *               its reader and finding the home retired before its send
 *               looks, is answered GONE inline, which ends the landing the
 *               send drew and, the reader parked on it, ends the run naming
 *               the block.
 * Wherever the last reference goes inside a frame, nothing may touch the
 * descriptor once its deleter ran, and a deleter may run only once every
 * self-sent body around it returned.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
/* The fuzz points of the compiled sources are the scenarios' windows in every
 * tree; a tree without the injection hooks compiles them to nothing, so the
 * header's spelling is replaced before any source names it. */
#include "arts/system/schedfuzz.h"
#undef arts_sched_fuzz_point
static void tap_fuzz_point(void);
#define arts_sched_fuzz_point() tap_fuzz_point()

/* The destroy's counters, counted whatever the tree's counter set. */
#include "arts/counter/Preamble.h"
#include <stdint.h>
static uint64_t g_n_gone, g_n_deferred, g_n_covered;
/* The acquire census: each served acquisition, remote or local. */
static uint64_t g_n_remote, g_n_local;
#undef INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY
#define INCREMENT_NUM_DB_ACQUIRE_REMOTE_BY(v) ((void)(g_n_remote += (v)))
#undef INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY
#define INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(v) ((void)(g_n_local += (v)))
#undef INCREMENT_NUM_DB_GONE_BY
#define INCREMENT_NUM_DB_GONE_BY(v) ((void)(g_n_gone += (v)))
#undef INCREMENT_NUM_DB_NOTICE_DEFERRED_BY
#define INCREMENT_NUM_DB_NOTICE_DEFERRED_BY(v) ((void)(g_n_deferred += (v)))
#undef INCREMENT_NUM_DB_READ_COVERED_BY
#define INCREMENT_NUM_DB_READ_COVERED_BY(v) ((void)(g_n_covered += (v)))

/* The self-sends the scenarios drive run their bodies inside this bracket,
 * which counts the depth and refuses every self-send the unit does not list. */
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
#include "move_stubs.h"
/* The home's retire is seen at its entry (arts_db_destroy_retire, below). */
#define arts_db_destroy_retire arts_db_destroy_retire_body
bool arts_db_destroy_retire(struct arts_db_s *db);
#include "coherence/destroy.c"
#undef arts_db_destroy_retire
#include "coherence/grant.c"
#include "coherence/grant_queue.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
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
/* A reader's acquire tests the rank's right and copy, then draws its node,
 * then parks by its exchange: the draw is the window between the test and
 * the exchange, where a scenario runs what other threads do meanwhile. */
static uint32_t tap_reader_alloc(struct arts_db_reader_pool_s *pool);
#define arts_db_reader_alloc(pool) tap_reader_alloc(pool)
#ifdef ARTS_READ_SOURCE_OWNER
#include "coherence/inv/owner.c"
#else
#include "coherence/inv/home.c"
#endif
#undef arts_db_reader_alloc
#else
#ifdef ARTS_READ_SOURCE_OWNER
#include "coherence/val/owner.c"
#else
#include "coherence/val/home.c"
#endif
#endif
#include "utils/shared.c"
#if defined(ARTS_READ_SOURCE_HOME) || defined(ARTS_VALIDITY_INV)
/* Where the cell's write halves are records in the releasing EDT's queue,
 * the queue is compiled in; the rank's end never begins here. */
#define QUEUED_RECORDS 1
#define ARTS_EDT_QUEUE_RANK_END() false
#include "edt_queue.c"
#else
#define QUEUED_RECORDS 0
#endif

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#endif

#ifdef ARTS_READ_SOURCE_HOME
#define PUBLISHES 1 /* releases publish to the home: a flight axis exists */
#else
#define PUBLISHES 0
#endif
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The rank that holds the write grant keeps the list of the ranks it served
 * and runs the invalidation round: a grant carries the list, and a write
 * half is a record its rank's round closes. */
#define OWNER_ROUNDS 1
#else
#define OWNER_ROUNDS 0
#endif
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
#define WALKS 1 /* the teardown's quiescence walk is compiled */
#else
#define WALKS 0
#endif

#define HOME 0u
#define REQ 1u
/* A third rank, in the one scenario that runs three. */
#define OTHER 2u
#define SIZE 64u
/* A block whose GUID bounds its size: a first touch sends a landing. */
#define GUID_SIZED arts_db_name_make(HOME, 1u, 0x51u)
/* A zero-size block's: its name bounds its size at 0. */
#define GUID_EMPTY arts_db_name_make(HOME, 0u, 0x53u)

unsigned int arts_global_rank_id = REQ;
unsigned int arts_global_rank_count = 2u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"
#include "guard_stub.h"

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL token_axis_pairing_valinv: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

/* Set in a scenario's child whose step must end the run. */
static bool g_expect_abort;
#define EXPECTED_ABORT 42
/* Set where the step is a GONE that ends the run: the landing it names must
 * be ended by then (the child's exit status says it is not). */
static bool g_gone_ends_landing;
static int64_t g_landings;
#define LANDING_LEFT 43

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  if (g_expect_abort) {
    if (g_gone_ends_landing && g_landings != 0) {
      _exit(LANDING_LEFT);
    }
    _exit(rc == 1 ? EXPECTED_ABORT : 1);
  }
  printf("FAIL token_axis_pairing_valinv: %s: the runtime aborted\n",
         g_scenario);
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

#if !defined(__SANITIZE_ADDRESS__)
/* A frame that reads a descriptor whose deleter filled it follows the fill
 * as pointers and faults; the report names the scenario (stdout is
 * unbuffered). */
static void on_fault(int sig) {
  static const char head[] = "FAIL token_axis_pairing_valinv: ";
  static const char tail[] = ": a frame faulted\n";
  (void)sig;
  (void)!write(1, head, sizeof(head) - 1u);
  (void)!write(1, g_scenario, strlen(g_scenario));
  (void)!write(1, tail, sizeof(tail) - 1u);
  _exit(1);
}
#endif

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
/* A scenario acts inside a window through a hook, which stays armed until it
 * reports that it acted. */
static bool (*g_fuzz_hook)(void);
static void tap_fuzz_point(void) {
  bool (*h)(void) = g_fuzz_hook;
  if (h != NULL) {
    g_fuzz_hook = NULL;
    if (!h()) {
      g_fuzz_hook = h;
    }
  }
}
#ifdef ARTS_VALIDITY_INV
/* A scenario's step armed to run inside the next reader's acquire, after its
 * test of the right and before its exchange, once. */
static void (*g_at_reader_alloc)(void);
static uint32_t tap_reader_alloc(struct arts_db_reader_pool_s *pool) {
  void (*step)(void) = g_at_reader_alloc;
  if (step != NULL) {
    g_at_reader_alloc = NULL;
    step();
  }
  return arts_db_reader_alloc(pool);
}
#endif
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
    printf("FAIL token_axis_pairing_valinv: %s: %s reached\n", g_scenario,     \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
#if !WALKS
UNREACHED(arts_guid_kind_t arts_guid_get_kind(arts_guid_t g))
UNREACHED(void arts_route_table_iterator_reset(arts_route_table_iterator_t *i,
                                               arts_route_table_t *t))
UNREACHED(
    arts_route_item_t *arts_route_table_iterate(arts_route_table_iterator_t *i))
UNREACHED(unsigned int arts_route_table_parked_count(arts_route_table_t *t))
#endif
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
UNREACHED(bool arts_edt_admitted(arts_shared_ptr_t h))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install(
    struct arts_db_cache_s *c, uint64_t v, const void *d, uint64_t s))
UNREACHED(void arts_db_buf_bump_inplace(struct arts_db_cache_s *c, uint64_t v))

/* ---- the buffer plane: the slot is real, a landing is a heap stand-in ---- */

static int64_t g_landings; /* drawn and not yet ended */
/* What a scenario names a landing left drawn at its end, if not the plain
 * miscount. */
static const char *g_landing_why;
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
/* A scenario's step armed to run once a request has drawn its landing, before
 * the request leaves: the send of a read request this rank sends itself draws
 * it before it looks at its home's liveness. */
static void (*g_at_draw)(void);
static void in_draw(void) {
  void (*step)(void) = g_at_draw;
  if (step != NULL) {
    g_at_draw = NULL;
    step();
  }
}
/* The landings drawn and not yet ended, so an end names one of them. */
#define MAXLANDINGS 8
static struct arts_db_buffer_s *g_drawn[MAXLANDINGS];
struct arts_db_buffer_s *
arts_db_buf_landing_alloc(uint64_t db_size, struct arts_rdzv_landing_s *out) {
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + db_size);
  int i = 0;
  while (i < MAXLANDINGS && g_drawn[i] != NULL) {
    i++;
  }
  if (i == MAXLANDINGS) {
    fail("too many landings drawn");
  }
  g_drawn[i] = b;
  g_landings++;
  out->addr = 0x1000u;
  out->key = 1u;
  out->txid = ++g_txid;
  out->cookie = (uint64_t)(uintptr_t)b;
  in_draw();
  return b;
}
static void landing_end(struct arts_db_buffer_s *b) {
  int i = 0;
  while (i < MAXLANDINGS && (b == NULL || g_drawn[i] != b)) {
    i++;
  }
  if (i == MAXLANDINGS) {
    fail("a landing ended that was not drawn, or not any more");
  }
  g_drawn[i] = NULL;
  free(b);
  g_landings--;
}
/* A scenario's step armed to run inside an answer's install, or inside the
 * end of the landing an answer brought nothing into, once. */
static void (*g_in_install)(void);
static void in_install(void) {
  void (*step)(void) = g_in_install;
  if (step != NULL) {
    g_in_install = NULL;
    step();
  }
}
void arts_db_buf_landing_return(struct arts_db_buffer_s *b) {
  in_install();
  landing_end(b);
}
static void landing_buf_free(void *p) { free(p); }
/* The landing becomes the slot's buffer. */
static void landing_installed(struct arts_db_cache_s *c, uint64_t v,
                              struct arts_db_buffer_s *l) {
  int i = 0;
  while (i < MAXLANDINGS && g_drawn[i] != l) {
    i++;
  }
  if (i == MAXLANDINGS) {
    fail("an install published a landing that was not drawn");
  }
  g_drawn[i] = NULL;
  g_landings--;
  atomic_store_explicit(&l->version, v, memory_order_relaxed);
  l->cb = arts_shared_make(l, landing_buf_free);
  arts_shared_slot_store(&c->buffer, l->cb);
}
/* Under INV an answer's readers need its bytes, so it always fills an empty
 * slot. */
#ifdef ARTS_VALIDITY_INV
#define FILLS_EMPTY true
#else
#define FILLS_EMPTY false
#endif
/* The landings an answer that moved no bytes offered as the cache's storage,
 * and how many of them found a buffer in the slot already, which the buffer
 * plane's install-if-absent keeps, ending the landing. */
static int g_adopts;
static int g_adopts_on_full;
bool arts_db_buf_adopt_landing(struct arts_db_cache_s *c, uint64_t v,
                               struct arts_db_buffer_s *l, uint64_t s) {
  (void)s;
  in_install();
  g_adopts++;
  arts_shared_ptr_t h = arts_shared_slot_load(&c->buffer);
  if (h != NULL) {
    g_adopts_on_full++;
    arts_shared_release(&h);
  } else if (FILLS_EMPTY) {
    landing_installed(c, v, l);
    return true;
  }
  (void)v;
  landing_end(l);
  return true;
}
/* The version the last landed install offered the slot. */
static uint64_t g_installed_v;
/* Set where a scenario reads which buffer a reader was served: a landed
 * install then publishes its landing into the slot as the buffer plane does
 * when the version is above the slot's, instead of only ending it. */
static bool g_install_publishes;
struct arts_db_buffer_s *arts_db_buf_install_landed(struct arts_db_cache_s *c,
                                                    uint64_t v,
                                                    struct arts_db_buffer_s *l,
                                                    uint64_t s) {
  (void)s;
  in_install();
  g_installed_v = v;
  arts_shared_ptr_t h = arts_shared_slot_load(&c->buffer);
  struct arts_db_buffer_s *cur = (struct arts_db_buffer_s *)arts_shared_get(h);
  bool newer =
      cur == NULL ||
      v > atomic_load_explicit(&cur->version, memory_order_relaxed);
  arts_shared_release(&h);
  if (!(g_install_publishes || (FILLS_EMPTY && cur == NULL)) || !newer) {
    landing_end(l);
    return NULL;
  }
  landing_installed(c, v, l);
  return NULL;
}
#ifdef ARTS_DEBUG_LANDING_BALANCE
int64_t arts_db_landings_outstanding(void) { return g_landings; }
#endif

/* ---- the rendezvous plane: an expectation held for the test to fire ---- */

static void (*g_expect_cb)(void *);
static void (*g_expect_discard)(void *);
static void *g_expect_arg;

void arts_net_rdzv_expect(uint64_t txid, uint64_t len, void (*on_data)(void *),
                          void (*on_discard)(void *), void *arg) {
  (void)txid;
  (void)len;
  if (g_expect_arg != NULL) {
    fail("a second expectation while one is held");
  }
  g_expect_cb = on_data;
  g_expect_discard = on_discard;
  g_expect_arg = arg;
}
uint64_t arts_net_rdzv_txid_next(void) { return ++g_txid; }

static void pairing_fire(bool data) {
  void *arg = g_expect_arg;
  void (*f)(void *) = data ? g_expect_cb : g_expect_discard;
  g_expect_arg = NULL;
  if (arg == NULL || f == NULL) {
    fail("no expectation to fire");
  }
  f(arg);
}

/* ---- the wire: requests are captured, answers built from them ---- */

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
/* The round word of the home a destroy notice names, and whether its retire
 * detached it. */
static uint32_t notice_due(arts_guid_t guid);
static bool home_retired(arts_guid_t guid);

/* A scenario's stand-in for the other rank answering at once, on another
 * thread, while the sender is still running: called once, when a message of
 * the armed type leaves. */
static void (*g_send_hook)(void);
static unsigned int g_send_hook_type;

/* The scenario's block was retired: a home live at its round's retire, a
 * cache detached by the route table's retire. */
static bool g_retired;

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  if (g_nsent == MAXSENT || length > sizeof(g_sent[0].buf)) {
    fail("too many messages");
  }
  /* A roster rank is told of the destroy only by the frame whose begin won
   * the block's round, after that frame's retire, so no notice precedes the
   * retire. */
  if (((struct arts_msg_header_s *)message)->message_type ==
          MSG_DB_CACHE_DESTROY &&
      !home_retired(
          ((struct arts_msg_cache_destroy_packet_s *)message)->db_guid)) {
    fail("a destroy notice left before the block's retire");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  /* The winning frame's thread lists the home before its first notice. */
  if (((struct arts_msg_header_s *)message)->message_type ==
          MSG_DB_CACHE_DESTROY &&
      arts_db_retired_home_probe(
          0u, ((struct arts_msg_cache_destroy_packet_s *)message)->db_guid)
              .named != 1u) {
    fail("a destroy notice left before its home was listed");
  }
#endif
  g_sent[g_nsent].rank = rank;
  g_sent[g_nsent].type = ((struct arts_msg_header_s *)message)->message_type;
  g_sent[g_nsent].len = length;
  g_sent[g_nsent].due =
      g_sent[g_nsent].type == MSG_DB_CACHE_DESTROY
          ? notice_due(
                ((struct arts_msg_cache_destroy_packet_s *)message)->db_guid)
          : 0u;
  memcpy(g_sent[g_nsent].buf, message, length);
  g_nsent++;
  void (*h)(void) = g_send_hook;
  if (h != NULL && g_sent[g_nsent - 1].type == g_send_hook_type) {
    g_send_hook = NULL;
    h();
  }
}

/* A grant's ship from this rank: its header is captured as any message, and
 * the inline map that follows it is freed as the send would free it. */
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_payload)(void *)) {
  (void)offset;
  (void)size;
  if (free_payload != NULL) {
    free_payload(payload);
  }
  arts_transport_send_async(rank, message, length);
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

/* The route table's liveness: a handle is live while its control block's tag
 * names the block, and a retire clears it. */
bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t g) {
  return h != NULL && arts_shared_tag(h) == (uint64_t)g;
}

/* A copy of the live handle, and NULL for a retired one, as the route
 * table's. */
static size_t g_db_bytes;
static int g_copy_live_calls;
/* Set where the caller whose copy is refused reads nothing of the descriptor
 * (a self-send that ends the run at its miss); a read request's refused copy
 * is answered GONE, which reads it through the request's token. */
static bool g_refused_unread;
arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                             arts_guid_t g) {
  g_copy_live_calls++;
  if (!arts_route_table_live(h, g)) {
    /* The fill stands for the descriptor's release. */
    if (g_refused_unread) {
      memset(arts_shared_get(h), 0xA5, g_db_bytes);
    }
    return NULL;
  }
  return arts_shared_copy(h);
}

/* The depth tells the deleter whether it runs inside a self-sent body.  Each
 * live self-send takes exactly one copy, and only the messages the unit
 * drives are accepted. */
static int g_dispatch_depth;
static int g_copy_live_seen;

static void self_enter(const char *what) {
  if (strcmp(what, "MSG_DB_GRANT_REQUEST") != 0 &&
#if PUBLISHES
      strcmp(what, "MSG_DB_PUBLISH") != 0 &&
#endif
#ifdef ARTS_VALIDITY_VAL
      strcmp(what, "MSG_DB_SNAPSHOT_REQUEST") != 0) {
#else
      strcmp(what, "MSG_DB_INV_REQUEST") != 0) {
#endif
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
 * (1 where the self-send runs under its own count, 0 where it checks
 * liveness). */
static arts_guid_t g_miss_guid;
static const char *g_miss_what;
static int g_miss_copies;

_Noreturn void arts_db_miss(arts_guid_t db_guid, const char *what) {
  if (!g_expect_abort || g_miss_what == NULL) {
    char m[160];
    snprintf(m, sizeof(m),
             "a miss no scenario expected: data block %lu: %s found no block",
             (unsigned long)db_guid, what);
    fail(m);
  }
  if (db_guid != g_miss_guid) {
    fail("the miss named another block");
  }
  if (strcmp(what, g_miss_what) != 0) {
    fail("the miss named another message");
  }
  if (g_copy_live_calls - g_copy_live_seen != g_miss_copies) {
    fail("the miss followed another number of copies than the self-send's");
  }
  g_miss_what = NULL;
  arts_exit(1, ARTS_EXIT_RUNTIME_ERROR);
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
/* The EDTs woken, in the order they woke, and how many INVALIDATE acks had
 * left by each wake. */
#define MAXWOKEN 16
static struct arts_edt_s *g_woken[MAXWOKEN];
static int g_acks_at_wake[MAXWOKEN];
/* A scenario's step, run once at the wake of one EDT, after its slot
 * resolved: the work that EDT's body, on another thread, or other threads do
 * while the thread that woke it has not yet returned. */
static struct arts_edt_s *g_wake_step_edt;
static void (*g_wake_step)(void);
/* The next woken waiter's EDT destroys the block in its body and completes:
 * its release drops the buffer hold its slot resolved to, and the test's
 * reference, which stands for the install's and the EDT's, goes at the
 * wake. */
static bool g_wake_drops_ref;
static struct arts_db_s *g_db;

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
/* The buffer hold the slot's resolver handed the EDT, which the EDT's release
 * drops after the arm's own release. */
static void release_buffer_hold(struct arts_edt_s *edt) {
  struct arts_db_buffer_s *b = arts_db_buf_from_data(edt->dep_acq[0].ptr);
  edt->dep_acq[0].ptr = NULL;
  if (b != NULL) {
    arts_shared_ptr_t h = b->cb;
    arts_db_buf_release(&h);
  }
}
void arts_db_acquire_account(struct arts_edt_s *edt) {
  if (g_wakes < MAXWOKEN) {
    g_woken[g_wakes] = edt;
    g_acks_at_wake[g_wakes] = count_sent(MSG_DB_INV_INVALIDATE_ACK);
  }
  g_wakes++;
  if (g_wake_drops_ref) {
    g_wake_drops_ref = false;
    release_buffer_hold(edt);
    arts_shared_ptr_t h = g_db->self_cb;
    arts_shared_release(&h);
  }
  if (g_wake_step != NULL && edt == g_wake_step_edt) {
    void (*step)(void) = g_wake_step;
    g_wake_step = NULL;
    step();
  }
}
/* A dependence the frame that fired it resolved on the spot: a read's local
 * hit wakes its EDT; a write turn taken there had no request, which no
 * scenario makes. */
void arts_db_acquire_resolved(struct arts_edt_s *edt, unsigned int slot) {
  if (((arts_edt_dep_t *)arts_get_depv(edt))[slot].mode != DB_MODE_RO) {
    fail("a write turn taken without a request");
  }
  arts_db_acquire_account(edt);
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

/* The arrivals of a write permission that served readers parked on this
 * rank's read request, as the scenario expects them counted. */
static uint64_t g_expect_covered;

/* The destroy answers this rank deferred to a read request and has not sent,
 * where the teardown counts them for its information line; -1 where the tree
 * does not. */
static int64_t answers_owed(void) {
#if WALKS
  return atomic_load_explicit(&g_notice_answers_owed, memory_order_relaxed);
#else
  return -1;
#endif
}
static bool answers_owed_are(int64_t n) {
  int64_t a = answers_owed();
  return a < 0 || a == n;
}

/* The counts every scenario ends with: each deferred answer uncounted by
 * the closer that sent it, and the covers as the scenario expects. */
static void counts_at_end(void) {
  if (!answers_owed_are(0)) {
    fail("a deferred destroy answer the closer sent is still counted");
  }
  if (g_n_covered != g_expect_covered) {
    char m[96];
    snprintf(m, sizeof(m), "%llu covers served readers, expected %llu",
             (unsigned long long)g_n_covered,
             (unsigned long long)g_expect_covered);
    fail(m);
  }
}

static int g_deleted;
/* The scenario's descriptor is its block's home. */
static bool g_db_home;
/* A second home on this rank, in the scenario that runs two: its deleter's
 * runs, and whether its retire found it live. */
static struct arts_db_s *g_db2;
static int g_deleted2;
static bool g_retired2;
/* Retires that found the block retired already. */
static int g_retire_misses;
/* A home's removals from its route slot, and the teardown's takes. */
static int g_left, g_takes;
/* The deleter fills the descriptor and keeps it (poisoned under the address
 * sanitizer) instead of freeing it, so a frame that touches it afterwards is
 * caught: a write by the fill check, a read by the sanitizer, or by the fill
 * read as pointers. */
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

/* A requester's first-touch cache, or (home) the block's home descriptor of a
 * block a remote creator made.  The control block holds the test's
 * reference, which stands for the install's.  A cache is the stub a first
 * touch allocates, which ends where the home's fields begin, and a home the
 * whole descriptor; each allocation ends at that size, so a frame that reads a
 * home field of a cache reads past its allocation. */
/* The block's creator, which holds the right until a revocation or its
 * hand-back moves it. */
static unsigned int g_creator;

static void begin_as(const char *name, arts_guid_t guid, bool home,
                     unsigned int creator, uint64_t size) {
  g_scenario = name;
  g_creator = creator;
  g_db_home = home;
  arts_global_rank_id = home ? HOME : REQ;
  size_t sz =
      home ? sizeof(struct arts_db_s) : (size_t)arts_db_cache_stub_size();
  void *mem = NULL;
  if (home) {
    if (posix_memalign(&mem, 64, sz) != 0) {
      fail("no memory for the descriptor");
    }
    memset(mem, 0, sz);
  } else {
    mem = guard_stub_alloc(sz, _Alignof(struct arts_db_s));
    GUARD_STUB_CHECK_LAYOUT(sz);
  }
  g_db_bytes = sz;
  g_db = (struct arts_db_s *)mem;
  g_db->db_type = ARTS_DB;
  arts_db_init_kind_t kind = ARTS_DB_INIT_STUB;
  if (home) {
    kind = creator == HOME ? ARTS_DB_INIT_CREATOR_HOME : ARTS_DB_INIT_HOME_RECV;
  }
  arts_db_cache_init(&g_db->cache, guid, size, kind, creator);
  g_db->self_cb = arts_shared_make(g_db, db_deleter);
  arts_shared_set_tag(g_db->self_cb, (uint64_t)guid);
  g_deleted = 0;
  g_nsent = 0;
  g_wakes = 0;
  g_nedts = 0;
  g_expect_arg = NULL;
  g_retire_misses = 0;
  g_retired = false;
  g_left = 0;
  g_takes = 0;
  g_db2 = NULL;
  g_deleted2 = 0;
  g_retired2 = false;
  g_send_hook = NULL;
  g_n_gone = 0u;
  g_n_deferred = 0u;
  g_n_covered = 0u;
  g_expect_covered = 0u;
  g_n_remote = 0u;
  g_n_local = 0u;
  g_wake_step = NULL;
  g_wake_step_edt = NULL;
  g_adopts = 0;
  g_installed_v = 0u;
  g_landing_why = NULL;
  g_gone_ends_landing = false;
  g_in_install = NULL;
  g_at_draw = NULL;
  g_refused_unread = false;
  g_copy_live_seen = g_copy_live_calls;
}

static void begin(const char *name, arts_guid_t guid, bool home) {
  begin_as(name, guid, home, REQ, home ? SIZE : 0u);
}

/* The block's retire, as the route table's: its control block's tag goes. */
static void retire(void) { arts_shared_set_tag(g_db->self_cb, 0u); }

static void db2_deleter(void *p) {
  if (p != g_db2) {
    fail("the deleter ran on another object");
  }
  g_deleted2++;
  arts_db_cache_destructor(&g_db2->cache);
  free(g_db2);
}

static struct arts_db_s *home_named(arts_guid_t guid) {
  if (g_db2 != NULL && g_deleted2 == 0 && g_db2->cache.db_guid == guid) {
    return g_db2;
  }
  if (g_db == NULL || g_db->cache.db_guid != guid) {
    fail("a notice names a block no scenario made");
  }
  return g_db;
}
static uint32_t notice_due(arts_guid_t guid) {
  return atomic_load_explicit(&home_named(guid)->destroy_round.due,
                              memory_order_relaxed);
}
static bool home_retired(arts_guid_t guid) {
  return home_named(guid) == g_db2 ? g_retired2 : g_retired;
}

/* A home is retired by its round's frame (arts_db_destroy_retire, seen here
 * at its entry) only inside its round, after the begin and with the frame's
 * unit still owed: the retire marks it with its window tag, says whether it was
 * live and leaves it in its route slot with the install's reference, which the
 * test's stands for; a retire that finds the home not live (its tag not its
 * name) answers false and is counted (g_retire_misses).  The reference leaves
 * at the round's end, which takes the home out of its slot, or is handed to the
 * teardown's take of an open round's home.  A cache is still retired as the
 * route table's single flight (arts_ooo_retire): the first clears the tag and
 * drops the install's reference; a home never goes that way.  A scenario's step
 * armed for a cache's retire entry runs before the tag goes, once. */
static void (*g_at_retire)(void);
static void retired_in_round(struct arts_db_s *home) {
  uint32_t due =
      atomic_load_explicit(&home->destroy_round.due, memory_order_relaxed);
  if ((due & ARTS_DB_ROUND_BEGUN) == 0u || (due & ARTS_DB_ROUND_UNITS) == 0u) {
    fail("the home was retired outside its destroy round");
  }
}
static bool is_home(const struct arts_db_s *db) {
  return (g_db2 != NULL && g_deleted2 == 0 && db == g_db2) ||
         (db == g_db && g_db_home);
}
bool arts_db_destroy_retire(struct arts_db_s *db) {
  if (!is_home(db)) {
    fail("a home's retire of another object");
  }
  retired_in_round(db);
  bool live = arts_shared_tag(db->self_cb) == (uint64_t)db->cache.db_guid;
  if (arts_db_destroy_retire_body(db) != live) {
    fail("the retire's answer is not whether the home was live");
  }
  g_retire_misses += !live;
  if (db == g_db2) {
    g_retired2 = g_retired2 || live;
  } else {
    g_retired = g_retired || live;
  }
  return live;
}
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  if (is_home((const struct arts_db_s *)arts_shared_get(cb))) {
    fail("a home left its route slot at its retire");
  }
  void (*step)(void) = g_at_retire;
  if (step != NULL && cb == g_db->self_cb) {
    g_at_retire = NULL;
    step();
  }
  if (cb != g_db->self_cb) {
    fail("a retire of another object");
  }
  if (arts_shared_tag(cb) != (uint64_t)key) {
    g_retire_misses++;
    return false;
  }
  arts_shared_set_tag(cb, 0u);
  g_retired = true;
  arts_shared_ptr_t h = cb;
  arts_shared_release(&h);
  return true;
}

/* The round's end takes its home out of its route slot, once: the round begun
 * with no unit left, the home retired; the install's reference leaves.  The
 * teardown's take of an open round's home hands that reference to the
 * caller. */
bool arts_route_table_set_destroyed_if(arts_guid_t key, arts_shared_ptr_t cb) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(cb);
  if (db == NULL || db->cache.db_guid != key || !is_home(db)) {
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
bool arts_route_table_sweep_take(arts_shared_ptr_t cb) {
  if (!is_home((const struct arts_db_s *)arts_shared_get(cb))) {
    fail("the sweep took another object than a home");
  }
  g_takes++;
  return true;
}

/* A woken EDT's slot holds a buffer until the release the scenario stands in
 * for drops it. */
static void free_edts(void) {
  for (int i = 0; i < g_nedts; i++) {
    if (g_edts[i]->acq[0].ptr != NULL) {
      if (!FILLS_EMPTY || g_install_publishes) {
        fail("an EDT's buffer hold was never released");
      }
      release_buffer_hold(&g_edts[i]->edt);
    }
    free(g_edts[i]);
  }
}

static void end(int wakes) {
  if (g_wakes != wakes) {
    char m[96];
    snprintf(m, sizeof(m), "%d waiters woke, expected %d", g_wakes, wakes);
    fail(m);
  }
  counts_at_end();
  if (g_expect_arg != NULL) {
    fail("an expectation left unfired");
  }
  if (g_retire_misses != 0) {
    fail("a retire found the block retired already");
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
    fail(g_landing_why != NULL ? g_landing_why
                               : "a landing was not ended exactly once");
  }
  free_edts();
  printf("ok   %s\n", g_scenario);
}

/* After a scenario whose last reference a woken writer dropped: the deleter
 * ran exactly once the frames let go, and nothing wrote the descriptor
 * after it. */
static void end_dropped(int wakes) {
  if (g_wakes != wakes) {
    char m[96];
    snprintf(m, sizeof(m), "%d waiters woke, expected %d", g_wakes, wakes);
    fail(m);
  }
  counts_at_end();
  if (g_expect_arg != NULL) {
    fail("an expectation left unfired");
  }
  if (g_retire_misses != 0) {
    fail("a retire found the block retired already");
  }
  if (g_deleted != 1 || g_poisoned == NULL) {
    fail("the deleter did not run once the frames let go");
  }
  if (g_landings != 0) {
    fail(g_landing_why != NULL ? g_landing_why
                               : "a landing was not ended exactly once");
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
  free_edts();
  printf("ok   %s\n", g_scenario);
}

static struct fake_edt *new_edt(arts_db_access_mode_t mode) {
  struct fake_edt *f = (struct fake_edt *)calloc(1, sizeof(*f));
  f->edt.guid = 0xed0u + (arts_guid_t)g_nedts;
  f->edt.depc = 1u;
  f->edt.dep_acq = f->acq;
  f->depv[0].guid = g_db->cache.db_guid;
  f->depv[0].mode = mode;
  /* The slot's pin, which the firing frame stores; borrowed here, never
   * dropped. */
  f->acq[0].pin = g_db->self_cb;
  g_edts[g_nedts++] = f;
  return f;
}

/* An EDT acquiring the block in `mode` through the arm's acquire body. */
static void acquire(arts_db_access_mode_t mode) {
  struct fake_edt *f = new_edt(mode);
  struct arts_db_acquire_args_s a = {
      .edt = &f->edt, .db_guid = g_db->cache.db_guid, .slot = 0u};
  arts_handler_db_acquire(g_db, &a);
}

/* ---- answers, built from the requests ---- */

#ifdef ARTS_VALIDITY_VAL
static const struct arts_msg_snapshot_request_packet_s *read_request(int nth) {
  return (const struct arts_msg_snapshot_request_packet_s *)sent(
      MSG_DB_SNAPSHOT_REQUEST, nth);
}

/* An answer to request r naming `version`: kind 0 nothing moved, 1 a
 * one-sided payload into `landing`. */
static void read_reply(const struct arts_msg_snapshot_request_packet_s *r,
                       uint32_t kind, uint64_t version,
                       const struct arts_rdzv_landing_s *landing) {
  struct arts_db_snapshot_response_args_s a = {
      .db_guid = r->db_guid,
      .token = r->token,
      .data_present = kind,
      .version = version,
      .db_size = r->db_guid == GUID_EMPTY ? 0u : SIZE,
      .rdzv_txid = kind == 1u ? landing->txid : 0u,
      .rdzv_cookie = landing->cookie,
  };
  /* A read answer on the wire comes from another rank (the dispatcher's
   * serve section). */
  uint8_t census = arts_db_census_serving(true);
  arts_handler_db_snapshot_response(&a);
  arts_db_census_served(census);
}

/* The nth request's answer naming `version`, into the landing it named. */
static void read_answer_at(int nth, uint32_t kind, uint64_t version) {
  const struct arts_msg_snapshot_request_packet_s *r = read_request(nth);
  struct arts_rdzv_landing_s l = {.addr = r->rdzv.addr,
                                  .key = r->rdzv.key,
                                  .txid = r->rdzv.txid,
                                  .cookie = r->rdzv.cookie};
  read_reply(r, kind, version, &l);
}
#else
static const struct arts_msg_inv_request_packet_s *read_request(int nth) {
  return (const struct arts_msg_inv_request_packet_s *)sent(MSG_DB_INV_REQUEST,
                                                            nth);
}

/* An answer to request r naming `version`: kind 0 a deliver that moves no
 * bytes and names `landing` (the requester adopts or returns it), 1 a
 * one-sided payload into `landing`. */
static void read_reply(const struct arts_msg_inv_request_packet_s *r,
                       uint32_t kind, uint64_t version,
                       const struct arts_rdzv_landing_s *landing) {
  struct arts_msg_inv_deliver_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = HOME;
  p.db_guid = r->db_guid;
  p.version = version;
  p.data_size = r->db_guid == GUID_EMPTY ? 0u : SIZE;
  p.rdzv_txid = kind == 1u ? landing->txid : 0u;
  p.rdzv_cookie = landing->cookie;
  p.token = r->token;
  arts_handler_db_inv_deliver(&p, sizeof(p));
}

/* The nth request's answer naming `version`, into the landing it named. */
static void read_answer_at(int nth, uint32_t kind, uint64_t version) {
  const struct arts_msg_inv_request_packet_s *r = read_request(nth);
  struct arts_rdzv_landing_s l = {.addr = r->rdzv.addr,
                                  .key = r->rdzv.key,
                                  .txid = r->rdzv.txid,
                                  .cookie = r->rdzv.cookie};
  read_reply(r, kind, version, &l);
}
#endif

/* The nth request's answer, into the landing it named: one that moves bytes
 * names version 3, one that moves none version 0. */
static void read_answer(int nth, uint32_t kind) {
  read_answer_at(nth, kind, kind == 1u ? 3u : 0u);
}

static const struct arts_msg_grant_request_packet_s *write_request(int nth) {
  return (const struct arts_msg_grant_request_packet_s *)sent(
      MSG_DB_GRANT_REQUEST, nth);
}

/* The nth write request names the version its cache holds: none in every
 * scenario here. */
static void write_holds_none(int nth) {
  if (write_request(nth)->have_version != ARTS_GRANT_VERSION_NONE) {
    fail("a write request names a version its cache does not hold");
  }
}

/* A GRANT_RESPONSE as its shipper sends it: the header, then the cell's
 * trailer and nothing after it.  The trailer is a version map with no entry
 * (its count field alone) on every cell but INV under the OWNER read source,
 * where it is one rank word per word of a rank list of the run, which the
 * header counts: the shipper's list of the ranks it served, with the shipper
 * itself. */
struct grant_msg {
  struct arts_msg_grant_response_packet_s hdr;
#if OWNER_ROUNDS
  struct arts_msg_rank_word_s words[1];
#else
  uint32_t map[2];
#endif
};
/* The ranks the next grant's shipper served, beside itself: none unless a
 * scenario names some, for one grant. */
static uint64_t g_shipper_served;
/* The header's trailer count set for `shipper`, and the message's size. */
static size_t grant_msg_trailer(struct grant_msg *m, unsigned int shipper) {
#if OWNER_ROUNDS
  /* One word holds a run of up to 64 ranks. */
  if ((arts_global_rank_count + 63u) / 64u != 1u) {
    fail("the unit's grant carries one rank word");
  }
  m->hdr.trailer_count = 1u;
  m->words[0].bits = g_shipper_served | ((uint64_t)1 << shipper);
#else
  (void)shipper;
  m->hdr.trailer_count = 0u;
#endif
  g_shipper_served = 0u;
  return sizeof(*m);
}

/* The grant, from another rank: no payload, or a one-sided one. */
static void write_answer(int nth, bool payload) {
  const struct arts_msg_grant_request_packet_s *r = write_request(nth);
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.message_type = MSG_DB_GRANT_RESPONSE;
  m.hdr.header.rank = HOME;
  m.hdr.db_guid = r->db_guid;
  m.hdr.version = payload ? 3u : 0u;
  m.hdr.data_size = r->db_guid == GUID_EMPTY ? 0u : SIZE;
  m.hdr.rdzv_txid = payload ? r->rdzv.txid : 0u;
  m.hdr.rdzv_cookie = r->rdzv.cookie;
  m.hdr.token = r->token;
  size_t size = grant_msg_trailer(&m, HOME);
  arts_handler_db_grant_response(&m, size);
}

/* Under OWNER the request closes at the CONFIRM_ACK, which answers the
 * CONFIRM the grant's commit sent: the nth grant's. */
static void confirm_ack_at(int nth) {
#ifdef ARTS_READ_SOURCE_OWNER
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(MSG_DB_GRANT_CONFIRM,
                                                           nth);
  if (c->token != arts_db_token(g_db)) {
    fail("a CONFIRM names another descriptor");
  }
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

static void confirm_ack(void) { confirm_ack_at(0); }

static int read_requests(void) {
  return count_sent(MSG_DB_SNAPSHOT_REQUEST) + count_sent(MSG_DB_INV_REQUEST);
}

/* In a child: `step` must end the run, printing `line` when one is given;
 * nothing it does reaches this process.  The child's output is read here: its
 * fatal line is the expected outcome, not a verdict of this test's run, and a
 * check of this test that the child failed is reported with its own line. */
static void child_ends_run(void (*step)(void), const char *line,
                           const char *what) {
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe for the child's report");
  }
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    (void)dup2(fds[1], STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[0]);
    g_expect_abort = true;
    step();
    _exit(0);
  }
  (void)close(fds[1]);
  static char out[16384];
  const size_t half = sizeof(out) / 2u;
  size_t n = 0;
  ssize_t r;
  while ((r = read(fds[0], out + n, sizeof(out) - 1u - n)) > 0) {
    n += (size_t)r;
    if (n == sizeof(out) - 1u) {
      /* Keep the output's end, where the run's last lines are. */
      memmove(out, out + half, n - half);
      n -= half;
    }
  }
  out[n] = '\0';
  (void)close(fds[0]);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid) {
    fail(what);
  }
  const char *mine = strstr(out, "FAIL token_axis_pairing_valinv: ");
  if (mine != NULL) {
    printf("     the child: %.*s\n", (int)strcspn(mine, "\n"), mine);
    fail(what);
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == LANDING_LEFT) {
    fail("GONE ended the run before it ended the landing it names");
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != EXPECTED_ABORT ||
      (line != NULL && strstr(out, line) == NULL)) {
    fail(what);
  }
}

static void expect_fatal(void (*step)(void), const char *what) {
  child_ends_run(step, NULL, what);
}

/* In a child: `step` must end the run with the home's refusal of a request
 * from rank `from` that advertised no landing, printed by `plane`. */
static void expect_refused(void (*step)(void), unsigned int from,
                           const char *plane, const char *what) {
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
    step();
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
  char line[128];
  (void)snprintf(line, sizeof(line),
                 "%s: guid %lu: a request from rank %u advertised no landing "
                 "for a block of %u bytes",
                 plane, (unsigned long)g_db->cache.db_guid, from, SIZE);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != EXPECTED_ABORT || strstr(out, line) == NULL) {
    fail(what);
  }
}

/* In a child: `step` must return, the run going on, and leave what `served`
 * requires of it. */
static void expect_served(void (*step)(void), bool (*served)(void),
                          const char *what) {
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    (void)dup2(devnull, STDOUT_FILENO);
    (void)dup2(devnull, STDERR_FILENO);
    g_expect_abort = true;
    step();
    _exit(served() ? 0 : 1);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 0) {
    fail(what);
  }
}

/* ---- scenarios ---- */

static void read_answered(void) {
  begin("read axis closed by its answer", GUID_SIZED, false);
  acquire(DB_MODE_RO);
  read_answer(0, 0u);
  end(1);
}

#ifdef ARTS_VALIDITY_INV
static bool slot_empty(void) {
  arts_shared_ptr_t h = arts_shared_slot_load(&g_db->cache.buffer);
  const bool empty = h == NULL;
  arts_shared_release(&h);
  return empty;
}

/* A round that retires this rank's copy, for bytes at version 4. */
static bool copy_goes(void) {
  arts_handler_db_inv_invalidate(g_db, HOME, 0x7a7a00u, 4u);
  return true;
}
#ifdef ARTS_DEBUG_INJECTION
/* A reader found the valid copy, and a round takes it before the reader loads
 * the bytes: it fetches. */
static void copy_goes_before_its_load(void) {
  begin("a reader whose copy goes before its load fetches", GUID_SIZED, false);
  acquire(DB_MODE_RO);
  read_answer(0, 1u);
  pairing_fire(true);
  if (g_wakes != 1 || slot_empty()) {
    fail("the first fetch left no copy");
  }
  g_fuzz_hook = copy_goes;
  acquire(DB_MODE_RO);
  if (g_fuzz_hook != NULL || !slot_empty() || g_wakes != 1 ||
      count_sent(MSG_DB_INV_REQUEST) != 2) {
    fail("the reader did not fetch, or was woken with no bytes");
  }
  read_answer_at(1, 1u, 4u);
  pairing_fire(true);
  end(2);
}
#endif

/* A copy AT the version of the round that named it stays, and this rank's write
 * request names that version: a grant that then brings no bytes finds them. */
static void dataless_grant_finds_its_bytes(void) {
  begin("a grant without bytes finds the copy it was asked for", GUID_SIZED,
        false);
  acquire(DB_MODE_RO);
  read_answer_at(0, 1u, 4u);
  pairing_fire(true);
  (void)copy_goes();
  acquire(DB_MODE_RW);
  if (slot_empty() || write_request(0)->have_version != 4u) {
    fail("a copy at its round's version went, or the request does not name it");
  }
  arts_shared_ptr_t h = arts_shared_slot_load(&g_db->cache.buffer);
  const void *bytes = ((struct arts_db_buffer_s *)arts_shared_get(h))->data;
  arts_shared_release(&h);
  const int adopts_on_full = g_adopts_on_full;
  write_answer(0, false);
  confirm_ack_at(0);
  if (g_adopts_on_full != adopts_on_full + 1 || g_wakes != 2 ||
      g_edts[1]->acq[0].ptr != bytes) {
    fail("the writer was not given the bytes its rank had");
  }
  end(2);
}
#endif

/* A read request's closer reads no tag: on a descriptor retired with no
 * answer owed, as between a notice's retire and its decision, it commits as
 * on a live one, serving its cohort, and the notice's decision then finds the
 * request closed. */
static void read_retired(void) {
  begin("read answer on a descriptor retired with no answer owed commits",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  retire();
  read_answer(0, 0u);
  end(1);
}

static void read_paired(bool retired_first) {
  begin(retired_first ? "read pairing callback on a descriptor retired with no "
                        "answer owed commits"
                      : "read pairing callback closes the read axis",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  read_answer(0, 1u);
  if (retired_first) {
    retire();
  }
  pairing_fire(true);
  end(1);
}

static void read_discarded(void) {
  begin("read pairing discarded at teardown, the count the sweep's", GUID_SIZED,
        false);
  acquire(DB_MODE_RO);
  read_answer(0, 1u);
  /* Teardown order: the sweep releases through the word, the discard ends
   * only the landing. */
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  pairing_fire(false);
  end(0);
}

static void write_answered(bool payload) {
  begin(payload ? "write axis closed by a one-sided grant's pairing"
                : "write axis closed by its answer",
        GUID_SIZED, false);
  acquire(DB_MODE_RW);
  write_holds_none(0);
  write_answer(0, payload);
  if (payload) {
    pairing_fire(true);
  }
#if OWNER_ROUNDS
  /* The shipper's list, which the packet carried, joined this rank's by the
   * install, whether the packet or the payload's landing ran it. */
  if (atomic_load_explicit(&g_db->cache.served.words[0],
                           memory_order_acquire) != (uint64_t)1 << HOME) {
    fail("the install did not bring the shipper into this rank's list");
  }
#endif
  confirm_ack();
  end(1);
}

static void write_retired(int how) {
  static const char *names[] = {
      "write grant on a retired descriptor",
      "write pairing callback on a retired descriptor"};
  begin(names[how], GUID_SIZED, false);
  acquire(DB_MODE_RW);
  if (how == 0) {
    retire();
    write_answer(0, false);
  } else {
    write_answer(0, true);
    retire();
    pairing_fire(true);
  }
  end(0);
}

#ifdef ARTS_READ_SOURCE_OWNER
static void confirm_ack_retired(void) {
  begin("CONFIRM_ACK on a retired descriptor", GUID_SIZED, false);
  acquire(DB_MODE_RW);
  write_answer(0, false);
  retire();
  confirm_ack();
  end(0);
}
#endif

#ifdef ARTS_VALIDITY_VAL
#define WRITE_AXIS_IDLE VREQ_RW_IDLE
#define WRITE_AXIS_OPEN VREQ_RW_OPEN
#define WRITE_AXIS_SENT VREQ_RW_SENT
#else
#define WRITE_AXIS_IDLE INV_RW_IDLE
#define WRITE_AXIS_OPEN INV_RW_OPEN
#define WRITE_AXIS_SENT INV_RW_SENT
#endif

/* The write axis of the cache's request word. */
static uint32_t write_axis(void) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_RW(
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire));
#else
  return INV_CACHE_RW(
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire));
#endif
}

static bool write_axis_idle(void) { return write_axis() == WRITE_AXIS_IDLE; }

/* The writers parked on the cache's stack. */
static unsigned int parked_writers(void) {
  unsigned int n = 0u;
  for (arts_lf_link_t *l = atomic_load_explicit(&g_db->cache.pending_rw.head,
                                                memory_order_relaxed);
       l != NULL; l = atomic_load_explicit(&l->next, memory_order_relaxed)) {
    n++;
  }
  return n;
}

#ifdef ARTS_DEBUG_INJECTION
/* Inside a grant, between its clear of the write axis and its look at the
 * waiters: a writer that pushed after the grant's take and lost its claim
 * to the axis the grant was about to clear. */
static bool park_after_take(void) {
  if (!write_axis_idle() ||
      arts_pending_rw_queue_pending(&g_db->cache.pending_rw)) {
    return false;
  }
  struct fake_edt *f = new_edt(DB_MODE_RW);
  struct arts_db_rw_waiter_s *w =
      (struct arts_db_rw_waiter_s *)calloc(1, sizeof(*w));
  w->edt = &f->edt;
  ARTS_DEP_WAITER_SET(w, &f->edt);
  w->slot = 0u;
  arts_pending_rw_queue_push(&g_db->cache.pending_rw, w);
  return true;
}

/* The rearm merges that writer into the grant's drain, under the grant's
 * own hold: one request in all, both writers woken by the grant, the axis
 * idle, and no count beyond the request's, which the grant drops. */
static void write_rearmed(void) {
  begin("writer parked after the grant's take merged by its rearm",
        GUID_SIZED, false);
  acquire(DB_MODE_RW);
  g_fuzz_hook = park_after_take;
  write_answer(0, false);
  confirm_ack();
  if (g_fuzz_hook != NULL || count_sent(MSG_DB_GRANT_REQUEST) != 1) {
    g_fuzz_hook = NULL;
    fail("the rearm asked for the writer it found");
  }
  if (g_wakes != 2 || !write_axis_idle() || parked_writers() != 0u) {
    fail("the grant did not serve the writer its rearm found");
  }
  end(2);
}
#endif

static void buf_free(void *p) { free(p); }

/* The home's buffer, holding the block's bytes at `version`. */
static void home_buffer(uint64_t version) {
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + SIZE);
  atomic_store_explicit(&b->version, version, memory_order_relaxed);
  b->cb = arts_shared_make(b, buf_free);
  arts_shared_slot_store(&g_db->cache.buffer, b->cb);
}

#ifdef ARTS_RETENTION_PURGE
/* The holder's hand-back, accepted at the home. */
static void hand_back(void) {
  struct arts_db_grant_return_reply_s reply = {
      .cut = 0u, .token = 0u, .version = 0u, .ack = false, .credit = false};
  arts_db_grant_return_arrived(g_db, REQ, &reply);
}
#else
/* The holder's ship, answering the nth revocation, which names the home. */
static void holder_ships_to_home(int nth) {
  const struct arts_msg_grant_invalidate_packet_s *iv =
      (const struct arts_msg_grant_invalidate_packet_s *)sent(
          MSG_DB_GRANT_INVALIDATE, nth);
  if (iv->new_owner_rank != HOME ||
      iv->new_owner_token != arts_db_token(g_db)) {
    fail("the revocation names another requester");
  }
  struct grant_msg m;
  memset(&m, 0, sizeof(m));
  m.hdr.header.message_type = MSG_DB_GRANT_RESPONSE;
  m.hdr.header.rank = REQ;
  m.hdr.db_guid = iv->db_guid;
  m.hdr.data_size = SIZE;
  m.hdr.rdzv_cookie = iv->new_owner_rdzv.cookie;
  m.hdr.token = iv->new_owner_token;
  m.hdr.home_token = iv->home_token;
  size_t size = grant_msg_trailer(&m, REQ);
  arts_handler_db_grant_response(&m, size);
}
#endif

#ifdef ARTS_DEBUG_INJECTION
/* ---- a claim of the write axis won after a grant served its waiter ---- */

/* The claimer's window, between its won claim and its look at the stack, was
 * reached with the axis OPEN. */
static bool g_claim_won;
/* Where a third writer parks: nowhere, inside that window, or after the
 * claimer's look found the stack empty and before its give-back. */
enum { THIRD_NONE, THIRD_BEFORE_LOOK, THIRD_BEFORE_GIVE_BACK };
static int g_third_parks;

/* A writer that found no right on this rank before the grant installed it:
 * it pushes its waiter, and its own claim meets the claimer's OPEN. */
static void third_writer_parks(void) {
  int requests = count_sent(MSG_DB_GRANT_REQUEST);
  struct fake_edt *f = new_edt(DB_MODE_RW);
  (void)arts_db_acquire_remote_rw(&g_db->cache, &f->edt, 0u);
  if (write_axis() != WRITE_AXIS_OPEN || parked_writers() != 1u ||
      count_sent(MSG_DB_GRANT_REQUEST) != requests) {
    fail("the third writer's claim did not lose to the claimer's");
  }
}

/* The claimer's next window, between its look at the empty stack and its
 * give-back. */
static bool before_give_back(void) {
  if (write_axis() != WRITE_AXIS_OPEN || parked_writers() != 0u) {
    return false;
  }
  third_writer_parks();
  return true;
}

static bool inside_won_claim(void) {
  if (write_axis() != WRITE_AXIS_OPEN) {
    return false;
  }
  if (parked_writers() != 0u) {
    fail("the claim was won over waiters the grant did not take");
  }
  g_claim_won = true;
  if (g_third_parks == THIRD_BEFORE_LOOK) {
    third_writer_parks();
  } else if (g_third_parks == THIRD_BEFORE_GIVE_BACK) {
    g_fuzz_hook = before_give_back;
  }
  return true;
}

/* Between the second writer's push and its claim: the first request's grant
 * arrives (under OWNER with its CONFIRM_ACK), takes both waiters, clears the
 * write axis and wakes them. */
static bool grant_inside_push_window(void) {
  if (write_axis() != WRITE_AXIS_SENT || parked_writers() != 2u) {
    return false;
  }
  write_answer(0, false);
  confirm_ack();
  if (g_wakes != 2 || !write_axis_idle() || parked_writers() != 0u) {
    fail("the grant did not take both waiters, clear the write axis and wake "
         "them");
  }
  g_fuzz_hook = inside_won_claim;
  return true;
}

/* The second writer's acquire, the first request's grant landing inside its
 * push window. */
static void second_writer_meets_grant(int third_parks) {
  g_claim_won = false;
  g_third_parks = third_parks;
  g_fuzz_hook = grant_inside_push_window;
  acquire(DB_MODE_RW);
  if (g_fuzz_hook != NULL || !g_claim_won) {
    g_fuzz_hook = NULL;
    fail("the second writer did not win the claim the grant's clear freed");
  }
}

/* A writer whose push a grant took wins the claim that grant's clear freed
 * and finds the stack empty: it owes no request, so it gives the write axis
 * back and looks once more.  One request in all, the axis idle, both writers
 * woken by the one grant. */
static void write_claim_given_back(void) {
  begin("write axis given back by a claim won after the grant", GUID_SIZED,
        false);
  acquire(DB_MODE_RW);
  write_holds_none(0);
  second_writer_meets_grant(THIRD_NONE);
  if (count_sent(MSG_DB_GRANT_REQUEST) != 1) {
    fail("the claim's winner opened a request for waiters a grant had served");
  }
  if (!write_axis_idle()) {
    fail("the claim's winner did not give the write axis back");
  }
  if (parked_writers() != 0u) {
    fail("a waiter was left on the stack");
  }
  end(2);
}

/* The same claim, and a third writer whose own claim loses to the claimer's
 * OPEN.  Parked before the claimer's look at the stack, that look finds it.
 * Parked after the look found the stack empty, the claimer gives the axis
 * back, and its look after the give-back finds the waiter and claims again.
 * Either way the claimer re-tests the word, finds the confirmed grant its
 * rank holds and serves the third writer itself: one request in all, three
 * wakes, the axis idle, and no count beyond the request's, which the grant
 * dropped.  The slot holds the bytes the first grant certifies as current
 * from the start. */
static void write_claim_serves(int third_parks) {
  begin(third_parks == THIRD_BEFORE_LOOK
            ? "claim won after the grant serves a writer parked since"
            : "claim won again after its give-back serves a writer parked "
              "before the give-back",
        GUID_SIZED, false);
  home_buffer(3u);
  acquire(DB_MODE_RW);
  second_writer_meets_grant(third_parks);
  if (count_sent(MSG_DB_GRANT_REQUEST) != 1) {
    fail("the claim's winner opened a request on the grant its rank holds");
  }
  if (g_wakes != 3 || !write_axis_idle() || parked_writers() != 0u) {
    fail("the claim's winner did not serve the third writer");
  }
  release_buffer_hold(&g_edts[0]->edt);
  release_buffer_hold(&g_edts[1]->edt);
  release_buffer_hold(&g_edts[2]->edt);
  end(3);
}
#endif

/* The home's own write request: the grant is installed on the home, and
 * where the home revokes, its CONFIRM -- and under OWNER the CONFIRM_ACK
 * answering it -- runs there inline (under PURGE the home serves it from the
 * front of its queue).  The writer the grant wakes destroys the block in its
 * own body and completes, leaving the frames only their own counts. */
static void home_wake_drops_last(void) {
  begin("home's own grant: its writer drops every other reference", GUID_SIZED,
        true);
  acquire(DB_MODE_RW);
  if (count_sent(MSG_DB_GRANT_REQUEST) != 0) {
    fail("the home's own request left the rank");
  }
  g_wake_drops_ref = true;
  g_poison = true;
#ifdef ARTS_RETENTION_PURGE
  hand_back();
#else
  holder_ships_to_home(0);
#endif
  end_dropped(1);
}

/* A home writer whose fast path ran while the right was away parks, and
 * when it claims the write axis the right has come home and gone idle: under
 * RETAIN a first home writer's request revoked the holder, whose ship
 * installed the grant here, and that writer released; under PURGE the
 * holder's hand-back was accepted.  Its re-test finds the right and it
 * serves itself in its own call: no request, no self-sent body, its waiter
 * woken once, the axis idle, and no count left on the descriptor. */
static void home_writer_serves_itself(void) {
  begin("home writer parked while the right was away serves itself",
        GUID_SIZED, true);
#ifdef ARTS_RETENTION_PURGE
  hand_back();
  int wakes = 1;
#else
  home_buffer(2u);
  acquire(DB_MODE_RW);
  holder_ships_to_home(0);
  arts_db_grant_release_commit(&g_db->cache);
  release_buffer_hold(&g_edts[0]->edt);
  int wakes = 2;
#endif
  int self_sends = g_copy_live_calls;
  struct fake_edt *f = new_edt(DB_MODE_RW);
  (void)arts_db_acquire_remote_rw(&g_db->cache, &f->edt, 0u);
  if (count_sent(MSG_DB_GRANT_REQUEST) != 0 ||
      g_copy_live_calls != self_sends) {
    fail("the home's writer asked for the right its rank holds");
  }
  if (g_wakes != wakes || !write_axis_idle() || parked_writers() != 0u) {
    fail("the home's writer did not serve itself");
  }
  release_buffer_hold(&f->edt);
  end(wakes);
}

/* A write request from rank `from` that advertises no landing, as the
 * engine hands it to the home: under the dispatcher's pin. */
#define FAR_TOKEN ((uint64_t)0x6b6b00u)
static void write_request_in(unsigned int from) {
  struct arts_db_grant_request_args_s a = {
      .requester = from,
      .db_guid = g_db->cache.db_guid,
      .have_version = ARTS_GRANT_VERSION_NONE,
      .token = FAR_TOKEN,
  };
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_grant_request(g_db, &a);
  arts_shared_release(&pin);
}

/* A destroy at the home, as the engine runs it: under the dispatcher's
 * pin. */
static void destroy_arrives(void) {
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_db_destroy_arrived(g_db);
  arts_shared_release(&pin);
}

/* ---- the home's destroy round ---- */

/* A rank beyond the first 64, whose roster bit lies in the second word, in
 * the one scenario that runs that many ranks. */
#define FAR 66u
#define FAR_RANKS 70u
/* A second block of the same home, in the scenario that runs two. */
#define GUID_SECOND arts_db_name_make(HOME, 1u, 0x55u)
/* A home's token as another rank's notice carries it, opaque here. */
#define FOREIGN_HOME_TOKEN ((uint64_t)0x40c0ffee00u)

static int notice_index(int nth) {
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_CACHE_DESTROY && nth-- == 0) {
      return i;
    }
  }
  fail("an expected destroy notice did not leave");
  return -1;
}

/* The answer to the nth notice, as the rank it named sends it, echoing what
 * the notice carried, through the home's answer body. */
static void answer_notice(int nth) {
  int i = notice_index(nth);
  const struct arts_msg_cache_destroy_packet_s *p =
      (const struct arts_msg_cache_destroy_packet_s *)g_sent[i].buf;
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = p->db_guid,
      .home_token = p->home_token,
      .sender = (unsigned int)g_sent[i].rank,
  };
  arts_handler_db_cache_destroy_ack(&a);
}

/* Inside the send of a notice: its rank answers at once. */
static void answer_first(void) { answer_notice(0); }
static void answer_each(void) {
  answer_notice(count_sent(MSG_DB_CACHE_DESTROY) - 1);
  g_send_hook = answer_each;
  g_send_hook_type = MSG_DB_CACHE_DESTROY;
}

/* The notices sent so far for `home`: exactly one per rank of `ranks`, in
 * that order, each naming the block and the home's token and leaving with the
 * round begun and `due[i]` units owed. */
static void check_notices(struct arts_db_s *home, int first, int n,
                          const unsigned int *ranks, const uint32_t *due) {
  if (count_sent(MSG_DB_CACHE_DESTROY) < first + n) {
    fail("a roster rank was not told");
  }
  for (int k = 0; k < n; k++) {
    int i = notice_index(first + k);
    const struct arts_msg_cache_destroy_packet_s *p =
        (const struct arts_msg_cache_destroy_packet_s *)g_sent[i].buf;
    if (g_sent[i].rank != (int)ranks[k]) {
      fail("the notices did not reach exactly the roster");
    }
    if (g_sent[i].len != sizeof(*p) || p->db_guid != home->cache.db_guid ||
        p->home_token != arts_db_token(home)) {
      fail("a notice did not carry its block and the home's token");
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

/* The home's buffer, owned by its descriptor, with a deleter of its own. */
static int g_buf_deleted;
static void buf_free_counted(void *p) {
  g_buf_deleted++;
  free(p);
}
static void home_buffer_counted(void) {
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)calloc(1, sizeof(*b) + SIZE);
  atomic_store_explicit(&b->version, 1u, memory_order_relaxed);
  b->cb = arts_shared_make(b, buf_free_counted);
  arts_shared_slot_store(&g_db->cache.buffer, b->cb);
  g_buf_deleted = 0;
}

#ifdef ARTS_DEBUG_LANDING_BALANCE
static uint64_t g_started0;
#endif
static void round_baseline(void) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
  g_started0 = arts_db_destroy_rounds_started();
#endif
  g_gives0 = g_gives;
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

/* A block created on REQ and read by OTHER, with bytes in a buffer its home
 * descriptor owns: the home's roster names both (OTHER read without the
 * home's crediting it, so neither the VAL version ledger nor the INV copy
 * roster names it).  Two destroys reach the home while it is still held
 * (each on its own dispatch pin), the second a program error.  The first
 * begins the round, retires the block and only then tells each roster rank,
 * once (the wire refuses a notice that precedes the retire), charging each
 * notice before it leaves; REQ answers inside its own notice's send, before
 * the walk reaches OTHER.  The second's begin finds the round begun, so it
 * reaches no retire and tells no rank again.  OTHER answers once both frames
 * let go, and only that answer ends the round: the descriptor and its buffer
 * go then. */
static void home_teardown_once(void) {
  arts_global_rank_count = 3u;
  begin("the home's teardown tells each roster rank once; the last answer "
        "ends its round",
        GUID_SIZED, true);
  arts_rank_bitset_note(&g_db->cached_ranks, OTHER);
  home_buffer_counted();
  round_baseline();
  g_poison = true;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_send_hook = answer_first;
  g_send_hook_type = MSG_DB_CACHE_DESTROY;
  destroy_arrives();
  int first = count_sent(MSG_DB_CACHE_DESTROY);
  int sent_first = g_nsent;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 2u});
  destroy_arrives();
  int second = count_sent(MSG_DB_CACHE_DESTROY) - first;
  printf("     notices %d then %d, retires that found the block retired %d\n",
         first, second, g_retire_misses);
  if (first != 2 || sent_first != first) {
    fail("the first destroy did not tell each roster rank exactly once");
  }
  if (second != 0 || g_nsent != sent_first) {
    fail("a second destroy told the roster again");
  }
  if (g_retire_misses != 0) {
    fail("a second destroy went past its begin to the retire");
  }
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  if (atomic_load_explicit(&g_db->cache.round.round_acks,
                           memory_order_relaxed) != 0u) {
    fail("the destroy round counted on the invalidation round's acks");
  }
#elif defined(ARTS_VALIDITY_INV)
  if (atomic_load_explicit(&g_db->round.round_acks, memory_order_relaxed) !=
      0u) {
    fail("the destroy round counted on the invalidation round's acks");
  }
#endif
  g_retire_misses = 0;
  arts_shared_release(&held);
  if (g_deleted != 0 || g_buf_deleted != 0 || units_now(g_db) != 1u) {
    fail("the home or its buffer went with an answer still owed");
  }
  answer_notice(1);
  if (g_buf_deleted != 1) {
    fail("the home's buffer did not go with the descriptor");
  }
  rounds_over(1u);
  end_dropped(0);
  arts_global_rank_count = 2u;
}

/* Every answer arrives inside its own notice's send: the frame's finish
 * takes the last unit, and the descriptor goes once the frame lets go. */
static void home_round_inline(void) {
  arts_global_rank_count = 3u;
  begin("every destroy answer inside its notice's send", GUID_SIZED, true);
  arts_rank_bitset_note(&g_db->cached_ranks, OTHER);
  round_baseline();
  g_poison = true;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_send_hook = answer_each;
  g_send_hook_type = MSG_DB_CACHE_DESTROY;
  destroy_arrives();
  g_send_hook = NULL;
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 2u});
  if (units_now(g_db) != 0u || g_deleted != 0) {
    fail("the frame's finish did not end the round");
  }
  arts_shared_release(&held);
  rounds_over(1u);
  end_dropped(0);
  arts_global_rank_count = 2u;
}

/* A zero-size block its home rank made and no other rank touched: the
 * roster holds no remote bit, no notice leaves, and the frame's own unit is
 * the round's last. */
static void home_round_empty(void) {
  begin_as("a destroy round with no remote bit, a zero-size block", GUID_EMPTY,
           true, HOME, 0u);
  round_baseline();
  g_poison = true;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  if (g_nsent != 0 || !g_retired) {
    fail("a home with no remote bit told a rank or kept its slot");
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  if (arts_db_retired_home_probe(0u, GUID_EMPTY).named != 1u) {
    fail("a home with no remote bit was not listed");
  }
#endif
  if (units_now(g_db) != 0u || g_deleted != 0) {
    fail("the frame's finish did not end the round");
  }
  arts_shared_release(&held);
  rounds_over(1u);
  end_dropped(0);
}

/* A roster bit in the second word, which the walk has yet to read, set after
 * the first notice left: the walk reaches it, charges it and tells that rank
 * too, and the round ends only after its answer. */
static void set_far(void) { arts_rank_bitset_note(&g_db->cached_ranks, FAR); }
static void home_round_late_bit(void) {
  arts_global_rank_count = FAR_RANKS;
  begin("a roster bit beyond the first word set after the first notice",
        GUID_SIZED, true);
  arts_rank_bitset_note(&g_db->cached_ranks, OTHER);
  round_baseline();
  g_poison = true;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  g_send_hook = set_far;
  g_send_hook_type = MSG_DB_CACHE_DESTROY;
  destroy_arrives();
  g_send_hook = NULL;
  check_notices(g_db, 0, 3, (const unsigned int[]){REQ, OTHER, FAR},
                (const uint32_t[]){2u, 3u, 4u});
  arts_shared_release(&held);
  answer_notice(2);
  answer_notice(1);
  if (g_deleted != 0 || units_now(g_db) != 1u) {
    fail("the round ended with an answer still owed");
  }
  answer_notice(0);
  rounds_over(1u);
  end_dropped(0);
  arts_global_rank_count = 2u;
}

/* Two homes on this rank, each retired with an answer owed, answered in the
 * opposite order: each answer acts on the home its token names. */
static void destroy_second_arrives(void) {
  arts_shared_ptr_t pin = arts_shared_copy(g_db2->self_cb);
  arts_db_destroy_arrived(g_db2);
  arts_shared_release(&pin);
}
static void two_home_rounds(void) {
  begin("two homes' rounds answered in the opposite order", GUID_SIZED, true);
  round_baseline();
  g_poison = true;
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db2 = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db2, 0, sz);
  g_db2->db_type = ARTS_DB;
  arts_db_cache_init(&g_db2->cache, GUID_SECOND, SIZE, ARTS_DB_INIT_HOME_RECV,
                     REQ);
  g_db2->self_cb = arts_shared_make(g_db2, db2_deleter);
  arts_shared_set_tag(g_db2->self_cb, (uint64_t)GUID_SECOND);
  destroy_arrives();
  destroy_second_arrives();
  check_notices(g_db, 0, 1, (const unsigned int[]){REQ},
                (const uint32_t[]){2u});
  check_notices(g_db2, 1, 1, (const unsigned int[]){REQ},
                (const uint32_t[]){2u});
  answer_notice(1);
  if (g_deleted2 != 1 || g_deleted != 0) {
    fail("an answer acted on another home than its token named");
  }
  answer_notice(0);
  rounds_over(2u);
  end_dropped(0);
}

#if !defined(ARTS_RETENTION_PURGE) && defined(ARTS_READ_SOURCE_HOME)
/* A tenure the home started, a transfer to OTHER whose CONFIRM can trail the
 * teardown, beside the destroy round of the same retired home.  Order 1:
 * every destroy answer arrives and the round ends, the CONFIRM held.  Order
 * 2: the CONFIRM ends the tenure first, the last destroy answer held.  The
 * test then lets its own reference go and runs the per-home sweep, which
 * drops exactly what is still owed: the tenure's count in order 1, the
 * round's in order 2. */
#define TENURE_TOKEN ((uint64_t)0x7e7e00u)
static void tenure_beside_round(bool answers_first) {
  static const struct arts_rdzv_landing_s no_landing = {0};
  arts_global_rank_count = 3u;
  begin(answers_first
            ? "a tenure outlasting its home's destroy round: the sweep drops "
              "the tenure's count"
            : "a destroy round outlasting its home's tenure: the sweep cuts "
              "the round",
        GUID_SIZED, true);
  arts_rank_bitset_note(&g_db->cached_ranks, OTHER);
  round_baseline();
  g_poison = true;
  arts_home_grantreq_queue_push(&g_db->pending_rw, OTHER, &no_landing,
                                ARTS_GRANT_VERSION_NONE, TENURE_TOKEN);
  arts_db_grant_request_arrived(&g_db->cache, g_db, OTHER);
  const struct arts_msg_grant_invalidate_packet_s *iv =
      (const struct arts_msg_grant_invalidate_packet_s *)sent(
          MSG_DB_GRANT_INVALIDATE, 0);
  if (atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) != 1u ||
      iv->home_token != arts_db_token(g_db) ||
      iv->new_owner_token != TENURE_TOKEN) {
    fail("the transfer's claim did not start a tenure");
  }
  struct arts_msg_grant_confirm_packet_s c;
  memset(&c, 0, sizeof(c));
  c.header.message_type = MSG_DB_GRANT_CONFIRM;
  c.header.rank = OTHER;
  c.db_guid = GUID_SIZED;
  c.token = iv->new_owner_token;
  c.home_token = iv->home_token;
  c.number = iv->number + 1u;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  check_notices(g_db, 0, 2, (const unsigned int[]){REQ, OTHER},
                (const uint32_t[]){2u, 3u});
  if (answers_first) {
    answer_notice(0);
    answer_notice(1);
    if (units_now(g_db) != 0u ||
        atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) == 0u) {
      fail("the round did not end beside the held tenure");
    }
  } else {
    arts_handler_db_grant_confirm(&c);
    answer_notice(0);
    if (units_now(g_db) != 1u ||
        atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) != 0u) {
      fail("the tenure did not end beside the held round");
    }
  }
  arts_shared_release(&held);
  if (g_deleted != 0) {
    fail("nothing held the retired home");
  }
  struct arts_db_retired_sweep_s s = {0u, 0u, 0u};
  arts_db_retired_home_sweep(g_db, &s);
  g_cut += s.rounds;
  printf("     sweep: rounds %u, cut units %llu, tenure pins %u\n", s.rounds,
         (unsigned long long)s.cut_units, s.tenure_pins);
  if (answers_first
          ? (s.rounds != 0u || s.cut_units != 0u || s.tenure_pins != 1u)
          : (s.rounds != 1u || s.cut_units != 1u || s.tenure_pins != 0u)) {
    fail("the sweep did not drop exactly what the home still owed");
  }
  if (g_deleted != 1) {
    fail("the deleter did not run inside the sweep");
  }
  rounds_over(1u);
  end_dropped(0);
  arts_global_rank_count = 2u;
}
#endif

/* The notice at a caching rank: the lookup's pin holds the cache, the
 * arm's step and the retire run on it, and only then does the answer leave,
 * to the home the notice came from, echoing its token.  A notice whose
 * lookup missed is answered all the same. */
static void ack_after_retire(void) {
  if (!g_retired || arts_shared_tag(g_db->self_cb) != 0u) {
    fail("a notice's answer left before the cache's retire");
  }
  if (g_deleted != 0) {
    fail("the lookup's pin did not hold the cache across its retire");
  }
}
static void check_ack(int nth, arts_guid_t guid, uint64_t token) {
  int k = -1;
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_CACHE_DESTROY_ACK && nth-- == 0) {
      k = i;
      break;
    }
  }
  if (k < 0) {
    fail("a notice was not answered");
  }
  const struct arts_msg_cache_destroy_ack_packet_s *a =
      (const struct arts_msg_cache_destroy_ack_packet_s *)g_sent[k].buf;
  if (g_sent[k].rank != (int)HOME || g_sent[k].len != sizeof(*a) ||
      a->header.rank != REQ || a->db_guid != guid || a->home_token != token) {
    fail("an answer did not go to its home echoing the notice");
  }
}
static void notice_at_cache(void) {
  begin("a notice retires the cache, then answers its home; a miss answers",
        GUID_SIZED, false);
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = GUID_SIZED,
      .home_token = FOREIGN_HOME_TOKEN,
      .sender = HOME,
  };
  /* The dispatcher's lookup pin; the test's reference stands for the
   * install's, which the retire takes. */
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  g_send_hook = ack_after_retire;
  g_send_hook_type = MSG_DB_CACHE_DESTROY_ACK;
  arts_handler_db_cache_destroy(g_db, &a);
  if (g_send_hook != NULL || g_nsent != 1) {
    fail("the notice was not answered exactly once");
  }
  check_ack(0, GUID_SIZED, FOREIGN_HOME_TOKEN);
  arts_shared_release(&pin);
  if (g_deleted != 1) {
    fail("the cache did not go with the lookup's pin");
  }
  g_db = NULL;
  a.home_token = FOREIGN_HOME_TOKEN + 64u;
  arts_handler_db_cache_destroy(NULL, &a);
  if (g_nsent != 2) {
    fail("a notice whose lookup missed was not answered once");
  }
  check_ack(1, GUID_SIZED, FOREIGN_HOME_TOKEN + 64u);
  if (g_n_deferred != 0u || g_n_gone != 0u) {
    fail("a notice with no request out counted a deferral or a GONE");
  }
  free_edts();
  printf("ok   %s\n", g_scenario);
}

/* A read request from rank `from` that advertises no landing, as the engine
 * hands it to the home: under the dispatcher's pin. */
static void read_request_bare(unsigned int from) {
#ifdef ARTS_VALIDITY_VAL
  struct arts_db_snapshot_request_args_s a = {
      .requester = from,
      .db_guid = g_db->cache.db_guid,
      .rdzv = ARTS_RDZV_NO_LANDING,
      .token = FAR_TOKEN,
  };
#else
  struct arts_db_inv_request_args_s a = {
      .requester = from,
      .db_guid = g_db->cache.db_guid,
      .mode = DB_MODE_RO,
      .rdzv = ARTS_RDZV_NO_LANDING,
      .token = FAR_TOKEN,
  };
#endif
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
#ifdef ARTS_VALIDITY_VAL
  arts_handler_db_snapshot_request(g_db, &a);
#else
  arts_handler_db_inv_request(g_db, &a);
#endif
  arts_shared_release(&pin);
}

static void far_write_request_bare(void) { write_request_in(REQ); }
static void far_read_request_bare(void) { read_request_bare(REQ); }
static void own_write_request_bare(void) { write_request_in(HOME); }

#ifdef ARTS_VALIDITY_VAL
#define READ_PLANE "val"
#else
#define READ_PLANE "inv"
#endif

/* Every requester sizes its landing from the block's name, so a request from
 * another rank that advertises none for a block with bytes is refused where
 * the home takes it in, on either axis, ending the run with the plane's
 * line. */
static void refused_far(int axis) {
  static const char *names[] = {
      "landing-less write request from another rank refused",
      "landing-less read request from another rank refused"};
  begin(names[axis], GUID_SIZED, true);
  if (axis == 0) {
    expect_refused(far_write_request_bare, REQ, "grant",
                   "the home took in a landing-less write request");
  } else {
    expect_refused(far_read_request_bare, REQ, READ_PLANE,
                   "the home took in a landing-less read request");
  }
  end(0);
}

/* The step's one message: of `type`, to `rank`. */
static const void *sent_alone(unsigned int type, unsigned int rank) {
  return g_nsent == 1 && g_sent[0].type == type && g_sent[0].rank == (int)rank
             ? g_sent[0].buf
             : NULL;
}

/* The home took in the write request `from` sent.  The block's creator
 * holds the write right: under RETAIN the revocation the request opens goes
 * to it and names `from` as the next owner; under PURGE the request waits at
 * the front of the home's queue for the hand-back, and nothing leaves. */
static bool write_taken_in(unsigned int from) {
#ifdef ARTS_RETENTION_RETAIN
  const struct arts_msg_grant_invalidate_packet_s *iv =
      (const struct arts_msg_grant_invalidate_packet_s *)sent_alone(
          MSG_DB_GRANT_INVALIDATE, g_creator);
  return iv != NULL && iv->new_owner_rank == from &&
         iv->new_owner_token == FAR_TOKEN;
#else
  unsigned int rank = ~0u;
  uint64_t token = 0u;
  return g_nsent == 0 &&
         arts_home_grantreq_queue_peek_linked(&g_db->pending_rw, &rank, NULL,
                                              NULL, &token) &&
         rank == from && token == FAR_TOKEN;
#endif
}

/* The home took in REQ's read request: under HOME it answers it, under OWNER
 * it sends it on to the holder, REQ. */
static bool read_taken_in(void) {
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
  const struct arts_msg_snapshot_redirect_packet_s *m =
      (const struct arts_msg_snapshot_redirect_packet_s *)sent_alone(
          MSG_DB_SNAPSHOT_REDIRECT, REQ);
  return m != NULL && m->requester_rank == REQ && m->token == FAR_TOKEN;
#elif defined(ARTS_VALIDITY_VAL)
  const struct arts_msg_snapshot_response_packet_s *m =
      (const struct arts_msg_snapshot_response_packet_s *)sent_alone(
          MSG_DB_SNAPSHOT_RESPONSE, REQ);
  return m != NULL && m->token == FAR_TOKEN;
#elif defined(ARTS_READ_SOURCE_OWNER)
  const struct arts_msg_inv_redirect_packet_s *m =
      (const struct arts_msg_inv_redirect_packet_s *)sent_alone(
          MSG_DB_INV_REDIRECT, REQ);
  return m != NULL && m->requester == REQ && m->token == FAR_TOKEN;
#else
  const struct arts_msg_inv_deliver_packet_s *m =
      (const struct arts_msg_inv_deliver_packet_s *)sent_alone(
          MSG_DB_INV_DELIVER, REQ);
  return m != NULL && m->token == FAR_TOKEN;
#endif
}

static bool far_write_taken_in(void) { return write_taken_in(REQ); }
static bool own_write_taken_in(void) { return write_taken_in(HOME); }

/* A request without a landing that the home takes in: another rank's for a
 * zero-size block, on either axis, and the home's own write request, which
 * asks for the permission alone.  A write request comes from a rank that
 * holds no right: the zero-size block's from REQ while OTHER created it, the
 * home's own while REQ did. */
static void taken_in_bare(int how) {
  static const char *names[] = {
      "zero-size block's landing-less write request taken in",
      "zero-size block's landing-less read request taken in",
      "home's own landing-less write request taken in"};
  if (how == 0) {
    arts_global_rank_count = 3u;
    begin_as(names[how], GUID_EMPTY, true, OTHER, SIZE);
  } else {
    begin(names[how], how == 2 ? GUID_SIZED : GUID_EMPTY, true);
  }
  if (how != 2) {
    /* A zero-size block's descriptor. */
    atomic_store_explicit(&g_db->cache.db_size, 0u, memory_order_relaxed);
  }
  static void (*const steps[])(void) = {
      far_write_request_bare, far_read_request_bare, own_write_request_bare};
  static bool (*const served[])(void) = {far_write_taken_in, read_taken_in,
                                         own_write_taken_in};
  expect_served(steps[how], served[how],
                "the home refused a request it must take in, or did not "
                "take it in");
  end(0);
  arts_global_rank_count = 2u;
}

#ifdef ARTS_VALIDITY_INV
/* The reader parked on the open fetch, which only the fetch's reply serves. */
static bool reader_parked(void) {
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire);
  return INV_CACHE_INFLIGHT(w) != 0u && INV_CACHE_HEAD_RO(w) != 0u;
}
#endif

/* The word that holds the read axis, and that word once the request's closer
 * committed as on a live descriptor with nobody parked since. */
static uint64_t read_word(void);
static uint64_t word_committed(void);

/* The buffer this rank's slot holds. */
static struct arts_db_buffer_s *slot_buffer(void) {
  arts_shared_ptr_t h = arts_shared_slot_load(&g_db->cache.buffer);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  arts_shared_release(&h);
  return b;
}

/* The answer at the write holder served `reader` against the holder's
 * buffer b, which the slot still holds at its version; then both EDTs
 * release their buffer holds. */
static void served_by_holder_buffer(struct arts_db_buffer_s *b, int reader) {
  if (g_wakes != 2) {
    fail("the read answer did not serve its cohort");
  }
  if (slot_buffer() != b ||
      atomic_load_explicit(&b->version, memory_order_relaxed) != 3u) {
    fail("the read answer replaced the write holder's buffer");
  }
  if (g_edts[reader]->acq[0].ptr != b->data) {
    fail("the reader was not served the write holder's buffer");
  }
  release_buffer_hold(&g_edts[0]->edt);
  release_buffer_hold(&g_edts[1]->edt);
}

/* Where an EDT woke in the wake order; -1 if it has not. */
static int woke_at(const struct fake_edt *f) {
  for (int i = 0; i < g_wakes && i < MAXWOKEN; i++) {
    if (g_woken[i] == &f->edt) {
      return i;
    }
  }
  return -1;
}

/* ---- the cover: a write permission installed here serves the readers on
 * this rank's read request ---- */

/* The request out with nobody on it and no answer owed: covered.  VAL: the
 * window, with no reader in its group or waiting for its next window; INV:
 * the fetch, with no reader on its chain. */
static bool request_covered(void) {
#ifdef ARTS_VALIDITY_VAL
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  return VREQ_RO(w) && VREQ_GROUP(w) == 0u && VREQ_NEXT(w) == 0u &&
         !VREQ_OWED(w);
#else
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire);
  return INV_CACHE_INFLIGHT(w) != 0u && INV_CACHE_HEAD_RO(w) == 0u &&
         INV_CACHE_OWED(w) == 0u;
#endif
}

#ifdef ARTS_RETENTION_PURGE
static void qedt_begin(void);
static void qedt_end(void);
static struct arts_edt_s *g_qedt;
/* The home's answer to the hand-back that just left, from inside its send:
 * its unit ends the releaser's wait, handled where no EDT runs. */
static void answer_return(void) {
  const struct arts_msg_grant_return_packet_s *r =
      (const struct arts_msg_grant_return_packet_s *)g_sent[g_nsent - 1].buf;
  struct arts_db_publish_ack_args_s a = {.db_guid = r->db_guid, .cut = r->cut};
  struct arts_edt_s *self = arts_current_edt;
  arts_current_edt = NULL;
  arts_handler_db_publish_ack(&a);
  arts_current_edt = self;
}
#endif

/* The writer a grant woke releases its hold, standing in for its body's end:
 * under RETAIN its count-dropping edge; under PURGE, as the rank's last hold,
 * the claim of the whole right, whose hand-back rides the release's publish,
 * or for a block with no bytes, which publishes nothing, the edge, whose
 * hand-back leaves from a record of its own in the releasing EDT's queue and
 * is answered at once. */
static void writer_releases(void) {
#ifdef ARTS_RETENTION_PURGE
  if (g_db->cache.db_guid != GUID_EMPTY) {
    if (!arts_db_grant_release_claim(&g_db->cache, true)) {
      fail("the writer's release, its rank's last hold, did not win the "
           "claim");
    }
    return;
  }
  qedt_begin();
  g_send_hook = answer_return;
  g_send_hook_type = MSG_DB_GRANT_RETURN;
  arts_current_edt = g_qedt;
  arts_db_grant_release_commit(&g_db->cache);
  arts_current_edt = NULL;
  if (g_send_hook != NULL) {
    g_send_hook = NULL;
    fail("the last hold of a block with no bytes did not hand the right "
         "back");
  }
  qedt_end();
#else
  arts_db_grant_release_commit(&g_db->cache);
#endif
}

#ifndef ARTS_RETENTION_PURGE
#define HOME_OWN_TOKEN ((uint64_t)0x4a4a00u)
#define TRANSFER_TOKEN ((uint64_t)0x4b4b00u)
/* The home's round revokes this rank for the home's own write request, which
 * advertises no landing. */
static void revoked_for_home(void) {
  struct arts_db_grant_invalidate_args_s a = {
      .db_guid = g_db->cache.db_guid,
      .new_owner_rank = HOME,
      .new_owner_rdzv = ARTS_RDZV_NO_LANDING,
      .new_owner_have = ARTS_GRANT_VERSION_NONE,
      .new_owner_token = HOME_OWN_TOKEN,
      .home_token = TRANSFER_TOKEN,
  };
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_grant_invalidate(g_db, &a);
  arts_shared_release(&pin);
}

/* The grant shipped to the home once, carrying the round's tokens and no
 * payload. */
static void shipped_to_home(int nth) {
  int i = 0, k = nth;
  while (i < g_nsent && (g_sent[i].type != MSG_DB_GRANT_RESPONSE || k-- > 0)) {
    i++;
  }
  if (i == g_nsent || g_sent[i].rank != (int)HOME ||
      count_sent(MSG_DB_GRANT_RESPONSE) != nth + 1) {
    fail("the revoked grant did not ship to the home once");
  }
  const struct arts_msg_grant_response_packet_s *p =
      (const struct arts_msg_grant_response_packet_s *)g_sent[i].buf;
  if (p->token != HOME_OWN_TOKEN || p->home_token != TRANSFER_TOKEN ||
      p->rdzv_txid != 0u) {
    fail("the ship does not carry the round's tokens, or moves bytes");
  }
}
#endif

/* The write permission leaves the rank once its writers released: under
 * RETAIN the home's round revokes the rank for the home's own request and the
 * grant ships there; under PURGE the last writer's claim already took it.
 * The rank then holds no right. */
static void permission_leaves(void) {
#ifndef ARTS_RETENTION_PURGE
  int ships = count_sent(MSG_DB_GRANT_RESPONSE);
  revoked_for_home();
  shipped_to_home(ships);
#endif
  if (atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire) !=
      0u) {
    fail("the rank still holds the write permission");
  }
}

/* This rank's write permission arrives while its read request is out: a
 * writer parks and its request is granted (under OWNER with the CONFIRM_ACK;
 * on the home rank, the holder's ship).  The install serves every reader
 * parked on the request (VAL: on the window and on its next window; INV: on
 * the fetch) before it wakes the writer, and leaves the request out with
 * nobody on it.  The EDTs woken then release, the writer last. */
static void grant_covers(void) {
  int before = g_wakes;
  int parked = g_nedts - g_wakes;
  acquire(DB_MODE_RW);
  struct fake_edt *writer = g_edts[g_nedts - 1];
#ifdef ARTS_READ_SOURCE_OWNER
  if (arts_global_rank_id == HOME) {
    holder_ships_to_home(count_sent(MSG_DB_GRANT_INVALIDATE) - 1);
  } else
#endif
  {
    write_answer(count_sent(MSG_DB_GRANT_REQUEST) - 1, false);
    confirm_ack_at(count_sent(MSG_DB_GRANT_CONFIRM) - 1);
  }
  if (g_wakes != before + parked + 1 || woke_at(writer) != g_wakes - 1) {
    fail("the install did not serve the readers on the request before it "
         "woke the writer");
  }
  if (!request_covered()) {
    fail("the install did not leave the request out with nobody on it");
  }
  g_expect_covered += parked > 0 ? 1u : 0u;
  for (int i = before; i < g_wakes; i++) {
    release_buffer_hold(g_woken[i]);
  }
  writer_releases();
}

#if OWNER_ROUNDS
/* ---- the install's order where the grant carries the shipper's list ----
 *
 * The install, then the cover, then the merge of the grant's trailer into
 * this rank's list, then the clear of this rank's own bit, then the CONFIRM.
 * Two points inside the commit show it: the wake of a reader the cover
 * serves, and the CONFIRM's send. */

/* This rank's list, one word of it. */
static uint64_t served_word(void) {
  return atomic_load_explicit(&g_db->cache.served.words[0],
                              memory_order_acquire);
}
/* The list as the commit must leave it at its CONFIRM: what it held, with
 * the trailer's ranks, without this rank. */
static uint64_t g_list_at_confirm;
static bool g_confirm_seen;
static int g_wakes_at_confirm;
/* At the wake of a covered reader: the install is in the word, unconfirmed,
 * no CONFIRM has left, and the list holds nothing of the trailer yet. */
static uint64_t g_list_at_cover;
static bool g_cover_seen;
static void at_covered_wake(void) {
  unsigned int wc =
      atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
  if (wc != ARTS_GRANT_SEED_HOLDING + ARTS_GRANT_UNCONFIRMED) {
    fail("the cover served a reader before the install, or under an install "
         "that carries no confirmation still owed");
  }
  if (count_sent(MSG_DB_GRANT_CONFIRM) != 0) {
    fail("the CONFIRM left before the cover served the parked readers");
  }
  if (served_word() != g_list_at_cover) {
    fail("the grant's trailer joined the rank's list before the cover");
  }
  g_cover_seen = true;
}
static void at_confirm_send(void) {
  if (served_word() != g_list_at_confirm) {
    fail("the CONFIRM left before the trailer joined the rank's list and the "
         "rank's own bit was cleared");
  }
  unsigned int wc =
      atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
  if (wc != ARTS_GRANT_SEED_HOLDING + ARTS_GRANT_UNCONFIRMED) {
    fail("the CONFIRM left from a word that is not the unconfirmed install");
  }
  g_wakes_at_confirm = g_wakes;
  g_confirm_seen = true;
}
/* Arms both points for the next grant, whose shipper, HOME, also served
 * `served`: `reader` is a reader parked on this rank's fetch, which the cover
 * serves. */
static void watch_install(struct fake_edt *reader, uint64_t served) {
  g_shipper_served = served;
  g_list_at_cover = served_word();
  g_list_at_confirm = (g_list_at_cover | served | ((uint64_t)1 << HOME)) &
                      ~((uint64_t)1 << REQ);
  g_cover_seen = false;
  g_confirm_seen = false;
  g_wake_step_edt = &reader->edt;
  g_wake_step = at_covered_wake;
  g_send_hook = at_confirm_send;
  g_send_hook_type = MSG_DB_GRANT_CONFIRM;
}
/* Both points were reached, the reader's wake before the CONFIRM. */
static void install_watched(int covered) {
  if (!g_cover_seen || g_wake_step != NULL) {
    g_wake_step = NULL;
    fail("the install's cover served no reader");
  }
  if (!g_confirm_seen || g_send_hook != NULL) {
    g_send_hook = NULL;
    fail("the install sent no CONFIRM");
  }
  if (g_wakes_at_confirm != covered) {
    fail("the CONFIRM left before the cover served every parked reader, or "
         "after a writer woke");
  }
}
#endif

/* A reader that arrives while its rank's write request is out opens its own
 * read request.  The grant's install serves the reader, before it wakes the
 * writer, against the holder's buffer, which the slot holds from the start,
 * and leaves the request out with nobody on it; the request's answer, naming
 * that version and moving nothing, then serves nobody and closes the request:
 * VAL's window returns its landing, INV's fetch turns the copy valid and
 * offers its landing only as a hole the holder's buffer already fills.  Under
 * INV with the OWNER read source the shipper served this reader before it
 * shipped, so the grant's trailer names this rank beside the shipper: the
 * install serves the reader under its unconfirmed word, before the trailer
 * joins the rank's list, and the CONFIRM leaves once the list holds the
 * shipper and not this rank.  A one-sided grant installs when its payload
 * landed, not when its packet came, and then covers as the grant that moves
 * no bytes does, with the list its packet carried. */
static void read_opened_under_write(bool one_sided) {
  begin(one_sided ? "read request opened while the write request is out, "
                    "covered by a one-sided grant's install"
                  : "read request opened while the write request is out",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  if (read_requests() != 1) {
    fail("the reader did not open a read request of its own");
  }
#if OWNER_ROUNDS
  watch_install(g_edts[1], (uint64_t)1 << REQ);
#endif
  write_answer(0, one_sided);
  if (one_sided) {
    if (g_wakes != 0 || count_sent(MSG_DB_GRANT_CONFIRM) != 0) {
      fail("a one-sided grant installed before its payload landed");
    }
    pairing_fire(true);
  }
#if OWNER_ROUNDS
  install_watched(1);
#endif
  confirm_ack();
  g_expect_covered = 1u;
  if (g_wakes != 2 || woke_at(g_edts[1]) != 0) {
    fail("the install did not serve the reader before it woke the writer");
  }
  if (!request_covered()) {
    fail("the install did not leave the request out with nobody on it");
  }
  if (g_edts[1]->acq[0].ptr != b->data) {
    fail("the cover did not serve the reader the holder's buffer");
  }
  /* The covered reader is a waiter of the install, which brought the
   * permission from another rank: a remote serve, as the writer's. */
  if (ARTS_DB_CENSUS && (g_n_remote != 2u || g_n_local != 0u)) {
    fail("the covered reader and the writer were not each counted once as "
         "a remote serve");
  }
  int adopts = g_adopts;
  int adopts_on_full = g_adopts_on_full;
  read_answer_at(0, 0u, 3u);
#ifdef ARTS_VALIDITY_VAL
  if (g_wakes != 2 || read_word() != 0u || g_adopts != adopts) {
    fail("the covered window's answer served a reader, left the window out "
         "or kept its landing");
  }
  (void)adopts_on_full;
#else
  if (g_wakes != 2 || read_word() != word_committed() ||
      g_adopts != adopts + 1 || g_adopts_on_full != adopts_on_full + 1) {
    fail("the covered fetch's reply served a reader, left the fetch out or "
         "offered its landing where the holder's buffer was not");
  }
#endif
  if (ARTS_DB_CENSUS && (g_n_remote != 2u || g_n_local != 0u)) {
    fail("the covered request's answer counted a serve");
  }
  served_by_holder_buffer(b, 1);
  end(2);
}

/* A one-sided read answer that lands once the rank holds the write right
 * offers its bytes at their version, which is not above the holder's: the
 * holder's buffer stays.  The install covered the reader against that buffer
 * before it woke the writer, and the answer serves nobody and closes the
 * request (INV: the copy valid). */
static void read_put_at_holder(void) {
  begin("one-sided read answer at the write holder", GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
#if OWNER_ROUNDS
  watch_install(g_edts[0], (uint64_t)1 << REQ);
#endif
  write_answer(0, false);
#if OWNER_ROUNDS
  install_watched(1);
#endif
  confirm_ack();
  g_expect_covered = 1u;
  if (g_wakes != 2 || woke_at(g_edts[0]) != 0 || !request_covered()) {
    fail("the install did not cover the reader before it woke the writer");
  }
  g_installed_v = 0u;
  read_answer(0, 1u);
  pairing_fire(true);
  if (g_installed_v != 3u) {
    fail("the answer's bytes were not offered at their version");
  }
  if (g_wakes != 2 || read_word() != word_committed()) {
    fail("the covered request's answer served a reader or left the request "
         "out");
  }
  served_by_holder_buffer(b, 0);
  end(2);
}

#ifdef ARTS_VALIDITY_VAL
/* The one-sided grant's install covers the window as the one that moves no
 * bytes does; with the window covered and the write permission installed, a
 * later reader is a local hit: served at once, with no request and nothing
 * parked on the window, whose answer then serves nobody and closes it. */
static void covered_reader_hits(void) {
  begin("a reader under the permission that covered the window is a local "
        "hit",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  write_answer(0, true);
  pairing_fire(true);
  confirm_ack();
  g_expect_covered = 1u;
  if (g_wakes != 2 || woke_at(g_edts[0]) != 0 || !request_covered()) {
    fail("the one-sided grant's install did not cover the reader before it "
         "woke the writer");
  }
  int requests = read_requests();
  acquire(DB_MODE_RO);
  if (g_wakes != 3 || woke_at(g_edts[2]) != 2 ||
      read_requests() != requests || !request_covered()) {
    fail("a reader under the installed permission was not a local hit");
  }
  for (int i = 0; i < 3; i++) {
    release_buffer_hold(&g_edts[i]->edt);
  }
  writer_releases();
  read_answer(0, 0u);
  if (g_wakes != 3 || read_word() != 0u) {
    fail("the covered window's answer served a reader or left the window "
         "out");
  }
  end(3);
}

/* The write permission leaves the rank while its covered window is still
 * out; a reader that arrives then finds no permission and joins the window's
 * next window, opening no second request.  When the permission comes back
 * before the window's answer, its install covers that reader too, before it
 * wakes its writer, and leaves the window out; with nobody parked it writes
 * nothing.  The window's answer then serves nobody and closes it. */
static void recover(bool reader) {
  begin(reader ? "a second write permission covers the readers parked since "
                 "the first covered the window"
               : "a second write permission with nobody on the covered "
                 "window writes nothing",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  grant_covers();
  permission_leaves();
  int requests = read_requests();
  if (reader) {
    acquire(DB_MODE_RO);
    uint64_t w =
        atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
    if (woke_at(g_edts[g_nedts - 1]) >= 0 || !VREQ_RO(w) ||
        VREQ_GROUP(w) != 0u || VREQ_NEXT(w) == 0u ||
        read_requests() != requests) {
      fail("the reader did not join the covered window's next window");
    }
  }
  uint64_t before =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  grant_covers();
  uint64_t after =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  if (!reader && ((before ^ after) & ~VREQ_RW_FIELD) != 0u) {
    fail("a cover with nobody on the window wrote the read axis");
  }
  if (read_requests() != requests) {
    fail("a second read request opened beside the covered one");
  }
  int wakes = g_wakes;
  read_answer(0, 0u);
  if (g_wakes != wakes || read_word() != 0u) {
    fail("the covered window's answer served a reader or left the window "
         "out");
  }
  end(wakes);
}
#endif

/* A reader that parks once the first writer the install woke has released
 * and the write permission has left the rank -- a reader that may be ordered
 * after a later writer's release on another rank, whose bytes this rank's
 * copy lacks -- is not served by that install's cover: the cover runs under
 * the install's hold, before the first writer is woken, so it serves the
 * readers parked before the install and none parked after.  The permission
 * leaves at the earliest point each cell's install allows: under PURGE at the
 * writer's own release, its rank's last hold, from inside the drain that woke
 * it; under RETAIN·HOME once the CONFIRM left (the home's next round revokes
 * the rank for the home's own request) and the commit's finish dropped the
 * drain guard; under OWNER inside the CONFIRM's send, once the CONFIRM_ACK
 * that piggybacks that revocation woke the writer and dropped the guard.
 * VAL: the late reader parks on the window's next window; the covered
 * window's answer opens that window for it, and its answer, naming a later
 * version, serves it.  INV: the late reader joins the covered fetch, opening
 * no request, and the fetch's reply, naming a later version, serves it.
 * Under INV with the OWNER read source a reader is a local hit from the
 * install on, confirmed or not, for as long as the rank holds the right, so
 * the earliest a reader can park again is inside the send of the ship that
 * takes the right away, where this one parks. */
static struct fake_edt *g_late;
static void late_reader_parks(void) {
  int requests = read_requests();
  acquire(DB_MODE_RO);
  g_late = g_edts[g_nedts - 1];
#ifdef ARTS_VALIDITY_VAL
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  bool parked = VREQ_RO(w) && VREQ_NEXT(w) != 0u;
#else
  bool parked = reader_parked();
#endif
  if (woke_at(g_late) >= 0 || !parked || read_requests() != requests) {
    fail("the late reader did not park on the request out");
  }
}
#ifdef ARTS_RETENTION_PURGE
static void writer_leaves_at_wake(void) {
  writer_releases();
  late_reader_parks();
}
#elif defined(ARTS_READ_SOURCE_OWNER)
/* The CONFIRM_ACK, piggybacking the home's revocation of this rank for the
 * home's own request. */
static void confirm_ack_revoking(void) {
  const struct arts_msg_grant_confirm_packet_s *c =
      (const struct arts_msg_grant_confirm_packet_s *)sent(
          MSG_DB_GRANT_CONFIRM, count_sent(MSG_DB_GRANT_CONFIRM) - 1);
  struct arts_msg_grant_confirm_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.db_guid = c->db_guid;
  p.token = c->token;
  p.new_owner_rank = HOME;
  p.new_owner_have = ARTS_GRANT_VERSION_NONE;
  p.new_owner_token = HOME_OWN_TOKEN;
  p.home_token = TRANSFER_TOKEN;
  arts_handler_db_grant_confirm_ack(&p);
}
static void confirmed_then_revoked(void) {
  confirm_ack_revoking();
  g_send_hook = late_reader_parks;
  g_send_hook_type = MSG_DB_GRANT_RESPONSE;
  writer_releases();
}
#else
static void revoked_after_confirm(void) {
  revoked_for_home();
  writer_releases();
  g_send_hook = late_reader_parks;
  g_send_hook_type = MSG_DB_GRANT_RESPONSE;
}
#endif
static void cover_before_first_wake(void) {
  begin("a reader parked after the first writer's wake is not served by the "
        "earlier install's cover",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_late = NULL;
#ifdef ARTS_RETENTION_PURGE
  g_wake_step_edt = &g_edts[1]->edt;
  g_wake_step = writer_leaves_at_wake;
#elif defined(ARTS_READ_SOURCE_OWNER)
  g_send_hook = confirmed_then_revoked;
  g_send_hook_type = MSG_DB_GRANT_CONFIRM;
#else
  g_send_hook = revoked_after_confirm;
  g_send_hook_type = MSG_DB_GRANT_CONFIRM;
#endif
  write_answer(0, false);
  if (g_late == NULL || g_send_hook != NULL || g_wake_step != NULL) {
    fail("the write permission did not leave the rank inside the install's "
         "frame");
  }
  g_expect_covered = 1u;
  if (woke_at(g_late) >= 0) {
    fail("the earlier install's cover served a reader that parked after its "
         "first writer's wake");
  }
  if (woke_at(g_edts[0]) != 0 || woke_at(g_edts[1]) != 1) {
    fail("the install woke the writer before it served the reader parked "
         "before it");
  }
#ifdef ARTS_VALIDITY_VAL
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  if (!VREQ_RO(w) || VREQ_GROUP(w) != 0u || VREQ_NEXT(w) == 0u ||
      VREQ_OWED(w)) {
    fail("the window is not out with the late reader on its next window");
  }
#else
  uint64_t w = read_word();
  if (!reader_parked() || INV_CACHE_OWED(w) != 0u || read_requests() != 1) {
    fail("the fetch is not out with the late reader parked on it");
  }
#endif
#ifndef ARTS_RETENTION_PURGE
  shipped_to_home(0);
#endif
  release_buffer_hold(&g_edts[0]->edt);
  release_buffer_hold(&g_edts[1]->edt);
#ifdef ARTS_VALIDITY_VAL
  int requests = read_requests();
  read_answer(0, 0u);
  if (woke_at(g_late) >= 0 || read_requests() != requests + 1) {
    fail("the covered window's answer did not open the next window for the "
         "late reader");
  }
  g_installed_v = 0u;
  read_answer_at(1, 1u, 5u);
#else
  g_installed_v = 0u;
  read_answer_at(0, 1u, 5u);
#endif
  pairing_fire(true);
  if (g_installed_v != 5u || woke_at(g_late) != g_wakes - 1 ||
      read_word() != word_committed()) {
    fail("the late reader was not served by its own request's answer at the "
         "later version");
  }
  release_buffer_hold(&g_late->edt);
  end(3);
}

#ifdef ARTS_VALIDITY_VAL

/* A reader whose test of the rank's right ran before the install parks by its
 * own exchange on the request word. */
static void reader_parks_late(void) {
  struct fake_edt *f = new_edt(DB_MODE_RO);
  (void)arts_db_acquire_remote_ro(&g_db->cache, &f->edt, 0u);
  g_late = f;
}
/* Such a reader parks while the cover serves the readers its exchange took:
 * ordered after the cover's, it finds the window out and joins its next
 * window, which the window's answer opens for it.  The cover serves what its
 * exchange took and nothing else, so no reader is lost or served twice. */
static void cover_meets_parker(void) {
  begin("a reader that parks while the cover serves is left to its own "
        "window",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_late = NULL;
  g_wake_step_edt = &g_edts[0]->edt;
  g_wake_step = reader_parks_late;
  write_answer(0, false);
  confirm_ack();
  if (g_late == NULL) {
    fail("the cover did not serve the reader it took");
  }
  g_expect_covered = 1u;
  if (woke_at(g_edts[0]) != 0 || woke_at(g_edts[1]) != 1) {
    fail("the install woke the writer before it served the reader parked "
         "before it");
  }
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  if (woke_at(g_late) >= 0 || !VREQ_RO(w) || VREQ_GROUP(w) != 0u ||
      VREQ_NEXT(w) == 0u || read_requests() != 1) {
    fail("a reader that parked while the cover served was lost, or served "
         "by it");
  }
  release_buffer_hold(&g_edts[0]->edt);
  release_buffer_hold(&g_edts[1]->edt);
  writer_releases();
  read_answer(0, 0u);
  if (woke_at(g_late) >= 0 || read_requests() != 2) {
    fail("the covered window's answer did not open the next window for the "
         "reader parked since");
  }
  read_answer_at(1, 0u, 0u);
  if (woke_at(g_late) != g_wakes - 1 || read_word() != 0u) {
    fail("the reader parked since was not served by its own window's "
         "answer");
  }
  release_buffer_hold(&g_late->edt);
  end(3);
}

/* The answer to this rank's nth read request, on the cell's path, naming the
 * version the rank's copy holds and moving nothing: under HOME the home's;
 * under OWNER, where this rank holds the write grant, the home sends the
 * request on to this rank, whose holder answers it from its own copy. */
static void own_request_answered(int nth) {
#ifdef ARTS_READ_SOURCE_OWNER
  const struct arts_msg_snapshot_request_packet_s *r = read_request(nth);
  struct arts_db_snapshot_redirect_args_s a = {
      .db_guid = r->db_guid,
      .requester_rank = REQ,
      .rdzv = {.addr = r->rdzv.addr,
               .key = r->rdzv.key,
               .txid = r->rdzv.txid,
               .cookie = r->rdzv.cookie},
      .token = r->token,
  };
  arts_handler_db_snapshot_redirect(g_db, &a);
#else
  read_answer_at(nth, 0u, 3u);
#endif
}

/* A reader whose test of the rank's right ran before the install parks after
 * a cover that found nobody on the chains and wrote nothing, while the
 * writer the install woke holds the turn: under the installed permission it
 * opens a request of its own or, with a window out that an earlier
 * permission covered, joins that window's next window, which the covered
 * window's answer opens for it.  The install serves it nothing and counts no
 * cover; its own request's answer serves it against the installed copy while
 * the writer still holds the turn, so it waits on no EDT.  It parks in the
 * first writer's wake: under HOME and PURGE inside the install's frame, in
 * the drain after the cover; under OWNER in the CONFIRM_ACK's drain. */
static void cover_misses_arriving_reader(bool covered_window) {
  begin(covered_window
            ? "a reader parked after a cover that found nobody joins the "
              "covered window's next window and is served by it"
            : "a reader parked after a cover that found nobody is served by "
              "its own request",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  int requests = 0;
  if (covered_window) {
    acquire(DB_MODE_RO);
    grant_covers();
    permission_leaves();
    requests = read_requests();
  }
  int before = g_wakes;
  uint64_t covers = g_expect_covered;
  acquire(DB_MODE_RW);
  struct fake_edt *writer = g_edts[g_nedts - 1];
  g_late = NULL;
  g_wake_step_edt = &writer->edt;
  g_wake_step = reader_parks_late;
  write_answer(count_sent(MSG_DB_GRANT_REQUEST) - 1, false);
  confirm_ack_at(count_sent(MSG_DB_GRANT_CONFIRM) - 1);
  if (g_late == NULL) {
    fail("the install did not wake its writer");
  }
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  if (woke_at(g_late) >= 0 || g_n_covered != covers || !VREQ_RO(w) ||
      (covered_window ? (VREQ_GROUP(w) != 0u || VREQ_NEXT(w) == 0u)
                      : (VREQ_GROUP(w) == 0u || VREQ_NEXT(w) != 0u)) ||
      read_requests() != requests + (covered_window ? 0 : 1)) {
    fail("a reader that parked after a cover that found nobody was served "
         "or counted by that install, or did not park on its own request");
  }
  if (g_wakes != before + 1 || woke_at(writer) != before) {
    fail("the install did not wake its writer alone");
  }
  if (atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire) ==
      0u) {
    fail("the writer does not hold the turn");
  }
  if (covered_window) {
    own_request_answered(0);
    if (woke_at(g_late) >= 0 || read_requests() != requests + 1) {
      fail("the covered window's answer did not open the next window for "
           "the reader parked since");
    }
  }
  own_request_answered(read_requests() - 1);
  if (woke_at(g_late) != g_wakes - 1 || g_late->acq[0].ptr != b->data ||
      read_word() != 0u) {
    fail("the reader was not served by its own request's answer against "
         "the installed copy");
  }
  release_buffer_hold(&writer->edt);
  release_buffer_hold(&g_late->edt);
  writer_releases();
  end(g_wakes);
}

/* A covered window's answer arrives with a reader on its next window: it
 * serves nobody, opens the next window (one request), and ends its landing
 * once.  A write permission then arrives and covers the new window's group:
 * exactly that reader, before the writer.  The new window's answer serves
 * nobody.  One request per window, each reader served once, each counted
 * once as a remote serve. */
static void answer_opens_before_recover(void) {
  begin("a covered window's answer opens the next window before a second "
        "permission covers it",
        GUID_SIZED, false);
  home_buffer(3u);
  acquire(DB_MODE_RO);
  struct fake_edt *first = g_edts[0];
  grant_covers();
  permission_leaves();
  acquire(DB_MODE_RO);
  struct fake_edt *second = g_edts[g_nedts - 1];
  if (read_requests() != 1 || woke_at(second) >= 0 || g_landings != 1) {
    fail("the second reader did not join the covered window's next window");
  }
  int wakes = g_wakes;
  read_answer_at(0, 0u, 3u);
  uint64_t w =
      atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
  if (g_wakes != wakes || read_requests() != 2 || !VREQ_RO(w) ||
      VREQ_GROUP(w) == 0u || VREQ_NEXT(w) != 0u) {
    fail("the covered window's answer served a reader or did not open one "
         "window for the reader parked since");
  }
  /* The first window's landing ended (a second end of it fails at the end),
   * the new window's drawn. */
  if (g_landings != 1) {
    fail("the covered window's answer did not end its landing once");
  }
  grant_covers();
  if (read_requests() != 2) {
    fail("a request opened beside the window the second permission "
         "covered");
  }
  read_answer_at(1, 0u, 3u);
  if (g_wakes != wakes + 2 || read_word() != 0u) {
    fail("the second covered window's answer served a reader or left the "
         "window out");
  }
  for (int i = 0; i < g_wakes; i++) {
    for (int j = i + 1; j < g_wakes; j++) {
      if (g_woken[i] == g_woken[j]) {
        fail("an EDT was woken twice");
      }
    }
  }
  if (woke_at(first) < 0 || woke_at(second) < 0) {
    fail("a reader was never served");
  }
  if (ARTS_DB_CENSUS && (g_n_remote != 4u || g_n_local != 0u)) {
    fail("the covered readers and the writers were not each counted once as "
         "a remote serve");
  }
  end(g_wakes);
}
#endif

#ifdef ARTS_VALIDITY_INV
/* The round's token an INVALIDATE names. */
#define ROUND_TOKEN ((uint64_t)0x7a7a00u)

/* A round's INVALIDATE finds the fetch out: it marks the fetch, and the ack
 * it owes stays with the rank. */
static void round_kill_marks(void) {
  arts_handler_db_inv_invalidate(g_db, HOME, ROUND_TOKEN, 0u);
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != 0) {
    fail("an ack owed to a kill-marked fetch left at once");
  }
}

/* The kill-marked fetch's reply served its one reader, purged the copy and
 * then sent the round's ack, once, echoing the round's token. */
static void killed_reply_acked(void) {
  if (g_wakes != 1) {
    fail("the reply did not serve its cohort");
  }
  uint64_t w =
      atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire);
  if (INV_CACHE_RO(w) != INV_RO_IDLE || INV_CACHE_INFLIGHT(w) != 0u ||
      INV_CACHE_HEAD_RO(w) != 0u) {
    fail("the reply did not purge the copy it served");
  }
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)sent(
          MSG_DB_INV_INVALIDATE_ACK, 0);
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != 1 ||
      a->round_token != ROUND_TOKEN || a->db_guid != g_db->cache.db_guid) {
    fail("the owed ack did not leave once with the round's token");
  }
}

/* A round reaches the rank while its write request is out and kill-marks
 * the fetch opened beside it.  The fetch's reply serves its cohort once,
 * purges the copy and only then sends the round its ack, echoing the round's
 * token; the grant arrives after that ack, as the round orders it, and
 * serves the writer alone: the fetch is closed by then, so nobody is parked
 * for a cover to take and the read axis stays as the purge left it. */
static void read_killed_under_write(void) {
  begin("fetch opened under the write request, kill-marked: its reply serves "
        "once, purges and acks",
        GUID_SIZED, false);
  acquire(DB_MODE_RW);
  acquire(DB_MODE_RO);
  if (read_requests() != 1) {
    fail("the reader did not open a read request of its own");
  }
  round_kill_marks();
  read_answer(0, 0u);
  killed_reply_acked();
  uint64_t before = read_word();
  write_answer(0, false);
  confirm_ack();
  if (g_wakes != 2 || woke_at(g_edts[0]) != 1 ||
      ((before ^ read_word()) & ~INV_CACHE_RW_FIELD) != 0u ||
      INV_CACHE_HEAD_RO(read_word()) != 0u) {
    fail("the grant after the killed fetch's ack served a reader or wrote the "
         "read axis");
  }
  end(2);
}

/* A reader that hits the rank's cache while a fetch's reply is installing,
 * before the reply's closing exchange -- a reader that may be ordered after
 * the release whose bytes the reply carries -- parks on the fetch, which is
 * still out, and the exchange that turns the copy valid serves it from the
 * bytes the install put in place, never from the copy that preceded them:
 * the install comes before the exchange that publishes the copy valid.  The
 * rank's earlier copy, which a round retired, left its storage in the slot,
 * so a reader served before the install would be served those older
 * bytes. */
static struct fake_edt *g_closing_reader;
static void reader_hits_closing_fetch(void) {
  acquire(DB_MODE_RO);
  g_closing_reader = g_edts[g_nedts - 1];
}
static void fetch_closing_under_reader(void) {
  begin("a reader that hits a fetch whose reply is installing is served "
        "after the install",
        GUID_SIZED, false);
  home_buffer(2u);
  uintptr_t earlier = (uintptr_t)slot_buffer()->data;
  acquire(DB_MODE_RO);
  read_answer_at(0, 1u, 3u);
  g_closing_reader = NULL;
  g_install_publishes = true;
  g_in_install = reader_hits_closing_fetch;
  pairing_fire(true);
  g_install_publishes = false;
  if (g_closing_reader == NULL || g_in_install != NULL) {
    g_in_install = NULL;
    fail("no reader arrived inside the reply's install");
  }
  struct arts_db_buffer_s *b = slot_buffer();
  if ((uintptr_t)b->data == earlier ||
      atomic_load_explicit(&b->version, memory_order_relaxed) != 3u) {
    fail("the reply did not install its bytes");
  }
  if (g_wakes != 2 || g_closing_reader->acq[0].ptr != b->data ||
      g_edts[0]->acq[0].ptr != b->data) {
    fail("a reader that hit the closing fetch was served a copy published "
         "before the reply's bytes");
  }
  if (read_requests() != 1 || read_word() != word_committed()) {
    fail("the reader opened a fetch of its own, or the reply left the fetch "
         "out");
  }
  release_buffer_hold(&g_edts[0]->edt);
  release_buffer_hold(&g_closing_reader->edt);
  end(2);
}

/* ---- the cover on INV ---- */

/* The fetch's reply, moving no bytes, naming the version the holder's copy
 * holds. */
static void fetch_answered(void) { read_answer_at(0, 0u, 3u); }

/* The write permission arrives once the rank's write request is out and is
 * installed: its cover, then the drain that wakes the writer. */
static void grant_lands(void) {
  write_answer(count_sent(MSG_DB_GRANT_REQUEST) - 1, false);
  confirm_ack();
}

/* Once the write permission covered the fetch and left the rank, a reader
 * finds neither a copy nor the right and joins the covered fetch, opening no
 * request.  It is served by whichever comes first: the fetch's reply, or a
 * second permission's cover.  The second arrives first only where the right
 * comes back to the rank while the fetch is out with no other rank's writer
 * between: under PURGE through the home that accepted the hand-back; under
 * RETAIN the right comes back only through another holder, whose release's
 * round kill-marks the covered fetch and holds that holder's ship until the
 * fetch's reply acked it -- except, under the HOME read source, for a block
 * with no bytes, whose releases start no round.  Under the OWNER read source
 * the next holder's list names this rank from the grant's trailer, so that
 * holder's first release finds a copy to retire and runs a round, and no second
 * permission meets the covered fetch still out: only the reply serves the
 * reader that joined.  With nobody parked a second permission writes
 * nothing. */
enum { REJOIN_REPLY, REJOIN_RECOVER, REJOIN_NOBODY, REJOIN_KINDS };
static void fetch_rejoined(int how) {
  static const char *const names[REJOIN_KINDS] = {
      "a reader joining a covered fetch after the permission left is served "
      "by its reply",
      "a second write permission covers the reader that joined the covered "
      "fetch",
      "a second write permission with nobody on the covered fetch writes "
      "nothing"};
#ifdef ARTS_RETENTION_PURGE
  arts_guid_t guid = GUID_SIZED;
#else
  arts_guid_t guid = how == REJOIN_REPLY ? GUID_SIZED : GUID_EMPTY;
#endif
  begin(names[how], guid, false);
  acquire(DB_MODE_RO);
  grant_covers();
  permission_leaves();
  int requests = read_requests();
  struct fake_edt *joiner = NULL;
  if (how != REJOIN_NOBODY) {
    acquire(DB_MODE_RO);
    joiner = g_edts[g_nedts - 1];
    if (woke_at(joiner) >= 0 || !reader_parked() ||
        read_requests() != requests) {
      fail("the reader did not join the covered fetch");
    }
  }
  if (how != REJOIN_REPLY) {
    uint64_t before = read_word();
    grant_covers();
    if (how == REJOIN_NOBODY &&
        ((before ^ read_word()) & ~INV_CACHE_RW_FIELD) != 0u) {
      fail("a cover with nobody on the covered fetch wrote the read axis");
    }
    if (read_requests() != requests) {
      fail("a second request opened beside the covered fetch");
    }
  }
  int wakes = g_wakes;
  read_answer(0, 0u);
  int served = how == REJOIN_REPLY ? 1 : 0;
  if (g_wakes != wakes + served ||
      (joiner != NULL && woke_at(joiner) < 0) ||
      read_word() != word_committed()) {
    fail(how == REJOIN_REPLY
             ? "the covered fetch's reply did not serve the reader that "
               "joined it"
             : "the covered fetch's reply served a reader the second cover "
               "took, or left the fetch out");
  }
  if (joiner != NULL) {
    release_buffer_hold(&joiner->edt);
  }
  end(g_wakes);
}

/* A reader whose test of the rank's right ran before the install parks after
 * the install's cover, while the writer the install woke holds the turn:
 * with no fetch out it opens one, at the holder, and with a fetch out that
 * the cover took it joins it; either way the install neither serves nor
 * counts it, and the fetch's reply, which the home sends without waiting for
 * any EDT, serves it against the installed copy while the writer still
 * holds the turn.  Under the OWNER read source the reader's test finds no
 * right and no copy before the install, the install's cover finds on the
 * fetch only the readers parked before it, and the reader's exchange, later
 * than the cover's, parks it; the fetch it opens comes back to this rank,
 * the holder by then, which answers it from its own copy. */
static void reader_arrives_across_install(bool fetch_out) {
  begin(fetch_out ? "a reader that tested the right before the install joins "
                    "the fetch the install covered"
                  : "a reader that tested the right before the install opens "
                    "a fetch at the holder",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  struct fake_edt *first = NULL;
  if (fetch_out) {
    acquire(DB_MODE_RO);
    first = g_edts[0];
  }
  acquire(DB_MODE_RW);
  struct fake_edt *writer = g_edts[g_nedts - 1];
  g_at_reader_alloc = grant_lands;
  acquire(DB_MODE_RO);
  struct fake_edt *late = g_edts[g_nedts - 1];
  if (g_at_reader_alloc != NULL) {
    g_at_reader_alloc = NULL;
    fail("the reader did not reach its exchange after testing the right");
  }
  g_expect_covered = fetch_out ? 1u : 0u;
  if (g_n_covered != g_expect_covered ||
      (fetch_out && woke_at(first) != 0) ||
      woke_at(writer) != (fetch_out ? 1 : 0) || woke_at(late) >= 0) {
    fail("the install did not serve exactly the readers parked before it, "
         "before the writer");
  }
  if (!reader_parked() || read_requests() != 1) {
    fail("the reader did not park on one fetch out");
  }
  if (atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire) ==
      0u) {
    fail("the writer does not hold the turn");
  }
#if OWNER_ROUNDS
  if (!fetch_out) {
    /* The fetch left once this rank was the holder the home names: the home
     * sends it back here, and the holder answers its own read from its
     * bytes, recording no reader: its list never names itself for a round
     * of its own. */
    const struct arts_msg_inv_request_packet_s *r = read_request(0);
    struct arts_db_inv_redirect_args_s a = {
        .requester = REQ,
        .number = 1u,
        .db_guid = r->db_guid,
        .rdzv = {.addr = r->rdzv.addr,
                 .key = r->rdzv.key,
                 .txid = r->rdzv.txid,
                 .cookie = r->rdzv.cookie},
        .token = r->token,
    };
    uint64_t list = served_word();
    int sent_before = g_nsent;
    arts_handler_db_inv_redirect(g_db, &a);
    if (served_word() != list || g_nsent != sent_before) {
      fail("the holder recorded itself as a reader of its own copy, or sent "
           "its own read elsewhere");
    }
  } else
#endif
  {
    fetch_answered();
  }
  if (woke_at(late) != g_wakes - 1 || late->acq[0].ptr != b->data ||
      read_word() != word_committed()) {
    fail("the reader was not served by the fetch's reply against the "
         "installed copy");
  }
  for (int i = 0; i < g_wakes; i++) {
    release_buffer_hold(g_woken[i]);
  }
  writer_releases();
  end(g_wakes);
}

/* A reader whose test of the right ran before the install parks by the arm's
 * exchange on the reader word. */
static void reader_exchange_parks(void) {
  struct arts_db_cache_s *cache = &g_db->cache;
  struct fake_edt *f = new_edt(DB_MODE_RO);
  uint32_t idx = arts_db_reader_alloc(&cache->reader_pool);
  struct arts_db_reader_node_s *node =
      arts_db_reader_node(&cache->reader_pool, idx);
  node->edt = &f->edt;
  ARTS_DEP_WAITER_SET(node, &f->edt);
  node->slot = 0u;
  ARTS_DB_CENSUS_SET_HELD(node, false);
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    atomic_store_explicit(&node->next, INV_CACHE_HEAD_RO(cur),
                          memory_order_relaxed);
    next = inv_cache_compute_next(cur, INV_CACHE_OP_ACQ_RO, idx, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act != INV_CACHE_ACT_PARK) {
    fail("the reader's exchange found no fetch out to join");
  }
  g_late = f;
}
/* Such a reader parks while the cover serves the readers its exchange took:
 * ordered after the cover's, it joins the covered fetch, and the fetch's
 * reply serves it.  The cover serves what its exchange took and nothing
 * else, so no reader is lost or served twice. */
static void cover_meets_fetch_parker(void) {
  begin("a reader that parks while the cover serves is left to the fetch's "
        "reply",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_late = NULL;
  g_wake_step_edt = &g_edts[0]->edt;
  g_wake_step = reader_exchange_parks;
  grant_lands();
  if (g_late == NULL) {
    fail("the cover did not serve the reader it took");
  }
  g_expect_covered = 1u;
  if (woke_at(g_edts[0]) != 0 || woke_at(g_edts[1]) != 1) {
    fail("the install woke the writer before it served the reader parked "
         "before it");
  }
  if (woke_at(g_late) >= 0 || !reader_parked() || read_requests() != 1) {
    fail("a reader that parked while the cover served was lost, or served "
         "by it");
  }
  fetch_answered();
  if (woke_at(g_late) != g_wakes - 1 || g_late->acq[0].ptr != b->data ||
      read_word() != word_committed()) {
    fail("the reader parked since was not served by the fetch's reply");
  }
  for (int i = 0; i < g_wakes; i++) {
    release_buffer_hold(g_woken[i]);
  }
  writer_releases();
  end(3);
}

/* Once the write permission that covered the fetch has left the rank, the
 * next holder's release round targets this rank (under the HOME read source
 * the fetch's serve set its roster bit, and under PURGE the hand-back's
 * acceptance noted it too; under the OWNER read source the grant's trailer
 * names its shipper to the next holder, whose round the INVALIDATE comes
 * from) and its
 * INVALIDATE finds the covered fetch out: it marks the fetch and the ack it
 * owes stays with the rank.  The fetch's doomed reply, stamped no later than
 * the rank's own tenure, installs nothing over the buffer the rank kept from
 * that tenure, turns the copy valid, serves whoever parked since the cover --
 * nobody, or the readers that joined before and after the mark, each once,
 * from that kept buffer: it holds the rank's own last release or newer, and
 * no joiner is ordered after the marking round's release, which completes
 * only behind this reply's ack -- then runs the reserved purge and sends the
 * ack last.  The landing ends once, the fetch's count drops once, the copy is
 * retired, and the doomed serve counts no cover and each joiner once as a
 * remote serve.  With nobody parked the reply is the one-sided form, with
 * joiners the form that moves no bytes. */
static void fetch_killed_after_cover(bool joiners) {
  begin(joiners ? "a covered fetch kill-marked once the permission left serves "
                  "the readers that joined since once, then purges and acks"
                : "a covered fetch kill-marked once the permission left serves "
                  "nobody, then purges and acks",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  acquire(DB_MODE_RO);
  grant_covers();
  permission_leaves();
  int requests = read_requests();
  struct fake_edt *before = NULL;
  struct fake_edt *after = NULL;
  if (joiners) {
    acquire(DB_MODE_RO);
    before = g_edts[g_nedts - 1];
    if (woke_at(before) >= 0 || !reader_parked() ||
        read_requests() != requests) {
      fail("the reader did not join the covered fetch");
    }
  }
  round_kill_marks();
  uint64_t w = read_word();
  if (INV_CACHE_RO(w) != INV_RO_REQ_KILL || INV_CACHE_INFLIGHT(w) == 0u ||
      (INV_CACHE_HEAD_RO(w) != 0u) != joiners || INV_CACHE_OWED(w) != 0u ||
      INV_CACHE_RW(w) != INV_RW_IDLE) {
    fail("the INVALIDATE did not mark the covered fetch, keeping whoever "
         "joined it");
  }
  if (joiners) {
    acquire(DB_MODE_RO);
    after = g_edts[g_nedts - 1];
    if (woke_at(after) >= 0 || !reader_parked() ||
        read_requests() != requests) {
      fail("the reader did not join the kill-marked fetch");
    }
  }
  int wakes = g_wakes;
  int msgs = g_nsent;
  uint64_t remote = g_n_remote;
  uint64_t local = g_n_local;
  uint64_t covers = g_n_covered;
  int adopts_on_full = g_adopts_on_full;
  g_installed_v = 0u;
  if (joiners) {
    fetch_answered();
    if (g_adopts_on_full != adopts_on_full + 1) {
      fail("the doomed reply offered its landing where the kept buffer was "
           "not");
    }
  } else {
    read_answer_at(0, 1u, 3u);
    g_install_publishes = true;
    pairing_fire(true);
    g_install_publishes = false;
    if (g_installed_v != 3u) {
      fail("the doomed reply's bytes were not offered at their stamp");
    }
  }
  int served = joiners ? 2 : 0;
  if (g_wakes != wakes + served) {
    fail("the doomed reply did not serve exactly the readers that joined "
         "since the cover");
  }
  for (int i = wakes; i < g_wakes && i < MAXWOKEN; i++) {
    if (g_acks_at_wake[i] != 0) {
      fail("the owed ack left before the doomed serve");
    }
    if (g_woken[i]->dep_acq[0].ptr != b->data) {
      fail("a reader that joined was not served the kept buffer");
    }
  }
  if (joiners && (woke_at(before) < wakes || woke_at(after) < wakes)) {
    fail("a reader that joined was not served by the doomed reply");
  }
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != 1 || g_nsent != msgs + 1 ||
      g_sent[g_nsent - 1].type != MSG_DB_INV_INVALIDATE_ACK) {
    fail("the owed ack did not leave once, last");
  }
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)sent(
          MSG_DB_INV_INVALIDATE_ACK, 0);
  if (a->round_token != ROUND_TOKEN || a->db_guid != g_db->cache.db_guid) {
    fail("the owed ack did not name the round's token and the block");
  }
  if (read_word() != 0u) {
    fail("the doomed reply left the copy valid or the fetch out");
  }
  if (slot_buffer() != b ||
      atomic_load_explicit(&b->version, memory_order_relaxed) != 3u) {
    fail("the doomed reply installed over the kept buffer");
  }
  if (g_n_covered != covers ||
      (ARTS_DB_CENSUS &&
       (g_n_remote != remote + (uint64_t)served || g_n_local != local))) {
    fail("the doomed serve counted a cover, or its readers other than once "
         "each as a remote serve");
  }
  for (int i = wakes; i < g_wakes; i++) {
    release_buffer_hold(g_woken[i]);
  }
  end(g_wakes);
}

#endif

#if OWNER_ROUNDS
/* A reader that arrives while the rank's install awaits its confirmation is a
 * local hit: the rank holds the write permission, its bytes are the ones the
 * previous holder shipped at its own zero edge, and no writer of this rank
 * has run on them, since the install wakes none before its confirmation.  So
 * the reader is served at once from the installed copy, opening no fetch and
 * parking nowhere, counted as a local hit, while the writer whose request
 * brought the grant is still parked with its request out; a second reader
 * likewise.  The CONFIRM_ACK then wakes the writer, once. */
static void read_in_unconfirmed_window(void) {
  begin("a reader under an install that awaits its confirmation is a local "
        "hit, and no writer runs before the confirmation",
        GUID_SIZED, false);
  home_buffer(3u);
  struct arts_db_buffer_s *b = slot_buffer();
  acquire(DB_MODE_RW);
  struct fake_edt *writer = g_edts[0];
  write_answer(0, false);
  unsigned int wc =
      atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
  if (g_wakes != 0 || woke_at(writer) >= 0) {
    fail("a writer ran under an install the home has not confirmed");
  }
  if (wc != ARTS_GRANT_SEED_HOLDING + ARTS_GRANT_UNCONFIRMED || (int)wc > 0 ||
      count_sent(MSG_DB_GRANT_CONFIRM) != 1 ||
      count_sent(MSG_DB_GRANT_CONFIRM_ACK) != 0) {
    fail("the install does not await its confirmation");
  }
  for (int reader = 1; reader <= 2; reader++) {
    uint64_t local = g_n_local;
    uint64_t remote = g_n_remote;
    uint64_t before = read_word();
    acquire(DB_MODE_RO);
    struct fake_edt *r = g_edts[reader];
    if (g_wakes != reader || woke_at(r) != reader - 1) {
      fail("a reader under the unconfirmed install was not served at once");
    }
    if (read_requests() != 0 || read_word() != before ||
        INV_CACHE_INFLIGHT(before) != 0u || INV_CACHE_HEAD_RO(before) != 0u) {
      fail("a reader under the unconfirmed install opened a fetch or parked");
    }
    if (r->acq[0].ptr != b->data || slot_buffer() != b) {
      fail("a reader under the unconfirmed install was not served the "
           "installed copy");
    }
    if (ARTS_DB_CENSUS && (g_n_local != local + 1u || g_n_remote != remote)) {
      fail("a reader under the unconfirmed install was not counted once as "
           "a local hit");
    }
    if (woke_at(writer) >= 0 || parked_writers() != 1u ||
        write_axis() != WRITE_AXIS_SENT) {
      fail("a writer ran under an install the home has not confirmed");
    }
  }
  if (g_n_covered != 0u) {
    fail("an install with no reader parked counted a cover");
  }
  confirm_ack();
  if (g_wakes != 3 || woke_at(writer) != 2 || parked_writers() != 0u ||
      !write_axis_idle()) {
    fail("the confirmation did not wake the writer, once");
  }
  for (int i = 0; i < 3; i++) {
    release_buffer_hold(&g_edts[i]->edt);
  }
  end(3);
}
#endif

/* The answer that moves no bytes again, naming a landing of its own: the
 * first one ended the landing its request named. */
static void again_no_bytes(void) {
  struct arts_rdzv_landing_s l;
  (void)arts_db_buf_landing_alloc(SIZE, &l);
  read_reply(read_request(0), 0u, 0u, &l);
}
/* The one-sided answer again, into a landing of its own. */
static void again_one_sided(void) {
  struct arts_rdzv_landing_s l;
  (void)arts_db_buf_landing_alloc(SIZE, &l);
  read_reply(read_request(0), 1u, 3u, &l);
  pairing_fire(true);
}

/* A read request is answered once, and a reply carries nothing that tells one
 * request's answer from another's: a reply of any kind that finds no request
 * out ends the run.  An answer that moves no bytes (VAL's header-only answer,
 * INV's deliver) names the landing its request carried. */
static void read_reply_without_request(int kind) {
  static const char *names[] = {
#ifdef ARTS_VALIDITY_VAL
      "header-only read answer with no request out is fatal",
#else
      "read deliver that moves no bytes with no request out is fatal",
#endif
      "one-sided read answer with no request out is fatal"};
  begin(names[kind], GUID_SIZED, false);
  acquire(DB_MODE_RO);
  if (kind == 0) {
    read_answer(0, 0u);
    expect_fatal(again_no_bytes, "the second answer did not end the run");
  } else {
    read_answer(0, 1u);
    pairing_fire(true);
    expect_fatal(again_one_sided, "the second answer did not end the run");
  }
  end(1);
}

/* ---- the destroy's answer at a rank whose read request is out ---- */

/* The word that holds the read axis, and what it says of the request. */
static uint64_t read_word(void) {
#ifdef ARTS_VALIDITY_VAL
  return atomic_load_explicit(&g_db->cache.req_state, memory_order_acquire);
#else
  return atomic_load_explicit(&g_db->cache.cache_state, memory_order_acquire);
#endif
}
static bool read_out(uint64_t w) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_RO(w) != 0u;
#else
  return INV_CACHE_INFLIGHT(w) != 0u;
#endif
}
static bool owed_in(uint64_t w) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_OWED(w) != 0u;
#else
  return INV_CACHE_OWED(w) != 0u;
#endif
}
static bool readers_in(uint64_t w) {
#ifdef ARTS_VALIDITY_VAL
  return VREQ_GROUP(w) != 0u || VREQ_NEXT(w) != 0u;
#else
  return INV_CACHE_HEAD_RO(w) != 0u;
#endif
}
/* The word once the request's closer committed as on a live descriptor: the
 * window closed with no next one (VAL), the copy valid (INV). */
static uint64_t word_committed(void) {
#ifdef ARTS_VALIDITY_VAL
  return 0u;
#else
  return INV_CACHE_RO_AT(INV_RO_VALID);
#endif
}

/* The token this rank's read request carries: a caching rank's request to
 * the home, or under OWNER the home's own, which the home sent on to the
 * holder. */
#ifdef ARTS_READ_SOURCE_OWNER
#ifdef ARTS_VALIDITY_VAL
#define HOP_TYPE MSG_DB_SNAPSHOT_REDIRECT
#define HOP_PACKET arts_msg_snapshot_redirect_packet_s
#else
#define HOP_TYPE MSG_DB_INV_REDIRECT
#define HOP_PACKET arts_msg_inv_redirect_packet_s
#endif
#endif
static uint64_t read_token(void) {
#ifdef ARTS_READ_SOURCE_OWNER
  if (arts_global_rank_id == HOME) {
    return ((const struct HOP_PACKET *)sent(HOP_TYPE, 0))->token;
  }
#endif
  return read_request(0)->token;
}
/* The cookie of the landing that request advertised, which its answers echo. */
static uint64_t read_cookie(void) {
#ifdef ARTS_READ_SOURCE_OWNER
  if (arts_global_rank_id == HOME) {
    return ((const struct HOP_PACKET *)sent(HOP_TYPE, 0))->rdzv.cookie;
  }
#endif
  return read_request(0)->rdzv.cookie;
}

/* The rank's read request out with nobody parked on it: the rank's write
 * permission arrives and its install covers the request. */
static void cover(void) {
  grant_covers();
  uint64_t r = read_word();
  if (!read_out(r) || readers_in(r)) {
    fail("the cover did not leave the request out with nobody on it");
  }
}

/* GONE for this rank's read request, as it arrives from the rank whose
 * lookup found no block, echoing the request's token and landing. */
static void gone_arrives(void) {
  struct arts_msg_gone_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_GONE;
  p.header.size = sizeof(p);
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  p.token = read_token();
  p.cookie = read_cookie();
  arts_handler_db_gone(&p);
}

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The holder's self-serve: the home sent this rank's fetch on to this rank,
 * the holder, which answers it inline on its own cache. */
static void self_serve(void) {
  const struct arts_msg_inv_request_packet_s *r = read_request(0);
  const struct arts_rdzv_landing_s l = {.addr = r->rdzv.addr,
                                        .key = r->rdzv.key,
                                        .txid = r->rdzv.txid,
                                        .cookie = r->rdzv.cookie};
  arts_send_db_inv_deliver(REQ, g_db, &l, r->token);
}
#endif

/* The home's destroy notice for the block, as the dispatcher hands it to this
 * rank, under its lookup pin; every answer this rank sends the home is
 * checked to leave after the cache's retire. */
static void notice_arrives(void) {
  struct arts_db_cache_destroy_args_s a = {
      .db_guid = g_db->cache.db_guid,
      .home_token = FOREIGN_HOME_TOKEN,
      .sender = HOME,
  };
  g_send_hook = ack_after_retire;
  g_send_hook_type = MSG_DB_CACHE_DESTROY_ACK;
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_cache_destroy(g_db, &a);
  arts_shared_release(&pin);
}
/* The install's reference, which the notice's retire takes: a copy of the
 * test's, so that end() still finds the test's own. */
static void install_ref(void) { (void)arts_shared_copy(g_db->self_cb); }

/* A step run inside the window of the frame that decides the destroy's
 * answer, between its retire (and, on the home rank, its charge) and its
 * decision on the read word: the fuzz point there, which the frame reaches
 * once it stored the home token the answer would carry. */
static void (*g_in_window)(void);
static uint64_t g_window_token;
static bool decision_window(void) {
#ifdef ARTS_VALIDITY_INV
  uint64_t stored = g_db->notice_home_token;
#else
  uint64_t stored = g_db->cache.notice_home_token;
#endif
  if (stored != g_window_token) {
    return false;
  }
  void (*step)(void) = g_in_window;
  g_in_window = NULL;
  step();
  return true;
}
static void arm_window(uint64_t token, void (*step)(void)) {
  g_window_token = token;
  g_in_window = step;
  g_fuzz_hook = decision_window;
}
static void window_reached(void) {
  if (g_fuzz_hook != NULL) {
    g_fuzz_hook = NULL;
    fail("the window between the retire and the decision was not reached");
  }
}

enum { CLOSE_PACKET, CLOSE_LANDED, CLOSE_SELF, CLOSE_GONE, CLOSE_KINDS };
enum {
  ORDER_OWED,
  ORDER_AT_RETIRE,
  ORDER_IN_WINDOW,
  ORDER_IN_INSTALL,
  ORDER_KINDS
};
static int g_closer;
/* The closer of this rank's one read request. */
static void run_closer(void) {
  switch (g_closer) {
  case CLOSE_PACKET:
    read_answer(0, 0u);
    break;
  case CLOSE_LANDED:
    pairing_fire(true);
    break;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  case CLOSE_SELF:
    self_serve();
    break;
#endif
  case CLOSE_GONE:
    gone_arrives();
    break;
  default:
    fail("a closer no cell has");
  }
}

/* The notice reaches a rank whose read request is out.  Its retire comes
 * first; then, with the request still out, its CAS records owed and nothing
 * is answered, and the request's closer installs, closes the request, wakes
 * nobody, sends the deferred answer once, to the home with the notice's
 * token, and drops the request's count once; so too when the whole notice
 * runs inside the closer's install, between it and the closer's CAS, the
 * token then stored after the closer began.  A closer that runs at the
 * retire's entry, or inside the window between the retire and the decision,
 * finds no answer owed and commits as on a live descriptor, and the notice
 * then answers at once.  Either way exactly one answer leaves, after the
 * retire.  GONE's request, and a covered one, had its readers served by the
 * cover, so a closer that commits as on a live descriptor serves nobody; the
 * one-sided answer's packet arrives before the notice and its pairing
 * callback is the closer.  A deferred answer counts for the teardown's
 * information line until its closer sends it. */
static void deferred_answer(int closer, int order, bool covered) {
  static const char *const closers[CLOSE_KINDS] = {
      "the answer that moves no bytes", "the one-sided answer's pairing",
      "the holder's self-serve", "GONE on a covered request"};
  static const char *const orders[ORDER_KINDS] = {
      "closes on the deferred answer", "at the notice's retire commits",
      "inside the notice's window commits",
      "with the notice inside its install closes on the deferred answer"};
#ifdef ARTS_VALIDITY_VAL
  static const char covered_request[] = " on a covered window";
#else
  static const char covered_request[] = " on a covered fetch";
#endif
  static char name[200];
  covered = covered || closer == CLOSE_GONE;
  snprintf(name, sizeof(name), "%s%s %s", closers[closer],
           covered && closer != CLOSE_GONE ? covered_request : "",
           orders[order]);
  begin(name, GUID_SIZED, false);
  acquire(DB_MODE_RO);
  if (covered) {
    cover();
  }
  if (closer == CLOSE_LANDED) {
    read_answer(0, 1u);
  }
  int served = g_wakes;
  int adopts = g_adopts;
  g_installed_v = 0u;
  g_closer = closer;
  install_ref();
  if (order == ORDER_AT_RETIRE) {
    g_at_retire = run_closer;
  } else if (order == ORDER_IN_WINDOW) {
    arm_window(FOREIGN_HOME_TOKEN, run_closer);
  }
  bool live = order == ORDER_AT_RETIRE || order == ORDER_IN_WINDOW;
  if (order == ORDER_IN_INSTALL) {
    g_in_install = notice_arrives;
    run_closer();
    if (g_in_install != NULL) {
      g_in_install = NULL;
      fail("the closer installed nothing and ended no landing");
    }
  } else {
    notice_arrives();
  }
  if (order == ORDER_OWED) {
    uint64_t w = read_word();
    if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0) {
      fail("the notice answered with its rank's read request out");
    }
    if (!read_out(w) || !owed_in(w) || g_n_deferred != 1u) {
      fail("the notice did not record its answer owed on the request out");
    }
    if (!answers_owed_are(1)) {
      fail("the deferred answer was not counted for the teardown's line");
    }
    run_closer();
  } else if (order == ORDER_IN_WINDOW) {
    window_reached();
  } else if (g_at_retire != NULL) {
    g_at_retire = NULL;
    fail("the notice did not retire the cache");
  }
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (g_send_hook != NULL || count_sent(MSG_DB_CACHE_DESTROY_ACK) != 1) {
    fail("the notice was not answered exactly once");
  }
  check_ack(0, GUID_SIZED, FOREIGN_HOME_TOKEN);
  int wakes = served + (live && !covered ? 1 : 0);
  if (g_wakes != wakes) {
    fail(live ? "a closer with no answer owed did not commit as on a live "
                "descriptor"
              : "a closer on the deferred answer woke a reader");
  }
  if (read_word() !=
      (live && closer != CLOSE_GONE ? word_committed() : (uint64_t)0u)) {
    fail("the closer left its request out or the answer owed");
  }
  if (closer == CLOSE_LANDED ? g_installed_v != 3u
      : closer == CLOSE_GONE ? (g_adopts != adopts || g_installed_v != 0u)
                             : g_adopts != adopts + 1) {
    fail("the closer did not install what its answer brought");
  }
  if (g_n_deferred != (live ? 0u : 1u) || g_n_gone != 0u) {
    fail("the deferral or a GONE was miscounted");
  }
  if (closer == CLOSE_GONE) {
    g_landing_why = "GONE left the landing its request drew";
  }
  end(wakes);
}

/* GONE with no answer owed on a request whose readers were served: it closes
 * the request and sends nothing. */
static void gone_quiet(void) {
  begin("GONE on a covered request with no answer owed closes it quietly",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  cover();
  int served = g_wakes;
  int n = g_nsent;
  gone_arrives();
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (g_nsent != n || read_word() != 0u || g_n_gone != 0u ||
      g_n_deferred != 0u) {
    fail("GONE with no answer owed sent something or left the request out");
  }
  g_landing_why = "GONE left the landing its request drew";
  end(served);
}

#ifdef ARTS_VALIDITY_INV
/* A fetch a round kill-marked, whose answer finds the destroy's answer owed:
 * it closes, serves nobody and sends that answer alone, not the INVALIDATE
 * ack the mark owed (outside the destroy contract: the marking round waits
 * for that ack, and a legal destroy follows the round). */
static void killed_fetch_owed(void) {
  begin("a kill-marked fetch closing on owed sends the deferred answer alone",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  round_kill_marks();
  install_ref();
  notice_arrives();
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0 || g_n_deferred != 1u) {
    fail("the notice did not defer its answer to the kill-marked fetch");
  }
  read_answer(0, 0u);
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 1 ||
      count_sent(MSG_DB_INV_INVALIDATE_ACK) != 0) {
    fail("the fetch did not send the deferred answer alone");
  }
  check_ack(0, GUID_SIZED, FOREIGN_HOME_TOKEN);
  if (read_word() != 0u) {
    fail("the fetch was left out or its copy valid");
  }
  end(0);
}

/* The same kill-marked fetch answered inside the notice's window, before the
 * decision, finds no answer owed: it commits as on a live descriptor, serving
 * its cohort once, purging the copy and sending the INVALIDATE ack it owes,
 * once, with the round's token; the notice then answers at once. */
static void deliver_killed_fetch(void) { read_answer(0, 0u); }
static void killed_fetch_in_window(void) {
  begin("a kill-marked fetch answered inside the notice's window acks its "
        "round",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  round_kill_marks();
  install_ref();
  arm_window(FOREIGN_HOME_TOKEN, deliver_killed_fetch);
  notice_arrives();
  window_reached();
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 1 || g_n_deferred != 0u) {
    fail("the notice did not answer once, at once");
  }
  check_ack(0, GUID_SIZED, FOREIGN_HOME_TOKEN);
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)sent(
          MSG_DB_INV_INVALIDATE_ACK, 0);
  if (count_sent(MSG_DB_INV_INVALIDATE_ACK) != 1 ||
      a->round_token != ROUND_TOKEN || a->db_guid != GUID_SIZED) {
    fail("the live commit did not send its round's ack once");
  }
  if (read_word() != 0u) {
    fail("the fetch was left out or its copy valid");
  }
  end(1);
}

/* GONE on a kill-marked fetch whose readers were served closes it and sends
 * nothing: the ack the mark owed goes with the fetch (outside the destroy
 * contract: the marking round waits for that ack, and a legal destroy follows
 * the round).  The readers are served first and the round marks the fetch
 * after: a round reaches the rank only once the permission that covered the
 * fetch has left it. */
static void gone_on_killed_fetch(void) {
  begin("GONE on a kill-marked covered fetch closes it, sending no ack",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  cover();
  permission_leaves();
  round_kill_marks();
  int served = g_wakes;
  int n = g_nsent;
  gone_arrives();
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (g_nsent != n || read_word() != 0u) {
    fail("GONE on a kill-marked fetch sent something or left it out");
  }
  end(served);
}
#endif

#ifdef ARTS_VALIDITY_VAL
/* A window answered inside the notice's window commits as on a live
 * descriptor, serving its cohort and opening the next window for the reader
 * parked since: the request is out again when the notice decides, which
 * then records owed on the new window, whose answer closes on it and sends
 * the deferred answer, the reader parked on it served by nothing. */
static void answer_first_window(void) { read_answer(0, 0u); }
static void next_window_in_window(void) {
  begin("a window answered inside the notice's window opens the next, which "
        "closes on the deferred answer",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RO);
  install_ref();
  arm_window(FOREIGN_HOME_TOKEN, answer_first_window);
  notice_arrives();
  window_reached();
  uint64_t w = read_word();
  if (g_wakes != 1 || read_requests() != 2) {
    fail("the first window's answer did not serve it and open the next");
  }
  if (!read_out(w) || !owed_in(w) || g_n_deferred != 1u ||
      count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0) {
    fail("the notice did not defer its answer to the next window");
  }
  read_answer(1, 0u);
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 1) {
    fail("the next window did not send the deferred answer once");
  }
  check_ack(0, GUID_SIZED, FOREIGN_HOME_TOKEN);
  if (read_word() != 0u) {
    fail("the next window was left out or the answer owed");
  }
  end(1);
}
#endif

/* In a child: `step` must end the run, printing `line`. */
static void expect_fatal_line(void (*step)(void), const char *line,
                              const char *what) {
  child_ends_run(step, line, what);
}

/* A descriptor is told of its destroy once: a second notice while the first's
 * answer is owed ends the run.  The request's answer then closes on the
 * deferred answer. */
static void notice_twice(void) {
  begin("a second notice while the answer is owed ends the run", GUID_SIZED,
        false);
  acquire(DB_MODE_RO);
  install_ref();
  notice_arrives();
  expect_fatal(notice_arrives, "a second notice did not end the run");
  read_answer(0, 0u);
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 1) {
    fail("the deferred answer did not leave once");
  }
  end(0);
}

/* GONE answers a request: with none out it ends the run, the landing it
 * names ended first. */
static uint64_t g_stray_cookie;
static void gone_stray(void) {
  struct arts_msg_gone_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_GONE;
  p.header.size = sizeof(p);
  p.header.rank = HOME;
  p.db_guid = g_db->cache.db_guid;
  p.token = arts_db_token(g_db);
  p.cookie = g_stray_cookie;
  arts_handler_db_gone(&p);
}
static void gone_without_request(void) {
  begin("GONE with no read request out ends the run, its landing ended",
        GUID_SIZED, false);
  struct arts_rdzv_landing_s l;
  (void)arts_db_buf_landing_alloc(SIZE, &l);
  g_stray_cookie = l.cookie;
  g_gone_ends_landing = true;
  expect_fatal(gone_stray, "GONE with no request out did not end the run");
  g_gone_ends_landing = false;
  landing_end((struct arts_db_buffer_s *)(uintptr_t)l.cookie);
  end(0);
}

/* GONE on a request with readers parked on it: they wait for a block that no
 * longer exists, so the run ends at the requester naming the block, whether
 * or not the destroy's answer is owed.  The request's answer then closes it
 * as the word says. */
static void gone_with_readers(bool owed) {
  begin(owed ? "GONE with readers parked and the answer owed ends the run"
             : "GONE with readers parked ends the run naming the block",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  if (owed) {
    install_ref();
    notice_arrives();
  }
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "data block %lu: a read request found no block, with "
                 "readers parked on it on rank %u",
                 (unsigned long)GUID_SIZED, REQ);
  g_gone_ends_landing = true;
  expect_fatal_line(gone_arrives, line,
                    "GONE with readers parked did not end the run naming "
                    "the block");
  g_gone_ends_landing = false;
  read_answer(0, 0u);
  end(owed ? 0 : 1);
}

/* A request for a block with no bytes advertises no landing, and its GONE
 * echoes cookie 0, which names none: GONE closes the request and ends
 * nothing. */
static void gone_no_landing(void) {
  begin("GONE with cookie 0 closes a request that advertised no landing",
        GUID_EMPTY, false);
  acquire(DB_MODE_RO);
  if (read_cookie() != 0u || g_landings != 0) {
    fail("a request for a block with no bytes advertised a landing");
  }
  cover();
  int served = g_wakes;
  int n = g_nsent;
  gone_arrives();
  if (g_deleted != 0) {
    fail("a count was dropped that was never taken");
  }
  if (g_nsent != n || read_word() != 0u) {
    fail("GONE with no answer owed sent something or left the request out");
  }
  end(served);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* ---- the home rank's own read request at its block's destroy ---- */

/* The home rank's reader: the home holds no bytes, so its request, a
 * self-send, is sent on to the holder, REQ. */
static void home_read_out(void) {
  acquire(DB_MODE_RO);
  if (!read_out(read_word()) || count_sent(HOP_TYPE) != 1) {
    fail("the home's reader did not send its request on to the holder");
  }
}

/* The holder's answer to the home's own request, moving no bytes. */
static void home_answered(void) {
#ifdef ARTS_VALIDITY_VAL
  const struct arts_msg_snapshot_redirect_packet_s *r =
      (const struct arts_msg_snapshot_redirect_packet_s *)sent(HOP_TYPE, 0);
  struct arts_db_snapshot_response_args_s a = {
      .db_guid = r->db_guid,
      .token = r->token,
      .data_present = 0u,
      .version = 0u,
      .db_size = SIZE,
      .rdzv_txid = 0u,
      .rdzv_cookie = r->rdzv.cookie,
  };
  uint8_t census = arts_db_census_serving(true);
  arts_handler_db_snapshot_response(&a);
  arts_db_census_served(census);
#else
  const struct arts_msg_inv_redirect_packet_s *r =
      (const struct arts_msg_inv_redirect_packet_s *)sent(HOP_TYPE, 0);
  struct arts_msg_inv_deliver_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.rank = REQ;
  p.db_guid = r->db_guid;
  p.data_size = SIZE;
  p.rdzv_cookie = r->rdzv.cookie;
  p.token = r->token;
  arts_handler_db_inv_deliver(&p, sizeof(p));
#endif
}

/* At the frame's decision the home rank's unit is charged, beside the
 * frame's own. */
static void unit_charged(void) {
  if (units_now(g_db) != 2u) {
    fail("the home rank's unit was not charged before the decision");
  }
}
static void unit_charged_closer_runs(void) {
  unit_charged();
  home_answered();
}

enum { HOME_CLOSER_LAST, HOME_CLOSER_FIRST, HOME_CLOSER_IN_WINDOW,
       HOME_IDLE, HOME_KINDS };
/* The home's destroy round with the home rank's own read request out, the
 * roster's one notice to REQ.  The frame charges one more unit before its
 * decision; with the request still out the decision records owed, defers
 * that unit to the request's closer, which consumes it, and the round ends
 * with the last of that closer and REQ's answer, never before the closer;
 * the home rank answers itself by no message.  A closer inside the window
 * commits as on a live descriptor, and the decision then gives the unit
 * back, as it does with no request out. */
static void home_unit(int how) {
  static const char *const names[HOME_KINDS] = {
      "the home rank's own request closes last on the unit its round deferred",
      "the home rank's own request closes first on the unit its round "
      "deferred",
      "the home rank's own request closed inside the window: the unit given "
      "back",
      "no request out on the home rank: the unit given back"};
  begin(names[how], GUID_SIZED, true);
  round_baseline();
  g_poison = true;
  if (how != HOME_IDLE) {
    home_read_out();
  }
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  if (how == HOME_CLOSER_IN_WINDOW) {
    arm_window(arts_db_token(g_db), unit_charged_closer_runs);
  } else if (how != HOME_CLOSER_LAST) {
    arm_window(arts_db_token(g_db), unit_charged);
  }
  destroy_arrives();
  if (how != HOME_CLOSER_LAST) {
    window_reached();
  }
  bool deferred = how == HOME_CLOSER_LAST || how == HOME_CLOSER_FIRST;
  if (g_n_deferred != (deferred ? 1u : 0u) ||
      owed_in(read_word()) != deferred) {
    fail("the home rank's decision did not defer exactly a request out");
  }
  check_notices(g_db, 0, 1, (const unsigned int[]){REQ},
                (const uint32_t[]){deferred ? 3u : 2u});
  arts_shared_release(&held);
  if (how == HOME_CLOSER_FIRST) {
    home_answered();
    if (g_gives != g_gives0 || units_now(g_db) != 1u || g_deleted != 0) {
      fail("the round ended at the home rank's closer with REQ's answer "
           "owed");
    }
    answer_notice(0);
  } else if (how == HOME_CLOSER_LAST) {
    answer_notice(0);
    if (g_gives != g_gives0 || units_now(g_db) != 1u || g_deleted != 0) {
      fail("the round ended with the home rank's own request out");
    }
    home_answered();
  } else {
    answer_notice(0);
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0 || g_n_gone != 0u) {
    fail("the home rank answered itself by a message");
  }
  rounds_over(1u);
  end_dropped(how == HOME_CLOSER_IN_WINDOW ? 1 : 0);
}

/* The home rank's own request, its readers served by the cover, closed by
 * GONE on the unit its round deferred: from the holder, whose lookup found
 * its copy retired by the notice, or (VAL·OWNER) the GONE the home rank sends
 * itself when it redirects that request to its own rank on the retired home,
 * echoing the landing the request advertised. */
static void home_unit_gone(bool self) {
  begin(self ? "the home rank's own request closed by the GONE it sends "
               "itself, on the deferred unit"
             : "the home rank's own request closed by GONE from the holder, "
               "on the deferred unit",
        GUID_SIZED, true);
  round_baseline();
  g_poison = true;
  home_read_out();
  cover();
  int served = g_wakes;
  arts_shared_ptr_t held = arts_shared_copy(g_db->self_cb);
  destroy_arrives();
  arts_shared_release(&held);
  if (g_n_deferred != 1u) {
    fail("the home rank's decision did not defer its unit");
  }
  answer_notice(0);
  if (g_gives != g_gives0 || units_now(g_db) != 1u || g_deleted != 0) {
    fail("the round ended with the home rank's own request out");
  }
  if (self) {
#if defined(ARTS_VALIDITY_VAL)
    const struct arts_msg_snapshot_redirect_packet_s *r =
        (const struct arts_msg_snapshot_redirect_packet_s *)sent(HOP_TYPE, 0);
    const struct arts_rdzv_landing_s fwd = {.addr = r->rdzv.addr,
                                            .key = r->rdzv.key,
                                            .txid = r->rdzv.txid,
                                            .cookie = r->rdzv.cookie};
    arts_send_db_snapshot_redirect(g_db, HOME, HOME, &fwd, r->token);
#endif
  } else {
    gone_arrives();
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0 ||
      g_n_gone != (self ? 1u : 0u)) {
    fail("the GONE or the home rank's answer was miscounted");
  }
  g_landing_why = "GONE left the landing its request drew";
  rounds_over(1u);
  end_dropped(served);
}

#ifdef ARTS_VALIDITY_VAL
/* The home rank's writer, whose request asked for the write permission. */
static struct fake_edt *g_home_writer;

/* At the send of the home rank's next window, after its closer opened it and
 * served the previous cohort and the send drew its landing, before it looks
 * at the home (in a run: the progress thread that runs the window's answer,
 * descheduled there): the home rank's write permission arrives -- the
 * holder's ship answering the revocation the home's baton sent it for the
 * home rank's writer -- and its install covers the window's reader before the
 * CONFIRM, whose answer the home rank gives itself inline and which wakes the
 * writer; the readers and the writer release (their EDTs' ends, on workers);
 * the program then destroys the block, ordered after those releases: the
 * destroy frame retires the home, charges the home rank's unit and defers it
 * to that window, out and covered; the roster's answer (the ex-holder's, to
 * its notice) leaves that unit the round's last. */
static void destroy_before_next_send(void) {
  uint64_t w = read_word();
  if (!read_out(w) || VREQ_GROUP(w) == 0u || VREQ_NEXT(w) != 0u) {
    fail("the next window was not open with its reader on it at its send");
  }
  struct fake_edt *reader = g_edts[1];
  int served = g_wakes;
  holder_ships_to_home(0);
  g_expect_covered = 1u;
  if (g_wakes != served + 2 || woke_at(reader) != served ||
      woke_at(g_home_writer) != served + 1 || g_n_covered != 1u ||
      !request_covered()) {
    fail("the home rank's write permission did not cover the next window's "
         "reader before it woke the writer, leaving the window out");
  }
  for (int i = 0; i < g_wakes; i++) {
    release_buffer_hold(g_woken[i]);
  }
  writer_releases();
  destroy_arrives();
  w = read_word();
  if (g_n_deferred != 1u || !read_out(w) || !owed_in(w)) {
    fail("the destroy frame did not defer the home rank's unit to the next "
         "window");
  }
  answer_notice(0);
  if (units_now(g_db) != 1u || g_gives != g_gives0 || g_deleted != 0) {
    fail("the round ended before the next window's closer");
  }
}

/* The home rank's next window, which a window's answer opens for a reader
 * parked meanwhile and sends after serving the previous cohort, finds its
 * home retired by a destroy that the write permission's cover made legal:
 * the send is answered GONE inline, which ends the landing the send drew,
 * closes the request quietly and consumes the home rank's deferred unit, so
 * that the round ends there, once; the request's count is the descriptor's
 * last, dropped once inside the send, and nothing touches the descriptor
 * after it.
 *
 * The write permission on the home rank of the OWNER cell: the block's
 * creator, REQ, holds the write grant; the home rank's writer finds none and
 * asks, its write request a self-send to the home's body, whose baton revokes
 * the holder for the home (GRANT_INVALIDATE to REQ).  REQ's zero edge ships
 * the grant (GRANT_RESPONSE), whose handler on the home rank installs it
 * unconfirmed, runs the cover and sends the CONFIRM to its own rank, where
 * the home flips the holder and answers CONFIRM_ACK inline, which wakes the
 * writer: the install the scenario runs is the real one. */
static void next_window_sent_on_retired_home(void) {
  begin("the home rank's next window sent on its home retired by a destroy "
        "is answered GONE on the deferred unit",
        GUID_SIZED, true);
  round_baseline();
  g_poison = true;
  home_read_out();
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
  g_home_writer = g_edts[g_nedts - 1];
  if (g_n_gone != 0u || g_wakes != 0 ||
      count_sent(MSG_DB_GRANT_INVALIDATE) != 1) {
    fail("the home's readers were served before the answer, or its writer's "
         "request revoked no holder");
  }
  g_at_draw = destroy_before_next_send;
  home_answered();
  if (g_at_draw != NULL) {
    g_at_draw = NULL;
    fail("the next window's request drew no landing");
  }
  if (g_deleted != 1) {
    fail("the request's count was not the descriptor's last, dropped once "
         "inside its send");
  }
  if (g_n_gone != 1u || g_n_deferred != 1u) {
    fail("the GONE or the deferral was miscounted");
  }
  if (count_sent(MSG_DB_CACHE_DESTROY_ACK) != 0 ||
      count_sent(HOP_TYPE) != 1) {
    fail("the home rank answered itself by a message, or its next window "
         "left the rank");
  }
  g_landing_why = "the GONE left the landing its send drew";
  rounds_over(1u);
  end_dropped(3);
}
#endif
#endif

#if QUEUED_RECORDS
/* The EDT whose queue holds a scenario's write-half records, run by this
 * thread; freed with its queue block at its last count. */
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;
static struct arts_edt_s *g_qedt;
static int g_qedt_freed;
static void qedt_deleter(void *p) {
  if (p != g_qedt) {
    fail("the EDT's deleter ran on another object");
  }
  g_qedt_freed++;
  arts_edt_queue_free(g_qedt->q);
  free(p);
}
/* The EDT, with its install's count and its runnable phase's. */
static void qedt_begin(void) {
  g_qedt = (struct arts_edt_s *)calloc(1, sizeof(*g_qedt));
  g_qedt->edt_type = ARTS_EDT_CPU;
  g_qedt->self_cb = arts_shared_make(g_qedt, qedt_deleter);
  (void)arts_shared_copy(g_qedt->self_cb);
  g_qedt_freed = 0;
}
/* The EDT ends, every record of its queue closed: its END claim puts the
 * runnable phase's count down, and its install's count is the last. */
static void qedt_end(void) {
  arts_current_edt = g_qedt;
  if (arts_edt_queue_end(g_qedt->q)) {
    arts_shared_ptr_t r = g_qedt->self_cb;
    arts_shared_release(&r);
  }
  arts_current_edt = NULL;
  if (g_qedt_freed != 0) {
    fail("the EDT went before its install's count");
  }
  arts_shared_ptr_t h = g_qedt->self_cb;
  arts_shared_release(&h);
  if (g_qedt_freed != 1) {
    fail("the EDT's queue kept a count on it");
  }
}
#endif

#if OWNER_ROUNDS
/* ---- a write half where the rank that holds the write grant runs the
 * round ----
 *
 * A release, or a publish, of a write hold bumps the version and leaves a
 * record in its EDT's queue: the record pins the descriptor, carries the
 * release's count-dropping edge, and is charged with one unit for the round
 * of this rank that covers it.  Nothing goes to the home.  A write half that
 * finds no copy in the rank's list of the ranks it served, no round under way
 * and nothing of its EDT open leaves no record.  A round that finds
 * copies sends each an INVALIDATE with this rank's token, takes one count on
 * the descriptor, and its last ack finishes it: the record closes there, its
 * continuation running the edge and dropping the pin, and the round's count
 * goes last. */

/* The nth record a write half left in the EDT's queue, on the block. */
static struct arts_edt_queue_entry_s *half_entry(arts_guid_t guid, int nth) {
  struct arts_edt_queue_entry_s *e =
      g_qedt->q == NULL
          ? NULL
          : atomic_load_explicit(&g_qedt->q->first, memory_order_relaxed);
  while (e != NULL && nth-- > 0) {
    e = atomic_load_explicit(&e->next, memory_order_relaxed);
  }
  if (e == NULL || e->obj != guid) {
    fail("a write half left no record on its block in its EDT's queue");
  }
  return e;
}
/* That record closed: its continuation ran and dropped its pin. */
static bool half_closed(arts_guid_t guid, int nth) {
  struct arts_edt_queue_entry_s *e = half_entry(guid, nth);
  return atomic_load_explicit(&e->stage, memory_order_relaxed) ==
             ARTS_EDT_QUEUE_RETIRED &&
         atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) == 1u &&
         atomic_load_explicit(&e->u.cut.due, memory_order_relaxed) == 0u &&
         e->u.cut.q.held.pin == NULL;
}
/* That record open, awaiting its round's unit alone: the frame dropped its
 * own, and the pin is held. */
static bool half_awaits_round(arts_guid_t guid, int nth) {
  struct arts_edt_queue_entry_s *e = half_entry(guid, nth);
  return atomic_load_explicit(&e->stage, memory_order_relaxed) ==
             ARTS_EDT_QUEUE_CUT &&
         atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) == 0u &&
         atomic_load_explicit(&e->u.cut.due, memory_order_relaxed) == 1u &&
         e->u.cut.site == ARTS_CUT_INV_ROUND && e->u.cut.q.held.pin != NULL;
}
/* The EDT's release of its write hold, or its publish, through the arm. */
static void write_half(bool release) {
  arts_current_edt = g_qedt;
  if (release) {
    arts_db_release_rw(&g_db->cache, NULL);
  } else {
    arts_db_publish_rw(&g_db->cache, NULL);
  }
  arts_current_edt = NULL;
}
static bool round_idle(void) {
  const struct arts_db_inv_round_s *r = &g_db->cache.round;
  return atomic_load_explicit(&r->round_queue, memory_order_relaxed) == 0u &&
         atomic_load_explicit(&r->round_acks, memory_order_relaxed) == 0u &&
         r->round_entries == NULL;
}
static unsigned int holds(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_acquire);
}

/* The home rank, the block's creator, holds the write grant and its create's
 * hold, and has served no rank.  Its publish and then its release find
 * nothing to retire: nothing is sent, no record is made, the publish keeps
 * the hold and the release drops it, and the round is left idle with no count
 * on the descriptor. */
static void write_half_no_copy(void) {
  begin_as("a write half whose rank served no copy leaves no record and "
           "sends nothing",
           GUID_SIZED, true, HOME, SIZE);
  home_buffer(1u);
  struct arts_db_buffer_s *b = slot_buffer();
  if (holds() != ARTS_GRANT_SEED_HOLDING) {
    fail("the creator does not hold the grant and its create's hold");
  }
  qedt_begin();
  write_half(false);
  if (g_nsent != 0 || served_word() != 0u) {
    fail("a publish with no copy out sent a message");
  }
  if (atomic_load_explicit(&b->version, memory_order_relaxed) != 2u ||
      g_qedt->q != NULL || holds() != ARTS_GRANT_SEED_HOLDING ||
      !round_idle()) {
    fail("the publish did not bump the version, leave no record, keep the "
         "hold and leave the round idle");
  }
  write_half(true);
  if (g_nsent != 0) {
    fail("a release with no copy out sent a message");
  }
  if (atomic_load_explicit(&b->version, memory_order_relaxed) != 3u ||
      g_qedt->q != NULL || holds() != ARTS_GRANT_SEED_IDLE || !round_idle()) {
    fail("the release did not bump the version, leave no record, drop the "
         "hold in its call and leave the round idle");
  }
  qedt_end();
  end(0);
}

/* A read request of REQ with a landing reaches the home, which holds the
 * write grant and the block's bytes: it serves the read itself, recording REQ
 * in its list first. */
#define READER_TOKEN ((uint64_t)0x6c6c00u)
static void holder_serves_req(void) {
  struct arts_db_inv_request_args_s a = {
      .requester = REQ,
      .db_guid = g_db->cache.db_guid,
      .mode = DB_MODE_RO,
      .rdzv = {.addr = 0x2000u, .key = 2u, .txid = 77u, .cookie = 0x3000u},
      .token = READER_TOKEN,
  };
  home_buffer(1u);
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_inv_request(g_db, &a);
  arts_shared_release(&pin);
  const struct arts_msg_inv_deliver_packet_s *d =
      (const struct arts_msg_inv_deliver_packet_s *)sent_alone(
          MSG_DB_INV_DELIVER, REQ);
  if (d == NULL || d->token != READER_TOKEN ||
      served_word() != (uint64_t)1 << REQ) {
    fail("the holder did not serve the read and record its reader");
  }
}
/* The round's one INVALIDATE: to REQ, naming the block, with this rank's
 * token. */
static const struct arts_msg_inv_invalidate_packet_s *
round_invalidates_req(arts_guid_t guid, uint64_t token) {
  int k = -1;
  for (int i = 0; i < g_nsent; i++) {
    if (g_sent[i].type == MSG_DB_INV_INVALIDATE) {
      k = i;
    }
  }
  const struct arts_msg_inv_invalidate_packet_s *inv =
      k < 0 ? NULL
            : (const struct arts_msg_inv_invalidate_packet_s *)g_sent[k].buf;
  if (count_sent(MSG_DB_INV_INVALIDATE) != 1 || g_sent[k].rank != (int)REQ ||
      inv->header.rank != HOME || inv->db_guid != guid ||
      inv->round_token != token) {
    fail("the round did not send the served rank, alone, an INVALIDATE with "
         "its own rank's token");
  }
  if (count_sent(MSG_DB_PUBLISH) != 0 || count_sent(MSG_DB_PUBLISH_ACK) != 0) {
    fail("a write half published to the home");
  }
  return inv;
}
/* REQ's ack of that INVALIDATE, by the round's token. */
static void req_acks(const struct arts_msg_inv_invalidate_packet_s *inv) {
  struct arts_msg_inv_invalidate_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_INV_INVALIDATE_ACK;
  p.header.rank = REQ;
  p.db_guid = inv->db_guid;
  p.round_token = inv->round_token;
  arts_handler_db_inv_invalidate_ack(&p);
}
/* The home's round revokes this rank, the holder, for REQ's write request,
 * which advertises no landing. */
#define NEXT_OWNER_TOKEN ((uint64_t)0x4c4c00u)
#define NEXT_TRANSFER_TOKEN ((uint64_t)0x4d4d00u)
static void revoked_for_req(void) {
  struct arts_db_grant_invalidate_args_s a = {
      .db_guid = g_db->cache.db_guid,
      .new_owner_rank = REQ,
      .new_owner_rdzv = ARTS_RDZV_NO_LANDING,
      .new_owner_have = ARTS_GRANT_VERSION_NONE,
      .new_owner_token = NEXT_OWNER_TOKEN,
      .home_token = NEXT_TRANSFER_TOKEN,
  };
  arts_shared_ptr_t pin = arts_shared_copy(g_db->self_cb);
  arts_handler_db_grant_invalidate(g_db, &a);
  arts_shared_release(&pin);
}

/* The holder served REQ, then releases its hold: the round takes REQ out of
 * the list and sends it an INVALIDATE, and the release's record stays open,
 * pinning the descriptor, with its count-dropping edge not run.  A revocation
 * that arrives meanwhile withdraws the right and ships nothing: the hold
 * is still counted.  REQ's ack, the round's last, finishes the round: the
 * record closes, its continuation drops the hold, which is the zero edge, so
 * the grant ships to the rank the revocation named, after the round; the pin
 * goes, and the round's count with the ack's frame. */
static void write_half_awaits_round(void) {
  begin_as("a write half with a served copy out stays a record until its "
           "round's last ack, its edge and a revocation's ship behind it",
           GUID_SIZED, true, HOME, SIZE);
  holder_serves_req();
  qedt_begin();
  write_half(true);
  const struct arts_msg_inv_invalidate_packet_s *inv =
      round_invalidates_req(GUID_SIZED, arts_db_token(g_db));
  if (served_word() != 0u || atomic_load_explicit(&g_db->cache.round.round_acks,
                                                  memory_order_relaxed) != 1u) {
    fail("the round did not take its target out of the list and arm for its "
         "one ack");
  }
  if (!half_awaits_round(GUID_SIZED, 0) || holds() != ARTS_GRANT_SEED_HOLDING) {
    fail("the release's record closed, or its edge ran, before its round's "
         "last ack");
  }
  revoked_for_req();
  if (count_sent(MSG_DB_GRANT_RESPONSE) != 0 || holds() != 1u) {
    fail("the grant shipped, or the hold went, before the release's round "
         "ended");
  }
  int before = g_nsent;
  req_acks(inv);
  if (!half_closed(GUID_SIZED, 0) || !round_idle()) {
    fail("the last ack did not close the release's record and end the round");
  }
  if (holds() != 0u || count_sent(MSG_DB_GRANT_RESPONSE) != 1 ||
      g_nsent != before + 1 || g_sent[g_nsent - 1].rank != (int)REQ ||
      g_sent[g_nsent - 1].type != MSG_DB_GRANT_RESPONSE) {
    fail("the record's continuation did not drop the hold and ship the "
         "grant, once, to the rank the revocation named");
  }
  const struct arts_msg_grant_response_packet_s *g =
      (const struct arts_msg_grant_response_packet_s *)g_sent[g_nsent - 1].buf;
  if (g->token != NEXT_OWNER_TOKEN || g->home_token != NEXT_TRANSFER_TOKEN ||
      g->trailer_count != 1u) {
    fail("the ship does not carry the transfer's tokens and its one rank "
         "word");
  }
  qedt_end();
  end(0);
}

/* The same release, the test's reference dropped while its round is armed:
 * the record's pin and the round's count hold the descriptor.  The last ack's
 * frame closes the record, whose continuation drops the pin, ends the round,
 * and drops the round's count last: the deleter runs there, once, and nothing
 * touches the descriptor after it. */
static void write_half_last_count_in_ack(void) {
  begin_as("a round's last ack closes the record, ends the round and drops "
           "the descriptor's last count, in that order",
           GUID_SIZED, true, HOME, SIZE);
  holder_serves_req();
  qedt_begin();
  write_half(true);
  struct arts_msg_inv_invalidate_packet_s inv =
      *round_invalidates_req(GUID_SIZED, arts_db_token(g_db));
  if (!half_awaits_round(GUID_SIZED, 0)) {
    fail("the release's record closed before its round's last ack");
  }
  g_poison = true;
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  if (g_deleted != 0) {
    fail("an armed round and its open record hold no count on the "
         "descriptor");
  }
  req_acks(&inv);
  if (!half_closed(GUID_SIZED, 0)) {
    fail("the last ack did not close the release's record");
  }
  qedt_end();
  end_dropped(0);
}
#endif

#if PUBLISHES
#ifdef ARTS_VALIDITY_INV
/* REQ's ack to the INVALIDATE that just left, echoing the round's token. */
static void ack_remote_invalidate(void) {
  const struct arts_msg_inv_invalidate_packet_s *inv =
      (const struct arts_msg_inv_invalidate_packet_s *)g_sent[g_nsent - 1].buf;
  struct arts_msg_inv_invalidate_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  p.header.message_type = MSG_DB_INV_INVALIDATE_ACK;
  p.header.rank = REQ;
  p.db_guid = inv->db_guid;
  p.round_token = inv->round_token;
  arts_handler_db_inv_invalidate_ack(&p);
}
#endif

/* A release landed after the home's flight left, so the flight's ACK
 * relaunches it, under the flight's count alone.  The relaunched publish's
 * body acknowledges it inline, landing the flight and dropping that count.
 * Under INV that ACK ends the relaunched round, which retires REQ's copy and
 * whose ack arrives while the round is still sending, and the round's
 * finisher still ends its hold on the descriptor afterwards.  The deleter may
 * run only once the publish's body has returned.  Where the release's record
 * lies in its EDT's queue, it holds a pin on the descriptor of its own,
 * which its continuation, run by the unit the inline ACK takes after its
 * landing, drops inside that body. */
static void home_flight_relaunch_lands(void) {
#ifdef ARTS_VALIDITY_INV
  begin("home's relaunched flight landed by its own round's ACK", GUID_SIZED,
        true);
#else
  begin("home's relaunched flight landed by its own ACK", GUID_SIZED, true);
#endif
  struct arts_db_cache_s *cache = &g_db->cache;
  home_buffer(2u);
#ifdef ARTS_VALIDITY_INV
  (void)arts_rank_bitset_set(&g_db->roster, REQ);
#endif
  atomic_store_explicit(&cache->pub_flight, 1u, memory_order_relaxed);
  arts_db_axis_take(g_db);
  /* A joiner's record, as its frame leaves it: in its EDT's queue, its pin
   * and its waiter at version 2 charged before the push, its frame's unit
   * dropped. */
  qedt_begin();
  struct arts_cut_s *rec = arts_edt_queue_open_cut(
      &g_qedt->q, g_qedt->self_cb, NULL, cache->db_guid, ARTS_CUT_PUBLISH);
  rec->q.held.pin = arts_shared_copy(g_db->self_cb);
  rec->edge = false;
  rec->q.waiter.version = 2u;
  rec->q.waiter.cut = rec;
  rec->q.gate.cut = rec;
  arts_cut_charge(rec, 1u);
  arts_lf_stack_push(&cache->pub_waiters, &rec->q.waiter.link);
  if (arts_cut_frame_drop(rec)) {
    fail("the frame's drop found the waiter's unit already taken");
  }
  struct arts_db_publish_ack_args_s a = {.db_guid = cache->db_guid,
                                         .token = arts_db_token(g_db),
                                         .cut = 0u,
                                         .version = 1u};
  arts_shared_ptr_t h = g_db->self_cb;
  arts_shared_release(&h);
  g_poison = true;
#ifdef ARTS_VALIDITY_INV
  g_send_hook = ack_remote_invalidate;
  g_send_hook_type = MSG_DB_INV_INVALIDATE;
#endif
  arts_handler_db_publish_ack(&a);
#ifdef ARTS_VALIDITY_INV
  if (g_send_hook != NULL) {
    g_send_hook = NULL;
    fail("the relaunched round retired no copy");
  }
#endif
  if (atomic_load_explicit(&rec->done, memory_order_relaxed) != 1u ||
      atomic_load_explicit(&rec->due, memory_order_relaxed) != 0u ||
      rec->q.held.pin != NULL) {
    fail("the release behind the flight was not closed");
  }
  qedt_end();
  end_dropped(0);
}
#endif

#ifdef ARTS_RETENTION_PURGE
/* The home's own write request, queued while another rank holds the right,
 * is served from the front of the queue by the hand-back's acceptance. */
static void write_self_front(void) {
  begin("home's own write request served from its queue's front", GUID_SIZED,
        true);
  acquire(DB_MODE_RW);
  if (count_sent(MSG_DB_GRANT_REQUEST) != 0) {
    fail("the home's own request left the rank");
  }
  struct arts_db_grant_return_reply_s reply = {
      .cut = 0u, .token = 0u, .version = 0u, .ack = false, .credit = false};
  arts_db_grant_return_arrived(g_db, REQ, &reply);
  end(1);
}
#endif

#if PUBLISHES
/* A home releaser's flight: its publish runs on the home's descriptor and is
 * acknowledged on the same descriptor, inline.  Where the write half's record
 * lies in its EDT's queue, the inline ACK lands the flight and takes the
 * waiter's and the gate's units, the frame's own drop closes the record, and
 * the record's pin and the flight's count are both gone when the call
 * returns. */
static void flight_landed(void) {
  begin("publish flight closed by its ACK", GUID_SIZED, true);
  qedt_begin();
  arts_current_edt = g_qedt;
  arts_db_publish_cut(&g_db->cache, 1u, false, false);
  arts_current_edt = NULL;
  struct arts_edt_queue_entry_s *e =
      atomic_load_explicit(&g_qedt->q->first, memory_order_relaxed);
  if (e == NULL || e->obj != g_db->cache.db_guid ||
      atomic_load_explicit(&e->stage, memory_order_relaxed) !=
          ARTS_EDT_QUEUE_RETIRED ||
      atomic_load_explicit(&e->u.cut.done, memory_order_relaxed) != 1u ||
      e->u.cut.q.held.pin != NULL) {
    fail("the write half's record did not close on its call");
  }
  qedt_end();
  if (atomic_load_explicit(&g_db->cache.pub_flight, memory_order_relaxed) !=
      0u) {
    fail("the flight did not land");
  }
  end(0);
}

static void flight_retired(void) {
  begin("publish ACK on a retired descriptor", GUID_SIZED, false);
  /* A flight in the air, as a write half leaves it before its ACK. */
  atomic_store_explicit(&g_db->cache.pub_flight, 1u, memory_order_relaxed);
  arts_db_axis_take(g_db);
  retire();
  struct arts_db_publish_ack_args_s a = {.db_guid = g_db->cache.db_guid,
                                         .token = arts_db_token(g_db),
                                         .cut = 0u,
                                         .version = 1u};
  arts_handler_db_publish_ack(&a);
  end(0);
}
#endif

static void sweep_rows(void) {
  begin("teardown sweep drops one count per open axis", GUID_SIZED, false);
  acquire(DB_MODE_RO);
  acquire(DB_MODE_RW);
#if PUBLISHES
  atomic_store_explicit(&g_db->cache.pub_flight, 1u, memory_order_relaxed);
  arts_db_axis_take(g_db);
#endif
  /* Both requests carried landings, which their cut answers would have
   * ended. */
  landing_end(
      (struct arts_db_buffer_s *)(uintptr_t)write_request(0)->rdzv.cookie);
  landing_end(
      (struct arts_db_buffer_s *)(uintptr_t)read_request(0)->rdzv.cookie);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(0);
}

/* A covered request the end cut is an open read request like any other: the
 * sweep drops its one count, and the grant that covered it had closed the
 * write axis. */
static void sweep_covered(void) {
  begin("teardown sweep drops a covered request's one count", GUID_SIZED,
        false);
  acquire(DB_MODE_RO);
  grant_covers();
  int served = g_wakes;
  /* The request's answer, which the end cut, would have ended its landing. */
  landing_end(
      (struct arts_db_buffer_s *)(uintptr_t)read_request(0)->rdzv.cookie);
  arts_db_sweep_open_items(g_db, g_db->self_cb);
  end(served);
}

/* ---- a self-send on a retired home descriptor ----
 *
 * The caller holds the home's descriptor, which a destroy retired: a
 * self-send other than a read request reaches arts_db_miss naming the block
 * and its message, after the copy its own count takes (arts_db_on_self) or
 * with none (arts_db_self_live), and neither looks the name up nor runs the
 * body.  The miss cannot return, so each runs in a child.  A read request
 * takes the wire's rule instead: it is answered GONE to this rank's own
 * request, inline. */

#ifdef ARTS_READ_SOURCE_OWNER
/* The home rank's reader opens its request, takes its count and sends it to
 * itself; the home is retired after the send drew its landing and before it
 * looks at the home: GONE answers the request inline, ends that landing, and
 * with the reader parked on it ends the run naming the block.  (The first
 * request a reader opens is sent inside its acquire, which its EDT cannot
 * leave before the send, so no legal destroy precedes it: INV's every
 * self-sent fetch is such a first request.) */
static void reader_opens_on_retired_home(void) {
  g_at_draw = retire;
  acquire(DB_MODE_RO);
}
static void self_read_on_retired_home(void) {
  begin("a read request the home rank sends itself on a retired home, its "
        "reader parked, ends the run naming the block",
        GUID_SIZED, true);
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "data block %lu: a read request found no block, with "
                 "readers parked on it on rank %u",
                 (unsigned long)GUID_SIZED, HOME);
  g_gone_ends_landing = true;
  expect_fatal_line(reader_opens_on_retired_home, line,
                    "a self-sent read request on a retired home did not end "
                    "the run naming the block");
  g_gone_ends_landing = false;
  end(0);
}
#endif

static void miss_grant_request(void) {
  retire();
  arts_send_db_grant_request(&g_db->cache);
}
#if PUBLISHES
static void miss_publish(void) {
  retire();
  arts_send_db_publish(g_db, 1u, 0u, 0u, 0u, 0u, false);
}
#endif
#ifndef ARTS_RETENTION_PURGE
static void miss_grant_invalidate(void) {
  retire();
  (void)arts_send_db_grant_invalidate(g_db, arts_db_holder_word(HOME, 0u), REQ,
                                      NULL, ARTS_GRANT_VERSION_NONE, 0u);
}
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
/* VAL·OWNER: the home sends another rank's read request on to the owner, the
 * home's own rank, and finds the home retired since.  That is a hop that
 * finds no block: it is answered GONE to the requester, naming the block and
 * echoing the request's token and the cookie of the landing it advertised
 * (REQ's, which the home forwards), with no body run, no miss and no copy of
 * the home taken (the redirect borrows its caller's count), and the GONE sent
 * is counted once. */
#define REDIRECT_TOKEN ((uint64_t)0x5e5e00u)
static void redirect_to_retired_home(void) {
  begin("a redirect to the home's own rank on a retired home is answered GONE",
        GUID_SIZED, true);
  int copies = g_copy_live_calls;
  retire();
  /* REQ's read request as the home took it in: its landing and token. */
  const struct arts_db_snapshot_request_args_s req = {
      .requester = REQ,
      .db_guid = GUID_SIZED,
      .rdzv = {.addr = 0x2000u, .key = 2u, .txid = 77u, .cookie = 0x3000u},
      .token = REDIRECT_TOKEN,
  };
  arts_send_db_snapshot_redirect(g_db, HOME, req.requester, &req.rdzv,
                                 req.token);
  const struct arts_msg_gone_packet_s *p =
      (const struct arts_msg_gone_packet_s *)sent_alone(MSG_DB_GONE, REQ);
  if (p == NULL || g_sent[0].len != sizeof(*p) || p->header.rank != HOME ||
      p->db_guid != GUID_SIZED || p->token != req.token ||
      p->cookie != req.rdzv.cookie) {
    fail("the redirect was not answered GONE alone, to the requester, naming "
         "the block and echoing its token and landing");
  }
  if (g_copy_live_calls != copies) {
    fail("the redirect took a copy of the home");
  }
  if (g_n_gone != 1u || g_n_deferred != 0u) {
    fail("the GONE sent was not counted once");
  }
  end(0);
}
#endif

#if WALKS
/* ---- the teardown's walk ----
 *
 * The route table as the walk reads it once every other thread stopped: one
 * slot holding the scenario's descriptor, or none, and nothing parked.  The
 * walk's lines go to stderr, which the run captures. */
static bool g_walking;
static bool g_walk_listed;
static arts_route_item_t g_walk_item;
static void walk_only(const char *what) {
  if (!g_walking) {
    printf("FAIL token_axis_pairing_valinv: %s: %s reached\n", g_scenario,
           what);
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

/* At a quiescent end, the walk finds the rank's read request out on a live
 * descriptor.  With a reader still parked on it that is an acquire that never
 * finished, and the walk reports it.  With nobody parked on it, it is a
 * covered request, whose answer may still have been in flight when the
 * network stopped, and the walk reports nothing: the word does not say that
 * a cover took the readers, so the walk accepts every request out with nobody
 * on it.  Once the destroy's notice deferred its answer to
 * the request (the descriptor retired, so the table no longer holds it), the
 * walk reports that answer as still deferred, information only; once the
 * request's closer sent it, nowhere. */
static void walk_on_covered_request(void) {
  begin("the teardown's walk on a covered request and on the destroy answer "
        "deferred to it",
        GUID_SIZED, false);
  acquire(DB_MODE_RO);
  const char *out = walk_lines(true);
  if (strstr(out, "has a parked read after a quiescent shutdown") == NULL ||
      strstr(out, "QUIESCENCE-DEBUG: 1 violation(s)") == NULL) {
    printf("     the walk: %s", out);
    fail("the walk did not report, once, a request out with its reader "
         "still parked on it");
  }
  cover();
  out = walk_lines(true);
  if (strstr(out, "rests where nothing serves it") != NULL ||
      strstr(out, "has a parked read") != NULL ||
      strstr(out, " violation(s)") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a covered request on a live descriptor");
  }
  install_ref();
  notice_arrives();
  if (!owed_in(read_word())) {
    fail("the notice did not defer its answer to the covered request");
  }
  out = walk_lines(false);
  bool info = strstr(out, "TEARDOWN-INFO: 1 destroy answer(s) still deferred "
                          "to a read request out") != NULL;
  if (!info) {
    printf("     the walk: %s", out);
    fail("the walk did not report the destroy answer deferred to the "
         "covered request");
  }
  read_answer(0, 0u);
  out = walk_lines(false);
  if (strstr(out, "destroy answer") != NULL) {
    printf("     the walk: %s", out);
    fail("the walk reported a destroy answer the request's closer sent");
  }
  end(g_wakes);
}
#endif

static void self_send_misses(const char *name, const char *what, int copies,
                             void (*step)(void)) {
  begin(name, GUID_SIZED, true);
  g_miss_guid = GUID_SIZED;
  g_miss_what = what;
  g_miss_copies = copies;
  g_refused_unread = true;
  expect_fatal(step, "a self-send on a retired descriptor did not end the run "
                     "at its miss");
  g_refused_unread = false;
  end(0);
}

/* A scenario's name is its function's; a function run in several forms runs
 * them all under its one name. */
static int g_argc;
static char **g_argv;
static int g_ran;
static bool wanted(const char *call) {
  size_t n = strcspn(call, "(");
  bool run = g_argc < 2;
  for (int a = 1; a < g_argc; a++) {
    run |= strlen(g_argv[a]) == n && strncmp(g_argv[a], call, n) == 0;
  }
  g_ran += run ? 1 : 0;
  return run;
}
#define RUN(call)                                                              \
  do {                                                                         \
    if (wanted(#call)) {                                                       \
      call;                                                                    \
    }                                                                          \
  } while (0)

/* Every scenario the cell compiles, or only those named. */
int main(int argc, char **argv) {
  g_argc = argc;
  g_argv = argv;
  setvbuf(stdout, NULL, _IONBF, 0);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_init(1u);
#endif
#if !defined(__SANITIZE_ADDRESS__)
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_fault;
  (void)sigaction(SIGSEGV, &sa, NULL);
  (void)sigaction(SIGBUS, &sa, NULL);
#endif
  RUN(read_answered());
#ifdef ARTS_VALIDITY_INV
#ifdef ARTS_DEBUG_INJECTION
  RUN(copy_goes_before_its_load());
#endif
  RUN(dataless_grant_finds_its_bytes());
#endif
  RUN(read_opened_under_write(false));
#ifdef ARTS_VALIDITY_INV
  RUN(read_opened_under_write(true));
#endif
  RUN(read_put_at_holder());
#ifdef ARTS_VALIDITY_VAL
  RUN(covered_reader_hits());
  RUN(recover(true));
  RUN(recover(false));
#endif
  RUN(cover_before_first_wake());
#ifdef ARTS_VALIDITY_VAL
  RUN(cover_meets_parker());
  RUN(cover_misses_arriving_reader(false));
  RUN(cover_misses_arriving_reader(true));
  RUN(answer_opens_before_recover());
#endif
#ifdef ARTS_VALIDITY_INV
  RUN(read_killed_under_write());
  RUN(fetch_closing_under_reader());
  RUN(fetch_rejoined(REJOIN_REPLY));
#ifdef ARTS_READ_SOURCE_HOME
  RUN(fetch_rejoined(REJOIN_RECOVER));
  RUN(fetch_rejoined(REJOIN_NOBODY));
#endif
  RUN(reader_arrives_across_install(false));
  RUN(reader_arrives_across_install(true));
  RUN(cover_meets_fetch_parker());
  RUN(fetch_killed_after_cover(false));
  RUN(fetch_killed_after_cover(true));
#endif
#if OWNER_ROUNDS
  RUN(read_in_unconfirmed_window());
#endif
  RUN(read_reply_without_request(0));
  RUN(read_reply_without_request(1));
  for (int order = 0; order < ORDER_KINDS; order++) {
    RUN(deferred_answer(CLOSE_PACKET, order, false));
    RUN(deferred_answer(CLOSE_LANDED, order, false));
#if OWNER_ROUNDS
    RUN(deferred_answer(CLOSE_SELF, order, false));
#endif
    RUN(deferred_answer(CLOSE_PACKET, order, true));
    RUN(deferred_answer(CLOSE_LANDED, order, true));
  }
#ifdef ARTS_VALIDITY_INV
  RUN(killed_fetch_owed());
  RUN(killed_fetch_in_window());
#else
  RUN(next_window_in_window());
#endif
  RUN(notice_twice());
  RUN(gone_without_request());
  RUN(gone_with_readers(false));
  RUN(gone_with_readers(true));
  RUN(read_retired());
  RUN(read_paired(false));
  RUN(read_paired(true));
  RUN(read_discarded());
  RUN(write_answered(false));
  RUN(write_answered(true));
  RUN(write_retired(0));
  RUN(write_retired(1));
#ifdef ARTS_READ_SOURCE_OWNER
  RUN(confirm_ack_retired());
#endif
#ifdef ARTS_DEBUG_INJECTION
  RUN(write_rearmed());
  RUN(write_claim_given_back());
  RUN(write_claim_serves(THIRD_BEFORE_LOOK));
  RUN(write_claim_serves(THIRD_BEFORE_GIVE_BACK));
#endif
#ifdef ARTS_RETENTION_PURGE
  RUN(write_self_front());
#endif
  RUN(home_wake_drops_last());
  RUN(home_writer_serves_itself());
  RUN(home_teardown_once());
  RUN(home_round_inline());
  RUN(home_round_empty());
  RUN(home_round_late_bit());
  RUN(two_home_rounds());
#if !defined(ARTS_RETENTION_PURGE) && defined(ARTS_READ_SOURCE_HOME)
  RUN(tenure_beside_round(true));
  RUN(tenure_beside_round(false));
#endif
  RUN(notice_at_cache());
#ifdef ARTS_READ_SOURCE_OWNER
  for (int how = 0; how < HOME_KINDS; how++) {
    RUN(home_unit(how));
  }
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
  RUN(next_window_sent_on_retired_home());
#endif
  RUN(refused_far(0));
  RUN(refused_far(1));
  RUN(taken_in_bare(0));
  RUN(taken_in_bare(1));
  RUN(taken_in_bare(2));
#if PUBLISHES
  RUN(home_flight_relaunch_lands());
  RUN(flight_landed());
  RUN(flight_retired());
#endif
#if OWNER_ROUNDS
  RUN(write_half_no_copy());
  RUN(write_half_awaits_round());
  RUN(write_half_last_count_in_ack());
#endif
  RUN(sweep_rows());
  RUN(sweep_covered());
#if WALKS
  RUN(walk_on_covered_request());
#endif
  RUN(self_send_misses("a grant request on a retired descriptor",
                       "MSG_DB_GRANT_REQUEST", 1, miss_grant_request));
#ifdef ARTS_READ_SOURCE_OWNER
  RUN(self_read_on_retired_home());
#endif
#if PUBLISHES
  RUN(self_send_misses("a publish on a retired descriptor", "MSG_DB_PUBLISH", 1,
                       miss_publish));
#endif
#ifndef ARTS_RETENTION_PURGE
  RUN(self_send_misses("a grant invalidate on a retired descriptor",
                       "MSG_DB_GRANT_INVALIDATE", 0, miss_grant_invalidate));
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
  RUN(redirect_to_retired_home());
#endif
  RUN(gone_quiet());
  RUN(gone_no_landing());
#ifdef ARTS_VALIDITY_INV
  RUN(gone_on_killed_fetch());
#endif
  for (int order = 0; order < ORDER_KINDS; order++) {
    RUN(deferred_answer(CLOSE_GONE, order, true));
  }
#ifdef ARTS_READ_SOURCE_OWNER
  RUN(home_unit_gone(false));
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
  RUN(home_unit_gone(true));
#endif
  if (g_ran == 0) {
    g_scenario = argc > 1 ? argv[1] : "setup";
    fail("no such scenario in this cell");
  }
  printf("PASS token_axis_pairing_valinv\n");
  return 0;
}
