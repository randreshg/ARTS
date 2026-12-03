/* SPDX-License-Identifier: Apache-2.0
 *
 * The channel event's gate: every satisfy, dependence and try is decided in
 * one arrival order, by exactly one thread at a time.
 *
 * Every operation pushes its node on `ops`, whose exchange order is the
 * arrival order, and then adds one to `state`.  The add that reads 0 takes
 * the role.  The holder pops the n nodes of its view, decides each against
 * the waiting side, and subtracts n in one fetch_sub, whose result keeps the
 * role iff it is non-zero.  Invariant: the count is non-zero exactly while
 * one thread holds the role, so no counted node is left with nobody to
 * decide it and no two threads decide at once.  A nested operation issued
 * from a delivery finds the count non-zero, so it never takes the role and
 * never recurses; like every node it is decided by the tenure whose view
 * reaches it.
 *
 * Every node is counted after its push, so a view of n always finds n nodes
 * queued, though not necessarily the ones whose producers were counted; a pop
 * that still returns NULL is a producer between its exchange and its link
 * store (arts/utils/mpsc.h), and the holder waits for that one store.  Each
 * decision reads only the waiting side, which is exactly what the operations
 * before it in arrival order left, so every outcome is the sequential
 * channel's in that order.
 *
 * event.c and a whitebox unit include this file; of the runtime it calls only
 * arts_runtime_idle_pause.  The includer defines, before the include:
 *   event_signal_one(dep, data)  deliver a satisfy's data to a dependence's
 *                                or a try's node
 *   event_answer_none(try_node)  answer a try that finds no satisfy waiting
 *   event_node_free(node)        free a decided node
 *   EVENT_CHANNEL_FUZZ(site)     a test seam at one of the sites below
 * Not a standalone TU.
 */

#include "arts/event.h"
#include "arts/system/threads.h" /* arts_runtime_idle_pause */
#include "arts/utils/mpsc.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

enum {
  EVENT_CHANNEL_FUZZ_LINK,    /* inside the push's link window */
  EVENT_CHANNEL_FUZZ_COUNT,   /* pushed, not yet counted */
  EVENT_CHANNEL_FUZZ_RELEASE, /* a batch decided, not yet subtracted */
};

/* The caller's count proves a node queued, so a NULL pop is a producer
 * between its exchange and its link store; wait for that store. */
static arts_lf_link_t *channel_take(arts_mpsc_t *q) {
  arts_lf_link_t *n;
  while ((n = arts_mpsc_pop(q)) == NULL) {
    arts_runtime_idle_pause();
  }
  return n;
}

/* The waiting side is role-owned: its links are ordered by `state`'s RMW
 * chain, so they are read and written relaxed. */
static void channel_waiting_append(struct arts_event_s *e,
                                   struct arts_event_dep_s *n) {
  atomic_store_explicit(&n->link.next, NULL, memory_order_relaxed);
  if (e->channel.waiting_tail != NULL) {
    atomic_store_explicit(&e->channel.waiting_tail->next, &n->link,
                          memory_order_relaxed);
  } else {
    e->channel.waiting_head = &n->link;
  }
  e->channel.waiting_tail = &n->link;
}

/* Removes the oldest waiting node, which the caller has read. */
static void channel_waiting_take(struct arts_event_s *e) {
  arts_lf_link_t *next = atomic_load_explicit(&e->channel.waiting_head->next,
                                              memory_order_relaxed);
  e->channel.waiting_head = next;
  if (next == NULL) {
    e->channel.waiting_tail = NULL;
  }
}

static void channel_decide(struct arts_event_s *e, struct arts_event_dep_s *n) {
  struct arts_event_dep_s *w =
      (struct arts_event_dep_s *)e->channel.waiting_head;
  bool satisfies_wait = w != NULL && w->op == ARTS_CHANNEL_SATISFY;
  switch (n->op) {
  case ARTS_CHANNEL_SATISFY:
    if (w != NULL && !satisfies_wait) { /* a dependence waits */
      channel_waiting_take(e);
      event_signal_one(w, n->target);
      event_node_free(&w->link);
      event_node_free(&n->link);
    } else {
      channel_waiting_append(e, n);
    }
    return;
  case ARTS_CHANNEL_DEPEND:
  case ARTS_CHANNEL_TRY:
    if (satisfies_wait) { /* the oldest satisfaction */
      channel_waiting_take(e);
      event_signal_one(n, w->target);
      event_node_free(&w->link);
      event_node_free(&n->link);
    } else if (n->op == ARTS_CHANNEL_DEPEND) {
      channel_waiting_append(e, n);
    } else { /* nothing to take: no trace */
      event_answer_none(n);
      event_node_free(&n->link);
    }
    return;
  default:
    assert(!"a node on a channel's arrival queue is a satisfy, a dependence "
            "or a try");
    return;
  }
}

static void channel_serve(struct arts_event_s *e, uint64_t n) {
  for (;;) {
    for (uint64_t i = 0; i < n; i++) {
      channel_decide(e,
                     (struct arts_event_dep_s *)channel_take(&e->channel.ops));
    }
    EVENT_CHANNEL_FUZZ(EVENT_CHANNEL_FUZZ_RELEASE);
    /* Same-word pairing with channel_produce's fetch_add: whichever RMW of
     * the word is later reads the other's write.  The adds made since this
     * holder's view are in its result, and the tenure continues iff the result
     * is non-zero; an add after it reads that result and takes the role iff it
     * reads 0.  The release hands `ops`' tail, the waiting side and this
     * batch's frees to that claimer; the nodes this holder pops next reach it
     * by their links' acquire, not by this RMW. */
    uint64_t was =
        atomic_fetch_sub_explicit(&e->channel.state, n, memory_order_acq_rel);
    n = was - n;
    if (n == 0) {
      return;
    }
  }
}

static void channel_produce(struct arts_event_s *e,
                            struct arts_event_dep_s *node) {
  arts_lf_link_t *prev = arts_mpsc_push_begin(&e->channel.ops, &node->link);
  EVENT_CHANNEL_FUZZ(EVENT_CHANNEL_FUZZ_LINK);
  arts_mpsc_push_end(prev, &node->link);
  EVENT_CHANNEL_FUZZ(EVENT_CHANNEL_FUZZ_COUNT);
  /* Same-word pairing with channel_serve's fetch_sub: whichever RMW of the
   * word is later reads the other's write, so this add either lands in a
   * running tenure, whose next view counts this push, or reads 0 and takes
   * the role.  The acquire, on a claim, takes the previous holder's tail,
   * waiting side and frees.  A node reaches whichever holder pops it by its
   * link's release, since that holder's view may count another producer's
   * add. */
  uint64_t old =
      atomic_fetch_add_explicit(&e->channel.state, 1u, memory_order_acq_rel);
  if (old == 0) {
    channel_serve(e, 1);
  }
}

/* Whether a channel nobody can reach any more is at rest.  Relaxed: the
 * caller runs after every handler of the event. */
static bool channel_quiescent(struct arts_event_s *e) {
  if (atomic_load_explicit(&e->channel.state, memory_order_relaxed) != 0u) {
    return false;
  }
  if (e->channel.ops.tail != &e->channel.ops.stub ||
      atomic_load_explicit(&e->channel.ops.head, memory_order_relaxed) !=
          &e->channel.ops.stub) {
    return false;
  }
  struct arts_event_dep_s *w =
      (struct arts_event_dep_s *)e->channel.waiting_head;
  uint8_t kind = w != NULL ? w->op : ARTS_CHANNEL_NONE;
  for (arts_lf_link_t *l = e->channel.waiting_head; l != NULL;
       l = atomic_load_explicit(&l->next, memory_order_relaxed)) {
    uint8_t op = ((struct arts_event_dep_s *)l)->op;
    if (op == ARTS_CHANNEL_TRY || op != kind) {
      return false;
    }
  }
  return true;
}
