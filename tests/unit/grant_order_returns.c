/* SPDX-License-Identifier: Apache-2.0
 *
 * How the home's order "hand the right on to X" ends where the write right can
 * leave its holder unasked (whitebox: VAL and INV under RETAIN).  The runtime
 * does not move a right by itself here, so the test plays the move by hand, as
 * an EDT that carries it would: on the rank that gives it takes and closes a
 * hold and empties the word, on the rank that takes it installs the right with
 * a hold and the next tenure's number, and at the home it tells the holder's
 * name.  Messages are held by arts_dispatch_aside_hook and threads at the grant
 * steps.
 *
 *   refused          an order that reaches a word without the right goes back
 *                    with its number, the next owner it had noted cleared
 *                    before; the home keeps it and sends it on when the name
 *                    moves
 *   later_order_at_once  the home acts on the returned order at once, on a
 *                    newer name of the same rank, whose right came meanwhile:
 *                    the order noted there survives the end of the refused one
 *   split_store      an order held between its note and its step on the word,
 *                    while a right without a next owner comes: the note
 *                    survives, and the right goes on by it
 *   there_and_back   the right leaves and returns while an order is on its way
 *                    back: the home sends it on, by the number
 *   yours_open       the home orders the holder to hand on to itself: the
 *                    writers parked there wake, once, no right moves, the
 *                    round is over and the next request is served
 *   yours_closed     the same order meets the closed word: noted, and met by
 *                    the reopen
 *   turn_over_trails the end of such a round reaches a home whose block was
 *                    destroyed meanwhile
 *   asked_as_it_came a writer held between its refused re-test and its request
 *                    while the right comes: the request leaves, and is
 *                    answered by the holder itself
 *
 * Rank 0 is the home.  With more than two ranks the right, the order and the
 * waiting writer are on three.  Every rank read the block first, so each has a
 * descriptor of it, and the block's bytes do not change until the waiting
 * writers run (the move by hand carries their version, and the bytes to a rank
 * that has none); each adds one to a count.  GRANT_ORDER_HOLD_MS bounds a wait
 * only to end a broken run.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/gas/route_table.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/protocol.h"

#define NAME "grant_order_returns"
#define MARKER 0x6f72646572212121ull
#define HOME 0u

static long g_hold_ms;
static const char *g_mode = "";
static bool mode_is(const char *m) { return strcmp(g_mode, m) == 0; }

static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}
static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}
/* A failure is flushed at once, and ends the run: a writer left parked would
 * keep it from ending by itself. */
static void failed(const char *what) {
  static _Atomic(int) once;
  printf("FAIL: " NAME " %s rank %u: %s\n", g_mode, arts_get_current_rank(),
         what);
  fflush(stdout);
  arts_test_fail();
  if (atomic_exchange_explicit(&once, 1, memory_order_relaxed) == 0) {
    arts_shutdown();
  }
}
static bool expect(bool ok, const char *what) {
  if (!ok) {
    failed(what);
  }
  return ok;
}
#define WAIT_FOR(cond, what)                                                   \
  do {                                                                         \
    long _end = now_ms() + g_hold_ms;                                          \
    while (!(cond)) {                                                          \
      if (now_ms() > _end) {                                                   \
        failed("the wait for " what " ended by its bound");                    \
        return;                                                                \
      }                                                                        \
      nap();                                                                   \
    }                                                                          \
  } while (0)
static unsigned int get(_Atomic(unsigned int) *v) {
  return atomic_load_explicit(v, memory_order_acquire);
}
static void put(_Atomic(unsigned int) *v, unsigned int n) {
  atomic_store_explicit(v, n, memory_order_release);
}

/* ---- the block on this rank ---- */

static _Atomic(arts_guid_t) g_x;
static _Atomic(struct arts_db_s *) g_desc;
static struct arts_db_s *desc(void) {
  return atomic_load_explicit(&g_desc, memory_order_acquire);
}
static unsigned int word(void) {
  return atomic_load_explicit(&desc()->cache.writer_count,
                              memory_order_acquire);
}
#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))
static bool word_is(unsigned int want, const char *what) {
  unsigned int w = word();
  if (w != want) {
    char m[160];
    (void)snprintf(m, sizeof(m), "%s: the word is %#x, expected %#x", what, w,
                   want);
    failed(m);
  }
  return w == want;
}
static unsigned int name_word(void) {
  return atomic_load_explicit(&desc()->rw_holder, memory_order_acquire);
}
static unsigned int tenure(void) {
  return atomic_load_explicit(&desc()->cache.tenure, memory_order_relaxed) &
         ARTS_DB_HOLDER_NUMBER_MASK;
}
/* This rank's five fields of a next owner, all as when none is noted. */
static bool none_noted(void) {
  const struct arts_db_cache_s *c = &desc()->cache;
  return c->incoming_new_owner == ARTS_NO_PENDING_OWNER &&
         c->incoming_new_owner_rdzv.txid == 0u &&
         c->incoming_new_owner_rdzv.cookie == 0u &&
         c->incoming_new_owner_have == ARTS_GRANT_VERSION_NONE &&
         c->incoming_new_owner_token == 0u &&
         c->incoming_new_owner_home_token == 0u;
}

/* ---- the move by hand ---- */

/* The rank that gives: the only hold on its idle word, closed. */
static bool take_and_close(void) {
  /* The grant that brought the right can still count its own hold. */
  long end = now_ms() + g_hold_ms;
  while (word() != HELD(0) && now_ms() < end) {
    nap();
  }
  unsigned int refused = 0u;
  return expect(arts_db_grant_take_hold(&desc()->cache, &refused),
                "the giver does not have the right") &&
         expect(arts_db_grant_close(&desc()->cache),
                "the giver's one hold was not closed");
}
static uint64_t version_of(struct arts_db_cache_s *c, uint64_t at_least) {
  arts_shared_ptr_t h = arts_db_buf_acquire(c);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  uint64_t v = 0u;
  if (expect(b != NULL, "a rank of the move has no bytes")) {
    v = atomic_load_explicit(&b->version, memory_order_acquire);
    if (v < at_least) {
      atomic_store_explicit(&b->version, at_least, memory_order_release);
    }
  }
  arts_db_buf_release(&h);
  return v;
}
/* What goes with the right: the version of its bytes and, under INV with the
 * OWNER read source, the ranks whose copies the next round retires, the
 * giver's among them. */
#define PACK(number, load) (((uint64_t)(load) << 16) | (number))
#define NUMBER_OF(v) ((unsigned int)((v) & 0x7fffu))
#define LOAD_OF(v) ((v) >> 16)
#define LIST_BITS 8u
static uint64_t give(void) {
  struct arts_db_cache_s *c = &desc()->cache;
  (void)atomic_fetch_or_explicit(&c->tenure, ARTS_DB_TENURE_LEFT,
                                 memory_order_relaxed);
  unsigned int was =
      atomic_exchange_explicit(&c->writer_count, 0u, memory_order_acq_rel);
  (void)expect(was == (HELD(1) | ARTS_GRANT_CLOSED),
               "the closed word is not the right with one hold");
  uint64_t list = 0u;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  list =
      atomic_exchange_explicit(&c->served.words[0], 0u, memory_order_acq_rel) |
      ((uint64_t)1 << arts_get_current_rank());
#endif
  uint64_t load = (version_of(c, 0u) << LIST_BITS) | list;
  atomic_thread_fence(memory_order_seq_cst);
  arts_db_grant_drive(c);
  return load;
}
/* The bytes that come with a right: a rank whose copy a round retired has none,
 * and until the waiting writers run they are the creator's. */
static void bytes_come(struct arts_db_cache_s *c, uint64_t version) {
  arts_shared_ptr_t h = arts_db_buf_acquire(c);
  if (h == NULL) {
    const uint64_t bytes[2] = {MARKER, 0u};
    (void)arts_db_buf_install(c, version, bytes, sizeof(bytes));
  }
  arts_db_buf_release(&h);
}
static void install(unsigned int number, uint64_t load, unsigned int closed) {
  struct arts_db_cache_s *c = &desc()->cache;
  (void)expect(word() == 0u, "a right is installed on a holder");
  atomic_store_explicit(&c->tenure, number | ARTS_DB_TENURE_MOVED,
                        memory_order_relaxed);
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  (void)atomic_fetch_or_explicit(&c->served.words[0],
                                 load & ((1u << LIST_BITS) - 1u) &
                                     ~((uint64_t)1 << arts_get_current_rank()),
                                 memory_order_acq_rel);
#endif
  bytes_come(c, load >> LIST_BITS);
  (void)version_of(c, load >> LIST_BITS);
  atomic_fetch_add_explicit(&c->writer_count, HELD(1) | closed,
                            memory_order_acq_rel);
}
/* The home is told, on the home. */
static void moved(unsigned int rank, unsigned int number) {
  (void)expect(arts_db_holder_advance(desc(), rank, number),
               "the home refused a newer name");
  (void)expect(name_word() == arts_db_holder_word(rank, number),
               "the home's name is not the one just written");
  arts_db_kept_order_drain(desc());
}

/* ---- the hooks ---- */

/* Per message type: how many came to act on this rank, and how many more of
 * them are to be put aside. */
static _Atomic(unsigned int) g_came[MSG_COUNT], g_put[MSG_COUNT];
static _Atomic(unsigned int) g_aside; /* put aside so far, of any type */
static _Atomic(unsigned int) g_back_number, g_back_cleared, g_reinstall;

static bool aside_hook(const struct arts_msg_header_s *packet) {
  unsigned int t = packet->message_type;
  if (t < MSG_DB_GRANT_REQUEST || t >= MSG_COUNT) {
    return false;
  }
  arts_guid_t x = atomic_load_explicit(&g_x, memory_order_acquire);
  arts_guid_t db;
  if (packet->size < sizeof(struct arts_msg_guid_only_packet_s)) {
    return false;
  }
  memcpy(&db, (const char *)packet + sizeof(*packet), sizeof(db));
  if (x == NULL_GUID || db != x) {
    return false;
  }
  atomic_fetch_add_explicit(&g_came[t], 1u, memory_order_acq_rel);
  if (t == MSG_DB_ORDER_BACK) {
    const struct arts_msg_order_back_packet_s *p =
        (const struct arts_msg_order_back_packet_s *)packet;
    put(&g_back_number, p->number);
    if (packet->rank == arts_get_current_rank()) {
      /* A self-send: this is the refusing frame, at its send. */
      put(&g_back_cleared, none_noted() ? 1u : 0u);
    }
    if (get(&g_reinstall) != 0u) {
      /* later_order_at_once: the right is here again before the home acts. */
      unsigned int n = tenure() + 2u;
      put(&g_reinstall, 0u);
      install(n, 0u, 0u);
      (void)arts_db_holder_advance(desc(), arts_get_current_rank(), n);
    }
  }
  unsigned int left = get(&g_put[t]);
  if (left == 0u) {
    return false;
  }
  put(&g_put[t], left - 1u);
  atomic_fetch_add_explicit(&g_aside, 1u, memory_order_acq_rel);
  return true;
}

#define STEPS 12u
static _Atomic(unsigned int) g_steps[STEPS];
static _Atomic(unsigned int) g_hold_step, g_held, g_go;
static void step_hook(arts_guid_t db, unsigned int step, uint64_t value) {
  (void)value;
  if (db != atomic_load_explicit(&g_x, memory_order_acquire) || step >= STEPS) {
    return;
  }
  atomic_fetch_add_explicit(&g_steps[step], 1u, memory_order_acq_rel);
  if (get(&g_hold_step) == step + 1u) {
    put(&g_hold_step, 0u);
    put(&g_held, 1u);
    WAIT_FOR(get(&g_go) != 0u, "the test to let a held thread go");
  }
}

/* ---- the steps: EDTs of no block, each on the rank it is sent to ---- */

#define EDT_ARGS                                                               \
  uint32_t paramc, const uint64_t *paramv, uint32_t depc, arts_edt_dep_t depv[]
#define UNUSED_ARGS                                                            \
  (void)paramc;                                                                \
  (void)paramv;                                                                \
  (void)depc;                                                                  \
  (void)depv

static void act(unsigned int step, uint64_t v);
static void step_edt(EDT_ARGS) {
  UNUSED_ARGS;
  act((unsigned int)paramv[0], paramv[1]);
}
static void on(unsigned int rank, unsigned int step, uint64_t v) {
  uint64_t p[2] = {step, v};
  (void)arts_edt_create(
      step_edt, 2, p, 0, NULL,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
}

static _Atomic(unsigned int) g_runs;
static void waiter_edt(EDT_ARGS) {
  UNUSED_ARGS;
  uint64_t *v = (uint64_t *)depv[0].ptr;
  if (expect(v != NULL && v[0] == MARKER,
             "a waiting writer got no bytes, or not the block's")) {
    (void)atomic_fetch_add_explicit((_Atomic(uint64_t) *)&v[1], 1u,
                                    memory_order_relaxed);
  }
  atomic_fetch_add_explicit(&g_runs, 1u, memory_order_acq_rel);
}
static void waiting_writer(unsigned int rank) {
  arts_guid_t e = arts_edt_create(
      waiter_edt, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(atomic_load_explicit(&g_x, memory_order_acquire), e, 0,
                      DB_MODE_RW);
}
/* A writer made by an EDT of its own, for a step that waits meanwhile. */
static void writer_from_here(void) { on(arts_get_current_rank(), 99u, 0u); }

static unsigned int far(void) { return arts_get_total_ranks() > 2u ? 2u : 1u; }
static unsigned int asker(void) {
  return arts_get_total_ranks() > 2u ? 3u : 1u;
}

/* refused, later_order_at_once: the home gives, and its order to itself waits
 * aside until the right has left. */
static void refused(unsigned int s, uint64_t v) {
  switch (s) {
  case 0: { /* the home */
    if (!take_and_close()) {
      return;
    }
    unsigned int n = tenure();
    put(&g_put[MSG_DB_GRANT_INVALIDATE], 1u);
    waiting_writer(asker());
    WAIT_FOR(get(&g_aside) == 1u, "the order to the home itself");
    bool later = mode_is("later_order_at_once");
    put(&g_reinstall, later ? 1u : 0u);
    uint64_t load = give();
    arts_dispatch_let_go(0u);
    if (later) {
      WAIT_FOR(get(&g_came[MSG_DB_ORDER_BACK]) == 1u &&
                   word() == 1u, /* noted: the hold alone */
               "the later order on the right that came back");
      /* The refused frame may still run: it has nothing left to write. */
      WAIT_FOR(get(&g_steps[ARTS_DB_GRANT_STEP_KEPT]) == 1u, "the kept order");
      for (int i = 0; i < 200; i++) {
        nap();
      }
      (void)expect(desc()->cache.incoming_new_owner == asker() &&
                       desc()->cache.incoming_new_owner_token != 0u,
                   "the end of a refused order wiped the later one's note");
      (void)expect(get(&g_back_number) == n, "the order lost its number");
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
      (void)atomic_fetch_or_explicit(
          &desc()->cache.served.words[0],
          load & ((1u << LIST_BITS) - 1u) &
              ~((uint64_t)1 << arts_get_current_rank()),
          memory_order_acq_rel);
#endif
      arts_db_grant_release_commit(&desc()->cache);
      return;
    }
    WAIT_FOR(atomic_load_explicit(&desc()->kept_order, memory_order_acquire) !=
                 NULL,
             "the returned order to be kept");
    (void)expect(get(&g_back_number) == n, "the order lost its number");
    (void)expect(get(&g_back_cleared) == 1u,
                 "a refused order left its note when it went back");
    (void)expect(get(&g_runs) == 0u && word() == 0u,
                 "a refused order changed the word");
    on(far(), 1u, PACK(n + 1u, load));
    return;
  }
  case 1: /* the taker */
    install(NUMBER_OF(v), LOAD_OF(v), 0u);
    on(HOME, 2u, PACK(NUMBER_OF(v), 0u));
    return;
  case 2: /* the home is told */
    moved(far(), NUMBER_OF(v));
    (void)expect(
        atomic_load_explicit(&desc()->kept_order, memory_order_acquire) == NULL,
        "the kept order was not sent on when the name moved");
    on(far(), 3u, 0u);
    return;
  default: /* the taker's hold goes */
    arts_db_grant_release_commit(&desc()->cache);
    return;
  }
}

/* split_store: the holder is rank 1, the waiting writer the home's. */
static void split_store(unsigned int s, uint64_t v) {
  (void)s;
  (void)v;
  if (!take_and_close()) {
    return;
  }
  unsigned int n = tenure();
  uint64_t load = give();
  put(&g_hold_step, ARTS_DB_GRANT_STEP_NOTED + 1u);
  waiting_writer(HOME);
  WAIT_FOR(get(&g_held) == 1u, "the order between its note and its step");
  install(n + 2u, load, 0u);
  put(&g_go, 1u);
  WAIT_FOR(word() == 1u, "the order's step on the right that came");
  (void)expect(desc()->cache.incoming_new_owner == HOME &&
                   desc()->cache.incoming_new_owner_home_token != 0u,
               "a right without a next owner wiped the order's note");
  arts_db_grant_release_commit(&desc()->cache);
}

/* there_and_back: rank 1 gives to the home, which gives back, while the order
 * that rank 1 refused waits aside at the home. */
static void there_and_back(unsigned int s, uint64_t v) {
  switch (s) {
  case 0: { /* rank 1 */
    if (!take_and_close()) {
      return;
    }
    put(&g_put[MSG_DB_GRANT_INVALIDATE], 1u);
    on(HOME, 1u, 0u);
    WAIT_FOR(get(&g_aside) == 1u, "the order to rank 1");
    unsigned int n = tenure();
    uint64_t load = give();
    arts_dispatch_let_go(0u);
    on(HOME, 2u, PACK(n + 1u, load));
    return;
  }
  case 1: /* the home's writer */
    put(&g_put[MSG_DB_ORDER_BACK], 1u);
    waiting_writer(asker() == 1u ? HOME : asker());
    return;
  case 2: { /* the home takes, once the order is on its way back, and gives */
    WAIT_FOR(get(&g_aside) == 1u, "the returned order");
    install(NUMBER_OF(v), LOAD_OF(v), 0u);
    moved(HOME, NUMBER_OF(v));
    if (!expect(arts_db_grant_close(&desc()->cache),
                "the taker's one hold was not closed")) {
      return;
    }
    uint64_t load = give();
    on(1u, 3u, PACK(NUMBER_OF(v) + 1u, load));
    return;
  }
  case 3: /* rank 1 again */
    install(NUMBER_OF(v), LOAD_OF(v), 0u);
    on(HOME, 4u, PACK(NUMBER_OF(v), 0u));
    return;
  case 4: /* the home is told, and acts on the order */
    moved(1u, NUMBER_OF(v));
    (void)expect(get(&g_runs) == 0u, "a writer ran before its order went on");
    arts_dispatch_let_go(0u);
    WAIT_FOR(get(&g_steps[ARTS_DB_GRANT_STEP_KEPT]) == 1u &&
                 atomic_load_explicit(&desc()->kept_order,
                                      memory_order_acquire) == NULL,
             "an order sent under an older number to go on");
    on(1u, 5u, 0u);
    return;
  default:
    arts_db_grant_release_commit(&desc()->cache);
    return;
  }
}

/* yours_*, turn_over_trails, asked_as_it_came: the right goes from the home to
 * rank 1 (or the last rank), which had asked for it. */
static struct arts_db_s *g_pinned;
static arts_shared_ptr_t g_pin;
static void yours(unsigned int s, uint64_t v) {
  const unsigned int b = arts_get_total_ranks() - 1u;
  switch (s) {
  case 0: { /* the home */
    if (!take_and_close()) {
      return;
    }
    if (mode_is("asked_as_it_came")) {
      on(b, 1u, 0u);
      return;
    }
    put(&g_put[MSG_DB_GRANT_REQUEST], 1u);
    waiting_writer(b);
    WAIT_FOR(get(&g_aside) == 1u, "the request of the rank that takes");
    on(HOME, 2u, 0u);
    return;
  }
  case 1: /* asked_as_it_came: the writer refused, its request not sent */
    put(&g_hold_step, ARTS_DB_GRANT_STEP_UNSERVED + 1u);
    writer_from_here();
    WAIT_FOR(get(&g_held) == 1u, "a writer between its re-test and its "
                                 "request");
    on(HOME, 2u, 0u);
    return;
  case 2: { /* the home gives */
    unsigned int n = tenure();
    uint64_t load = give();
    on(b, 3u, PACK(n + 1u, load));
    return;
  }
  case 3: /* the taker */
    install(NUMBER_OF(v), LOAD_OF(v),
            mode_is("yours_closed") ? ARTS_GRANT_CLOSED : 0u);
    on(HOME, 4u, v);
    return;
  case 4: /* the home is told, and serves the request */
    moved(b, NUMBER_OF(v));
    if (mode_is("turn_over_trails")) {
      g_pin = arts_shared_copy(desc()->self_cb);
      g_pinned = desc();
    }
    if (mode_is("turn_over_trails") || mode_is("yours_open")) {
      put(&g_put[MSG_DB_TURN_OVER], 1u);
    }
    if (!mode_is("asked_as_it_came")) {
      arts_dispatch_let_go(0u);
    }
    if (mode_is("yours_open")) {
      /* A second request queues while the first one's round is open. */
      WAIT_FOR(get(&g_aside) == 2u, "the end of the round, put aside");
      waiting_writer(HOME);
      WAIT_FOR(arts_home_grantreq_queue_pending(&desc()->pending_rw),
               "the home's own request");
      arts_dispatch_let_go(1u);
    }
    on(b, 5u, 0u);
    return;
  case 5: /* the taker meets the order that names it */
    if (mode_is("asked_as_it_came")) {
      put(&g_go, 1u);
    }
    if (mode_is("yours_closed")) {
      WAIT_FOR(word() == (1u | ARTS_GRANT_CLOSED),
               "the order noted on the closed word");
      (void)expect(desc()->cache.incoming_new_owner == b && get(&g_runs) == 0u,
                   "an order for this rank was not noted on the closed word");
      arts_db_grant_reopen(&desc()->cache);
    }
    WAIT_FOR(get(&g_runs) == 1u, "the writer whose rank has the right");
    (void)expect(get(&g_came[MSG_DB_GRANT_RESPONSE]) == 0u,
                 "a right was shipped to the rank that has it");
    /* The right stayed, whatever hold is left; yours_open: until the next
     * order. */
    if (!mode_is("yours_open")) {
      WAIT_FOR(word() == HELD(1), "the turn over's hold and its writer's");
    }
    arts_db_grant_release_commit(&desc()->cache);
    on(HOME, 6u, 0u);
    return;
  case 6:
    if (mode_is("turn_over_trails")) {
      WAIT_FOR(get(&g_aside) == 2u, "the end of the round, put aside");
      return; /* the destroy and the rest: trails_edt */
    }
    WAIT_FOR(get(&g_came[MSG_DB_TURN_OVER]) == 1u, "the end of the round");
    return;
  default:
    return;
  }
}
/* turn_over_trails, after every writer completed: the block is destroyed, and
 * only then does the end of its round act. */
static void trails_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_db_destroy(atomic_load_explicit(&g_x, memory_order_acquire));
  WAIT_FOR(atomic_load_explicit(&g_pinned->destroy_round.due,
                                memory_order_acquire) == ARTS_DB_ROUND_BEGUN,
           "the destroy round's end");
  (void)expect(
      atomic_load_explicit(&g_pinned->grant_baton, memory_order_acquire) != 0u,
      "the round ended before its last message");
  arts_dispatch_let_go(1u);
  WAIT_FOR(atomic_load_explicit(&g_pinned->grant_baton, memory_order_acquire) ==
               0u,
           "the trailing message to end the round");
  arts_shared_release(&g_pin);
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " %s\n", g_mode);
  }
}

static void act(unsigned int step, uint64_t v) {
  if (step == 99u) {
    waiting_writer(arts_get_current_rank());
    return;
  }
  if (mode_is("refused") || mode_is("later_order_at_once")) {
    refused(step, v);
  } else if (mode_is("split_store")) {
    split_store(step, v);
  } else if (mode_is("there_and_back")) {
    there_and_back(step, v);
  } else {
    yours(step, v);
  }
}

/* ---- the run ---- */

/* On every rank, reading the block: its descriptor, for the steps. */
static void known_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_guid_t x = (arts_guid_t)paramv[0];
  arts_shared_ptr_t h = arts_route_table_lookup_db(x);
  atomic_store_explicit(&g_desc, (struct arts_db_s *)arts_shared_get(h),
                        memory_order_release);
  arts_shared_release(&h);
  atomic_store_explicit(&g_x, x, memory_order_release);
}
/* Rank 1 takes the right, for the modes that start there. */
static void takes_edt(EDT_ARGS) { UNUSED_ARGS; }
static void begin_edt(EDT_ARGS) {
  UNUSED_ARGS;
  on((unsigned int)paramv[0], 0u, 0u);
}

/* After every writer and step: each rank's landings all went back. */
static void landings_edt(EDT_ARGS) {
  UNUSED_ARGS;
#ifdef ARTS_DEBUG_LANDING_BALANCE
  WAIT_FOR(arts_db_landings_outstanding() == 0, "a landing nobody returned");
#endif
}
static void verify_edt(EDT_ARGS) {
  UNUSED_ARGS;
  const uint64_t *v = (const uint64_t *)depv[1].ptr;
  if (expect(v != NULL && v[0] == MARKER && v[1] == paramv[0],
             "the block does not hold one step a waiting writer") &&
      arts_test_status() == 0) {
    printf("PASS: " NAME " %s\n", g_mode);
  }
}
static void shutdown_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_shutdown();
}

static arts_guid_t group(void) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  h.auto_destroy = true;
  return arts_event_create(&h);
}
static arts_guid_t edt(arts_edt_t f, unsigned int rank, uint64_t p0,
                       uint32_t depc, arts_guid_t g) {
  uint64_t p[1] = {p0};
  return arts_edt_create(f, 1, p, depc, NULL,
                         &(arts_edt_hint_t){.rank = rank,
                                            .group = g,
                                            .worker = ARTS_HINT_ANY_WORKER});
}

void main_edt(EDT_ARGS) {
  UNUSED_ARGS;
  void *addr = NULL;
  arts_guid_t x =
      arts_db_create(&addr, 2u * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = HOME});
  ((uint64_t *)addr)[0] = MARKER;
  ((uint64_t *)addr)[1] = 0u;
  arts_db_release(x);
  bool far_holder = mode_is("split_store") || mode_is("there_and_back");
  bool trails = mode_is("turn_over_trails");
  arts_guid_t known = group(), taken = group(), over = group(),
              landed = group(), verified = group();

  arts_guid_t shut = edt(shutdown_edt, HOME, 0u, 1, NULL_GUID);
  arts_add_dependence(verified, shut, 0, DB_MODE_SCALAR);
  if (trails) {
    arts_guid_t t = edt(trails_edt, HOME, 0u, 1, verified);
    arts_add_dependence(landed, t, 0, DB_MODE_SCALAR);
  } else {
    arts_guid_t ver =
        edt(verify_edt, HOME, mode_is("yours_open") ? 2u : 1u, 2, verified);
    arts_add_dependence(landed, ver, 0, DB_MODE_SCALAR);
    arts_add_dependence(x, ver, 1, DB_MODE_RO);
  }
  for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
    arts_guid_t l = edt(landings_edt, r, 0u, 1, landed);
    arts_add_dependence(over, l, 0, DB_MODE_SCALAR);
  }
  arts_guid_t b = edt(begin_edt, HOME, far_holder ? 1u : HOME, 1, over);
  arts_add_dependence(taken, b, 0, DB_MODE_SCALAR);
  arts_guid_t t = edt(takes_edt, far_holder ? 1u : HOME, 0u, 2, taken);
  arts_add_dependence(known, t, 0, DB_MODE_SCALAR);
  arts_add_dependence(x, t, 1, DB_MODE_RW);
  for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
    arts_guid_t k = edt(known_edt, r, (uint64_t)x, 1, known);
    arts_add_dependence(x, k, 0, DB_MODE_RO);
  }
  arts_event_satisfy_slot(known, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(taken, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(over, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(landed, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(verified, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) {
  const char *h = getenv("GRANT_ORDER_HOLD_MS");
  g_hold_ms = h != NULL ? strtol(h, NULL, 10) : 0L;
  if (g_hold_ms <= 0L || argc < 2) {
    printf("FAIL: " NAME " <mode>, with GRANT_ORDER_HOLD_MS=<ms>\n");
    return 1;
  }
  g_mode = argv[1];
  arts_db_grant_step_hook = step_hook;
  arts_dispatch_aside_hook = aside_hook;
  return arts_rt(argc, argv);
}
