/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_queue_mt — the per-EDT queue under a producer and two closers.
 *
 * A fixture EDT runs a random program of operations of every admission class:
 * the producer thread issues them (each at the call or queued), then ends; two
 * closer threads take the answers the frames exposed, out of order, and
 * close them; some answers arrive inline in the frame.  The unit defines the
 * queue's step hook (the module's own default is the schedule-fuzz point), so
 * every point where the queue's threads decide is a fuzz point of this unit,
 * and a few fixed programs hold one thread at a step until another has
 * passed a condition.  Over every run:
 *   - each operation takes effect once and completes once, and each takes
 *     effect only after every earlier operation it must follow completed (the
 *     pairs table, checked at the effect);
 *   - no entry is stranded: every operation took effect when the threads end;
 *   - the EDT is freed once, and only after the producer's end began and
 *     every operation completed (the deleter frees the queue block, so a
 *     thread that touches the block after its EDT is gone is a use after
 *     free under AddressSanitizer).
 */
/* clang-format off */
/* The forced schedules, each with its hold and the condition that opens it:
 *   baton1    hold: the producer, at its first put-down.  Opens: a closer's
 *             claim stands on the baton.  The put-down fails and the producer
 *             runs the queued operation.
 *   baton2    hold: a closer, at its claim.  Opens: the producer's append
 *             returned, so its put-down succeeded.  The closer finds the
 *             baton free and runs the queued operation.
 *   putclaim  hold: a closer, at its first put-down, with its list drained.
 *             Opens: the producer's append claimed.  The producer asked the
 *             admission for the operation while the first entry was still
 *             live, before the closers started; the answer was "queued", and
 *             it appends on that answer once the closer holds.  The closer's
 *             put-down fails and the closer runs the appended operation.
 *   endclaim  hold: a closer, at its put-down, with every operation run.
 *             Opens: the producer's END claim landed.  The closer's put-down
 *             fails, it looks again and writes FINAL, and the EDT is freed on
 *             that thread.
 *   final     hold: closer 1, at its claim.  Opens: closer 2's whole
 *             continuation returned.  Closer 1's claim reads FINAL with the
 *             EDT alive only through its record.
 *   recharge  hold: closer 1, inside its continuation after it re-charged the
 *             record.  Opens: closer 2's continuation, the record's next
 *             phase, returned.  That phase ended the EDT: closer 1's
 *             continuation then returns "re-charged" and touches nothing.
 *   order     hold: closer 1, inside its continuation before its last step.
 *             Opens: closer 2's continuation returned.  Closer 2's advance
 *             stops at closer 1's open record.
 *   early     hold: the producer, before its END claim.  Opens: a closer's
 *             continuation returned, its put-down done and its count
 *             dropped, with every operation completed.  The END claim finds
 *             the baton free, the advance finds nothing left and writes
 *             FINAL, and the EDT is freed on the producer.
 *   link      hold: the producer, at its claim, after its link.  Opens: the
 *             closer's answer ran its whole advance.  The closer runs the
 *             linked, unclaimed operation, and the producer's claim finds
 *             nothing to run.
 *   rankend   hold: a closer, at its first look at the list.  Opens: the
 *             producer set the rank's end.  The closer's advance stops at the
 *             next operation with the baton held, the producer's later
 *             appends and its end claim find the baton held, and nothing more
 *             runs.
 */
/* clang-format on */
/*
 * Arguments: [rounds [seed [scenario]]]; scenario is one of the names above,
 * "random" or "all" (the default).  Links the runtime library; the queue
 * source is compiled into the unit under names of its own.  A failure ends
 * the program with status 1.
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

#define arts_edt_queue_admits qt_admits
#define arts_edt_queue_append qt_append
#define arts_edt_queue_live_names_from qt_live_names_from
#define arts_edt_queue_open_cut qt_open_cut
#define arts_edt_queue_open_frame_cut qt_open_frame_cut
#define arts_edt_queue_frame_alone qt_frame_alone
#define arts_edt_queue_entries_live qt_entries_live
#define arts_edt_queue_unit qt_unit
#define arts_edt_queue_cts_unit qt_cts_unit
#define arts_edt_queue_continue qt_continue
#define arts_edt_queue_end qt_end
#define arts_edt_queue_sweep qt_sweep
#define arts_edt_queue_free qt_free
#define arts_db_sync_unannounced qt_unannounced

struct arts_edt_queue_s;
static void qt_step(struct arts_edt_queue_s *q, int step);
#define ARTS_EDT_QUEUE_STEP(q, step) qt_step((q), (int)(step))
static _Atomic(int) qt_rank_end;
#define ARTS_EDT_QUEUE_RANK_END()                                              \
  (atomic_load_explicit(&qt_rank_end, memory_order_acquire) != 0)

#include "arts/edt_queue.h"

/* Overridable so that a mutated copy of the queue source can stand in for it.
 */
#ifndef QT_QUEUE_SRC
#define QT_QUEUE_SRC "../../libs/src/core/edt_queue.c"
#endif
#include QT_QUEUE_SRC

static const char *g_scenario_name = "random";

static _Noreturn void fail(const char *what, int line) {
  (void)printf("FAIL edt_queue_mt: %s (scenario %s, line %d)\n", what,
               g_scenario_name, line);
  (void)fflush(stdout);
  _exit(1);
}
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fail(#c, __LINE__);                                                      \
    }                                                                          \
  } while (0)

enum cls { C_SYNC, C_DATA, C_RETIRE, C_RETIRE_E, C_OBTAIN };

struct op {
  enum cls cls;
  arts_guid_t obj;
  uint32_t n0, n1;
  bool in0, in1;
};

#define OBJ_E 100
#define OP(c, o, n0, n1, i0, i1)                                               \
  ((struct op){(c), (arts_guid_t)(o), (n0), (n1), (i0), (i1)})

static bool must_follow(const struct op *i, const struct op *j) {
  switch (j->cls) {
  case C_SYNC:
  case C_RETIRE_E:
    return i->cls != C_OBTAIN;
  case C_DATA:
  case C_RETIRE:
    return i->obj == j->obj;
  case C_OBTAIN:
    return false;
  }
  return false;
}

enum scenario {
  S_RANDOM,
  S_BATON1,
  S_BATON2,
  S_FINAL,
  S_EARLY,
  S_LINK,
  S_ORDER,
  S_PUTCLAIM,
  S_ENDCLAIM,
  S_RECHARGE,
  S_RANKEND,
};

struct pend {
  int op, phase;
  struct arts_cut_s *cut;
};

struct run {
  enum scenario sc;
  const struct op *prog;
  int nops;
  arts_shared_ptr_t cb;
  struct arts_edt_queue_s *q;
  _Atomic(int) *eff, *comp, *eff_role;
  int *ph;
  _Atomic(int) ncomp, end_called, freed, freed_role, producer_done, owed;
  bool abandoned;
  pthread_mutex_t mu;
  struct pend *pool;
  int npool;
  _Atomic(int) issued_all, at_put, put_done, k1_gated, k2_done, k1_in_cont,
      answers_done, hook_once, at_look, rank_set, issued_first;
  unsigned seed;
};

static struct run *g_run;
static _Thread_local int t_role; /* 0 the producer, 1 and 2 the closers */
static _Thread_local unsigned t_rng;

static void wait_flag(_Atomic(int) *flag, const char *what) {
  struct timespec t0, t;
  (void)clock_gettime(CLOCK_MONOTONIC, &t0);
  while (atomic_load_explicit(flag, memory_order_acquire) == 0) {
    sched_yield();
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    if (t.tv_sec - t0.tv_sec > 30) {
      (void)printf("gate timeout: %s\n", what);
      fail("a forced schedule did not come about", __LINE__);
    }
  }
}

static void wait_eff(struct run *r, int j) {
  struct timespec t0, t;
  (void)clock_gettime(CLOCK_MONOTONIC, &t0);
  while (atomic_load_explicit(&r->eff[j], memory_order_acquire) == 0) {
    sched_yield();
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    if (t.tv_sec - t0.tv_sec > 15) {
      fail("a queued operation was not run: its entry is stranded", __LINE__);
    }
  }
}

/* Waits until `n` claims stand on the baton: the holder's own and a
 * closer's, whatever step of the closer made it. */
static void wait_claims(struct arts_edt_queue_s *q, uint64_t n) {
  struct timespec t0, t;
  (void)clock_gettime(CLOCK_MONOTONIC, &t0);
  while ((atomic_load_explicit(&q->qw, memory_order_acquire) &
          ARTS_EDT_QUEUE_CLAIMS) < n) {
    sched_yield();
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    if (t.tv_sec - t0.tv_sec > 30) {
      fail("the closer's claim did not reach the baton", __LINE__);
    }
  }
}

/* Waits until the producer's END claim stands on the baton. */
static void wait_end(struct arts_edt_queue_s *q) {
  struct timespec t0, t;
  (void)clock_gettime(CLOCK_MONOTONIC, &t0);
  while ((atomic_load_explicit(&q->qw, memory_order_acquire) &
          ARTS_EDT_QUEUE_END) == 0u) {
    sched_yield();
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    if (t.tv_sec - t0.tv_sec > 30) {
      fail("the producer's end claim did not reach the baton", __LINE__);
    }
  }
}

static void set_flag(_Atomic(int) *flag) {
  atomic_store_explicit(flag, 1, memory_order_release);
}

static bool once(struct run *r) {
  return atomic_exchange_explicit(&r->hook_once, 1, memory_order_acq_rel) == 0;
}

static void qt_step(struct arts_edt_queue_s *q, int step) {
  (void)q;
  struct run *r = g_run;
  if (r == NULL) {
    return;
  }
  switch (r->sc) {
  case S_BATON1:
    if (step == ARTS_EDT_QUEUE_STEP_H2_PUT && t_role == 0 && once(r)) {
      set_flag(&r->at_put);
      wait_claims(q, 2);
    }
    return;
  case S_BATON2:
    if (step == ARTS_EDT_QUEUE_STEP_H2_PUT && t_role == 0 && once(r)) {
      set_flag(&r->at_put);
    } else if (step == ARTS_EDT_QUEUE_STEP_C2_CLAIM && t_role != 0) {
      wait_flag(&r->put_done, "baton2 put_done");
    }
    return;
  case S_FINAL:
    if (step == ARTS_EDT_QUEUE_STEP_C2_CLAIM && t_role == 1) {
      set_flag(&r->k1_gated);
      wait_flag(&r->k2_done, "final k2_done");
      /* The other closer's whole continuation has ended: this record's
       * reference alone keeps the EDT, and its claim is still to come. */
      CHECK(atomic_load_explicit(&r->freed, memory_order_acquire) == 0);
    }
    return;
  case S_LINK:
    if (step == ARTS_EDT_QUEUE_STEP_P2_CLAIM && t_role == 0 && once(r)) {
      set_flag(&r->at_put);
      wait_flag(&r->answers_done, "link answers_done");
    }
    return;
  case S_PUTCLAIM:
    if (step == ARTS_EDT_QUEUE_STEP_H2_PUT && t_role != 0 && once(r)) {
      set_flag(&r->at_put);
      wait_claims(q, 2);
    }
    return;
  case S_ENDCLAIM:
    if (step == ARTS_EDT_QUEUE_STEP_H2_PUT && t_role != 0 && once(r)) {
      set_flag(&r->at_put);
      wait_end(q);
    }
    return;
  case S_RANKEND:
    if (step == ARTS_EDT_QUEUE_STEP_H1_LOOK && t_role != 0 && once(r)) {
      set_flag(&r->at_look);
      wait_flag(&r->rank_set, "rankend rank_set");
    }
    return;
  case S_EARLY:
  case S_ORDER:
  case S_RECHARGE:
    return;
  case S_RANDOM:
    break;
  }
  unsigned x = (unsigned)rand_r(&t_rng) % 100u;
  if (x < 14u) {
    sched_yield();
  } else if (x < 16u) {
    (void)usleep(20);
  }
}

static void pause_in_cont(struct run *r, int j) {
  if (r->sc == S_ORDER && j == 0) {
    set_flag(&r->k1_in_cont);
    wait_flag(&r->k2_done, "order k2_done");
  } else if (r->sc == S_RANDOM && ((unsigned)rand_r(&t_rng) % 4u) == 0u) {
    sched_yield();
  }
}

static void run_deleter(void *p) {
  struct run *r = p;
  CHECK(atomic_fetch_add_explicit(&r->freed, 1, memory_order_acq_rel) == 0);
  atomic_store_explicit(&r->freed_role, t_role, memory_order_relaxed);
  CHECK(atomic_load_explicit(&r->end_called, memory_order_acquire) == 1);
  CHECK(r->abandoned ||
        atomic_load_explicit(&r->ncomp, memory_order_acquire) == r->nops);
  qt_free(r->q);
}

static void drop(arts_shared_ptr_t p) { arts_shared_release(&p); }

static void effect(struct run *r, int j) {
  for (int i = 0; i < j; i++) {
    if (must_follow(&r->prog[i], &r->prog[j])) {
      CHECK(atomic_load_explicit(&r->comp[i], memory_order_acquire) == 1);
    }
  }
  CHECK(atomic_fetch_add_explicit(&r->eff[j], 1, memory_order_acq_rel) == 0);
  atomic_store_explicit(&r->eff_role[j], t_role, memory_order_relaxed);
  if (r->prog[j].cls == C_RETIRE_E) {
    drop(r->cb);
  }
}

static void complete(struct run *r, int j) {
  CHECK(atomic_fetch_add_explicit(&r->comp[j], 1, memory_order_acq_rel) == 0);
  (void)atomic_fetch_add_explicit(&r->ncomp, 1, memory_order_acq_rel);
}

static void expose(struct run *r, int j, int phase, uint32_t n, bool inl,
                   struct arts_cut_s *cut) {
  for (uint32_t k = 0; k < n; k++) {
    if (inl) {
      CHECK(!qt_unit(cut));
    } else {
      (void)atomic_fetch_add_explicit(&r->owed, 1, memory_order_relaxed);
      CHECK(pthread_mutex_lock(&r->mu) == 0);
      r->pool[r->npool++] = (struct pend){j, phase, cut};
      CHECK(pthread_mutex_unlock(&r->mu) == 0);
    }
  }
}

static bool run_cont(struct arts_cut_s *cut) {
  struct run *r = g_run;
  int j = (int)cut->landing.cookie - 1;
  const struct op *o = &r->prog[j];
  pause_in_cont(r, j);
  if (r->ph[j] == 0 && o->n1 > 0) {
    r->ph[j] = 1;
    arts_cut_charge(cut, 1u + o->n1);
    expose(r, j, 1, o->n1, o->in1, cut);
    if (!arts_cut_frame_drop(cut)) {
      if (r->sc == S_RECHARGE) {
        set_flag(&r->k1_in_cont);
        wait_flag(&r->k2_done, "recharge k2_done");
        CHECK(atomic_load_explicit(&r->freed, memory_order_acquire) == 1);
      }
      return true;
    }
  }
  complete(r, j);
  return false;
}

static void run_frame(struct run *r, int j,
                      struct arts_edt_queue_entry_s *turn) {
  const struct op *o = &r->prog[j];
  effect(r, j);
  if (o->n0 == 0) {
    complete(r, j);
    return;
  }
  struct arts_cut_s *cut =
      qt_open_cut(&r->q, r->cb, turn, o->obj, ARTS_CUT_PUBLISH);
  cut->landing.cookie = (uint64_t)(j + 1);
  r->ph[j] = 0;
  arts_cut_charge(cut, o->n0);
  expose(r, j, 0, o->n0, o->in0, cut);
  if (arts_cut_frame_drop(cut)) {
    qt_continue(cut, run_cont);
  }
}

static void run_op(struct arts_edt_queue_entry_s *turn, void *args) {
  int j;
  memcpy(&j, args, sizeof j);
  run_frame(g_run, j, turn);
}

static enum arts_edt_queue_class_e class_of(enum cls c) {
  switch (c) {
  case C_SYNC:
    return ARTS_EDT_QUEUE_SYNC_OP;
  case C_RETIRE_E:
    return ARTS_EDT_QUEUE_OWN_RETIRE;
  case C_DATA:
    return ARTS_EDT_QUEUE_DATA_OP;
  case C_RETIRE:
    return ARTS_EDT_QUEUE_RETIRE_OP;
  case C_OBTAIN:
    return ARTS_EDT_QUEUE_OBTAIN_OP;
  }
  return 0;
}

static void *producer_main(void *arg) {
  struct run *r = arg;
  t_role = 0;
  t_rng = r->seed;
  bool at_call_first = false;
  for (int j = 0; j < r->nops; j++) {
    if (r->sc == S_RANDOM && (rand_r(&t_rng) & 3u) == 0u) {
      sched_yield();
    }
    if (r->sc == S_RANKEND && j == 2) {
      wait_flag(&r->at_look, "rankend at_look");
      atomic_store_explicit(&qt_rank_end, 1, memory_order_release);
      set_flag(&r->rank_set);
    }
    bool at_call = (r->sc == S_PUTCLAIM && j == 1)
                       ? at_call_first
                       : arts_edt_queue_at_call(r->q, class_of(r->prog[j].cls),
                                                r->prog[j].obj);
    if (r->sc == S_PUTCLAIM && j == 1) {
      wait_flag(&r->at_put, "putclaim at_put");
    }
    if (at_call) {
      run_frame(r, j, NULL);
    } else {
      qt_append(r->q, r->prog[j].obj, run_op, &j, sizeof j);
    }
    if (r->sc == S_BATON1 && j == 1) {
      /* The claim that found this thread holding was looked behind. */
      CHECK(atomic_load_explicit(&r->eff[1], memory_order_acquire) == 1);
    }
    if (r->sc == S_BATON2 && j == 1) {
      set_flag(&r->put_done);
      wait_eff(r, 1);
    }
    if (r->sc == S_LINK && j == 1) {
      /* The closer ran the operation while this thread was held at its claim.
       */
      CHECK(atomic_load_explicit(&r->eff[1], memory_order_acquire) == 1);
    }
    if (j == 0) {
      if (r->sc == S_PUTCLAIM) {
        /* The first entry is live and no closer runs yet. */
        at_call_first = arts_edt_queue_at_call(r->q, class_of(r->prog[1].cls),
                                               r->prog[1].obj);
        CHECK(!at_call_first);
      }
      set_flag(&r->issued_first);
    }
    if (r->sc == S_PUTCLAIM && j == 1) {
      wait_eff(r, 1);
    }
    if (r->sc == S_RANKEND && j == 1) {
      set_flag(&r->at_put);
    }
  }
  set_flag(&r->issued_all);
  if (r->sc == S_ENDCLAIM) {
    wait_flag(&r->at_put, "endclaim at_put");
  }
  if (r->sc == S_EARLY) {
    wait_flag(&r->answers_done, "early answers_done");
    CHECK(atomic_load_explicit(&r->ncomp, memory_order_acquire) == r->nops);
  }
  bool never_cut = r->q == NULL;
  atomic_store_explicit(&r->end_called, 1, memory_order_release);
  bool fast = qt_end(r->q);
  CHECK(fast == never_cut);
  if (fast) {
    drop(r->cb);
  }
  set_flag(&r->producer_done);
  return NULL;
}

static bool pick(struct run *r, int role, struct pend *out) {
  bool got = false;
  CHECK(pthread_mutex_lock(&r->mu) == 0);
  if (r->npool > 0) {
    int k = -1;
    if (r->sc == S_FINAL || r->sc == S_ORDER || r->sc == S_RECHARGE) {
      for (int i = 0; i < r->npool; i++) {
        int key = r->sc == S_RECHARGE ? r->pool[i].phase : r->pool[i].op;
        if (key == role - 1) {
          k = i;
          break;
        }
      }
    } else {
      k = (int)((unsigned)rand_r(&t_rng) % (unsigned)r->npool);
    }
    if (k >= 0) {
      *out = r->pool[k];
      r->pool[k] = r->pool[--r->npool];
      got = true;
    }
  }
  CHECK(pthread_mutex_unlock(&r->mu) == 0);
  return got;
}

static void *closer_main(void *arg) {
  struct run *r = g_run;
  int role = (int)(intptr_t)arg;
  t_role = role;
  t_rng = r->seed * 7u + (unsigned)role;
  switch (r->sc) {
  case S_BATON1:
  case S_BATON2:
  case S_LINK:
  case S_RANKEND:
    wait_flag(&r->at_put, "closer start");
    break;
  case S_PUTCLAIM:
    /* The first operation's own frame has dropped its unit: a closer's unit
     * before that would leave the frame, not the closer, to run the
     * continuation. */
    wait_flag(&r->issued_first, "putclaim issued_first");
    break;
  case S_ENDCLAIM:
    wait_flag(&r->issued_all, "endclaim issued_all");
    break;
  case S_RECHARGE:
    wait_flag(&r->producer_done, "recharge producer_done");
    if (role == 2) {
      wait_flag(&r->k1_in_cont, "recharge k1_in_cont");
    }
    break;
  case S_FINAL:
    wait_flag(&r->producer_done, "final producer_done");
    if (role == 2) {
      wait_flag(&r->k1_gated, "final k1_gated");
    }
    break;
  case S_EARLY:
    wait_flag(&r->issued_all, "early issued_all");
    break;
  case S_ORDER:
    wait_flag(&r->issued_all, "order issued_all");
    if (role == 2) {
      wait_flag(&r->k1_in_cont, "order k1_in_cont");
    }
    break;
  case S_RANDOM:
    break;
  }
  for (;;) {
    struct pend p;
    if (pick(r, role, &p)) {
      if (qt_unit(p.cut)) {
        qt_continue(p.cut, run_cont);
      }
      (void)atomic_fetch_sub_explicit(&r->owed, 1, memory_order_acq_rel);
      set_flag(&r->answers_done);
      if ((r->sc == S_ORDER || r->sc == S_FINAL || r->sc == S_RECHARGE) &&
          role == 2) {
        set_flag(&r->k2_done);
      }
      continue;
    }
    if (atomic_load_explicit(&r->producer_done, memory_order_acquire) == 1 &&
        atomic_load_explicit(&r->owed, memory_order_acquire) == 0) {
      break;
    }
    sched_yield();
  }
  return NULL;
}

/* `runs_1`: 1 when the producer must run operation 1, 0 when a closer must,
 * -1 when it is not fixed; `freed_on`: 0 when the EDT must be freed on the
 * producer, 1 on a closer, -1 when it is not fixed. */
static void run_once(enum scenario sc, const struct op *prog, int nops,
                     unsigned seed, int runs_1, int freed_on) {
  struct run r;
  memset(&r, 0, sizeof r);
  r.sc = sc;
  r.prog = prog;
  r.nops = nops;
  r.seed = seed;
  r.abandoned = sc == S_RANKEND;
  atomic_store_explicit(&qt_rank_end, 0, memory_order_relaxed);
  r.eff = calloc((size_t)nops, sizeof(_Atomic(int)));
  r.comp = calloc((size_t)nops, sizeof(_Atomic(int)));
  r.eff_role = calloc((size_t)nops, sizeof(_Atomic(int)));
  r.ph = calloc((size_t)nops, sizeof(int));
  r.pool = calloc((size_t)nops * 4u, sizeof *r.pool);
  CHECK(pthread_mutex_init(&r.mu, NULL) == 0);
  r.cb = arts_shared_make(&r, run_deleter);
  (void)arts_shared_copy(r.cb); /* R, the runnable phase's */
  g_run = &r;
  pthread_t pt, ct[2];
  CHECK(pthread_create(&ct[0], NULL, closer_main, (void *)(intptr_t)1) == 0);
  CHECK(pthread_create(&ct[1], NULL, closer_main, (void *)(intptr_t)2) == 0);
  CHECK(pthread_create(&pt, NULL, producer_main, &r) == 0);
  CHECK(pthread_join(pt, NULL) == 0);
  CHECK(pthread_join(ct[0], NULL) == 0);
  CHECK(pthread_join(ct[1], NULL) == 0);
  if (sc == S_RANKEND) {
    /* The rank's end began before operation 1's turn: the queue is abandoned
     * with the baton held, and nothing after the first operation ran. */
    CHECK(atomic_load_explicit(&r.eff[0], memory_order_acquire) == 1);
    CHECK(atomic_load_explicit(&r.comp[0], memory_order_acquire) == 1);
    CHECK(atomic_load_explicit(&r.eff[1], memory_order_acquire) == 0);
    CHECK(atomic_load_explicit(&r.eff[2], memory_order_acquire) == 0);
    uint64_t w = atomic_load_explicit(&r.q->qw, memory_order_acquire);
    CHECK((w & ARTS_EDT_QUEUE_CLAIMS) != 0u);
    CHECK((w & ARTS_EDT_QUEUE_FINAL) == 0u);
    CHECK(atomic_load_explicit(&r.freed, memory_order_acquire) == 0);
    drop(r.cb);
    drop(r.cb);
    CHECK(atomic_load_explicit(&r.freed, memory_order_acquire) == 1);
    atomic_store_explicit(&qt_rank_end, 0, memory_order_relaxed);
  } else {
    for (int j = 0; j < nops; j++) {
      CHECK(atomic_load_explicit(&r.eff[j], memory_order_acquire) == 1);
      CHECK(atomic_load_explicit(&r.comp[j], memory_order_acquire) == 1);
    }
    CHECK(atomic_load_explicit(&r.freed, memory_order_acquire) == 1);
  }
  CHECK(r.npool == 0);
  if (runs_1 == 1) {
    CHECK(atomic_load_explicit(&r.eff_role[1], memory_order_relaxed) == 0);
  } else if (runs_1 == 0) {
    CHECK(atomic_load_explicit(&r.eff_role[1], memory_order_relaxed) != 0);
  }
  if (freed_on == 0) {
    CHECK(atomic_load_explicit(&r.freed_role, memory_order_relaxed) == 0);
  } else if (freed_on == 1) {
    CHECK(atomic_load_explicit(&r.freed_role, memory_order_relaxed) != 0);
  }
  g_run = NULL;
  (void)pthread_mutex_destroy(&r.mu);
  free(r.eff);
  free(r.comp);
  free(r.eff_role);
  free(r.ph);
  free(r.pool);
}

static void random_program(struct op *prog, int *nops, unsigned *rng) {
  static const enum cls cs[] = {C_SYNC, C_DATA, C_DATA, C_RETIRE, C_OBTAIN};
  int n = 3 + (int)(rand_r(rng) % 7u);
  for (int j = 0; j < n; j++) {
    enum cls c = cs[rand_r(rng) % 5u];
    uint32_t n0 = (rand_r(rng) % 5u) < 2u ? 0u : 1u + rand_r(rng) % 3u;
    uint32_t n1 =
        n0 > 0 && (rand_r(rng) % 4u) == 0u ? 1u + rand_r(rng) % 2u : 0u;
    prog[j] = OP(c, c == C_SYNC ? 0 : 1 + rand_r(rng) % 3u, n0, n1,
                 (rand_r(rng) % 5u) == 0u, (rand_r(rng) % 5u) == 0u);
  }
  prog[n++] = OP(C_RETIRE_E, OBJ_E, 0, 0, false, false);
  prog[n++] = OP(C_SYNC, 0, 0, 0, false, false);
  *nops = n;
}

static void scenarios(unsigned seed, const char *only) {
#define D(b, n0, n1) OP(C_DATA, (b), (n0), (n1), false, false)
#define Y OP(C_SYNC, 0, 0, 0, false, false)
#define E OP(C_RETIRE_E, OBJ_E, 0, 0, false, false)
  struct {
    const char *name;
    enum scenario sc;
    int nops;
    int runs_1;
    int freed_on;
    struct op prog[5];
  } t[] = {
      {"baton1", S_BATON1, 3, 1, -1, {D(1, 1, 0), Y, E}},
      {"baton2", S_BATON2, 3, 0, -1, {D(1, 1, 0), Y, E}},
      {"final", S_FINAL, 3, -1, -1, {D(1, 1, 0), D(2, 1, 0), E}},
      {"early", S_EARLY, 3, -1, 0, {D(1, 1, 0), E, Y}},
      {"link", S_LINK, 2, 0, -1, {D(1, 1, 0), E}},
      {"order", S_ORDER, 4, -1, -1, {D(1, 1, 0), D(2, 1, 0), Y, E}},
      {"putclaim", S_PUTCLAIM, 3, 0, -1, {D(1, 1, 0), Y, E}},
      {"endclaim", S_ENDCLAIM, 3, -1, 1, {D(1, 1, 0), Y, E}},
      {"recharge", S_RECHARGE, 2, -1, 1, {D(1, 1, 1), E}},
      {"rankend", S_RANKEND, 3, -1, -1, {D(1, 1, 0), Y, Y}},
  };
#undef D
#undef Y
#undef E
  for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
    if (strcmp(only, "all") == 0 || strcmp(only, t[k].name) == 0) {
      g_scenario_name = t[k].name;
      (void)printf("scenario %s\n", t[k].name);
      (void)fflush(stdout);
      run_once(t[k].sc, t[k].prog, t[k].nops, seed, t[k].runs_1, t[k].freed_on);
    }
  }
}

int main(int argc, char **argv) {
  int rounds = argc > 1 ? atoi(argv[1]) : 200;
  unsigned seed = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 10) : 4242u;
  const char *only = argc > 3 ? argv[3] : "all";
  scenarios(seed, only);
  if (strcmp(only, "all") == 0 || strcmp(only, "random") == 0) {
    g_scenario_name = "random";
    (void)puts("scenario random");
    (void)fflush(stdout);
    unsigned rng = seed;
    for (int i = 0; i < rounds; i++) {
      struct op prog[16];
      int n;
      random_program(prog, &n, &rng);
      run_once(S_RANDOM, prog, n, rand_r(&rng), -1, -1);
    }
  }
  (void)puts("PASS edt_queue_mt");
  return 0;
}
