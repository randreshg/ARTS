/* SPDX-License-Identifier: Apache-2.0
 *
 * db_sync_marks — the two calls around a synchronizing atomic
 * (arts_db_sync_before_store, arts_db_sync_after_load) over the per-EDT queue,
 * with every order of the rank's marks that decides forced but one: a caller
 * that reads a mark's count and an older mark in the slot, which no x86 host
 * shows (the order that forbids it is publication_order_codegen's).
 *
 * Up to three fixture EDTs, each on a thread, run small programs: publish a
 * datum (a record its answer closes later), store into a flag, load one, update
 * one, give a flag's block up, satisfy an event, destroy what a publication or
 * a satisfy acted on or a flag's block, hand on.  Two further threads bring the
 * answers.
 * A flag's value is the set of publications its storer knew of, so a reader
 * learns exactly what the calls promise to order.  Over every run:
 *   - an operation that hands on, and the give-up of a flag's block, take
 *     effect only when every publication the EDT knows of (at a give-up: knew
 *     of when it last stored there) is complete; so does a destroy, for the
 *     operations of other EDTs it knows of and its own on the object; at the
 *     last give-up of a block, every publication its value announces is
 *     complete;
 *   - each completion is a plain word the answer's thread writes and the
 *     handing-on thread reads, so ThreadSanitizer judges the edge itself; every
 *     gate of the test is relaxed and gives no edge of its own;
 *   - every EDT is freed, once, and at the end the place is empty, no mark is
 *     open and each mark was freed once and not written since;
 *   - the thread's byte is set by an entry linked, clear behind a store-side
 *     call, and behind a load-side one as the EDT's own operations say.
 *
 * Each forced program runs twice and the random ones alternate: with every
 * store-side call entering, as in a runtime that checks it, and with the calls'
 * inline tests alone deciding whether one is entered.
 *
 * The fixture keeps the mark of an EDT's hold on a flag's block as the runtime
 * does (arts_db_hold_named): an operation on the block of an unmarked hold runs
 * at the call and asks the queue nothing.  Each store-side call must mark the
 * block it was given once for what it entered (a mark's end, a wait, a name),
 * and not at all when it entered nothing; a load-side call marks nothing.
 *
 * A forced program holds one thread at a step of db_sync.c
 * (ARTS_DB_SYNC_STEP) until another has done its part.  A hold no thread
 * reached, a wait that ends by its bound and a count of what the calls did that
 * is below the program's fail the run.  The queue's source and the calls' are
 * compiled into the unit under names of its own.
 *
 * Arguments: [random rounds [seed [program]]]; program is one of the table's
 * names, "random", "stale", "moved", "cut" or "all" (the default).  With
 * DS_PATHS_FREE defined the counts are not judged, so that a mutated source is
 * judged by what its EDTs hand on.
 */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define arts_edt_queue_admits ds_admits
#define arts_edt_queue_append ds_append
#define arts_edt_queue_live_names_from ds_live_names_from
#define arts_edt_queue_open_cut ds_open_cut
#define arts_edt_queue_open_frame_cut ds_open_frame_cut
#define arts_edt_queue_frame_alone ds_frame_alone
#define arts_edt_queue_entries_live ds_entries_live
#define arts_edt_queue_unit ds_unit
#define arts_edt_queue_cts_unit ds_cts_unit
#define arts_edt_queue_continue ds_continue
#define arts_edt_queue_end ds_end
#define arts_edt_queue_sweep ds_sweep
#define arts_edt_queue_free ds_free
#define arts_db_sync_before_store ds_before_store
#define arts_db_sync_after_load ds_after_load
#define arts_db_sync_before_store_call ds_before_store_call
#define arts_db_sync_after_load_call ds_after_load_call
#define arts_db_sync_outstanding ds_outstanding
#define arts_db_sync_unannounced ds_unannounced
#define arts_db_sync_teardown ds_teardown
#define arts_db_sync_debug_check ds_debug_check
#define arts_db_held_for_write ds_held_for_write
#define arts_db_hold_named ds_hold_named
#define arts_current_edt ds_current_edt
#define arts_current_group ds_current_group
#define arts_set_thread_local_edt_info ds_set_thread_local_edt_info
#define arts_cleanup_edt_tls ds_cleanup_edt_tls

static _Atomic(int) g_rank_end;
#define ARTS_EDT_QUEUE_RANK_END()                                              \
  (atomic_load_explicit(&g_rank_end, memory_order_relaxed) != 0)
static void pause_maybe(void);
#define ARTS_EDT_QUEUE_STEP(q, step) pause_maybe()

/* Overridable so that a mutated copy can stand in for either source. */
#ifndef DS_QUEUE_SRC
#define DS_QUEUE_SRC "../../libs/src/core/edt_queue.c"
#endif
#include DS_QUEUE_SRC
#ifndef DS_CONTEXT_SRC
#define DS_CONTEXT_SRC "../../libs/src/core/edt_context.c"
#endif
#include DS_CONTEXT_SRC

static void ds_step(int point);
#define ARTS_DB_SYNC_STEP(point) ds_step((int)(point))
/* The calls append an operation that captures its mark, or one that captures
 * nothing and only names a block; the unit counts the latter. */
static void sync_append(struct arts_edt_queue_s *q, arts_guid_t obj,
                        arts_edt_queue_run_t run, const void *args,
                        size_t size);
#undef arts_edt_queue_append
#define arts_edt_queue_append sync_append
/* The inline store-side test calls the unit's counter in front of the entry. */
static _Thread_local unsigned t_entered;
#undef arts_db_sync_before_store_call
void ds_before_store_entry(arts_guid_t db);
void ds_before_store_call(arts_guid_t db) {
  t_entered++;
  ds_before_store_entry(db);
}
#define arts_db_sync_before_store_call ds_before_store_entry
/* The marks alone are freed through this unit: db_sync.c frees nothing else. */
static void mark_free(void *p);
#define arts_free mark_free
#ifndef DS_SYNC_SRC
#define DS_SYNC_SRC "../../libs/src/core/db_sync.c"
#endif
#include DS_SYNC_SRC
#undef arts_free
#undef arts_edt_queue_append
#define arts_edt_queue_append ds_append

/* What the calls did, as the steps and the appends show it. */
enum did {
  DID_NOTHING, /* a call that looked no further than the state */
  DID_CLAIM,   /* one that claimed a mark, or none, and appended nothing */
  DID_WAIT,    /* a wait appended */
  DID_NAME,    /* a name entry appended */
  DID_MADE,    /* a mark made */
  DID_END,     /* a mark ended */
  DID_DRAIN,   /* a wait taken from an ended mark */
  DIDS,
};

#define NEDT 3
#define NTHR 5
#define NFLAG 2
#define NPUB 32
#define BOUND_S 20

struct hold {
  int thr;    /* the thread held */
  int point;  /* at which step ... */
  int nth;    /* ... at its nth arrival there */
  char sig;   /* signalled on arrival, 0: no hold */
  char until; /* held until it, 0: not held */
};
struct prog {
  const char *name;
  const char *thr[NTHR]; /* NULL: the EDT, or the answers' thread, is absent */
  struct hold hold[2];
  int least[DIDS];  /* counts the program must reach */
  bool clear_fails; /* the held end's clear finds a newer mark */
};

#define SP(p) ARTS_DB_SYNC_STEP_##p
#define N(c) [DID_##c]
#define HOLD(t, p, n, s, u)                                                    \
  {.thr = (t), .point = (p), .nth = (n), .sig = (s), .until = (u)}
/* The destroy tokens: D<n> destroys the object publication or satisfy n acted
 * on; X<f> destroys flag f's block, its hold with it; T<n> satisfies event n.
 * Tokens: P<n> publish datum n; F<f>:<n> publish flag f's block as record n;
 * S<f> store, A<f> update, L<f> load flag f, with their calls; R<f> give its
 * block up; H hand on; C<n> record n's answer; !x signal, ?x wait for it.  An
 * EDT signals its digit once its end returned. */
/* clang-format off */
static const struct prog progs[] = {
  {.name = "two_rounds", .thr = {"P0 S0 P1 S0 !a", "?a L0 H", NULL, "?0?1 C1 C0"},
   .least = {N(MADE) = 2, N(WAIT) = 1}},
  {.name = "obs_twice", .thr = {"P0 S0 !a ?b P1 S0 !c", "?a L0 H !b ?c L0 H", NULL, "?0?1 C0 C1"},
   .least = {N(MADE) = 2, N(WAIT) = 2}},
  {.name = "relay", .thr = {"P0 S0 !a", "?a L0 S1 !b", "?b L1 H", "?0?1?2 C0"},
   .least = {N(WAIT) = 2, N(NAME) = 1}},
  {.name = "relay_giveup", .thr = {"P0 S0 !a", "?a L0 S1 R1 H !b", "?b L1 H", "?0?1?2 C0"},
   .least = {N(WAIT) = 2, N(NAME) = 1}},
  /* The entry that names the block is the wait itself: the give-up stands
   * behind it by the mark the wait left. */
  {.name = "join_giveup", .thr = {"P0 S0 !a", "?a A0 S0 R0 H !b", NULL, "?0?b C0"},
   .least = {N(WAIT) = 1}},
  {.name = "relay_update", .thr = {"P0 A0 !a", "?a A0 A1 !b", "?b L1 H", "?0?1?2 C0"},
   .least = {N(WAIT) = 2}},
  /* A store behind an observed flag, the EDT's own publication before the
   * observation: the load-side call must not count it as announced. */
  {.name = "own_behind", .thr = {"P0 S0 !a", "?a P1 L0 S1 !b", "?b L1 H", "?0?1?2 C0 !c", "?c C1"},
   .least = {N(MADE) = 2, N(WAIT) = 2}},
  {.name = "own_observed", .thr = {"P0 S0 L0 S1 !a", "?a L0 L1 H", NULL, "?0?1 C0"},
   .least = {N(CLAIM) = 1, N(WAIT) = 1}},
  /* A live entry naming the block, older than the wait, retires first. */
  {.name = "older_name", .thr = {"?d P0 S0 !a", "F1:2 S1 !d ?a L0 S1 !b ?c R1 H", NULL, "?b C2 !c ?0?1 C0"},
   .least = {N(MADE) = 2, N(WAIT) = 2, N(NAME) = 1}},
  {.name = "three_makers", .thr = {"P0 S0 !a", "?a P1 A0 !b", "?b P2 L0 S1 H", "?0?1?2 C2 C1 C0"},
   .least = {N(MADE) = 3, N(WAIT) = 2}},
  /* The state's acquire is the only edge from the answer to the hand-on. */
  {.name = "after_end", .thr = {"P0 S0 !a", "?a?z L0 H", NULL, "?0 C0 !z"},
   .least = {N(NOTHING) = 1}},
  /* The one edge is the acquire of the caller's own count of retired entries;
   * of the state, at the store-side call, the wait's own entry still live. */
  {.name = "own_retired", .thr = {"P0 !a ?b S0 !c", "?c L0 H", NULL, "?a C0 !b"},
   .least = {N(NOTHING) = 2}},
  {.name = "store_after_end", .thr = {"P0 S0 !a", "?a L0 !b ?c S1 R1 !d", NULL, "?0?b C0"},
   .hold = {HOLD(3, SP(DRAIN_NEXT), 1, 'c', 'd')}, .least = {N(WAIT) = 1, N(NOTHING) = 1}},
  {.name = "failing_clear", .thr = {"P0 S0 !a", "?a P1 A0 !b", "?c L0 H", "?0?1 C0 !c ?2 C1"},
   .hold = {HOLD(3, SP(END_CLEARED), 1, 'y', 0)}, .least = {N(MADE) = 2, N(WAIT) = 2}, .clear_fails = true},

  /* Exchange | count: a second maker comes in between, and its mark is
   * counted before the first one's. */
  {.name = "make_exchanged", .thr = {"P0 S0 ?d L1 H", "?a P1 S1 !b !d", NULL, "?0?1 C0 C1"},
   .hold = {HOLD(0, SP(MAKE_EXCHANGED), 1, 'a', 'b')}, .least = {N(MADE) = 2, N(WAIT) = 2}},
  {.name = "make_exchanged_obs", .thr = {"P0 S0 !c", "P2 !x ?y?a L1 !b ?c L0 H", NULL, "?x C2 !y ?0?1 C0"},
   .hold = {HOLD(0, SP(MAKE_EXCHANGED), 1, 'a', 'b')}, .least = {N(MADE) = 1, N(WAIT) = 1}},
  {.name = "make_exchanged_third", .thr = {"P0 S0 !c", "?a P1 S1 !b", "?b?c L1 H", "?0?1?2 C0 C1"},
   .hold = {HOLD(0, SP(MAKE_EXCHANGED), 1, 'a', 'b')}, .least = {N(MADE) = 2, N(WAIT) = 2}},
  /* Count | the old mark's head: the old mark ends. */
  {.name = "make_counted", .thr = {"P0 S0 !a", "?a P1 A0 H", NULL, "?0?b C0 !c ?1 C1"},
   .hold = {HOLD(1, SP(MAKE_COUNTED), 1, 'b', 'c')}, .least = {N(MADE) = 2}},
  /* Wait | the end's append: the old mark's drain runs the maker's queue. */
  {.name = "make_waited", .thr = {"P0 S0 !a", "?a P1 A0 !d", "?d A0 H", "?0?b C1 C0 !c"},
   .hold = {HOLD(1, SP(MAKE_WAITED), 1, 'b', 'c')}, .least = {N(MADE) = 2, N(WAIT) = 1}},
  /* The state's load | the claim: the mark ends; another one enters. */
  {.name = "state_loaded_end", .thr = {"P0 S0 !a", "?a L0 H", NULL, "?0?b C0 !c"},
   .hold = {HOLD(1, SP(STATE_LOADED), 1, 'b', 'c')}, .least = {N(CLAIM) = 1}},
  {.name = "state_loaded_new", .thr = {"P0 S0 !a", "?a L0 H L1 H", "?b P1 S1 !c", "?0?1?2 C0 C1"},
   .hold = {HOLD(1, SP(STATE_LOADED), 1, 'b', 'c')}, .least = {N(MADE) = 2, N(WAIT) = 2}},
  /* The claim | the head's first load: the mark ends. */
  {.name = "claimed", .thr = {"P0 S0 !a", "?a L0 H", NULL, "?0?b C0 !c"},
   .hold = {HOLD(1, SP(CLAIMED), 1, 'b', 'c')}, .least = {N(CLAIM) = 1}},
  /* The charge | the push, and the push's load | its CAS: a late push on an
   * ended mark, seen at the load and in the failed CAS. */
  {.name = "wait_charged", .thr = {"P0 S0 !a", "?a L0 H", NULL, "?0?b C0 !c"},
   .hold = {HOLD(1, SP(WAIT_CHARGED), 1, 'b', 'c')}, .least = {N(WAIT) = 1}},
  {.name = "push_loaded", .thr = {"P0 S0 !a", "?a L0 H", NULL, "?0?b C0 !c"},
   .hold = {HOLD(1, SP(PUSH_LOADED), 1, 'b', 'c')}, .least = {N(WAIT) = 1}},
  /* The same two, the ender held right behind the close: the one edge is the
   * load that read the ended value. */
  {.name = "wait_charged_edge", .thr = {"P0 S0 !a", "?a L0 H !d", NULL, "?0?b C0"},
   .hold = {HOLD(1, SP(WAIT_CHARGED), 1, 'b', 'c'), HOLD(3, SP(END_CLOSED), 1, 'c', 'd')}, .least = {N(WAIT) = 1}},
  {.name = "push_loaded_edge", .thr = {"P0 S0 !a", "?a L0 H !d", NULL, "?0?b C0"},
   .hold = {HOLD(1, SP(PUSH_LOADED), 1, 'b', 'c'), HOLD(3, SP(END_CLOSED), 1, 'c', 'd')}, .least = {N(WAIT) = 1}},
  {.name = "push_loaded_store", .thr = {"P0 S0 !a", "?a A0 R0 H", NULL, "?0?b C0 !c"},
   .hold = {HOLD(1, SP(PUSH_LOADED), 1, 'b', 'c')}, .least = {N(WAIT) = 1}},
  {.name = "push_loaded_push", .thr = {"P0 S0 !a", "?a L0 H", "?b L0 H !c", "?0?1?2 C0"},
   .hold = {HOLD(1, SP(PUSH_LOADED), 1, 'b', 'c')}, .least = {N(WAIT) = 2}},
  /* The close | the clear: a claim of the ended mark; a displacement, so that
   * the clear fails. */
  {.name = "end_closed_claim", .thr = {"P0 S0 !a", "?a?b L0 H !c", NULL, "?0 C0"},
   .hold = {HOLD(3, SP(END_CLOSED), 1, 'b', 'c')}, .least = {N(CLAIM) = 1}},
  {.name = "end_closed_displaced", .thr = {"P0 S0 !a", "?a?b P1 A0 !c", "?1?d L0 H", "?0 C0 !d ?2 C1"},
   .hold = {HOLD(3, SP(END_CLOSED), 1, 'b', 'c'), HOLD(3, SP(END_CLEARED), 1, 'y', 0)},
   .least = {N(MADE) = 2, N(WAIT) = 1}, .clear_fails = true},
  /* The clear | the decrement: open 1 beside an empty slot. */
  {.name = "end_cleared", .thr = {"P0 S0 !a", "?a?b L0 H !c", NULL, "?0 C0"},
   .hold = {HOLD(3, SP(END_CLEARED), 1, 'b', 'c')}, .least = {N(CLAIM) = 1}},
  /* A destroy made after the load-side call follows what the storer did, by a
   * publication or by a satisfy queued behind one; also in a countdown, and two
   * flags away.  The storer's own destroys, of the flag's block and of what it
   * published, follow its publication by their names. */
  {.name = "destroy_block", .thr = {"P0 S0 !a", "?a L0 D0", NULL, "?0?1 C0"},
   .least = {N(WAIT) = 1}},
  {.name = "destroy_event", .thr = {"P0 T1 S0 !a", "?a L0 D1", NULL, "?0?1 C0"},
   .least = {N(WAIT) = 1}},
  {.name = "destroy_countdown", .thr = {"P0 A0 !a", "?a P1 A0 D0 D1", NULL, "?0?1 C1 C0"},
   .least = {N(MADE) = 2, N(WAIT) = 1}},
  {.name = "destroy_relay", .thr = {"P0 S0 !a", "?a L0 S1 !b", "?b L1 D0", "?0?1?2 C0"},
   .least = {N(WAIT) = 2}},
  {.name = "destroy_own", .thr = {"P0 S0 D0 X0", NULL, NULL, "?0 C0"},
   .least = {N(MADE) = 1}},
  {.name = "destroy_flag", .thr = {"P0 S0 R0 !a", "?a A0 D0 X0", NULL, "?0?1 C0"},
   .least = {N(WAIT) = 1}},
  /* A drain whose waiter ends a mark of its own, which has a waiter. */
  {.name = "drain_inner", .thr = {"P0 S0 !a", "?a P1 S1 !b", "?b L1 H", "?0?1?2 C1 C0"},
   .least = {N(MADE) = 2, N(WAIT) = 2, N(DRAIN) = 1}},
  {.name = "drain_next", .thr = {"P0 S0 !a", "?a P1 S1 !b", "?a?b L1 H", "?0?1?2 C1 C0"},
   .hold = {HOLD(3, SP(DRAIN_NEXT), 1, 'y', 0)}, .least = {N(MADE) = 2, N(WAIT) = 2}},
};
/* clang-format on */
#define NPROG ((int)(sizeof progs / sizeof progs[0]))

struct run {
  const struct prog *p; /* NULL: random */
  bool tests_alone;     /* the inline tests decide which call is entered */
  char script[NTHR][200];
  struct arts_edt_s *edt[NEDT];
  arts_shared_ptr_t cb[NEDT];
  _Atomic(int) freed;
  int nedt, npub;
  _Atomic(uint32_t) flag[NFLAG]; /* the publications its storer knew of */
  _Atomic(int) holds[NFLAG];
  _Atomic(struct arts_cut_s *) rec[NPUB];
  int complete[NPUB]; /* plain: written by the answer, read by who hands on */
  _Atomic(uint32_t) answered;
  _Atomic(int) sig[128];
  _Atomic(int) hold_hit[2];
  _Atomic(uint64_t) count[DIDS];
};
static struct run *R;
static _Thread_local int t_me = -1;
static _Thread_local unsigned t_rng;
static _Thread_local uint64_t t_did[DIDS]; /* this thread's */
/* This thread's EDT: whether its hold on a flag's block is marked, and the
 * calls that marked one. */
static _Thread_local bool t_named[NFLAG];
static _Thread_local int t_marks;
static _Thread_local int t_seen[ARTS_DB_SYNC_STEP_DRAIN_NEXT + 1];
static const char *g_name = "random";
static unsigned g_seed = 1;
static _Atomic(uint64_t) g_marks_freed;

static _Noreturn void fail(const char *what, int line) {
  (void)printf("FAIL db_sync_marks: %s (program %s, seed %u, thread %d, line "
               "%d)\n",
               what, g_name, g_seed, t_me, line);
  (void)fflush(stdout);
  _exit(1);
}
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fail(#c, __LINE__);                                                      \
    }                                                                          \
  } while (0)

/* No call of the fixture holds a real block. */
bool ds_held_for_write(arts_guid_t word) {
  (void)word;
  return true;
}

/* A freed mark stays, filled, until the program's end. */
#define MARK_FILL ((arts_lf_link_t *)(uintptr_t)0x5a5a5a5a5a5a5a50u)
#define NKEPT 4096
static struct arts_db_sync_mark_s *g_kept[NKEPT];
static _Atomic(uint32_t) g_nkept;
static void mark_free(void *p) {
  struct arts_db_sync_mark_s *m = p;
  /* A plain edge: every count's drop happens before the last one's deleter. */
  CHECK(atomic_exchange_explicit(&m->wait_head, MARK_FILL,
                                 memory_order_relaxed) != MARK_FILL);
  (void)atomic_fetch_add_explicit(&g_marks_freed, 1u, memory_order_relaxed);
  uint32_t i = atomic_fetch_add_explicit(&g_nkept, 1u, memory_order_relaxed);
  CHECK(i < NKEPT);
  g_kept[i] = m;
}

static double now_s(void) {
  struct timespec t;
  (void)clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void signal_to(char c) {
  atomic_store_explicit(&R->sig[(int)c], 1, memory_order_relaxed);
}
static void wait_for(char c) {
  double t0 = now_s();
  while (atomic_load_explicit(&R->sig[(int)c], memory_order_relaxed) == 0) {
    (void)sched_yield();
    if (now_s() - t0 > BOUND_S) {
      (void)printf("signal '%c' never came\n", c);
      fail("a forced order did not come about", __LINE__);
    }
  }
}

static void pause_maybe(void) {
  if (R == NULL || R->p != NULL) {
    return;
  }
  unsigned x = (unsigned)rand_r(&t_rng) % 200u;
  if (x < 10u) {
    (void)sched_yield();
  } else if (x == 10u) {
    (void)usleep(20);
  } else if (x < 40u) {
    for (volatile unsigned i = 0; i < x * 8u; i++) {
    }
  }
}

static void did(enum did what) {
  t_did[what]++;
  (void)atomic_fetch_add_explicit(&R->count[what], 1u, memory_order_relaxed);
}

static void sync_append(struct arts_edt_queue_s *q, arts_guid_t obj,
                        arts_edt_queue_run_t run, const void *args,
                        size_t size) {
  if (size == 0) {
    did(DID_NAME);
  }
  ds_append(q, obj, run, args, size);
}

static void ds_step(int point) {
  switch (point) {
  case ARTS_DB_SYNC_STEP_CLAIMED:
    t_did[DID_CLAIM]++;
    break;
  case ARTS_DB_SYNC_STEP_WAIT_CHARGED:
    did(DID_WAIT);
    break;
  case ARTS_DB_SYNC_STEP_MAKE_EXCHANGED:
    did(DID_MADE);
    break;
  case ARTS_DB_SYNC_STEP_END_CLOSED:
    did(DID_END);
    break;
  case ARTS_DB_SYNC_STEP_DRAIN_NEXT:
    did(DID_DRAIN);
    break;
  default:
    break;
  }
  if (R->p == NULL) {
    pause_maybe();
    return;
  }
  int nth = ++t_seen[point];
  for (int i = 0; i < 2; i++) {
    const struct hold *h = &R->p->hold[i];
    if (h->thr != t_me || h->point != point || h->nth != nth || h->sig == 0) {
      continue;
    }
    atomic_store_explicit(&R->hold_hit[i], 1, memory_order_relaxed);
    if (R->p->clear_fails && point == ARTS_DB_SYNC_STEP_END_CLEARED) {
      CHECK(!arts_shared_slot_empty(&place.newest));
    }
    signal_to(h->sig);
    if (h->until != 0) {
      wait_for(h->until);
    }
  }
}

/* ---- the fixture EDT's operations ---- */

static arts_guid_t flag_obj(int f) {
  return arts_db_start((arts_guid_t)((UINT64_C(1) << 52) |
                                     (UINT64_C(4096) * (uint64_t)(f + 1))));
}
static arts_guid_t pub_obj(int id) {
  return arts_db_start((arts_guid_t)((UINT64_C(1) << 52) |
                                     (UINT64_C(4096) * (uint64_t)(id + 100))));
}

void ds_hold_named(arts_guid_t start) {
  for (int f = 0; f < NFLAG; f++) {
    if (start == flag_obj(f)) {
      t_named[f] = true;
      t_marks++;
      return;
    }
  }
  fail("a mark for a block the call was not given", __LINE__);
}

/* The publications of the set are complete; the plain reads are the edge. */
static void known_complete(uint32_t set, const char *what, int line) {
  for (int i = 0; i < NPUB; i++) {
    if ((set >> i & 1u) != 0u && R->complete[i] == 0) {
      (void)printf("publication %d is open\n", i);
      fail(what, line);
    }
  }
}

struct op {
  arts_guid_t obj;
  int n; /* a publication's id, a flag's index */
  uint32_t set;
};

static void publish_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct op o;
  memcpy(&o, args, sizeof o);
  struct arts_cut_s *cut =
      arts_edt_queue_open_frame_cut(o.obj, ARTS_CUT_INV_ROUND);
  arts_cut_charge(cut, 1u);
  atomic_store_explicit(&R->rec[o.n], cut, memory_order_release);
  if (arts_cut_frame_drop(cut)) {
    arts_edt_queue_continue(cut, NULL);
  }
}

static void hand_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct op o;
  memcpy(&o, args, sizeof o);
  known_complete(o.set, "an EDT hands on behind an open publication", __LINE__);
}

static void giveup_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct op o;
  memcpy(&o, args, sizeof o);
  known_complete(o.set, "a flag's block leaves behind an open publication",
                 __LINE__);
  if (atomic_fetch_sub_explicit(&R->holds[o.n], 1, memory_order_acq_rel) == 1) {
    known_complete(atomic_load_explicit(&R->flag[o.n], memory_order_acquire),
                   "a flag's block leaves the rank and announces an open "
                   "publication",
                   __LINE__);
  }
}

static void satisfy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct op o;
  memcpy(&o, args, sizeof o);
  R->complete[o.n] = 1;
}

static void destroy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct op o;
  memcpy(&o, args, sizeof o);
  known_complete(o.set, "a destroy overtakes an operation the EDT learned of",
                 __LINE__);
}

static uint64_t appended(void) {
  return arts_edt_queue_appended(arts_current_edt->q);
}
static bool byte_set(void) {
  return (arts_db_sync_unannounced & ARTS_DB_SYNC_UNANNOUNCED) != 0u;
}

static void issue(struct arts_edt_s *edt, enum arts_edt_queue_class_e cls,
                  arts_edt_queue_run_t run, struct op o) {
  uint64_t was = appended();
  bool set = byte_set();
  arts_edt_queue_issue(edt->q, cls, o.obj, run, &o, sizeof o);
  CHECK(byte_set() == (set || appended() != was));
}

/* Runs one call and notes one that appended nothing and made no mark. */
#define CALL(call)                                                             \
  do {                                                                         \
    uint64_t was_[DIDS];                                                       \
    memcpy(was_, t_did, sizeof was_);                                          \
    call;                                                                      \
    if (t_did[DID_WAIT] == was_[DID_WAIT] &&                                   \
        t_did[DID_NAME] == was_[DID_NAME] &&                                   \
        t_did[DID_MADE] == was_[DID_MADE]) {                                   \
      (void)atomic_fetch_add_explicit(                                         \
          &R->count[t_did[DID_CLAIM] == was_[DID_CLAIM] ? DID_NOTHING          \
                                                        : DID_CLAIM],          \
          1u, memory_order_relaxed);                                           \
    }                                                                          \
  } while (0)

/* A data operation on a flag's block, which the EDT holds. */
static void issue_held(struct arts_edt_s *edt, arts_edt_queue_run_t run,
                       struct op o, int f) {
  const uint64_t appended = arts_edt_queue_appended(edt->q);
  if (t_named[f]) {
    issue(edt, ARTS_EDT_QUEUE_DATA_OP, run, o);
  } else {
    run(NULL, &o);
  }
  t_named[f] = t_named[f] || arts_edt_queue_appended(edt->q) != appended;
}

/* Any word of the block. */
static void before(int f) {
  const uint64_t made = t_did[DID_MADE];
  const uint64_t entered = t_did[DID_WAIT] + t_did[DID_NAME];
  const bool named = t_named[f];
  t_named[f] = false;
  t_marks = 0;
  CALL(arts_db_sync_before_store(flag_obj(f) + 8u));
  const int want = t_did[DID_MADE] != made
                       ? 1
                       : (int)(t_did[DID_WAIT] + t_did[DID_NAME] - entered);
  CHECK(t_marks == want && "a call marks the hold once for what it entered");
  CHECK(t_named[f] == (want != 0) && "the hold marked is the block's");
  t_named[f] = t_named[f] || named;
  CHECK(!byte_set());
}
static void after(void) {
  const uint64_t was = appended();
  bool set = byte_set();
  t_marks = 0;
  CALL(arts_db_sync_after_load());
  CHECK(t_marks == 0);
  if (appended() != was) {
    const struct arts_edt_queue_s *q = arts_current_edt->q;
    set = q->appended != q->sync_marked;
  }
  CHECK(byte_set() == set);
}

static void answer(int id) {
  double t0 = now_s();
  struct arts_cut_s *cut;
  while ((cut = atomic_load_explicit(&R->rec[id], memory_order_acquire)) ==
         NULL) {
    (void)sched_yield();
    if (now_s() - t0 > BOUND_S) {
      fail("a publication never left its queue", __LINE__);
    }
  }
  R->complete[id] = 1;
  if (arts_edt_queue_unit(cut)) {
    arts_edt_queue_continue(cut, NULL);
  }
}

static void run_script(int me) {
  struct arts_edt_s *edt = me < NEDT ? R->edt[me] : NULL;
  uint32_t know = 0;
  uint32_t mine = 0; /* the EDT's own, which name their objects */
  uint32_t stored[NFLAG] = {0};
  bool held[NFLAG] = {false};
  char *s = R->script[me];
  for (const char *c = s; edt != NULL && *c != 0; c++) {
    if (strchr("SALRFX", *c) != NULL && c[1] >= '0' && c[1] < '0' + NFLAG) {
      held[c[1] - '0'] = true;
    }
  }
  while (*s != 0) {
    char t = *s++;
    if (t == ' ') {
      continue;
    }
    if (t == '!') {
      signal_to(*s++);
      continue;
    }
    if (t == '?') {
      wait_for(*s++);
      continue;
    }
    if (t == 'H') {
      issue(edt, ARTS_EDT_QUEUE_SYNC_OP, hand_run, (struct op){.set = know});
      continue;
    }
    int n = (int)strtol(s, &s, 10);
    switch (t) {
    case 'P':
      know |= 1u << n;
      mine |= 1u << n;
      issue(edt, ARTS_EDT_QUEUE_DATA_OP, publish_run,
            (struct op){.obj = pub_obj(n), .n = n});
      break;
    case 'T':
      know |= 1u << n;
      mine |= 1u << n;
      issue(edt, ARTS_EDT_QUEUE_SYNC_OP, satisfy_run, (struct op){.n = n});
      break;
    case 'D':
      issue(edt, ARTS_EDT_QUEUE_RETIRE_OP, destroy_run,
            (struct op){.obj = pub_obj(n),
                        .set = (know & ~mine) | (know & (1u << n))});
      break;
    case 'X':
      held[n] = false;
      issue(edt, ARTS_EDT_QUEUE_RETIRE_OP, giveup_run,
            (struct op){.obj = flag_obj(n), .n = n, .set = stored[n]});
      break;
    case 'F': {
      s++; /* ':' */
      int id = (int)strtol(s, &s, 10);
      issue_held(edt, publish_run, (struct op){.obj = flag_obj(n), .n = id}, n);
      break;
    }
    case 'S':
      before(n);
      stored[n] = know;
      atomic_store_explicit(&R->flag[n], know, memory_order_release);
      break;
    case 'A':
      before(n);
      stored[n] = know;
      know |= atomic_fetch_or_explicit(&R->flag[n], know, memory_order_acq_rel);
      after();
      break;
    case 'L':
      know |= atomic_load_explicit(&R->flag[n], memory_order_acquire);
      after();
      break;
    case 'R':
      held[n] = false;
      issue_held(edt, giveup_run,
                 (struct op){.obj = flag_obj(n), .n = n, .set = stored[n]}, n);
      break;
    case 'C':
      answer(n);
      break;
    default:
      fail("a program's token", __LINE__);
    }
  }
  if (edt == NULL) {
    return;
  }
  for (int f = 0; f < NFLAG; f++) {
    if (held[f]) {
      issue_held(edt, giveup_run,
                 (struct op){.obj = flag_obj(f), .n = f, .set = stored[f]}, f);
    }
  }
  issue(edt, ARTS_EDT_QUEUE_SYNC_OP, hand_run, (struct op){.set = know});
  if (arts_edt_queue_end(edt->q)) {
    arts_shared_release(&R->cb[me]);
  }
  signal_to((char)('0' + me));
}

/* An answers' thread of a random run: any open record, until none is left. */
static void answer_random(void) {
  double t0 = now_s();
  for (;;) {
    uint32_t done = atomic_load_explicit(&R->answered, memory_order_relaxed);
    if (done == (R->npub == NPUB ? UINT32_MAX : (1u << R->npub) - 1u)) {
      return;
    }
    int i = (int)((unsigned)rand_r(&t_rng) % (unsigned)R->npub);
    if ((done >> i & 1u) != 0u ||
        atomic_load_explicit(&R->rec[i], memory_order_relaxed) == NULL) {
      (void)sched_yield();
      if (now_s() - t0 > BOUND_S) {
        fail("a publication never left its queue", __LINE__);
      }
      continue;
    }
    if (((unsigned)rand_r(&t_rng) % 4u) == 0u) {
      (void)usleep(5);
    }
    if ((atomic_fetch_or_explicit(&R->answered, 1u << i,
                                  memory_order_relaxed) >>
             i &
         1u) == 0u) {
      answer(i);
      t0 = now_s();
    }
  }
}

static void edt_free_fixture(void *p) {
  struct arts_edt_s *e = p;
  arts_edt_queue_free(e->q);
  free(e);
  (void)atomic_fetch_add_explicit(&R->freed, 1, memory_order_acq_rel);
}

static void *thread_main(void *arg) {
  t_me = (int)(intptr_t)arg;
  t_rng = g_seed * 31u + (unsigned)t_me;
  memset(t_seen, 0, sizeof t_seen);
  if (t_me < NEDT) {
    arts_set_thread_local_edt_info(R->edt[t_me]);
  }
  if (R->tests_alone) {
    arts_db_sync_unannounced = 0;
  }
  if (t_me >= NEDT && R->p == NULL) {
    answer_random();
  } else {
    run_script(t_me);
  }
  arts_current_edt = NULL;
  return NULL;
}

static void run_one(struct run *r) {
  R = r;
  uint64_t marks0 = atomic_load_explicit(&g_marks_freed, memory_order_relaxed);
  for (int i = 0; i < NEDT; i++) {
    if (r->script[i][0] == 0) {
      continue;
    }
    r->nedt++;
    struct arts_edt_s *e = aligned_alloc(
        ARTS_CACHE_LINE_SIZE, (sizeof *e + ARTS_CACHE_LINE_SIZE - 1u) /
                                  ARTS_CACHE_LINE_SIZE * ARTS_CACHE_LINE_SIZE);
    CHECK(e != NULL);
    memset(e, 0, sizeof *e);
    e->guid = (arts_guid_t)(1000 + i);
    r->edt[i] = e;
    r->cb[i] = arts_shared_make(e, edt_free_fixture);
    e->self_cb = r->cb[i];
    for (int f = 0; f < NFLAG; f++) {
      for (const char *c = r->script[i]; *c != 0; c++) {
        if (strchr("SALRFX", *c) != NULL && c[1] == '0' + f) {
          (void)atomic_fetch_add_explicit(&r->holds[f], 1,
                                          memory_order_relaxed);
          break;
        }
      }
    }
  }
  pthread_t th[NTHR];
  bool on[NTHR];
  for (int i = 0; i < NTHR; i++) {
    on[i] = r->script[i][0] != 0;
    if (on[i]) {
      CHECK(pthread_create(&th[i], NULL, thread_main, (void *)(intptr_t)i) ==
            0);
    }
  }
  for (int i = 0; i < NTHR; i++) {
    if (on[i]) {
      CHECK(pthread_join(th[i], NULL) == 0);
    }
  }
  CHECK(atomic_load_explicit(&r->freed, memory_order_acquire) == r->nedt &&
        "every EDT ends: no wait is lost");
  CHECK(arts_shared_slot_empty(&place.newest));
  CHECK(ARTS_DB_SYNC_OPEN(atomic_load_explicit(arts_db_sync_outstanding,
                                               memory_order_acquire)) == 0u);
  uint64_t made =
      atomic_load_explicit(&r->count[DID_MADE], memory_order_relaxed);
  CHECK(atomic_load_explicit(&g_marks_freed, memory_order_relaxed) - marks0 ==
        made);
  uint32_t kept = atomic_load_explicit(&g_nkept, memory_order_relaxed);
  for (uint32_t i = 0; i < kept; i++) {
    CHECK(atomic_load_explicit(&g_kept[i]->wait_head, memory_order_relaxed) ==
              MARK_FILL &&
          "nobody writes a freed mark");
    arts_free(g_kept[i]);
  }
  atomic_store_explicit(&g_nkept, 0u, memory_order_relaxed);
#ifndef DS_PATHS_FREE
  for (int c = 0; r->p != NULL && c < DIDS; c++) {
    uint64_t have = atomic_load_explicit(&r->count[c], memory_order_relaxed);
    if (have < (uint64_t)r->p->least[c]) {
      (void)printf("count %d: %llu, at least %d expected\n", c,
                   (unsigned long long)have, r->p->least[c]);
      fail("the program did not take its path", __LINE__);
    }
  }
  for (int i = 0; r->p != NULL && i < 2; i++) {
    if (r->p->hold[i].sig != 0) {
      CHECK(atomic_load_explicit(&r->hold_hit[i], memory_order_relaxed) == 1);
    }
  }
#endif
  R = NULL;
}

static struct run *fresh(void) {
  struct run *r = calloc(1, sizeof *r);
  if (r == NULL) {
    fail("out of memory", __LINE__);
  }
  return r;
}

static void run_forced(const struct prog *p, bool tests_alone) {
  g_name = p->name;
  struct run *r = fresh();
  r->p = p;
  r->tests_alone = tests_alone;
  for (int i = 0; i < NTHR; i++) {
    if (p->thr[i] != NULL) {
      (void)snprintf(r->script[i], sizeof r->script[i], "%s", p->thr[i]);
    }
  }
  run_one(r);
  free(r);
}

static void run_random(unsigned seed, uint64_t total[DIDS]) {
  g_name = "random";
  g_seed = seed;
  struct run *r = fresh();
  r->tests_alone = (seed & 1u) != 0u;
  unsigned rng = seed;
  int nedt = 2 + (int)((unsigned)rand_r(&rng) % 2u);
  int id = 0;
  for (int i = 0; i < nedt; i++) {
    int len = 4 + (int)((unsigned)rand_r(&rng) % 7u);
    char *at = r->script[i];
    bool gone[NFLAG] = {false};
    for (int k = 0; k < len; k++) {
      unsigned x = (unsigned)rand_r(&rng) % 100u;
      int f = (int)((unsigned)rand_r(&rng) % NFLAG);
      if (x < 25u && id < NPUB - 1) {
        at += sprintf(at, "P%d ", id++);
      } else if (x < 30u && id < NPUB - 1 && !gone[f]) {
        at += sprintf(at, "F%d:%d ", f, id++);
      } else if (x < 34u) {
        at += sprintf(at, "D%d ", (int)((unsigned)rand_r(&rng) % (NPUB - 1)));
      } else if (x < 40u) {
        at += sprintf(at, "H ");
      } else if (x < 44u && !gone[f]) {
        gone[f] = true;
        at += sprintf(at, "R%d ", f);
      } else if (!gone[f]) {
        at += sprintf(at, "%c%d ", x < 65u ? 'S' : x < 82u ? 'A' : 'L', f);
      }
    }
    if (at == r->script[i]) {
      (void)sprintf(at, "H ");
    }
  }
  if (id == 0) {
    (void)strcat(r->script[0], "P0 ");
    id = 1;
  }
  r->npub = id;
  (void)strcpy(r->script[NEDT], "*");
  (void)strcpy(r->script[NEDT + 1], "*");
  run_one(r);
  for (int c = 0; c < DIDS; c++) {
    total[c] += atomic_load_explicit(&r->count[c], memory_order_relaxed);
  }
  free(r);
}

/* Two EDTs, one after the other, on one thread: what the first one's end
 * appends leaves the byte set.  The second one's first store-side call enters,
 * finds no queue and clears it; its next one enters no more. */
static void run_stale(void) {
  g_name = "stale";
  struct run *r = fresh();
  static const struct prog none = {.name = "stale"};
  r->p = &none;
  R = r;
  t_me = 0;
  for (int i = 0; i < 2; i++) {
    r->edt[i] = aligned_alloc(ARTS_CACHE_LINE_SIZE, 4096);
    CHECK(r->edt[i] != NULL && sizeof(struct arts_edt_s) <= 4096u);
    memset(r->edt[i], 0, 4096);
    r->cb[i] = arts_shared_make(r->edt[i], edt_free_fixture);
    r->edt[i]->self_cb = r->cb[i];
  }
  unsigned char byte = arts_db_sync_unannounced;
  arts_db_sync_unannounced = 0;
  arts_set_thread_local_edt_info(r->edt[0]);
  issue(r->edt[0], ARTS_EDT_QUEUE_DATA_OP, publish_run,
        (struct op){.obj = pub_obj(0), .n = 0});
  before(0);
  issue(r->edt[0], ARTS_EDT_QUEUE_SYNC_OP, hand_run, (struct op){.set = 1u});
  CHECK(!arts_edt_queue_end(r->edt[0]->q));
  arts_current_edt = NULL;
  answer(0);
  CHECK(atomic_load_explicit(&r->freed, memory_order_relaxed) == 1);
  CHECK(byte_set());

  arts_set_thread_local_edt_info(r->edt[1]);
  unsigned was = t_entered;
  before(0);
  CHECK(t_entered == was + 1u && r->edt[1]->q == NULL);
  before(0);
  CHECK(t_entered == was + 1u && r->edt[1]->q == NULL);
  arts_current_edt = NULL;
  arts_shared_release(&r->cb[1]);
  arts_db_sync_unannounced = byte;
  arts_free(g_kept[0]);
  atomic_store_explicit(&g_nkept, 0u, memory_order_relaxed);
  R = NULL;
  free(r);
}

/* What the thread that takes a moved EDT in does to its queue. */
static void *move_in(void *arg) {
  struct arts_edt_s *edt = arg;
  struct arts_cut_s *cut = arts_edt_queue_open_cut(&edt->q, edt->self_cb, NULL,
                                                   flag_obj(0), ARTS_CUT_MOVED);
  atomic_store_explicit(&R->rec[0], cut, memory_order_release);
  return NULL;
}

/* An EDT whose queue another thread opened, and holds open, before its body:
 * its first store-side call announces that entry, with the inline tests alone
 * and nothing announced on the rank. */
static void run_moved(void) {
  g_name = "moved";
  struct run *r = fresh();
  static const struct prog none = {.name = "moved"};
  r->p = &none;
  R = r;
  t_me = 0;
  struct arts_edt_s *edt = aligned_alloc(ARTS_CACHE_LINE_SIZE, 4096);
  CHECK(edt != NULL && sizeof(struct arts_edt_s) <= 4096u);
  memset(edt, 0, 4096);
  r->edt[0] = edt;
  r->cb[0] = arts_shared_make(edt, edt_free_fixture);
  edt->self_cb = r->cb[0];
  unsigned char byte = arts_db_sync_unannounced;
  arts_db_sync_unannounced = 0;
  pthread_t th;
  CHECK(pthread_create(&th, NULL, move_in, edt) == 0);
  CHECK(pthread_join(th, NULL) == 0);
  CHECK(!byte_set());
  arts_set_thread_local_edt_info(edt);
  before(0);
  CHECK(atomic_load_explicit(&r->count[DID_MADE], memory_order_relaxed) == 1u);
  answer(0);
  CHECK(atomic_load_explicit(&r->count[DID_END], memory_order_relaxed) == 1u);
  CHECK(!arts_edt_queue_end(edt->q));
  arts_current_edt = NULL;
  CHECK(atomic_load_explicit(&r->freed, memory_order_relaxed) == 1);
  CHECK(arts_shared_slot_empty(&place.newest));
  memset(t_named, 0, sizeof t_named);
  arts_db_sync_unannounced = byte;
  arts_free(g_kept[0]);
  atomic_store_explicit(&g_nkept, 0u, memory_order_relaxed);
  R = NULL;
  free(r);
}

/* The rank's end before an EDT's end entry could run: the entry keeps its
 * mark, the observer's open wait loses its count to the sweep, and the place is
 * emptied. */
static void run_cut(void) {
  g_name = "cut";
  struct run *r = fresh();
  static const struct prog none = {.name = "cut"};
  r->p = &none;
  R = r;
  t_me = 0;
  for (int i = 0; i < 2; i++) {
    r->edt[i] = aligned_alloc(ARTS_CACHE_LINE_SIZE, 4096);
    CHECK(r->edt[i] != NULL && sizeof(struct arts_edt_s) <= 4096u);
    memset(r->edt[i], 0, 4096);
    r->cb[i] = arts_shared_make(r->edt[i], edt_free_fixture);
    r->edt[i]->self_cb = r->cb[i];
  }
  uint64_t marks0 = atomic_load_explicit(&g_marks_freed, memory_order_relaxed);
  arts_current_edt = r->edt[0];
  issue(r->edt[0], ARTS_EDT_QUEUE_DATA_OP, publish_run,
        (struct op){.obj = pub_obj(0), .n = 0});
  arts_db_sync_before_store(flag_obj(0));
  arts_current_edt = r->edt[1];
  arts_db_sync_after_load();
  arts_current_edt = NULL;
  atomic_store_explicit(&g_rank_end, 1, memory_order_relaxed);
  answer(0);
  CHECK(ARTS_DB_SYNC_OPEN(atomic_load_explicit(arts_db_sync_outstanding,
                                               memory_order_relaxed)) == 1u);
  CHECK(!arts_shared_slot_empty(&place.newest));
#ifdef ARTS_DEBUG_TEARDOWN
  CHECK(arts_db_sync_debug_check() == 0u);
#endif
  arts_edt_queue_sweep(r->edt[0]->q);
  arts_edt_queue_sweep(r->edt[1]->q);
  arts_db_sync_teardown();
  CHECK(arts_shared_slot_empty(&place.newest));
  CHECK(atomic_load_explicit(&g_marks_freed, memory_order_relaxed) == marks0);
  /* What the process exit reclaims: the entry never run holds the last. */
  arts_shared_ptr_t h;
  memcpy(&h, arts_edt_queue_last(r->edt[0]->q)->u.op.args, sizeof h);
  arts_shared_release(&h);
  CHECK(atomic_load_explicit(&g_marks_freed, memory_order_relaxed) ==
        marks0 + 1u);
  arts_free(g_kept[0]);
  atomic_store_explicit(&g_nkept, 0u, memory_order_relaxed);
  arts_shared_release(&r->cb[0]);
  arts_shared_release(&r->cb[1]);
  CHECK(atomic_load_explicit(&r->freed, memory_order_relaxed) == 2);
  R = NULL;
  free(r);
}

int main(int argc, char **argv) {
  long rounds = argc > 1 ? strtol(argv[1], NULL, 10) : 3000;
  unsigned seed = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 10) : 1u;
  const char *only = argc > 3 ? argv[3] : "all";
  bool all = strcmp(only, "all") == 0;
  int forced = 0;
  for (int i = 0; i < NPROG; i++) {
    if (all || strcmp(only, progs[i].name) == 0) {
      run_forced(&progs[i], false);
      run_forced(&progs[i], true);
      forced++;
    }
  }
  uint64_t total[DIDS] = {0};
  if (all || strcmp(only, "random") == 0) {
    for (long i = 0; i < rounds; i++) {
      run_random(seed + (unsigned)i, total);
    }
    static const char *const what[DIDS] = {"nothing", "claim", "wait", "name",
                                           "made",    "end",   "drain"};
    (void)printf("random:");
    for (int c = 0; c < DIDS; c++) {
      (void)printf(" %s=%llu", what[c], (unsigned long long)total[c]);
      if (rounds >= 1000) {
        CHECK(total[c] != 0u && "the random programs took every branch");
      }
    }
    (void)printf("\n");
  }
  if (all || strcmp(only, "stale") == 0) {
    run_stale();
    forced++;
  }
  if (all || strcmp(only, "moved") == 0) {
    run_moved();
    forced++;
  }
  if (all || strcmp(only, "cut") == 0) {
    run_cut(); /* last: the rank's end stands */
    forced++;
  }
  (void)printf("PASS db_sync_marks: %d forced programs, %ld random\n", forced,
               all || strcmp(only, "random") == 0 ? rounds : 0L);
  return 0;
}
