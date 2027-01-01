/* SPDX-License-Identifier: Apache-2.0
 *
 * The home's destroy round (coherence.h): its begin, the home's retire, its
 * charge and finish (whose last unit removes the home from its route slot and
 * gives the block's name back), the answer's body, the per-home step of the
 * retired-home sweep, the settle counts and the retired-home registry.  One
 * implementation for every arm: each arm walks its own roster between the
 * begin and the finish, charging each notice before it sends it.
 *
 * Seams a whitebox unit may define before it includes destroy.c:
 * ARTS_DB_DESTROY_POINT(site, db) is called at a site of the enum
 * arts_db_destroy_site_e below, db the home; by default it is
 * arts_sched_fuzz_point(), its arguments not evaluated, which may delay the
 * calling thread: no begin or finish is called under a completion-queue
 * token or from a signal handler.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/gas/db_names.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/utils/malloc.h"

enum arts_db_destroy_site_e {
  /* A begin that read the round word without begun, before its CAS. */
  ARTS_DB_DESTROY_BEGIN_CAS,
  /* The round's end, between the home's removal from its route slot and the
   * give of its name. */
  ARTS_DB_DESTROY_END_BETWEEN,
};

#ifndef ARTS_DB_DESTROY_POINT
#define ARTS_DB_DESTROY_POINT(site, db) arts_sched_fuzz_point()
#endif

#ifdef ARTS_DEBUG_LANDING_BALANCE
/* The rounds this rank started: a winning begin's release increment, after
 * its outstanding increment; one release sequence across threads, which a
 * poller's acquire load reads. */
static _Atomic(uint64_t) g_rounds_started;
/* The rounds this rank started and has not ended: a relaxed increment at the
 * begin, a release decrement once the round's count is dropped (the finish
 * that ends it, or the teardown sweep's close); a poller acquire-loads it. */
static _Atomic(int64_t) g_rounds_outstanding;

uint64_t arts_db_destroy_rounds_started(void) {
  return atomic_load_explicit(&g_rounds_started, memory_order_acquire);
}
int64_t arts_db_destroy_rounds_outstanding(void) {
  return atomic_load_explicit(&g_rounds_outstanding, memory_order_acquire);
}
#endif

static inline void destroy_round_ended(void) {
#ifdef ARTS_DEBUG_LANDING_BALANCE
  (void)atomic_fetch_sub_explicit(&g_rounds_outstanding, 1,
                                  memory_order_release);
#endif
}

/* ===== the retired-home registry ======================================= */

#ifdef ARTS_RETIRED_HOME_REGISTRY
struct arts_db_retired_home_s {
  /* Plain: written by the list's own thread, and read by another thread only
   * after an edge from those writes: the EDT hand-off that follows them (the
   * probe) or the stopper's acquire of that thread's stop (the teardown).
   * The destructor never touches it. */
  struct arts_db_retired_home_s *next;
  /* The block the listed home is of.  Plain: written once, before the node is
   * linked, so every reader of the list is ordered after it by the edge that
   * shows it the node. */
  arts_guid_t guid;
  /* The home this node lists; the descriptor's destructor release-stores
   * NULL as its last access to the node, and the list's own thread
   * acquire-loads it before it frees a cleared node.  The probe and the
   * teardown load it relaxed, ordered by their own edges. */
  _Atomic(struct arts_db_s *) db;
};

/* One list head per runtime thread, allocated before any runtime thread
 * exists and kept while a node is live.  Each head is plain, under the same
 * three edges as a node's next. */
static struct arts_db_retired_home_s **g_retired_lists;
static unsigned int g_retired_list_count;

void arts_db_retired_home_registry_init(unsigned int threads) {
  g_retired_lists = (struct arts_db_retired_home_s **)arts_calloc(
      threads, sizeof(*g_retired_lists));
  g_retired_list_count = threads;
}

static void retired_home_prune_list(struct arts_db_retired_home_s **link) {
  while (*link != NULL) {
    struct arts_db_retired_home_s *n = *link;
    if (atomic_load_explicit(&n->db, memory_order_acquire) == NULL) {
      *link = n->next;
      arts_free(n);
    } else {
      link = &n->next;
    }
  }
}

static struct arts_db_retired_home_s **retired_home_own_list(void) {
  unsigned int t = arts_thread_info.thread_id;
  if (g_retired_lists == NULL || t >= g_retired_list_count) {
    ARTS_ERROR("a destroy round began on thread %u, outside the %u retired-"
               "home lists",
               t, g_retired_list_count);
  }
  return &g_retired_lists[t];
}

/* By the frame that begins the round, under its entry and round counts,
 * before its first notice. */
static void retired_home_register(struct arts_db_s *db) {
  struct arts_db_retired_home_s **head = retired_home_own_list();
  retired_home_prune_list(head);
  struct arts_db_retired_home_s *n =
      (struct arts_db_retired_home_s *)arts_malloc(sizeof(*n));
  atomic_init(&n->db, db);
  n->guid = db->cache.db_guid;
  n->next = *head;
  db->destroy_round.registry = n;
  *head = n;
}

void arts_db_retired_home_clear(struct arts_db_s *db) {
  struct arts_db_retired_home_s *n = db->destroy_round.registry;
  if (n != NULL) {
    atomic_store_explicit(&n->db, NULL, memory_order_release);
  }
}

void arts_db_retired_home_prune(void) {
  retired_home_prune_list(retired_home_own_list());
}

/* Names are reused once a round ends, so several listed homes can carry one
 * name: each earlier one still kept by a count after its round, and the home
 * of a later block under the name, retired in turn.  All count as named. */
struct arts_db_retired_home_probe_s
arts_db_retired_home_probe(unsigned int thread, arts_guid_t guid) {
  struct arts_db_retired_home_probe_s p = {0u, 0u, 0u};
  if (g_retired_lists == NULL || thread >= g_retired_list_count) {
    return p;
  }
  for (struct arts_db_retired_home_s *n = g_retired_lists[thread]; n != NULL;
       n = n->next) {
    p.nodes++;
    /* The listed home is never dereferenced: the caller holds no count of
     * it. */
    if (atomic_load_explicit(&n->db, memory_order_relaxed) == NULL) {
      p.cleared++;
    } else if (n->guid == guid) {
      p.named++;
    }
  }
  return p;
}

void arts_db_retired_home_walk(bool writes_shut_out,
                               struct arts_db_retired_walk_s *out) {
  out->live = 0u;
  out->swept.rounds = 0u;
  out->swept.cut_units = 0u;
  out->swept.tenure_pins = 0u;
  out->retained = 0u;
  if (g_retired_lists == NULL) {
    return;
  }
  for (unsigned int t = 0; t < g_retired_list_count; t++) {
    for (struct arts_db_retired_home_s *n = g_retired_lists[t]; n != NULL;
         n = n->next) {
      struct arts_db_s *db =
          atomic_load_explicit(&n->db, memory_order_relaxed);
      if (db == NULL) {
        continue;
      }
      out->live++;
      if (writes_shut_out) {
        arts_db_retired_home_sweep(db, &out->swept);
      }
      if (atomic_load_explicit(&n->db, memory_order_relaxed) != NULL) {
        out->retained++;
      }
    }
  }
}

void arts_db_retired_home_registry_reclaim(void) {
  if (g_retired_lists == NULL) {
    return;
  }
  bool live = false;
  for (unsigned int t = 0; t < g_retired_list_count; t++) {
    retired_home_prune_list(&g_retired_lists[t]);
    live = live || g_retired_lists[t] != NULL;
  }
  if (!live) {
    arts_free(g_retired_lists);
    g_retired_lists = NULL;
    g_retired_list_count = 0u;
  }
}
#endif /* ARTS_RETIRED_HOME_REGISTRY */

/* ===== the round ======================================================= */

void arts_db_destroy_round_init(struct arts_db_s *db) {
  atomic_init(&db->destroy_round.due, 0u);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  db->destroy_round.registry = NULL;
#endif
}

bool arts_db_destroy_begin(struct arts_db_s *db, uint32_t units) {
  assert(units != 0u && units <= ARTS_DB_ROUND_UNITS);
  /* Relaxed on both halves.  Every other write of due is an acq_rel RMW that
   * happens after this CAS through an edge of its own, so it reads this
   * CAS's value or a later one: the frame's own finish and its charges,
   * sequenced after it; a notice's answer, through the notice's delivery,
   * sent after its charge; the home rank's own closer, through owed on its
   * cache word, which the frame sets after it; EXCL·RETAIN's zero-count step,
   * through the mark's CAS on lock_state, sequenced after it.  A begin that
   * fails acts on nothing it read but its failure. */
  uint32_t cur =
      atomic_load_explicit(&db->destroy_round.due, memory_order_relaxed);
  do {
    if ((cur & ARTS_DB_ROUND_BEGUN) != 0u) {
      return false;
    }
    /* No unit is charged before the round begins. */
    assert(cur == 0u);
    ARTS_DB_DESTROY_POINT(ARTS_DB_DESTROY_BEGIN_CAS, db);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->destroy_round.due, &cur, cur + ARTS_DB_ROUND_BEGUN + units,
      memory_order_relaxed, memory_order_relaxed));
  /* The round's count, under the count the frame runs under. */
  arts_db_axis_take(db);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  retired_home_register(db);
#endif
#ifdef ARTS_DEBUG_LANDING_BALANCE
  (void)atomic_fetch_add_explicit(&g_rounds_outstanding, 1,
                                  memory_order_relaxed);
  (void)atomic_fetch_add_explicit(&g_rounds_started, 1u,
                                  memory_order_release);
#endif
  return true;
}

bool arts_db_destroy_retire(struct arts_db_s *db) {
  arts_shared_ptr_t cb = db->self_cb;
  arts_route_item_t *slot = (arts_route_item_t *)arts_shared_home(cb);
  bool live = arts_shared_tag(cb) == (uint64_t)db->cache.db_guid &&
              (slot == NULL || arts_shared_slot_holds(&slot->value, cb));
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_RETAIN)
  /* An order is out only for a request, and a request only for writers whose
   * releases a legal destroy follows. */
  assert(atomic_load_explicit(&db->kept_order, memory_order_relaxed) == NULL &&
         "a home retires with an order kept");
#endif
  /* Relaxed: every reader loads the tag after the acquire that pinned the
   * control block, and either value it reads is one the protocol copes
   * with. */
  arts_shared_set_tag(cb, arts_route_window_tag(db->cache.db_guid));
  return live;
}

uint64_t arts_db_destroy_charge(struct arts_db_s *db) {
  (void)atomic_fetch_add_explicit(&db->destroy_round.due, 1u,
                                  memory_order_acq_rel);
  return arts_db_token(db);
}

/* The arm's step at the round's end, before the drop.  Under INV·OWNER the
 * home holds no read then: a held read waits for the CONFIRM of a shipment
 * under way, which a legal destroy follows, and the drain that redirects it
 * comes before the answer of its request, which the requester's destroy
 * answer waits for, and so before the unit this end read. */
static inline void destroy_end_arm_step(struct arts_db_s *db) {
  (void)db;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  assert(arts_lf_stack_empty(&db->bounced) &&
         "a destroy round ends with a read held at the home");
#endif
}

void arts_db_destroy_finish(struct arts_db_s *db) {
  uint32_t was = atomic_fetch_sub_explicit(&db->destroy_round.due, 1u,
                                           memory_order_acq_rel);
  if (was != ARTS_DB_ROUND_BEGUN + 1u) {
    if ((was & ARTS_DB_ROUND_UNITS) == 0u) {
      ARTS_ERROR("the destroy round of the home at %p consumed a unit it did "
                 "not owe",
                 (void *)db);
    }
    return;
  }
  /* The round's end removes the home from its route slot, which it kept
   * from its retire on, and then gives the block's name back.  This step read
   * every earlier unit, and each rank retired its copy before a unit of its
   * own was consumed (the home before the frame's unit or, where the retire
   * has a unit, before that one; a roster rank before its answer), so every
   * retire under the name happens-before the removal and the give and,
   * through the allocator, the name's next issue; and every message of the
   * block a legal run can still send its home, a covered read request, was
   * answered before its rank's unit.  The removal's re-drive sends on what
   * parked on the slot by its own name.  The name is read before the drop,
   * which can be the descriptor's last use, and given before
   * destroy_round_ended, which publishes the end where
   * ARTS_DEBUG_LANDING_BALANCE counts the rounds. */
  assert(db->db_type == ARTS_DB && "a destroy round is a coherent block's");
  destroy_end_arm_step(db);
  arts_guid_t name = db->cache.db_guid;
  if (!arts_route_table_set_destroyed_if(name, db->self_cb)) {
    ARTS_ERROR("data block %lu: a destroyed block left its route slot before "
               "its round's end",
               (unsigned long)name);
  }
  ARTS_DB_DESTROY_POINT(ARTS_DB_DESTROY_END_BETWEEN, db);
  arts_db_axis_drop(db, 1u);
  arts_db_name_give(name);
  destroy_round_ended();
}

/* An answer's step for the read grants its notice cancelled, before its
 * unit's step: EXCL·RETAIN's step on the marked word's r, which the unit it
 * has yet to consume covers, and which retires the home when it takes the
 * word to zero counts; no other arm's notice cancels anything. */
static inline void destroy_answer_arm_step(struct arts_db_s *db,
                                           uint32_t cancelled) {
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  if (cancelled > 1u) {
    ARTS_ERROR("a destroy answer reports %u read grants cancelled on one "
               "rank, which holds at most one",
               cancelled);
  }
  if (cancelled == 1u) {
    arts_excl_answer_cancelled(db);
  }
#else
  (void)db;
  if (cancelled != 0u) {
    ARTS_ERROR("a destroy answer reports %u read grants cancelled on an arm "
               "whose notice cancels none",
               cancelled);
  }
#endif
}

void arts_handler_db_cache_destroy_ack(
    const struct arts_db_cache_destroy_args_s *a) {
  struct arts_db_s *db = arts_db_from_token(a->home_token, a->db_guid);
  destroy_answer_arm_step(db, a->cancelled);
  arts_db_destroy_finish(db);
}

/* ===== the retired-home sweep's per-home step ========================== */

void arts_db_retired_home_sweep(struct arts_db_s *db,
                                struct arts_db_retired_sweep_s *acc) {
  /* Every other thread stopped: the loads are relaxed.  Everything is read
   * before the first drop, which can be the descriptor's last.  A home whose
   * round is open is still in its route slot, which only the round's end
   * leaves: the sweep takes it out, with the install's count, and drops that
   * count with the round's. */
  arts_shared_ptr_t cb = db->self_cb;
  arts_guid_t name = db->cache.db_guid;
  uint32_t due =
      atomic_load_explicit(&db->destroy_round.due, memory_order_relaxed);
  uint32_t units = due & ARTS_DB_ROUND_UNITS;
  unsigned int rows = 0u;
#if !defined(ARTS_VALIDITY_FLUSH)
  rows = arts_db_home_open_rows(db);
#endif
  if (units != 0u) {
    if (!arts_route_table_sweep_take(cb)) {
      ARTS_ERROR("data block %lu: the retired-home walk found its destroy "
                 "round open and its route slot not holding it",
                 (unsigned long)name);
    }
    atomic_store_explicit(&db->destroy_round.due, due & ARTS_DB_ROUND_BEGUN,
                          memory_order_relaxed);
    acc->rounds++;
    acc->cut_units += units;
    arts_shared_ptr_t install = cb;
    arts_shared_release(&install);
    arts_shared_ptr_t h = cb;
    arts_shared_release(&h);
    destroy_round_ended();
  }
  for (unsigned int i = 0; i < rows; i++) {
    arts_shared_ptr_t h = cb;
    arts_shared_release(&h);
    acc->tenure_pins++;
  }
}

#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
/* A destroy whose begin finds the round begun, open or ended: a second
 * destroy, which a descriptor it still holds or resolves reaches. */
void arts_db_destroy_second(arts_guid_t db_guid) {
  ARTS_ERROR("data block %lu: a second destroy of the block, on rank %u",
             (unsigned long)db_guid, arts_global_rank_id);
}
#endif
