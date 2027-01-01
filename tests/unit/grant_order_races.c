/* SPDX-License-Identifier: Apache-2.0
 *
 * The home's two words an order that came back is decided on, each raced by
 * two threads through the compiled retention half (coherence/grant_retain.c),
 * the wire stubbed.
 *
 *   slot  {the returned order stored in the slot; the holder's name read}
 *         against {the name written; the slot taken}: exactly one side sends
 *         the order on, to the new name, and the slot is empty
 *   name  the name written for two tenures at once: the newer one stands,
 *         whichever thread was later
 *   confirm  the name of a grant's CONFIRM against the next move's: the move's
 *         stands, whichever thread was later, and a CONFIRM that trails by more
 *         moves than a serial comparison can tell writes nothing
 *
 * Three more modes are one thread's, with the injection hooks:
 *
 *   note    an order for the holder's own rank that was noted on the closed
 *           word, while the word opens, opens and closes again, or loses the
 *           right before the order's step on it
 *   refused  a word without the right refuses an order: with the mark of a move
 *           in the tenure the order names, or in a later tenure, the home keeps
 *           it; where the right never left, or never came, the assertion ends
 *           the process
 *   chains  thousands of returned orders, then of turn overs, each leading to
 *           the next on the home itself, then of moves whose news sends the
 *           kept order on, to come back again: the stack stays where it is
 *
 * With GRANT_ORDER_PLAIN_NAME the name, which has one writer in `slot`, is
 * written by the release store its compare-and-swap is to C11.  On AMD64 the
 * locked instruction would order whatever read of the slot follows it; without
 * it only the drain's own exchange does, and a drain that looks first loses an
 * order.
 *
 * PURE test: no arts_rt, no ports.
 */
#include "race_rounds.h"

#ifdef GRANT_ORDER_PLAIN_NAME
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/utils/stdatomic_compat.h"
#undef atomic_compare_exchange_strong_explicit
#define atomic_compare_exchange_strong_explicit(p, was, next, ok, no)          \
  __extension__({                                                              \
    bool _same = atomic_load_explicit(p, memory_order_relaxed) == *(was);      \
    if (_same) {                                                               \
      atomic_store_explicit(p, next, memory_order_release);                    \
    }                                                                          \
    _same;                                                                     \
  })
#endif
#include "coherence/grant_move.c"
#include "coherence/grant_retain.c"
#include "coherence/grantreq_queue.c"

#include "arts/system/shutdown.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "counter_stubs.h"

#ifdef GRANT_ORDER_PLAIN_NAME
#define NAME "grant_order_races_plain_name"
#else
#define NAME "grant_order_races"
#endif
#define DB_GUID arts_db_name_make(0u, 0u, 0x77u)

unsigned int arts_global_rank_id = 0u;
unsigned int arts_global_rank_count = 4u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL " NAME ": the runtime aborted\n");
  fflush(stdout);
  _exit(rc ? rc : 1);
}
void *arts_malloc(size_t n) { return malloc(n); }
void arts_free(void *p) { free(p); }
unsigned int arts_guid_get_rank(arts_guid_t g) {
  (void)g;
  return 0u;
}
#ifdef ARTS_DEBUG_INJECTION
/* Between the test and the write of the name, and between the slot's store and
 * the name's load: a delay that varies; in the modes of one thread, what the
 * other side does there. */
static void (*g_seam)(void);
void arts_sched_fuzz_point(void) {
  static _Thread_local unsigned int n;
  if (g_seam != NULL) {
    g_seam();
    return;
  }
  race_spin(n++ % 37u);
}
bool arts_dispatch_put_aside(const struct arts_msg_header_s *packet) {
  (void)packet;
  return false;
}
#endif

_Noreturn static void broken(const char *what) {
  printf("FAIL " NAME ": %s\n", what);
  fflush(stdout);
  _exit(1);
}
#define UNREACHED(sig)                                                         \
  sig { broken(#sig " reached"); }
/* The frames a chain's step may lie under: with a step that called the next one
 * the stack would grow with the chain. */
static uintptr_t g_low, g_high;
static void same_depth(void) {
  /* The frame's address: a local's need not lie on the thread's stack. */
  const uintptr_t at = (uintptr_t)__builtin_frame_address(0);
  g_low = g_low == 0u || at < g_low ? at : g_low;
  g_high = at > g_high ? at : g_high;
  if (g_high - g_low > 4096u) {
    broken("the stack grows with a chain of the home's own orders");
  }
}
static unsigned int g_wakes, g_ships;
void arts_db_grant_wake_own(struct arts_db_cache_s *c,
                            const struct arts_rdzv_landing_s *l) {
  (void)l;
  same_depth();
  g_wakes++;
  atomic_fetch_sub_explicit(&c->writer_count, 1u, memory_order_acq_rel);
}
void arts_db_grant_ship_pending(struct arts_db_cache_s *c) {
  (void)c;
  g_ships++;
}
UNREACHED(void arts_db_drain_pending_rw_after_grant(struct arts_db_cache_s *c))
UNREACHED(void arts_transport_send_async(int r, char *m, unsigned int n))

static struct arts_db_s *g_db;
/* Of a move only the home's step runs here. */
static uint64_t g_answers;
void arts_move_answer(unsigned int rank, arts_guid_t db_guid, uint64_t in,
                      const struct arts_msg_move_landing_s *credit) {
  (void)credit;
  if (rank != 0u || db_guid != DB_GUID || in != 0x55u) {
    broken("the answer to a move is another's");
  }
  /* The order it has sent on is back in the slot. */
  const struct arts_db_kept_order_s *k =
      atomic_load_explicit(&g_db->kept_order, memory_order_relaxed);
  if (k == NULL || k->number != arts_db_holder_number(atomic_load_explicit(
                                    &g_db->rw_holder, memory_order_relaxed))) {
    broken("the home answered before the kept order went on");
  }
  same_depth();
  g_answers++;
}
#ifdef ARTS_DEBUG_INJECTION
void (*arts_move_step_hook)(unsigned int, arts_guid_t, uint64_t);
#endif
ARTS_THREAD_LOCAL uint8_t arts_db_census_serve;
UNREACHED(void *arts_shared_get(arts_shared_ptr_t p))
UNREACHED(bool arts_db_grant_close(struct arts_db_cache_s *c))
UNREACHED(void arts_db_grant_reopen(struct arts_db_cache_s *c))
UNREACHED(void arts_db_grant_drive(struct arts_db_cache_s *c))
UNREACHED(void arts_db_grant_cover(struct arts_db_cache_s *c))
UNREACHED(void *arts_db_acquire_local(struct arts_db_cache_s *c))
UNREACHED(arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *c))
UNREACHED(void arts_db_buf_release(arts_shared_ptr_t *h))
UNREACHED(bool arts_db_buf_ensure(struct arts_db_cache_s *c, uint64_t n))
UNREACHED(struct arts_db_buffer_s *arts_db_buf_install_landed(
    struct arts_db_cache_s *c, uint64_t v, struct arts_db_buffer_s *l,
    uint64_t n))
UNREACHED(struct arts_db_buffer_s *arts_move_landing_draw(
    uint64_t n, struct arts_msg_move_landing_s *out))
UNREACHED(void arts_move_tell_home(struct arts_move_in_s *in))
#ifdef ARTS_READ_SOURCE_OWNER
UNREACHED(uint32_t arts_db_grant_trailer_max(void))
UNREACHED(uint32_t arts_db_grant_trailer_compose(
    struct arts_db_cache_s *c, const struct arts_db_buffer_s *b, void *out))
#ifdef ARTS_VALIDITY_VAL
UNREACHED(bool arts_rank_u64_map_load(struct arts_rank_to_u64_map_s *m,
                                      const void *in, size_t n))
#else
UNREACHED(void arts_db_grant_list_join(struct arts_db_cache_s *c,
                                       const uint64_t *w, unsigned int n))
#endif
void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int rank) {
  (void)db;
  (void)rank;
}
#else
void arts_db_publish_credit(struct arts_db_s *db, unsigned int rank,
                            uint64_t *addr, uint64_t *key, uint64_t *txid) {
  (void)db;
  (void)rank;
  *addr = *key = *txid = 0u;
}
#endif

/* The descriptor's counts: the handler's own, taken and dropped. */
static struct arts_shared_s *const g_cb = (struct arts_shared_s *)0x1000;
static _Atomic(int64_t) g_counts;
uint64_t arts_shared_tag(arts_shared_ptr_t p) {
  (void)p;
  return (uint64_t)DB_GUID;
}
arts_shared_ptr_t arts_shared_copy(arts_shared_ptr_t p) {
  atomic_fetch_add_explicit(&g_counts, 1, memory_order_relaxed);
  return p;
}
void arts_shared_release(arts_shared_ptr_t *p) {
  atomic_fetch_sub_explicit(&g_counts, 1, memory_order_relaxed);
  *p = NULL;
}

/* An order that leaves the home. */
static _Atomic(unsigned int) g_sent, g_sent_word;
static _Atomic(uint64_t) g_sent_token;
static bool g_chain; /* an order for the home's own rank is the caller's */
bool arts_send_db_grant_invalidate(struct arts_db_s *db, unsigned int word,
                                   unsigned int new_owner,
                                   const struct arts_rdzv_landing_s *rdzv,
                                   uint64_t have, uint64_t token) {
  (void)db;
  if (g_chain && arts_db_holder_rank(word) == arts_global_rank_id) {
    return false;
  }
  if (new_owner != 3u || rdzv->txid != 0x77u || have != 5u) {
    broken("an order was sent on changed");
  }
  atomic_store_explicit(&g_sent_word, word, memory_order_relaxed);
  atomic_store_explicit(&g_sent_token, token, memory_order_relaxed);
  atomic_fetch_add_explicit(&g_sent, 1u, memory_order_relaxed);
  return true;
}

static unsigned int g_number; /* the name's, before the round */

static void prepare(void) {
  g_number = arts_db_holder_number(
      atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed));
  atomic_store_explicit(&g_sent, 0u, memory_order_relaxed);
}

/* slot */
static void slot_back(void) {
  struct arts_msg_order_back_packet_s p;
  memset(&p, 0, sizeof(p));
  p.db_guid = DB_GUID;
  p.new_owner = 3u;
  p.number = g_number;
  p.rdzv.txid = 0x77u;
  p.have = 5u;
  p.token = 0x9900u + g_number;
  p.home_token = arts_db_token(g_db);
  arts_handler_db_order_back(&p);
}
static void slot_moved(void) {
  if (!arts_db_holder_advance(g_db, 2u, g_number + 1u)) {
    broken("the home refused a newer name");
  }
  arts_db_kept_order_drain(g_db);
}
static bool slot_settle(void) {
  if (atomic_load_explicit(&g_sent, memory_order_relaxed) != 1u) {
    printf("%u sends\n", atomic_load_explicit(&g_sent, memory_order_relaxed));
    broken("an order that came back was not sent on once");
  }
  if (atomic_load_explicit(&g_sent_word, memory_order_relaxed) !=
          arts_db_holder_word(2u, g_number + 1u) ||
      atomic_load_explicit(&g_sent_token, memory_order_relaxed) !=
          0x9900u + g_number) {
    broken("an order was sent on to an older name, or not the one kept");
  }
  if (atomic_load_explicit(&g_db->kept_order, memory_order_relaxed) != NULL ||
      atomic_load_explicit(&g_counts, memory_order_relaxed) != 0) {
    broken("the slot is not empty, or a count of the descriptor is left");
  }
  return false;
}

/* name */
static void name_older(void) {
  (void)arts_db_holder_advance(g_db, 1u, g_number + 5u);
}
static void name_newer(void) {
  if (!arts_db_holder_advance(g_db, 2u, g_number + 6u)) {
    broken("the newer of two names was refused");
  }
}
/* confirm */
static void confirm_grant(void) {
  (void)arts_db_holder_confirm(g_db, 1u, g_number + 1u);
}
static void confirm_move(void) {
  if (!arts_db_holder_advance(g_db, 2u, g_number + 2u)) {
    broken("a move's name was refused");
  }
}
static bool confirm_settle(void) {
  if (atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed) !=
      arts_db_holder_word(2u, g_number + 2u)) {
    broken("a CONFIRM wrote over the name of the move after it");
  }
  return false;
}
/* A CONFIRM held while the right moves on, `moves` times. */
static void confirm_trails(unsigned int moves) {
  prepare();
  for (unsigned int i = 1; i <= moves; i++) {
    if (!arts_db_holder_advance(g_db, 2u, g_number + 1u + i)) {
      broken("a move's name was refused");
    }
  }
  if (arts_db_holder_confirm(g_db, 1u, g_number + 1u) ||
      atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed) !=
          arts_db_holder_word(2u, g_number + 1u + moves)) {
    broken("a CONFIRM that trailed many moves wrote its name");
  }
}
static void confirm_wraps(void) {
  prepare();
  if (!arts_db_holder_confirm(g_db, 1u, g_number + 1u) ||
      atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed) !=
          arts_db_holder_word(1u, g_number + 1u)) {
    broken("a CONFIRM in its turn did not write its name");
  }
  confirm_trails(1u);
  confirm_trails((ARTS_DB_HOLDER_NUMBER_MASK >> 1) + 1u);
  confirm_trails(ARTS_DB_HOLDER_NUMBER_MASK - 1u);
}

static bool name_settle(void) {
  if (atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed) !=
      arts_db_holder_word(2u, g_number + 6u)) {
    broken("an older name stands over a newer one");
  }
  return false;
}

#ifdef ARTS_DEBUG_INJECTION
#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))
static unsigned int word(void) {
  return atomic_load_explicit(&g_db->cache.writer_count, memory_order_relaxed);
}
static void tenure_put(unsigned int t) {
  atomic_store_explicit(&g_db->cache.tenure, t, memory_order_relaxed);
}
static void word_put(unsigned int w) {
  atomic_store_explicit(&g_db->cache.writer_count, w, memory_order_relaxed);
}
static int64_t counts(void) {
  return atomic_load_explicit(&g_counts, memory_order_relaxed);
}
static struct arts_db_grant_invalidate_args_s order_for(unsigned int rank) {
  return (struct arts_db_grant_invalidate_args_s){
      .db_guid = DB_GUID,
      .new_owner_rank = rank,
      .new_owner_rdzv = {.txid = 0x77u},
      .new_owner_have = 5u,
      .new_owner_token = 0x99u,
      .home_token = arts_db_token(g_db),
      .number = arts_db_holder_number(
          atomic_load_explicit(&g_db->rw_holder, memory_order_relaxed)),
  };
}
static bool noted(void) {
  return g_db->cache.incoming_new_owner != ARTS_NO_PENDING_OWNER;
}

/* note: an order for the holder's own rank meets the closed word, and the word
 * changes between the order's steps.  The seam runs, in turn, after the note,
 * and before each step on the word. */
static unsigned int g_at, g_case;
static void note_seam(void) {
  g_at++;
  if (g_at == 1u) { /* noted */
    tenure_put(4u | (g_case == 2u ? ARTS_DB_TENURE_LEFT : 0u));
    word_put(g_case == 2u ? 0u : HELD(1)); /* gone, or opened */
  } else if (g_at == 2u && g_case == 1u) {
    word_put(HELD(1) | ARTS_GRANT_CLOSED); /* decided to join: closed again */
  }
}
static void note(void) {
  for (g_case = 0u; g_case < 3u; g_case++) {
    arts_db_grant_order_clear(&g_db->cache);
    word_put(HELD(1) | ARTS_GRANT_CLOSED);
    atomic_store_explicit(&g_db->rw_holder, arts_db_holder_word(1u, 4u),
                          memory_order_relaxed);
    g_at = g_wakes = g_ships = 0u;
    atomic_store_explicit(&g_db->grant_baton, 1u, memory_order_relaxed);
    struct arts_db_grant_invalidate_args_s a = order_for(0u);
    g_seam = note_seam;
    arts_db_grant_order(g_db, &a);
    g_seam = NULL;
    if (g_ships != 0u) {
      broken("an order for the holder's own rank shipped");
    }
    if (g_case == 0u && (g_wakes != 1u || word() != HELD(1) || noted())) {
      broken("a word opened after the note did not join, or kept the note");
    }
    if (g_case == 1u && (g_wakes != 0u || word() != (1u | ARTS_GRANT_CLOSED) ||
                         g_db->cache.incoming_new_owner != 0u ||
                         g_db->cache.incoming_new_owner_token != 0x99u)) {
      broken("a word opened and closed again lost the right with no next owner "
             "noted");
    }
    if (g_case == 2u && (g_wakes != 0u || word() != 0u || noted())) {
      broken("an order whose right left after the note kept it");
    }
    if (g_case == 2u) {
      struct arts_db_kept_order_s *k = atomic_exchange_explicit(
          &g_db->kept_order, (struct arts_db_kept_order_s *)NULL,
          memory_order_relaxed);
      if (k == NULL || k->new_owner != 0u || k->number != 4u) {
        broken("the order did not go back to the home whole");
      }
      free(k);
    }
  }
}

/* refused: an order sent under number 9 meets a word without the right, and a
 * tenure `t`. */
static void refusal(unsigned int t) {
  arts_db_grant_order_clear(&g_db->cache);
  atomic_store_explicit(&g_db->rw_holder, arts_db_holder_word(0u, 9u),
                        memory_order_relaxed);
  word_put(0u);
  tenure_put(t);
  struct arts_db_grant_invalidate_args_s a = order_for(3u);
  g_chain = true;
  arts_db_grant_order(g_db, &a);
  struct arts_db_kept_order_s *k = atomic_exchange_explicit(
      &g_db->kept_order, (struct arts_db_kept_order_s *)NULL,
      memory_order_relaxed);
  if (k == NULL || k->number != 9u || k->new_owner != 3u || noted()) {
    broken("a refused order is not kept whole");
  }
  free(k);
}
static bool refusal_dies(unsigned int t) {
  int status = 0;
  fflush(stdout);
  pid_t child = fork();
  if (child == 0) {
    refusal(t);
    _exit(0);
  }
  return child > 0 && waitpid(child, &status, 0) == child &&
         WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
static void refused(void) {
  refusal(9u | ARTS_DB_TENURE_LEFT);
  refusal(11u | ARTS_DB_TENURE_LEFT);
  refusal(11u);
#ifndef NDEBUG
  if (!refusal_dies(9u)) {
    broken("an order was refused in a tenure whose right did not leave");
  }
  if (!refusal_dies(7u) || !refusal_dies(7u | ARTS_DB_TENURE_LEFT)) {
    broken("an order was refused before its tenure came");
  }
#endif
}

/* chains: the home names itself.  Each order that comes back finds the name
 * moved on, to the same rank, again without the right; and each turn over finds
 * a further request of the home's own.  Neither nests. */
static uint64_t g_left;
static void chain_seam(void) {
  if (atomic_load_explicit(&g_db->kept_order, memory_order_relaxed) == NULL) {
    return;
  }
  same_depth();
  if (g_left == 0u) {
    return;
  }
  g_left--;
  g_seam = NULL;
  /* Each time the right has come and left again. */
  tenure_put(((arts_db_holder_number(atomic_load_explicit(
                   &g_db->rw_holder, memory_order_relaxed)) +
               1u) &
              ARTS_DB_HOLDER_NUMBER_MASK) |
             ARTS_DB_TENURE_LEFT);
  if (!arts_db_holder_advance(g_db, 0u,
                              arts_db_holder_number(atomic_load_explicit(
                                  &g_db->rw_holder, memory_order_relaxed)) +
                                  1u)) {
    broken("the home refused a newer name");
  }
  g_seam = chain_seam;
}
static void chains(uint64_t links) {
  g_chain = true;
  arts_db_grant_order_clear(&g_db->cache);
  atomic_store_explicit(&g_db->rw_holder, arts_db_holder_word(0u, 0u),
                        memory_order_relaxed);
  word_put(0u);
  tenure_put(ARTS_DB_TENURE_LEFT);
  g_left = links;
  g_seam = chain_seam;
  struct arts_db_grant_invalidate_args_s a = order_for(3u);
  arts_db_grant_order(g_db, &a);
  g_seam = NULL;
  struct arts_db_kept_order_s *k = atomic_exchange_explicit(
      &g_db->kept_order, (struct arts_db_kept_order_s *)NULL,
      memory_order_relaxed);
  if (g_left != 0u || k == NULL ||
      k->number != (links & ARTS_DB_HOLDER_NUMBER_MASK) || k->new_owner != 3u ||
      k->token != 0x99u || counts() != 0 || noted()) {
    broken("a chain of returned orders did not end in the slot, whole");
  }
  atomic_store_explicit(&g_db->kept_order, k, memory_order_relaxed);
  g_low = g_high = 0u;
  g_seam = chain_seam;
  for (uint64_t i = 1; i <= links; i++) {
    struct arts_msg_db_moved_packet_s p;
    memset(&p, 0, sizeof(p));
    p.header.rank = 0u;
    p.db_guid = DB_GUID;
    p.in = 0x55u;
    p.from = 1u;
    p.number = (uint32_t)((links + i) & ARTS_DB_HOLDER_NUMBER_MASK);
    tenure_put(p.number | ARTS_DB_TENURE_LEFT);
    arts_db_move_home(g_db, &p);
  }
  g_seam = NULL;
  k = atomic_exchange_explicit(&g_db->kept_order,
                               (struct arts_db_kept_order_s *)NULL,
                               memory_order_relaxed);
  if (g_answers != links || k == NULL ||
      k->number != ((2u * links) & ARTS_DB_HOLDER_NUMBER_MASK) ||
      k->new_owner != 3u || counts() != 0 || noted()) {
    broken("the news of many moves lost an answer or the kept order");
  }
  free(k);
  g_low = g_high = 0u;
  g_wakes = 0u;
  word_put(HELD(1));
  struct arts_rdzv_landing_s none = ARTS_RDZV_NO_LANDING;
  for (uint64_t i = 0; i < links; i++) {
    arts_home_grantreq_queue_push(&g_db->pending_rw, 0u, &none,
                                  ARTS_GRANT_VERSION_NONE, 0x99u);
  }
  atomic_store_explicit(&g_db->grant_baton, 1u, memory_order_relaxed);
  arts_db_grant_advance(&g_db->cache, g_db, false, 1u);
  /* Every request's count and, last, the tenure's. */
  if (g_wakes != links || word() != HELD(1) ||
      atomic_load_explicit(&g_db->grant_baton, memory_order_relaxed) != 0u ||
      counts() != -(int64_t)links - 1) {
    broken("a chain of turn overs did not serve every request and put the "
           "baton down");
  }
}
#endif

int main(int argc, char **argv) {
  uint64_t rounds = argc > 2 ? strtoull(argv[2], NULL, 10) : 0u;
  if (rounds == 0u) {
    printf("FAIL " NAME " <mode> <rounds>\n");
    return 1;
  }
  size_t sz = (sizeof(struct arts_db_s) + 63u) & ~(size_t)63u;
  g_db = (struct arts_db_s *)aligned_alloc(64, sz);
  memset(g_db, 0, sz);
  g_db->cache.db_guid = DB_GUID;
  g_db->self_cb = g_cb;
  g_db->home_initialized = true;
  arts_home_grantreq_queue_init(&g_db->pending_rw);
  if (strcmp(argv[1], "slot") == 0) {
    (void)race_rounds(rounds, slot_back, slot_moved, prepare, slot_settle);
#ifdef ARTS_DEBUG_INJECTION
  } else if (strcmp(argv[1], "refused") == 0) {
    refused();
  } else if (strcmp(argv[1], "note") == 0) {
    note();
  } else if (strcmp(argv[1], "chains") == 0) {
    chains(rounds);
#endif
  } else if (strcmp(argv[1], "confirm") == 0) {
    confirm_wraps();
    (void)race_rounds(rounds, confirm_grant, confirm_move, prepare,
                      confirm_settle);
  } else {
    (void)race_rounds(rounds, name_older, name_newer, prepare, name_settle);
  }
  printf("PASS " NAME " %s\n", argv[1]);
  return 0;
}
