/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_move_forced — an EDT moves with the block it writes, and each message or
 * thread that can cross the move is held until it does (whitebox: VAL and INV;
 * arts/coherence/move.h).
 *
 * Usage: edt_move_forced <mode> <home>
 *
 * Rank A (0) makes block X, homed on `home`, and gives; B (1) takes and drives
 * the script; C (2) and D (3) are others that wait.  X has a mark, a count and
 * a filler.  Every writer adds one to the count and says what it must find
 * there; a reader says the same.  At the end every rank reads the total, X is
 * destroyed, no rank keeps a descriptor of it, and no landing is out.  A keeper
 * EDT has every worker of the rank that gives, so that what goes is in a deque.
 * A forced order waits for steps; EDT_MOVE_WAIT_MS bounds a wait only to end a
 * broken run.
 *
 * - writes: the EDT runs on B once, its home knows it, and then every rank in
 *   turn reads and writes the block; on the home of a cell whose home serves
 *   reads the home's buffer stays the same one
 * - joins: a second writer of B joins the EDT, and asks nobody
 * - held: a second writer of A holds the block: both stay
 * - next_before, next_between: C's order is noted at A before the close, or
 *   while the block is offered: the next owner travels
 * - order_back: the order reaches A after the give, before the home is told:
 *   kept, and sent on by MOVED
 * - order_late: and after: sent on by its own return
 * - there_and_back, chain: the right is at A again, or at a third rank, when
 *   the first return arrives
 * - noted_across: the order stands at A between its note and its step while
 *   the right leaves A and comes again: the install leaves the note
 * - asked_before: B's writer had asked before the EDT came: a later one
 *   joins, it waits for its turn and is answered without a grant
 * - yours_travels: that order is noted at A, and travels as "next: B"
 * - yours_noted: it reaches B's closed word
 * - opens_under_note: the word opens between that order's note and its step
 * - asked_as_it_came: B's writer decided to ask just before the right came
 * - parked_at_A: two writers of A come while the block is offered: one
 *   request
 * - parked_at_B: a second writer of B meets the word that is closed until the
 *   home answers: it asks nobody, and the opening serves it
 * - refused_parks: and B refuses: the undo wakes who parked
 * - two_blocks_undone: the second block's close fails, and the first one's
 *   undo meets an order for this very rank
 * - confirm_overtaken (HOME): MOVED is acted on before the CONFIRM of the
 *   grant that brought A the right
 * - redirect_closed, redirect_counted, redirect_after (OWNER): a read sent on
 *   to A comes while the block is offered, between the word and the trailer,
 *   or after the give
 * - redirect_marked (INV, OWNER): the read's bit is in A's list before the
 *   give takes it, its look at the word comes after: it goes back, and B's
 *   list names C
 * - map_travels (VAL, OWNER): C and A have the bytes the EDT came with: B sends
 *   neither of them any
 * - own_read_in_air (INV, OWNER): A's own fetch is answered after the EDT's
 *   round began
 * - held_then_drained, stale_then_named (INV, OWNER): a returned read is held
 *   at the home before the name, or comes between the name and the drain
 * - reply_late: B's read was sent before the EDT came, and is answered after
 *   the EDT's writes: the older bytes replace nothing
 * - publishes: (HOME) the EDT publishes and satisfies before the home has
 *   answered; (OWNER) a joiner publishes beside it
 * - releases: (HOME) the EDT releases the block in its body before the home has
 *   answered: the release waits, and the block's word keeps the hold
 * - announces: (HOME) the EDT makes the call before a synchronizing store of
 *   its block before the home has answered: the wait for the answer, which
 *   another thread entered in its queue, is announced
 * - downgrades: (HOME) the EDT turns its hold into a read before the answer,
 *   (OWNER) at once, and goes on reading while C writes
 * - create_held (OWNER): the block's create is still on its way
 * - late_credit (HOME): and so is its first credit
 * - credit_kept (HOME): B had a credit: the answer's is dropped
 * - destroy_told: a destroy follows, and only MOVED told the home of B
 * - map_max (OWNER, no run): an EDT that writes as many blocks as fit a
 *   message by all but their trailers stays, by the trailers alone, on the
 *   largest run VAL can have
 * - bad_trailer: a GIVE whose right declares more bytes than one can have ends
 *   the run at its receipt
 * - bad_word: a GIVE that brings the right to a rank whose word is not 0 ends
 *   the run at its install
 * - end_given, end_moved: the run ends with the gift, or its news, not acted
 *   on
 *
 * Under PURGE the right goes home with each turn, no order goes to a holder
 * and no home names one, so the modes of the orders are not there; two have a
 * script of their own and six more are there:
 * - request_waits: B's request was out before the EDT came: nothing closes
 *   it, and it is granted once the EDT's turn went home
 * - asked_as_it_came: the EDT holds the right when B's writer commits its
 *   request, which is granted after its turn (B the home: beside it)
 * - two_blocks_undone: A is the first block's home, whose tail stands between
 *   its look at A's own request and its hold while the block is closed and
 *   opened again: A's writer runs once
 * - tail_closes: A is the home, whose tail stands before it takes the right
 *   for C while the block is closed and given: C is served by the hand-back
 * - tail_refused: the same with a request of A's own
 * - tail_meets_return: C's own request brings the tail, and the hand-back is
 *   parked before the tail takes its step: the tail accepts it and serves C
 * - tail_after_open: B is the home: a request of its own that had waited for
 *   the right is served by the opening, one of C that came on the closed word
 *   and one of D that came on the open one by the EDT's idle edge
 * - bad_right: a GIVE that brings a written block without its right ends the
 *   run at its install
 */
#include "arts.h"

#include "../test_failure_status.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/move.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_steal.h"
#include "arts/event.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/deque.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME "edt_move_forced"
#define A 0u
#define B 1u
#define C 2u
#define D 3u
#define MARKER 0x6d6f766564212121ull
#define WORDS 512u
#define ANY 0xffffu
#ifdef ARTS_RETENTION_PURGE
#define PURGES true
/* Not the first block's in the mode that has both blocks written. */
#define SECOND_HOME B
#else
#define PURGES false
#define SECOND_HOME A
#endif
#ifdef ARTS_READ_SOURCE_OWNER
#define GATED true
#else
#define GATED false
#endif

static const char *g_mode = "";
static unsigned int g_home;
static uint64_t g_wait_ns;
static bool is(const char *m) { return strcmp(g_mode, m) == 0; }

static void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: " NAME " %s %u: rank %u: %s: %#llx, want %#llx\n", g_mode,
              g_home, arts_global_rank_id, what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}
static void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}
/* Once one wait has failed the later ones give up, so that the run ends. */
#define WAIT_FOR(cond, what)                                                   \
  do {                                                                         \
    const uint64_t _begin = arts_get_time_stamp();                             \
    while (!(cond)) {                                                          \
      if (arts_test_status() != 0 ||                                           \
          arts_get_time_stamp() - _begin > g_wait_ns) {                        \
        fail("the wait for " what " ended by its bound", 0u, 1u);              \
        break;                                                                 \
      }                                                                        \
    }                                                                          \
  } while (0)

typedef _Atomic(uint64_t) word_t;
static uint64_t get(word_t *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static void put(word_t *w, uint64_t v) {
  atomic_store_explicit(w, v, memory_order_release);
}
static uint64_t add(word_t *w) {
  return atomic_fetch_add_explicit(w, 1u, memory_order_acq_rel);
}

/* ---- the blocks on this rank ---- */

static word_t g_x[2]; /* X, and a second written block, 0 where none is */

/* The caller holds the block, or it outlives the look. */
static struct arts_db_s *desc(unsigned int k) {
  arts_shared_ptr_t h = arts_route_table_lookup_db((arts_guid_t)get(&g_x[k]));
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  arts_shared_release(&h);
  return db;
}
static unsigned int word(unsigned int k) {
  struct arts_db_s *db = desc(k);
  return db == NULL ? 0u
                    : atomic_load_explicit(&db->cache.writer_count,
                                           memory_order_acquire);
}
#define HELD(n) (ARTS_GRANT_OWN | (unsigned int)(n))

/* ---- the hooks ---- */

/* Per message type of X, or of the gift: how many came to act here, how many of
 * them are to be put aside, how many were, and the place of the last. */
static word_t g_came[MSG_COUNT], g_put[MSG_COUNT], g_asided[MSG_COUNT],
    g_place[MSG_COUNT];
static word_t g_places;
static word_t g_payloads; /* answers to a read of X that brought bytes here */

static bool of_the_gift(unsigned int type) {
  return type == MSG_EDT_STEAL_OFFER || type == MSG_EDT_STEAL_TAKE ||
         type == MSG_EDT_STEAL_GIVE;
}
static bool names_x(const struct arts_msg_header_s *packet) {
  arts_guid_t db;
  if (packet->message_type < MSG_DB_GRANT_REQUEST ||
      packet->size < sizeof(*packet) + sizeof(db)) {
    return false;
  }
  memcpy(&db, (const char *)packet + sizeof(*packet), sizeof(db));
  return db != NULL_GUID && db == (arts_guid_t)get(&g_x[0]);
}
static word_t g_creates; /* EDTs that other ranks made here */
static bool aside_hook(const struct arts_msg_header_s *packet) {
  const unsigned int type = packet->message_type;
  if (type == MSG_EDT_CREATE) {
    (void)add(&g_creates);
  }
  if (!of_the_gift(type) && !names_x(packet)) {
    return false;
  }
  (void)add(&g_came[type]);
#ifdef ARTS_VALIDITY_VAL
  if (type == MSG_DB_SNAPSHOT_RESPONSE &&
      ((const struct arts_msg_snapshot_response_packet_s *)packet)
              ->data_present != 0u) {
    (void)add(&g_payloads);
  }
#endif
  if (type == MSG_EDT_STEAL_GIVE && strncmp(g_mode, "bad_", 4) == 0) {
    /* No node or list has this message yet. */
    struct arts_msg_move_right_s *right =
        (struct arts_msg_move_right_s
             *)(uintptr_t)((const struct arts_msg_edt_steal_give_packet_s *)
                               packet +
                           1);
    if (is("bad_right")) {
      right->flags &= (uint8_t)~ARTS_MOVE_OWN;
    } else if (is("bad_word")) {
      atomic_store_explicit(&desc(0)->cache.writer_count, HELD(0),
                            memory_order_relaxed);
    } else {
      right->trailer_size = arts_db_move_trailer_max() + 8u;
    }
  }
  const uint64_t left = get(&g_put[type]);
  if (left == 0u) {
    return false;
  }
  put(&g_put[type], left - 1u);
  put(&g_place[type], add(&g_places));
  (void)add(&g_asided[type]);
  return true;
}

/* A thread is held at one step of one kind at a time.  A progress thread that
 * is held has the rest of the messages it reaped, which no other thread can act
 * on. So what a hold waits for is sent once the thread is held (`tells`), or
 * the thread is held in a message that was put aside, which it acts on with
 * nothing else in its hands (let_and_hold). */
enum { MOVE_STEP = 1, GRANT_STEP, LIST_STEP };
static word_t g_move[ARTS_MOVE_STEP_STARTED + 1], g_grant[12], g_list[16];
static word_t g_hold, g_held, g_go;

static void reached(unsigned int kind, unsigned int step) {
  uint64_t at = ((uint64_t)kind << 8) + step;
  if (atomic_compare_exchange_strong_explicit(
          &g_hold, &at, 0u, memory_order_acq_rel, memory_order_relaxed)) {
    put(&g_held, 1u);
    WAIT_FOR(get(&g_go) != 0u, "the script to let a held thread go");
    put(&g_go, 0u);
    put(&g_held, 0u);
  }
}
/* Beside it, one that a mode with two held threads has at SHUT. */
static word_t g_second_hold, g_second_held, g_second_go;
static void second_reached(void) {
  uint64_t one = 1u;
  if (atomic_compare_exchange_strong_explicit(&g_second_hold, &one, 0u,
                                              memory_order_acq_rel,
                                              memory_order_relaxed)) {
    put(&g_second_held, 1u);
    WAIT_FOR(get(&g_second_go) != 0u, "the script to let a held thread go");
  }
}
static void hold_at(unsigned int kind, unsigned int step) {
  put(&g_hold, ((uint64_t)kind << 8) + step);
}
static word_t g_comes; /* on a taker, the EDT it asks for */
static void move_step(unsigned int step, arts_guid_t object, uint64_t value) {
  (void)value;
  (void)add(&g_move[step]);
  if (GATED && step == ARTS_MOVE_STEP_OPENED) {
    /* The answer opens the word first and is the EDT's last wait after it. */
    arts_shared_ptr_t h =
        arts_route_table_lookup_edt((arts_guid_t)get(&g_comes));
    struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(h);
    expect("an EDT that waits for its word to open",
           edt != NULL && atomic_load_explicit(&edt->acquire_remaining,
                                               memory_order_acquire) != 0u,
           1u);
    arts_shared_release(&h);
  }
  if (step != ARTS_MOVE_STEP_SHUT || object == (arts_guid_t)get(&g_x[0])) {
    reached(MOVE_STEP, step);
    if (step == ARTS_MOVE_STEP_SHUT) {
      second_reached();
    }
  }
}
static void grant_step(arts_guid_t db, unsigned int step, uint64_t value) {
  (void)value;
  if (db == (arts_guid_t)get(&g_x[0])) {
    (void)add(&g_grant[step]);
    reached(GRANT_STEP, step);
  }
}
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
static void list_step(arts_guid_t db, unsigned int step) {
  if (db == (arts_guid_t)get(&g_x[0])) {
    (void)add(&g_list[step]);
    if (step == ARTS_DB_INV_LIST_STEP_DRAINED && g_home == B) {
      expect("answers before the held reads went on",
             get(&g_move[ARTS_MOVE_STEP_ANSWERED]), 0u);
    }
    reached(LIST_STEP, step);
  }
}
#endif

/* The ask of the taker, and what the giver gives for it. */
static word_t g_ask; /* the victim, plus one */
static word_t g_pick[2];
static word_t g_nones;

static word_t g_giver_stands; /* 1: is to, 2: does */
static bool ask_hook(unsigned int *victim, unsigned int *want) {
  if (get(&g_giver_stands) == 1u) {
    put(&g_giver_stands, 2u);
    WAIT_FOR(get(&g_giver_stands) == 0u, "the giver to go on");
  }
  const uint64_t from = get(&g_ask);
  if (from == 0u) {
    return false;
  }
  put(&g_ask, 0u);
  *victim = (unsigned int)from - 1u;
  *want = 2u;
  return true;
}
static unsigned int pick_hook(unsigned int asker, struct arts_edt_s **edts,
                              unsigned int most) {
  (void)asker;
  (void)most;
  unsigned int n = 0;
  struct arts_edt_s *other[64];
  unsigned int others = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    struct arts_edt_s *edt;
    while (others < 64u && (edt = (struct arts_edt_s *)arts_deque_pop_back(
                                arts_node_info.deque[t])) != NULL) {
      if (edt->guid == (arts_guid_t)get(&g_pick[0]) ||
          edt->guid == (arts_guid_t)get(&g_pick[1])) {
        edts[n++] = edt;
      } else {
        other[others++] = edt;
      }
    }
  }
  while (others != 0u) {
    (void)arts_deque_push_front(arts_thread_info.my_deque, other[--others], 0);
  }
  expect("EDTs found for the ask", n, get(&g_pick[1]) != 0u ? 2u : 1u);
  return n;
}
static void steal_step(unsigned int step, arts_guid_t edt, uint64_t value) {
  (void)edt;
  (void)value;
  if (step == ARTS_STEAL_STEP_NONE_SENT) {
    (void)add(&g_nones);
  }
}
static bool refuse_hook(arts_guid_t db, uint64_t size) {
  (void)size;
  return is("refused_parks") && db == (arts_guid_t)get(&g_x[0]);
}

/* ---- EDTs ---- */

#define EDT_ARGS                                                               \
  uint32_t paramc, const uint64_t *paramv, uint32_t depc, arts_edt_dep_t depv[]
#define UNUSED_ARGS                                                            \
  (void)paramc;                                                                \
  (void)paramv;                                                                \
  (void)depc;                                                                  \
  (void)depv

static arts_guid_t latch(void) {
  const arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(1);
  return arts_event_create(&h);
}
static bool over(arts_guid_t event) {
  arts_shared_ptr_t h = arts_route_table_lookup_event(event);
  const struct arts_event_s *e =
      (const struct arts_event_s *)arts_shared_get(h);
  const uint64_t state =
      atomic_load_explicit(&e->simple.state, memory_order_acquire);
  arts_shared_release(&h);
  return (int32_t)(uint32_t)state <= 0;
}

static arts_guid_t edt_on(unsigned int rank, arts_edt_t body, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          const arts_edt_dep_t *depv, arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion;
  return arts_edt_create(body, paramc, paramv, depc, depv, &h);
}

/* Who touches X, by role: the EDT that goes, a joiner, a waiter. */
enum { GOES, JOINS, WAITS, READS, ROLES };
static word_t g_ran[ROLES], g_in[ROLES];
static word_t g_end;  /* a body told to stay may end */
static word_t g_open; /* the announcements outstanding behind a body's own */
enum {
  STAYS = 1,      /* before its write */
  PUBLISHES = 2,  /* after it, and satisfies its event, then stays */
  DOWNGRADES = 4, /* writes nothing */
  READ_TOO = 8,   /* the block of slot 1 is read */
  RELEASES = 16,  /* after its write, then stays */
  ANNOUNCES = 32, /* its write, then stays */
};
enum { W_ROLE, W_FLAGS, W_FINDS, W_RANK, W_EVENT, W_COUNT };

static void check(const char *what, const uint64_t *v, uint64_t finds) {
  if (v == NULL) {
    fail(what, 0u, 1u);
    return;
  }
  expect("X's mark", v[0], MARKER);
  for (unsigned int i = 2; i < WORDS; i++) {
    if (v[i] != MARKER + i) {
      fail("X's filler", v[i], MARKER + i);
      return;
    }
  }
  const uint64_t n =
      atomic_load_explicit((_Atomic(uint64_t) *)&v[1], memory_order_relaxed);
  if (finds != ANY && n != finds) {
    fail(what, n, finds);
  }
}
static void write_one(uint64_t *v) {
  (void)atomic_fetch_add_explicit((_Atomic(uint64_t) *)&v[1], 1u,
                                  memory_order_relaxed);
}
static void stay(void) {
  WAIT_FOR(get(&g_end) != 0u, "a body to be told to end");
}

static void writer_edt(EDT_ARGS) {
  (void)paramc;
  const unsigned int role = (unsigned int)paramv[W_ROLE];
  const unsigned int flags = (unsigned int)paramv[W_FLAGS];
  uint64_t *v = (uint64_t *)depv[0].ptr;
  if (paramv[W_RANK] != ANY) {
    expect("the rank a writer runs on", arts_global_rank_id, paramv[W_RANK]);
  }
  if (GATED && role == GOES && arts_global_rank_id != A) {
    expect("answers before the EDT began",
           get(&g_move[ARTS_MOVE_STEP_ANSWERED]) != 0u, 1u);
  }
  check("the writes a writer finds", v, paramv[W_FINDS]);
  (void)add(&g_in[role]);
  if ((flags & STAYS) != 0u) {
    stay();
  }
  if ((flags & DOWNGRADES) != 0u) {
    arts_db_downgrade_release((arts_guid_t)depv[0].guid);
    (void)add(&g_in[role]);
    stay();
    check("a downgraded hold's bytes", v, paramv[W_FINDS]);
  } else {
    if ((flags & ANNOUNCES) != 0u) {
      arts_db_sync_before_store((arts_guid_t)depv[0].guid);
      put(&g_open,
          atomic_load_explicit(arts_db_sync_outstanding, memory_order_acquire) &
              ((UINT64_C(1) << ARTS_DB_SYNC_OUTSTANDING_BITS) - 1u));
    }
    write_one(v);
  }
  if ((flags & ANNOUNCES) != 0u) {
    (void)add(&g_in[role]);
    stay();
  }
  if ((flags & READ_TOO) != 0u) {
    check("the block it reads", (const uint64_t *)depv[1].ptr, 0u);
  } else if (depc > 1u) {
    write_one((uint64_t *)depv[1].ptr);
  }
  if ((flags & RELEASES) != 0u) {
    arts_db_release((arts_guid_t)depv[0].guid);
    (void)add(&g_in[role]);
    stay();
  }
  if ((flags & PUBLISHES) != 0u) {
    arts_db_publish((arts_guid_t)depv[0].guid);
    arts_event_satisfy_slot((arts_guid_t)paramv[W_EVENT], NULL_GUID,
                            ARTS_EVENT_LATCH_DECR_SLOT);
    (void)add(&g_in[role]);
    stay();
  }
  (void)add(&g_ran[role]);
}
static void reader_edt(EDT_ARGS) {
  (void)paramc;
  (void)depc;
  check("the writes a reader finds", (const uint64_t *)depv[0].ptr,
        paramv[W_FINDS]);
  (void)add(&g_ran[READS]);
}

struct as_s {
  unsigned int role, flags;
  uint64_t finds, rank;
  arts_guid_t event, done;
};
/* A writer of X on `rank`, and of the second block, or reading it. */
static arts_guid_t writer_on(unsigned int rank, struct as_s as, bool both) {
  const uint64_t p[W_COUNT] = {as.role, as.flags, as.finds, as.rank,
                               (uint64_t)as.event};
  const arts_edt_dep_t in[2] = {
      {.guid = (arts_guid_t)get(&g_x[0]), .mode = DB_MODE_RW},
      {.guid = (arts_guid_t)get(&g_x[1]),
       .mode = (as.flags & READ_TOO) != 0u ? DB_MODE_RO : DB_MODE_RW}};
  return edt_on(rank, writer_edt, W_COUNT, p, both ? 2u : 1u, in, as.done);
}
static arts_guid_t reader_on(unsigned int rank, uint64_t finds,
                             arts_guid_t done) {
  const uint64_t p[W_COUNT] = {READS, 0, finds, ANY, 0};
  const arts_edt_dep_t in = {.guid = (arts_guid_t)get(&g_x[0]),
                             .mode = DB_MODE_RO};
  return edt_on(rank, reader_edt, W_COUNT, p, 1, &in, done);
}

/* ---- a function on another rank ---- */

typedef void (*fn_t)(uint64_t a, uint64_t b);
static void call_edt(EDT_ARGS) {
  UNUSED_ARGS;
  ((fn_t)(uintptr_t)paramv[0])(paramv[1], paramv[2]);
}
/* Runs f there and waits for its end; there has a worker for it. */
static void at(unsigned int rank, fn_t f, uint64_t a, uint64_t b) {
  if (rank == arts_global_rank_id) {
    f(a, b);
    return;
  }
  const uint64_t p[3] = {(uint64_t)(uintptr_t)f, a, b};
  const arts_guid_t done = latch();
  edt_on(rank, call_edt, 3, p, 0, NULL, done);
  WAIT_FOR(over(done), "a function on another rank");
}

static void f_aside(uint64_t type, uint64_t n) { put(&g_put[type], n); }
static void f_asided(uint64_t type, uint64_t n) {
  WAIT_FOR(get(&g_asided[type]) == n, "a message put aside");
}
static void f_let(uint64_t type, uint64_t unused) {
  (void)unused;
  WAIT_FOR(get(&g_asided[type]) != 0u, "the message to let go");
  arts_dispatch_let_go((unsigned int)get(&g_place[type]));
}
static void f_named(uint64_t rank, uint64_t number) {
#ifdef ARTS_RETENTION_PURGE
  /* No home names a holder. */
  (void)rank;
  (void)number;
#else
  const unsigned int want =
      arts_db_holder_word((unsigned int)rank, (unsigned int)number);
  WAIT_FOR(atomic_load_explicit(&desc(0)->rw_holder, memory_order_acquire) ==
               want,
           "the home's name");
#endif
}
static void f_moved(uint64_t step, uint64_t n) {
  WAIT_FOR(get(&g_move[step]) >= n, "a step of the move");
}
static void f_listed(uint64_t step, uint64_t n) {
  WAIT_FOR(get(&g_list[step]) >= n, "a step of the reader list");
}
static void f_hold(uint64_t kind, uint64_t step) {
  hold_at((unsigned int)kind, (unsigned int)step);
}
static void f_go(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
  WAIT_FOR(get(&g_held) != 0u, "a held thread");
  put(&g_go, 1u);
}
static void f_came(uint64_t type, uint64_t n) {
  WAIT_FOR(get(&g_came[type]) >= n, "a message");
}
/* How many had come before the script waits for one more. */
static word_t g_came_first;
static void f_note(uint64_t type, uint64_t unused) {
  (void)unused;
  put(&g_came_first, get(&g_came[type]));
}
static void f_more(uint64_t type, uint64_t n) {
  WAIT_FOR(get(&g_came[type]) >= get(&g_came_first) + n, "one more message");
}
static void f_count(uint64_t type, uint64_t n) {
  expect("messages of a type", get(&g_came[type]), n);
}
static void f_ask(uint64_t giver, uint64_t edt) {
  put(&g_comes, edt);
  put(&g_ask, giver + 1u);
}
static void f_waits(uint64_t finds, uint64_t done) {
  writer_on(arts_global_rank_id,
            (struct as_s){.role = WAITS,
                          .finds = finds,
                          .rank = arts_global_rank_id,
                          .done = (arts_guid_t)done},
            false);
}
static void f_reads(uint64_t finds, uint64_t done) {
  reader_on(arts_global_rank_id, finds, (arts_guid_t)done);
}

/* An EDT of its own on `rank`, whose end this one does not wait for here. */
static void on(unsigned int rank, fn_t f, uint64_t a, uint64_t b) {
  const uint64_t p[3] = {(uint64_t)(uintptr_t)f, a, b};
  edt_on(rank, call_edt, 3, p, 0, NULL, NULL_GUID);
}

/* A hold on another rank than the giver's, and the giver told of it: by the
 * arrival of an EDT, since its workers are all kept. */
static word_t g_tells, g_creates_first;
static void f_told(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
}
static void f_tells(uint64_t rank, uint64_t unused) {
  (void)unused;
  put(&g_tells, 1u);
  WAIT_FOR(get(&g_held) != 0u, "the handler that is to stand");
  on((unsigned int)rank, f_told, 0, 0);
}
static void f_tells_soon(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
  WAIT_FOR(get(&g_tells) != 0u, "the EDT that tells of the hold");
}
static void notes_creates(void) { put(&g_creates_first, get(&g_creates)); }
static void told(void) {
  WAIT_FOR(get(&g_creates) > get(&g_creates_first), "the news of the hold");
}

/* One access of X on `rank`, from its create to its end. */
static void turn(unsigned int rank, arts_db_access_mode_t mode,
                 uint64_t finds) {
  const arts_guid_t done = latch();
  if (mode == DB_MODE_RO) {
    reader_on(rank, finds, done);
  } else {
    writer_on(rank,
              (struct as_s){
                  .role = JOINS, .finds = finds, .rank = rank, .done = done},
              false);
  }
  WAIT_FOR(over(done), "a turn at the block");
}

/* The waiters of the mode: made by one part, their ends awaited by the
 * driver. */
static word_t g_waiter, g_also; /* their latches, on the driver */
static uint64_t waiter(void) { return get(&g_waiter); }
static uint64_t also_waits(void) { return get(&g_also); }
static void waited(void) {
  WAIT_FOR(over((arts_guid_t)waiter()), "the writer that waits to end");
}
static void also_waited(void) {
  WAIT_FOR(over((arts_guid_t)also_waits()), "the second writer to end");
}

/* ---- the giver ---- */

/* The parts of a mode that run on the giver, whose workers are all kept: before
 * the ask, after it, and once the EDT has gone. */
struct gift_s {
  void (*before)(void);
  void (*between)(void);
  void (*after)(void);
  unsigned int flags; /* the EDT's */
  bool both;          /* it holds the second block too */
  bool more;          /* a second writer of X beside it */
  bool stays;
  uint64_t finds;
};
static struct gift_s g_gift[2]; /* the mode's first, and its second */

static word_t g_kept, g_free;
static void block_edt(EDT_ARGS) {
  UNUSED_ARGS;
  (void)add(&g_kept);
  WAIT_FOR(get(&g_free) != 0u, "the keeper's end");
}

static void ready(arts_guid_t guid) {
  arts_shared_ptr_t h = arts_route_table_lookup_edt(guid);
  struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(h);
  WAIT_FOR(
      atomic_load_explicit(&edt->acquire_remaining, memory_order_acquire) == 0u,
      "the EDT that goes to hold what it names");
  arts_shared_release(&h);
}

/* paramv: which gift, the taker, whether this rank has the driver, the EDTs'
 * latch. */
static void keeper_edt(EDT_ARGS) {
  UNUSED_ARGS;
  const struct gift_s *g = &g_gift[paramv[0]];
  const unsigned int taker = (unsigned int)paramv[1];
  const unsigned int me = arts_global_rank_id;
  const unsigned int others =
      arts_node_info.worker_thread_count - 1u - (unsigned int)paramv[2];
  put(&g_kept, 0u);
  put(&g_free, 0u);
  for (unsigned int i = 0; i < others; i++) {
    edt_on(me, block_edt, 0, NULL, 0, NULL, NULL_GUID);
  }
  WAIT_FOR(get(&g_kept) == others, "every worker to be kept");
  const struct as_s as = {.role = GOES,
                          .flags = g->flags,
                          .finds = g->more ? ANY : g->finds,
                          .rank = g->stays ? me : taker,
                          .event = (arts_guid_t)get(&g_x[1]),
                          .done = (arts_guid_t)paramv[3]};
  const arts_guid_t edt = writer_on(me, as, g->both);
  ready(edt);
  put(&g_pick[0], (uint64_t)edt);
  put(&g_pick[1], 0u);
  if (g->more) {
    struct as_s second = as;
    second.done = (arts_guid_t)also_waits();
    const arts_guid_t also = writer_on(me, second, false);
    ready(also);
    put(&g_pick[1], (uint64_t)also);
    expect("a block with two writers", word(0), HELD(2));
  } else {
    WAIT_FOR(arts_grant_sole(word(0)), "the EDT's hold to be the only one");
  }
  if (g->before != NULL) {
    g->before();
  }
  const uint64_t given = get(&g_move[ARTS_MOVE_STEP_GIVEN]);
  const uint64_t nones = get(&g_nones);
  on(taker, f_ask, me, (uint64_t)edt);
  if (g->between != NULL) {
    g->between();
  }
  if (g->stays) {
    WAIT_FOR(get(&g_nones) == nones + 1u, "the ask to be answered with none");
    expect("EDTs given", get(&g_move[ARTS_MOVE_STEP_GIVEN]), given);
  } else {
    WAIT_FOR(get(&g_move[ARTS_MOVE_STEP_GIVEN]) == given + 1u,
             "the gift to leave");
  }
  if (g->after != NULL) {
    g->after();
  }
  put(&g_free, 1u);
}
/* Starts gift `which` from `giver` to `taker`; the latch is its EDT's end. With
 * `held`, a handler of this rank is to stand in it, and the giver, which waits
 * in `after`, is told so. */
static arts_guid_t gives_and(unsigned int which, unsigned int giver,
                             unsigned int taker, bool held) {
  const arts_guid_t done = latch();
  const uint64_t p[4] = {which, taker, giver == arts_global_rank_id,
                         (uint64_t)done};
  const arts_guid_t kept = latch();
  edt_on(giver, keeper_edt, 4, p, 0, NULL, kept);
  if (held) {
    WAIT_FOR(get(&g_held) != 0u, "the handler that is to stand");
    on(giver, f_told, 0, 0);
  }
  WAIT_FOR(over(kept), "the keeper to end");
  return done;
}
static arts_guid_t gives(unsigned int which, unsigned int giver,
                         unsigned int taker) {
  return gives_and(which, giver, taker, false);
}
static void gift(unsigned int which, unsigned int giver, unsigned int taker) {
  const arts_guid_t done = gives(which, giver, taker);
  WAIT_FOR(over(done), "the EDT that went to end");
}

/* ---- the modes ---- */

#define DRIVER B
static uint64_t g_total; /* the driver's: the writes there must be */

static const void *buffer(void) {
  arts_shared_ptr_t h = arts_db_buf_acquire(&desc(0)->cache);
  const void *b = arts_shared_get(h);
  arts_shared_release(&h);
  return b;
}
static word_t g_buffer;
static void f_buffer(uint64_t again, uint64_t unused) {
  (void)unused;
  if (again == 0u) {
    put(&g_buffer, (uint64_t)(uintptr_t)buffer());
  } else {
    expect("the home's buffer", (uint64_t)(uintptr_t)buffer(), get(&g_buffer));
  }
}

#ifdef ARTS_RETENTION_PURGE
/* What the assertion "a holder sends no request" goes by: whether the right
 * that was here last had come with an EDT, or by a grant. */
static void f_mark(uint64_t want, uint64_t unused) {
  (void)unused;
  if (g_home != B) { /* whose right comes by hand-backs */
    expect(
        "the mark of a right that moved",
        atomic_load_explicit(&desc(0)->cache.right_moved, memory_order_relaxed),
        want);
  }
}
#endif
static void m_writes(void) {
  if (!GATED) {
    at(g_home, f_buffer, 0, 0);
  }
  gift(0, A, B);
  at(g_home, f_named, B, 1);
#ifndef ARTS_RETENTION_PURGE
  const unsigned int tenure =
      atomic_load_explicit(&desc(0)->cache.tenure, memory_order_relaxed);
  expect("the taker's tenure", tenure, ARTS_DB_TENURE_MOVED | 1u);
#else
  f_mark(1, 0);
#endif
  g_total = 1u;
  for (unsigned int r = 0; r < arts_global_rank_count; r++) {
    turn(r, DB_MODE_RO, g_total);
    turn(r, DB_MODE_RW, g_total++);
  }
#ifdef ARTS_RETENTION_PURGE
  f_mark(0, 0);
#endif
  if (!GATED) {
    at(g_home, f_buffer, 1, 0);
  }
}

static void answered(uint64_t n) { f_moved(ARTS_MOVE_STEP_OPENED, n); }

static uint64_t credit(void) {
#ifdef ARTS_READ_SOURCE_HOME
  return atomic_load_explicit(&desc(0)->cache.home_pub_txid,
                              memory_order_acquire);
#else
  return 0u;
#endif
}
static void m_joins(void) {
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  answered(1);
  expect("the credit the answer brought", credit() != 0u,
         !GATED && g_home != B);
  const uint64_t asked = get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]);
  turn(B, DB_MODE_RW, ANY);
  expect("requests of a rank that has the right",
         get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]), asked);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 2u;
}

static void m_held(void) {
  gift(0, A, B);
  also_waited();
  g_total = 2u;
}

#ifndef ARTS_RETENTION_PURGE
static void f_granted(uint64_t step, uint64_t n) {
  WAIT_FOR(get(&g_grant[step]) >= n, "a step of the write axis");
}
/* C asks, and its order is noted at A, whose hold is then all that is left. */
static void c_asks(void) { at(C, f_waits, 1, waiter()); }
static void next_before(void) {
  c_asks();
  WAIT_FOR(word(0) == 1u, "C's order");
}
static void m_next(void) {
  gift(0, A, B);
  waited();
  at(C, f_count, MSG_DB_GRANT_RESPONSE, 1);
  at(g_home, f_named, C, 2);
  g_total = 2u;
}
#endif
static void take_aside(void) { f_aside(MSG_EDT_STEAL_TAKE, 1); }
#ifndef ARTS_RETENTION_PURGE
static void next_between(void) {
  f_asided(MSG_EDT_STEAL_TAKE, 1);
  expect("a block that is offered", word(0), HELD(1) | ARTS_GRANT_CLOSED);
  c_asks();
  WAIT_FOR(word(0) == (1u | ARTS_GRANT_CLOSED), "C's order");
  f_let(MSG_EDT_STEAL_TAKE, 0);
}

static void order_waits(void) {
  f_aside(MSG_DB_GRANT_INVALIDATE, 1);
  if (!is("order_late")) {
    at(g_home, f_aside, MSG_DB_MOVED, 1);
  }
  c_asks();
  f_asided(MSG_DB_GRANT_INVALIDATE, 1);
}
static void order_back(void) {
  f_let(MSG_DB_GRANT_INVALIDATE, 0);
  at(g_home, f_granted, ARTS_DB_GRANT_STEP_KEPT, 1);
  at(g_home, f_let, MSG_DB_MOVED, 0);
}
static void order_late(void) {
  at(g_home, f_moved, ARTS_MOVE_STEP_NAMED, 1);
  f_let(MSG_DB_GRANT_INVALIDATE, 0);
}
static void m_crosses(void) {
  gift(0, A, B);
  waited();
  at(g_home, f_named, C, 2);
  at(g_home, f_granted, ARTS_DB_GRANT_STEP_KEPT, 1);
  g_total = 2u;
}

/* Two moves while the return of the first order is held. */
static void return_waits(void) {
  f_aside(MSG_DB_GRANT_INVALIDATE, 1);
  at(g_home, f_aside, MSG_DB_ORDER_BACK, 1);
  at(C, f_waits, 2, waiter());
  f_asided(MSG_DB_GRANT_INVALIDATE, 1);
}
static void return_held(void) {
  f_let(MSG_DB_GRANT_INVALIDATE, 0);
  at(g_home, f_asided, MSG_DB_ORDER_BACK, 1);
}
static void m_twice(void) {
  const unsigned int last = is("chain") ? D : A;
  gift(0, A, B);
  gift(1, B, last);
  at(g_home, f_named, last, 2);
  at(g_home, f_let, MSG_DB_ORDER_BACK, 0);
  waited();
  at(g_home, f_named, C, 3);
  g_total = 3u;
}
#endif
/* Lets a message go and holds its handler at a step.  The thread that asks and
 * gives stands still until the other one has it. */
static void let_and_hold(uint64_t type, unsigned int kind, unsigned int step) {
  hold_at(kind, step);
  put(&g_giver_stands, 1u);
  WAIT_FOR(get(&g_giver_stands) == 2u, "the thread that gives to stand still");
  f_let(type, 0);
  WAIT_FOR(get(&g_held) != 0u, "the handler at its step");
  put(&g_giver_stands, 0u);
}
#ifndef ARTS_RETENTION_PURGE
static void note_stands(void) {
  f_aside(MSG_DB_GRANT_INVALIDATE, 1);
  at(C, f_waits, 2, waiter());
  f_asided(MSG_DB_GRANT_INVALIDATE, 1);
  let_and_hold(MSG_DB_GRANT_INVALIDATE, GRANT_STEP, ARTS_DB_GRANT_STEP_NOTED);
  expect("the word before the order's step", word(0), HELD(1));
}
static void m_noted_across(void) {
  gift(0, A, B);
  gift(1, B, A);
  at(g_home, f_named, A, 2);
  at(A, f_go, 0, 0);
  waited();
  at(g_home, f_named, C, 3);
  g_total = 3u;
}

static void yours_over(uint64_t overs) {
  at(g_home, f_came, MSG_DB_TURN_OVER, overs);
  f_count(MSG_DB_GRANT_RESPONSE, 0);
}
#endif
static void b_asks(uint64_t finds) {
  at(g_home, f_aside, MSG_DB_GRANT_REQUEST, 1);
  f_waits(finds, waiter());
  at(g_home, f_asided, MSG_DB_GRANT_REQUEST, 1);
}
#ifndef ARTS_RETENTION_PURGE
static void m_asked_before(void) {
  b_asks(ANY);
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  answered(1);
  turn(B, DB_MODE_RW, ANY);
  expect("a writer whose request is out ran", get(&g_ran[WAITS]), 0u);
  at(g_home, f_let, MSG_DB_GRANT_REQUEST, 0);
  waited();
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  yours_over(1);
  g_total = 3u;
}

static void yours_travels(void) {
  at(B, f_waits, ANY, waiter());
  WAIT_FOR(word(0) == 1u, "B's order");
}
static void m_yours_travels(void) {
  gift(0, A, B);
  waited();
  yours_over(1);
  at(g_home, f_named, B, 1);
  g_total = 2u;
}

static void m_yours_noted(void) {
  b_asks(ANY);
  f_aside(MSG_DB_MOVED_ANSWER, 1);
  const bool under = is("opens_under_note");
  if (under) {
    f_aside(MSG_DB_GRANT_INVALIDATE, 1);
  }
  const arts_guid_t done = gives(0, A, B);
  f_asided(MSG_DB_MOVED_ANSWER, 1);
  at(g_home, f_let, MSG_DB_GRANT_REQUEST, 0);
  if (under) {
    f_asided(MSG_DB_GRANT_INVALIDATE, 1);
    let_and_hold(MSG_DB_GRANT_INVALIDATE, GRANT_STEP, ARTS_DB_GRANT_STEP_NOTED);
    expect("the word before the order's step", word(0),
           HELD(1) | ARTS_GRANT_CLOSED);
    f_let(MSG_DB_MOVED_ANSWER, 0);
    answered(1);
    f_go(0, 0);
  } else {
    WAIT_FOR(word(0) == (1u | ARTS_GRANT_CLOSED), "the order's step");
    expect("a writer at the closed word ran", get(&g_ran[WAITS]), 0u);
    f_let(MSG_DB_MOVED_ANSWER, 0);
  }
  WAIT_FOR(over(done), "the EDT that went to end");
  waited();
  yours_over(1);
  g_total = 2u;
}
#endif
#ifdef ARTS_RETENTION_PURGE
/* On the home, whose queue nobody may serve before the right is there. */
static void f_queued(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
  WAIT_FOR(arts_home_grantreq_queue_pending(&desc(0)->pending_rw),
           "the request in the home's queue");
}
static void f_still_queued(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
  expect("requests in the home's queue while the EDT has the right",
         arts_home_grantreq_queue_pending(&desc(0)->pending_rw), 1u);
}
static void m_request_waits(void) {
  b_asks(1);
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  answered(1);
  at(g_home, f_let, MSG_DB_GRANT_REQUEST, 0);
  at(g_home, f_queued, 0, 0);
  at(g_home, f_still_queued, 0, 0);
  expect("a writer whose request is out ran", get(&g_ran[WAITS]), 0u);
  f_count(MSG_DB_GRANT_RESPONSE, 0);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  waited();
  f_count(MSG_DB_GRANT_RESPONSE, 1);
  g_total = 2u;
}
/* On B, while the right is at A. */
static void f_decides(uint64_t finds, uint64_t unused) {
  (void)unused;
  hold_at(GRANT_STEP, ARTS_DB_GRANT_STEP_UNSERVED);
  on(B, f_waits, finds, waiter());
  WAIT_FOR(get(&g_held) != 0u, "a writer that decided to ask");
}
static void b_decides(void) { at(B, f_decides, g_home == B ? ANY : 1, 0); }
static void m_asked_as_it_came(void) {
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  answered(1);
  const uint64_t asked = get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]);
  f_go(0, 0);
  WAIT_FOR(get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]) == asked + 1u,
           "the request that had been decided");
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  waited();
  g_total = 2u;
}
#else
static void m_asked_as_it_came(void) {
  hold_at(GRANT_STEP, ARTS_DB_GRANT_STEP_UNSERVED);
  on(B, f_waits, ANY, waiter());
  WAIT_FOR(get(&g_held) != 0u, "a writer that decided to ask");
  gift(0, A, B);
  f_go(0, 0);
  waited();
  yours_over(1);
  g_total = 2u;
}
#endif

/* Writers of A while the block is offered. */
static word_t g_asked_first; /* the requests of this rank before them */
static void parks(void) {
  f_asided(MSG_EDT_STEAL_TAKE, 1);
  put(&g_asked_first, get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]));
  f_waits(ANY, also_waits());
  f_waits(ANY, waiter());
  expect("requests for a closed block", get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]),
         get(&g_asked_first));
  expect("writers that met the closed word",
         get(&g_grant[ARTS_DB_GRANT_STEP_CLOSED]), 2u);
  f_let(MSG_EDT_STEAL_TAKE, 0);
}
static void asked_once(void) {
  expect("requests for two parked writers",
         get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]), get(&g_asked_first) + 1u);
}
static void m_parked(void) {
  gift(0, A, B);
  waited();
  also_waited();
  g_total = 3u;
}
static void m_parked_at_b(void) {
  f_aside(MSG_DB_MOVED_ANSWER, 1);
  const arts_guid_t done = gives(0, A, B);
  f_asided(MSG_DB_MOVED_ANSWER, 1);
  f_waits(ANY, waiter());
  expect("writers that met the closed word",
         get(&g_grant[ARTS_DB_GRANT_STEP_CLOSED]), 1u);
  f_let(MSG_DB_MOVED_ANSWER, 0);
  waited();
  WAIT_FOR(over(done), "the EDT that went to end");
  expect("requests of a rank that has the right",
         get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]), 0u);
  g_total = 2u;
}

static void refused(void) {
  at(B, f_asided, MSG_EDT_STEAL_OFFER, 1);
  f_waits(ANY, waiter());
  expect("a refused block's word", word(0), HELD(1) | ARTS_GRANT_CLOSED);
  at(B, f_let, MSG_EDT_STEAL_OFFER, 0);
}
static void refused_over(void) {
  expect("EDTs opened again", get(&g_move[ARTS_MOVE_STEP_UNDONE]), 1u);
  expect("the word after the undo", word(0), HELD(2));
  expect("requests of a rank that kept the right",
         get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]), 0u);
}
static void m_refused(void) {
  f_aside(MSG_EDT_STEAL_OFFER, 1);
  gift(0, A, B);
  waited();
  g_total = 2u;
}

/* The second gift: the named thread stands between the two closes. */
static void between_closes(void) {
  WAIT_FOR(get(&g_held) != 0u, "the first block's close");
  at(g_home, f_let, MSG_DB_GRANT_REQUEST, 0);
  WAIT_FOR(word(0) == (1u | ARTS_GRANT_CLOSED), "an order for this rank");
  const uint64_t p[W_COUNT] = {JOINS, 0, ANY, A, 0};
  const arts_edt_dep_t in[2] = {
      {.guid = (arts_guid_t)get(&g_x[1]), .mode = DB_MODE_RW}};
  edt_on(A, writer_edt, W_COUNT, p, 1, in, (arts_guid_t)also_waits());
  WAIT_FOR(word(1) == HELD(2), "a second writer of the second block");
  f_go(0, 0);
}
static void before_closes(void) { hold_at(MOVE_STEP, ARTS_MOVE_STEP_SHUT); }
#ifdef ARTS_RETENTION_PURGE
/* On A, the home: B's turn comes home, and the tail that accepts it stands
 * before it serves the first request, one of A's own or C's.  A new writer of A
 * joins the word meanwhile.  B's turn is held on its way until the request is
 * there. */
static void f_word(uint64_t want, uint64_t unused) {
  (void)unused;
  expect("the home's word once the right left", word(0), want);
}
static void f_tail_stands(uint64_t step, uint64_t unused) {
  (void)unused;
  let_and_hold(MSG_DB_PUBLISH, GRANT_STEP, (unsigned int)step);
}
static void tail_stands(bool own) {
  const arts_guid_t first = latch();
  at(A, f_aside, MSG_DB_PUBLISH, 1);
  writer_on(B,
            (struct as_s){.role = JOINS, .finds = 0, .rank = B, .done = first},
            false);
  at(A, f_asided, MSG_DB_PUBLISH, 1);
  at(A, f_note, MSG_DB_GRANT_REQUEST, 0);
  at(own ? A : C, f_waits, is("two_blocks_undone") ? ANY : 2, waiter());
  at(A, f_more, MSG_DB_GRANT_REQUEST, 1);
  at(A, f_tail_stands,
     own ? ARTS_DB_GRANT_STEP_OWN_FRONT : ARTS_DB_GRANT_STEP_REMOTE_FRONT, 0);
  WAIT_FOR(over(first), "B's turn to end");
}
/* On A, whose tail has the baton. */
static void f_returned(uint64_t rank, uint64_t unused) {
  (void)unused;
  WAIT_FOR(atomic_load_explicit(&desc(0)->pending_return_from,
                                memory_order_acquire) == rank,
           "the hand-back to be parked");
}
/* The tail that C's request brings, which is in no round: under INV a hand-back
 * is accepted in the block's round, and one that comes meanwhile waits for that
 * round's end. */
static void f_request_stands(uint64_t unused, uint64_t more) {
  (void)unused;
  (void)more;
  let_and_hold(MSG_DB_GRANT_REQUEST, GRANT_STEP,
               ARTS_DB_GRANT_STEP_REMOTE_FRONT);
}
static void request_stands(void) {
  turn(B, DB_MODE_RW, 0);
  at(A, f_aside, MSG_DB_GRANT_REQUEST, 1);
  at(C, f_waits, 2, waiter());
  at(A, f_asided, MSG_DB_GRANT_REQUEST, 1);
  at(A, f_request_stands, 0, 0);
}
static void m_tail_closes(void) {
  if (is("tail_meets_return")) {
    request_stands();
  } else {
    tail_stands(is("tail_refused"));
  }
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  if (is("tail_meets_return")) {
    put(&g_end, 1u);
    at(A, f_returned, B, 0);
  }
  at(A, f_word, 0, 0);
  at(A, f_go, 0, 0);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  waited();
  g_total = 3u;
}
/* The second block's other writer comes between the closes; the tail goes on
 * once the first block is open again. */
static void before_purges(void) { put(&g_second_hold, 1u); }
static void between_purges(void) {
  WAIT_FOR(get(&g_second_held) != 0u, "the first block's close");
  expect("the first block's word", word(0), HELD(1) | ARTS_GRANT_CLOSED);
  const uint64_t p[W_COUNT] = {JOINS, 0, ANY, A, 0};
  const arts_edt_dep_t in[2] = {
      {.guid = (arts_guid_t)get(&g_x[1]), .mode = DB_MODE_RW}};
  edt_on(A, writer_edt, W_COUNT, p, 1, in, (arts_guid_t)also_waits());
  WAIT_FOR(word(1) == HELD(2), "a second writer of the second block");
  put(&g_second_go, 1u);
}
static void after_purges(void) {
  expect("EDTs opened again", get(&g_move[ARTS_MOVE_STEP_UNDONE]), 1u);
  expect("writers of the home that ran under a closed word", get(&g_ran[WAITS]),
         0u);
  f_go(0, 0);
}
static void m_two_blocks(void) {
  tail_stands(true);
  gift(0, A, B);
  waited();
  also_waited();
  g_total = 3u;
}
static void m_after_open(void) {
  const arts_guid_t third = latch();
  hold_at(MOVE_STEP, ARTS_MOVE_STEP_MOVED_IN);
  const arts_guid_t done = gives_and(0, A, B, true);
  expect("the home's word before the answer", word(0),
         HELD(1) | ARTS_GRANT_CLOSED);
  const uint64_t looks = get(&g_grant[ARTS_DB_GRANT_STEP_OWN_FRONT]);
  at(C, f_waits, ANY, also_waits());
  WAIT_FOR(get(&g_grant[ARTS_DB_GRANT_STEP_OWN_FRONT]) == looks + 1u,
           "the tail of C's request");
  expect("writers that ran under a closed word", get(&g_ran[WAITS]), 0u);
  f_go(0, 0);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  /* While the EDT stays. */
  waited();
  f_note(MSG_DB_GRANT_REQUEST, 0);
  at(D, f_waits, ANY, (uint64_t)third);
  f_more(MSG_DB_GRANT_REQUEST, 1);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  also_waited();
  WAIT_FOR(over(third), "D's writer to end");
  g_total = 4u;
}
static void b_waits(void) {
  notes_creates();
  at(B, f_note, MSG_DB_GRANT_REQUEST, 0);
  at(B, f_waits, ANY, waiter());
  at(B, f_more, MSG_DB_GRANT_REQUEST, 1);
}
#else
static void m_two_blocks(void) {
  turn(B, DB_MODE_RW, 0);
  at(g_home, f_aside, MSG_DB_GRANT_REQUEST, 1);
  at(A, f_waits, ANY, waiter());
  at(g_home, f_asided, MSG_DB_GRANT_REQUEST, 1);
  gift(0, B, A);
  gift(1, A, B);
  waited();
  also_waited();
  at(g_home, f_came, MSG_DB_TURN_OVER, 1);
  g_total = 4u;
}
#endif

#if defined(ARTS_READ_SOURCE_HOME) && !defined(ARTS_RETENTION_PURGE)
static void m_confirm(void) {
  turn(B, DB_MODE_RW, 0);
  at(g_home, f_aside, MSG_DB_GRANT_CONFIRM, 1);
  gift(0, A, B);
  at(g_home, f_named, B, 3);
  at(g_home, f_let, MSG_DB_GRANT_CONFIRM, 0);
  turn(A, DB_MODE_RW, 2);
  at(g_home, f_named, A, 4);
  g_total = 3u;
}
#endif

#ifdef ARTS_READ_SOURCE_OWNER
/* The message that has the read of C reach A: the home's, or C's own. */
static uint64_t read_type(void) {
#ifdef ARTS_VALIDITY_INV
  return g_home == A ? MSG_DB_INV_REQUEST : MSG_DB_INV_REDIRECT;
#else
  return g_home == A ? MSG_DB_SNAPSHOT_REQUEST : MSG_DB_SNAPSHOT_REDIRECT;
#endif
}
static void read_waits(void) {
  f_aside(read_type(), 1);
  if (is("redirect_closed")) {
    take_aside();
  } else if (is("redirect_counted")) {
    hold_at(MOVE_STEP, ARTS_MOVE_STEP_COUNTED);
  }
  at(C, f_reads, 0, waiter());
  f_asided(read_type(), 1);
}
static void f_read_over(uint64_t n, uint64_t unused) {
  (void)unused;
  WAIT_FOR(get(&g_ran[READS]) == n, "a read to end");
}
static void read_between(void) {
  if (is("redirect_closed")) {
    f_asided(MSG_EDT_STEAL_TAKE, 1);
    f_let(read_type(), 0);
    at(C, f_read_over, 1, 0);
    f_let(MSG_EDT_STEAL_TAKE, 0);
  } else if (is("redirect_counted")) {
    WAIT_FOR(get(&g_held) != 0u, "the word given up");
    f_let(read_type(), 0);
#ifdef ARTS_VALIDITY_INV
    f_listed(ARTS_DB_INV_LIST_STEP_BOUNCED, 1);
#else
    at(C, f_read_over, 1, 0);
#endif
    f_go(0, 0);
  }
}
static void read_after(void) {
  if (is("redirect_after")) {
    f_let(read_type(), 0);
  }
}
/* The EDT writes once the read has ended, whose bytes are the ones before it.
 */
static void read_first(void) {
  const arts_guid_t done = gives(0, A, B);
  waited();
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
}
static void m_redirect(void) {
  read_first();
  turn(C, DB_MODE_RO, 1);
  g_total = 1u;
}
#endif

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
static void own_before(void) { at(g_home, f_aside, MSG_DB_MOVED, 1); }
static void own_after(void) {
  f_aside(MSG_DB_INV_REDIRECT, 1);
  at(g_home, f_let, MSG_DB_INV_REQUEST, 0);
  f_asided(MSG_DB_INV_REDIRECT, 1);
  at(g_home, f_let, MSG_DB_MOVED, 0);
}
static void m_own_read(void) {
  turn(B, DB_MODE_RW, 0);
  at(g_home, f_aside, MSG_DB_INV_REQUEST, 1);
  at(A, f_reads, ANY, waiter());
  at(g_home, f_asided, MSG_DB_INV_REQUEST, 1);
  const arts_guid_t done = gives(0, A, B);
  /* The EDT's round reaches A, whose own fetch is still out. */
  at(A, f_came, MSG_DB_INV_INVALIDATE, 1);
  at(A, f_let, MSG_DB_INV_REDIRECT, 0);
  WAIT_FOR(over(done), "the EDT that went to end");
  waited();
  turn(A, DB_MODE_RO, 2);
  g_total = 2u;
}

static void marked_before(void) {
  f_aside(read_type(), 1);
  at(C, f_reads, 0, waiter());
  f_asided(read_type(), 1);
  let_and_hold(read_type(), LIST_STEP, ARTS_DB_INV_LIST_STEP_REDIRECT);
  expect("the word the read is about to look at", word(0), HELD(1));
}
static void marked_after(void) {
  expect("reads that went back before their look",
         get(&g_list[ARTS_DB_INV_LIST_STEP_BOUNCED]), 0u);
  f_go(0, 0);
  f_listed(ARTS_DB_INV_LIST_STEP_BOUNCED, 1);
}
static void m_marked(void) {
  const arts_guid_t done = gives(0, A, B);
  waited();
  answered(1);
  expect("C's bit in the taker's list",
         atomic_load_explicit(&desc(0)->cache.served.words[0],
                              memory_order_relaxed) &
             ((uint64_t)1 << C),
         (uint64_t)1 << C);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  turn(C, DB_MODE_RO, 1);
  g_total = 1u;
}

/* D reads; its read reaches A after the give and goes back to the home. */
static void d_reads(void) {
  f_aside(read_type(), 1);
  at(D, f_reads, 0, waiter());
  f_asided(read_type(), 1);
  if (is("stale_then_named")) {
    at(g_home, f_aside, MSG_DB_INV_REQUEST, 1);
  }
  at(g_home, f_hold, MOVE_STEP,
     is("stale_then_named") ? ARTS_MOVE_STEP_NAMED : ARTS_MOVE_STEP_MOVED_IN);
  notes_creates();
  if (g_home != A) {
    on(g_home, f_tells, A, 0);
    at(g_home, f_tells_soon, 0, 0);
  }
}
static void d_returns(void) {
  if (g_home != A) {
    told();
  } else {
    WAIT_FOR(get(&g_held) != 0u, "the home's handler to stand");
  }
  if (!is("stale_then_named")) {
    f_let(read_type(), 0);
    at(g_home, f_listed, ARTS_DB_INV_LIST_STEP_HELD, 1);
  } else {
    f_let(read_type(), 0);
    at(g_home, f_asided, MSG_DB_INV_REQUEST, 1);
    at(g_home, f_let, MSG_DB_INV_REQUEST, 0);
    at(g_home, f_listed, ARTS_DB_INV_LIST_STEP_STALE, 1);
  }
  at(g_home, f_go, 0, 0);
}
static void m_returned(void) {
  read_first();
  turn(D, DB_MODE_RO, 1);
  g_total = 1u;
}
#endif

#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
static void f_payloads(uint64_t n, uint64_t unused) {
  (void)unused;
  expect("answers to a read that brought bytes", get(&g_payloads), n);
}
static void m_map(void) {
  turn(C, DB_MODE_RO, 0);
  at(C, f_payloads, 1, 0);
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  turn(C, DB_MODE_RO, 0);
  turn(A, DB_MODE_RO, 0);
  at(C, f_payloads, 1, 0);
  at(A, f_payloads, 0, 0);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 1u;
}
#endif

/* B's own read, whose answer is put aside; the EDT's install serves it. */
static uint64_t reply_type(void) {
#ifdef ARTS_VALIDITY_INV
  return MSG_DB_INV_DELIVER;
#else
  return MSG_DB_SNAPSHOT_RESPONSE;
#endif
}
static void m_reply_late(void) {
  f_aside(reply_type(), 1);
  f_reads(ANY, waiter());
  /* On the home, or where a self-serve answers in the send, none is out. */
  const bool out = g_home != B || GATED;
  if (out) {
    f_asided(reply_type(), 1);
  } else {
    put(&g_put[reply_type()], 0u);
  }
  gift(0, A, B);
  waited();
  if (out) {
    f_let(reply_type(), 0);
  }
  turn(B, DB_MODE_RO, 1);
  g_total = 1u;
}

/* A reader on A behind a latch of the driver's. */
static arts_guid_t g_said;
static arts_guid_t reads_when_said(uint64_t finds) {
  const uint64_t p[W_COUNT] = {READS, 0, finds, ANY, 0};
  const arts_guid_t done = latch();
  const arts_guid_t r = edt_on(A, reader_edt, W_COUNT, p, 2, NULL, done);
  arts_edt_satisfy_slot(r, 0, (arts_guid_t)get(&g_x[0]), DB_MODE_RO);
  arts_add_dependence(g_said, r, 1, DB_MODE_SCALAR);
  return done;
}
static void moved_waits(void) { at(g_home, f_aside, MSG_DB_MOVED, 1); }
static void m_publishes(void) {
  const arts_guid_t read = reads_when_said(1);
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) >= 1u, "the EDT to begin");
  if (GATED) {
    writer_on(B,
              (struct as_s){.role = JOINS,
                            .flags = PUBLISHES,
                            .finds = 0,
                            .rank = B,
                            .event = g_said,
                            .done = (arts_guid_t)also_waits()},
              false);
  } else {
    WAIT_FOR(get(&g_in[GOES]) == 2u, "the EDT to publish");
    at(g_home, f_asided, MSG_DB_MOVED, 1);
    expect("what the EDT said before the answer", over(g_said), 0u);
    at(g_home, f_let, MSG_DB_MOVED, 0);
  }
  WAIT_FOR(over(read), "the reader of what was published");
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  if (GATED) {
    also_waited();
  }
  g_total = GATED ? 2u : 1u;
}

#ifndef ARTS_READ_SOURCE_OWNER
static void m_releases(void) {
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 2u, "the EDT to release the block");
  at(g_home, f_asided, MSG_DB_MOVED, 1);
  expect("answers before the release", get(&g_move[ARTS_MOVE_STEP_ANSWERED]),
         0u);
  expect("the word while the release waits", word(0),
         HELD(1) | ARTS_GRANT_CLOSED);
  at(g_home, f_let, MSG_DB_MOVED, 0);
  at(arts_global_rank_count > 2u ? C : A, f_waits, 1, waiter());
  waited();
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 2u;
}

static void m_announces(void) {
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 2u, "the EDT to announce its store");
  at(g_home, f_asided, MSG_DB_MOVED, 1);
  expect("answers before the announcement",
         get(&g_move[ARTS_MOVE_STEP_ANSWERED]), 0u);
  expect("announcements outstanding", get(&g_open), 1u);
  at(g_home, f_let, MSG_DB_MOVED, 0);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 1u;
}
#endif

static void m_downgrades(void) {
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 2u, "the EDT to turn its hold into a read");
  at(g_home, f_note, MSG_DB_GRANT_REQUEST, 0);
  at(arts_global_rank_count > 2u ? C : A, f_waits, 0, waiter());
  at(g_home, f_more, MSG_DB_GRANT_REQUEST, 1);
  if (!GATED) {
    at(g_home, f_asided, MSG_DB_MOVED, 1);
    expect("answers before the hold is a read",
           get(&g_move[ARTS_MOVE_STEP_ANSWERED]), 0u);
    at(g_home, f_let, MSG_DB_MOVED, 0);
  }
  waited();
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 1u;
}

static void f_parked(uint64_t kind, uint64_t type) {
  WAIT_FOR(arts_ooo_debug_parked((arts_guid_t)get(&g_x[0]), (ooo_kind_t)kind,
                                 (unsigned int)type) == 1u,
           "a message to park under the block's name");
}
static void create_comes(void) {
  if (g_home == B) {
    at(B, f_parked, OOO_DB_MOVE_LAND, MSG_COUNT);
    arts_net_db_create_hold_open();
  }
}
static void create_comes_late(void) {
  if (g_home != B) {
    at(g_home, f_parked, OOO_DB_PACKET, MSG_DB_MOVED);
    arts_net_db_create_hold_open();
  }
}
static void m_create_held(void) {
  gift(0, A, B);
  at(g_home, f_named, B, 1);
  g_total = 1u;
}

static void f_credit_comes(uint64_t a, uint64_t b) {
  (void)a;
  (void)b;
  arts_net_db_create_return_hold_open();
}
static void m_late_credit(void) {
  gift(0, A, B);
  at(g_home, f_credit_comes, 0, 0);
  turn(A, DB_MODE_RW, 1);
  g_total = 2u;
}

static void m_credit_kept(void) {
  turn(B, DB_MODE_RW, 0);
  const uint64_t had = credit();
  expect("a credit an earlier write-back left", had != 0u, 1u);
  const arts_guid_t done = gives(0, A, B);
  WAIT_FOR(get(&g_in[GOES]) == 1u, "the EDT to begin");
  answered(1);
  expect("the credit after the answer", credit(), had);
  put(&g_end, 1u);
  WAIT_FOR(over(done), "the EDT that went to end");
  g_total = 2u;
}

static void m_destroy_told(void) {
  const arts_guid_t done = gives(0, A, B);
  if (g_home != B) {
    at(g_home, f_asided, MSG_DB_MOVED, 1);
    expect("ends of the EDT before its home knows it", over(done), 0u);
    at(g_home, f_let, MSG_DB_MOVED, 0);
  }
  WAIT_FOR(over(done), "the EDT that went to end");
  if (!PURGES) {
    /* A joiner, too, on the right that is here. */
    turn(B, DB_MODE_RW, 1);
  }
  expect("requests of the taker", get(&g_grant[ARTS_DB_GRANT_STEP_ASKED]), 0u);
  g_total = PURGES ? 1u : 2u;
}

/* The run ends on the giver, its gift or the news of it held. */
static void ends(void) {
  if (is("end_given")) {
    at(B, f_came, MSG_EDT_STEAL_GIVE, 1);
  } else {
    at(g_home, f_asided, MSG_DB_MOVED, 1);
  }
  arts_printf("PASS: " NAME " %s\n", g_mode);
  arts_shutdown();
}
static void m_ends(void) { gift(0, A, B); }
static void m_bad(void) {
  if (is("bad_word")) {
    turn(B, DB_MODE_RO, 0); /* whose descriptor the hook then finds */
  }
  (void)gives(0, A, B);
  WAIT_FOR(false, "the run to end at the gift");
}

/* ---- the run ---- */

static struct mode_s {
  const char *name;
  void (*drives)(void);
  struct gift_s first, second;
} g_modes[] = {
    {"writes", m_writes, {.both = true, .flags = READ_TOO}, {0}},
    {"joins", m_joins, {.flags = STAYS}, {0}},
    {"held", m_held, {.more = true, .stays = true}, {0}},
#ifndef ARTS_RETENTION_PURGE
    {"next_before", m_next, {.before = next_before}, {0}},
    {"next_between",
     m_next,
     {.before = take_aside, .between = next_between},
     {0}},
    {"order_back",
     m_crosses,
     {.before = order_waits, .after = order_back},
     {0}},
    {"order_late",
     m_crosses,
     {.before = order_waits, .after = order_late},
     {0}},
    {"there_and_back",
     m_twice,
     {.before = return_waits, .after = return_held},
     {.finds = 1}},
    {"chain",
     m_twice,
     {.before = return_waits, .after = return_held},
     {.finds = 1}},
    {"noted_across", m_noted_across, {.before = note_stands}, {.finds = 1}},
#endif
#ifdef ARTS_RETENTION_PURGE
    {"request_waits", m_request_waits, {.flags = STAYS}, {0}},
    {"tail_closes", m_tail_closes, {.flags = STAYS, .finds = 1}, {0}},
    {"tail_refused", m_tail_closes, {.flags = STAYS, .finds = 1}, {0}},
    {"tail_meets_return", m_tail_closes, {.flags = STAYS, .finds = 1}, {0}},
    {"tail_after_open",
     m_after_open,
     {.before = b_waits, .after = told, .flags = STAYS, .finds = ANY},
     {0}},
    {"asked_as_it_came",
     m_asked_as_it_came,
     {.before = b_decides, .flags = STAYS, .finds = ANY},
     {0}},
    {"two_blocks_undone",
     m_two_blocks,
     {.before = before_purges,
      .between = between_purges,
      .after = after_purges,
      .both = true,
      .stays = true,
      .finds = ANY},
     {0}},
#else
    {"asked_before", m_asked_before, {.flags = STAYS, .finds = ANY}, {0}},
    {"yours_travels",
     m_yours_travels,
     {.before = yours_travels, .finds = ANY},
     {0}},
    {"yours_noted", m_yours_noted, {.finds = ANY}, {0}},
    {"opens_under_note", m_yours_noted, {.finds = ANY}, {0}},
    {"asked_as_it_came", m_asked_as_it_came, {.finds = ANY}, {0}},
#endif
    {"parked_at_A",
     m_parked,
     {.before = take_aside, .between = parks, .after = asked_once},
     {0}},
    {"parked_at_B", m_parked_at_b, {.finds = ANY}, {0}},
    {"bad_trailer", m_bad, {0}, {0}},
    {"bad_word", m_bad, {0}, {0}},
#ifdef ARTS_RETENTION_PURGE
    {"bad_right", m_bad, {0}, {0}},
#endif
    {"refused_parks",
     m_refused,
     {.between = refused, .after = refused_over, .stays = true, .finds = ANY},
     {0}},
#ifndef ARTS_RETENTION_PURGE
    {"two_blocks_undone",
     m_two_blocks,
     {.finds = 1},
     {.before = before_closes,
      .between = between_closes,
      .both = true,
      .stays = true,
      .finds = ANY}},
#endif
    {"reply_late", m_reply_late, {0}, {0}},
    {"publishes", m_publishes, {.flags = STAYS}, {0}},
#ifndef ARTS_READ_SOURCE_OWNER
    {"releases", m_releases, {.flags = RELEASES}, {0}},
    {"announces", m_announces, {.flags = ANNOUNCES}, {0}},
#endif
    {"downgrades", m_downgrades, {.flags = DOWNGRADES}, {0}},
    {"destroy_told", m_destroy_told, {0}, {0}},
    {"end_given", m_ends, {.after = ends}, {0}},
    {"end_moved", m_ends, {.before = moved_waits, .after = ends}, {0}},
#ifdef ARTS_READ_SOURCE_OWNER
    {"redirect_closed",
     m_redirect,
     {.before = read_waits,
      .between = read_between,
      .after = read_after,
      .flags = STAYS},
     {0}},
    {"redirect_counted",
     m_redirect,
     {.before = read_waits,
      .between = read_between,
      .after = read_after,
      .flags = STAYS},
     {0}},
    {"redirect_after",
     m_redirect,
     {.before = read_waits,
      .between = read_between,
      .after = read_after,
      .flags = STAYS},
     {0}},
    {"create_held",
     m_create_held,
     {.between = create_comes, .after = create_comes_late},
     {0}},
#ifdef ARTS_VALIDITY_INV
    {"redirect_marked",
     m_marked,
     {.before = marked_before, .after = marked_after, .flags = STAYS},
     {0}},
    {"own_read_in_air",
     m_own_read,
     {.before = own_before, .after = own_after, .finds = 1},
     {0}},
    {"held_then_drained",
     m_returned,
     {.before = d_reads, .after = d_returns, .flags = STAYS},
     {0}},
    {"stale_then_named",
     m_returned,
     {.before = d_reads, .after = d_returns, .flags = STAYS},
     {0}},
#else
    {"map_travels", m_map, {.flags = STAYS}, {0}},
#endif
#else
#ifndef ARTS_RETENTION_PURGE
    {"confirm_overtaken", m_confirm, {.finds = 1}, {0}},
#endif
    {"late_credit", m_late_credit, {0}, {0}},
    {"credit_kept", m_credit_kept, {.flags = STAYS, .finds = 1}, {0}},
#endif
};
static struct mode_s *g_it;

static void f_landed(uint64_t a, uint64_t b) {
  (void)a;
  (void)b;
#ifdef ARTS_DEBUG_LANDING_BALANCE
  WAIT_FOR(arts_db_landings_outstanding() == 0, "a landing nobody returned");
#endif
}
static void f_known(uint64_t k, uint64_t unused) {
  (void)unused;
  arts_shared_ptr_t h = NULL;
  WAIT_FOR((h = arts_route_table_lookup_db((arts_guid_t)get(&g_x[k]))) != NULL,
           "the block's create at its home");
  arts_shared_release(&h);
}
static void f_gone(uint64_t k, uint64_t unused) {
  (void)unused;
  arts_shared_ptr_t h = NULL;
  WAIT_FOR((arts_shared_release(&h), (h = arts_route_table_lookup_db(
                                          (arts_guid_t)get(&g_x[k]))) == NULL),
           "a destroyed block to leave this rank");
  arts_shared_release(&h);
}
static void destroy_edt(EDT_ARGS) {
  UNUSED_ARGS;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

static void driver_edt(EDT_ARGS) {
  UNUSED_ARGS;
  const unsigned int n = arts_global_rank_count;
  if (!is("create_held")) {
    /* An acquire that waits for the create goes on in the thread the create
     * came to, which may be the one a gift needs. */
    at(g_home, f_known, 0, 0);
  }
  g_it->drives();
  if (strncmp(g_mode, "end_", 4) == 0) {
    return;
  }
  if (!is("destroy_told")) {
    for (unsigned int r = 0; r < n; r++) {
      turn(r, DB_MODE_RO, g_total);
    }
  }
  for (unsigned int r = 0; r < n; r++) {
    at(r, f_landed, 0, 0);
  }
  for (unsigned int k = 0; k < 2u; k++) {
    const uint64_t x = get(&g_x[k]);
    if (x == 0u || arts_guid_get_kind((arts_guid_t)x) != ARTS_GUID_DB) {
      continue;
    }
    const arts_guid_t done = latch();
    edt_on(A, destroy_edt, 1, &x, 0, NULL, done);
    WAIT_FOR(over(done), "the destroy");
    for (unsigned int r = 0; r < n; r++) {
      at(r, f_gone, k, 0);
    }
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: " NAME " %s\n", g_mode);
  }
  arts_shutdown();
}

/* On every rank, before the driver: what the script names. */
static void known_edt(EDT_ARGS) {
  UNUSED_ARGS;
  put(&g_x[1], paramv[1]);
  put(&g_waiter, paramv[2]);
  put(&g_also, paramv[3]);
  if (g_it->drives == m_publishes && !GATED) {
    g_gift[0].flags = PUBLISHES;
    g_gift[0].before = moved_waits;
  } else if ((g_it->drives == m_downgrades && !GATED) || is("releases") ||
             is("announces") ||
             (g_it->drives == m_destroy_told && g_home != B)) {
    g_gift[0].before = moved_waits;
  }
  put(&g_x[0], paramv[0]);
}

/* On the driver's rank: the latches it looks at are homed there. */
static void starts_edt(EDT_ARGS) {
  UNUSED_ARGS;
  g_said = latch();
  const uint64_t p[4] = {paramv[0],
                         is("publishes") ? (uint64_t)g_said : paramv[1],
                         (uint64_t)latch(), (uint64_t)latch()};
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH((int32_t)arts_global_rank_count);
  const arts_guid_t all = arts_event_create(&h);
  const arts_guid_t drive =
      edt_on(DRIVER, driver_edt, 0, NULL, 1, NULL, NULL_GUID);
  arts_add_dependence(all, drive, 0, DB_MODE_SCALAR);
  for (unsigned int r = 0; r < arts_global_rank_count; r++) {
    edt_on(r, known_edt, 4, p, 0, NULL, all);
  }
}

static uint64_t make_block(unsigned int home) {
  uint64_t *v = NULL;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = home;
  const arts_guid_t x = arts_db_create((void **)&v, WORDS * sizeof(uint64_t),
                                       ARTS_DB, ARTS_DB_PROP_NONE, &h);
  v[0] = MARKER;
  v[1] = 0;
  for (unsigned int i = 2; i < WORDS; i++) {
    v[i] = MARKER + i;
  }
  arts_db_release(x);
  return (uint64_t)x;
}

void main_edt(EDT_ARGS) {
  UNUSED_ARGS;
  const bool two = g_it->first.both || g_it->second.both;
  const uint64_t p[2] = {make_block(g_home),
                         two ? make_block(SECOND_HOME) : 0u};
  edt_on(DRIVER, starts_edt, 2, p, 0, NULL, NULL_GUID);
}

#ifdef ARTS_READ_SOURCE_OWNER
#define MANY 64u
/* Before any runtime exists: what the EDT's part of a message is depends on the
 * number of ranks alone. */
static int map_max(void) {
  static struct arts_db_s db;
  static struct arts_dep_acq_s acq[MANY];
  atomic_store_explicit(&db.cache.writer_count, HELD(1), memory_order_relaxed);
  atomic_store_explicit(&db.cache.db_size, 8u, memory_order_relaxed);
  struct arts_edt_s *edt = (struct arts_edt_s *)calloc(
      1, sizeof(*edt) + (MANY * sizeof(arts_edt_dep_t)) + 64u);
  edt->edt_type = ARTS_EDT_CPU;
  edt->depc = MANY;
  edt->dep_acq = acq;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  arts_shared_ptr_t pin = arts_shared_make(&db, NULL);
  static uint64_t bytes;
  for (unsigned int i = 0; i < MANY; i++) {
    depv[i] = (arts_edt_dep_t){.guid = (arts_guid_t)(0x1000u * (i + 1u)),
                               .mode = DB_MODE_RW};
    acq[i].start = depv[i].guid;
    acq[i].subtype = ARTS_DB;
    acq[i].pin = pin;
    acq[i].ptr = &bytes;
  }
  arts_global_rank_count = 4u;
  expect("an EDT of many written blocks may go on four ranks",
         arts_move_may_go(edt, ARTS_NET_MSG_MAX), 1u);
  arts_global_rank_count = ARTS_RANK_LIMIT;
#ifdef ARTS_VALIDITY_VAL
  const uint64_t trailer = 8u + (16u * (uint64_t)ARTS_RANK_LIMIT);
  const bool fits = false;
#else
  const uint64_t trailer = 8u * (((uint64_t)ARTS_RANK_LIMIT + 63u) / 64u);
  const bool fits = true;
#endif
  expect("a trailer's bound", arts_db_move_trailer_max(), trailer);
  expect("and on the largest run", arts_move_may_go(edt, ARTS_NET_MSG_MAX),
         fits);
  expect("what the look left of the word",
         atomic_load_explicit(&db.cache.writer_count, memory_order_relaxed),
         HELD(1));
  arts_shared_release(&pin);
  free(edt);
  if (arts_test_status() == 0) {
    printf("PASS: " NAME " map_max\n");
  }
  return arts_test_status();
}
#endif

int main(int argc, char **argv) {
  const char *ms = getenv("EDT_MOVE_WAIT_MS");
  if (argc != 3 || ms == NULL) {
    return 2;
  }
  g_wait_ns = strtoull(ms, NULL, 10) * 1000000ull;
  g_mode = argv[1];
  g_home = (unsigned int)strtoul(argv[2], NULL, 10);
#ifdef ARTS_READ_SOURCE_OWNER
  if (is("map_max")) {
    return map_max();
  }
#endif
  for (unsigned int i = 0; i < sizeof(g_modes) / sizeof(g_modes[0]); i++) {
    if (is(g_modes[i].name)) {
      g_it = &g_modes[i];
    }
  }
  if (g_it == NULL) {
    return 2;
  }
  g_gift[0] = g_it->first;
  g_gift[1] = g_it->second;
  arts_steal_ask_hook = ask_hook;
  arts_steal_step_hook = steal_step;
  arts_steal_forced.keep_gifts = is("end_given");
  arts_move_pick_hook = pick_hook;
  arts_move_refuse_hook = refuse_hook;
  arts_move_step_hook = move_step;
  arts_db_grant_step_hook = grant_step;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  arts_db_inv_list_step_hook = list_step;
#endif
  arts_dispatch_aside_hook = aside_hook;
  return arts_rt(argc, argv);
}
