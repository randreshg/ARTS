/* SPDX-License-Identifier: Apache-2.0
 *
 * gated_mpsc_mt — the gated queue as a thread's offer of deliveries: pushed
 * by its thread, taken by that thread and by every other.
 *
 * Each of THREADS threads has one queue.  A firing thread runs FIRES fires:
 * it pushes a batch of nodes on its own queue and takes from it, delivering
 * what it takes, until the queue's count reads zero.  Every thread that is
 * not in a fire takes one node at a time from the other threads' queues and
 * delivers it.  Delivering some nodes is itself a fire of KIDS nodes, on the
 * queue of the thread that delivers: where that thread is already emptying
 * its queue the fire only pushes, and the loop it is in reaches the nodes;
 * elsewhere it pushes and empties its queue as a firing thread does.  When
 * every node has been delivered:
 *   - each node was delivered exactly once (a second delivery of one, or one
 *     left behind, fails the run);
 *   - each taker read, in the node it took, what the node's pusher wrote
 *     there plainly before its push;
 *   - every queue reads as empty: its count is zero and a take returns
 *     nothing.
 * Before the threads, one queue is walked through a push held between its
 * exchange and its link store: two takes find nothing while the count reads
 * one, and the take after the link store returns the node.
 *
 * Pure unit: the queue is a header; no runtime starts.
 */
#include "arts/utils/gated_mpsc.h"

#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define THREADS 6u
#define FIRING 3u
#define FIRES 3000u
#define BATCH 16u
#define KIDS 4u
/* Every fourth node of a batch fires KIDS more when it is delivered. */
#define PER_FIRE (BATCH + (BATCH / 4u) * KIDS)
#define TOTAL (FIRING * FIRES * PER_FIRE)

struct node {
  arts_lf_link_t link;
  unsigned int stamp; /* its index + 1, written before its push */
  struct node *kids;  /* KIDS nodes its delivery fires, or NULL */
};

static arts_gated_mpsc_t g_offer[THREADS];
static struct node *g_nodes;
static _Atomic(unsigned int) *g_delivered;
static _Atomic(unsigned int) g_done;
static _Atomic(unsigned int) g_bad;

static _Thread_local unsigned int tl_me;
static _Thread_local bool tl_emptying;

static void fire(struct node *first, unsigned int count);

static void deliver(arts_lf_link_t *l) {
  struct node *n = (struct node *)l;
  const unsigned int idx = (unsigned int)(n - g_nodes);
  if (n->stamp != idx + 1u ||
      atomic_fetch_add_explicit(&g_delivered[idx], 1u, memory_order_relaxed) !=
          0u) {
    atomic_fetch_add_explicit(&g_bad, 1u, memory_order_relaxed);
  }
  if (n->kids != NULL) {
    fire(n->kids, KIDS);
  }
  atomic_fetch_add_explicit(&g_done, 1u, memory_order_relaxed);
}

/* Offers `count` nodes on the calling thread's queue; the outermost fire on a
 * thread returns once the queue's count reads zero. */
static void fire(struct node *first, unsigned int count) {
  arts_gated_mpsc_t *offer = &g_offer[tl_me];
  for (unsigned int i = 0; i < count; i++) {
    first[i].stamp = (unsigned int)(&first[i] - g_nodes) + 1u;
    arts_gated_mpsc_push(offer, &first[i].link);
  }
  if (tl_emptying) {
    return;
  }
  tl_emptying = true;
  while (arts_gated_mpsc_has(offer)) {
    arts_lf_link_t *l = arts_gated_mpsc_take(offer);
    if (l != NULL) {
      deliver(l);
    } else {
      (void)sched_yield();
    }
  }
  tl_emptying = false;
}

static void help(void) {
  for (unsigned int k = 1; k < THREADS; k++) {
    arts_lf_link_t *l = arts_gated_mpsc_take(&g_offer[(tl_me + k) % THREADS]);
    if (l != NULL) {
      deliver(l);
      return;
    }
  }
}

static void *thread_main(void *arg) {
  tl_me = (unsigned int)(uintptr_t)arg;
  if (tl_me < FIRING) {
    struct node *mine = &g_nodes[tl_me * FIRES * PER_FIRE];
    for (unsigned int f = 0; f < FIRES; f++) {
      struct node *batch = &mine[f * PER_FIRE];
      for (unsigned int i = 0; i < BATCH / 4u; i++) {
        batch[i * 4u].kids = &batch[BATCH + i * KIDS];
      }
      fire(batch, BATCH);
    }
  }
  while (atomic_load_explicit(&g_done, memory_order_relaxed) < TOTAL) {
    help();
  }
  return NULL;
}

int main(void) {
  g_nodes = calloc(TOTAL, sizeof(*g_nodes));
  g_delivered = calloc(TOTAL, sizeof(*g_delivered));
  if (g_nodes == NULL || g_delivered == NULL) {
    printf("FAIL gated_mpsc_mt: no memory\n");
    return 1;
  }
  for (unsigned int i = 0; i < THREADS; i++) {
    arts_gated_mpsc_init(&g_offer[i]);
  }

  /* A push between its two halves. */
  arts_gated_mpsc_t *q = &g_offer[0];
  struct node *x = &g_nodes[0];
  unsigned int seam = 0u;
  atomic_fetch_add_explicit(&q->pending, 1u, memory_order_relaxed);
  arts_lf_link_t *prev = arts_mpsc_push_begin(&q->q, &x->link);
  seam += arts_gated_mpsc_has(q) ? 0u : 1u;
  seam += arts_gated_mpsc_take(q) == NULL ? 0u : 1u;
  seam += arts_gated_mpsc_take(q) == NULL ? 0u : 1u;
  arts_mpsc_push_end(prev, &x->link);
  seam += arts_gated_mpsc_take(q) == &x->link ? 0u : 1u;
  seam += arts_gated_mpsc_has(q) ? 1u : 0u;
  seam += arts_gated_mpsc_take(q) == NULL ? 0u : 1u;
  if (seam != 0u) {
    printf("FAIL gated_mpsc_mt: a held push: %u check(s) failed\n", seam);
    return 1;
  }

  pthread_t t[THREADS];
  for (unsigned int i = 0; i < THREADS; i++) {
    pthread_create(&t[i], NULL, thread_main, (void *)(uintptr_t)i);
  }
  for (unsigned int i = 0; i < THREADS; i++) {
    pthread_join(t[i], NULL);
  }

  unsigned int fails = atomic_load_explicit(&g_bad, memory_order_relaxed);
  for (unsigned int i = 0; i < TOTAL; i++) {
    if (atomic_load_explicit(&g_delivered[i], memory_order_relaxed) != 1u) {
      fails++;
    }
  }
  for (unsigned int i = 0; i < THREADS; i++) {
    if (arts_gated_mpsc_has(&g_offer[i]) ||
        arts_gated_mpsc_take(&g_offer[i]) != NULL) {
      fails++;
    }
  }
  free(g_nodes);
  free(g_delivered);
  if (fails != 0u) {
    printf("FAIL gated_mpsc_mt: %u check(s) failed\n", fails);
    return 1;
  }
  printf("PASS gated_mpsc_mt: %u nodes through %u queues, each delivered "
         "once\n",
         TOTAL, THREADS);
  return 0;
}
