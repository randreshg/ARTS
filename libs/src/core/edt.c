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
**                                     for the                               **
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
#include "arts/edt.h"
#include "arts/db.h"
#include "arts/utils/malloc.h"

#include <assert.h>
#include <stdalign.h>
#include <stddef.h>
#include <string.h>

#include "arts/edt_context.h" /* arts_current_edt + run-start/end ctx hooks */
#include "arts/edt_queue.h"   /* each operation's admission */
#include "arts/edt_steal.h"
#include "arts/event.h"       /* arts_event_create_held, arts_event_*_on */
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"   /* outbound send helpers */
#include "arts/transport/protocol.h" /* wire packet structs */
#include "arts/utils/shared.h" /* arts_shared_ptr_t, get/release */

#ifdef ARTS_USE_GPU
#include "arts/gpu/gpu_internal.h"
#endif

/* Per-worker EDT-execution context (arts_current_edt, created-DB tracking)
 * lives in edt_context.c.
 * edt.c reads `arts_current_edt` directly and calls the run-start/run-end
 * context hooks below via that header. */

/*
 * arts_edt_deleter — shared_t deleter.
 *
 * Runs at the cb's last release.  Mirrors the DB pattern (the DB deleter ->
 * arts_db_free): delegates to arts_edt_free, which is the canonical
 * struct-free path.
 */
/* canonical struct-free path; sole caller is arts_edt_deleter in this TU. */
static void arts_edt_free(struct arts_edt_s *edt);

/* cb deleter (route_table deleter-by-kind for ARTS_GUID_EDT).  External
 * linkage so route_table.c can reference it directly. */
void arts_edt_deleter(void *self) { arts_edt_free((struct arts_edt_s *)self); }

/* Publish the EDT cb deleter into the route_table's per-kind table at startup
 * (decoupled registration — see arts_route_table_register_deleter). */
__attribute__((constructor)) static void arts_edt_register_cb_deleter(void) {
  arts_route_table_register_deleter(ARTS_GUID_EDT, arts_edt_deleter);
}

#ifdef ARTS_DEBUG_TEARDOWN
bool arts_edt_admitted(arts_shared_ptr_t h) {
  if (h == NULL || arts_shared_deleter(h) != arts_edt_deleter) {
    return false;
  }
  const struct arts_edt_s *edt = (const struct arts_edt_s *)arts_shared_get(h);
  return atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) == 0u;
}
#endif

/* The engine's create args for an EDT received off the wire: the args header,
 * the blob packet, the EDT image, contiguous.  Images that fit are composed on
 * the stack. */
#define EDT_CREATE_ARGS_INLINE 1024

/* The home's judgement of the worker an arriving creation names (the word of
 * its image: the number plus one, 0 for none).  Made here, once, before the
 * engine may park the creation behind its GUID's live EDT. */
static void
edt_judge_arrival(const struct arts_msg_object_blob_packet_s *packet,
                  const void *edt) {
  uint16_t word;
  memcpy(&word, (const char *)edt + offsetof(struct arts_edt_s, worker),
         sizeof(word));
  if (ARTS_UNLIKELY(word > arts_node_info.worker_thread_count)) {
    ARTS_ERROR("EDT[Guid:%lu], created by rank %u, names worker %u, but its "
               "rank %u has %u worker(s), numbered from 0",
               (unsigned long)packet->guid, packet->header.rank, word - 1u,
               arts_global_rank_id, arts_node_info.worker_thread_count);
  }
}

void arts_edt_create_enter(const struct arts_msg_object_blob_packet_s *packet,
                           const void *edt, uint32_t edt_size) {
  edt_judge_arrival(packet, edt);
  struct arts_ooo_args_create_blob_s a = {
      .size = (uint32_t)sizeof(*packet) + edt_size};
  uint32_t args_size = (uint32_t)sizeof(a) + a.size;
  /* alignas: the spelling C11 (<stdalign.h>) and C++ share, as this file is
   * also compiled as C++. */
  alignas(uint64_t) unsigned char inline_args[EDT_CREATE_ARGS_INLINE];
  unsigned char *args = args_size <= sizeof(inline_args)
                            ? inline_args
                            : (unsigned char *)arts_malloc(args_size);
  memcpy(args, &a, sizeof(a));
  memcpy(args + sizeof(a), packet, sizeof(*packet));
  memcpy(args + sizeof(a) + sizeof(*packet), edt, edt_size);
  if (ARTS_UNLIKELY(arts_node_info.edt_steal)) {
    args[sizeof(a) + sizeof(*packet) + offsetof(struct arts_edt_s, move)] |=
        ARTS_EDT_MOVE_FROM_AWAY;
  }
  arts_ooo_dispatch_or_defer_guid(packet->guid, OOO_EDT_CREATE, args,
                                  args_size);
  if (args != inline_args) {
    arts_free(args);
  }
}

static_assert(sizeof(struct arts_edt_s) +
                      (ARTS_EDT_GIFT_SLOTS_MAX *
                       (sizeof(arts_edt_dep_t) +
                        sizeof(struct arts_msg_move_right_s))) <=
                  ARTS_NET_MSG_MAX / 2u,
              "an EDT of the most slots a gift has fits a control message");

/* Clears one member in an EDT's image, which may lie at any 8-byte bound and so
 * is never accessed as the struct. */
#define EDT_IMAGE_CLEAR(image, member)                                         \
  memset((image) + offsetof(struct arts_edt_s, member), 0,                     \
         sizeof(((const struct arts_edt_s *)0)->member))

void arts_edt_image_compose(const struct arts_edt_s *edt, void *out) {
  assert(edt->edt_type == ARTS_EDT_CPU && edt->worker == 0u);
  assert((edt->move & (ARTS_EDT_MOVE_PINNED | ARTS_EDT_MOVE_GIVEN)) == 0u);
  assert(edt->depc <= ARTS_EDT_GIFT_SLOTS_MAX);
  assert(atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) == 0u);
  unsigned char *image = (unsigned char *)out;
  memcpy(image, (const void *)edt, arts_edt_total_size(edt));
  EDT_IMAGE_CLEAR(image, self_cb);
  EDT_IMAGE_CLEAR(image, group_ref);
  EDT_IMAGE_CLEAR(image, q);
  EDT_IMAGE_CLEAR(image, dep_acq);
  EDT_IMAGE_CLEAR(image, rw_sorted);
  EDT_IMAGE_CLEAR(image, worker_link);
  /* A slot that carries a pointer reads as resolved, and the taker would owe it
   * nothing. */
  unsigned char *dep = image + sizeof(struct arts_edt_s) +
                       ((size_t)edt->paramc * sizeof(uint64_t));
  for (uint32_t i = 0; i < edt->depc; i++) {
    memset(dep + (i * sizeof(arts_edt_dep_t)) + offsetof(arts_edt_dep_t, ptr),
           0, sizeof(((const arts_edt_dep_t *)0)->ptr));
  }
  image[offsetof(struct arts_edt_s, move)] =
      (unsigned char)((edt->move | ARTS_EDT_MOVE_GIVEN) &
                      ~(unsigned int)ARTS_EDT_MOVE_FROM_AWAY);
}

#ifndef NDEBUG
/* Whether a slot of the EDT keeps a count here, which would never end. */
static bool edt_slot_counts(const struct arts_edt_s *edt) {
  for (uint32_t i = 0; edt->dep_acq != NULL && i < edt->depc; i++) {
    const struct arts_dep_acq_s *rec = &edt->dep_acq[i];
    if (rec->own_copy || rec->pin != NULL || rec->ptr != NULL) {
      return true;
    }
  }
  return false;
}
#endif

void arts_edt_give_up(struct arts_edt_s *edt) {
  assert(!edt_slot_counts(edt) && edt->q == NULL);
  assert((edt->move & (ARTS_EDT_MOVE_PINNED | ARTS_EDT_MOVE_GIVEN)) == 0u);
  /* Read before the retire, as a run's end does: the reference it names is what
   * keeps the EDT, and so the last thing dropped. */
  arts_shared_ptr_t runnable = edt->self_cb;
  arts_edt_delete(edt);
  arts_net_held_edt_returned();
  arts_shared_release(&runnable);
}

/* An EDT create's install or send, with what it needs at its turn: the built
 * object, the create's until the engine installs it or the send takes it, and
 * the fresh reservation of a minted GUID (NULL for a GUID the caller named). */
struct edt_install_s {
  struct arts_edt_s *edt;
  arts_route_item_t *slot;
  arts_guid_t guid;
  unsigned int rank;
};
static_assert(sizeof(struct edt_install_s) <= ARTS_EDT_QUEUE_ARGS,
              "an EDT create's install fits a queued operation");

/* Its own code takes everything from its arguments; the engine it enters runs
 * on the thread that runs the frame, the caller at the call or the holder of
 * the creating EDT's queue at its turn, and uses that thread's own state as
 * any handler's dispatch does. */
static inline void edt_install(struct arts_edt_s *edt, arts_route_item_t *slot,
                               arts_guid_t guid, unsigned int rank) {
  if (rank != arts_global_rank_id) {
    arts_send_object_blob(rank, guid, (void *)edt,
                          (unsigned int)arts_edt_total_size(edt),
                          MSG_EDT_CREATE, arts_free);
    return;
  }
  /* The engine installs this very object; it is the create's until then. */
  struct arts_ooo_args_create_local_s a = {
      .size = ARTS_OOO_CREATE_ADOPT, .guid = guid, .descriptor = edt};
  if (slot != NULL) {
    arts_ooo_dispatch_or_defer(slot, NULL, OOO_EDT_CREATE, guid, &a, sizeof(a));
  } else {
    arts_ooo_dispatch_or_defer_guid(guid, OOO_EDT_CREATE, &a, sizeof(a));
  }
}

static void edt_install_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct edt_install_s in;
  memcpy(&in, args, sizeof(in));
  edt_install(in.edt, in.slot, in.guid, in.rank);
}

static ARTS_ATTRIBUTE(__noinline__) void edt_install_queued(
    struct arts_edt_queue_s *q, struct arts_edt_s *edt, arts_route_item_t *slot,
    arts_guid_t guid, unsigned int rank) {
  struct edt_install_s in = {
      .edt = edt, .slot = slot, .guid = guid, .rank = rank};
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_SYNC_OP, guid, edt_install_run, &in,
                       sizeof(in));
}

static inline void edt_count_depth(uint32_t depth) {
  if (depth == 0u) {
    INCREMENT_NUM_EDT_DEPTH_0_BY(1);
  } else if (depth == 1u) {
    INCREMENT_NUM_EDT_DEPTH_1_BY(1);
  } else if (depth == 2u) {
    INCREMENT_NUM_EDT_DEPTH_2_BY(1);
  } else if (depth == 3u) {
    INCREMENT_NUM_EDT_DEPTH_3_BY(1);
  } else if (depth < 8u) {
    INCREMENT_NUM_EDT_DEPTH_4_7_BY(1);
  } else if (depth < 16u) {
    INCREMENT_NUM_EDT_DEPTH_8_15_BY(1);
  } else {
    INCREMENT_NUM_EDT_DEPTH_16_UP_BY(1);
  }
  RAISE_NUM_EDT_MAX_DEPTH_TO(depth);
}

/* Hold a satisfy back until the running EDT `self`, a GPU wrapper, has drained
 * its device invalidations: on the wrapper's own slot, which replays it
 * then. */
static void edt_hold_satisfy(const struct arts_edt_s *self,
                             arts_guid_t edt_guid, uint32_t slot,
                             arts_guid_t data_guid,
                             arts_db_access_mode_t mode) {
  struct arts_ooo_args_edt_satisfy_s a = {
      .edt_guid = edt_guid, .data_guid = data_guid, .slot = slot, .mode = mode};
  arts_ooo_push_guid(self->guid, OOO_EDT_SATISFY_SLOT, &a, sizeof(a));
}

/* Does an entry of a creation's depv give its slot?  In DB_MODE_NULL it does
 * not; in any other mode it is a satisfaction, and held to one's modes. */
static bool edt_dep_given(arts_guid_t edt, uint32_t slot, arts_guid_t word,
                          arts_db_access_mode_t mode) {
  if (arts_db_mode_satisfies(mode)) {
    return true;
  }
  if (mode != DB_MODE_NULL) {
    arts_edt_refuse_mode("arts_edt_create", edt, slot, word, mode);
  }
  return false;
}

/* The one read of a creation's `depv`, made while the EDT is still the
 * create's alone: each given word goes into the EDT's own slot, as a satisfy
 * would write it, whatever its bits.  A slot not given stays zero, which is a
 * slot that holds nothing, and is what a later satisfaction is written over.
 * Returns the slots left open. */
static ARTS_ATTRIBUTE(__noinline__) uint32_t
    edt_take_depv(struct arts_edt_s *edt, const arts_edt_dep_t *depv) {
  const uint32_t depc = edt->depc;
  arts_edt_dep_t *dep = (arts_edt_dep_t *)arts_get_depv(edt);
  uint32_t owed = depc;
  for (uint32_t i = 0; i < depc; i++) {
    const arts_edt_dep_t given = {.guid = depv[i].guid, .mode = depv[i].mode};
    if (edt_dep_given(edt->guid, i, given.guid, given.mode)) {
      dep[i] = given;
      owed--;
    }
  }
  return owed;
}

/* An EDT's size is the PROGRAM's choice.  One for another rank travels in one
 * control message, which bounds it; one for this rank is held to what 32 bits
 * count.  An EDT past its bound ends the run before anything is allocated. */
#define EDT_MESSAGE_SPACE_MAX                                                  \
  (ARTS_NET_MSG_MAX - sizeof(struct arts_msg_object_blob_packet_s))
static_assert(ARTS_NET_MSG_MAX <= UINT32_MAX,
              "a message's bound is the smaller of the two");
static ARTS_ATTRIBUTE(__noinline__)
    ARTS_ATTRIBUTE(__cold__) void edt_judge_size(unsigned int rank,
                                                 arts_guid_t guid,
                                                 uint32_t paramc, uint32_t depc,
                                                 size_t edt_space) {
  if (rank != arts_global_rank_id) {
    ARTS_ERROR(
        "EDT[Guid:%lu] paramc=%u depc=%u serializes to %llu bytes, "
        "over the %llu-byte control-message bound",
        guid, paramc, depc,
        (unsigned long long)(sizeof(struct arts_msg_object_blob_packet_s) +
                             edt_space),
        (unsigned long long)ARTS_NET_MSG_MAX);
  } else if (edt_space > UINT32_MAX) {
    ARTS_ERROR("EDT[Guid:%lu] paramc=%u depc=%u takes %llu bytes, over the "
               "%u-byte bound of an EDT",
               guid, paramc, depc, (unsigned long long)edt_space, UINT32_MAX);
  }
}

/* Whether a creation with no placement preference falls under the node's
 * rotation: while its creator's depth is below nohint_edt_spread_depth. */
static inline bool edt_spreads(const struct arts_edt_s *creator) {
  return (creator != NULL ? creator->depth : 0u) <
         arts_node_info.nohint_edt_spread_depth;
}

/* The words of an EDT that its hint may change: its `depth` and its
 * `worker`. */
struct edt_hinted_s {
  uint32_t depth;
  uint16_t worker;
};

/* A worker's number is judged by the rank that has the workers, since ranks
 * may have different numbers of them: here for an EDT homed here, and by its
 * home, when the creation arrives (edt_judge_arrival), for another.  A number
 * no EDT can hold is judged here whatever the home. */
static void edt_judge_worker(unsigned int rank, const arts_edt_hint_t *hint) {
  if (hint->worker == ARTS_HINT_ANY_WORKER) {
    return;
  }
  if (hint->worker >= ARTS_EDT_WORKER_LIMIT) {
    ARTS_ERROR("arts_edt_create: the hint names worker %u, but no rank has a "
               "worker numbered %u or above",
               hint->worker, (unsigned int)ARTS_EDT_WORKER_LIMIT);
  }
  if (rank == arts_global_rank_id &&
      hint->worker >= arts_node_info.worker_thread_count) {
    ARTS_ERROR("arts_edt_create: the hint names worker %u, but rank %u has "
               "%u worker(s), numbered from 0",
               hint->worker, rank, arts_node_info.worker_thread_count);
  }
}

/* A creation whose hint names a worker or keeps its creator's depth; the
 * judgement comes before anything of the creation is made. */
static ARTS_ATTRIBUTE(__noinline__) struct edt_hinted_s
    edt_take_hinted(struct edt_hinted_s h, const struct arts_edt_s *creator,
                    unsigned int rank, const arts_edt_hint_t *hint) {
  edt_judge_worker(rank, hint);
  if (hint->worker != ARTS_HINT_ANY_WORKER) {
    h.worker = (uint16_t)(hint->worker + 1u);
  }
  if (hint->same_depth) {
    h.depth = creator != NULL ? creator->depth : 0u;
    INCREMENT_NUM_EDT_CREATE_SAME_DEPTH_BY(1);
  }
  return h;
}

/* The move byte of an EDT as its creation builds it: one that names a worker,
 * one under a GUID the caller named, a GPU EDT and one created outside any EDT
 * (main_edt) never leave their rank. */
static ARTS_ATTRIBUTE(__noinline__) uint8_t
    edt_move_at_create(const struct arts_edt_s *edt,
                       const struct arts_edt_s *creator, bool minted) {
  unsigned int move = 0u;
  if (edt->worker != 0u || !minted || edt->edt_type != ARTS_EDT_CPU ||
      creator == NULL) {
    move |= ARTS_EDT_MOVE_PINNED;
  }
  if (creator == NULL) {
    move |= ARTS_EDT_MOVE_MAIN;
  }
  return (uint8_t)move;
}

/*
 * arts_edt_create_core — build an EDT (header + paramv + depv), assign its
 * GUID, copy its parameters and join its group, then hand it to its
 * home: a remote home receives the serialized image; on the local home the
 * built object itself enters the OoO engine, where the OOO_EDT_CREATE body
 * installs it (or parks it behind a live occupant of the GUID).  The hand-off
 * is a synchronizing operation of the creating EDT on the new GUID; the rest,
 * the group's join INCR included, runs at the call.
 *
 * `depv`, when given, holds an entry a slot and is read once, here, before the
 * hand-off (edt_take_depv): the hand-off is where the EDT can first run, and
 * the array may lie in a block the EDT writes.  A given word is written into
 * the object's depv and left out of depc_needed while the object is still the
 * create's alone, so it reaches the home with the object (its image, on another
 * rank) and no satisfy names the EDT for it.
 *
 * `hint` is read before the hand-off, its worker before anything else is done;
 * the caller has settled the GUID and the rank, which it reads again only to
 * count a creation with no placement preference.
 */
bool arts_edt_create_core(struct arts_edt_s *edt, arts_guid_kind_t guid_kind,
                          arts_guid_t *guid, unsigned int rank,
                          size_t edt_space, arts_edt_t func_ptr,
                          uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, const arts_edt_dep_t *depv,
                          const arts_edt_hint_t *hint) {
  /* The worker comes first: one out of range ends the run before the creation
   * has made anything. */
  const struct arts_edt_s *creator = arts_current_edt;
  struct edt_hinted_s hinted = {0u, 0u};
  if (creator != NULL) {
    hinted.depth =
        creator->depth + (creator->depth < UINT32_MAX - 1u ? 1u : 0u);
  }
  if (ARTS_UNLIKELY(hint->worker != ARTS_HINT_ANY_WORKER || hint->same_depth)) {
    hinted = edt_take_hinted(hinted, creator, rank, hint);
  }
  if (*guid != NULL_GUID && arts_guid_get_kind(*guid) != guid_kind) {
    ARTS_ERROR("arts_edt_create: GUID %lu cannot name an EDT: its kind is %u, "
               "and an EDT is created under an EDT GUID or NULL_GUID",
               (unsigned long)*guid, (unsigned int)arts_guid_get_kind(*guid));
  }
  bool minted = *guid == NULL_GUID;
  if (minted) {
    *guid = arts_guid_create_for_rank(rank, guid_kind);
  }

  if (edt_space > EDT_MESSAGE_SPACE_MAX) {
    edt_judge_size(rank, *guid, paramc, depc, edt_space);
  }

  if (!edt) {
    edt = (struct arts_edt_s *)arts_calloc_aligned(1, edt_space,
                                                 ARTS_CACHE_LINE_SIZE);
  }
  if (!edt) {
    ARTS_ERROR("EDT allocation failed (size=%zu)", edt_space);
  }

  /* lifecycle/deleter handled by the route_table cb (deleter-by-kind) on
   * install.  The only per-object shared field is self_cb (a non-owning alias
   * to that cb): zero-initialised here (calloc / left NULL on a caller-provided
   * buffer) and armed by the create body from its install handle.  The kind
   * is the EDT's, which the create body passes to the install; total size from
   * arts_edt_total_size(paramc/depc) — no per-object header stores them. */
  edt->guid = *guid;

  edt->depth = hinted.depth;
  edt->worker = hinted.worker;
  edt->id = hint->id;
  if (ARTS_UNLIKELY(arts_node_info.edt_steal)) {
    edt->move = edt_move_at_create(edt, creator, minted);
  }
  edt->func_ptr = func_ptr;
  edt->depc = depc;
  edt->paramc = paramc;
  uint32_t owed = depc;
  if (depv != NULL) {
    owed = edt_take_depv(edt, depv);
  }
  atomic_store_explicit(&edt->depc_needed, owed, memory_order_relaxed);

  /* Determine group for this EDT.
   *
   * A group is a simple latch the program creates; an EDT joins one by
   * passing it in hint.group, otherwise it inherits the caller's current
   * group (transitive membership).  Either way the EDT INCRs the group at
   * create and DECRs it on completion (in arts_unset_thread_local_edt_info),
   * both through one reference to the group found here: the running EDT's
   * own (`arts_current_edt`, the thread-local
   * arts_set/unset_thread_local_edt_info maintain), borrowed for the call,
   * when the group is its group; otherwise a lookup of the hint's group,
   * counted (`looked`).  A member homed here keeps a reference of its
   * own, a copy of the borrowed one or the looked-up count itself; a member
   * homed on another rank keeps none (its image ships group_ref NULL). */
  const arts_guid_t hint_group = hint->group;
  arts_guid_t parent_group;
  arts_shared_ptr_t group = NULL;
  arts_shared_ptr_t looked = NULL;
  if (hint_group != NULL_GUID) {
#ifndef NDEBUG
    /* The join INCR must be local: an INCR shipped to another rank's group is
     * not ordered against the member's completion DECR. */
    if (arts_guid_get_rank(hint_group) != arts_global_rank_id) {
      ARTS_ERROR("EDT create names group %lu homed on rank %u; a group "
                 "in hint.group must be homed on the creating rank %u "
                 "(create it here or inherit the current group)",
                 (unsigned long)hint_group,
                 arts_guid_get_rank(hint_group), arts_global_rank_id);
    }
#endif
    parent_group = hint_group;
    if (arts_current_edt && arts_current_edt->group == parent_group) {
      group = arts_current_edt->group_ref;
    } else if (arts_guid_get_rank(parent_group) == arts_global_rank_id) {
      looked = arts_route_table_lookup_event(parent_group);
      group = looked;
    }
  } else if (arts_current_edt) {
    parent_group = arts_current_edt->group;
    group = arts_current_edt->group_ref;
  } else {
    parent_group = NULL_GUID;
  }
  edt->group = parent_group;
  if (parent_group != NULL_GUID) {
    /* Join/inherit: INCR completes before the new EDT can reach its own DECR
     * (which runs only after the EDT executes — strictly later in this
     * thread), except under a GPU wrapper with invalidations outstanding:
     * there the INCR is held back until the wrapper's drain and goes by GUID,
     * so the member's DECR can overtake it.  The member's reference is taken
     * all the same.  The INCR asks no admission: one that runs before its
     * turn only delays a fire, and the creator lowers a group's latch only
     * after its last direct create of a member (the group's contract; its own
     * end's DECR follows its body), so no queued operation of the creator
     * lowers this latch first. */
    arts_event_satisfy_slot_on(group, parent_group, NULL_GUID,
                               ARTS_EVENT_LATCH_INCR_SLOT);
  }
  if (rank == arts_global_rank_id) {
    edt->group_ref = looked != NULL ? looked : arts_shared_copy(group);
  } else {
    edt->group_ref = NULL;
    arts_shared_release(&looked);
  }
  /* Completion event (per-EDT result channel): never inherited — it belongs to
   * this EDT only.  The run path satisfies it with the EDT's returned GUID
   * after the EDT's data-block releases. */
  edt->completion_event = hint->completion_event;

  /* Copy inline parameter values into the EDT's trailing storage.
   * Layout: [<edt header> | paramv[paramc] | depv[depc]].
   *
   * The header size depends on the EDT subtype: a GPU EDT embeds extra
   * scheduling metadata (grid/block/...) between the base header and the
   * trailing paramv region.  The paramv base must therefore use the SAME
   * subtype-aware offset that arts_get_depv uses to locate depv, otherwise
   * the copy lands on top of that metadata (corrupting grid/block) and the
   * runtime reads params from the wrong place. */
  if (paramc) {
    unsigned int offset = sizeof(struct arts_edt_s);
#ifdef ARTS_USE_GPU
    if (edt->edt_type == ARTS_EDT_GPU) {
      offset = sizeof(arts_gpu_edt_t);
    }
#endif
    ARTS_DEBUG("EDT paramv copy: edt=%p offset=%u paramc=%u depc=%u "
               "edt_space=%zu dep_size=%zu",
               (void *)edt, offset, paramc, depc, edt_space,
               depc * sizeof(arts_edt_dep_t));
    char *tmp = (char *)edt + offset;
    memcpy(tmp, paramv, sizeof(uint64_t) * paramc);
  }

  ARTS_INFO("EDT create [Guid:%lu, Depc:%u, Route:%u, FuncPtr:%p]", *guid,
            edt->depc, rank, (void *)func_ptr);

  /* Counted before the EDT can be seen, so a record taken at an end it causes
   * includes the create. */
  INCREMENT_NUM_EDT_CREATE_BY(1);
  INCREMENT_NUM_EDT_SLOT_BY(depc);
  if (rank != arts_global_rank_id) {
    INCREMENT_NUM_EDT_CREATE_REMOTE_BY(1);
  }
  if (minted && hint->rank == ARTS_HINT_ANY_RANK) {
    if (edt_spreads(creator)) {
      INCREMENT_NUM_EDT_CREATE_SPREAD_BY(1);
    } else {
      INCREMENT_NUM_EDT_CREATE_LOCAL_BY(1);
    }
  }
  edt_count_depth(edt->depth);
  struct arts_edt_queue_s *q = creator != NULL ? creator->q : NULL;
  if (rank != arts_global_rank_id) {
    /* Remote EDT: serialise and send to the target node. */
    ARTS_INFO("EDT[Guid:%lu] remote move to rank %u", *guid, rank);
    if (q != NULL) {
      edt_install_queued(q, edt, NULL, *guid, rank);
    } else {
      arts_send_object_blob(rank, *guid, (void *)edt,
                            (unsigned int)arts_edt_total_size(edt),
                            MSG_EDT_CREATE, arts_free);
    }
  } else {
    /* The engine installs this very object; it is the create's until then. */
    struct arts_ooo_args_create_local_s a = {
        .size = ARTS_OOO_CREATE_ADOPT, .guid = *guid, .descriptor = edt};
    if (minted) {
      /* Minted above and named to no one yet: reserved before the caller
       * learns the GUID, even when the install takes its turn later. */
      arts_route_item_t *slot;
      arts_route_table_reserve_fresh(*guid, &slot);
      if (q != NULL) {
        edt_install_queued(q, edt, slot, *guid, rank);
      } else {
        arts_ooo_dispatch_or_defer(slot, NULL, OOO_EDT_CREATE, *guid, &a,
                                   sizeof(a));
      }
    } else if (q != NULL) {
      edt_install_queued(q, edt, NULL, *guid, rank);
    } else {
      arts_ooo_dispatch_or_defer_guid(*guid, OOO_EDT_CREATE, &a, sizeof(a));
    }
  }
  return true;
}

static ARTS_ALWAYS_INLINE arts_guid_t edt_create(
    arts_edt_t func_ptr, uint32_t paramc, const uint64_t *paramv, uint32_t depc,
    const arts_edt_dep_t *depv, const arts_edt_hint_t *hint) {
  /* A NULL hint is ARTS_EDT_HINT_DEFAULTS but for the rank.  The optional
   * fields follow the documented precedence:
   *   - if .guid != NULL_GUID, the GUID's home overrides .rank
   *   - if .rank == ARTS_HINT_ANY_RANK (or hint itself is NULL), the rank is
   *     selected below by the creator's depth rather than taken from .rank
   *   - if .group == NULL_GUID, the EDT inherits the caller's current
   *     group (handled inside arts_edt_create_core). */
  static const arts_edt_hint_t none = {.rank = ARTS_HINT_ANY_RANK,
                                       .worker = ARTS_HINT_ANY_WORKER,
                                       .guid = NULL_GUID};
  if (hint == NULL) {
    hint = &none;
  }

  arts_guid_t guid = hint->guid;
  if (ARTS_UNLIKELY(hint->worker != ARTS_HINT_ANY_WORKER &&
                    hint->rank == ARTS_HINT_ANY_RANK && guid == NULL_GUID)) {
    ARTS_ERROR("arts_edt_create: the hint names worker %u but no rank: a "
               "worker is one of a named rank",
               hint->worker);
  }
  unsigned int rank;
  if (guid != NULL_GUID) {
    rank = arts_guid_get_rank(guid);
  } else if (hint->rank == ARTS_HINT_ANY_RANK) {
    /* The node's rotation while the creator's depth is below
     * nohint_edt_spread_depth and the node has another rank, the creating rank
     * otherwise; the rotation is untouched then. */
    if (arts_global_rank_count > 1u && edt_spreads(arts_current_edt)) {
      const unsigned int turn = atomic_fetch_add_explicit(
          &arts_node_info.edt_rr_route, 1U, memory_order_relaxed);
      rank = arts_node_info.edt_round[turn % arts_node_info.edt_round_len];
    } else {
      rank = arts_global_rank_id;
    }
  } else if (hint->rank != ARTS_HINT_CURRENT_RANK) {
    rank = hint->rank;
  } else {
    rank = arts_global_rank_id;
  }

  const size_t edt_space = sizeof(struct arts_edt_s) +
                           (paramc * sizeof(uint64_t)) +
                           (depc * sizeof(arts_edt_dep_t));
  bool ok = arts_edt_create_core(NULL, ARTS_GUID_EDT, &guid, rank, edt_space,
                                 func_ptr, paramc, paramv, depc, depv, hint);
  return ok ? guid : NULL_GUID;
}

/* A create whose creator, a GPU wrapper, holds its satisfies back until its
 * device invalidations have drained: the given words are held with them, from
 * a copy, since the array may not be read once the EDT can run. */
static ARTS_ATTRIBUTE(__noinline__) arts_guid_t
    edt_create_held(arts_edt_t func_ptr, uint32_t paramc,
                    const uint64_t *paramv, uint32_t depc,
                    const arts_edt_dep_t *depv, const arts_edt_hint_t *hint) {
  if (hint != NULL) {
    const unsigned int rank =
        hint->guid != NULL_GUID ? arts_guid_get_rank(hint->guid) : hint->rank;
    edt_judge_worker(
        rank == ARTS_HINT_CURRENT_RANK ? arts_global_rank_id : rank, hint);
  }
  arts_edt_dep_t *given =
      (arts_edt_dep_t *)arts_malloc((size_t)depc * sizeof(*given));
  for (uint32_t i = 0; i < depc; i++) {
    given[i] = depv[i];
    (void)edt_dep_given(NULL_GUID, i, given[i].guid, given[i].mode);
  }
  const arts_guid_t guid =
      edt_create(func_ptr, paramc, paramv, depc, NULL, hint);
  for (uint32_t i = 0; i < depc; i++) {
    if (given[i].mode != DB_MODE_NULL) {
      edt_hold_satisfy(arts_current_edt, guid, i, given[i].guid, given[i].mode);
    }
  }
  arts_free(given);
  return guid;
}

arts_guid_t arts_edt_create(arts_edt_t func_ptr, uint32_t paramc,
                            const uint64_t *paramv, uint32_t depc,
                            const arts_edt_dep_t *depv,
                            const arts_edt_hint_t *hint) {
  TIME_EDT_CREATE_START();
  const bool held = depv != NULL && depc != 0u && arts_current_edt != NULL &&
                    arts_current_edt->invalidate_count > 0;
  const arts_guid_t guid =
      held ? edt_create_held(func_ptr, paramc, paramv, depc, depv, hint)
           : edt_create(func_ptr, paramc, paramv, depc, depv, hint);
  TIME_EDT_CREATE_STOP();
  return guid;
}

/* Register the running EDT's result GUID — delivered as the payload when the
 * run path satisfies the EDT's completion_event after its data-block releases.
 * `arts_current_edt` is the worker thread-local; outside a running EDT this is
 * a documented no-op. */
void arts_edt_set_result(arts_guid_t result_guid) {
  if (arts_current_edt) {
    arts_current_edt->result = result_guid;
  }
}

static void arts_edt_free(struct arts_edt_s *edt) {
  /* The acquire record and the walk's order that shares its allocation,
   * allocated once when the acquire phase begins (NULL if the EDT never
   * reached it).  Freeing here — the single canonical struct-free — covers
   * every lifetime end (run completion, cancel, destroy) with no double
   * free.  The group reference goes here too, after every frame that borrowed
   * it (the body, the completion's or a destroy's DECR) has dropped its count
   * on the EDT.  So does the queue block (NULL for an EDT that never cut):
   * until the EDT's last count, which the queue's FINAL put-down or a record's
   * continuation may drop, a closer holding a count may still claim it. */
  arts_shared_release(&edt->group_ref);
  if (edt->q != NULL) {
    arts_edt_queue_free(edt->q);
  }
  arts_free(edt->dep_acq);
  arts_free(edt);
}

/* Retire a completed EDT's GUID by identity: only this EDT's own cb, since
 * under label reuse the slot may already hold the next generation.  A
 * concurrent retire holding the slot is waited out rather than missed: a
 * missed retire would leave the completed EDT installed and park the next
 * create for good.  The detach drops the
 * install ref, so the deleter (arts_edt_deleter -> arts_edt_free) runs at the
 * last release; `edt` stays dereferenceable after the call only while the
 * caller holds its own reference (the run path's runnable-phase ref), which
 * is also the count self_cb is borrowed under. */
void arts_edt_delete(struct arts_edt_s *edt) {
  ARTS_INFO("EDT delete [Guid:%lu, Depc:%u, DepcNeeded:%u] on rank %u",
            edt->guid, edt->depc,
            atomic_load_explicit(&edt->depc_needed, memory_order_relaxed),
            arts_global_rank_id);
  (void)arts_ooo_retire(edt->guid, edt->self_cb);
}

/* The OoO body of OOO_EDT_DESTROY (g_ooo_table).  The EDT is installed and
 * held by its caller.  OCR restricts ocrEdtDestroy to
 * pre-runnable EDTs (depc_needed > 0); destroying a runnable/queued/running EDT
 * is UB: skipped where the EDT is, and parked under its GUID once it was given
 * to another rank.  The retire names the EDT's own cb, so it fails when
 * the EDT's own completion retired it first.  A destroyed EDT never
 * completes, so the destroy that wins the retire sends the group DECR
 * its completion would have, through the group reference it borrows under
 * the dispatch's count: to the local proxy when the group is remote (its fire
 * forwards the DECR and reclaims it), else to the group itself.  The completion
 * event is left alone: the programming model does not say what a destroyed
 * EDT's completion event does. */
void arts_handler_edt_destroy(void *item_v, void *args_v) {
  struct arts_edt_s *edt = (struct arts_edt_s *)item_v;
  struct arts_ooo_args_edt_destroy_s *a =
      (struct arts_ooo_args_edt_destroy_s *)args_v;
  unsigned int needed =
      atomic_load_explicit(&edt->depc_needed, memory_order_relaxed);
  if (needed == 0) {
    ARTS_WARN("EDT destroy on runnable/queued EDT [Guid:%lu] — UB; ignoring",
              a->guid);
    return;
  }
  ARTS_INFO("EDT destroy [Guid:%lu, Depc:%u, DepcNeeded:%u] on rank %u",
            edt->guid, edt->depc, needed, arts_global_rank_id);
  arts_guid_t group = edt->group;
  if (arts_ooo_retire(a->guid, edt->self_cb) && group != NULL_GUID) {
    arts_event_satisfy_slot_on(edt->group_ref, group, NULL_GUID,
                               ARTS_EVENT_LATCH_DECR_SLOT);
  }
}

/* Cross-rank send: forward the destroy to the EDT's home rank (symmetric with
 * arts_send_event_destroy / arts_send_db_destroy). */
void arts_send_edt_destroy(unsigned int home_rank, arts_guid_t guid) {
  struct arts_msg_guid_only_packet_s packet;
  packet.guid = guid;
  arts_fill_packet_header(&packet.header, sizeof(packet), MSG_EDT_DESTROY);
  arts_transport_send_async((int)home_rank, (char *)&packet, sizeof(packet));
}

/* The destroy's routing.  Its own code takes everything from its argument;
 * what it calls (the out-of-order engine, a group's fire that readies an EDT)
 * runs on the thread that runs the frame, at the call or at its turn, and uses
 * that thread's own state. */
static void edt_destroy_route(arts_guid_t guid) {
  /* A GUID's home rank is authoritative; an EDT homed elsewhere is destroyed
   * at its home (the route_table entry + group accounting live there).
   */
  unsigned int home = arts_guid_get_rank(guid);
  if (home != arts_global_rank_id) {
    arts_send_edt_destroy(home, guid);
    return;
  }
  struct arts_ooo_args_edt_destroy_s a = {.guid = guid};
  arts_ooo_dispatch_or_defer_guid(guid, OOO_EDT_DESTROY, &a, sizeof(a));
}

static void edt_destroy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  arts_guid_t guid;
  memcpy(&guid, args, sizeof(guid));
  edt_destroy_route(guid);
}

static ARTS_ATTRIBUTE(__noinline__) void edt_destroy_queued(
    struct arts_edt_queue_s *q, arts_guid_t guid) {
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_SYNC_OP, guid, edt_destroy_run, &guid,
                       sizeof(guid));
}

/* arts_edt_destroy — API: destroy an EDT by GUID.
 *   NULL_GUID    → nothing: it names no EDT, and nothing is routed by it;
 *   home != self → MSG_EDT_DESTROY wire (handler runs on the home rank);
 *   home == self → dispatch_or_defer (run the destroy body on the live EDT, or
 *                  defer on the slot until the EDT installs — symmetric with
 * the RX path and the satisfy path's local-home branch).
 * A synchronizing operation of the running EDT: the destroyed EDT's home
 * DECRs its group in its stead, which can fire the group, so the destroy
 * waits behind every live entry of the running EDT. */
void arts_edt_destroy(arts_guid_t guid) {
  if (guid == NULL_GUID) {
    return;
  }
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    edt_destroy_queued(q, guid);
  } else {
    edt_destroy_route(guid);
  }
}

void *arts_get_depv(void *edt_ptr) {
  struct arts_edt_s *edt = (struct arts_edt_s *)edt_ptr;
  unsigned int paramc = edt->paramc;
  if (edt->edt_type == ARTS_EDT_GPU) {
#ifdef ARTS_USE_GPU
    arts_gpu_edt_t *edtGpu = (arts_gpu_edt_t *)edt_ptr;
    return (void *)((uint64_t *)(edtGpu + 1) + paramc);
#else
    return NULL;
#endif
  }
  return (void *)((uint64_t *)(edt + 1) + paramc);
}

/*
 * arts_edt_satisfy_slot — Satisfy one dependency slot on an EDT.
 *
 * Five dispatch paths:
 *   1. GPU LC invalidation drain (current EDT has pending device-replica
 * invalidations) → force-defer on the wrapper's slot so the replay is ordered
 * after it drains.
 *   2. An operation of the running EDT that its queue does not admit at the
 *      call → appended there; at its turn it takes path 3, 4 or 5.
 *   3. Local EDT found in route table → write the dep slot and
 *      atomically decrement depc_needed.  If this was the last
 *      dependency (depc_needed hits 0), call arts_handle_ready_edt.
 *   4. Local EDT NOT found (still RESERVED or not yet created) →
 *      dispatch_or_defer on its slot; replayed when the EDT installs.
 *   5. Remote EDT → forward the signal over the network.
 *
 * Paths 3 and 4 run the OoO body arts_handler_edt_satisfy_slot on the
 * installed EDT, at once or when it installs, and its edt_apply_satisfy is the
 * single copy of the satisfy logic.
 */

/* Defer a satisfy on `edt_guid`'s slot (dispatch-or-defer).  A satisfy
 * carries a GUID/value reference only, so the args are fixed-size —
 * dispatch_or_defer makes its own copy. */
static void edt_defer_satisfy(arts_guid_t edt_guid, arts_guid_t data_guid,
                              uint32_t slot, arts_db_access_mode_t mode) {
  struct arts_ooo_args_edt_satisfy_s a = {
      .edt_guid = edt_guid, .data_guid = data_guid, .slot = slot, .mode = mode};
  arts_ooo_dispatch_or_defer_guid(edt_guid, OOO_EDT_SATISFY_SLOT, &a,
                                  sizeof(a));
}

/* A satisfy that finds every dependence of the EDT already satisfied. */
static void edt_over_satisfied(const struct arts_edt_s *edt, uint32_t slot) {
  ARTS_ERROR("satisfy of EDT[Guid:%lu] slot %u exceeds its %u dependence(s): "
             "every dependence is already satisfied",
             (unsigned long)edt->guid, slot, edt->depc);
}

/* Pure core — apply a satisfy to an already-acquired, valid EDT.  No lookup /
 * acquire / defer: the caller (arts_handler_edt_satisfy_slot via its
 * dispatch) guarantees `edt` is live.  Writes depv[slot], decrements
 * depc_needed, and schedules the EDT when the last dependency lands. */
static void edt_apply_satisfy(struct arts_edt_s *edt, uint32_t slot,
                              arts_guid_t data_guid,
                              arts_db_access_mode_t mode) {
  arts_edt_dep_t *edt_dep = (arts_edt_dep_t *)arts_get_depv(edt);
  assert(mode != DB_MODE_NULL);
  /* A slot at or above depc names no dependence of this EDT: a program error
   * that only this rank, which holds the EDT, can see, and the sender has no
   * path back, so it is fatal here. */
  if (slot >= edt->depc) {
    ARTS_ERROR("satisfy of EDT[Guid:%lu] names slot %u, but the EDT has %u "
               "dependence slot(s)",
               (unsigned long)edt->guid, slot, edt->depc);
  }
  /* A satisfy beyond the EDT's dependence count is the same kind of program
   * error, seen only here.  Checked before the slot is written, where a
   * satisfy that follows the last one is caught, and again by the decrement,
   * which catches one that raced it. */
  if (atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) == 0u) {
    edt_over_satisfied(edt, slot);
  }
  edt_dep[slot].guid = data_guid;
  /* A satisfy says which block the slot names, not that the EDT may touch it;
   * the acquire path fills ptr when the access has been granted. */
  edt_dep[slot].ptr = NULL;
  edt_dep[slot].mode = mode;
  unsigned int old =
      atomic_fetch_sub_explicit(&edt->depc_needed, 1u, memory_order_acq_rel);
  if (old == 0u) {
    edt_over_satisfied(edt, slot);
  }
  ARTS_INFO("Signal EDT[Guid:%lu, Slot:%u] DB[Guid:%lu] depc_needed=%u→%u",
            edt->guid, slot, data_guid, old, old - 1u);
  if (old == 1u) {
    ARTS_INFO("EDT[Guid:%lu] all deps satisfied — firing", edt->guid);
    arts_handle_ready_edt(edt);
  }
}

/* Home-routed handler (OOO_EDT_SATISFY_SLOT): item is the installed EDT. */
void arts_handler_edt_satisfy_slot(void *item, void *vargs) {
  struct arts_ooo_args_edt_satisfy_s *a =
      (struct arts_ooo_args_edt_satisfy_s *)vargs;
  edt_apply_satisfy((struct arts_edt_s *)item, a->slot, a->data_guid, a->mode);
}

/* The satisfy's routing.  Its own code takes everything from its arguments;
 * what it calls (the out-of-order engine, a satisfy that readies the EDT) runs
 * on the thread that runs the frame, at the call or at its turn, and uses that
 * thread's own state. */
static void edt_satisfy_route(arts_guid_t edt_guid, uint32_t slot,
                              arts_guid_t data_guid,
                              arts_db_access_mode_t mode) {
  if (arts_guid_get_rank(edt_guid) == arts_global_rank_id) {
    /* Local home: acquire-or-defer; the handler supplies the dep slot. */
    edt_defer_satisfy(edt_guid, data_guid, slot, mode);
  } else {
    /* Remote home: the satisfy message carries the reference. */
    arts_send_edt_satisfy_slot(edt_guid, data_guid, slot, mode);
  }
}

static void edt_satisfy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct arts_ooo_args_edt_satisfy_s a;
  memcpy(&a, args, sizeof(a));
  edt_satisfy_route(a.edt_guid, a.slot, a.data_guid, a.mode);
}

static ARTS_ATTRIBUTE(__noinline__) void edt_satisfy_queued(
    struct arts_edt_queue_s *q, arts_guid_t edt_guid, uint32_t slot,
    arts_guid_t data_guid, arts_db_access_mode_t mode) {
  struct arts_ooo_args_edt_satisfy_s a = {
      .edt_guid = edt_guid, .data_guid = data_guid, .slot = slot, .mode = mode};
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_SYNC_OP, edt_guid, edt_satisfy_run, &a,
                       sizeof(a));
}

#if ENABLE_TIME_EDT_SIGNAL
/* The satisfies this thread is inside.  A satisfy can run another on its
 * thread: queued behind its EDT's wait, it advances the queue when it finds
 * the wait answered, and the operations it runs there satisfy in turn.  The
 * timer runs for the outermost, whose span holds the others'. */
static ARTS_THREAD_LOCAL unsigned int tl_satisfy_depth;
#endif

/* Supply depv[slot] on an EDT; with `op`, as an operation of the running EDT.
 *   NULL_GUID as the EDT → nothing, before any count: it names no EDT, and
 *                  nothing is routed by it;
 *   home == self → dispatch_or_defer (acquire the EDT → run the handler, or
 *                  defer on the slot until the EDT installs);
 *   home != self → MSG_EDT_SATISFY_SLOT wire (handler runs on the home rank);
 *   GPU LC (wrapper has outstanding device-replica invalidations) →
 * force-defer on the wrapper's slot; the replay re-signals this EDT after
 * drain;
 *   `op`, an operation of the running EDT that its queue does not admit at
 * the call → at its turn, behind the entries live there.
 * The satisfy logic lives once in edt_apply_satisfy (the handler); this only
 * routes. */
static ARTS_ALWAYS_INLINE void
edt_satisfy_slot(arts_guid_t edt_guid, uint32_t slot, arts_guid_t data_guid,
                 arts_db_access_mode_t mode, bool op) {
  if (edt_guid == NULL_GUID) {
    return;
  }
#if ENABLE_TIME_EDT_SIGNAL
  if (tl_satisfy_depth++ == 0u) {
    TIME_EDT_SIGNAL_START();
  }
#endif
  INCREMENT_NUM_EDT_SIGNAL_BY(1);
  if (data_guid == NULL_GUID) {
    INCREMENT_NUM_EDT_SIGNAL_NULL_GUID_BY(1);
  }

  struct arts_edt_s *self = arts_current_edt;
  if (self && self->invalidate_count > 0) {
    edt_hold_satisfy(self, edt_guid, slot, data_guid, mode);
  } else if (op && self != NULL && self->q != NULL) {
    edt_satisfy_queued(self->q, edt_guid, slot, data_guid, mode);
  } else {
    edt_satisfy_route(edt_guid, slot, data_guid, mode);
  }
#if ENABLE_TIME_EDT_SIGNAL
  if (--tl_satisfy_depth == 0u) {
    TIME_EDT_SIGNAL_STOP();
  }
#endif
}

ARTS_ATTRIBUTE(__noinline__)
ARTS_ATTRIBUTE(__cold__)
_Noreturn void arts_edt_refuse_mode(const char *entry, arts_guid_t edt,
                                    uint32_t slot, arts_guid_t word,
                                    arts_db_access_mode_t mode) {
  if (mode == DB_MODE_NULL) {
    ARTS_ERROR("%s: EDT[Guid:%lu] slot %u, word %lu: DB_MODE_NULL (0) is no "
               "mode of a satisfaction; a value or a notification is "
               "DB_MODE_SCALAR (3)",
               entry, (unsigned long)edt, slot, (unsigned long)word);
  }
  ARTS_ERROR("%s: EDT[Guid:%lu] slot %u, word %lu: %u is no mode of the "
             "interface; a satisfaction is in DB_MODE_RO (1), DB_MODE_RW (2) "
             "or DB_MODE_SCALAR (3)",
             entry, (unsigned long)edt, slot, (unsigned long)word,
             (unsigned int)mode);
}

/* arts_edt_satisfy_slot — OCR-standard API: supply depv[slot] on an EDT, as
 * a synchronizing operation of the running EDT. */
void arts_edt_satisfy_slot(arts_guid_t edt_guid, uint32_t slot,
                           arts_guid_t data_guid, arts_db_access_mode_t mode) {
  if (ARTS_UNLIKELY(!arts_db_mode_satisfies(mode)) && edt_guid != NULL_GUID) {
    arts_edt_refuse_mode("arts_edt_satisfy_slot", edt_guid, slot, data_guid,
                         mode);
  }
  edt_satisfy_slot(edt_guid, slot, data_guid, mode, true);
}

void arts_edt_satisfy_slot_issue(arts_guid_t edt_guid, uint32_t slot,
                                 arts_guid_t data_guid,
                                 arts_db_access_mode_t mode) {
  edt_satisfy_slot(edt_guid, slot, data_guid, mode, true);
}

void arts_edt_satisfy_slot_deliver(arts_guid_t edt_guid, uint32_t slot,
                                   arts_guid_t data_guid,
                                   arts_db_access_mode_t mode) {
  edt_satisfy_slot(edt_guid, slot, data_guid, mode, false);
}

#ifdef ARTS_USE_GPU
void arts_lc_sync(arts_guid_t edt_guid, uint32_t slot, arts_guid_t data_guid) {
  arts_edt_satisfy_slot_issue(edt_guid, slot, data_guid, DB_MODE_LC_SYNC);
}

void arts_gpu_signal_edt_memset(arts_guid_t edt_guid, uint32_t slot,
                                arts_guid_t data_guid) {
  arts_db_access_mode_t mode = DB_MODE_MEMSET;
  arts_shared_ptr_t dh = arts_route_table_lookup_db(arts_db_start(data_guid));
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(dh);
  if (db && db->db_type == ARTS_DB_GPU) {
    mode = DB_MODE_LC_NO_COPY;
  }
  if (db) {
    arts_shared_release(&dh);
  }
  arts_edt_satisfy_slot_issue(edt_guid, slot, data_guid, mode);
}
#endif /* ARTS_USE_GPU */

void arts_send_object_blob(unsigned int rank, arts_guid_t guid, void *ptr,
                           unsigned int mem_size, unsigned message_type,
                           void (*free_method)(void *)) {
  struct arts_msg_object_blob_packet_s packet;
  packet.guid = guid;
  arts_fill_packet_header(&packet.header, sizeof(packet) + mem_size,
                          message_type);
  arts_transport_send_payload_async_free((int)rank, (char *)&packet,
                                         sizeof(packet), (char *)ptr, 0,
                                         mem_size, free_method);
}

#ifdef ARTS_DEBUG_INJECTION
void (*arts_edt_installed_hook)(struct arts_edt_s *edt) = NULL;
#endif

/* A fresh object of an EDT's image: its atomic members are initialized here,
 * not inherited, and every word that carried an address of the rank that built
 * the image starts empty.  The image's depc_needed bytes are the count of
 * dependences its creation left open (the others are in its depv), 0 in a given
 * EDT's; no satisfy reaches a creation's image before it ships, since they go
 * to this home.  `behind`: the bytes the object has behind the image's, left
 * unwritten. */
static struct arts_edt_s *edt_from_image(const void *image, size_t size,
                                         size_t behind) {
  struct arts_edt_s *edt = (struct arts_edt_s *)arts_malloc_aligned(
      size + behind, ARTS_CACHE_LINE_SIZE);
  memcpy((void *)edt, image, size);
  static_assert(sizeof(_Atomic(unsigned int)) == sizeof(unsigned int),
                "an image's depc_needed reads as its value");
  unsigned int owed;
  memcpy(&owed, (const char *)image + offsetof(struct arts_edt_s, depc_needed),
         sizeof(owed));
  if (owed > edt->depc) {
    ARTS_ERROR("EDT[Guid:%lu] image owes %u of %u dependence(s)",
               (unsigned long)edt->guid, owed, edt->depc);
  }
  assert(edt->worker <= arts_node_info.worker_thread_count);
  atomic_store_explicit(&edt->depc_needed, owed, memory_order_relaxed);
  atomic_store_explicit(&edt->acquire_remaining, 0u, memory_order_relaxed);
  atomic_store_explicit(&edt->worker_link.next, NULL, memory_order_relaxed);
  edt->dep_acq = NULL;
  edt->rw_sorted = NULL;
  edt->self_cb = NULL;
  edt->group_ref = NULL;
  edt->q = NULL;
  return edt;
}

/* A group homed on another rank is joined through a local LATCH proxy whose
 * fire carries the DECR to it; one homed here is decremented directly by the
 * EDT's completion, or by a destroy in its place.  Made once, while the EDT is
 * private: a re-parked create keeps it, and keeps the proxy's handle, made with
 * it, as its group reference. */
static void edt_join_away(struct arts_edt_s *edt) {
  if (edt->group == NULL_GUID ||
      arts_guid_get_rank(edt->group) == arts_global_rank_id) {
    return;
  }
  arts_event_hint_t proxy_hint = ARTS_EVENT_HINT_LATCH(1);
  proxy_hint.auto_destroy = true;
  arts_guid_t proxy = NULL_GUID;
  arts_shared_ptr_t proxy_ref = arts_event_create_held(&proxy_hint, &proxy);
  arts_event_add_dependence_on(proxy_ref, proxy, edt->group, ARTS_GUID_EVENT,
                               ARTS_EVENT_LATCH_DECR_SLOT, DB_MODE_NULL);
  edt->group = proxy;
  assert(edt->group_ref == NULL);
  edt->group_ref = proxy_ref;
}

struct arts_edt_s *arts_edt_arrive(const void *image, uint32_t size,
                                   uint32_t extra) {
  struct arts_edt_s *edt = edt_from_image(image, size, ARTS_STEAL_STAMPS_SIZE);
  arts_steal_gift_arrives(edt);
  const arts_guid_t guid = edt->guid;
  assert(arts_edt_total_size(edt) == size);
  assert((edt->move & (ARTS_EDT_MOVE_GIVEN | ARTS_EDT_MOVE_FROM_AWAY)) ==
         ARTS_EDT_MOVE_GIVEN);
  assert(atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) == 0u);
  edt_join_away(edt);
  /* Before the install shows the EDT to another thread. */
  const uint32_t owed = arts_db_acquire_prepare(edt, extra);
  arts_shared_ptr_t cb = arts_route_table_make_handle(edt, guid, ARTS_GUID_EDT);
  edt->self_cb = cb;
  /* The runnable-phase reference, and the installer's own meanwhile. */
  arts_shared_copy(cb);
  if (!arts_route_table_install_reserved(cb, guid)) {
    ARTS_ERROR("EDT[Guid:%lu] was given to rank %u, which has one already",
               (unsigned long)guid, arts_global_rank_id);
  }
  ARTS_INFO("EDT[Guid:%lu] arrived on rank %u, %u account(s) owed", guid,
            arts_global_rank_id, 1u + owed);
  return edt;
}

/* g_ooo_table[OOO_EDT_CREATE]: the engine runs it while the GUID's slot is
 * empty, and `item_v` is that slot.  A local create hands over the EDT it
 * built, which is installed as is; a received blob is copied into a fresh
 * object.  Every field another thread may read once the EDT is installed is
 * final before the install, self_cb included: a satisfy or destroy dispatched
 * on another thread, or replayed by the install's own drain, can act on the
 * EDT from that point on, and the satisfy whose decrement reads 1 readies it
 * there.  An EDT whose creation left no dependence open (it has none, or its
 * creation satisfied each) has no satisfier, so the body readies it.
 * A lost install means the slot left the empty state the engine saw (another
 * create filled it, or a retire in flight took it between the engine's key
 * check and its value load), so this one re-enters the engine by GUID with
 * the object it built, ready as it is: it parks behind an occupant, or
 * installs into the slot its GUID names now.  A parked create keeps open the
 * group INCR its creating rank emitted until it installs. */
void arts_handler_edt_create(void *item_v, void *args_v) {
  arts_route_item_t *slot = (arts_route_item_t *)item_v;
  const struct arts_ooo_args_create_blob_s *a =
      (const struct arts_ooo_args_create_blob_s *)args_v;
  struct arts_edt_s *edt;
  arts_guid_t guid;
  if (a->size == ARTS_OOO_CREATE_ADOPT) {
    const struct arts_ooo_args_create_local_s *l =
        (const struct arts_ooo_args_create_local_s *)args_v;
    edt = (struct arts_edt_s *)l->descriptor;
    guid = l->guid;
  } else {
    const unsigned char *packet = (const unsigned char *)(a + 1);
    memcpy(&guid,
           packet + offsetof(struct arts_msg_object_blob_packet_s, guid),
           sizeof(guid));
    edt =
        edt_from_image(packet + sizeof(struct arts_msg_object_blob_packet_s),
                       a->size - sizeof(struct arts_msg_object_blob_packet_s),
                       0u);
  }
  edt_join_away(edt);
  /* Read while the EDT is still this body's alone: once installed, a
   * satisfier's decrement may have brought an EDT with open dependences to 0
   * on its own thread, and that satisfier readies it there. */
  const bool owes_none =
      atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) == 0u;
  /* self_cb is a non-owning alias of the cb this body installs, armed from
   * the handle itself (a lookup could return a later generation's cb) before
   * the install's release publishes the EDT, since a satisfier that readies
   * it takes the runnable-phase ref from self_cb.  `pin` keeps the EDT alive
   * from the install to the end of this body, even when it is readied, run
   * and retired meanwhile, or a destroy the drain replays retires it; it is
   * also the reference of the installer's own that the install's drain runs
   * on. */
  arts_shared_ptr_t cb = arts_route_table_make_handle(edt, guid, ARTS_GUID_EDT);
  edt->self_cb = cb;
  arts_shared_ptr_t pin = arts_shared_copy(cb);
  if (!arts_route_table_install_handle_into(slot, cb, guid)) {
    arts_shared_release(&pin);
    arts_shared_abandon(&cb);
    edt->self_cb = NULL;
    struct arts_ooo_args_create_local_s l = {
        .size = ARTS_OOO_CREATE_ADOPT, .guid = guid, .descriptor = edt};
    arts_ooo_dispatch_or_defer_guid(guid, OOO_EDT_CREATE, &l, sizeof(l));
    return;
  }
  arts_sched_fuzz_point(); /* widen the install<->readiness window */
#ifdef ARTS_DEBUG_INJECTION
  if (arts_edt_installed_hook != NULL) {
    arts_edt_installed_hook(edt);
  }
#endif
  if (owes_none) {
    arts_handle_ready_edt(edt);
  }
  arts_shared_release(&pin);
}

void arts_send_edt_satisfy_slot(arts_guid_t edt, arts_guid_t db, uint32_t slot,
                                arts_db_access_mode_t mode) {
  unsigned int rank = arts_guid_get_rank(edt);
  ARTS_INFO(
      "Remote Signal from DB[Guid:%lu] to EDT[Guid:%lu, Slot:%d, Rank:%u]", db,
      edt, slot, rank);

  struct arts_msg_edt_satisfy_slot_packet_s packet;
  packet.edt = edt;
  packet.db = db;
  packet.slot = slot;
  packet.mode = mode;
  arts_fill_packet_header(&packet.header, sizeof(packet),
                          MSG_EDT_SATISFY_SLOT);
  arts_transport_send_async((int)rank, (char *)&packet, sizeof(packet));
}
