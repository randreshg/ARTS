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
#include "arts/gas/db_lease.h"

#include <assert.h>
#include <stdbool.h>

#include "arts.h"
#include "arts/gas/db_names.h"
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/utils/malloc.h"

/* ── Test seams (db_lease.h) ─────────────────────────────────────────────── */

#ifndef ARTS_DB_LEASE_POINT
#define ARTS_DB_LEASE_POINT(site, lease)                                       \
  ((void)(site), (void)(lease), arts_sched_fuzz_point())
#endif

#define LEASE_B ((uint64_t)(ARTS_DB_LEASE_BATCH_MAX))

/* ctl: [asking:1 | dry:1 | waiters:16 | held:46]. */
#define LEASE_HELD (((uint64_t)1 << 46) - 1u)
#define LEASE_WAITER ((uint64_t)1 << 46)
#define LEASE_WAITERS_MAX 0xffffu
#define LEASE_DRY ((uint64_t)1 << 62)
#define LEASE_ASKING ((uint64_t)1 << 63)

static inline uint64_t lease_held(uint64_t ctl) { return ctl & LEASE_HELD; }

static inline uint64_t lease_waiters(uint64_t ctl) {
  return (ctl >> 46) & LEASE_WAITERS_MAX;
}

static inline uint64_t lease_min(uint64_t a, uint64_t b) {
  return a < b ? a : b;
}

/* min(B, k - held + waiters) of the word that sends the request. */
static inline uint64_t lease_want(const struct arts_db_lease_s *lease,
                                  uint64_t ctl) {
  return lease_min(LEASE_B,
                   lease->share - lease_held(ctl) + lease_waiters(ctl));
}

/* ── The table: per class, one lease pointer per home ────────────────────── */

typedef _Atomic(struct arts_db_lease_s *) lease_ptr_t;

/* Per class, R lease pointers: the array and each lease installed by a release
 * compare-and-swap from NULL (a loser frees its own copy) and loaded with
 * acquire, so a loaded lease is seen as its maker wrote it. */
static _Atomic(lease_ptr_t *) lease_root[ARTS_DB_CLASS_COUNT];

static struct arts_db_lease_s *lease_make(unsigned int home, unsigned int cls) {
  struct arts_db_lease_s *lease = (struct arts_db_lease_s *)arts_calloc_aligned(
      1, sizeof(struct arts_db_lease_s), ARTS_CACHE_LINE_SIZE);
  uint64_t k = arts_db_names_share(cls);
  uint64_t w = arts_node_info.worker_thread_count;
  assert(w >= 1 && "a rank that creates has a worker");
  uint64_t kb = lease_min(k, LEASE_B);
  lease->share = k;
  lease->base = (uint64_t)arts_global_rank_id * k;
  lease->thr = (kb + 1u) / 2u;
  lease->cap = lease_min(LEASE_B, k + w) + lease->thr + w;
  lease->home = home;
  lease->cls = cls;
  lease->serving = 0;
  atomic_store_explicit(&lease->ctl, k, memory_order_relaxed);
  atomic_store_explicit(&lease->rule_next, 0, memory_order_relaxed);
  atomic_store_explicit(&lease->cells, NULL, memory_order_relaxed);
  arts_mpsc_init(&lease->waiters);
  return lease;
}

static void lease_free(struct arts_db_lease_s *lease) {
  arts_free(atomic_load_explicit(&lease->cells, memory_order_relaxed));
  arts_free(lease);
}

struct arts_db_lease_s *arts_db_lease_of(unsigned int home, unsigned int cls) {
  assert(cls < ARTS_DB_CLASS_COUNT && home < arts_global_rank_count &&
         home != arts_global_rank_id && "a lease is of another home");
  lease_ptr_t *leases =
      atomic_load_explicit(&lease_root[cls], memory_order_acquire);
  if (leases == NULL) {
    lease_ptr_t *mine = (lease_ptr_t *)arts_calloc_aligned(
        arts_global_rank_count, sizeof(lease_ptr_t), ARTS_CACHE_LINE_SIZE);
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_MADE, (struct arts_db_lease_s *)NULL);
    if (atomic_compare_exchange_strong_explicit(&lease_root[cls], &leases, mine,
                                                memory_order_release,
                                                memory_order_acquire)) {
      leases = mine;
    } else {
      arts_free(mine);
    }
  }
  struct arts_db_lease_s *lease =
      atomic_load_explicit(&leases[home], memory_order_acquire);
  if (lease == NULL) {
    struct arts_db_lease_s *mine = lease_make(home, cls);
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_MADE, mine);
    if (atomic_compare_exchange_strong_explicit(&leases[home], &lease, mine,
                                                memory_order_release,
                                                memory_order_acquire)) {
      lease = mine;
    } else {
      lease_free(mine);
    }
  }
  return lease;
}

void arts_db_lease_teardown(void) {
  for (unsigned int cls = 0; cls < ARTS_DB_CLASS_COUNT; cls++) {
    lease_ptr_t *leases =
        atomic_load_explicit(&lease_root[cls], memory_order_relaxed);
    if (leases == NULL) {
      continue;
    }
    for (unsigned int h = 0; h < arts_global_rank_count; h++) {
      struct arts_db_lease_s *lease =
          atomic_load_explicit(&leases[h], memory_order_relaxed);
      if (lease != NULL) {
        lease_free(lease);
      }
    }
    arts_free(leases);
    atomic_store_explicit(&lease_root[cls], NULL, memory_order_relaxed);
  }
}

#ifdef ARTS_DEBUG_INJECTION
uint64_t arts_db_lease_debug_waiters(unsigned int home, unsigned int cls) {
  assert(cls < ARTS_DB_CLASS_COUNT && home < arts_global_rank_count);
  lease_ptr_t *leases =
      atomic_load_explicit(&lease_root[cls], memory_order_acquire);
  struct arts_db_lease_s *lease =
      leases != NULL ? atomic_load_explicit(&leases[home], memory_order_acquire)
                     : NULL;
  return lease != NULL ? lease_waiters(atomic_load_explicit(
                             &lease->ctl, memory_order_relaxed))
                       : 0u;
}
#endif

/* ── Names ───────────────────────────────────────────────────────────────── */

/* The cells of a lease whose first request is about to leave: cap zero
 * cells, installed before the request, so before every answer. */
static void lease_cells_install(struct arts_db_lease_s *lease) {
  _Atomic(uint64_t) *have =
      atomic_load_explicit(&lease->cells, memory_order_acquire);
  if (have != NULL) {
    return;
  }
  _Atomic(uint64_t) *mine = (_Atomic(uint64_t) *)arts_calloc_aligned(
      lease->cap, sizeof(_Atomic(uint64_t)), ARTS_CACHE_LINE_SIZE);
  if (!atomic_compare_exchange_strong_explicit(&lease->cells, &have, mine,
                                               memory_order_release,
                                               memory_order_acquire)) {
    arts_free(mine);
  }
}

/* A name for a reservation the caller holds: a take's (share) is the
 * share's next offset while one is left, else a slot from a cell; a
 * waiter's, taken by a serve compare-and-swap, is a slot from a cell.
 * Every reservation finds one: those not yet claimed are at most the unused
 * offsets and the slots in cells, and a take turns to the cells only once
 * the share is used up, so until then only installers take cells, each from
 * its own batch.  A cell's acquire exchange reads its installer's store. */
static uint64_t lease_claim(struct arts_db_lease_s *lease, bool share,
                            unsigned int *source) {
  if (share && atomic_load_explicit(&lease->rule_next, memory_order_acquire) <
                   lease->share) {
    uint64_t o =
        atomic_fetch_add_explicit(&lease->rule_next, 1u, memory_order_acq_rel);
    if (o < lease->share) {
      *source = 0;
      return lease->base + o;
    }
  }
  _Atomic(uint64_t) *cell =
      atomic_load_explicit(&lease->cells, memory_order_acquire);
  uint64_t start = arts_thread_info.thread_id % lease->cap;
  for (;;) {
    for (uint64_t i = 0; i < lease->cap; i++) {
      uint64_t at = (start + i) % lease->cap;
      if (atomic_load_explicit(&cell[at], memory_order_relaxed) == 0) {
        continue;
      }
      uint64_t got =
          atomic_exchange_explicit(&cell[at], 0, memory_order_acquire);
      if (got != 0) {
        *source = 1;
        return got - 1u;
      }
    }
  }
}

enum arts_db_lease_act_e arts_db_lease_take(struct arts_db_lease_s *lease,
                                            struct arts_db_lease_waiter_s *node,
                                            struct arts_db_lease_out_s *out) {
  arts_guid_t edt = node->edt;
  uint64_t ctl = atomic_load_explicit(&lease->ctl, memory_order_relaxed);
  uint64_t next;
  bool registers;
  for (;;) {
    uint64_t held = lease_held(ctl);
    registers = held == 0;
    if (registers) {
      assert(lease_waiters(ctl) < LEASE_WAITERS_MAX &&
             "a lease counts at most 65,535 waiting takes");
      next = (ctl + LEASE_WAITER) | LEASE_ASKING;
    } else {
      next = ctl - 1u;
      if ((ctl & LEASE_DRY) == 0 && held - 1u < lease->thr) {
        next |= LEASE_ASKING;
      }
    }
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_DECIDED_TAKE, lease);
    if (atomic_compare_exchange_strong_explicit(&lease->ctl, &ctl, next,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
      break;
    }
  }
  if (registers) {
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_REGISTERED, lease);
    arts_mpsc_push(&lease->waiters, &node->link);
  }
  bool asks = (ctl & LEASE_ASKING) == 0 && (next & LEASE_ASKING) != 0;
  if (asks) {
    lease_cells_install(lease);
    out->want = lease_want(lease, next);
    out->waiting = lease_waiters(next) != 0;
    out->waiting_edt = registers ? edt : NULL_GUID;
  }
  if (registers) {
    out->name = NULL_GUID;
    out->source = 1;
    return asks ? ARTS_DB_LEASE_ASK : ARTS_DB_LEASE_WAIT;
  }
  ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_RESERVED, lease);
  uint64_t slot = lease_claim(lease, true, &out->source);
  out->name = arts_db_name_make(lease->home, lease->cls, slot);
  return asks ? ARTS_DB_LEASE_ASK : ARTS_DB_LEASE_NAME;
}

/* ── The answer ──────────────────────────────────────────────────────────── */

/* The serve compare-and-swap: n names counted, min(n, waiters) of them taken
 * for the waiters, dry set exactly when n is 0; the slot stays held. */
static void lease_serve(struct arts_db_lease_s *lease, uint64_t n) {
  assert(lease->serving == 0 && "one installer at a time");
  uint64_t ctl = atomic_load_explicit(&lease->ctl, memory_order_relaxed);
  uint64_t served;
  for (;;) {
    assert((ctl & LEASE_ASKING) != 0 &&
           "an answer comes to a lease that asked");
    uint64_t waiters = lease_waiters(ctl);
    served = lease_min(n, waiters);
    uint64_t held = lease_held(ctl) + n - served;
    assert(held <= lease->share &&
           "an answer never brings held above the share");
    uint64_t next = LEASE_ASKING | (n == 0 ? LEASE_DRY : 0) |
                    ((waiters - served) << 46) | held;
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_DECIDED_SERVE, lease);
    if (atomic_compare_exchange_strong_explicit(&lease->ctl, &ctl, next,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
      break;
    }
  }
  lease->serving = served;
}

void arts_db_lease_install(struct arts_db_lease_s *lease, const uint64_t *slots,
                           uint64_t n) {
  assert(n >= 1 && n <= LEASE_B);
  _Atomic(uint64_t) *cell =
      atomic_load_explicit(&lease->cells, memory_order_acquire);
  uint64_t stored = 0;
  for (uint64_t i = 0; cell != NULL && i < lease->cap && stored < n; i++) {
    if (atomic_load_explicit(&cell[i], memory_order_relaxed) == 0) {
      atomic_store_explicit(&cell[i], slots[stored] + 1u, memory_order_release);
      stored++;
    }
  }
  if (stored < n) {
    ARTS_ERROR("data block names: a batch of %lu names for size class %u from "
               "rank %u found %lu empty cells of %lu",
               (unsigned long)n, lease->cls, lease->home, (unsigned long)stored,
               (unsigned long)lease->cap);
  }
  lease_serve(lease, n);
}

void arts_db_lease_dry(struct arts_db_lease_s *lease) { lease_serve(lease, 0); }

/* The EDT of the oldest node still queued, read through the consumer's own
 * tail; NULL_GUID when none is linked. */
static arts_guid_t lease_oldest_edt(struct arts_db_lease_s *lease) {
  arts_lf_link_t *oldest = lease->waiters.tail;
  if (oldest == &lease->waiters.stub) {
    oldest =
        atomic_load_explicit(&lease->waiters.stub.next, memory_order_acquire);
  }
  return oldest != NULL ? ((struct arts_db_lease_waiter_s *)oldest)->edt
                        : NULL_GUID;
}

enum arts_db_lease_act_e
arts_db_lease_serve_next(struct arts_db_lease_s *lease,
                         struct arts_db_lease_out_s *out) {
  ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_HANDOFF, lease);
  if (lease->serving != 0) {
    lease->serving--;
    arts_lf_link_t *link;
    while ((link = arts_mpsc_pop(&lease->waiters)) == NULL) {
      arts_runtime_idle_pause();
    }
    struct arts_db_lease_waiter_s *node = (struct arts_db_lease_waiter_s *)link;
    node->slot = lease_claim(lease, false, &out->source);
    out->name = arts_db_name_make(lease->home, lease->cls, node->slot);
    out->node = node;
    return ARTS_DB_LEASE_SERVE;
  }
  arts_guid_t oldest = lease_oldest_edt(lease);
  uint64_t ctl = atomic_load_explicit(&lease->ctl, memory_order_relaxed);
  enum arts_db_lease_act_e act;
  for (;;) {
    uint64_t next = ctl;
    if (lease_waiters(ctl) != 0) {
      act = ARTS_DB_LEASE_ASK;
    } else if ((ctl & LEASE_DRY) == 0 && lease_held(ctl) < lease->thr) {
      act = ARTS_DB_LEASE_ASK;
    } else {
      act = ARTS_DB_LEASE_DONE;
      next = ctl & ~LEASE_ASKING;
    }
    ARTS_DB_LEASE_POINT(ARTS_DB_LEASE_DECIDED_CLOSE, lease);
    if (atomic_compare_exchange_strong_explicit(&lease->ctl, &ctl, next,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
      break;
    }
  }
  if (act == ARTS_DB_LEASE_ASK) {
    out->want = lease_want(lease, ctl);
    out->waiting = lease_waiters(ctl) != 0;
    out->waiting_edt = out->waiting ? oldest : NULL_GUID;
  }
  return act;
}
