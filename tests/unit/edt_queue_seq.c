/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_queue_seq — the per-EDT queue on one thread, against a list model.
 *
 * A fixture EDT (a shared control block whose deleter frees the queue) runs a
 * program of operations of every admission class through the queue, in an
 * order of issues and answers the unit picks, and a model of the queue (a
 * plain list with a head, written from the admission and pairs tables alone)
 * runs the same events.  After every event the two logs of effects (an
 * operation's frame took effect) and completions (its last continuation ran)
 * must be equal, and every admission answer must be the model's.  Independent
 * of the model, each effect is checked against the pairs table: an operation
 * takes effect only after every earlier operation it must follow completed.
 */
/* clang-format off */
/* Shapes, by argument (none: every shape, in this order):
 *   q1        the EDT's own retire with a release's cut open
 *   q2        the fast end only when no record ever opened
 *   cec       a data operation behind its block's create
 *   ced       a destroy behind its block's release
 *   pairs     every program of three operations over two blocks, and every
 *             pair whose first operation holds its cut open
 *   park      a run of 10,000 operations behind one cut runs whole on the closer
 *   sweep     a swept queue with an open record and queued operations is freed
 *   rankend   an advance that finds the rank's end begun keeps the baton
 *   rankcut   an advance stopped at the rank's end leaves the operations it
 *             did not run and the records behind them live, a record whose
 *             answer comes after the stop included; the end's sweep drops the
 *             reference of the record still open alone
 *   rankretire  the EDT's own retire runs in an advance that then stops at
 *             the rank's end, leaving the completion live
 *   overlap   random programs of every class, answers out of order and inline
 */
/* clang-format on */
/*
 * The admission each operation asks is the module's own entry
 * (arts_edt_queue_at_call); q1 and rankretire judge the module's answer by
 * the pairs table alone, the other shapes by the model as well.  Where the
 * runtime keeps the rank's balance of live queue entries (the teardown's), it
 * must equal, after every event, the entries the model holds linked and not
 * retired (or, for a shape with no model, the list's entries not retired), and
 * a run that drains leaves it where it found it.  An entry linked sets the
 * thread's byte of the calls around a synchronizing atomic in the cells where a
 * mark can be made, and in no other.
 *
 * Links the runtime library; the queue source is compiled into the unit under
 * names of its own.  A failure ends the program with status 1.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* The rank's end, as this unit says it began; the step hook is the module's
 * default (the schedule-fuzz point, which this unit does not drive). */
static bool qt_rank_end;
#define ARTS_EDT_QUEUE_RANK_END() (qt_rank_end)

#include "arts/edt_queue.h"

/* Overridable so that a mutated copy of the queue source can stand in for it.
 */
#ifndef QT_QUEUE_SRC
#define QT_QUEUE_SRC "../../libs/src/core/edt_queue.c"
#endif
#include QT_QUEUE_SRC

#define MAXOPS 10010

static const char *g_shape = "";

static _Noreturn void fail(const char *what, int line) {
  (void)printf("FAIL edt_queue_seq: %s (shape %s, line %d)\n", what, g_shape,
               line);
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
  uint32_t n0, n1; /* answers of the first phase, of a chained second phase */
  bool in0, in1;   /* the phase's answers arrive inside the frame */
};

#define OBJ_E 100

/* Does op j have to follow the earlier op i (the pairs table)? */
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

/* ---- the model --------------------------------------------------------- */

struct ment {
  int op;
  bool is_cut;
  bool done;
};

struct model {
  const struct op *prog;
  int nops;
  struct ment *ent;
  int n, head;
  int *eff, neff, *comp, ncomp;
  int *rem, *ph, *where;
  bool in_advance;
  bool baton_held;
};

static void m_init(struct model *m, const struct op *prog, int nops) {
  memset(m, 0, sizeof *m);
  m->prog = prog;
  m->nops = nops;
  m->ent = calloc((size_t)nops, sizeof *m->ent);
  m->eff = calloc((size_t)nops, sizeof(int));
  m->comp = calloc((size_t)nops, sizeof(int));
  m->rem = calloc((size_t)nops, sizeof(int));
  m->ph = calloc((size_t)nops, sizeof(int));
  m->where = calloc((size_t)nops, sizeof(int));
}

static void m_free(struct model *m) {
  free(m->ent);
  free(m->eff);
  free(m->comp);
  free(m->rem);
  free(m->ph);
  free(m->where);
}

static bool m_live(const struct model *m) { return m->head < m->n; }

static bool m_names(const struct model *m, arts_guid_t obj) {
  for (int k = m->head; k < m->n; k++) {
    if (m->prog[m->ent[k].op].obj == obj) {
      return true;
    }
  }
  return false;
}

static bool m_admit(const struct model *m, const struct op *o) {
  switch (o->cls) {
  case C_SYNC:
  case C_RETIRE_E:
    return !m_live(m);
  case C_DATA:
  case C_RETIRE:
    return !m_names(m, o->obj);
  case C_OBTAIN:
    return true;
  }
  return false;
}

static void m_advance(struct model *m);

static void m_phase_done(struct model *m, int j) {
  const struct op *o = &m->prog[j];
  if (m->ph[j] == 0 && o->n1 > 0) {
    m->ph[j] = 1;
    m->rem[j] = o->in1 ? 0 : (int)o->n1;
    if (m->rem[j] != 0) {
      return;
    }
  }
  m->comp[m->ncomp++] = j;
  m->ent[m->where[j]].done = true;
}

static void m_frame(struct model *m, int j, bool at_call) {
  const struct op *o = &m->prog[j];
  m->eff[m->neff++] = j;
  if (o->n0 == 0) {
    m->comp[m->ncomp++] = j;
    return;
  }
  if (at_call) {
    m->where[j] = m->n;
    m->ent[m->n++] = (struct ment){.op = j, .is_cut = true, .done = false};
  } else {
    m->where[j] = m->head;
    m->ent[m->head].is_cut = true;
  }
  m->ph[j] = 0;
  m->rem[j] = o->in0 ? 0 : (int)o->n0;
  if (m->rem[j] == 0) {
    m_phase_done(m, j);
  }
}

static void m_advance(struct model *m) {
  if (m->in_advance || m->baton_held) {
    return;
  }
  m->in_advance = true;
  while (m->head < m->n) {
    struct ment *e = &m->ent[m->head];
    if (!e->is_cut) {
      if (qt_rank_end) {
        m->baton_held = true;
        break;
      }
      int j = e->op;
      m_frame(m, j, false);
      if (m->prog[j].n0 == 0) {
        m->head++;
      }
      continue;
    }
    if (!e->done) {
      break;
    }
    m->head++;
  }
  m->in_advance = false;
}

static void m_issue(struct model *m, int j) {
  if (m_admit(m, &m->prog[j])) {
    m_frame(m, j, true);
  } else {
    m->where[j] = m->n;
    m->ent[m->n++] = (struct ment){.op = j, .is_cut = false, .done = false};
  }
  m_advance(m);
}

static void m_deliver(struct model *m, int j) {
  m->rem[j]--;
  if (m->rem[j] == 0) {
    m_phase_done(m, j);
  }
  m_advance(m);
}

/* ---- the fixture EDT ---------------------------------------------------- */

struct pend {
  int op, phase;
};

struct fx {
  arts_shared_ptr_t cb;
  struct arts_edt_queue_s *q;
  const struct op *prog;
  int nops;
  struct arts_cut_s **cut_of;
  int *eff, neff, *comp, ncomp, *eff_actor;
  int *est, *cst, stamp;
  struct pend *pool;
  int npool;
  int *ph;
  int actor; /* 0 the producer, 1 an answer's closer */
  bool end_called, allow_incomplete;
  /* Judged by the pairs table alone: no model, no admission comparison. */
  bool oracle_only;
  int freed;
  /* The retire's frame begins the rank's end once it ran. */
  bool end_at_retire;
  /* The rank's balance of live entries when the fixture was made. */
  uint64_t live_base;
  struct model m;
};

static struct fx *g_fx;

static void fx_deleter(void *p) {
  struct fx *f = p;
  f->freed++;
  CHECK(f->end_called);
  CHECK(f->allow_incomplete || f->ncomp == f->nops);
  if (f->q != NULL) {
    /* A queue has linked an entry, and no call of this unit clears the byte. */
#ifdef ARTS_DB_SYNC_MARKS
    CHECK((qt_unannounced & ARTS_DB_SYNC_UNANNOUNCED) != 0u);
#else
    CHECK((qt_unannounced & ARTS_DB_SYNC_UNANNOUNCED) == 0u);
#endif
  }
  qt_free(f->q);
}

static void fx_init(struct fx *f, const struct op *prog, int nops) {
  memset(f, 0, sizeof *f);
  f->prog = prog;
  f->nops = nops;
  f->cut_of = calloc((size_t)nops, sizeof *f->cut_of);
  f->eff = calloc((size_t)nops, sizeof(int));
  f->eff_actor = calloc((size_t)nops, sizeof(int));
  f->comp = calloc((size_t)nops, sizeof(int));
  f->est = calloc((size_t)nops, sizeof(int));
  f->cst = calloc((size_t)nops, sizeof(int));
  f->pool = calloc((size_t)nops * 4u, sizeof *f->pool);
  f->ph = calloc((size_t)nops, sizeof(int));
  f->cb = arts_shared_make(f, fx_deleter);
  (void)arts_shared_copy(f->cb); /* R, the runnable phase's */
  m_init(&f->m, prog, nops);
#ifdef ARTS_DEBUG_TEARDOWN
  f->live_base = qt_entries_live();
#endif
  g_fx = f;
}

static void fx_free(struct fx *f) {
  m_free(&f->m);
  free(f->cut_of);
  free(f->eff);
  free(f->eff_actor);
  free(f->comp);
  free(f->est);
  free(f->cst);
  free(f->pool);
  free(f->ph);
}

static void drop(arts_shared_ptr_t p) { arts_shared_release(&p); }

static int op_of_cut(struct fx *f, struct arts_cut_s *c) {
  for (int j = 0; j < f->nops; j++) {
    if (f->cut_of[j] == c) {
      return j;
    }
  }
  CHECK(!"a continuation of an unknown record");
  return -1;
}

static void pool_push(struct fx *f, int op, int phase) {
  f->pool[f->npool++] = (struct pend){op, phase};
}

static bool fx_cont(struct arts_cut_s *cut) {
  struct fx *f = g_fx;
  int j = op_of_cut(f, cut);
  const struct op *o = &f->prog[j];
  if (f->ph[j] == 0 && o->n1 > 0) {
    f->ph[j] = 1;
    arts_cut_charge(cut, 1u + o->n1);
    for (uint32_t k = 0; k < o->n1; k++) {
      if (o->in1) {
        CHECK(!qt_unit(cut));
      } else {
        pool_push(f, j, 1);
      }
    }
    if (!arts_cut_frame_drop(cut)) {
      return true;
    }
  }
  f->cst[j] = ++f->stamp;
  f->comp[f->ncomp++] = j;
  return false;
}

static void fx_frame(struct fx *f, int j, struct arts_edt_queue_entry_s *turn) {
  const struct op *o = &f->prog[j];
  f->eff_actor[f->neff] = f->actor;
  f->est[j] = ++f->stamp;
  f->eff[f->neff++] = j;
  if (o->cls == C_RETIRE_E) {
    drop(f->cb);
    if (f->end_at_retire) {
      qt_rank_end = true;
    }
  }
  if (o->n0 == 0) {
    f->cst[j] = ++f->stamp;
    f->comp[f->ncomp++] = j;
    return;
  }
  struct arts_cut_s *cut =
      qt_open_cut(&f->q, f->cb, turn, o->obj, ARTS_CUT_PUBLISH);
  f->cut_of[j] = cut;
  f->ph[j] = 0;
  arts_cut_charge(cut, o->n0);
  for (uint32_t k = 0; k < o->n0; k++) {
    if (o->in0) {
      CHECK(!qt_unit(cut));
    } else {
      pool_push(f, j, 0);
    }
  }
  if (arts_cut_frame_drop(cut)) {
    qt_continue(cut, fx_cont);
  }
}

static void fx_run(struct arts_edt_queue_entry_s *turn, void *args) {
  int j;
  CHECK(turn->u.op.size == sizeof j);
  memcpy(&j, args, sizeof j);
  fx_frame(g_fx, j, turn);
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

/* The entries of the fixture's list not retired, read from the list itself. */
static uint64_t list_live(const struct fx *f) {
  uint64_t n = 0;
  if (f->q == NULL) {
    return 0;
  }
  for (struct arts_edt_queue_entry_s *e =
           atomic_load_explicit(&f->q->first, memory_order_relaxed);
       e != NULL; e = atomic_load_explicit(&e->next, memory_order_relaxed)) {
    n += atomic_load_explicit(&e->stage, memory_order_relaxed) !=
         ARTS_EDT_QUEUE_RETIRED;
  }
  return n;
}

/* The rank's balance moved, since the fixture was made, by exactly `want`. */
static void check_live(const struct fx *f, uint64_t want, int line) {
#ifdef ARTS_DEBUG_TEARDOWN
  if (qt_entries_live() - f->live_base != want) {
    (void)printf("balance %llu, want %llu\n",
                 (unsigned long long)(qt_entries_live() - f->live_base),
                 (unsigned long long)want);
    fail("the balance is not the entries linked and not retired", line);
  }
#else
  (void)f;
  (void)want;
  (void)line;
#endif
}

static void compare(struct fx *f) {
  check_live(f, (uint64_t)(f->m.n - f->m.head), __LINE__);
  CHECK(f->neff == f->m.neff && f->ncomp == f->m.ncomp);
  for (int k = 0; k < f->neff; k++) {
    CHECK(f->eff[k] == f->m.eff[k]);
  }
  for (int k = 0; k < f->ncomp; k++) {
    CHECK(f->comp[k] == f->m.comp[k]);
  }
  CHECK(f->npool >= 0);
}

static void fx_issue(struct fx *f, int j) {
  const struct op *o = &f->prog[j];
  bool got = arts_edt_queue_at_call(f->q, class_of(o->cls), o->obj);
  if (!f->oracle_only) {
    CHECK(got == m_admit(&f->m, o));
  }
  f->actor = 0;
  if (got) {
    fx_frame(f, j, NULL);
  } else {
    qt_append(f->q, o->obj, fx_run, &j, sizeof j);
  }
  if (!f->oracle_only) {
    m_issue(&f->m, j);
    compare(f);
  } else {
    /* A freed EDT took its queue with it, every entry retired. */
    check_live(f, f->freed != 0 ? 0u : list_live(f), __LINE__);
  }
}

static void fx_deliver(struct fx *f, int k) {
  struct pend p = f->pool[k];
  f->pool[k] = f->pool[--f->npool];
  f->actor = 1;
  if (!f->oracle_only) {
    m_deliver(&f->m, p.op);
  }
  if (qt_unit(f->cut_of[p.op])) {
    qt_continue(f->cut_of[p.op], fx_cont);
  }
  f->actor = 0;
  if (!f->oracle_only) {
    compare(f);
  } else {
    /* A freed EDT took its queue with it, every entry retired. */
    check_live(f, f->freed != 0 ? 0u : list_live(f), __LINE__);
  }
}

static void fx_end(struct fx *f) {
  f->end_called = true;
  bool never_cut = f->q == NULL;
  bool fast = qt_end(f->q);
  CHECK(fast == never_cut);
  if (fast) {
    drop(f->cb);
  }
}

static void pairs_oracle(const struct fx *f) {
  CHECK(f->neff == f->nops && f->ncomp == f->nops);
  for (int j = 0; j < f->nops; j++) {
    CHECK(f->est[j] != 0 && f->cst[j] != 0);
    CHECK(f->est[j] <= f->cst[j]);
    for (int i = 0; i < j; i++) {
      if (must_follow(&f->prog[i], &f->prog[j])) {
        CHECK(f->cst[i] < f->est[j]);
      }
    }
  }
}

/* One run of `prog`: issues and answers in the order `rng` picks (answers
 * interleaved with issues when `interleave`), the end, then the remaining
 * answers in `order` (0 oldest first, 1 newest first, 2 random).  Returns the
 * fixture's stamps through `out` when given. */
static void run_program(const struct op *prog, int nops, unsigned *rng,
                        bool interleave, int order, struct fx *out) {
  struct fx f;
  fx_init(&f, prog, nops);
  int next = 0;
  while (next < nops) {
    if (interleave && f.npool > 0 && (rand_r(rng) % 3u) == 0u) {
      fx_deliver(&f, (int)(rand_r(rng) % (unsigned)f.npool));
    } else {
      fx_issue(&f, next++);
    }
  }
  fx_end(&f);
  while (f.npool > 0) {
    int k = order == 0   ? 0
            : order == 1 ? f.npool - 1
                         : (int)(rand_r(rng) % (unsigned)f.npool);
    fx_deliver(&f, k);
  }
  bool has_retire_e = false;
  for (int j = 0; j < nops; j++) {
    has_retire_e = has_retire_e || prog[j].cls == C_RETIRE_E;
  }
  pairs_oracle(&f);
  /* Drained: every entry linked was retired. */
  check_live(&f, 0u, __LINE__);
  if (!has_retire_e) {
    CHECK(f.freed == 0);
    drop(f.cb);
  }
  CHECK(f.freed == 1);
  if (out != NULL) {
    *out = f;
    return;
  }
  fx_free(&f);
}

#define OP(c, o, n0, n1, i0, i1)                                               \
  ((struct op){(c), (arts_guid_t)(o), (n0), (n1), (i0), (i1)})

static void shape_overlap(int rounds, unsigned seed) {
  unsigned rng = seed;
  for (int r = 0; r < rounds; r++) {
    struct op prog[16];
    int n = 3 + (int)(rand_r(&rng) % 8u);
    for (int j = 0; j < n; j++) {
      static const enum cls cs[] = {C_SYNC, C_DATA, C_DATA, C_RETIRE, C_OBTAIN};
      enum cls c = cs[rand_r(&rng) % 5u];
      uint32_t n0 = (rand_r(&rng) % 5u) < 2u ? 0u : 1u + rand_r(&rng) % 3u;
      uint32_t n1 =
          n0 > 0 && (rand_r(&rng) % 4u) == 0u ? 1u + rand_r(&rng) % 2u : 0u;
      prog[j] = OP(c, c == C_SYNC ? 0 : 1 + rand_r(&rng) % 3u, n0, n1,
                   (rand_r(&rng) % 5u) == 0u, (rand_r(&rng) % 5u) == 0u);
    }
    if ((rand_r(&rng) % 10u) < 7u) {
      prog[n++] = OP(C_RETIRE_E, OBJ_E, 0, 0, false, false);
      prog[n++] = OP(C_SYNC, 0, 0, 0, false, false);
    }
    run_program(prog, n, &rng, (rand_r(&rng) & 1u) != 0u,
                (int)(rand_r(&rng) % 3u), NULL);
  }
}

static const struct op k_alpha[] = {
    {C_SYNC, 0, 0, 0, false, false},   {C_SYNC, 0, 1, 0, false, false},
    {C_DATA, 1, 0, 0, false, false},   {C_DATA, 1, 1, 0, false, false},
    {C_DATA, 2, 0, 0, false, false},   {C_DATA, 2, 1, 0, false, false},
    {C_RETIRE, 1, 0, 0, false, false}, {C_RETIRE, 1, 1, 0, false, false},
    {C_RETIRE, 2, 0, 0, false, false}, {C_RETIRE, 2, 1, 0, false, false},
    {C_OBTAIN, 1, 0, 0, false, false}, {C_OBTAIN, 1, 1, 0, false, false},
};
#define NALPHA ((int)(sizeof k_alpha / sizeof k_alpha[0]))

static void shape_pairs(void) {
  unsigned rng = 1u;
  /* Every program of three operations over the alphabet. */
  for (int a = 0; a < NALPHA; a++) {
    for (int b = 0; b < NALPHA; b++) {
      for (int c = 0; c < NALPHA; c++) {
        struct op prog[3] = {k_alpha[a], k_alpha[b], k_alpha[c]};
        for (int order = 0; order < 2; order++) {
          run_program(prog, 3, &rng, false, order, NULL);
        }
        run_program(prog, 3, &rng, true, 2, NULL);
      }
    }
  }
  /* Two operations, the first holding its cut open across the second's call:
   * the second runs at the call exactly when the table says. */
  for (int a = 0; a < NALPHA; a++) {
    if (k_alpha[a].n0 == 0) {
      continue;
    }
    for (int b = 0; b <= NALPHA; b++) {
      struct op prog[2] = {
          k_alpha[a],
          b < NALPHA ? k_alpha[b] : OP(C_RETIRE_E, OBJ_E, 0, 0, false, false)};
      struct fx f;
      fx_init(&f, prog, 2);
      fx_issue(&f, 0);
      CHECK(f.neff == 1 && f.ncomp == 0);
      fx_issue(&f, 1);
      const struct op *x = &prog[0];
      const struct op *y = &prog[1];
      bool at_call =
          y->cls == C_OBTAIN ||
          ((y->cls == C_DATA || y->cls == C_RETIRE) && y->obj != x->obj);
      CHECK((f.neff == 2) == at_call);
      fx_end(&f);
      while (f.npool > 0) {
        fx_deliver(&f, 0);
      }
      pairs_oracle(&f);
      if (y->cls != C_RETIRE_E) {
        drop(f.cb);
      }
      CHECK(f.freed == 1);
      fx_free(&f);
    }
  }
}

static void shape_cec(void) {
  struct op prog[3] = {OP(C_OBTAIN, 3, 1, 0, false, false),
                       OP(C_DATA, 3, 0, 0, false, false),
                       OP(C_DATA, 4, 0, 0, false, false)};
  unsigned rng = 7u;
  struct fx f;
  run_program(prog, 3, &rng, false, 0, &f);
  CHECK(f.est[1] > f.cst[0]);
  CHECK(f.est[2] < f.cst[0]);
  fx_free(&f);
}

static void shape_ced(void) {
  struct op prog[3] = {OP(C_DATA, 2, 1, 0, false, false),
                       OP(C_RETIRE, 2, 0, 0, false, false),
                       OP(C_RETIRE, 3, 0, 0, false, false)};
  unsigned rng = 7u;
  struct fx f;
  run_program(prog, 3, &rng, false, 0, &f);
  CHECK(f.est[1] > f.cst[0]);
  CHECK(f.est[2] < f.cst[0]);
  fx_free(&f);
}

static void shape_q1(void) {
  for (int variant = 0; variant < 2; variant++) {
    struct op prog[4] = {OP(C_DATA, 1, 1, variant, false, false),
                         OP(C_DATA, 2, 0, 0, false, false),
                         OP(C_RETIRE_E, OBJ_E, 0, 0, false, false),
                         OP(C_SYNC, 0, 0, 0, false, false)};
    struct fx f;
    fx_init(&f, prog, 4);
    f.oracle_only = true;
    for (int j = 0; j < 3; j++) {
      fx_issue(&f, j);
    }
    CHECK(f.freed == 0);
    fx_issue(&f, 3);
    fx_end(&f);
    while (f.npool > 0) {
      CHECK(f.freed == 0);
      fx_deliver(&f, 0);
    }
    pairs_oracle(&f);
    CHECK(f.est[2] > f.cst[0]);
    CHECK(f.freed == 1);
    fx_free(&f);
  }
}

static void shape_q2(void) {
  /* No record ever opened: the fast end. */
  {
    struct op prog[2] = {OP(C_SYNC, 0, 0, 0, false, false),
                         OP(C_DATA, 1, 0, 0, false, false)};
    struct fx f;
    fx_init(&f, prog, 2);
    fx_issue(&f, 0);
    fx_issue(&f, 1);
    CHECK(f.q == NULL);
    fx_end(&f);
    CHECK(f.freed == 0);
    drop(f.cb);
    CHECK(f.freed == 1);
    fx_free(&f);
  }
  /* A record opened and closed, every entry retired: not the fast end; the
   * FINAL put-down drops the runnable phase's reference. */
  for (int inl = 0; inl < 2; inl++) {
    struct op prog[1] = {OP(C_DATA, 1, 1, 0, inl != 0, false)};
    struct fx f;
    fx_init(&f, prog, 1);
    fx_issue(&f, 0);
    if (inl == 0) {
      fx_deliver(&f, 0);
    }
    CHECK(f.q != NULL && qt_admits(f.q, ARTS_EDT_QUEUE_SYNC_OP, 0));
    f.end_called = true;
    CHECK(!qt_end(f.q));
    CHECK(atomic_load_explicit(&f.q->qw, memory_order_relaxed) ==
          ARTS_EDT_QUEUE_FINAL + ARTS_EDT_QUEUE_END);
    CHECK(f.freed == 0);
    drop(f.cb);
    CHECK(f.freed == 1);
    fx_free(&f);
  }
}

static void shape_park(void) {
  enum { N = 10000 };
  struct op *prog = calloc(N + 2, sizeof *prog);
  prog[0] = OP(C_DATA, 1, 1, 0, false, false);
  for (int j = 1; j <= N; j++) {
    prog[j] = OP(C_SYNC, 0, 0, 0, false, false);
  }
  prog[N + 1] = OP(C_RETIRE_E, OBJ_E, 0, 0, false, false);
  struct fx f;
  fx_init(&f, prog, N + 2);
  for (int j = 0; j < N + 2; j++) {
    fx_issue(&f, j);
  }
  CHECK(f.neff == 1);
  fx_end(&f);
  CHECK(f.neff == 1);
  fx_deliver(&f, 0);
  CHECK(f.neff == N + 2 && f.ncomp == N + 2);
  for (int j = 1; j < N + 2; j++) {
    CHECK(f.eff[j] == j && f.eff_actor[j] == 1);
  }
  pairs_oracle(&f);
  CHECK(f.freed == 1);
  fx_free(&f);
  free(prog);
}

static void shape_sweep(void) {
  struct op prog[8];
  prog[0] = OP(C_DATA, 1, 1, 0, false, false);
  for (int j = 1; j < 8; j++) {
    prog[j] = OP(C_SYNC, 0, 0, 0, false, false);
  }
  struct fx f;
  fx_init(&f, prog, 8);
  f.allow_incomplete = true;
  for (int j = 0; j < 8; j++) {
    fx_issue(&f, j);
  }
  fx_end(&f);
  CHECK(f.neff == 1 && f.npool == 1);
  CHECK(f.q->chunks != NULL);
  qt_sweep(f.q);
  CHECK(f.freed == 0);
  /* The run's end releases the install's and the runnable phase's counts. */
  drop(f.cb);
  CHECK(f.freed == 0);
  drop(f.cb);
  CHECK(f.freed == 1);
  fx_free(&f);
}

static void shape_rankend(void) {
  struct op prog[5] = {
      OP(C_DATA, 1, 1, 0, false, false), OP(C_SYNC, 0, 0, 0, false, false),
      OP(C_SYNC, 0, 0, 0, false, false), OP(C_DATA, 1, 0, 0, false, false),
      OP(C_SYNC, 0, 0, 0, false, false)};
  struct fx f;
  fx_init(&f, prog, 5);
  f.allow_incomplete = true;
  for (int j = 0; j < 3; j++) {
    fx_issue(&f, j);
  }
  qt_rank_end = true;
  fx_deliver(&f, 0);
  CHECK(f.neff == 1 && f.ncomp == 1);
  /* The two operations the advance did not run. */
  check_live(&f, 2u, __LINE__);
  uint64_t w = atomic_load_explicit(&f.q->qw, memory_order_relaxed);
  CHECK((w & ARTS_EDT_QUEUE_CLAIMS) != 0u && (w & ARTS_EDT_QUEUE_FINAL) == 0u);
  fx_issue(&f, 3);
  fx_issue(&f, 4);
  fx_end(&f);
  check_live(&f, 3u, __LINE__);
  /* Only the data operation on block 1 ran, at its call: op 0's cut on that
   * block is retired and no queued operation names it. */
  CHECK(f.neff == 2 && f.eff[1] == 3);
  w = atomic_load_explicit(&f.q->qw, memory_order_relaxed);
  CHECK((w & ARTS_EDT_QUEUE_CLAIMS) != 0u && (w & ARTS_EDT_QUEUE_FINAL) == 0u);
  qt_rank_end = false;
  drop(f.cb);
  drop(f.cb);
  CHECK(f.freed == 1);
  fx_free(&f);
}

/* The pool slot of the answer the operation still owes. */
static int pool_index_of(const struct fx *f, int op) {
  for (int k = 0; k < f->npool; k++) {
    if (f->pool[k].op == op) {
      return k;
    }
  }
  CHECK(!"no answer of that operation is owed");
  return -1;
}

/* An advance that stops at the rank's end leaves live exactly the operations
 * it did not run and the records behind them: two opened at the call behind
 * a parked operation, one whose answer, coming after the stop, closes it
 * without retiring it, since no holder runs again, and one still open.  The
 * end's sweep drops the EDT reference of the open record alone: the closed
 * one's continuation dropped its own. */
static void shape_rankcut(void) {
  struct op prog[5] = {
      OP(C_DATA, 1, 1, 0, false, false), OP(C_SYNC, 0, 0, 0, false, false),
      OP(C_DATA, 2, 1, 0, false, false), OP(C_DATA, 3, 1, 0, false, false),
      OP(C_SYNC, 0, 0, 0, false, false)};
  struct fx f;
  fx_init(&f, prog, 5);
  f.allow_incomplete = true;
  for (int j = 0; j < 5; j++) {
    fx_issue(&f, j);
  }
  /* Blocks 2's and 3's releases ran at their call and appended their records
   * behind the parked operation. */
  CHECK(f.neff == 3 && f.eff[1] == 2 && f.eff[2] == 3);
  check_live(&f, 5u, __LINE__);
  qt_rank_end = true;
  fx_deliver(&f, pool_index_of(&f, 0));
  CHECK(f.neff == 3 && f.ncomp == 1);
  check_live(&f, 4u, __LINE__);
  fx_deliver(&f, pool_index_of(&f, 2));
  CHECK(f.ncomp == 2 && f.neff == 3);
  check_live(&f, 4u, __LINE__);
  fx_end(&f);
  check_live(&f, 4u, __LINE__);
  /* The EDT's counts: the install's, the runnable phase's and the open
   * record's; the sweep drops the last, and the run's end the other two. */
  qt_sweep(f.q);
  CHECK(f.freed == 0);
  qt_rank_end = false;
  drop(f.cb);
  CHECK(f.freed == 0);
  drop(f.cb);
  CHECK(f.freed == 1);
  fx_free(&f);
}

/* The EDT's own retire runs in an advance that then stops at the rank's end:
 * the EDT is installed nowhere, and its completion, never run, stays live in
 * the queue. */
static void shape_rankretire(void) {
  struct op prog[4] = {OP(C_DATA, 1, 1, 0, false, false),
                       OP(C_SYNC, 0, 0, 0, false, false),
                       OP(C_RETIRE_E, OBJ_E, 0, 0, false, false),
                       OP(C_SYNC, 0, 0, 0, false, false)};
  struct fx f;
  fx_init(&f, prog, 4);
  f.oracle_only = true;
  f.allow_incomplete = true;
  f.end_at_retire = true;
  for (int j = 0; j < 4; j++) {
    fx_issue(&f, j);
  }
  CHECK(f.neff == 1);
  check_live(&f, 4u, __LINE__);
  fx_deliver(&f, 0);
  CHECK(qt_rank_end);
  CHECK(f.neff == 3 && f.eff[1] == 1 && f.eff[2] == 2);
  CHECK(list_live(&f) == 1u);
  check_live(&f, 1u, __LINE__);
  CHECK(f.freed == 0);
  fx_end(&f);
  check_live(&f, 1u, __LINE__);
  CHECK(f.freed == 0);
  qt_rank_end = false;
  /* The runnable phase's count, which no FINAL put-down drops. */
  drop(f.cb);
  CHECK(f.freed == 1);
  fx_free(&f);
}

int main(int argc, char **argv) {
  const char *shape = argc > 1 ? argv[1] : "all";
  int rounds = argc > 2 ? atoi(argv[2]) : 3000;
  unsigned seed = argc > 3 ? (unsigned)strtoul(argv[3], NULL, 10) : 12345u;
  bool all = strcmp(shape, "all") == 0;
  struct {
    const char *name;
    void (*fn)(void);
  } shapes[] = {{"q1", shape_q1},           {"q2", shape_q2},
                {"cec", shape_cec},         {"ced", shape_ced},
                {"pairs", shape_pairs},     {"park", shape_park},
                {"sweep", shape_sweep},     {"rankend", shape_rankend},
                {"rankcut", shape_rankcut}, {"rankretire", shape_rankretire}};
  bool ran = false;
  for (size_t k = 0; k < sizeof shapes / sizeof shapes[0]; k++) {
    if (all || strcmp(shape, shapes[k].name) == 0) {
      g_shape = shapes[k].name;
      (void)printf("shape %s\n", g_shape);
      (void)fflush(stdout);
      shapes[k].fn();
      ran = true;
    }
  }
  if (all || strcmp(shape, "overlap") == 0) {
    g_shape = "overlap";
    (void)puts("shape overlap");
    (void)fflush(stdout);
    shape_overlap(rounds, seed);
    ran = true;
  }
  if (!ran) {
    (void)printf("FAIL edt_queue_seq: unknown shape %s\n", shape);
    return 1;
  }
  (void)puts("PASS edt_queue_seq");
  return 0;
}
