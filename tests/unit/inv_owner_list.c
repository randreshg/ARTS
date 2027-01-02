/* SPDX-License-Identifier: Apache-2.0
 *
 * INV under the OWNER read source: the list of readers and the invalidation
 * round belong to the rank that holds the write grant.
 *
 * What the unit holds the cell to.
 *   - The home redirects a read to the rank its holder word names, with the
 *     word's number; the holder sets the reader's bit in its list and only
 *     then loads its writer count: it serves on a non-zero count and returns
 *     the read to the home on zero, echoing the redirect's number.  The home
 *     redirects a returned read at once when its word is no longer (the
 *     returning holder, the echoed number), and otherwise holds it until the
 *     new owner's CONFIRM, whose flip advances the number and whose drain
 *     redirects every held read to the new owner before the CONFIRM_ACK and
 *     the baton's step, the frame's last use of the home.  What the home would
 *     send its own rank it runs inline.
 *   - A ship carries the holder's list with the holder itself, one rank word
 *     per 64 ranks of the run whatever the list holds; the new owner merges
 *     it into its own list after its install and its cover, keeps every bit
 *     it held, and clears its own.  So a reader served by any holder is named
 *     by the list of whichever rank runs the next round, or was returned to
 *     the home.
 *   - A write release sends the home nothing: its entry joins its own rank's
 *     round, which retires every copy the list names; a release that finds
 *     the round held waits for a round that includes it, even when the list
 *     is empty, and the thread that finishes a round takes the unit of every
 *     entry of its batch.  A write half that finds every word of the list
 *     empty, then no round held, with no record of its EDT open, is complete
 *     at its call: no record, no entry, no round.  An ack owed by a
 *     kill-marked fetch goes to the rank that sent the INVALIDATE.
 *   - A redirect that finds no block at a rank that is not the block's home
 *     is answered GONE to the reader; a returned read that reaches the home
 *     after the block's destroy retired it, while the destroy's round is
 *     open, finds the home still in its slot under its window tag and is
 *     answered GONE by the home's engine; and a destroy's answer waits for a
 *     read request that is out as a returned read.
 *
 * Every rank of a scenario is played in this one process, each with its own
 * descriptor of the block: the home's whole one, every other rank's cache-only
 * one in front of an unmapped page.  The wire is stubbed: each message is
 * captured with its sender and its destination and handed, when the scenario
 * says, to the transport's dispatcher as the destination rank, from a copy
 * that is filled and freed once the dispatch returns, so nothing a handler
 * keeps may point into its packet.  A one-sided payload is copied into its
 * landing at the send and its pairing fires after the packet's dispatch, or
 * later or inside it where a scenario orders the two arrivals.  The
 * buffers, the per-EDT queue and the cut records are the runtime's own.  A
 * handler's inside is reached through the list's steps, which the unit routes
 * to itself in every tree, and, for the home's returned-read frame between
 * its first load of the holder word and its push, through that frame's
 * allocation of the held node.
 *
 * Standing oracles, checked in every scenario.  Each descriptor's counts
 * balance: an installed one is deleted exactly when the unit drops its
 * install's count, a retired one by the scenario's end, and nothing touches a
 * descriptor after its deleter ran (the home's is sealed, a cache's unmapped).
 * Every landing and buffer is ended exactly once, every EDT is freed, no
 * message and no pairing is left.  An answer reaches the rank whose
 * descriptor its token names.  When a write release's record closes, or the
 * release opens none, no other rank keeps a valid copy older than the bytes
 * it released; a reader or writer woken after such a release closed finds
 * bytes no older than it.
 *
 * A scenario named on the command line runs alone.
 *
 * PURE test: no arts_rt, no ports, no threads.
 */
#if !defined(ARTS_VALIDITY_INV) || !defined(ARTS_READ_SOURCE_OWNER)
#error "the reader list at the write grant's holder is INV's under OWNER"
#endif

#include "arts/coherence/coherence.h"

/* The list's steps are the scenarios' windows in every tree; a tree without
 * the injection hooks compiles them to nothing, so the header's spelling is
 * replaced before any source names it. */
#undef ARTS_DB_INV_LIST_STEP
enum iol_step_e {
  IOL_REDIRECT_IN,
  IOL_REDIRECT,
  IOL_BOUNCED,
  IOL_HELD,
  IOL_DRAINED,
  IOL_STALE,
  IOL_ROUND_CLAIMED,
  IOL_ROUND_PUSHED,
  IOL_SHIPPED,
  IOL_SERVE,
  IOL_STEPS,
};
static void iol_step(enum iol_step_e step);
#define ARTS_DB_INV_LIST_STEP(db, step) ((void)(db), iol_step(IOL_##step))

/* The queue's decision points report to the unit, and the rank's end never
 * begins here. */
static void iol_queue_step(void *q, int step);
#define ARTS_EDT_QUEUE_STEP(q, step) iol_queue_step((void *)(q), (int)(step))
#define ARTS_EDT_QUEUE_RANK_END() false

#include "coherence/buffer.c"
#include "coherence/coherence.c"
#include "coherence/cut.c"
#include "coherence/destroy.c"
#include "coherence/grant.c"
#include "coherence/grant_move.c"
#include "coherence/grant_owner.c"
#include "coherence/grant_queue.c"
#include "coherence/grant_retain.c"
#include "coherence/grantreq_queue.c"
#include "coherence/handlers.c"
#include "coherence/inv/directory.c"
#include "coherence/inv/engine.c"
#include "coherence/inv/owner.c"
#include "coherence/rank_bitset.c"
#include "coherence/rank_u64_map.c"
#include "coherence/reader_pool.c"
#include "coherence/senders.c"
#include "edt_queue.c"
#include "transport/dispatcher.c"

#define MOVE_STUBS_NO_ARM
#include "move_stubs.h"
#include "utils/shared.c"

#include <malloc.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
#define WALKS 1 /* the teardown's quiescence walk is compiled */
#else
#define WALKS 0
#endif

#define HOME 0u
#define SIZE 64u
/* A block whose name bounds its size: a first touch advertises a landing. */
#define GUID_SIZED arts_db_name_make(HOME, 1u, 0x71u)
/* A block of size zero: no request of it advertises a landing. */
#define GUID_EMPTY arts_db_name_make(HOME, 0u, 0x73u)

unsigned int arts_global_rank_id = HOME;
unsigned int arts_global_rank_count = 4u;
uint64_t arts_guid_table_count;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt = NULL;

#include "arts/system/shutdown.h"
#include "counter_stubs.h"
#include "guard_stub.h"

/* ---- verdicts ---- */

static const char *g_scenario = "setup";
/* In a child forked to see whether a miss ends the run, and inside the
 * delivery that may. */
static bool g_in_child;
static bool g_may_end;
#define RUN_ENDED 42

static _Noreturn void fail(const char *why) {
  printf("FAIL inv_owner_list: %s: %s\n", g_scenario, why);
  fflush(stdout);
  _exit(1);
}

static _Noreturn void failf(const char *fmt, ...) {
  char why[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(why, sizeof(why), fmt, ap);
  va_end(ap);
  fail(why);
}

static void must(bool ok, const char *why) {
  if (!ok) {
    fail(why);
  }
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)rc;
  (void)origin;
  if (g_in_child && g_may_end) {
    fflush(stdout);
    _exit(RUN_ENDED);
  }
  fail("the run ended");
}

#if !defined(__SANITIZE_ADDRESS__)
/* A frame that reads or writes a descriptor after its deleter ran faults
 * here; the report names the scenario (stdout is unbuffered). */
static void on_fault(int sig) {
  static const char head[] = "FAIL inv_owner_list: ";
  static const char tail[] =
      ": a frame faulted (a descriptor touched after its deleter ran)\n";
  (void)sig;
  (void)!write(1, head, sizeof(head) - 1u);
  (void)!write(1, g_scenario, strlen(g_scenario));
  (void)!write(1, tail, sizeof(tail) - 1u);
  _exit(1);
}
#endif

/* Every event the scenarios order: a step, a capture, a wake, a close. */
static uint64_t g_clock;

/* ---- the runtime's allocations ---- */

static long g_live_allocs;
static long g_live_base;
static void *g_last_malloc;
/* A window inside a frame that allocates `g_alloc_seam_size` bytes: the seam
 * runs once, before that allocation returns. */
static void (*g_alloc_seam)(void);
static size_t g_alloc_seam_size;

/* The round's entries a scenario watches: each one's free and the unit taken
 * on its record, as the finisher orders them. */
#define MAXENTRIES 8
static struct {
  void *entry;
  struct arts_edt_queue_s *q;
  uint64_t freed_at;
  uint64_t unit_at;
} g_entry[MAXENTRIES];
static int g_nentries;
static bool g_track_entries;

/* A freed block is filled and kept until the scenario's end, so a frame that
 * reads one after its free follows the fill; AddressSanitizer sees the free
 * itself. */
#define QUARANTINE 512
static void *g_quarantine[QUARANTINE];
static int g_nquarantine;

static void quarantine_flush(void) {
  while (g_nquarantine > 0) {
    free(g_quarantine[--g_nquarantine]);
  }
}

static void *counted(void *p) {
  if (p == NULL) {
    fail("no memory");
  }
  g_live_allocs++;
  g_last_malloc = p;
  return p;
}

void *arts_malloc(size_t n) {
  if (g_alloc_seam != NULL && n == g_alloc_seam_size) {
    void (*seam)(void) = g_alloc_seam;
    g_alloc_seam = NULL;
    seam();
  }
  return counted(malloc(n));
}
void *arts_calloc(size_t n, size_t s) { return counted(calloc(n, s)); }
void *arts_malloc_aligned(size_t n, size_t a) {
  return counted(aligned_alloc(a, (n + a - 1u) / a * a));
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
  if (p == NULL) {
    return;
  }
  g_live_allocs--;
  for (int i = 0; i < g_nentries; i++) {
    if (g_entry[i].entry == p && g_entry[i].freed_at == 0u) {
      g_entry[i].freed_at = ++g_clock;
    }
  }
#if defined(__SANITIZE_ADDRESS__)
  free(p);
#else
  memset(p, 0xA5, malloc_usable_size(p));
  if (g_nquarantine == QUARANTINE) {
    quarantine_flush();
  }
  g_quarantine[g_nquarantine++] = p;
#endif
}

/* The registered pool: every buffer and landing.  A new one reads as never
 * written (its first word 0) and carries its own mark in its second word. */
static long g_bufs_live;
static long g_bufs_made;

void *arts_regpool_alloc_aligned(size_t size, size_t align) {
  size_t n = (size + align - 1u) / align * align;
  char *p = (char *)aligned_alloc(align, n);
  if (p == NULL) {
    fail("no memory");
  }
  memset(p, 0, n);
  g_bufs_live++;
  g_bufs_made++;
  size_t data = offsetof(struct arts_db_buffer_s, data);
  if (size >= data + 2u * sizeof(uint64_t)) {
    uint64_t mark = 0xb0b0000000000000ull + (uint64_t)g_bufs_made;
    memcpy(p + data + sizeof(uint64_t), &mark, sizeof(mark));
  }
  return p;
}
void *arts_regpool_try_alloc_aligned(size_t size, size_t align) {
  return arts_regpool_alloc_aligned(size, align);
}
void arts_regpool_free(void *p) {
  g_bufs_live--;
  free(p);
}

unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return HOME;
}

#ifdef ARTS_DEBUG_INJECTION
/* A window at the next schedule-fuzz point: it runs once. */
static void (*g_fuzz_seam)(void);
void arts_sched_fuzz_point(void) {
  void (*seam)(void) = g_fuzz_seam;
  if (seam != NULL) {
    g_fuzz_seam = NULL;
    seam();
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
    printf("FAIL inv_owner_list: %s: %s reached\n", g_scenario, __func__);     \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
UNREACHED(void arts_db_free(void *ptr))
UNREACHED(bool arts_route_table_install_handle_into(arts_route_item_t *s,
                                                    arts_shared_ptr_t cb,
                                                    arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_install_or_get(
    arts_route_item_t *s, arts_shared_ptr_t cb, arts_guid_t k))
UNREACHED(arts_shared_ptr_t arts_route_table_make_handle(void *o, arts_guid_t k,
                                                         arts_guid_kind_t kind))
UNREACHED(bool arts_edt_admitted(arts_shared_ptr_t h))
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
UNREACHED(void arts_steal_receive(const struct arts_msg_header_s *p))
UNREACHED(struct arts_db_buffer_s *arts_move_landing_draw(
    uint64_t n, struct arts_msg_move_landing_s *out))
#ifdef ARTS_DEBUG_INJECTION
void (*arts_move_step_hook)(unsigned int, arts_guid_t, uint64_t);
#endif
/* What a move's install sends, and the home's answer: the scenario carries
 * both. */
static const struct arts_move_in_s *g_told;
static unsigned int g_answered; /* the rank, plus one */
void arts_move_tell_home(struct arts_move_in_s *in) { g_told = in; }
void arts_move_answer(unsigned int rank, arts_guid_t db_guid, uint64_t in,
                      const struct arts_msg_move_landing_s *credit) {
  (void)db_guid;
  (void)credit;
  if (in == (uint64_t)(uintptr_t)g_told) {
    g_answered = rank + 1u;
  }
}

/* ---- the descriptors: one per rank that holds the block ---- */

#define MAXDESC 8
struct desc {
  unsigned int rank;
  struct arts_db_s *db; /* its address stays an identity after the deleter */
  arts_shared_ptr_t cb;
  bool home;
  size_t map;     /* a home's mapping */
  bool installed; /* its rank's route table holds it */
  int deleted;    /* the deleter's runs */
};
static struct desc g_desc[MAXDESC];
static int g_ndesc;
static arts_guid_t g_guid;
static uint64_t g_size;
static int g_names_given;

static struct desc *desc_of(unsigned int rank) {
  for (int i = 0; i < g_ndesc; i++) {
    if (g_desc[i].rank == rank) {
      return &g_desc[i];
    }
  }
  return NULL;
}

static struct desc *the(unsigned int rank) {
  struct desc *d = desc_of(rank);
  if (d == NULL || d->deleted != 0) {
    failf("rank %u has no descriptor of the block", rank);
  }
  return d;
}

/* The deleter ends the cache, then refuses every later access: a home's
 * mapping is filled and sealed, a cache-only one unmapped. */
static void desc_deleter(void *p) {
  for (int i = 0; i < g_ndesc; i++) {
    struct desc *d = &g_desc[i];
    if (d->db == p && d->deleted == 0) {
      d->deleted++;
      arts_db_cache_destructor(&d->db->cache);
      if (d->home) {
        memset(p, 0xA5, sizeof(struct arts_db_s));
        if (mprotect(p, d->map, PROT_NONE) != 0) {
          fail("a deleted descriptor could not be sealed");
        }
      } else {
        guard_stub_free(p);
      }
      return;
    }
  }
  fail("the deleter ran on an object that is no live descriptor");
}

struct ctx {
  unsigned int rank;
  struct arts_edt_s *edt;
};
/* The calls that follow run on `rank`, in the body or the end of `edt` (NULL:
 * in a handler or an acquire phase). */
static struct ctx enter(unsigned int rank, struct arts_edt_s *edt) {
  struct ctx c = {arts_global_rank_id, arts_current_edt};
  arts_global_rank_id = rank;
  arts_current_edt = edt;
  return c;
}
static void leave(struct ctx c) {
  arts_global_rank_id = c.rank;
  arts_current_edt = c.edt;
}

static struct desc *mk_desc(unsigned int rank, arts_db_init_kind_t kind,
                            unsigned int creator, uint64_t size) {
  if (g_ndesc == MAXDESC || desc_of(rank) != NULL) {
    fail("the scenario makes a rank's descriptor twice, or too many");
  }
  struct desc *d = &g_desc[g_ndesc++];
  memset(d, 0, sizeof(*d));
  d->rank = rank;
  d->home = rank == HOME;
  struct ctx c = enter(rank, NULL);
  if (d->home) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    d->map = (sizeof(struct arts_db_s) + page - 1u) / page * page;
    void *m = mmap(NULL, d->map, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) {
      fail("no memory for the home's descriptor");
    }
    d->db = (struct arts_db_s *)m;
  } else {
    size_t span = (size_t)arts_db_cache_stub_size();
    d->db =
        (struct arts_db_s *)guard_stub_alloc(span, _Alignof(struct arts_db_s));
    GUARD_STUB_CHECK_LAYOUT(span);
    guard_stub_check_outside("bounced", offsetof(struct arts_db_s, bounced),
                             span);
  }
  d->db->db_type = ARTS_DB;
  arts_db_cache_init(&d->db->cache, g_guid, size, kind, creator);
  d->cb = arts_shared_make(d->db, desc_deleter);
  d->db->self_cb = d->cb;
  arts_shared_set_tag(d->cb, (uint64_t)g_guid);
  d->installed = true;
  leave(c);
  return d;
}

/* A rank's first touch of the block installs its cache, size unlearned. */
static struct desc *touch(unsigned int rank) {
  struct desc *d = desc_of(rank);
  if (d == NULL) {
    d = mk_desc(rank, ARTS_DB_INIT_STUB, 0u, 0u);
  }
  return d;
}

/* ---- the route table: each rank's one slot for the block ---- */

/* A lookup hits only the block its slot holds tagged with the name: a
 * destroyed home, which stays in the slot under its window tag until its round
 * ends, is a miss. */
arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t guid) {
  struct desc *d = desc_of(arts_global_rank_id);
  if (guid != g_guid || d == NULL || !d->installed ||
      arts_shared_tag(d->cb) != (uint64_t)guid) {
    return NULL;
  }
  return arts_shared_copy(d->cb);
}
bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t g) {
  return h != NULL && arts_shared_tag(h) == (uint64_t)g;
}
arts_shared_ptr_t arts_route_table_copy_live(arts_shared_ptr_t h,
                                             arts_guid_t g) {
  return arts_route_table_live(h, g) ? arts_shared_copy(h) : NULL;
}
_Noreturn void arts_db_miss(arts_guid_t db_guid, const char *what) {
  (void)db_guid;
  if (g_in_child && g_may_end) {
    fflush(stdout);
    _exit(RUN_ENDED);
  }
  failf("%s found no block and ended the run", what);
}
/* The engine at the block's home, the only rank where a message parks: a read
 * that finds the destroyed home in its slot is answered GONE from the copy,
 * as the window's rule says.  Every other message a scenario sends there
 * would park, which none expects. */
static unsigned int g_window_gone;
void arts_ooo_dispatch_or_defer_guid(arts_guid_t g, ooo_kind_t k, const void *a,
                                     uint32_t n) {
  (void)n;
  struct desc *d = desc_of(arts_global_rank_id);
  if (arts_global_rank_id == HOME && g == g_guid && d != NULL && d->installed &&
      arts_shared_tag(d->cb) == arts_route_window_tag(g_guid) &&
      k == OOO_DB_READ) {
    g_window_gone++;
    arts_db_read_gone((const struct arts_msg_header_s *)a);
    return;
  }
  failf("a message of engine kind %d parked on rank %u", (int)k,
        arts_global_rank_id);
}
/* A miss ends the run on a rank that is not the block's home; at the home it
 * enters the engine. */
arts_shared_ptr_t arts_db_resolve(arts_guid_t guid, const char *what,
                                  ooo_kind_t kind, const void *args,
                                  uint32_t args_size) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(guid);
  if (arts_guid_get_rank(guid) != arts_global_rank_id) {
    if (h == NULL) {
      arts_db_miss(guid, what);
    }
    return h;
  }
  if (h == NULL) {
    arts_ooo_dispatch_or_defer_guid(guid, kind, args, args_size);
  }
  return h;
}
/* The retire of a rank's slot: its tag goes, and with it the install's
 * count. */
bool arts_ooo_retire(arts_guid_t key, arts_shared_ptr_t cb) {
  for (int i = 0; i < g_ndesc; i++) {
    struct desc *d = &g_desc[i];
    if (d->cb == cb && d->deleted == 0) {
      if (!d->installed || key != g_guid) {
        return false;
      }
      d->installed = false;
      arts_shared_set_tag(cb, 0u);
      arts_shared_ptr_t h = cb;
      arts_shared_release(&h);
      return true;
    }
  }
  fail("a retire named no descriptor of the scenario");
}
/* The home's removal from its rank's slot at its round's end, and the
 * teardown's take of an open round's home: the install's count leaves the
 * slot. */
static bool desc_leaves_slot(arts_shared_ptr_t cb, bool drop) {
  for (int i = 0; i < g_ndesc; i++) {
    struct desc *d = &g_desc[i];
    if (d->cb == cb && d->deleted == 0) {
      if (!d->installed) {
        return false;
      }
      d->installed = false;
      if (drop) {
        arts_shared_ptr_t h = cb;
        arts_shared_release(&h);
      }
      return true;
    }
  }
  fail("a removal named no descriptor of the scenario");
}
bool arts_route_table_set_destroyed_if(arts_guid_t key, arts_shared_ptr_t cb) {
  return key == g_guid && desc_leaves_slot(cb, true);
}
bool arts_route_table_sweep_take(arts_shared_ptr_t cb) {
  return desc_leaves_slot(cb, false);
}
void arts_db_name_give(arts_guid_t start) {
  if (start != g_guid) {
    fail("a destroy round gave back another name than its block's");
  }
  g_names_given++;
  g_clock++;
}

/* ---- the rendezvous plane ---- */

static uint64_t g_txid;
#define MAXEXPECT 8
static struct {
  void (*on_data)(void *);
  void *arg;
  unsigned int rank;
} g_expect[MAXEXPECT];
static int g_nexpect;
/* A scenario that fires its pairings itself: the payload's arrival is seen
 * after the packet that names it, and after whatever the scenario puts
 * between them. */
static bool g_hold_pairings;
/* The payloads' arrivals were seen before the packets that name them: a
 * pairing fires inside its packet's handler. */
static bool g_payload_first;

bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *a,
                         uint64_t *k) {
  (void)len;
  *a = (uint64_t)(uintptr_t)p;
  *k = 1u;
  return true;
}
uint64_t arts_net_rdzv_txid_next(void) { return ++g_txid; }
/* The payload lands at once, and its local completion runs. */
void arts_net_put_payload(int rank, uint64_t addr, uint64_t key, uint64_t txid,
                          const void *src, uint64_t len, void (*cb)(void *),
                          void *arg) {
  (void)key;
  if ((unsigned int)rank == arts_global_rank_id || txid == 0u || addr == 0u) {
    fail("a payload was sent to its own rank or to no landing");
  }
  memcpy((void *)(uintptr_t)addr, src, (size_t)len);
  cb(arg);
}
void arts_net_rdzv_expect(uint64_t txid, uint64_t len, void (*on_data)(void *),
                          void (*on_discard)(void *), void *arg) {
  (void)len;
  (void)on_discard;
  if (txid == 0u || g_nexpect == MAXEXPECT) {
    fail("a pairing for no payload, or too many");
  }
  if (g_payload_first) {
    g_clock++;
    on_data(arg);
    return;
  }
  g_expect[g_nexpect].on_data = on_data;
  g_expect[g_nexpect].arg = arg;
  g_expect[g_nexpect].rank = arts_global_rank_id;
  g_nexpect++;
}
static void fire_pairings(void) {
  while (g_nexpect > 0) {
    void (*on_data)(void *) = g_expect[0].on_data;
    void *arg = g_expect[0].arg;
    unsigned int rank = g_expect[0].rank;
    g_nexpect--;
    memmove(&g_expect[0], &g_expect[1],
            (size_t)g_nexpect * sizeof(g_expect[0]));
    struct ctx c = enter(rank, NULL);
    g_clock++;
    on_data(arg);
    leave(c);
  }
}

/* ---- the wire ---- */

#define MAXMSG 160
struct msg {
  unsigned int from, to, type, len;
  bool delivered;
  uint64_t at;         /* the clock at its capture */
  uint64_t baton;      /* the home's baton at its capture */
  unsigned int holder; /* the home's holder word at its capture */
  char *buf;
};
static struct msg g_msg[MAXMSG];
static int g_nmsg;
/* A scenario's stand-in for other threads running while a message leaves:
 * called once, when a message of the armed type is captured. */
static void (*g_on_send)(void);
static unsigned int g_on_send_type;

static void capture(int to, const char *hdr, unsigned int hlen,
                    const char *trailer, uint64_t tlen) {
  if (g_nmsg == MAXMSG) {
    fail("too many messages");
  }
  if ((unsigned int)to == arts_global_rank_id) {
    fail("a message for the sender's own rank left on the wire");
  }
  struct msg *m = &g_msg[g_nmsg];
  m->from = arts_global_rank_id;
  m->to = (unsigned int)to;
  m->len = hlen + (unsigned int)tlen;
  m->buf = (char *)malloc(m->len);
  memcpy(m->buf, hdr, hlen);
  if (tlen != 0u) {
    memcpy(m->buf + hlen, trailer, (size_t)tlen);
  }
  const struct arts_msg_header_s *h = (const struct arts_msg_header_s *)m->buf;
  m->type = h->message_type;
  if (h->size != m->len || h->rank != m->from) {
    fail("a packet's header does not name its size and its sender");
  }
  m->delivered = false;
  m->at = ++g_clock;
  struct desc *home = desc_of(HOME);
  m->baton = 0u;
  m->holder = 0u;
  if (home != NULL && home->deleted == 0) {
    m->baton =
        atomic_load_explicit(&home->db->grant_baton, memory_order_relaxed);
    m->holder =
        atomic_load_explicit(&home->db->rw_holder, memory_order_relaxed);
  }
  g_nmsg++;
  void (*h_send)(void) = g_on_send;
  if (h_send != NULL && m->type == g_on_send_type) {
    g_on_send = NULL;
    h_send();
  }
}

void arts_transport_send_async(int rank, char *message, unsigned int length) {
  capture(rank, message, length, NULL, 0u);
}
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_payload)(void *)) {
  capture(rank, message, length, payload + offset, size);
  if (free_payload != NULL) {
    free_payload(payload);
  }
}

/* The first message not yet delivered of `type` from `from` to `to` (-1: any
 * rank), or -1. */
static int find(unsigned int type, int from, int to) {
  for (int i = 0; i < g_nmsg; i++) {
    const struct msg *m = &g_msg[i];
    if (!m->delivered && m->type == type &&
        (from < 0 || (int)m->from == from) && (to < 0 || (int)m->to == to)) {
      return i;
    }
  }
  return -1;
}
static int need(unsigned int type, int from, int to) {
  int i = find(type, from, to);
  if (i < 0) {
    failf("an expected message (type %u, from %d, to %d) did not leave", type,
          from, to);
  }
  return i;
}
/* Every message of `type` captured so far, delivered or not. */
static int count_all(unsigned int type) {
  int n = 0;
  for (int i = 0; i < g_nmsg; i++) {
    n += g_msg[i].type == type;
  }
  return n;
}
static int pending(void) {
  int n = 0;
  for (int i = 0; i < g_nmsg; i++) {
    n += !g_msg[i].delivered;
  }
  return n;
}

/* An answer acts on the descriptor its token names, which is its receiving
 * rank's. */
static void answer_token(const struct msg *m, uint64_t token) {
  struct desc *d = desc_of(m->to);
  if (d == NULL || d->deleted != 0 || token != (uint64_t)(uintptr_t)d->db) {
    failf("an answer (type %u) reached rank %u, whose descriptor its token "
          "does not name",
          m->type, m->to);
  }
}

static void deliver(int i) {
  struct msg *m = &g_msg[i];
  if (i < 0 || i >= g_nmsg || m->delivered) {
    fail("the scenario delivers a message twice, or none");
  }
  m->delivered = true;
  switch (m->type) {
  case MSG_DB_INV_DELIVER:
    answer_token(m,
                 ((const struct arts_msg_inv_deliver_packet_s *)m->buf)->token);
    break;
  case MSG_DB_GONE:
    answer_token(m, ((const struct arts_msg_gone_packet_s *)m->buf)->token);
    break;
  case MSG_DB_INV_INVALIDATE_ACK:
    answer_token(m,
                 ((const struct arts_msg_inv_invalidate_ack_packet_s *)m->buf)
                     ->round_token);
    break;
  case MSG_DB_GRANT_RESPONSE:
    answer_token(
        m, ((const struct arts_msg_grant_response_packet_s *)m->buf)->token);
    break;
  case MSG_DB_GRANT_CONFIRM:
    answer_token(
        m,
        ((const struct arts_msg_grant_confirm_packet_s *)m->buf)->home_token);
    break;
  case MSG_DB_GRANT_CONFIRM_ACK:
    answer_token(
        m, ((const struct arts_msg_grant_confirm_ack_packet_s *)m->buf)->token);
    break;
  case MSG_DB_CACHE_DESTROY_ACK:
    answer_token(m, ((const struct arts_msg_cache_destroy_ack_packet_s *)m->buf)
                        ->home_token);
    break;
  default:
    break;
  }
  char *copy = (char *)malloc(m->len);
  memcpy(copy, m->buf, m->len);
  struct ctx c = enter(m->to, NULL);
  g_clock++;
  arts_transport_dispatch_packet((struct arts_msg_header_s *)copy);
  memset(copy, 0xA5, m->len);
  free(copy);
  if (!g_hold_pairings) {
    fire_pairings();
  }
  leave(c);
}

static void pass(unsigned int type, int from, int to) {
  deliver(need(type, from, to));
}

/* Every message in flight, and every one its handlers send, in the order
 * they left. */
static void quiesce(void) {
  for (int bound = 0; bound < 4 * MAXMSG; bound++) {
    int next = -1;
    for (int i = 0; i < g_nmsg && next < 0; i++) {
      if (!g_msg[i].delivered) {
        next = i;
      }
    }
    if (next < 0) {
      return;
    }
    deliver(next);
  }
  fail("the messages never settle");
}

/* ---- the list's steps and the queue's ---- */

static int g_steps[IOL_STEPS];
static void (*g_step_hook[IOL_STEPS])(void);

/* The entry the write half that just claimed or pushed allocated: its frame's
 * last allocation. */
static void track_entry(void) {
  struct arts_db_inv_entry_s *e = (struct arts_db_inv_entry_s *)g_last_malloc;
  if (g_nentries == MAXENTRIES || e == NULL || e->cut == NULL ||
      e->cut->site != ARTS_CUT_INV_ROUND) {
    fail("the unit lost track of a round's entry");
  }
  g_entry[g_nentries].entry = e;
  g_entry[g_nentries].q = entry_of(e->cut)->q;
  g_entry[g_nentries].freed_at = 0u;
  g_entry[g_nentries].unit_at = 0u;
  g_nentries++;
}

static void iol_step(enum iol_step_e step) {
  g_clock++;
  g_steps[step]++;
  if (g_track_entries &&
      (step == IOL_ROUND_CLAIMED || step == IOL_ROUND_PUSHED)) {
    track_entry();
  }
  void (*h)(void) = g_step_hook[step];
  if (h != NULL) {
    g_step_hook[step] = NULL;
    h();
  }
}

static void iol_queue_step(void *q, int step) {
  if (step != ARTS_EDT_QUEUE_STEP_C1_UNIT) {
    return;
  }
  for (int i = 0; i < g_nentries; i++) {
    if (g_entry[i].q == q && g_entry[i].unit_at == 0u) {
      g_entry[i].unit_at = ++g_clock;
      return;
    }
  }
}

/* ---- the EDT side ---- */

struct fedt {
  struct arts_edt_s edt; /* FIRST */
  arts_edt_dep_t depv[1];
  struct arts_dep_acq_s acq[1];
  unsigned int rank;
  arts_db_access_mode_t mode;
  int wakes;
  uint64_t floor;     /* the newest release closed when its acquire began */
  uint64_t value;     /* what its body wrote */
  uint64_t closed_at; /* when what it parked behind its release ran; 0: not */
  bool released;
  bool freed;
};
#define MAXEDT 32
static struct fedt *g_edt[MAXEDT];
static int g_nedt;
/* The bytes of the newest write a body made, and of the newest release whose
 * record closed. */
static uint64_t g_value;
static uint64_t g_closed;

static void fedt_deleter(void *p) {
  struct fedt *f = (struct fedt *)p;
  if (f->freed) {
    fail("an EDT was freed twice");
  }
  f->freed = true;
  arts_edt_queue_free(f->edt.q);
}

static struct fedt *edt_new(unsigned int rank, arts_db_access_mode_t mode) {
  if (g_nedt == MAXEDT) {
    fail("too many EDTs");
  }
  struct fedt *f = (struct fedt *)calloc(1, sizeof(*f));
  f->edt.guid = 0xed0u + ((arts_guid_t)g_nedt << 4);
  f->edt.depc = 1u;
  f->edt.dep_acq = f->acq;
  f->edt.edt_type = ARTS_EDT_CPU;
  /* Its install's count and its runnable phase's. */
  f->edt.self_cb = arts_shared_make(f, fedt_deleter);
  (void)arts_shared_copy(f->edt.self_cb);
  f->depv[0].guid = g_guid;
  f->depv[0].mode = mode;
  f->rank = rank;
  f->mode = mode;
  f->floor = g_closed;
  g_edt[g_nedt++] = f;
  return f;
}

/* The first word of the bytes a slot points at. */
static uint64_t word_at(const void *ptr) {
  uint64_t w;
  memcpy(&w, ptr, sizeof(w));
  return w;
}
static uint64_t read_word(const struct fedt *f) {
  if (f->acq[0].ptr == NULL) {
    fail("an EDT of a block with bytes was handed no pointer");
  }
  return word_at(f->acq[0].ptr);
}

void *arts_get_depv(void *edt_ptr) { return ((struct fedt *)edt_ptr)->depv; }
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

/* A slot resolved: its EDT may run.  What it then reads is no older than the
 * newest release that had closed when its acquire began. */
static void woke(struct fedt *f) {
  f->wakes++;
  g_clock++;
  if (g_size != 0u && read_word(f) < f->floor) {
    failf("an EDT on rank %u, acquired after the release of %llu closed, was "
          "handed bytes at %llu",
          f->rank, (unsigned long long)f->floor,
          (unsigned long long)read_word(f));
  }
}
void arts_db_acquire_account(struct arts_edt_s *edt) {
  woke((struct fedt *)edt);
}
void arts_db_acquire_resolved(struct arts_edt_s *edt, unsigned int slot) {
  (void)slot;
  woke((struct fedt *)edt);
}
#ifndef NDEBUG
void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot) {
  (void)slot;
  if (((struct fedt *)edt)->wakes != 0) {
    fail("a slot was resolved twice");
  }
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

/* An EDT on `rank` whose one dependence is the block in `mode`: its slot
 * fires through the arm's acquire body, under a pin of its own. */
static struct fedt *acquire(unsigned int rank, arts_db_access_mode_t mode) {
  struct desc *d = touch(rank);
  struct fedt *f = edt_new(rank, mode);
  f->acq[0].pin = arts_shared_copy(d->cb);
  struct arts_db_acquire_args_s a = {
      .edt = &f->edt, .db_guid = g_guid, .slot = 0u};
  struct ctx c = enter(rank, NULL);
  arts_handler_db_acquire(d->db, &a);
  leave(c);
  return f;
}
static struct fedt *reader(unsigned int rank) {
  return acquire(rank, DB_MODE_RO);
}
static struct fedt *writer(unsigned int rank) {
  return acquire(rank, DB_MODE_RW);
}

/* A writer's body writes the block's first word. */
static void wrote(struct fedt *f) {
  if (f->mode != DB_MODE_RW || f->wakes != 1 || f->released) {
    fail("the scenario writes through an EDT that holds no write turn");
  }
  f->value = ++g_value;
  if (g_size != 0u) {
    memcpy(f->acq[0].ptr, &f->value, sizeof(f->value));
  }
}

/* When a write release's record closes, no other rank keeps a valid copy
 * older than what it released. */
static void no_stale_copy(const struct fedt *f) {
  if (g_size == 0u) {
    return;
  }
  for (int i = 0; i < g_ndesc; i++) {
    struct desc *d = &g_desc[i];
    if (d->rank == f->rank || d->deleted != 0) {
      continue;
    }
    uint64_t cs =
        atomic_load_explicit(&d->db->cache.cache_state, memory_order_relaxed);
    if (INV_CACHE_RO(cs) != INV_RO_VALID) {
      continue;
    }
    arts_shared_ptr_t h = arts_shared_slot_load(&d->db->cache.buffer);
    struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
    if (b == NULL) {
      failf("rank %u's copy is valid and has no bytes", d->rank);
    }
    uint64_t w = word_at(b->data);
    arts_shared_release(&h);
    if (w < f->value) {
      failf("rank %u keeps a valid copy at %llu, older than rank %u's release "
            "of %llu, whose record closed",
            d->rank, (unsigned long long)w, f->rank,
            (unsigned long long)f->value);
    }
  }
}

/* What a writer issues right after its release: a synchronizing operation,
 * which runs once the release's record closed, or at the call when the
 * release opened none. */
struct closed_args {
  struct fedt *f;
};
static void op_closed(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct fedt *f = ((struct closed_args *)args)->f;
  if (f->closed_at != 0u) {
    fail("an operation parked behind a release ran twice");
  }
  f->closed_at = ++g_clock;
  if (f->value > g_closed) {
    g_closed = f->value;
  }
  no_stale_copy(f);
}

/* The slot's hold on the buffer it points into and its pin, dropped after
 * the release returned. */
static void drop_slot(struct fedt *f) {
  if (f->acq[0].ptr != NULL) {
    struct arts_db_buffer_s *b =
        (struct arts_db_buffer_s *)((char *)f->acq[0].ptr -
                                    offsetof(struct arts_db_buffer_s, data));
    arts_shared_ptr_t h = b->cb;
    arts_shared_release(&h);
    f->acq[0].ptr = NULL;
  }
  arts_shared_release(&f->acq[0].pin);
}

/* An EDT's end: the release of its dependence, for a writer the operation it
 * issues after it, its END claim, and its install's count. */
static void done(struct fedt *f) {
  if (f->wakes != 1 || f->released) {
    fail("the scenario ends an EDT that never ran, or twice");
  }
  struct desc *d = the(f->rank);
  struct ctx c = enter(f->rank, &f->edt);
  if (f->mode == DB_MODE_RW) {
    arts_db_release_rw(&d->db->cache, f->acq[0].ptr);
    drop_slot(f);
    struct closed_args a = {f};
    if (arts_edt_queue_at_call(f->edt.q, ARTS_EDT_QUEUE_SYNC_OP, NULL_GUID)) {
      op_closed(NULL, &a);
    } else {
      arts_edt_queue_append(f->edt.q, NULL_GUID, op_closed, &a, sizeof(a));
    }
  } else {
    arts_db_release_ro(&d->db->cache);
    drop_slot(f);
  }
  f->released = true;
  if (arts_edt_queue_end(f->edt.q)) {
    arts_shared_ptr_t r = f->edt.self_cb;
    arts_shared_release(&r);
  }
  leave(c);
  arts_shared_ptr_t h = f->edt.self_cb;
  arts_shared_release(&h);
}

/* ---- the block ---- */

/* The hold a create took, as the creating EDT's. */
static struct fedt *g_hold;

/* A block `creator` made with a hold: the home names it as the holder, at
 * number 0, and the creator holds the write grant with its create's hold
 * under it and, for a block with bytes, its own buffer. */
static void block(unsigned int creator) {
  struct desc *d;
  if (creator == HOME) {
    d = mk_desc(HOME, ARTS_DB_INIT_CREATOR_HOME, HOME, g_size);
  } else {
    (void)mk_desc(HOME, ARTS_DB_INIT_HOME_RECV, creator, g_size);
    d = mk_desc(creator, ARTS_DB_INIT_CREATOR_REMOTE, creator, g_size);
  }
  struct ctx c = enter(creator, NULL);
  if (g_size != 0u) {
    (void)arts_db_buf_install(&d->db->cache, 1u, NULL, g_size);
  }
  g_hold = edt_new(creator, DB_MODE_RW);
  g_hold->acq[0].pin = arts_shared_copy(d->cb);
  g_hold->acq[0].ptr = arts_db_acquire_local(&d->db->cache);
  g_hold->wakes = 1;
  leave(c);
}

/* The creator writes the block and releases its create's hold: it then holds
 * the write grant with no writer. */
static void creator_releases(void) {
  wrote(g_hold);
  done(g_hold);
  if (g_hold->closed_at == 0u) {
    fail("a release that retired no copy left its record open");
  }
}

/* ---- what the scenarios read ---- */

static uint64_t bit(unsigned int rank) { return (uint64_t)1 << (rank % 64u); }

static uint64_t served_word(unsigned int rank, unsigned int w) {
  struct desc *d = the(rank);
  if (w >= d->db->cache.served.nwords) {
    fail("the scenario reads a word a list does not have");
  }
  return atomic_load_explicit(&d->db->cache.served.words[w],
                              memory_order_relaxed);
}
static bool served_has(unsigned int rank, unsigned int r) {
  return (served_word(rank, r / 64u) & bit(r)) != 0u;
}
/* The holder word is [number:15 | rank:16]. */
static unsigned int hw(unsigned int rank, unsigned int number) {
  return (number << 16) | rank;
}
static unsigned int holder_word(void) {
  return atomic_load_explicit(&the(HOME)->db->rw_holder, memory_order_relaxed);
}
static uint64_t baton(void) {
  return atomic_load_explicit(&the(HOME)->db->grant_baton,
                              memory_order_relaxed);
}
/* The reads the home holds, and the rank that asked the newest of them. */
static int held_count(void) {
  int n = 0;
  for (arts_lf_link_t *l = atomic_load_explicit(&the(HOME)->db->bounced.head,
                                                memory_order_relaxed);
       l != NULL; l = atomic_load_explicit(&l->next, memory_order_relaxed)) {
    n++;
  }
  return n;
}
static unsigned int held_requester(void) {
  arts_lf_link_t *l =
      atomic_load_explicit(&the(HOME)->db->bounced.head, memory_order_relaxed);
  if (l == NULL) {
    fail("the home holds no read");
  }
  return ((struct arts_db_inv_bounced_s *)l)->requester;
}
static uint64_t reader_word(unsigned int rank) {
  return atomic_load_explicit(&the(rank)->db->cache.cache_state,
                              memory_order_relaxed);
}
static unsigned int count_of(unsigned int rank) {
  return atomic_load_explicit(&the(rank)->db->cache.writer_count,
                              memory_order_relaxed);
}
static uintptr_t round_word(unsigned int rank) {
  return atomic_load_explicit(&the(rank)->db->cache.round.round_queue,
                              memory_order_relaxed);
}
static uint32_t acks_out(unsigned int rank) {
  return atomic_load_explicit(&the(rank)->db->cache.round.round_acks,
                              memory_order_relaxed);
}

/* The version of the buffer a rank's cache holds. */
static uint64_t version_of(unsigned int rank) {
  arts_shared_ptr_t h = arts_shared_slot_load(&the(rank)->db->cache.buffer);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (b == NULL) {
    failf("rank %u's cache holds no buffer", rank);
  }
  uint64_t v = atomic_load_explicit(&b->version, memory_order_relaxed);
  arts_shared_release(&h);
  return v;
}
/* Whether a rank's cache holds the same bytes as `ptr` points at. */
static bool same_bytes(unsigned int rank, const void *ptr) {
  arts_shared_ptr_t h = arts_shared_slot_load(&the(rank)->db->cache.buffer);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  bool same =
      b != NULL && ptr != NULL && memcmp(b->data, ptr, (size_t)g_size) == 0;
  arts_shared_release(&h);
  return same;
}

/* Whether a rank's cache holds a buffer at all. */
static bool holds_buffer(unsigned int rank) {
  arts_shared_ptr_t h = arts_shared_slot_load(&the(rank)->db->cache.buffer);
  bool holds = arts_shared_get(h) != NULL;
  arts_shared_release(&h);
  return holds;
}

#define RESP(i) ((const struct arts_msg_grant_response_packet_s *)g_msg[i].buf)
#define REDIR(i) ((const struct arts_msg_inv_redirect_packet_s *)g_msg[i].buf)
#define REQ(i) ((const struct arts_msg_inv_request_packet_s *)g_msg[i].buf)

/* A ship's trailer: one rank word per 64 ranks of the run, and nothing after
 * them. */
static uint64_t trailer_word(int i, unsigned int w) {
  const struct arts_msg_grant_response_packet_s *r = RESP(i);
  unsigned int words = (arts_global_rank_count + 63u) / 64u;
  if (r->trailer_count != words ||
      g_msg[i].len != sizeof(*r) + (size_t)words * sizeof(uint64_t)) {
    fail("a ship's trailer is not one rank word per 64 ranks of the run");
  }
  uint64_t v;
  memcpy(&v, g_msg[i].buf + sizeof(*r) + (size_t)w * sizeof(uint64_t),
         sizeof(v));
  return v;
}

/* The bounce flag is bit 0 of a request's flags, and bits 15..1 echo the
 * redirect's number. */
static bool is_bounce(int i, unsigned int requester, unsigned int number) {
  const struct arts_msg_inv_request_packet_s *q = REQ(i);
  return q->flags == (uint16_t)(1u | (number << 1)) &&
         q->requester == requester && q->mode == (uint16_t)DB_MODE_RO;
}

/* ---- the teardown's walk ----
 *
 * A rank's route table as the walk reads it once every other thread stopped:
 * one slot, holding that rank's descriptor of the block, and nothing parked.
 * The walk's lines go to stderr, which the run captures. */
static bool g_walking;
static arts_route_item_t g_walk_item;
/* The entries of EDTs' queues an earlier scenario's cut shutdown left
 * linked. */
static uint64_t g_entries_base;

static void walk_only(const char *what) {
  if (!g_walking) {
    failf("%s reached outside the teardown's walk", what);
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
  return i->index++ == 0u ? &g_walk_item : NULL;
}
unsigned int arts_route_table_parked_count(arts_route_table_t *t) {
  (void)t;
  walk_only(__func__);
  return 0u;
}

#if WALKS
/* The walk on `rank` after a shutdown that left `queued` runnable EDTs in the
 * deques, with the entries of EDTs' queues still linked as the teardown
 * counts them; what it printed. */
static char g_walk_out[16384];
static const char *walk(unsigned int rank, unsigned int queued) {
  struct desc *d = the(rank);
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
  atomic_store_explicit(&g_walk_item.key, g_guid, memory_order_relaxed);
  arts_shared_slot_store(&g_walk_item.value, arts_shared_copy(d->cb));
  struct ctx c = enter(rank, NULL);
  g_walking = true;
  arts_db_debug_quiescence_check(
      NULL, queued,
      (unsigned int)(arts_edt_queue_entries_live() - g_entries_base), 0u);
  g_walking = false;
  leave(c);
  arts_shared_slot_store(&g_walk_item.value, NULL);
  arts_node_info.route_table = prev_tables;
  arts_guid_table_count = prev_count;
  fflush(stderr);
  (void)dup2(saved, STDERR_FILENO);
  (void)close(saved);
  size_t n = 0;
  ssize_t got;
  while (n < sizeof(g_walk_out) - 1u &&
         (got = read(fds[0], g_walk_out + n, sizeof(g_walk_out) - 1u - n)) >
             0) {
    n += (size_t)got;
  }
  g_walk_out[n] = '\0';
  (void)close(fds[0]);
  return g_walk_out;
}
#endif

/* The returned read of `requester` in flight to the home. */
static int bounce_of(unsigned int requester) {
  for (int i = 0; i < g_nmsg; i++) {
    if (!g_msg[i].delivered && g_msg[i].type == MSG_DB_INV_REQUEST &&
        g_msg[i].to == HOME && (REQ(i)->flags & 1u) != 0u &&
        REQ(i)->requester == requester) {
      return i;
    }
  }
  failf("no returned read of rank %u is in flight to the home", requester);
}

/* ---- a scenario's frame ---- */

static void begin(const char *name, unsigned int nranks, arts_guid_t guid,
                  uint64_t size) {
  g_scenario = name;
  arts_global_rank_id = HOME;
  arts_global_rank_count = nranks;
  arts_current_edt = NULL;
  g_guid = guid;
  g_size = size;
  if (size != 0u && arts_db_size_bound(guid) < size) {
    fail("the block's name does not bound its size");
  }
  g_ndesc = 0;
  g_nedt = 0;
  g_nmsg = 0;
  g_nexpect = 0;
  g_hold_pairings = false;
  g_payload_first = false;
  g_names_given = 0;
  g_value = 0u;
  g_closed = 0u;
  g_hold = NULL;
  g_on_send = NULL;
  g_alloc_seam = NULL;
  g_nentries = 0;
  g_track_entries = false;
  memset(g_steps, 0, sizeof(g_steps));
  memset(g_step_hook, 0, sizeof(g_step_hook));
  g_live_base = g_live_allocs;
  g_bufs_made = 0;
#if WALKS
  g_entries_base = arts_edt_queue_entries_live();
#endif
}

/* The standing oracles at a scenario's end, or at the end of one of its
 * parts. */
static void settle(void) {
  if (pending() != 0) {
    fail("a message was left undelivered");
  }
  if (g_nexpect != 0) {
    fail("a pairing was left unfired");
  }
  for (int s = 0; s < IOL_STEPS; s++) {
    if (g_step_hook[s] != NULL) {
      fail("a window the scenario armed never opened");
    }
  }
  if (g_on_send != NULL || g_alloc_seam != NULL) {
    fail("a window the scenario armed never opened");
  }
  for (int i = 0; i < g_nedt; i++) {
    if (!g_edt[i]->released) {
      fail("the scenario left an EDT holding the block, or parked");
    }
    if (!g_edt[i]->freed) {
      fail("an EDT kept a count after its end: a record of it never closed");
    }
  }
  for (int i = 0; i < g_ndesc; i++) {
    struct desc *d = &g_desc[i];
    if (d->installed) {
      if (d->deleted != 0) {
        failf("a count of rank %u's descriptor was dropped that was never "
              "taken",
              d->rank);
      }
      arts_shared_ptr_t h = d->cb;
      arts_shared_release(&h);
    }
    if (d->deleted != 1) {
      failf("a count was left on rank %u's descriptor", d->rank);
    }
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_prune();
#endif
  if (g_bufs_live != 0) {
    fail("a buffer or a landing was not ended exactly once");
  }
#ifdef ARTS_DEBUG_LANDING_BALANCE
  if (arts_db_landings_outstanding() != 0) {
    fail("a landing a request drew was not ended exactly once");
  }
#endif
  if (g_live_allocs != g_live_base) {
    failf("the runtime left %ld allocation(s)", g_live_allocs - g_live_base);
  }
  for (int i = 0; i < g_nmsg; i++) {
    free(g_msg[i].buf);
  }
  for (int i = 0; i < g_nedt; i++) {
    free(g_edt[i]);
  }
  for (int i = 0; i < g_ndesc; i++) {
    if (g_desc[i].home) {
      (void)munmap(g_desc[i].db, g_desc[i].map);
    }
  }
  quarantine_flush();
}

static void finish(void) {
  settle();
  printf("ok   %s\n", g_scenario);
}

/* ---- the scenarios' common moves ---- */

/* A reader on `rank` whose fetch reaches the home, which redirects it: the
 * redirect, not yet delivered. */
static int redirected(struct fedt **r, unsigned int rank, unsigned int holder) {
  *r = reader(rank);
  if (rank != HOME) {
    pass(MSG_DB_INV_REQUEST, (int)rank, HOME);
  }
  for (int i = 0; i < g_nmsg; i++) {
    if (!g_msg[i].delivered && g_msg[i].type == MSG_DB_INV_REDIRECT &&
        g_msg[i].from == HOME && g_msg[i].to == holder &&
        REDIR(i)->requester == rank) {
      return i;
    }
  }
  failf("the home did not redirect rank %u's read to rank %u", rank, holder);
}

/* A writer on `rank` whose request reaches the home, which revokes `holder`:
 * the GRANT_INVALIDATE is in flight unless the holder is the home. */
static struct fedt *asks(unsigned int rank) {
  struct fedt *w = writer(rank);
  if (w->wakes != 0) {
    fail("a writer of a rank that holds no grant took a turn");
  }
  if (rank != HOME) {
    pass(MSG_DB_GRANT_REQUEST, (int)rank, HOME);
  }
  return w;
}

/* The new owner's install of the ship in flight to it, and the home's
 * CONFIRM and its acknowledgement, each when `upto` allows. */
enum { TO_INSTALL, TO_CONFIRM, TO_ACK };
static void migrate(unsigned int from, unsigned int to, int upto) {
  pass(MSG_DB_GRANT_RESPONSE, (int)from, (int)to);
  if (upto == TO_INSTALL || to == HOME) {
    return;
  }
  pass(MSG_DB_GRANT_CONFIRM, (int)to, HOME);
  if (upto == TO_CONFIRM) {
    return;
  }
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)to);
}

/* A writer's whole turn: its body's write, its release, and every message
 * until its record closed. */
static void turn(struct fedt *w) {
  if (w->wakes != 1) {
    fail("a writer the grant should have woken did not wake once");
  }
  wrote(w);
  done(w);
}

/* ===== a read that crosses a migration ================================= */

static unsigned int g_at;
static void ship_now(void) { pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)g_at); }

/* The reader's bit is set at the holder, the holder ships, and only then the
 * holder loads its count: the bit rides the trailer, the load reads zero and
 * the read goes back to the home, which holds it for the CONFIRM and then
 * redirects it to the new owner. */
static void crossing_read(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("crossing_read", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = reader(R);
  int rq = need(MSG_DB_INV_REQUEST, (int)R, HOME);
  uint64_t token = REQ(rq)->token, cookie = REQ(rq)->rdzv.cookie;
  deliver(rq);
  int rd = find(MSG_DB_INV_REDIRECT, HOME, -1);
  must(rd >= 0 && g_msg[rd].to == X && REDIR(rd)->requester == R &&
           REDIR(rd)->number == 0u && REDIR(rd)->token == token &&
           REDIR(rd)->rdzv.cookie == cookie && pending() == 1,
       "the home did not redirect the read to the holder its word names, "
       "with the word's number");
  struct fedt *w = asks(N);
  must(find(MSG_DB_GRANT_INVALIDATE, HOME, (int)X) >= 0,
       "the home did not revoke the holder for the writer");
  g_at = X;
  g_step_hook[IOL_REDIRECT] = ship_now;
  deliver(rd);
  must(g_steps[IOL_SHIPPED] == 1 && g_step_hook[IOL_REDIRECT] == NULL,
       "the holder did not ship between the reader's bit and its load");
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)X, (int)N);
  must((trailer_word(gr, 0u) & bit(R)) != 0u,
       "the reader's bit, set before the ship's exchange, is not in the "
       "trailer");
  must(trailer_word(gr, 0u) == (bit(R) | bit(X)),
       "the trailer is not the holder's list with the holder itself");
  must(served_word(X, 0u) == 0u, "the ship left a bit in the holder's list");
  must(count_all(MSG_DB_INV_DELIVER) == 0,
       "the holder's load read zero after its ship and the read was served, "
       "not returned to the home");
  int bn = find(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(bn >= 0 && is_bounce(bn, R, 0u) && REQ(bn)->token == token &&
           REQ(bn)->rdzv.cookie == cookie && g_steps[IOL_BOUNCED] == 1,
       "the holder did not return the read to the home echoing its "
       "redirect's number");
  int before = g_nmsg;
  deliver(bn);
  must(g_steps[IOL_HELD] == 1 && g_steps[IOL_STALE] == 0 &&
           g_steps[IOL_DRAINED] == 0 && held_count() == 1 &&
           held_requester() == R && g_nmsg == before,
       "the home did not hold a read returned in the tenure its word names");
  migrate(X, N, TO_INSTALL);
  must(served_word(N, 0u) == (bit(R) | bit(X)),
       "the new owner's list is not the trailer less its own bit");
  must(w->wakes == 0, "a writer ran under an install the home has not "
                      "confirmed");
  pass(MSG_DB_GRANT_CONFIRM, (int)N, HOME);
  int rd2 = find(MSG_DB_INV_REDIRECT, HOME, -1);
  must(holder_word() == hw(N, 1u) && rd2 >= 0 && g_msg[rd2].to == N &&
           REDIR(rd2)->requester == R && REDIR(rd2)->number == 1u &&
           REDIR(rd2)->token == token && REDIR(rd2)->rdzv.cookie == cookie &&
           held_count() == 0 && g_steps[IOL_DRAINED] == 1,
       "the CONFIRM did not redirect the held read to the new holder with "
       "the new number");
  deliver(rd2);
  int dl = find(MSG_DB_INV_DELIVER, (int)N, (int)R);
  must(dl >= 0, "the new owner did not serve the read on its non-zero count");
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)N);
  must(w->wakes == 1, "the CONFIRM_ACK did not wake the new owner's writer");
  deliver(dl);
  must(r->wakes == 1 && read_word(r) == g_hold->value,
       "the reader was not served the bytes the grant carried");
  must(served_has(N, R), "a reader served after the ship is not in the new "
                         "owner's list");
  /* The new owner's first release retires the reader's copy and the
   * ex-holder's. */
  turn(w);
  must(find(MSG_DB_INV_INVALIDATE, (int)N, (int)R) >= 0 &&
           find(MSG_DB_INV_INVALIDATE, (int)N, (int)X) >= 0 &&
           count_all(MSG_DB_INV_INVALIDATE) == 2 && w->closed_at == 0u,
       "the new owner's release did not start a round over its list");
  quiesce();
  must(w->closed_at != 0u, "the round's last ack did not close the release");
  done(r);
  finish();
}

/* The holder ships first; the redirect's bit lands after the ship's
 * exchange, the load reads zero, and the read goes back to the home.  A
 * reader served there would be in no list. */
static void redirect_after_ship(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("redirect_after_ship", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r;
  int rd = redirected(&r, R, X);
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)X, (int)N);
  must(trailer_word(gr, 0u) == bit(X), "the ship's trailer names a reader "
                                       "the holder had not recorded");
  deliver(rd);
  must(served_has(X, R),
       "the redirect's bit did not land in the ex-holder's list");
  bool served = find(MSG_DB_INV_DELIVER, (int)X, (int)R) >= 0;
  int bn = find(MSG_DB_INV_REQUEST, (int)X, HOME);
  migrate(X, N, TO_INSTALL);
  must(!(served && bn < 0 && !served_has(N, R)),
       "a reader was served after the ship and is neither in the new "
       "owner's list nor bounced");
  must(!served && bn >= 0 && is_bounce(bn, R, 0u),
       "a redirect that met a zero writer count was not returned to the "
       "home");
  deliver(bn);
  must(held_count() == 1, "the home did not hold the returned read");
  pass(MSG_DB_GRANT_CONFIRM, (int)N, HOME);
  pass(MSG_DB_INV_REDIRECT, HOME, (int)N);
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)N);
  pass(MSG_DB_INV_DELIVER, (int)N, (int)R);
  must(r->wakes == 1 && served_has(N, R),
       "the read the home redirected at the CONFIRM was not served by the "
       "new owner, which records it");
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "the new owner's release never closed");
  done(r);
  finish();
}

/* The trailer is the shipper's list with the shipper; the new owner's list
 * after its install holds the shipper and every bit it held, and not its own
 * rank, which the trailer names when the new owner read from the shipper. */
static void ship_trailer(void) {
  const unsigned int A = 1u, B = 2u, R = 3u;
  begin("ship_trailer", 4u, GUID_SIZED, SIZE);
  block(B);
  creator_releases();
  /* A read redirected to B is still in flight when B ships to A, so its bit
   * lands in B's list after B's tenure: a bit B holds when the grant comes
   * back. */
  struct fedt *r;
  int rd = redirected(&r, R, B);
  struct fedt *wa = asks(A);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)B);
  int gr0 = need(MSG_DB_GRANT_RESPONSE, (int)B, (int)A);
  must((trailer_word(gr0, 0u) & bit(B)) != 0u, "the trailer omits the "
                                               "shipper");
  must(trailer_word(gr0, 0u) == bit(B),
       "the trailer of a holder that served nobody is not the shipper "
       "alone");
  migrate(B, A, TO_ACK);
  deliver(rd);
  pass(MSG_DB_INV_REQUEST, (int)B, HOME);
  must(g_steps[IOL_STALE] == 1 && held_count() == 0,
       "a read returned by a holder the word no longer names was not "
       "redirected at once");
  pass(MSG_DB_INV_REDIRECT, HOME, (int)A);
  pass(MSG_DB_INV_DELIVER, (int)A, (int)R);
  must(r->wakes == 1 && served_word(B, 0u) == bit(R),
       "the ex-holder's list does not hold the bit of the read it returned");
  turn(wa);
  quiesce();
  must(wa->closed_at != 0u && served_word(A, 0u) == 0u,
       "the holder's round did not take its whole list");
  /* B reads from A, which records it, and then asks for the grant. */
  struct fedt *rb = reader(B);
  quiesce();
  must(rb->wakes == 1 && served_word(A, 0u) == bit(B),
       "the holder did not record the reader it served");
  struct fedt *wb = asks(B);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)A);
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)A, (int)B);
  must((trailer_word(gr, 0u) & bit(A)) != 0u, "the trailer omits the shipper");
  must(trailer_word(gr, 0u) == (bit(A) | bit(B)),
       "the trailer is not the shipper's list with the shipper");
  migrate(A, B, TO_INSTALL);
  must(!served_has(B, B), "the new owner's own bit was left in its list");
  must(served_has(B, R), "the new owner's list lost a bit it held");
  must(served_word(B, 0u) == (bit(A) | bit(R)),
       "the new owner's list is not the shipper and every bit it held");
  quiesce();
  must(holder_word() == hw(B, 2u), "the second CONFIRM did not advance the "
                                   "holder's number");
  turn(wb);
  quiesce();
  must(wb->closed_at != 0u, "the new owner's release never closed");
  done(r);
  done(rb);
  finish();
}

/* X ships to N and takes the grant back.  A read redirected in X's first
 * tenure sets its bit at X after X's first ship and is returned; the bit
 * survives the merge of X's second install, and the returned read, reaching
 * the home when its word names X again under a later number, is redirected
 * at once. */
static void aba_stale_bounce(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("aba_stale_bounce", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r;
  int rd = redirected(&r, R, X);
  struct fedt *wn = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  deliver(rd);
  int bn = need(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(is_bounce(bn, R, 0u) && served_word(X, 0u) == bit(R),
       "the ex-holder did not record and return the read");
  migrate(X, N, TO_ACK);
  struct fedt *wx = asks(X);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)N);
  turn(wn);
  pass(MSG_DB_INV_INVALIDATE, (int)N, (int)X);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)X, (int)N);
  must(wn->closed_at != 0u, "the round's last ack did not close the release");
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)N, (int)X);
  must(trailer_word(gr, 0u) == bit(N), "the second ship's trailer is not the "
                                       "shipper alone");
  migrate(N, X, TO_INSTALL);
  must(served_has(X, R),
       "a bit set at the holder after its first ship did not survive its "
       "second install's merge");
  must(served_word(X, 0u) == (bit(R) | bit(N)),
       "the returning holder's list is not its own bits and the shipper");
  pass(MSG_DB_GRANT_CONFIRM, (int)X, HOME);
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)X);
  must(holder_word() == hw(X, 2u) && wx->wakes == 1,
       "the grant did not come back to its first holder under a later "
       "number");
  int before = g_nmsg;
  deliver(bn);
  must(g_steps[IOL_HELD] == 0 && held_count() == 0,
       "a bounce of an earlier tenure of the same holder was held, not "
       "redirected at once");
  must(g_steps[IOL_STALE] == 1 && g_nmsg == before + 1 &&
           g_msg[before].type == MSG_DB_INV_REDIRECT && g_msg[before].to == X &&
           REDIR(before)->number == 2u && REDIR(before)->requester == R,
       "the stale bounce was not redirected to the holder with its current "
       "number");
  deliver(before);
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(r->wakes == 1 && read_word(r) == wn->value,
       "the reader was not served the holder's current bytes");
  turn(wx);
  must(count_all(MSG_DB_INV_INVALIDATE) == 3,
       "the returning holder's round did not target the reader and the "
       "ex-holder");
  quiesce();
  must(wx->closed_at != 0u, "the returning holder's release never closed");
  done(r);
  finish();
}

/* The owner's round is armed with an ack out when a second release of its
 * rank arrives: it pushes its entry, and its record closes only with that
 * round's finish, though the list it would exchange is empty. */
static void round_queue_armed(void) {
  const unsigned int X = 1u, R = 2u;
  begin("round_queue_armed", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *e = g_hold;
  struct fedt *f = writer(X);
  must(f->wakes == 1, "a second writer of the holder's rank took no turn");
  struct fedt *r = reader(R);
  quiesce();
  must(r->wakes == 1 && served_has(X, R), "the holder did not serve and "
                                          "record the reader");
  turn(e);
  must(find(MSG_DB_INV_INVALIDATE, (int)X, (int)R) >= 0 && acks_out(X) == 1u &&
           round_word(X) != 0u && e->closed_at == 0u,
       "a release whose round retires a copy did not leave the round armed "
       "and its record open");
  turn(f);
  must(g_steps[IOL_ROUND_PUSHED] == 1 && count_all(MSG_DB_INV_INVALIDATE) == 1,
       "a release that met the held round did not push its entry");
  must(f->closed_at == 0u,
       "a release behind an armed round completed before that round's "
       "finish");
  must(count_of(X) == (ARTS_GRANT_OWN | 2u),
       "a count-dropping edge ran before its round");
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
  uint64_t t0 = g_clock;
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)R, (int)X);
  must(e->closed_at > t0 && f->closed_at > e->closed_at,
       "the round's last ack did not close both releases, in the order "
       "their entries were taken");
  must(round_word(X) == 0u && acks_out(X) == 0u &&
           count_of(X) == ARTS_GRANT_SEED_IDLE,
       "the round's hold was not released, or an edge is missing");
  done(r);
  finish();
}

/* The owner's INVALIDATE finds the target's fetch in flight and kill-marks
 * it; the ack is owed, and the fetch's reply sends it to the rank that runs
 * the round, which is not the block's home. */
static void kill_marked_owed_ack(void) {
  const unsigned int X = 1u, T = 2u;
  begin("kill_marked_owed_ack", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *t;
  deliver(redirected(&t, T, X));
  int dl = need(MSG_DB_INV_DELIVER, (int)X, (int)T);
  turn(g_hold);
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)T);
  must(INV_CACHE_RO(reader_word(T)) == INV_RO_REQ_KILL &&
           count_all(MSG_DB_INV_INVALIDATE_ACK) == 0,
       "an INVALIDATE that met a fetch in flight did not kill-mark it and "
       "owe its ack");
  deliver(dl);
  must(t->wakes == 1 && INV_CACHE_RO(reader_word(T)) == INV_RO_IDLE,
       "the doomed reply did not serve its reader once and purge the copy");
  int ak = find(MSG_DB_INV_INVALIDATE_ACK, (int)T, -1);
  must(ak >= 0 && count_all(MSG_DB_INV_INVALIDATE_ACK) == 1,
       "the owed ack did not leave once");
  must(g_msg[ak].to == X,
       "the owed ack left for another rank than the one that runs the "
       "round");
  const struct arts_msg_inv_invalidate_ack_packet_s *a =
      (const struct arts_msg_inv_invalidate_ack_packet_s *)g_msg[ak].buf;
  must(a->round_token == (uint64_t)(uintptr_t)the(X)->db &&
           a->db_guid == g_guid && g_hold->closed_at == 0u,
       "the owed ack does not echo the round's token");
  deliver(ak);
  must(g_hold->closed_at != 0u, "the owed ack did not finish the round");
  done(t);
  finish();
}

/* A read reply is two arrivals, the packet and the payload's completion, in
 * either order, and the reader acts on it at the second.  The next two
 * scenarios put them in each order around the INVALIDATE of a round: X, the
 * holder, answers T's read with the bytes of its first release, and a second
 * writer of X then writes and releases. */
struct reply_case {
  struct fedt *t; /* T's reader */
  struct fedt *w; /* X's second writer */
  int dl;         /* the reply's packet */
};
static struct reply_case reply_in_flight(unsigned int X, unsigned int T) {
  struct reply_case c;
  block(X);
  creator_releases();
  deliver(redirected(&c.t, T, X));
  c.dl = need(MSG_DB_INV_DELIVER, (int)X, (int)T);
  c.w = writer(X);
  return c;
}

/* The ack of X's round, captured and not yet delivered: the only one, for X,
 * with the round's token, and the round and its release wait for it alone.
 * With it both end, and T, which keeps no copy, asks again and is served what
 * the release wrote. */
static void ack_ends_round(struct reply_case *c, unsigned int X,
                           unsigned int T) {
  int ak = find(MSG_DB_INV_INVALIDATE_ACK, (int)T, (int)X);
  must(ak >= 0 && count_all(MSG_DB_INV_INVALIDATE_ACK) == 1,
       "not exactly one ack left for the rank that runs the round");
  must(((const struct arts_msg_inv_invalidate_ack_packet_s *)g_msg[ak].buf)
               ->round_token == (uint64_t)(uintptr_t)the(X)->db,
       "the ack does not echo the round's token");
  must(acks_out(X) == 1u && round_word(X) != 0u && c->w->closed_at == 0u,
       "the round or its release ended before the ack arrived");
  deliver(ak);
  must(acks_out(X) == 0u && round_word(X) == 0u && c->w->closed_at != 0u,
       "the ack did not end the round and close its release");
  int asked = count_all(MSG_DB_INV_REQUEST);
  struct fedt *later = reader(T);
  must(later->wakes == 0 && count_all(MSG_DB_INV_REQUEST) == asked + 1,
       "a reader that follows the round was served from the copy the round "
       "retired");
  quiesce();
  must(later->wakes == 1 && read_word(later) == c->w->value,
       "a reader that follows the round was not served what it released");
  must(read_word(c->t) == g_hold->value,
       "the bytes under a running reader changed");
  done(c->t);
  done(later);
  finish();
}

static struct fedt *g_doomed;
static void owed_ack_leaves(void) {
  must(g_doomed->wakes == 1 &&
           INV_CACHE_RO(reader_word(g_doomed->rank)) == INV_RO_IDLE,
       "the owed ack left before the reader was served and the copy dropped");
}

/* The reply's packet is handled, then the INVALIDATE, then the payload's
 * arrival.  The packet alone changes nothing a reader or a round can see, so
 * the INVALIDATE finds the fetch out and marks it, and no ack leaves while
 * bytes the round must retire can still arrive.  Their arrival serves the
 * reader that waits, once, drops the copy, and only then sends the ack. */
static void kill_marked_between_halves(void) {
  const unsigned int X = 1u, T = 2u;
  begin("kill_marked_between_halves", 3u, GUID_SIZED, SIZE);
  struct reply_case c = reply_in_flight(X, T);
  uint64_t asked = reader_word(T);
  g_hold_pairings = true;
  deliver(c.dl);
  must(g_nexpect == 1, "the reply's packet did not wait for its payload");
  must(INV_CACHE_RO(asked) == INV_RO_REQ && reader_word(T) == asked &&
           !holds_buffer(T) && c.t->wakes == 0,
       "a reply's packet whose payload is still out moved the reader's word, "
       "installed a copy or served a reader");
  turn(c.w);
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)T);
  must(count_all(MSG_DB_INV_INVALIDATE_ACK) == 0,
       "an ack left while the payload of the rank's fetch was still out");
  must(INV_CACHE_RO(reader_word(T)) == INV_RO_REQ_KILL && !holds_buffer(T) &&
           c.t->wakes == 0,
       "an INVALIDATE between a reply's packet and its payload did not mark "
       "the fetch");
  must(acks_out(X) == 1u && c.w->closed_at == 0u,
       "a round ended while a copy it retires was still to arrive");
  g_doomed = c.t;
  g_on_send_type = MSG_DB_INV_INVALIDATE_ACK;
  g_on_send = owed_ack_leaves;
  fire_pairings();
  g_hold_pairings = false;
  must(c.t->wakes == 1 && read_word(c.t) == g_hold->value,
       "the payload's arrival did not serve the waiting reader its bytes, "
       "once");
  uint64_t after = reader_word(T);
  must(INV_CACHE_RO(after) == INV_RO_IDLE && INV_CACHE_INFLIGHT(after) == 0u &&
           INV_CACHE_HEAD_RO(after) == 0u,
       "a kill-marked fetch left a valid copy, itself or a parked reader");
  ack_ends_round(&c, X, T);
}

/* The payload's arrival is seen first, then the reply's packet, then the
 * INVALIDATE: the packet completes the reply, the copy is valid until the
 * INVALIDATE drops it, and the ack leaves at once. */
static void invalidated_after_halves(void) {
  const unsigned int X = 1u, T = 2u;
  begin("invalidated_after_halves", 3u, GUID_SIZED, SIZE);
  struct reply_case c = reply_in_flight(X, T);
  g_payload_first = true;
  deliver(c.dl);
  g_payload_first = false;
  uint64_t served = reader_word(T);
  must(INV_CACHE_RO(served) == INV_RO_VALID &&
           INV_CACHE_INFLIGHT(served) == 0u && c.t->wakes == 1 &&
           read_word(c.t) == g_hold->value,
       "a packet whose payload had arrived did not serve the reader and "
       "leave a valid copy");
  turn(c.w);
  must(count_all(MSG_DB_INV_INVALIDATE_ACK) == 0 && c.w->closed_at == 0u,
       "a round ended before its INVALIDATE was handled");
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)T);
  must(INV_CACHE_RO(reader_word(T)) == INV_RO_IDLE,
       "an INVALIDATE did not drop a valid copy");
  ack_ends_round(&c, X, T);
}

/* Two reads cross a migration and are held at the home.  The CONFIRM flips
 * the holder word, sends each held read's REDIRECT, then the CONFIRM_ACK,
 * and only then takes the baton's step: with no request queued it puts the
 * baton down; with one queued (`next`) the CONFIRM_ACK carries that transfer
 * and the baton stays held. */
static void confirm_order(bool next) {
  const unsigned int X = 1u, N = 2u, R1 = 3u, R2 = 4u, M = 5u;
  begin("confirm_drain_order", 6u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r1, *r2;
  int rd1 = redirected(&r1, R1, X);
  int rd2 = redirected(&r2, R2, X);
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  deliver(rd1);
  deliver(rd2);
  pass(MSG_DB_INV_REQUEST, (int)X, HOME);
  pass(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(held_count() == 2 && baton() != 0u,
       "the home does not hold both returned reads under the tenure");
  migrate(X, N, TO_INSTALL);
  struct fedt *wm = NULL;
  if (next) {
    wm = asks(M);
    must(count_all(MSG_DB_GRANT_INVALIDATE) == 1,
         "a request behind the held baton started a transfer of its own");
  }
  int first = g_nmsg;
  pass(MSG_DB_GRANT_CONFIRM, (int)N, HOME);
  int ack = find(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)N);
  must(ack >= 0 && g_nmsg == first + 3, "the CONFIRM did not send two "
                                        "REDIRECTs and its CONFIRM_ACK");
  int redirects = 0;
  for (int i = first; i < g_nmsg; i++) {
    if (g_msg[i].type != MSG_DB_INV_REDIRECT) {
      continue;
    }
    redirects++;
    must(i < ack, "the CONFIRM sent its CONFIRM_ACK before the held reads' "
                  "REDIRECTs");
    must(g_msg[i].holder == hw(N, 1u) && g_msg[i].to == N &&
             REDIR(i)->number == 1u,
         "a held read's REDIRECT left before the flip, or not for the new "
         "holder with the new number");
    must(g_msg[i].baton != 0u, "the baton went down before the held reads' "
                               "REDIRECTs");
  }
  must(redirects == 2 && held_count() == 0, "the CONFIRM did not redirect "
                                            "every held read");
  const struct arts_msg_grant_confirm_ack_packet_s *ca =
      (const struct arts_msg_grant_confirm_ack_packet_s *)g_msg[ack].buf;
  if (next) {
    must(ca->new_owner_rank == M && baton() != 0u,
         "the CONFIRM_ACK did not carry the queued transfer with the baton "
         "kept");
  } else {
    must(ca->new_owner_rank == ARTS_NO_PENDING_OWNER &&
             g_msg[ack].baton != 0u && baton() == 0u,
         "the baton's step did not follow the CONFIRM_ACK");
  }
  quiesce();
  must(r1->wakes == 1 && r2->wakes == 1 && w->wakes == 1,
       "the redirected reads were not served by the new owner");
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "the new owner's release never closed");
  if (next) {
    must(wm->wakes == 1 && holder_word() == hw(M, 2u),
         "the transfer the CONFIRM_ACK carried did not reach its requester");
    turn(wm);
    quiesce();
    must(wm->closed_at != 0u, "the last owner's release never closed");
  }
  done(r1);
  done(r2);
  settle();
}

static void confirm_drain_order(void) {
  confirm_order(false);
  confirm_order(true);
  printf("ok   %s\n", g_scenario);
}

/* What the other ranks do between the home's CONFIRM_ACK and its baton
 * step: the new owner's writer runs and releases, the block is destroyed,
 * and the destroy round ends, so the tenure's count is the home's last. */
static void destroy_inside_confirm(void) {
  const unsigned int X = 1u, N = 2u;
  struct fedt *w = g_edt[g_nedt - 1];
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)N);
  turn(w);
  pass(MSG_DB_INV_INVALIDATE, (int)N, (int)X);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)X, (int)N);
  must(w->closed_at != 0u, "the new owner's release never closed");
  struct ctx c = enter(N, NULL);
  arts_send_db_destroy(g_guid, NULL);
  leave(c);
  quiesce();
  must(g_names_given == 1 && desc_of(HOME)->deleted == 0,
       "the destroy round did not end with the home kept by its tenure "
       "alone");
}

/* The baton's step is the CONFIRM frame's last use of the home: a whole
 * destroy round fits between the CONFIRM_ACK and that step, after which the
 * home's descriptor is gone. */
static void confirm_last_access(void) {
  const unsigned int X = 1u, N = 2u;
  begin("confirm_last_access", 3u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  (void)asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  migrate(X, N, TO_INSTALL);
  g_on_send = destroy_inside_confirm;
  g_on_send_type = MSG_DB_GRANT_CONFIRM_ACK;
  pass(MSG_DB_GRANT_CONFIRM, (int)N, HOME);
  must(g_on_send == NULL && desc_of(HOME)->deleted == 1,
       "the baton's step did not drop the home's last count");
  finish();
}

/* ===== the home's returned-read frame against the CONFIRM ============== */

/* Runs inside the frame, between its first load of the holder word and its
 * push: the word still names the returning holder's tenure and nothing is
 * held. */
static void in_bounce_window(void) {
  must(holder_word() == hw(1u, 0u) && held_count() == 0 &&
           g_steps[IOL_HELD] == 0,
       "the window opened elsewhere than between the returned-read frame's "
       "first load and its push");
}

static void confirm_in_window(void) {
  in_bounce_window();
  pass(MSG_DB_GRANT_CONFIRM, 2, HOME);
}

/* The CONFIRM's flip and drain run between the frame's first load and its
 * push.  The frame loads the word again after its push, finds it changed,
 * and drains the list itself: the read is redirected to the new holder. */
static void bounce_meets_confirm(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("bounce_meets_confirm", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r;
  int rd = redirected(&r, R, X);
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  deliver(rd);
  int bn = need(MSG_DB_INV_REQUEST, (int)X, HOME);
  migrate(X, N, TO_INSTALL);
  g_alloc_seam = confirm_in_window;
  g_alloc_seam_size = sizeof(struct arts_db_inv_bounced_s);
  deliver(bn);
  must(g_alloc_seam == NULL && holder_word() == hw(N, 1u) &&
           g_steps[IOL_HELD] == 1,
       "the frame did not push its read after the CONFIRM's flip and drain");
  must(held_count() == 0 && g_steps[IOL_DRAINED] == 1,
       "a read pushed after the CONFIRM's drain was left held");
  int rd2 = find(MSG_DB_INV_REDIRECT, HOME, (int)N);
  must(rd2 >= 0 && REDIR(rd2)->requester == R && REDIR(rd2)->number == 1u,
       "the frame's own drain did not redirect the read to the new holder "
       "with the new number");
  quiesce();
  must(r->wakes == 1 && w->wakes == 1, "the read was not served");
  turn(w);
  quiesce();
  done(r);
  finish();
}

/* ===== a read request out at the block's destroy ======================= */

/* A fetch of rank N whose redirect crosses the migration that brings N the
 * write grant: N's reader is served by the cover at its install, and the
 * fetch stays out.  Left in flight: the redirect to X, and X's ship. */
struct covered {
  struct fedt *rn, *wn;
  int rd;
  uint64_t token, cookie;
};
static struct covered covered_fetch(unsigned int X, unsigned int N) {
  struct covered c;
  block(X);
  creator_releases();
  c.rn = reader(N);
  int rq = need(MSG_DB_INV_REQUEST, (int)N, HOME);
  c.token = REQ(rq)->token;
  c.cookie = REQ(rq)->rdzv.cookie;
  deliver(rq);
  c.rd = need(MSG_DB_INV_REDIRECT, HOME, (int)X);
  c.wn = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  return c;
}

/* N's reader and writer finish, N destroys the block, and the home's notice
 * reaches N, whose read request is still out: N answers nothing yet. */
static void released_and_destroyed(const struct covered *c, unsigned int X,
                                   unsigned int N) {
  must(c->rn->wakes == 1 && INV_CACHE_INFLIGHT(reader_word(N)) != 0u,
       "the install's cover did not serve the reader and leave its fetch "
       "out");
  done(c->rn);
  turn(c->wn);
  pass(MSG_DB_INV_INVALIDATE, (int)N, (int)X);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)X, (int)N);
  must(c->wn->closed_at != 0u, "the new owner's release never closed");
  struct ctx x = enter(N, NULL);
  arts_send_db_destroy(g_guid, NULL);
  leave(x);
  pass(MSG_DB_DESTROY, (int)N, HOME);
  pass(MSG_DB_CACHE_DESTROY, HOME, (int)N);
  must(count_all(MSG_DB_CACHE_DESTROY_ACK) == 0 &&
           INV_CACHE_OWED(reader_word(N)) != 0u,
       "the destroy's notice was answered with the rank's read request "
       "out");
}

static struct covered g_cov;

static void destroy_in_window(void) {
  in_bounce_window();
  pass(MSG_DB_GRANT_CONFIRM, 2, HOME);
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, 2);
  released_and_destroyed(&g_cov, 1u, 2u);
  pass(MSG_DB_CACHE_DESTROY, HOME, 1);
  pass(MSG_DB_CACHE_DESTROY_ACK, 1, HOME);
  must(g_names_given == 0, "the destroy round ended with a returned read "
                           "out");
}

/* A returned read is in the home's frame, pushed after the CONFIRM's drain,
 * when the block is destroyed and the notice reaches its requester: the
 * notice's answer is deferred to the request, the frame's own drain
 * redirects the read, the redirect finds no block and is answered GONE, and
 * only that closes the request and lets the round end. */
static void bounce_at_destroy(void) {
  const unsigned int X = 1u, N = 2u;
  begin("bounce_at_destroy", 3u, GUID_SIZED, SIZE);
  g_cov = covered_fetch(X, N);
  deliver(g_cov.rd);
  int bn = need(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(is_bounce(bn, N, 0u), "the ex-holder did not return the read");
  migrate(X, N, TO_INSTALL);
  g_alloc_seam = destroy_in_window;
  g_alloc_seam_size = sizeof(struct arts_db_inv_bounced_s);
  deliver(bn);
  must(g_alloc_seam == NULL && g_steps[IOL_HELD] == 1 &&
           g_steps[IOL_DRAINED] == 1,
       "the frame did not hold its read across the destroy and drain it "
       "itself");
  int rd2 = find(MSG_DB_INV_REDIRECT, HOME, (int)N);
  must(rd2 >= 0 && REDIR(rd2)->number == 1u && g_names_given == 0,
       "the drained read was not redirected to the current holder, or the "
       "round ended with it out");
  deliver(rd2);
  int ak = find(MSG_DB_CACHE_DESTROY_ACK, (int)N, HOME);
  must(ak >= 0 && g_names_given == 0,
       "the request's GONE did not send the destroy answer it owed");
  deliver(ak);
  must(g_names_given == 1, "the destroy round did not end once the request "
                           "closed");
  finish();
}

static void bounce_finds_no_block_body(void) {
  const unsigned int X = 1u, N = 2u;
  begin("bounce_finds_no_block", 3u, GUID_SIZED, SIZE);
  struct covered c = covered_fetch(X, N);
  deliver(c.rd);
  int bn = need(MSG_DB_INV_REQUEST, (int)X, HOME);
  migrate(X, N, TO_ACK);
  released_and_destroyed(&c, X, N);
  pass(MSG_DB_CACHE_DESTROY, HOME, (int)X);
  pass(MSG_DB_CACHE_DESTROY_ACK, (int)X, HOME);
  must(g_names_given == 0, "the destroy round ended with a returned read "
                           "in flight");
  struct desc *hd = desc_of(HOME);
  must(hd->installed &&
           arts_shared_tag(hd->cb) == arts_route_window_tag(g_guid),
       "the destroyed home is not in its slot under its window tag while its "
       "round is open");
  g_may_end = true;
  deliver(bn);
  g_may_end = false;
  must(g_window_gone == 1,
       "the returned read was not answered from the destroyed home's window "
       "by the home's engine");
  int gn = find(MSG_DB_GONE, HOME, -1);
  must(gn >= 0 && count_all(MSG_DB_GONE) == 1 && g_msg[gn].to == N,
       "a returned read that found the destroyed home was not answered GONE "
       "to its reader");
  const struct arts_msg_gone_packet_s *g =
      (const struct arts_msg_gone_packet_s *)g_msg[gn].buf;
  must(g->db_guid == g_guid && g->token == c.token && g->cookie == c.cookie,
       "GONE does not echo the request's token and its landing's cookie");
  must(g_names_given == 0 && hd->installed,
       "the destroy round ended, or the home left its slot, before GONE "
       "closed the request");
  deliver(gn);
  pass(MSG_DB_CACHE_DESTROY_ACK, (int)N, HOME);
  must(g_names_given == 1 && !hd->installed,
       "the destroy round did not end once GONE closed the request, or the "
       "home stayed in its slot past it");
  finish();
}

static void hop_miss_body(void) {
  const unsigned int X = 1u, N = 2u;
  begin("hop_miss", 3u, GUID_SIZED, SIZE);
  struct covered c = covered_fetch(X, N);
  migrate(X, N, TO_ACK);
  released_and_destroyed(&c, X, N);
  pass(MSG_DB_CACHE_DESTROY, HOME, (int)X);
  pass(MSG_DB_CACHE_DESTROY_ACK, (int)X, HOME);
  must(g_names_given == 0, "the destroy round ended with a redirect in "
                           "flight");
  g_may_end = true;
  deliver(c.rd);
  g_may_end = false;
  int gn = find(MSG_DB_GONE, (int)X, -1);
  must(gn >= 0 && count_all(MSG_DB_GONE) == 1 && g_msg[gn].to == N,
       "a redirect that found no block was not answered GONE to its reader");
  const struct arts_msg_gone_packet_s *g =
      (const struct arts_msg_gone_packet_s *)g_msg[gn].buf;
  must(g->db_guid == g_guid && g->token == c.token && g->cookie == c.cookie,
       "GONE does not echo the request's token and its landing's cookie");
  deliver(gn);
  pass(MSG_DB_CACHE_DESTROY_ACK, (int)N, HOME);
  must(g_names_given == 1, "the destroy round did not end once GONE closed "
                           "the request");
  finish();
}

/* A scenario whose run a miss must not end: its body runs in a child, which
 * reports its own verdict, and a run that ended at the miss is the
 * parent's. */
static void in_child(const char *name, void (*body)(void), const char *ended) {
  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    g_scenario = name;
    fail("no child");
  }
  if (pid == 0) {
    g_in_child = true;
    body();
    fflush(stdout);
    _exit(0);
  }
  int st = 0;
  while (waitpid(pid, &st, 0) != pid) {
  }
  g_scenario = name;
  if (WIFEXITED(st) && WEXITSTATUS(st) == RUN_ENDED) {
    fail(ended);
  }
  if (!WIFEXITED(st)) {
    fail("the scenario's child ended by a signal");
  }
  if (WEXITSTATUS(st) != 0) {
    fflush(stdout);
    _exit(1); /* the child said why */
  }
}

/* A read returned to a home that the block's destroy retired, whose round is
 * open, is answered GONE to its reader, the subject it names and not its
 * sender, by the home's engine from the home still in its slot; the run goes
 * on and the round ends with the GONE. */
static void bounce_finds_no_block(void) {
  in_child("bounce_finds_no_block", bounce_finds_no_block_body,
           "the run ended on a returned read that found the destroyed home");
}

/* A redirect that reaches a holder whose cache the destroy retired is
 * answered GONE to its reader; the run goes on. */
static void hop_miss(void) {
  in_child("hop_miss", hop_miss_body,
           "the run ended on a redirect that found no block");
}

/* ===== the owner's round and its entries =============================== */

static struct fedt *g_second;

/* Another worker of the holder's rank releases while the first release
 * holds the round it just claimed. */
static void second_release(void) {
  turn(g_second);
  must(g_steps[IOL_ROUND_PUSHED] == 1 && g_second->closed_at == 0u,
       "a release that met the held round did not push its entry and wait");
}

/* A record of `f`'s EDT on another object, open until close_other: a write
 * half it issues meanwhile joins the round whatever the list names. */
#define GUID_OTHER ((arts_guid_t)0xabcdu)
static struct arts_cut_s *open_other(struct fedt *f) {
  return arts_edt_queue_open_cut(&f->edt.q, f->edt.self_cb, NULL, GUID_OTHER,
                                 ARTS_CUT_SYNC_MARK);
}
static void close_other(struct fedt *f, struct arts_cut_s *cut) {
  struct ctx c = enter(f->rank, NULL);
  must(arts_cut_frame_drop(cut), "a record charged with no answer kept a unit");
  arts_edt_queue_continue(cut, NULL);
  leave(c);
}

/* Two releases of the holder's rank, no copy anywhere, the first behind an
 * open record of its EDT, so that it runs a round: the second pushes its
 * entry on the round the first holds, and the first's finish takes both
 * units, so the second's record closes inside the first's release. */
static void two_releases(const char *name) {
  const unsigned int X = 1u;
  begin(name, 2u, GUID_SIZED, SIZE);
  block(X);
  g_second = writer(X);
  must(g_second->wakes == 1, "a second writer of the holder's rank took no "
                             "turn");
}

static void round_meets_on_owner(void) {
  const unsigned int X = 1u;
  two_releases("round_meets_on_owner");
  struct fedt *e = g_hold;
  struct arts_cut_s *other = open_other(e);
  g_step_hook[IOL_ROUND_CLAIMED] = second_release;
  turn(e);
  must(e->closed_at == 0u, "an operation ran ahead of an open record");
  must(g_second->closed_at != 0u,
       "the finisher left the unit of an entry pushed on the round it held");
  close_other(e, other);
  must(e->closed_at > g_second->closed_at,
       "the holder's own record did not close with its round");
  must(round_word(X) == 0u && count_of(X) == ARTS_GRANT_SEED_IDLE &&
           g_nmsg == 0,
       "the round's hold was not released, an edge is missing, or a round "
       "with no copy to retire sent a message");
  finish();
}

/* The finisher frees each entry before it takes that entry's unit: after
 * the unit the entry's record, and whatever its continuation runs, are no
 * longer the finisher's to read behind. */
static void round_entry_order(void) {
  two_releases("round_entry_order");
  struct arts_cut_s *other = open_other(g_hold);
  g_track_entries = true;
  g_step_hook[IOL_ROUND_CLAIMED] = second_release;
  turn(g_hold);
  g_track_entries = false;
  close_other(g_hold, other);
  must(g_nentries == 2, "each write half did not allocate one entry");
  for (int i = 0; i < g_nentries; i++) {
    must(g_entry[i].freed_at != 0u && g_entry[i].unit_at != 0u,
         "an entry of the batch was not freed, or its unit not taken");
    must(g_entry[i].freed_at < g_entry[i].unit_at,
         "the finisher took an entry's unit before it freed the entry");
  }
  finish();
}

/* ===== a write half with nothing to retire ============================= */

/* A publish of `f`'s hold as its EDT issues it: at the call, or parked behind
 * a live entry that names the block; `release` is the write release instead,
 * with what the EDT issues after it. */
struct half_args {
  struct fedt *f;
  bool release;
};
static void half_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct half_args a;
  memcpy(&a, args, sizeof(a));
  struct arts_db_cache_s *cache = &the(a.f->rank)->db->cache;
  if (a.release) {
    arts_db_release_rw(cache, NULL);
  } else {
    arts_db_publish_rw(cache, NULL);
  }
}
static void issue_half(struct fedt *f, bool release) {
  struct half_args a = {f, release};
  struct ctx c = enter(f->rank, &f->edt);
  if (f->edt.q == NULL) {
    half_run(NULL, &a);
  } else {
    arts_edt_queue_issue(f->edt.q, ARTS_EDT_QUEUE_DATA_OP, g_guid, half_run, &a,
                         sizeof(a));
  }
  leave(c);
}
static uint64_t appended(const struct fedt *f) {
  return f->edt.q == NULL ? 0u : f->edt.q->appended;
}
static bool queue_idle(const struct fedt *f) {
  return f->edt.q == NULL ||
         atomic_load_explicit(&f->edt.q->retired, memory_order_relaxed) ==
             f->edt.q->appended;
}

/* On a run of `nranks` ranks: a write half that finds every word of the list
 * empty and no round held makes no record and no entry and claims no round,
 * for a publish and a release, with no queue and with a queue whose entries
 * all retired; with the last rank in the list, whose word is the last one,
 * both are made and the copy is retired. */
static void nothing_to_retire_at(unsigned int nranks) {
  const unsigned int X = 1u, R = nranks - 1u;
  begin("nothing_to_retire", nranks, GUID_SIZED, SIZE);
  block(X);
  struct fedt *w = g_hold;
  uint64_t v0 = version_of(X);
  long allocs = g_live_allocs;
  wrote(w);
  issue_half(w, false);
  must(w->edt.q == NULL && g_live_allocs == allocs &&
           g_steps[IOL_ROUND_CLAIMED] == 0 && round_word(X) == 0u &&
           count_of(X) == ARTS_GRANT_SEED_HOLDING && version_of(X) == v0 + 1u &&
           g_nmsg == 0,
       "a publish with nothing to retire opened a record, made an entry, "
       "claimed the round, or did not bump the version");
  struct fedt *r = reader(R);
  quiesce();
  must(r->wakes == 1 && read_word(r) == w->value && served_has(X, R),
       "the holder did not serve and record a reader after the publish");
  w->value = ++g_value;
  memcpy(w->acq[0].ptr, &w->value, sizeof(w->value));
  issue_half(w, false);
  must(appended(w) == 1u && !queue_idle(w) && g_steps[IOL_ROUND_CLAIMED] == 1 &&
           acks_out(X) == 1u &&
           find(MSG_DB_INV_INVALIDATE, (int)X, (int)R) >= 0,
       "a publish with a copy in the list did not open a record and arm its "
       "round");
  quiesce();
  must(queue_idle(w) && round_word(X) == 0u, "the publish never completed");
  no_stale_copy(w);
  allocs = g_live_allocs;
  w->value = ++g_value;
  memcpy(w->acq[0].ptr, &w->value, sizeof(w->value));
  issue_half(w, false);
  must(appended(w) == 1u && queue_idle(w) && g_live_allocs == allocs &&
           g_steps[IOL_ROUND_CLAIMED] == 1,
       "a publish with nothing to retire, its EDT's earlier record retired, "
       "opened a record");
  done(w);
  must(w->closed_at != 0u && count_of(X) == ARTS_GRANT_SEED_IDLE &&
           g_steps[IOL_ROUND_CLAIMED] == 1 && g_steps[IOL_ROUND_PUSHED] == 0,
       "a release with nothing to retire opened a record, or its edge did "
       "not run in the call");
  done(r);
  settle();
}
static void nothing_to_retire(void) {
  nothing_to_retire_at(3u);
  nothing_to_retire_at(64u);
  nothing_to_retire_at(65u);
  nothing_to_retire_at(130u);
  printf("ok   %s\n", g_scenario);
}

/* With a record of the EDT open, a publish whose list is empty leaves one of
 * its own, which names the block: the release after it waits for the open
 * record, and with it the ship a revocation asks for. */
static void publish_behind_open_record(void) {
  const unsigned int X = 1u, N = 2u;
  begin("publish_behind_open_record", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *w = g_hold;
  struct arts_cut_s *other = open_other(w);
  struct fedt *n = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  wrote(w);
  issue_half(w, false);
  must(appended(w) == 2u && !queue_idle(w) &&
           !arts_edt_queue_admits(w->edt.q, ARTS_EDT_QUEUE_DATA_OP, g_guid),
       "a publish behind an open record left no entry naming the block");
  issue_half(w, true);
  must(appended(w) == 3u && count_of(X) == 1u && g_steps[IOL_SHIPPED] == 0,
       "a release after a publish behind an open record did not wait for "
       "that record");
  struct ctx c = enter(X, &w->edt);
  struct closed_args a = {w};
  arts_edt_queue_issue(w->edt.q, ARTS_EDT_QUEUE_SYNC_OP, NULL_GUID, op_closed,
                       &a, sizeof(a));
  must(!arts_edt_queue_end(w->edt.q) && w->closed_at == 0u,
       "an operation ran ahead of an open record");
  leave(c);
  close_other(w, other);
  must(w->closed_at != 0u && g_steps[IOL_SHIPPED] == 1,
       "the release did not run, or did not ship, once the record closed");
  must(g_steps[IOL_ROUND_CLAIMED] == 2,
       "a write half behind an open record, or one at its turn, ran no round");
  w->released = true;
  drop_slot(w);
  arts_shared_ptr_t h = w->edt.self_cb;
  arts_shared_release(&h);
  migrate(X, N, TO_ACK);
  turn(n);
  quiesce();
  must(n->closed_at != 0u, "the new owner's release never closed");
  finish();
}

/* The home's order for another rank meets a word whose one hold is in transit:
 * it notes the next owner and takes the right off, and ships nothing.  A writer
 * that comes meanwhile parks and asks nobody, the opening serves it on the word
 * without the right, and the last of the two releases ships, once. */
static void order_meets_closed_word(void) {
  const unsigned int X = 1u, N = 2u;
  begin("order_meets_closed_word", 3u, GUID_SIZED, SIZE);
  block(X);
  struct arts_db_cache_s *cache = &the(X)->db->cache;
  must(arts_db_grant_close(cache), "a sole hold was not closed");
  struct fedt *n = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  must(count_of(X) == (1u | ARTS_GRANT_CLOSED) &&
           cache->incoming_new_owner == N && g_steps[IOL_SHIPPED] == 0,
       "an order on a closed word did not note its owner and leave the hold");
  struct fedt *w = writer(X);
  must(w->wakes == 0 && count_of(X) == (1u | ARTS_GRANT_CLOSED) &&
           find(MSG_DB_GRANT_REQUEST, (int)X, HOME) < 0,
       "a writer at the closed word ran, or asked");
  struct ctx c = enter(X, NULL);
  arts_db_grant_reopen(cache);
  leave(c);
  must(w->wakes == 1 && count_of(X) == 2u && g_steps[IOL_SHIPPED] == 0,
       "the opening did not serve the parked writer on a word whose right is "
       "promised");
  creator_releases();
  must(count_of(X) == 1u && g_steps[IOL_SHIPPED] == 0,
       "the right was shipped from under a writer");
  turn(w);
  quiesce();
  must(g_steps[IOL_SHIPPED] == 1 && count_of(X) == 0u,
       "the last release did not ship the right once");
  turn(n);
  quiesce();
  must(n->closed_at != 0u, "the new owner's release never closed");
  finish();
}

#ifdef ARTS_DEBUG_INJECTION
/* Between the read of the list and the read of the round word: the list was
 * empty since an armed round took its bits, and that round ends here, its
 * copy retired.  The word then reads 0, and the write half is complete. */
static void round_ends(void) {
  const unsigned int X = 1u, R = 2u;
  must(served_word(X, 0u) == 0u && acks_out(X) == 1u && round_word(X) != 0u,
       "the window opened elsewhere than after the read of an empty list "
       "under an armed round");
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)R, (int)X);
}
static void round_ends_in_the_decision(void) {
  const unsigned int X = 1u, R = 2u;
  begin("round_ends_in_the_decision", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *f = writer(X);
  struct fedt *r = reader(R);
  quiesce();
  turn(g_hold);
  must(acks_out(X) == 1u && g_hold->closed_at == 0u,
       "the first release did not leave its round armed");
  g_fuzz_seam = round_ends;
  turn(f);
  must(g_fuzz_seam == NULL && g_hold->closed_at != 0u && f->edt.q == NULL &&
           f->closed_at != 0u && count_of(X) == ARTS_GRANT_SEED_IDLE,
       "a release that saw the round end after the empty list was not "
       "complete at its call");
  done(r);
  finish();
}

/* In the same window a read the home redirected is served: it is recorded
 * after the write half's own operation on its word, so it is handed the
 * write half's bytes, and its bit stays for the next one. */
static int g_redirect;
static void read_served(void) { deliver(g_redirect); }
static void read_served_in_the_decision(void) {
  const unsigned int X = 1u, R = 2u;
  begin("read_served_in_the_decision", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *f = writer(X);
  struct fedt *r;
  g_redirect = redirected(&r, R, X);
  wrote(g_hold);
  g_fuzz_seam = read_served;
  done(g_hold);
  must(g_fuzz_seam == NULL && g_hold->closed_at != 0u &&
           g_hold->edt.q == NULL && served_has(X, R),
       "a read served after the list was read changed the write half's "
       "answer, or was not recorded");
  quiesce();
  must(r->wakes == 1 && read_word(r) == g_hold->value,
       "a reader recorded after the write half read the list was handed "
       "older bytes");
  turn(f);
  must(f->closed_at == 0u && acks_out(X) == 1u,
       "the next release did not retire the copy served in the window");
  quiesce();
  must(f->closed_at != 0u, "the next release never closed");
  done(r);
  finish();
}

/* The first release takes the list and arms its round at the second one's
 * first window.  The second read the list first, so it saw the copy and joins
 * the round (its window is the submit's).  Had it read the round word first,
 * the word would have been 0, the list, emptied since, 0 too, and the copy
 * would still stand when it completes. */
static void first_release(void) { turn(g_hold); }
static void list_before_round(void) {
  const unsigned int X = 1u, R = 2u;
  begin("list_before_round", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *f = writer(X);
  struct fedt *r = reader(R);
  quiesce();
  must(served_has(X, R), "the holder did not record the reader");
  g_fuzz_seam = first_release;
  turn(f);
  must(g_fuzz_seam == NULL && g_hold->released && f->closed_at == 0u,
       "a release that met a round armed in its window completed at its "
       "call");
  quiesce();
  must(f->closed_at != 0u && g_hold->closed_at != 0u && round_word(X) == 0u,
       "a release never closed");
  done(r);
  finish();
}
#endif /* ARTS_DEBUG_INJECTION */

/* ===== the home as requester, as holder and as new owner =============== */

/* The home's own read is redirected to the holder, returned by it after its
 * ship, and held at the home until the CONFIRM; the grant comes to the home
 * itself, so the CONFIRM, its drain's redirect and the reply all run inline
 * on the home's descriptor.  Then, with the home the holder: another rank's
 * read is served inline, and after the home shipped it is returned and held
 * inline, with no message, until the next owner's CONFIRM redirects it. */
static void home_own_read(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("home_own_read", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *rh = reader(HOME);
  int rd = find(MSG_DB_INV_REDIRECT, HOME, (int)X);
  must(count_all(MSG_DB_INV_REQUEST) == 0 && rd >= 0 &&
           REDIR(rd)->requester == HOME && REDIR(rd)->number == 0u,
       "the home's own read request did not run inline and redirect to the "
       "holder");
  struct fedt *wh = asks(HOME);
  must(count_all(MSG_DB_GRANT_REQUEST) == 0, "the home's own write request "
                                             "left on the wire");
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  deliver(rd);
  int bn = need(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(is_bounce(bn, HOME, 0u) && served_has(X, HOME),
       "the ex-holder did not record and return the home's read");
  deliver(bn);
  must(held_count() == 1 && held_requester() == HOME && g_steps[IOL_HELD] == 1,
       "the home did not hold its own returned read");
  int before = g_nmsg;
  pass(MSG_DB_GRANT_RESPONSE, (int)X, HOME);
  must(g_nmsg == before,
       "a CONFIRM, its acknowledgement or a held read's redirect for the "
       "home's own rank left on the wire");
  must(holder_word() == hw(HOME, 1u) && held_count() == 0 &&
           g_steps[IOL_DRAINED] == 1 && baton() == 0u,
       "the home's own CONFIRM did not flip its word and drain its held "
       "read");
  must(rh->wakes == 1 && read_word(rh) == g_hold->value,
       "the install's cover did not serve the home's reader, once");
  must(INV_CACHE_INFLIGHT(reader_word(HOME)) == 0u &&
           INV_CACHE_RO(reader_word(HOME)) == INV_RO_VALID,
       "the drained redirect did not close the home's own fetch inline");
  must(wh->wakes == 1 && served_word(HOME, 0u) == bit(X),
       "the home's install did not merge the trailer and wake its writer");
  /* The home holds the grant: another rank's read is served inline. */
  struct fedt *r1 = reader(R);
  before = g_nmsg;
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  must(g_nmsg == before + 1 && g_msg[before].type == MSG_DB_INV_DELIVER &&
           g_msg[before].to == R && served_has(HOME, R),
       "the home, holding the grant, did not record and serve the read "
       "inline");
  deliver(before);
  must(r1->wakes == 1, "the reader was not served");
  struct fedt *wn = asks(N);
  must(count_all(MSG_DB_GRANT_INVALIDATE) == 1 &&
           count_all(MSG_DB_GRANT_RESPONSE) == 1,
       "the home's revocation of itself left on the wire, or it shipped "
       "under its writer's hold");
  turn(wh);
  pass(MSG_DB_INV_INVALIDATE, HOME, (int)X);
  pass(MSG_DB_INV_INVALIDATE, HOME, (int)R);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)X, HOME);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)R, HOME);
  int gr = find(MSG_DB_GRANT_RESPONSE, HOME, (int)N);
  must(wh->closed_at != 0u && gr >= 0 && trailer_word(gr, 0u) == bit(HOME),
       "the home's last release did not close and ship its list with its "
       "own rank");
  /* The home shipped and its word still names it: a read is returned and
   * held with no message. */
  struct fedt *r2 = reader(R);
  before = g_nmsg;
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  must(g_nmsg == before, "the home's own return of a read left on the wire");
  must(held_count() == 1 && held_requester() == R && served_has(HOME, R) &&
           g_steps[IOL_BOUNCED] == 2 && g_steps[IOL_HELD] == 2,
       "the home, having shipped, did not record the read and hold it "
       "inline");
  migrate(HOME, N, TO_CONFIRM);
  int rd2 = find(MSG_DB_INV_REDIRECT, HOME, (int)N);
  must(holder_word() == hw(N, 2u) && rd2 >= 0 && REDIR(rd2)->requester == R &&
           REDIR(rd2)->number == 2u && held_count() == 0,
       "the CONFIRM did not redirect the read the home held for itself");
  quiesce();
  must(r2->wakes == 1 && read_word(r2) == wh->value && wn->wakes == 1,
       "the reader was not served the bytes the home released");
  turn(wn);
  quiesce();
  must(wn->closed_at != 0u, "the new owner's release never closed");
  done(rh);
  done(r1);
  done(r2);
  finish();
}

/* ===== a read served by a holder that is not the home ================== */

/* A holder with a writer serves a redirect and records its reader, and its
 * next release's round retires that reader's copy.  In the other order the
 * holder, with no writer, serves and then ships: the reader's bit rides the
 * trailer, and the next owner's first round retires the copy. */
static void serve_at_holder_then_round(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("serve_at_holder_then_round", 4u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *r;
  deliver(redirected(&r, R, X));
  int dl = find(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(dl >= 0 && served_word(X, 0u) == bit(R) && g_steps[IOL_BOUNCED] == 0,
       "a holder with a writer did not record the reader and serve it");
  deliver(dl);
  must(r->wakes == 1, "the reader was not served");
  turn(g_hold);
  must(find(MSG_DB_INV_INVALIDATE, (int)X, (int)R) >= 0 &&
           count_all(MSG_DB_INV_INVALIDATE) == 1 && served_word(X, 0u) == 0u,
       "the holder's next release did not target the reader it served");
  quiesce();
  must(g_hold->closed_at != 0u && INV_CACHE_RO(reader_word(R)) == INV_RO_IDLE,
       "the round did not retire the reader's copy before the release "
       "closed");
  done(r);
  struct fedt *r2;
  deliver(redirected(&r2, R, X));
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(r2->wakes == 1 && read_word(r2) == g_hold->value && served_has(X, R),
       "a holder with no writer did not serve the bytes it released");
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)X, (int)N);
  must(trailer_word(gr, 0u) == (bit(R) | bit(X)),
       "a reader the holder served did not ride its ship's trailer");
  migrate(X, N, TO_ACK);
  turn(w);
  must(find(MSG_DB_INV_INVALIDATE, (int)N, (int)R) >= 0 &&
           find(MSG_DB_INV_INVALIDATE, (int)N, (int)X) >= 0,
       "the next owner's round did not target the reader the trailer named");
  quiesce();
  must(w->closed_at != 0u, "the next owner's release never closed");
  done(r2);
  finish();
}

/* The block's create took no hold, so its home holds the write grant with no
 * writer and no bytes.  A read is served all the same, with a pointer to the
 * block's bytes, and its copy equals the holder's: no write came between. */
static void first_image_at_serve(void) {
  const unsigned int R = 1u, N = 2u;
  begin("first_image_at_serve", 3u, GUID_SIZED, SIZE);
  struct desc *h = mk_desc(HOME, ARTS_DB_INIT_CREATOR_HOME, HOME, g_size);
  arts_db_create_retract_creator_copy(h->db);
  atomic_store_explicit(&h->db->cache.writer_count, ARTS_GRANT_SEED_IDLE,
                        memory_order_relaxed);
  struct fedt *r = reader(R);
  int before = g_nmsg;
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  must(g_nmsg == before + 1 && g_msg[before].type == MSG_DB_INV_DELIVER &&
           g_msg[before].to == R && served_has(HOME, R),
       "a holder of a block nobody wrote did not record and serve the read");
  deliver(before);
  must(r->wakes == 1 && r->acq[0].ptr != NULL,
       "the reader of a block with bytes was handed no pointer");
  must(same_bytes(HOME, r->acq[0].ptr),
       "a copy served with no write in between differs from the holder's "
       "bytes");
  struct fedt *w = asks(N);
  int gr = need(MSG_DB_GRANT_RESPONSE, HOME, (int)N);
  must(trailer_word(gr, 0u) == (bit(R) | bit(HOME)),
       "the home's ship does not carry its list with its own rank");
  migrate(HOME, N, TO_ACK);
  must(w->wakes == 1 && memcmp(w->acq[0].ptr, r->acq[0].ptr, SIZE) == 0,
       "the grant did not carry the bytes the reader was served");
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "the new owner's release never closed");
  done(r);
  finish();
}

/* A block of size zero has no bytes to serve or to ship: a redirect is still
 * recorded and decided by the holder's writer count alone, served with no
 * payload on a non-zero count and returned to the home on zero, and no
 * buffer or landing is ever made. */
static void zero_size_migration(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("zero_size_migration", 4u, GUID_EMPTY, 0u);
  block(X);
  struct fedt *r0;
  int rd0 = redirected(&r0, R, X);
  must(REDIR(rd0)->rdzv.txid == 0u && REDIR(rd0)->rdzv.cookie == 0u,
       "a request of a block with no bytes advertised a landing");
  deliver(rd0);
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(r0->wakes == 1 && r0->acq[0].ptr == NULL && served_has(X, R),
       "a holder did not serve and record a read of a block with no bytes");
  turn(g_hold);
  quiesce();
  must(g_hold->closed_at != 0u && INV_CACHE_RO(reader_word(R)) == INV_RO_IDLE,
       "the round did not retire the reader's copy");
  done(r0);
  struct fedt *r;
  int rd = redirected(&r, R, X);
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)X, (int)N);
  must(RESP(gr)->rdzv_txid == 0u && RESP(gr)->data_size == 0u &&
           trailer_word(gr, 0u) == bit(X),
       "the ship of a block with no bytes is not its trailer alone");
  deliver(rd);
  int bn = find(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(served_has(X, R) && count_all(MSG_DB_INV_DELIVER) == 1 && bn >= 0 &&
           is_bounce(bn, R, 0u),
       "a redirect at a holder that shipped a block with no bytes was not "
       "recorded and returned by its writer count");
  deliver(bn);
  must(held_count() == 1, "the home did not hold the returned read");
  migrate(X, N, TO_CONFIRM);
  quiesce();
  must(r->wakes == 1 && r->acq[0].ptr == NULL && w->wakes == 1 &&
           served_has(N, R),
       "the new owner did not serve and record the redirected read");
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "the new owner's release never closed");
  done(r);
  must(g_bufs_made == 0,
       "a buffer or a landing was made for a block with no bytes");
  finish();
}

/* A run of one rank has no other copy and no transfer: a write half leaves
 * the version, opens no record, claims no round and sends nothing, and a
 * release's count-dropping edge runs inside the call. */
static void one_rank(void) {
  begin("one_rank", 1u, GUID_SIZED, SIZE);
  block(HOME);
  struct desc *h = the(HOME);
  uint64_t v0 = version_of(HOME);
  struct ctx c = enter(HOME, &g_hold->edt);
  arts_db_publish_created(&h->db->cache);
  leave(c);
  must(version_of(HOME) == v0 && g_hold->edt.q == NULL &&
           count_of(HOME) == ARTS_GRANT_SEED_HOLDING,
       "a publish on a run of one rank changed the block's state");
  wrote(g_hold);
  done(g_hold);
  must(g_hold->closed_at != 0u && g_hold->edt.q == NULL &&
           count_of(HOME) == ARTS_GRANT_SEED_IDLE && version_of(HOME) == v0,
       "a release on a run of one rank opened a record or bumped the version, "
       "or its edge did not run in the call");
  struct fedt *w = writer(HOME);
  struct fedt *r = reader(HOME);
  must(w->wakes == 1 && r->wakes == 1 &&
           count_of(HOME) == ARTS_GRANT_SEED_HOLDING,
       "the one rank's own grant did not serve its writer and its reader");
  turn(w);
  must(w->closed_at != 0u && w->edt.q == NULL &&
           count_of(HOME) == ARTS_GRANT_SEED_IDLE,
       "a second release on a run of one rank did not complete in its call");
  done(r);
  must(g_nmsg == 0 && g_steps[IOL_ROUND_CLAIMED] == 0 && round_word(HOME) == 0u,
       "a run of one rank sent a message or claimed a round");
  finish();
}

/* One migration on a run of `nranks` ranks, a reader `R` (0: none) served
 * before the ship: the trailer's words, the new owner's list, and the
 * targets of the new owner's first round. */
static void trailer_at(unsigned int nranks, unsigned int R) {
  const unsigned int X = 1u, N = nranks == 2u ? HOME : 2u;
  const unsigned int words = (nranks + 63u) / 64u;
  begin("trailer_words", nranks, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = NULL;
  if (R != 0u) {
    deliver(redirected(&r, R, X));
    pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
    must(r->wakes == 1, "the reader was not served");
  }
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  int gr = need(MSG_DB_GRANT_RESPONSE, (int)X, (int)N);
  for (unsigned int i = 0; i < words; i++) {
    uint64_t expect =
        (i == X / 64u ? bit(X) : 0u) | (R != 0u && i == R / 64u ? bit(R) : 0u);
    must(trailer_word(gr, i) == expect,
         "a word of the trailer is not the shipper's list with the shipper");
  }
  migrate(X, N, TO_ACK);
  for (unsigned int i = 0; i < words; i++) {
    uint64_t expect =
        (i == X / 64u ? bit(X) : 0u) | (R != 0u && i == R / 64u ? bit(R) : 0u);
    must(served_word(N, i) == expect,
         "a word of the new owner's list is not the trailer's");
  }
  turn(w);
  if (R >= 64u) {
    must(find(MSG_DB_INV_INVALIDATE, (int)N, (int)R) >= 0,
         "the new owner's round did not target a reader in the list's "
         "second word");
  } else if (R != 0u) {
    must(find(MSG_DB_INV_INVALIDATE, (int)N, (int)R) >= 0,
         "the new owner's round did not target the reader the trailer "
         "named");
  }
  must(find(MSG_DB_INV_INVALIDATE, (int)N, (int)X) >= 0 &&
           count_all(MSG_DB_INV_INVALIDATE) == (R != 0u ? 2 : 1),
       "the new owner's round did not target the ex-holder, or targeted a "
       "rank its list does not name");
  quiesce();
  must(w->closed_at != 0u, "the new owner's release never closed");
  if (r != NULL) {
    done(r);
  }
  settle();
}

/* The trailer is one rank word per 64 ranks of the run whatever the list
 * holds: one word on 2 and on 4 ranks, two on 128, where a reader named in
 * the second word rides the trailer and is a target of the new owner's
 * round. */
static void trailer_words(void) {
  trailer_at(2u, 0u);
  trailer_at(4u, 3u);
  trailer_at(128u, 100u);
  printf("ok   %s\n", g_scenario);
}

/* A move on 128 ranks, by hand but for the arm's own steps: the list travels in
 * two words.  X, which gives, served readers in both words, the taker among
 * them; one more read, of a rank in the second word, reaches X between the
 * exchanges of the two (without the hooks: after both).  It finds no count, so
 * it goes back whether or not the trailer has its bit; the home holds it for
 * MOVED and sends it to the taker.  The taker's list has every reader and X,
 * and not itself, and its EDT's round retires their copies. */
static int g_crossing;
static void read_crosses(void) { deliver(g_crossing); }
static void moved_list(void) {
  enum { X = 1, N = 70, R = 3, S = 100, Q = 120 };
  begin("moved_list", 128u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r[3];
  const unsigned int who[3] = {N, R, S};
  for (int i = 0; i < 3; i++) {
    deliver(redirected(&r[i], who[i], X));
    pass(MSG_DB_INV_DELIVER, X, (int)who[i]);
  }
  struct fedt *q;
  g_crossing = redirected(&q, Q, X);
  struct fedt *e = writer(X);
  must(e->wakes == 1 && arts_db_grant_close(&the(X)->db->cache),
       "the holder's sole writer did not run and close its word");

  struct arts_msg_move_right_s right;
  memset(&right, 0, sizeof(right));
  uint64_t trailer[2] = {0u, 0u};
  struct ctx c = enter(X, NULL);
#ifdef ARTS_DEBUG_INJECTION
  g_fuzz_seam = read_crosses;
  const uint64_t crossed = bit(Q);
#else
  const uint64_t crossed = 0u;
#endif
  const uint64_t size = arts_db_move_give(the(X)->db, N, &right, trailer);
  leave(c);
#ifndef ARTS_DEBUG_INJECTION
  read_crosses();
#endif
  must(size == sizeof(trailer) && arts_db_move_trailer_max() == size &&
           right.flags == ARTS_MOVE_OWN && right.number == 1u,
       "the give is not one rank word per 64 ranks with the next number");
  must(trailer[0] == (bit(X) | bit(R)) &&
           trailer[1] == (bit(N) | bit(S) | crossed),
       "a word of the travelling list is not the giver's with the giver");
  must(count_of(X) == 0u && served_word(X, 0u) == 0u &&
           served_word(X, 1u) == (crossed != 0u ? 0u : bit(Q)),
       "the give left the right, or a bit it took");
  must(find(MSG_DB_INV_DELIVER, X, Q) < 0 && is_bounce(bounce_of(Q), Q, 0u),
       "a read that met the emptied word was served, or not returned");

  /* The EDT is on N from here. */
  drop_slot(e);
  e->rank = N;
  e->wakes = 0;
  struct arts_move_in_s in;
  memset(&in, 0, sizeof(in));
  in.mode = DB_MODE_RW;
  in.giver = X;
  in.db_guid = g_guid;
  in.size = SIZE;
  in.edt = &e->edt;
  in.db = arts_shared_copy(the(N)->cb);
  in.right = right;
  in.right.trailer_size = (uint32_t)size;
  in.trailer = arts_malloc(size);
  memcpy(in.trailer, trailer, size);
  g_told = NULL;
  g_answered = 0u;
  c = enter(N, NULL);
  arts_db_move_install(&in);
  leave(c);
  must(g_told == &in &&
           count_of(N) == (ARTS_GRANT_OWN | ARTS_GRANT_CLOSED | 1u),
       "the taker's word is not the right and one hold, closed");
  must(served_word(N, 0u) == trailer[0] &&
           served_word(N, 1u) == (bit(S) | crossed),
       "the taker's list is not the travelling one less itself");
  deliver(bounce_of(Q));
  must(held_count() == 1, "the home did not hold the returned read");

  struct arts_msg_db_moved_packet_s moved;
  memset(&moved, 0, sizeof(moved));
  moved.header.rank = N;
  moved.db_guid = g_guid;
  moved.in = (uint64_t)(uintptr_t)&in;
  moved.from = X;
  moved.number = right.number;
  c = enter(HOME, NULL);
  arts_db_move_home(the(HOME)->db, &moved);
  leave(c);
  must(g_answered == N + 1u && holder_word() == hw(N, 1u) && held_count() == 0,
       "the home did not name the taker, send the held read on and answer");
  pass(MSG_DB_INV_REDIRECT, HOME, N);
  pass(MSG_DB_INV_DELIVER, N, Q);
  must(q->wakes == 1 && served_has(N, Q),
       "the taker did not serve the read, or does not list its reader");
  const struct arts_msg_move_landing_s none = {0u, 0u, 0u};
  c = enter(N, NULL);
  arts_db_move_answered(&in, &none);
  arts_db_acquire_account(&e->edt);
  leave(c);
  must(count_of(N) == ARTS_GRANT_SEED_HOLDING, "the answer did not open the "
                                               "word");
  turn(e);
  must(count_all(MSG_DB_INV_INVALIDATE) == 4 &&
           find(MSG_DB_INV_INVALIDATE, N, X) >= 0 &&
           find(MSG_DB_INV_INVALIDATE, N, R) >= 0 &&
           find(MSG_DB_INV_INVALIDATE, N, S) >= 0 &&
           find(MSG_DB_INV_INVALIDATE, N, Q) >= 0,
       "the EDT's round did not target every reader and the giver");
  quiesce();
  must(e->closed_at != 0u, "the moved EDT's release never closed");
  for (int i = 0; i < 3; i++) {
    done(r[i]);
  }
  done(q);
  finish();
}

/* A right that comes with an EDT, which no request of its rank asked for, while
 * that rank's INVALIDATE is between its ack and the end of its frame: the bytes
 * that came stay, and the giver's copy goes at the moved EDT's round. */
static struct fedt *g_moved;
static struct arts_move_in_s g_in;
static void right_moves_in(void) {
  enum { X = 1, N = 3 };
  quiesce(); /* the round ends, and with it its release's hold */
  struct fedt *e = g_moved = writer(X);
  must(e->wakes == 1 && arts_db_grant_close(&the(X)->db->cache),
       "the holder's sole writer did not run and close its word");
  struct arts_rdzv_landing_s to;
  struct ctx c = enter(N, NULL);
  struct arts_db_buffer_s *landing = arts_db_buf_landing_alloc(SIZE, &to);
  arts_db_buf_held(landing, g_guid);
  leave(c);
  memcpy(landing->data, e->acq[0].ptr, SIZE);
  memset(&g_in, 0, sizeof(g_in));
  uint64_t trailer[1] = {0u};
  c = enter(X, NULL);
  const uint64_t size = arts_db_move_give(the(X)->db, N, &g_in.right, trailer);
  leave(c);
  drop_slot(e);
  e->rank = N;
  e->wakes = 0;
  g_in.mode = DB_MODE_RW;
  g_in.giver = X;
  g_in.db_guid = g_guid;
  g_in.size = SIZE;
  g_in.edt = &e->edt;
  g_in.db = arts_shared_copy(the(N)->cb);
  g_in.right.trailer_size = (uint32_t)size;
  g_in.trailer = arts_malloc(size);
  memcpy(g_in.trailer, trailer, size);
  g_in.landing = landing;
  c = enter(N, NULL);
  arts_db_move_install(&g_in);
  leave(c);
}
static void retire_meets_a_moved_right(void) {
  const unsigned int X = 1u, N = 3u;
  begin("retire_meets_a_moved_right", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  for (int late = 0; late < 2; late++) {
#ifndef ARTS_DEBUG_INJECTION
    if (late != 0) {
      break; /* the window inside the retire is a fuzz point */
    }
#endif
    struct fedt *r = reader(N);
    quiesce();
    done(r);
    struct fedt *w = writer(X);
    quiesce();
    turn(w);
    int inv = need(MSG_DB_INV_INVALIDATE, (int)X, (int)N);
    if (late == 0) {
      g_on_send_type = MSG_DB_INV_INVALIDATE_ACK;
      g_on_send = right_moves_in;
    }
#ifdef ARTS_DEBUG_INJECTION
    else {
      g_fuzz_seam = right_moves_in;
    }
#endif
    deliver(inv);
    struct fedt *e = g_moved;
    must(holds_buffer(N) && same_bytes(N, e->acq[0].ptr) &&
             word_at(e->acq[0].ptr) == w->value,
         "the retire of a dead copy took the bytes that came with an EDT");
    struct arts_msg_db_moved_packet_s moved;
    memset(&moved, 0, sizeof(moved));
    moved.header.rank = N;
    moved.db_guid = g_guid;
    moved.in = (uint64_t)(uintptr_t)&g_in;
    moved.from = X;
    moved.number = g_in.right.number;
    struct ctx c = enter(HOME, NULL);
    arts_db_move_home(the(HOME)->db, &moved);
    leave(c);
    const struct arts_msg_move_landing_s none = {0u, 0u, 0u};
    c = enter(N, NULL);
    arts_db_move_answered(&g_in, &none);
    arts_db_acquire_account(&e->edt);
    leave(c);
    turn(e);
    quiesce();
    must(e->closed_at != 0u && !holds_buffer(X) && holds_buffer(N),
         "the giver's copy outlived the moved EDT's round");
  }
  finish();
}

/* The holder's number is 15 bits.  The word stands at number 0x7ffe: the
 * next CONFIRM stores 0x7fff, which a redirect carries and a bounce echoes
 * in bits 15..1 of its flags, and the home holds that bounce; the CONFIRM
 * after it stores number 0 with nothing carried into the rank or above the
 * number, and the home holds a bounce that echoes 0; a bounce sent under
 * 0x7fff that arrives when its holder is named again under a later number is
 * redirected at once. */
static void number_wrap(void) {
  const unsigned int X = 1u, N = 2u, R = 3u, R2 = 4u, R3 = 5u;
  begin("number_wrap", 6u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  atomic_store_explicit(&the(HOME)->db->rw_holder, hw(X, 0x7ffeu),
                        memory_order_relaxed);
  atomic_store_explicit(&the(X)->db->cache.tenure, 0x7ffeu,
                        memory_order_relaxed);
  struct fedt *wn = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  migrate(X, N, TO_ACK);
  must(holder_word() == hw(N, 0x7fffu) && wn->wakes == 1,
       "the CONFIRM's flip did not advance the holder's number by one");
  struct fedt *r, *r3;
  int rda = redirected(&r, R, N);
  int rdb = redirected(&r3, R3, N);
  must(REDIR(rda)->number == 0x7fffu && REDIR(rdb)->number == 0x7fffu,
       "a redirect does not carry the holder word's number");
  struct fedt *wx = asks(X);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)N);
  turn(wn);
  pass(MSG_DB_INV_INVALIDATE, (int)N, (int)X);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)X, (int)N);
  must(wn->closed_at != 0u && find(MSG_DB_GRANT_RESPONSE, (int)N, (int)X) >= 0,
       "the holder's last release did not close and ship");
  deliver(rda);
  deliver(rdb);
  int bna = bounce_of(R), bnb = bounce_of(R3);
  must(REQ(bna)->flags == 0xffffu && REQ(bnb)->flags == 0xffffu,
       "a bounce does not echo its redirect's number in bits 15..1 of its "
       "flags");
  deliver(bna);
  must(g_steps[IOL_HELD] == 1 && g_steps[IOL_STALE] == 0 && held_count() == 1,
       "a bounce of the current tenure was not held: its echo is not its "
       "redirect's number");
  migrate(N, X, TO_CONFIRM);
  must(holder_word() == X,
       "a CONFIRM at the largest number did not store number 0 and the new "
       "holder's rank alone");
  int rdc = find(MSG_DB_INV_REDIRECT, HOME, (int)X);
  must(rdc >= 0 && REDIR(rdc)->number == 0u && REDIR(rdc)->requester == R &&
           held_count() == 0,
       "the CONFIRM did not redirect the held read with number 0");
  pass(MSG_DB_GRANT_CONFIRM_ACK, HOME, (int)X);
  deliver(rdc);
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(r->wakes == 1 && wx->wakes == 1, "the read was not served after the "
                                        "wrap");
  /* A tenure numbered 0 again. */
  struct fedt *r2;
  int rdd = redirected(&r2, R2, X);
  must(REDIR(rdd)->number == 0u, "a redirect after the wrap does not carry "
                                 "number 0");
  struct fedt *wn2 = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  turn(wx);
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)N);
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)N, (int)X);
  pass(MSG_DB_INV_INVALIDATE_ACK, (int)R, (int)X);
  must(wx->closed_at != 0u, "the holder's release never closed");
  deliver(rdd);
  int bnd = bounce_of(R2);
  must(REQ(bnd)->flags == 0x0001u, "a bounce of a tenure numbered 0 does not "
                                   "echo 0");
  deliver(bnd);
  must(g_steps[IOL_HELD] == 2 && g_steps[IOL_STALE] == 0 && held_count() == 1,
       "after the wrap, a bounce of the current tenure was not held");
  migrate(X, N, TO_CONFIRM);
  must(holder_word() == hw(N, 1u) && held_count() == 0,
       "the CONFIRM after the wrap did not advance the number and drain");
  int before = g_nmsg;
  deliver(bnb);
  must(g_steps[IOL_STALE] == 1 && g_steps[IOL_HELD] == 2 && held_count() == 0 &&
           g_nmsg == before + 1 && g_msg[before].type == MSG_DB_INV_REDIRECT &&
           g_msg[before].to == N && REDIR(before)->number == 1u &&
           REDIR(before)->requester == R3,
       "a bounce the holder sent under the largest number was held when the "
       "word named it again under a later one");
  quiesce();
  must(r2->wakes == 1 && r3->wakes == 1 && wn2->wakes == 1,
       "a read was left unserved");
  turn(wn2);
  quiesce();
  must(wn2->closed_at != 0u, "the last release never closed");
  done(r);
  done(r2);
  done(r3);
  finish();
}

#if WALKS
/* ===== the teardown's walk and sweep =================================== */

static char g_walk_claimed[sizeof(g_walk_out)];
static void walk_at_claim(void) { strcpy(g_walk_claimed, walk(1u, 0u)); }

/* The round of the rank that holds the write grant is on that rank's cache,
 * home or not.  Held and unarmed with every thread stopped it has lost its
 * holder, and the walk reports it; armed and held, its acks may still have
 * been in flight, and the walk reports nothing; armed and not held is a
 * state no transition leaves, and the walk reports it.  The teardown's sweep
 * drops the count of an armed round whose ack the shutdown cut. */
static void walk_armed_round(void) {
  const unsigned int X = 1u, R = 2u;
  begin("walk_armed_round", 3u, GUID_SIZED, SIZE);
  block(X);
  struct fedt *r;
  deliver(redirected(&r, R, X));
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  g_step_hook[IOL_ROUND_CLAIMED] = walk_at_claim;
  turn(g_hold);
  must(strstr(g_walk_claimed, "round held with no thread to end it") != NULL,
       "the walk did not report a round held with no thread on a rank that "
       "is not the home");
  must(acks_out(X) == 1u && round_word(X) != 0u,
       "the release did not leave its round armed");
  const char *out = walk(X, 0u);
  must(strstr(out, "round held") == NULL &&
           strstr(out, "round armed") == NULL &&
           strstr(out, "QUIESCENCE-DEBUG: 0 violation(s)") != NULL,
       "the walk reported an armed round whose ack may still be in flight");
  uintptr_t held = round_word(X);
  atomic_store_explicit(&the(X)->db->cache.round.round_queue, (uintptr_t)0,
                        memory_order_relaxed);
  out = walk(X, 0u);
  atomic_store_explicit(&the(X)->db->cache.round.round_queue, held,
                        memory_order_relaxed);
  must(strstr(out, "round armed with 1 acks but not held") != NULL,
       "the walk did not report a round armed and not held");
  /* The shutdown cuts the round's ack: the queue's sweep releases the
   * record's pin and its count on the EDT, and the descriptor's sweep the
   * armed round's count. */
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
  g_msg[need(MSG_DB_INV_INVALIDATE_ACK, (int)R, (int)X)].delivered = true;
  struct ctx c = enter(X, NULL);
  arts_edt_queue_sweep(g_hold->edt.q);
  arts_db_sweep_open_items(the(X)->db, the(X)->cb);
  leave(c);
  /* An EDT the end abandoned keeps its runnable phase's count until the
   * process ends; the unit drops it. */
  arts_shared_ptr_t h = g_hold->edt.self_cb;
  arts_shared_release(&h);
  done(r);
  finish();
}

/* A read the home holds is explained while the shipment it was held for is
 * under way (the holder word still reads the word it was held at), even
 * after an end that left the home's rank quiescent: the end can cut a
 * migration between two other ranks.  Once the word has moved on, a CONFIRM
 * came and its drain missed the read, and after a quiescent end the walk
 * reports it.  After a shutdown that left work undone it reports nothing. */
static void walk_bounced(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("walk_bounced", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r;
  int rd = redirected(&r, R, X);
  struct fedt *w = asks(N);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, (int)X);
  deliver(rd);
  pass(MSG_DB_INV_REQUEST, (int)X, HOME);
  must(held_count() == 1, "the home did not hold the returned read");
  /* A quiescent end with no violation prints no summary. */
  const char *out = walk(HOME, 0u);
  must(strstr(out, "returned read") == NULL &&
           strstr(out, "QUIESCENCE-DEBUG:") == NULL,
       "the walk reported a held read whose shipment is under way");
  /* The word moved on with no drain: a CONFIRM's flip whose drain missed
   * the read. */
  unsigned int held_at = holder_word();
  atomic_store_explicit(&the(HOME)->db->rw_holder,
                        hw(N, ((held_at >> 16) + 1u) & 0x7fffu),
                        memory_order_relaxed);
  out = walk(HOME, 0u);
  must(strstr(out, "home holds a returned read after a quiescent shutdown") !=
               NULL &&
           strstr(out, "QUIESCENCE-DEBUG: 1 violation(s)") != NULL,
       "the walk did not report a held read with no shipment under way after "
       "a quiescent end");
  out = walk(HOME, 1u);
  must(strstr(out, "returned read") == NULL &&
           strstr(out, "QUIESCENCE-DEBUG: 0 violation(s)") != NULL,
       "the walk reported a held read after a shutdown that left work "
       "undone");
  atomic_store_explicit(&the(HOME)->db->rw_holder, held_at,
                        memory_order_relaxed);
  migrate(X, N, TO_ACK);
  quiesce();
  must(r->wakes == 1 && w->wakes == 1, "the held read was not served");
  turn(w);
  quiesce();
  done(r);
  finish();
}

/* A word closed by an EDT whose hold went into transit is opened or emptied
 * before a quiescent end, so the walk reports one that rests closed, as it
 * reports an order the home still keeps; after a
 * shutdown that left work undone the message that opens it may have been cut,
 * and it reports nothing. */
static void walk_transit(void) {
  const unsigned int X = 1u;
  begin("walk_transit", 3u, GUID_SIZED, SIZE);
  block(X);
  must(arts_db_grant_close(&the(X)->db->cache), "a sole hold was not closed");
  const char *out = walk(X, 0u);
  must(strstr(out, "rests closed after a quiescent shutdown") != NULL,
       "the walk did not report a closed word after a quiescent end");
  out = walk(X, 1u);
  must(strstr(out, "rests closed") == NULL &&
           strstr(out, "QUIESCENCE-DEBUG: 0 violation(s)") != NULL,
       "the walk reported a closed word after a shutdown that left work "
       "undone");
  struct ctx c = enter(X, NULL);
  arts_db_grant_reopen(&the(X)->db->cache);
  leave(c);
  creator_releases();
  /* An order that came back waits at the home for the holder's next name. */
  struct arts_db_kept_order_s kept = {.new_owner = X, .number = 1u};
  atomic_store_explicit(&the(HOME)->db->kept_order, &kept,
                        memory_order_relaxed);
  out = walk(HOME, 0u);
  must(strstr(out, "home keeps an order returned under number 1") != NULL,
       "the walk did not report a kept order whose holder's name moved on");
  kept.number = 0u;
  out = walk(HOME, 0u);
  must(strstr(out, "home keeps an order") == NULL,
       "the walk reported a kept order that waits for the holder's next name");
  atomic_store_explicit(&the(HOME)->db->kept_order,
                        (struct arts_db_kept_order_s *)NULL,
                        memory_order_relaxed);
  finish();
}

/* A home named the holder while its word holds nothing: explained only where
 * the right left it with an EDT, in the tenure the name still has. */
static void walk_right_left(void) {
  begin("walk_right_left", 2u, GUID_SIZED, SIZE);
  block(HOME);
  struct arts_db_cache_s *cache = &the(HOME)->db->cache;
  creator_releases();
  atomic_store_explicit(&cache->writer_count, 0u, memory_order_relaxed);
  const char *const lost = "is named the holder but its word holds nothing";
  must(strstr(walk(HOME, 0u), lost) != NULL,
       "the walk did not report a lost right");
  atomic_store_explicit(&cache->tenure, ARTS_DB_TENURE_LEFT | 1u,
                        memory_order_relaxed);
  must(strstr(walk(HOME, 0u), lost) != NULL,
       "the walk took an earlier tenure's move for this one's");
  /* An order the home sent to itself and kept waits for the same news. */
  struct arts_db_kept_order_s kept = {.new_owner = 1u, .number = 0u};
  atomic_store_explicit(&the(HOME)->db->kept_order, &kept,
                        memory_order_relaxed);
  const char *const keeps = "home keeps an order returned under number 0";
  must(strstr(walk(HOME, 0u), keeps) != NULL,
       "the walk did not report an order kept where the right never left");
  atomic_store_explicit(&cache->tenure, ARTS_DB_TENURE_LEFT,
                        memory_order_relaxed);
  const char *out = walk(HOME, 0u);
  must(strstr(out, lost) == NULL && strstr(out, keeps) == NULL,
       "the walk reported a right that left with an EDT, or its order");
  atomic_store_explicit(&the(HOME)->db->kept_order,
                        (struct arts_db_kept_order_s *)NULL,
                        memory_order_relaxed);
  atomic_store_explicit(&cache->tenure, 0u, memory_order_relaxed);
  atomic_store_explicit(&cache->writer_count, ARTS_GRANT_SEED_IDLE,
                        memory_order_relaxed);
  finish();
}
#endif /* WALKS */

/* ===== a retired copy gives up its bytes =============================== */

/* `w`'s whole turn on a rank that asks for the right, and its round's end. */
static void whole_turn(struct fedt *w) {
  quiesce();
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "a release never closed");
}

/* The three ways a copy dies: a valid one, a former holder's that came with the
 * right alone, and that of a fetch the round marked.  Each rank's slot is empty
 * once its ack is out, an EDT that still reads keeps its bytes, and a rank that
 * reads again is given the newest. */
static void retired_copies_go(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("retired_copies_go", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = reader(R);
  quiesce();
  const uint64_t old = read_word(r);
  /* The next owner's round: the reader's copy, which an EDT holds, and the
   * creator's. */
  struct fedt *w = writer(N);
  whole_turn(w);
  must(!holds_buffer(R) && !holds_buffer(X) && holds_buffer(N),
       "a round left a dead copy's buffer in its slot, or took the holder's");
  must(read_word(r) == old, "an EDT lost the bytes it holds");
  must(g_bufs_live == 2, "a dead copy nobody reads was kept");
  done(r);
  must(g_bufs_live == 1, "the last reader's end did not free its bytes");
  /* N's copy came with the right alone: its word is idle when X's round
   * comes. */
  must(INV_CACHE_RO(reader_word(N)) == INV_RO_IDLE,
       "the scenario's former holder has a valid copy");
  whole_turn(writer(X));
  must(!holds_buffer(N) && g_bufs_live == 1,
       "a former holder kept its dead copy");
  /* A fetch whose reply is out when the round comes. */
  r = reader(R);
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  pass(MSG_DB_INV_REDIRECT, HOME, (int)X);
  int dl = need(MSG_DB_INV_DELIVER, (int)X, (int)R);
  w = writer(X);
  turn(w);
  pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
  must(INV_CACHE_RO(reader_word(R)) == INV_RO_REQ_KILL && w->closed_at == 0u,
       "the round did not mark the fetch");
  deliver(dl);
  quiesce();
  must(r->wakes == 1 && w->closed_at != 0u && !holds_buffer(R),
       "a marked fetch's copy outlived its one serve");
  done(r);
  must(g_bufs_live == 1, "a marked fetch's bytes outlived its reader");
  r = reader(R);
  quiesce();
  must(r->wakes == 1 && read_word(r) == w->value,
       "a rank whose copy went was not given the newest bytes");
  done(r);
  finish();
}

/* ONLY the buffer that died: behind the ack the round ends and the rank fetches
 * again before its INVALIDATE's frame goes on. */
static struct fedt *g_again;
static void reads_again(void) {
  g_again = reader(3u);
  quiesce();
  must(g_again->wakes == 1, "the new fetch was not answered");
}
static void retire_meets_a_new_copy(void) {
  const unsigned int X = 1u, R = 3u;
  begin("retire_meets_a_new_copy", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  for (int late = 0; late < 2; late++) {
#ifndef ARTS_DEBUG_INJECTION
    if (late != 0) {
      break; /* the window inside the retire is a fuzz point */
    }
#endif
    struct fedt *r = reader(R);
    quiesce();
    done(r);
    struct fedt *w = writer(X);
    turn(w);
    int inv = need(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
    if (late == 0) {
      g_on_send_type = MSG_DB_INV_INVALIDATE_ACK;
      g_on_send = reads_again;
    }
#ifdef ARTS_DEBUG_INJECTION
    else {
      g_fuzz_seam = reads_again;
    }
#endif
    deliver(inv);
    must(holds_buffer(R) && same_bytes(R, g_again->acq[0].ptr),
         "the retire of a dead copy took the one that came after it");
    r = reader(R);
    must(r->wakes == 1 && read_word(r) == w->value,
         "a valid copy did not answer with its bytes");
    done(r);
    done(g_again);
    quiesce();
    whole_turn(writer(X));
  }
  finish();
}

/* A reader served behind a release's step and named by that release's round has
 * the round's own bytes, and its write request says so: the right then comes
 * without bytes, whichever of the request and the INVALIDATE was first. */
static struct fedt *g_late_reader;
static void reads_the_new_bytes(void) {
  g_late_reader = reader(3u);
  pass(MSG_DB_INV_REQUEST, 3, HOME);
  pass(MSG_DB_INV_REDIRECT, HOME, 1);
  pass(MSG_DB_INV_DELIVER, 1, 3);
}
static void current_copy_keeps_bytes(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("current_copy_keeps_bytes", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  for (int first = 0; first < 2; first++) {
    struct fedt *r = reader(N);
    quiesce();
    done(r);
    struct fedt *w = writer(X);
    quiesce();
    g_step_hook[IOL_ROUND_CLAIMED] = reads_the_new_bytes;
    turn(w);
    done(g_late_reader);
    struct fedt *next = NULL;
    if (first != 0) {
      next = writer(R);
    }
    pass(MSG_DB_INV_INVALIDATE, (int)X, (int)R);
    if (first == 0) {
      next = writer(R);
    }
    quiesce();
    must(next->wakes == 1 && read_word(next) == w->value,
         "a writer was given a buffer without the newest bytes");
    turn(next);
    quiesce();
  }
  finish();
}

/* A former holder answers another rank's read: it finds the right here, and
 * before it loads its buffer the right leaves, the next owner writes, and that
 * release's round retires this rank's copy.  The read goes back to the home and
 * is served by the new holder. */
static struct fedt *g_next;
static void right_leaves_and_copy_goes(void) {
  g_next = writer(2u);
  pass(MSG_DB_GRANT_REQUEST, 2, HOME);
  pass(MSG_DB_GRANT_INVALIDATE, HOME, 1);
  migrate(1u, 2u, TO_ACK);
  turn(g_next);
  pass(MSG_DB_INV_INVALIDATE, 2, 1);
  must(!holds_buffer(1u), "the round left the former holder's copy");
}
static void serve_finds_no_bytes(void) {
  const unsigned int X = 1u, N = 2u, R = 3u;
  begin("serve_finds_no_bytes", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = reader(R);
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  g_step_hook[IOL_SERVE] = right_leaves_and_copy_goes;
  pass(MSG_DB_INV_REDIRECT, HOME, (int)X);
  must(g_step_hook[IOL_SERVE] == NULL, "the window never opened");
  must(find(MSG_DB_INV_DELIVER, (int)X, (int)R) < 0,
       "a rank without bytes answered a read");
  quiesce();
  must(r->wakes == 1 && g_next->closed_at != 0u &&
           read_word(r) == g_next->value && g_steps[IOL_STALE] == 1,
       "the read was not sent on to the new holder at once");
  (void)N;
  done(r);
  finish();
}

#ifdef ARTS_DEBUG_INJECTION
/* A reader that found a valid copy, which a round retired before the reader
 * loads the buffer: it fetches. */
static void copy_goes(void) {
  quiesce();
  must(!holds_buffer(3u), "the round left the dead copy");
}
static void local_reader_finds_no_bytes(void) {
  const unsigned int X = 1u, R = 3u;
  begin("local_reader_finds_no_bytes", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = reader(R);
  quiesce();
  done(r);
  struct fedt *w = writer(X);
  turn(w);
  must(INV_CACHE_RO(reader_word(R)) == INV_RO_VALID && pending() == 1,
       "the scenario's reader rank has no valid copy, or no round is under "
       "way");
  g_fuzz_seam = copy_goes;
  r = reader(R);
  must(g_fuzz_seam == NULL && r->wakes == 0 &&
           INV_CACHE_RO(reader_word(R)) == INV_RO_REQ,
       "a reader whose copy went did not fetch");
  quiesce();
  must(r->wakes == 1 && read_word(r) == w->value,
       "the fetch did not bring the newest bytes");
  done(r);
  finish();
}

/* A round's INVALIDATE between a reply's load of its bytes and its close marks
 * the fetch: the readers get the bytes, the ack follows, the copy goes. */
static void round_before_the_close(void) {
  g_next = writer(1u);
  turn(g_next);
  pass(MSG_DB_INV_INVALIDATE, 1, 3);
  must(INV_CACHE_RO(reader_word(3u)) == INV_RO_REQ_KILL &&
           find(MSG_DB_INV_INVALIDATE_ACK, 3, 1) < 0,
       "the round did not mark the fetch, or was answered before its close");
}
/* Right behind the close it retires the copy before a reader is served. */
static void round_behind_the_close(void) {
  if (INV_CACHE_RO(reader_word(3u)) != INV_RO_VALID) {
    g_fuzz_seam = round_behind_the_close; /* the fetch is still out */
    return;
  }
  g_next = writer(1u);
  turn(g_next);
  quiesce();
  must(g_next->closed_at != 0u && !holds_buffer(3u),
       "the round did not retire the new copy");
}
static void chain_keeps_its_bytes(void) {
  const unsigned int X = 1u, R = 3u;
  begin("chain_keeps_its_bytes", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  uint64_t old = g_hold->value;
  for (int behind = 0; behind < 2; behind++) {
    struct fedt *r[3];
    for (int i = 0; i < 3; i++) {
      r[i] = reader(R);
    }
    pass(MSG_DB_INV_REQUEST, (int)R, HOME);
    pass(MSG_DB_INV_REDIRECT, HOME, (int)X);
    g_fuzz_seam = behind != 0 ? round_behind_the_close : round_before_the_close;
    pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
    must(g_fuzz_seam == NULL, "the window never opened");
    quiesce();
    must(g_next->closed_at != 0u && !holds_buffer(R),
         "the copy outlived its round");
    for (int i = 0; i < 3; i++) {
      must(r[i]->wakes == 1 && read_word(r[i]) == old,
           "a reader of the reply was not given the bytes it brought");
      done(r[i]);
    }
    must(g_bufs_live == 1, "the reply's bytes outlived its readers");
    old = g_next->value;
  }
  finish();
}

/* Between a reply's load and its close the rank's own writer comes, writes
 * and releases, and the right goes on; then a reader, ordered after that
 * release, parks on the fetch still out: the reply's close takes it, and it
 * reads the write. */
static struct fedt *g_late;
static void write_before_the_close(void) {
  struct fedt *w = writer(3u);
  quiesce();
  turn(w);
  quiesce();
  must(w->closed_at != 0u, "the write's release never closed");
  g_next = writer(2u);
  quiesce();
  must(g_next->wakes == 1 && count_of(3u) == 0u, "the right did not go on");
  g_late = reader(3u);
  must(g_late->wakes == 0 && g_late->floor == w->value,
       "the late reader did not park behind the write's release");
}
static void parks_before_the_close(void) {
  const unsigned int X = 1u, R = 3u;
  begin("parks_before_the_close", 4u, GUID_SIZED, SIZE);
  block(X);
  creator_releases();
  struct fedt *r = reader(R);
  pass(MSG_DB_INV_REQUEST, (int)R, HOME);
  pass(MSG_DB_INV_REDIRECT, HOME, (int)X);
  g_fuzz_seam = write_before_the_close;
  pass(MSG_DB_INV_DELIVER, (int)X, (int)R);
  must(r->wakes == 1 && g_late->wakes == 1 &&
           read_word(g_late) >= g_late->floor,
       "a reader parked before the close was not served by it");
  turn(g_next);
  quiesce();
  done(r);
  done(g_late);
  finish();
}
#endif

/* ---- the scenarios, by name ---- */

static const struct {
  const char *name;
  void (*run)(void);
} g_scenarios[] = {
    {"crossing_read", crossing_read},
    {"retired_copies_go", retired_copies_go},
    {"retire_meets_a_new_copy", retire_meets_a_new_copy},
    {"current_copy_keeps_bytes", current_copy_keeps_bytes},
    {"serve_finds_no_bytes", serve_finds_no_bytes},
#ifdef ARTS_DEBUG_INJECTION
    {"local_reader_finds_no_bytes", local_reader_finds_no_bytes},
    {"chain_keeps_its_bytes", chain_keeps_its_bytes},
    {"parks_before_the_close", parks_before_the_close},
#endif
    {"redirect_after_ship", redirect_after_ship},
    {"ship_trailer", ship_trailer},
    {"aba_stale_bounce", aba_stale_bounce},
    {"round_queue_armed", round_queue_armed},
    {"kill_marked_owed_ack", kill_marked_owed_ack},
    {"kill_marked_between_halves", kill_marked_between_halves},
    {"invalidated_after_halves", invalidated_after_halves},
    {"confirm_drain_order", confirm_drain_order},
    {"confirm_last_access", confirm_last_access},
    {"bounce_meets_confirm", bounce_meets_confirm},
    {"bounce_at_destroy", bounce_at_destroy},
    {"bounce_finds_no_block", bounce_finds_no_block},
    {"hop_miss", hop_miss},
    {"round_meets_on_owner", round_meets_on_owner},
    {"round_entry_order", round_entry_order},
    {"nothing_to_retire", nothing_to_retire},
    {"publish_behind_open_record", publish_behind_open_record},
    {"order_meets_closed_word", order_meets_closed_word},
#ifdef ARTS_DEBUG_INJECTION
    {"round_ends_in_the_decision", round_ends_in_the_decision},
    {"read_served_in_the_decision", read_served_in_the_decision},
    {"list_before_round", list_before_round},
#endif
    {"home_own_read", home_own_read},
    {"serve_at_holder_then_round", serve_at_holder_then_round},
    {"first_image_at_serve", first_image_at_serve},
    {"zero_size_migration", zero_size_migration},
    {"one_rank", one_rank},
    {"trailer_words", trailer_words},
    {"moved_list", moved_list},
    {"retire_meets_a_moved_right", retire_meets_a_moved_right},
    {"number_wrap", number_wrap},
#if WALKS
    {"walk_armed_round", walk_armed_round},
    {"walk_bounced", walk_bounced},
    {"walk_transit", walk_transit},
    {"walk_right_left", walk_right_left},
#endif
};
#define NSCENARIOS ((int)(sizeof(g_scenarios) / sizeof(g_scenarios[0])))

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
  for (int a = 1; a < argc; a++) {
    bool known = false;
    for (int s = 0; s < NSCENARIOS; s++) {
      known = known || strcmp(argv[a], g_scenarios[s].name) == 0;
    }
    if (!known) {
      g_scenario = argv[a];
      fail("no scenario of that name");
    }
  }
  for (int s = 0; s < NSCENARIOS; s++) {
    bool named = argc == 1;
    for (int a = 1; a < argc; a++) {
      named = named || strcmp(argv[a], g_scenarios[s].name) == 0;
    }
    if (named) {
      g_scenarios[s].run();
    }
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  arts_db_retired_home_registry_reclaim();
#endif
  printf("PASS inv_owner_list\n");
  return 0;
}
