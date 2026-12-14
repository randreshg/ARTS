/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                      for the                              **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_GAS_DB_LEASE_H
#define ARTS_GAS_DB_LEASE_H

/**
 * @file db_lease.h
 * @brief A rank's supply of the names of data blocks homed on another rank.
 *
 * The lease of (home h, size class c), h not this rank i, holds the names i
 * gives the blocks it creates homed on h: first i's share of the class, the
 * slots [i k, (i + 1) k) with k = arts_db_names_share(c), then the names h
 * hands i in batches of at most B.  It sends nothing and sleeps on nothing:
 * each call returns what its caller does next.
 *
 * ctl decides every step, [asking:1 | dry:1 | waiters:16 | held:46].  held:
 * the names neither claimed nor reserved, never above k.  waiters: the takes
 * that found none held and wait.  asking, the request slot: set by the take
 * whose compare-and-swap found it clear, which then sends one request; held
 * by that request's installer from its dispatch to its closing
 * compare-and-swap, which frees it or keeps it and sends the next request;
 * so at most one request is out or one installer holds it, never both, never
 * two.  dry: the last answer carried no name; until one does, a request
 * leaves only for takes that wait.  Every write of ctl once the lease is
 * published is a compare-and-swap, acq_rel on success and relaxed on failure,
 * and each decision is taken from the value of the one that commits it.
 *
 * A request asks for min(B, k - held + waiters) names of the value that sent
 * it, so no answer lifts held above k.  A take sends one when it waits, or,
 * dry clear, when it leaves fewer than ceil(min(k, B) / 2) held; an installer
 * when its closing compare-and-swap finds a waiter, or, dry clear, fewer than
 * that held.
 *
 * The waiter queue's one consumer is the installer that holds the slot, which
 * touches the lease no more after a closing compare-and-swap that frees it.
 * A take that waits pushes its node at once after its registering
 * compare-and-swap, so an installer that counted it waits, at a NULL pop, for
 * that push's link store alone; waiters are served in push order.
 *
 * @note This is an internal header.  User code should include @c arts.h.
 */

#include "arts/gas/guid.h"
#include "arts/utils/lockfree_lifo.h"
#include "arts/utils/mpsc.h"
#include "arts/utils/stdatomic_compat.h"
#include <semaphore.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** B: the most names one batch carries.  A whitebox unit may define it
 *  before it includes db_lease.c. */
#ifndef ARTS_DB_LEASE_BATCH_MAX
#define ARTS_DB_LEASE_BATCH_MAX 1024u
#endif

/** A waiting take's node, on its caller's frame.  The caller initialises
 *  `posted` (sem_init, value 0) and `edt` before arts_db_lease_take, sleeps
 *  on `posted` after WAIT or after an ASK that waits, reads `slot` once the
 *  wait returns and then destroys `posted`; a node the take did not push is
 *  destroyed unused. */
struct arts_db_lease_waiter_s {
  arts_lf_link_t link; /* first: the queue's link */
  sem_t posted;    /* posted once, by the caller of the SERVE that served it */
  uint64_t slot;   /* the slot handed over: written before that SERVE returns,
                      so before posted, which orders the waiter's read */
  arts_guid_t edt; /* the waiting EDT, which a request it waits on names: set
                      before the push, which orders the installer's read */
};

/** A lease, made by the first arts_db_lease_of of its (home, class) and
 *  freed by arts_db_lease_teardown. */
struct arts_db_lease_s {
  _Atomic(uint64_t) ctl;       /* the deciding word, above */
  _Atomic(uint64_t) rule_next; /* the share's next offset: an acquire load,
                                  then an acq_rel fetch_add by a take that
                                  holds a reservation */
  _Atomic(_Atomic(uint64_t) *) cells; /* NULL until the first request leaves
                                         (installed by a release
                                         compare-and-swap from NULL, loaded
                                         with acquire); then cap cells, each a
                                         batch's slot plus one or 0: a release
                                         store of a slot, an acquire exchange
                                         to 0 of a claim */
  arts_mpsc_t waiters; /* the waiting takes' nodes, in push order */
  /* Written before the compare-and-swap that publishes the lease, then only
   * read. */
  uint64_t share; /* k */
  uint64_t base;  /* this rank's first slot of the share, i k */
  uint64_t thr;   /* ceil(min(k, B) / 2): a request leaves below it */
  uint64_t cap;   /* min(B, k + W) + thr + W, W the rank's worker threads */
  unsigned int home;
  unsigned int cls;
  /* The hand-offs the holding installer's serve compare-and-swap counted and
   * has not made: written and read only by the thread that holds the request
   * slot, so ordered by ctl. */
  uint64_t serving;
};

/** What a call tells its caller to do. */
enum arts_db_lease_act_e {
  ARTS_DB_LEASE_NAME,  /* take: the name is the caller's */
  ARTS_DB_LEASE_ASK,   /* take, serve_next: send one request with want and
                          waiting; a take that waits then sleeps on its
                          node, one that does not holds its name */
  ARTS_DB_LEASE_WAIT,  /* take: sleep on the node; the name is its slot */
  ARTS_DB_LEASE_SERVE, /* serve_next: post the node, whose slot is written */
  ARTS_DB_LEASE_DONE,  /* serve_next: the slot is free; touch the lease no
                          more */
};

/** A call's result. */
struct arts_db_lease_out_s {
  arts_guid_t name;     /* NAME, an ASK that does not wait, SERVE: the name */
  unsigned int source;  /* with a name: 0 this rank's share, 1 a batch */
  unsigned int waiting; /* ASK: 1 when a take waits on the answer */
  uint64_t want;        /* ASK: the names to ask for, 1 to B */
  arts_guid_t waiting_edt; /* ASK that waits: the EDT of a waiting take, or
                              NULL_GUID when none is pushed yet */
  struct arts_db_lease_waiter_s *node; /* SERVE: the node to post */
};

/** The lease of (@p home, @p cls), made by the first caller (@p home not
 *  this rank).  Reads the class's share (node init's), this rank's id and the
 *  rank's worker count. */
struct arts_db_lease_s *arts_db_lease_of(unsigned int home, unsigned int cls);

/** One take, on a worker.  The caller initialised @p node (above).  Returns
 *  NAME, ASK (its compare-and-swap set the request slot: the cells exist, a
 *  waiting take's node is pushed, a take that does not wait holds its name),
 *  or WAIT (the node is pushed).  Only the take whose compare-and-swap set
 *  the slot returns ASK. */
enum arts_db_lease_act_e arts_db_lease_take(struct arts_db_lease_s *lease,
                                            struct arts_db_lease_waiter_s *node,
                                            struct arts_db_lease_out_s *out);

/** The answer to the request out, @p n >= 1 slots of a batch: stores them
 *  into empty cells, then counts them (one compare-and-swap that also takes
 *  the waiters they serve).  Called by the thread that handles the answer,
 *  which then calls arts_db_lease_serve_next until DONE or ASK.  A batch that
 *  finds fewer than @p n empty cells ends the run. */
void arts_db_lease_install(struct arts_db_lease_s *lease, const uint64_t *slots,
                           uint64_t n);

/** The answer to the request out that carried no name: sets dry in the same
 *  compare-and-swap, which serves no waiter; then as arts_db_lease_install. */
void arts_db_lease_dry(struct arts_db_lease_s *lease);

/** The installer's next step: SERVE (a waiter popped, its name claimed and
 *  written into its node: the caller posts it as its last access to the
 *  node), DONE (the closing compare-and-swap freed the request slot) or ASK
 *  (it kept the slot: the caller sends the next request).  Called only by
 *  the thread that holds the request slot after an install or a dry answer. */
enum arts_db_lease_act_e
arts_db_lease_serve_next(struct arts_db_lease_s *lease,
                         struct arts_db_lease_out_s *out);

/** Frees every lease and its cells.  Every thread that took or installed has
 *  stopped, so no take waits: a worker asleep in a take never stops. */
void arts_db_lease_teardown(void);

#ifdef ARTS_DEBUG_INJECTION
/** The takes waiting on the lease of (@p home, @p cls), 0 when it has none.
 *  A relaxed load: a value, no edge. */
uint64_t arts_db_lease_debug_waiters(unsigned int home, unsigned int cls);
#endif

/* ── Test seams: compile-time macros a unit that includes db_lease.c defines
 *    before it ──────────────────────────────────────────────────────────────
 *
 *   ARTS_DB_LEASE_POINT(site, lease)  a decision point below; default
 *                                     arts_sched_fuzz_point()
 *   ARTS_DB_LEASE_BATCH_MAX           B (above) */
enum arts_db_lease_site_e {
  ARTS_DB_LEASE_REGISTERED,   /* a take's registering compare-and-swap
                                 committed, before its node's push */
  ARTS_DB_LEASE_HANDOFF,      /* an installer between its serve compare-and-swap
                                 and its closing one: at every call of
                                 arts_db_lease_serve_next, before its pop or its
                                 closing step */
  ARTS_DB_LEASE_RESERVED,     /* a take's reserving compare-and-swap committed
                                 (and, when it set the request slot, the cells
                                 installed), before its claim */
  ARTS_DB_LEASE_DECIDED_TAKE, /* a take's next ctl decided from the loaded
                                 word, before the compare-and-swap that
                                 commits or refuses it: at every attempt */
  ARTS_DB_LEASE_DECIDED_SERVE, /* the same, of an answer's serve
                                  compare-and-swap */
  ARTS_DB_LEASE_DECIDED_CLOSE, /* the same, of an installer's closing
                                  compare-and-swap */
  ARTS_DB_LEASE_MADE,          /* a candidate allocated and initialised, before
                                  the compare-and-swap from NULL that installs
                                  it: a class's array of lease pointers (lease
                                  NULL) or a lease (lease the candidate) */
};

#ifdef __cplusplus
}
#endif

#endif /* ARTS_GAS_DB_LEASE_H */
