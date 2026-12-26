/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_named_worker_paths — an EDT whose hint names a worker, where only the
 * runtime's own words tell what happened.
 *
 * Usage: edt_named_worker_paths <mode>
 *   first   a worker out of range, for an EDT of this rank: the run ends
 *           before the creation has minted a GUID, joined the group or counted
 *           itself.  Read at the rank's end, which begins on the creating
 *           thread.
 *   flags   the two flags of a hint, each alone and both together: the worker
 *           and the depth are each as its own flag says.
 *   helper  a delivery offered by a worker that is held is made by a third one:
 *           the EDT it readies is on the queue of the worker it named, held
 *           too, and runs there.
 *   taken   the calling worker makes such a delivery in place of a steal: it
 *           gets the EDT, which named it, before those of its own deque.
 *   dispatch  a creation from another rank is held in the message's dispatch
 *           until every worker is about to name the same worker; then that
 *           thread and all of them push at once.
 */

#include "arts.h"

#include "../counter_rows.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/event.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/runtime.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/utils/malloc.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define WAIT_NS (20ull * 1000000000ull)

/* gas/guid.c: the calling thread's counter of the kind's keys for a home. */
uint64_t *arts_guid_generator_get_key(unsigned int rank, unsigned int type);

static const char *g_mode = "?";
static _Atomic(unsigned int) g_failures;

static void fail(const char *what, uint64_t a, uint64_t b) {
  arts_printf("FAIL: edt_named_worker_paths %s: %s (%llu, %llu)\n", g_mode,
              what, (unsigned long long)a, (unsigned long long)b);
  atomic_fetch_add_explicit(&g_failures, 1u, memory_order_relaxed);
}

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((uint64_t)ts.tv_sec * 1000000000ull) + (uint64_t)ts.tv_nsec;
}

static bool wait_count(const _Atomic(unsigned int) *word, unsigned int least,
                       const char *what) {
  const uint64_t deadline = now_ns() + WAIT_NS;
  while (atomic_load_explicit(word, memory_order_acquire) < least) {
    if (now_ns() > deadline) {
      fail(what, atomic_load_explicit(word, memory_order_relaxed), least);
      return false;
    }
  }
  return true;
}

static void pass_and_end(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (atomic_load_explicit(&g_failures, memory_order_relaxed) == 0u) {
    arts_printf("PASS: edt_named_worker_paths %s\n", g_mode);
  }
  arts_shutdown();
}

/* A latch of `count` whose fire ends the run. */
static arts_guid_t end_after(unsigned int count) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH((int32_t)count);
  const arts_guid_t done = arts_event_create(&eh);
  const arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  const arts_guid_t end = arts_edt_create(pass_and_end, 0, NULL, 1, NULL, &h);
  arts_add_dependence(done, end, 0, DB_MODE_SCALAR);
  return done;
}

static arts_edt_hint_t named(unsigned int worker, arts_guid_t completion) {
  return (arts_edt_hint_t){.rank = ARTS_HINT_CURRENT_RANK,
                           .completion_event = completion,
                           .flags = ARTS_EDT_FLAG_WORKER,
                           .worker = worker};
}

static void judge_worker(uint64_t worker) {
  if (arts_get_current_worker() != worker) {
    fail("an EDT ran on another worker than it named (named, ran on)", worker,
         arts_get_current_worker());
  }
}

/* paramv: the worker */
static void placed(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_worker(paramv[0]);
}

/* ---- first ----------------------------------------------------------------
 */

/* What a creation changes before its EDT can be seen. */
struct made {
  uint64_t next_key;
  uint64_t group;
  uint64_t created;
  uint64_t created_here;
  uint64_t same_depth;
};
static bool g_armed; /* the creating thread's own, as are the two below */
static struct made g_before;
static arts_guid_t g_group;

static struct made made_now(void) {
  struct made m;
  m.next_key = *arts_guid_generator_get_key(arts_global_rank_id, ARTS_GUID_EDT);
  arts_shared_ptr_t h = arts_route_table_lookup_event(g_group);
  struct arts_event_s *e = (struct arts_event_s *)arts_shared_get(h);
  m.group = atomic_load_explicit(&e->simple.state, memory_order_relaxed);
  arts_shared_release(&h);
  m.created = arts_test_counter_sum(NUM_EDT_CREATE);
  m.created_here = arts_test_counter_sum(NUM_EDT_CREATE_LOCAL);
  m.same_depth = arts_test_counter_sum(NUM_EDT_CREATE_SAME_DEPTH);
  return m;
}

int arts_app_exit_status(void) {
  if (g_armed) {
    g_armed = false;
    const struct made m = made_now();
    if (m.next_key != g_before.next_key) {
      fail("a GUID was minted", g_before.next_key, m.next_key);
    }
    if (m.group != g_before.group) {
      fail("the group was joined", g_before.group, m.group);
    }
    if (m.created != g_before.created ||
        m.created_here != g_before.created_here ||
        m.same_depth != g_before.same_depth) {
      fail("the creation was counted", g_before.created, m.created);
    }
    if (atomic_load_explicit(&g_failures, memory_order_relaxed) == 0u) {
      arts_printf("PASS: edt_named_worker_paths first\n");
    }
  }
  return atomic_load_explicit(&g_failures, memory_order_relaxed) != 0u ? 1 : 0;
}

static void run_first(void) {
  const arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  g_group = arts_event_create(&eh);
  const uint64_t p = 0;
  arts_edt_hint_t h = named(arts_get_workers_per_rank(), NULL_GUID);
  h.rank = ARTS_HINT_ANY_RANK;
  h.group = g_group;
  h.flags |= ARTS_EDT_FLAG_SAME_DEPTH;
  g_before = made_now();
  g_armed = true;
  (void)arts_edt_create(placed, 1, &p, 0, NULL, &h);
  g_armed = false;
  fail("a create that names a worker out of range returned", 0, 0);
  arts_shutdown();
}

/* ---- flags ----------------------------------------------------------------
 */

/* paramv: its depth, its worker or UINT32_MAX */
static void flagged(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (arts_current_edt->depth != paramv[0]) {
    fail("an EDT has another depth (wanted, has)", paramv[0],
         arts_current_edt->depth);
  }
  if (paramv[1] != UINT32_MAX) {
    judge_worker(paramv[1]);
  }
}

/* paramv: the end's latch.  Of depth 1, so that no flag gives 0 by default. */
static void flag_creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int workers = arts_get_workers_per_rank();
  for (unsigned int i = 0; i < 4u * workers; i++) {
    arts_edt_hint_t h = named(i / 4u, (arts_guid_t)paramv[0]);
    h.flags = i % 4u;
    const uint64_t p[2] = {
        arts_current_edt->depth +
            ((h.flags & ARTS_EDT_FLAG_SAME_DEPTH) != 0u ? 0u : 1u),
        (h.flags & ARTS_EDT_FLAG_WORKER) != 0u ? h.worker : UINT32_MAX};
    (void)arts_edt_create(flagged, 2, p, 0, NULL, &h);
  }
}

/* ---- helper and taken -----------------------------------------------------
 */

static _Atomic(unsigned int) g_held;
static _Atomic(unsigned int) g_let_go;
static _Atomic(unsigned int) g_ran;
static unsigned int g_thread_of[2]; /* published by g_held */

/* paramv: its worker, its place in g_thread_of */
static void held(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_worker(paramv[0]);
  g_thread_of[paramv[1]] = arts_thread_info.thread_id;
  atomic_fetch_add_explicit(&g_held, 1u, memory_order_acq_rel);
  (void)wait_count(&g_let_go, 1u, "a held worker was never let go");
}

/* paramv: the worker */
static void delivered(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  judge_worker(paramv[0]);
  atomic_fetch_add_explicit(&g_ran, 1u, memory_order_relaxed);
}

static void not_named(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

/* A delivery to `edt`'s slot 0 on a thread's offer, as a fire in progress
 * there leaves it. */
static void offer(unsigned int thread, arts_guid_t edt) {
  struct arts_event_dep_s *d =
      (struct arts_event_dep_s *)arts_malloc(sizeof(*d));
  d->data = NULL_GUID;
  d->target = edt;
  d->slot = 0u;
  d->mode = DB_MODE_SCALAR;
  arts_gated_mpsc_push(&arts_node_info.offer[thread], &d->link);
  atomic_fetch_add_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
}

static void offer_done(void) {
  atomic_fetch_sub_explicit(&arts_node_info.fanout_active, 1u,
                            memory_order_relaxed);
}

static void hold(unsigned int worker, unsigned int place, arts_guid_t done) {
  const uint64_t p[2] = {worker, place};
  const arts_edt_hint_t h = named(worker, done);
  (void)arts_edt_create(held, 2, p, 0, NULL, &h);
}

/* On worker 0.  paramv: the end's latch. */
static void helper(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_guid_t done = (arts_guid_t)paramv[0];
  hold(1u, 0u, done);
  hold(2u, 1u, done);
  if (wait_count(&g_held, 2u, "the two workers were not held")) {
    const uint64_t p = 1u;
    const arts_edt_hint_t h = named(1u, done);
    const arts_guid_t e = arts_edt_create(delivered, 1, &p, 1, NULL, &h);
    offer(g_thread_of[1], e);
    arts_mpsc_t *q = &arts_node_info.worker_queue[1].q;
    const uint64_t deadline = now_ns() + WAIT_NS;
    while (atomic_load_explicit(&q->head, memory_order_acquire) == &q->stub) {
      if (now_ns() > deadline) {
        fail("a helper's delivery left its worker's queue empty", 0, 0);
        break;
      }
    }
    offer_done();
    if (atomic_load_explicit(&g_ran, memory_order_relaxed) != 0u) {
      fail("the EDT ran while its worker was held", 0, 0);
    }
  }
  atomic_store_explicit(&g_let_go, 1u, memory_order_release);
}

/* On worker 0 of two.  paramv: the end's latch. */
static void taken(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_guid_t done = (arts_guid_t)paramv[0];
  hold(1u, 0u, done);
  if (wait_count(&g_held, 1u, "the other worker was not held")) {
    const uint64_t p = 0u;
    arts_edt_hint_t h = named(0u, done);
    const arts_guid_t e = arts_edt_create(delivered, 1, &p, 1, NULL, &h);
    h.flags = ARTS_EDT_FLAG_NONE;
    (void)arts_edt_create(not_named, 0, NULL, 0, NULL, &h);
    offer(g_thread_of[0], e);
    struct arts_edt_s *got = arts_runtime_steal_from_worker();
    offer_done();
    if (got == NULL || got->guid != e) {
      fail("the delivery gave its worker another EDT, or none", (uint64_t)e,
           got != NULL ? (uint64_t)got->guid : 0u);
    }
    if (got != NULL) {
      /* Taken and not run: back where its worker looks. */
      arts_mpsc_push(&arts_node_info.worker_queue[0].q, &got->worker_link);
    }
  }
  atomic_store_explicit(&g_let_go, 1u, memory_order_release);
}

/* ---- dispatch -------------------------------------------------------------
 */

#define PUSHES 200u

#ifdef ARTS_DEBUG_INJECTION
static _Atomic(unsigned int) g_at_gate;
static _Atomic(unsigned int) g_go;

static void installed_hook(struct arts_edt_s *edt) {
  if (edt->func_ptr != placed || arts_global_rank_id != 0u ||
      arts_thread_info.role != ARTS_ROLE_PROGRESS ||
      atomic_load_explicit(&g_go, memory_order_relaxed) != 0u) {
    return;
  }
  (void)wait_count(&g_at_gate, arts_get_workers_per_rank(),
                   "the workers did not reach the gate");
  atomic_store_explicit(&g_go, 1u, memory_order_release);
}
#endif

/* paramv: the end's latch */
static void name_worker_0(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
#ifdef ARTS_DEBUG_INJECTION
  if (arts_get_current_rank() == 0u) {
    atomic_fetch_add_explicit(&g_at_gate, 1u, memory_order_relaxed);
    (void)wait_count(&g_go, 1u, "no message's creation was held");
  }
#endif
  const uint64_t p = 0u;
  arts_edt_hint_t h = named(0u, (arts_guid_t)paramv[0]);
  h.rank = 0u;
  for (unsigned int i = 0; i < PUSHES; i++) {
    (void)arts_edt_create(placed, 1, &p, 0, NULL, &h);
  }
}

/* ---------------------------------------------------------------------------
 */

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int workers = arts_get_workers_per_rank();
  uint64_t p;
  arts_edt_hint_t h = named(0u, NULL_GUID);
  if (strcmp(g_mode, "first") == 0) {
    run_first();
  } else if (strcmp(g_mode, "flags") == 0) {
    p = (uint64_t)end_after(4u * workers);
    (void)arts_edt_create(flag_creator, 1, &p, 0, NULL, &h);
  } else if (strcmp(g_mode, "helper") == 0) {
    p = (uint64_t)end_after(3u);
    (void)arts_edt_create(helper, 1, &p, 0, NULL, &h);
  } else if (strcmp(g_mode, "taken") == 0) {
    p = (uint64_t)end_after(3u);
    (void)arts_edt_create(taken, 1, &p, 0, NULL, &h);
  } else if (strcmp(g_mode, "dispatch") == 0) {
    p = (uint64_t)end_after((workers + 1u) * PUSHES);
    for (unsigned int w = 0; w < workers; w++) {
      h.worker = w;
      (void)arts_edt_create(name_worker_0, 1, &p, 0, NULL, &h);
    }
    (void)arts_edt_create(name_worker_0, 1, &p, 0, NULL,
                          &(arts_edt_hint_t){.rank = 1u});
  } else {
    fail("no such mode", 0, 0);
    arts_shutdown();
  }
}

int main(int argc, char **argv) {
  if (argc > 1) {
    g_mode = argv[1];
  }
#ifdef ARTS_DEBUG_INJECTION
  if (strcmp(g_mode, "dispatch") == 0) {
    arts_edt_installed_hook = installed_hook;
  }
#endif
  return arts_rt(argc, argv);
}
