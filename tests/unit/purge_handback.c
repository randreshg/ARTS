/* SPDX-License-Identifier: Apache-2.0
 *
 * The publish-flight schedules in which the release that takes its rank's
 * last hold meets another flight of its rank, forced in every round
 * (whitebox).  The rounds are db_write_turn_shapes's; this program holds the
 * block's publish-flight steps (arts_db_publish_step_hook) on rank 1 so that
 * each round takes one schedule:
 *
 *   same_tenure (pubrel, relrel3): the turn's other write halves meet at
 *     PUSHED, so the first flight covers them; its handler, having posted
 *     them, waits at LOOKED until E0, whose release took the rank's last
 *     hold, has pushed, and E0 waits at PUSHED until the flight relaunched
 *     for its waiter has landed.  The handler looks again on its joiner's
 *     mark and relaunches for E0's waiter; E0 then claims a flight of its
 *     own.
 *   next_tenure (chain, two progress threads): the first tenure's ACK waits at
 *     its entry, and opens X's gate, until X, the second tenure's writer, has
 *     pushed; X waits at PUSHED until the flight relaunched for its waiter
 *     has landed.  The first tenure's handler relaunches for X's waiter; X
 *     then claims a flight of its own.
 *   joined (relrel): the first flight's handler, having posted E1, waits at
 *     LOOKED until E0 has pushed and joined that flight; its second look
 *     relaunches for E0's waiter, and E0, which joined, returns alone.
 *
 * A writer held at PUSHED has not looked at the flight word, so only a
 * relaunch can cover its waiter: the landing that releases it is the first at
 * or above its version, whichever progress thread reports it.
 *
 * W, the home's own writer, waits behind every turn, so a payload leg the rank
 * sends after its hand-back lands while the right is at the home, which a
 * Debug home refuses.  A round whose schedule does not form (a hold that ran
 * out, a step that never came) fails the run on rank 1.
 *
 * PURGE_HANDBACK_MODE names the schedule and PURGE_HANDBACK_HOLD_MS bounds
 * each hold; the arguments are the rounds' (shapes, rounds).
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/types.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"

#define main db_write_turn_shapes_main
#include "../ocr/db_write_turn_shapes.c"
#undef main

#define HNAME "purge_handback"

/* The flight word's join mark. */
#define FLIGHT_DIRTY 2u

enum { MODE_SAME_TENURE, MODE_NEXT_TENURE, MODE_JOINED, MODE_COUNT };
static const char *const mode_name[MODE_COUNT] = {"same_tenure", "next_tenure",
                                                  "joined"};

/* Set by main on every process before the runtime starts. */
static int g_mode = -1;
static long g_hold_ms;
static uint64_t g_rounds;

/* Rank 1's view of the round it is in.  turn_begins resets it inside E0's
 * hold, before any write half of the round has pushed, and turn_ends closes it
 * once the round's last flight has landed and its relaunch has been
 * reported, so no step of another round is counted; steps outside a round are
 * not looked at. */
static _Atomic(int) g_on;
static _Atomic(unsigned int) g_others_want; /* write halves that meet */
static _Atomic(unsigned int) g_others;      /* pushed, not the last hold */
static _Atomic(unsigned int) g_lasts;       /* pushed by a won claim */
static _Atomic(unsigned int) g_acks;
static _Atomic(unsigned int) g_looks;
static _Atomic(unsigned int) g_landings;
static _Atomic(int) g_relaunched; /* after the holding writer's push */
/* The holding writer's waiter version, stored before its push is counted.
 * Until that writer looks at the flight word only a relaunch can cover its
 * waiter, so a flight that lands at or above this version is a relaunch's,
 * whichever progress thread reports the landing and the relaunch. */
static _Atomic(uint64_t) g_holder_version;
static _Atomic(int) g_landed; /* that relaunch's flight landed */
static _Atomic(int) g_held;   /* the ACK or LOOKED hold ended on its cue */
static _Atomic(int) g_joined;
static _Atomic(int) g_ack_entered;
static _Atomic(unsigned int) g_missed;    /* holds that ran out */
static _Atomic(unsigned int) g_missed_at; /* which: one bit per hold site */
/* When each mark of the round was first reached, in ms since turn_begins
 * (-1: not reached), printed with a round that did not form. */
enum { T_ACK, T_GATE, T_PUSH, T_RELAUNCH, T_LANDED, T_ENDS, T_COUNT };
static const char *const t_name[T_COUNT] = {"ack",      "gate",   "push",
                                            "relaunch", "landed", "ends"};
static _Atomic(long) g_t[T_COUNT];
static _Atomic(long) g_t0;
/* Rank 1's flight word of the block, looked up by the first turn. */
static _Atomic(_Atomic(unsigned int) *) g_flight;
static uint64_t g_formed; /* rounds formed: turn_ends' alone */

static void nap(void) {
  struct timespec ts = {0, 50000L};
  (void)nanosleep(&ts, NULL);
}

static void mark(unsigned int t) {
  long now = now_ms() - atomic_load_explicit(&g_t0, memory_order_relaxed);
  long unset = -1L;
  (void)atomic_compare_exchange_strong_explicit(
      &g_t[t], &unset, now, memory_order_relaxed, memory_order_relaxed);
}

static bool hold(bool (*ready)(void), unsigned int site) {
  long deadline = now_ms() + g_hold_ms;
  while (!ready()) {
    if (now_ms() > deadline) {
      (void)atomic_fetch_add_explicit(&g_missed, 1u, memory_order_relaxed);
      (void)atomic_fetch_or_explicit(&g_missed_at, 1u << site,
                                     memory_order_relaxed);
      return false;
    }
    nap();
  }
  return true;
}

static unsigned int ld(_Atomic(unsigned int) *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}

static bool others_met(void) { return ld(&g_others) >= ld(&g_others_want); }

/* The holding writer: E0 of a turn, or X, the second tenure's. */
static unsigned int holder_push(void) {
  return g_mode == MODE_NEXT_TENURE ? 2u : 1u;
}

static bool holder_pushed(void) { return ld(&g_lasts) >= holder_push(); }

static bool holder_joined(void) {
  _Atomic(unsigned int) *f =
      atomic_load_explicit(&g_flight, memory_order_acquire);
  return holder_pushed() && f != NULL &&
         (atomic_load_explicit(f, memory_order_acquire) & FLIGHT_DIRTY) != 0u;
}

static bool relaunch_landed(void) {
  return atomic_load_explicit(&g_landed, memory_order_acquire) != 0;
}

static bool ack_entered(void) {
  return atomic_load_explicit(&g_ack_entered, memory_order_acquire) != 0;
}

/* The round's flights all land: same_tenure's and next_tenure's relaunch and
 * the holding writer's own flight, joined's relaunch.  The relaunch is
 * reported after it left, so its report can trail its landing. */
static bool round_done(void) {
  return ld(&g_landings) >= (g_mode == MODE_JOINED ? 1u : 2u) &&
         atomic_load_explicit(&g_relaunched, memory_order_acquire) != 0;
}

static void step_hook(arts_guid_t db, unsigned int step, uint64_t version,
                      bool last) {
  (void)db;
  if (atomic_load_explicit(&g_on, memory_order_acquire) == 0) {
    return;
  }
  switch (step) {
  case ARTS_DB_PUBLISH_STEP_PUSHED:
    if (!last) {
      (void)atomic_fetch_add_explicit(&g_others, 1u, memory_order_acq_rel);
      if (g_mode == MODE_SAME_TENURE) {
        (void)hold(others_met, 0u);
      }
      return;
    }
    if (ld(&g_lasts) + 1u == holder_push()) {
      atomic_store_explicit(&g_holder_version, version, memory_order_release);
    }
    if (atomic_fetch_add_explicit(&g_lasts, 1u, memory_order_acq_rel) + 1u ==
        holder_push()) {
      mark(T_PUSH);
      if (g_mode != MODE_JOINED) {
        (void)hold(relaunch_landed, 1u);
      }
    }
    return;
  case ARTS_DB_PUBLISH_STEP_ACK:
    if (atomic_fetch_add_explicit(&g_acks, 1u, memory_order_acq_rel) != 0u) {
      return;
    }
    mark(T_ACK);
    if (g_mode == MODE_SAME_TENURE) {
      (void)hold(others_met, 2u);
    } else if (g_mode == MODE_NEXT_TENURE) {
      atomic_store_explicit(&g_ack_entered, 1, memory_order_release);
      if (hold(holder_pushed, 3u)) {
        atomic_store_explicit(&g_held, 1, memory_order_release);
      }
    }
    return;
  case ARTS_DB_PUBLISH_STEP_LOOKED:
    if (atomic_fetch_add_explicit(&g_looks, 1u, memory_order_acq_rel) != 0u) {
      return;
    }
    if (g_mode == MODE_SAME_TENURE) {
      if (hold(holder_pushed, 4u)) {
        atomic_store_explicit(&g_held, 1, memory_order_release);
      }
    } else if (g_mode == MODE_JOINED) {
      if (hold(holder_joined, 5u)) {
        atomic_store_explicit(&g_joined, 1, memory_order_release);
      }
    }
    return;
  case ARTS_DB_PUBLISH_STEP_RELAUNCHED:
    if (holder_pushed()) {
      mark(T_RELAUNCH);
      atomic_store_explicit(&g_relaunched, 1, memory_order_release);
    }
    return;
  case ARTS_DB_PUBLISH_STEP_LANDED:
    if (holder_pushed() &&
        version >=
            atomic_load_explicit(&g_holder_version, memory_order_acquire)) {
      mark(T_LANDED);
      atomic_store_explicit(&g_landed, 1, memory_order_release);
    }
    (void)atomic_fetch_add_explicit(&g_landings, 1u, memory_order_acq_rel);
    return;
  default:
    return;
  }
}

static int mode_takes(unsigned int s) {
  switch (g_mode) {
  case MODE_SAME_TENURE:
    return s == S_PUBREL || s == S_RELREL3;
  case MODE_NEXT_TENURE:
    return s == S_CHAIN;
  case MODE_JOINED:
    return s == S_RELREL;
  default:
    return 0;
  }
}

static void turn_begins(uint64_t r, unsigned int s, arts_guid_t db) {
  if (!mode_takes(s)) {
    printf("FAIL: " HNAME " %s round %llu: shape %s is not this schedule's\n",
           mode_name[g_mode], (unsigned long long)r, shape_name[s]);
    arts_test_fail();
  }
  if (atomic_load_explicit(&g_flight, memory_order_relaxed) == NULL) {
    arts_shared_ptr_t h = arts_route_table_lookup_db(db);
    struct arts_db_s *d = (struct arts_db_s *)arts_shared_get(h);
    if (d != NULL) {
      atomic_store_explicit(&g_flight, &d->cache.pub_flight,
                            memory_order_release);
    }
    arts_shared_release(&h);
  }
  atomic_store_explicit(&g_others_want, s == S_RELREL ? 1u : 2u,
                        memory_order_relaxed);
  atomic_store_explicit(&g_others, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_lasts, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_acks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_looks, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_landings, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_relaunched, 0, memory_order_relaxed);
  atomic_store_explicit(&g_landed, 0, memory_order_relaxed);
  atomic_store_explicit(&g_holder_version, UINT64_MAX, memory_order_relaxed);
  atomic_store_explicit(&g_held, 0, memory_order_relaxed);
  atomic_store_explicit(&g_joined, 0, memory_order_relaxed);
  atomic_store_explicit(&g_ack_entered, 0, memory_order_relaxed);
  atomic_store_explicit(&g_missed, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_missed_at, 0u, memory_order_relaxed);
  for (unsigned int t = 0; t < T_COUNT; t++) {
    atomic_store_explicit(&g_t[t], -1L, memory_order_relaxed);
  }
  atomic_store_explicit(&g_t0, now_ms(), memory_order_relaxed);
  atomic_store_explicit(&g_on, 1, memory_order_release);
}

static void turn_ends(uint64_t r, unsigned int s) {
  mark(T_ENDS);
  (void)hold(round_done, 6u);
  atomic_store_explicit(&g_on, 0, memory_order_release);
  int relaunched = atomic_load_explicit(&g_relaunched, memory_order_acquire);
  int landed = atomic_load_explicit(&g_landed, memory_order_acquire);
  int held = atomic_load_explicit(&g_held, memory_order_acquire);
  int joined = atomic_load_explicit(&g_joined, memory_order_acquire);
  unsigned int missed = ld(&g_missed);
  unsigned int acks = ld(&g_acks);
  bool formed = missed == 0u && relaunched && landed &&
                (g_mode == MODE_JOINED ? joined && acks == 2u : held);
  if (!formed) {
    printf("FAIL: " HNAME " %s round %llu (%s): the schedule did not form "
           "(missed %u, others %u, lasts %u, acks %u, looks %u, landings %u, "
           "held %d, relaunched %d, landed %d, joined %d)\n",
           mode_name[g_mode], (unsigned long long)r, shape_name[s], missed,
           ld(&g_others), ld(&g_lasts), acks, ld(&g_looks), ld(&g_landings),
           held, relaunched, landed, joined);
    printf("FAIL: " HNAME " %s round %llu: holds run out at sites %x; ms:",
           mode_name[g_mode], (unsigned long long)r, ld(&g_missed_at));
    for (unsigned int t = 0; t < T_COUNT; t++) {
      printf(" %s %ld", t_name[t],
             atomic_load_explicit(&g_t[t], memory_order_relaxed));
    }
    printf("\n");
    arts_test_fail();
  } else {
    g_formed++;
    printf(HNAME " %s round %llu (%s) formed\n", mode_name[g_mode],
           (unsigned long long)r, shape_name[s]);
  }
  if (r == g_rounds && g_formed == g_rounds) {
    printf("PASS: " HNAME " %s: %llu of %llu rounds formed\n",
           mode_name[g_mode], (unsigned long long)g_formed,
           (unsigned long long)g_rounds);
  }
}

/* paramv[0]: X's gate.  Opens it once the first tenure's ACK is held, so
 * that X misses that tenure and is granted beside the ACK. */
static void gate_opener_edt(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  (void)hold(ack_entered, 7u);
  mark(T_GATE);
  open_event((arts_guid_t)paramv[0]);
}

static void open_gate_later(arts_guid_t gate) {
  uint64_t p = (uint64_t)gate;
  (void)arts_edt_create(gate_opener_edt, 1, &p, 0,
                        &(arts_edt_hint_t){.rank = arts_get_current_rank()});
}

int main(int argc, char **argv) {
  const char *m = getenv("PURGE_HANDBACK_MODE");
  const char *h = getenv("PURGE_HANDBACK_HOLD_MS");
  for (int k = 0; m != NULL && k < MODE_COUNT; k++) {
    if (strcmp(m, mode_name[k]) == 0) {
      g_mode = k;
    }
  }
  g_hold_ms = h != NULL ? strtol(h, NULL, 10) : 0L;
  g_rounds = argc > 2 ? strtoull(argv[2], NULL, 10) : ROUNDS;
  if (g_mode < 0 || g_hold_ms <= 0L || g_rounds == 0u) {
    printf("FAIL: " HNAME " give PURGE_HANDBACK_MODE=same_tenure|next_tenure|"
           "joined and PURGE_HANDBACK_HOLD_MS=<ms>\n");
    return 1;
  }
  arts_db_publish_step_hook = step_hook;
  g_turn_begins = turn_begins;
  g_turn_ends = turn_ends;
  if (g_mode == MODE_NEXT_TENURE) {
    g_open_gate = open_gate_later;
  }
  return arts_rt(argc, argv);
}
