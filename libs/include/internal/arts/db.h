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
#ifndef ARTS_DB_H
#define ARTS_DB_H
#ifdef __cplusplus
extern "C" {
#endif

#include <assert.h>

#include "arts/coherence/census.h" /* ARTS_DB_CENSUS */
#include "arts/ooo.h" /* ooo_kind_t: a home's resolve parks a miss */
#include "arts/runtime_types.h"

/* Internal-only access modes used by GPU dispatch, in the reserved range
 * arts.h anchors with DB_MODE_INTERNAL_BASE.  Each constant is cast to the
 * public type so it can be stored in arts_edt_dep_t.mode and compared
 * against it same-type; a cast integer constant expression remains valid in
 * case labels.  A GPU-less build has no producer or consumer of these, so
 * they do not exist there at all. */
#ifdef ARTS_USE_GPU
/** GPU LC -> CPU synchronous copy. */
#define DB_MODE_LC_SYNC ((arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + 0))
/** Allocate on GPU, no host -> GPU copy. */
#define DB_MODE_LC_NO_COPY ((arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + 1))
/** GPU zero-initialization. */
#define DB_MODE_MEMSET ((arts_db_access_mode_t)(DB_MODE_INTERNAL_BASE + 2))
#endif

/* Is this a mode a program gives a slot in?  The entries that satisfy or
 * register an EDT's slot take these three and no other; what the runtime
 * satisfies itself, internal modes included, goes by the internal entries. */
static_assert(DB_MODE_RO == 1 && DB_MODE_RW == 2 && DB_MODE_SCALAR == 3,
              "the modes of a satisfaction are the three values after NULL");
static inline bool arts_db_mode_satisfies(arts_db_access_mode_t mode) {
  return (uint32_t)mode - (uint32_t)DB_MODE_RO <=
         (uint32_t)DB_MODE_SCALAR - (uint32_t)DB_MODE_RO;
}

/* Is a slot's word in this mode a block's?  Not a value's (DB_MODE_SCALAR),
 * and not in a slot that holds nothing (DB_MODE_NULL).
 *
 * A slot whose mode is DB_MODE_NULL has the guid NULL_GUID and no pointer: a
 * slot is made of zeros, a satisfaction carries another mode, and a release
 * clears all three.  A reader that has looked at the guid need not ask for
 * DB_MODE_NULL.  This holds for a program that keeps the count's rule; what the
 * slots of one that satisfies more than is owed are read as, until the run
 * ends, is not specified. */
static inline bool arts_db_mode_names_block(arts_db_access_mode_t mode) {
  return mode != DB_MODE_SCALAR && mode != DB_MODE_NULL;
}

#define DB_MODE_NAME                                                           \
  const char *const arts_db_mode_name[] = {"DB_MODE_NULL", "DB_MODE_RO",       \
                                           "DB_MODE_RW", "DB_MODE_SCALAR"};    \
  const char *const arts_db_mode_internal_name[] = {                           \
      "DB_MODE_LC_SYNC", "DB_MODE_LC_NO_COPY", "DB_MODE_MEMSET"}

#define GET_DB_MODE_NAME(x)                                                    \
  ((x) >= DB_MODE_INTERNAL_BASE                                                \
       ? arts_db_mode_internal_name[(x) - DB_MODE_INTERNAL_BASE]               \
       : arts_db_mode_name[x])

extern const char *const arts_db_mode_name[];
extern const char *const arts_db_mode_internal_name[];

/* Order MUST match the arts_db_types_t enum in arts.h:
 * ARTS_DB(0), ARTS_DB_GPU(1), ARTS_DB_GPU_PIN(2). */
#define ARTS_DB_TYPE_NAME                                                      \
  const char *const arts_db_type_name[] = {"ARTS_DB", "ARTS_DB_GPU",           \
                                           "ARTS_DB_GPU_PIN"}

#define GET_DB_TYPE_NAME(x) arts_db_type_name[x]

extern const char *const arts_db_type_name[];

/* The acquire phase's per-slot state, one record per dependence slot.  The
 * frames of one EDT's acquire phase (its walk, the resolution of a parked
 * slot, an alias fill) meet here and never in the
 * public dependence vector, which no frame writes until the phase ends: the
 * frame whose decrement of acquire_remaining reaches zero writes
 * depv[i].ptr = ptr + (depv[i].guid - start), the byte the slot's word names,
 * for every slot that resolved to a payload before it schedules the EDT.  A
 * slot the acquire phase does not resolve keeps what its satisfy wrote (guid,
 * mode, NULL ptr).  Everything after the zero edge that needs the block (an
 * arm, a release, the hold's search, a GPU site) reads `start` and `ptr`
 * here, never the slot's word or pointer.
 *
 * Every owner slot the phase hands to an arm is resolved by exactly one
 * frame: the frame that fired it, or the one frame a plane's take hands its
 * waiter to.  An alias is filled exactly once, by its owner's resolver.  So
 * the plain members have one writer each, and every reader is ordered after
 * it by acquire_remaining's RMW chain (the writer's decrement, then the zero
 * edge's) or by the publication of the slot to its resolver.
 *
 * Zero-filled storage is the unresolved state of ptr, pin and the flags;
 * start is written for every slot when the acquire phase begins, and
 * NULL_GUID there is a value (the start of a slot that names no block).
 *
 * The census members exist only where the acquire census is compiled in, and
 * the EDT's body may read them: `fired` is the firing frame's, written before
 * the arm's handler as the pin is; `census` and `wait_ns` are the resolver's,
 * written before the slot's account as ptr is, an alias's copied from its
 * owner by the owner's resolver. */
struct arts_dep_acq_s {
  /* The base of the slot's payload, the block's first byte: written by the
   * slot's one resolver before its account; read by the frame whose account
   * reaches zero, and by the release. */
  void *ptr;
  /* The descriptor pin the slot holds from its firing to its release, for
   * every storage kind.  An owner's is stored by the frame that fires it,
   * from the descriptor its firing resolved, before the arm's handler can
   * publish the slot; an alias's by its owner's resolver.  Reaches the
   * resolver through the handler's publication of the waiter, the release
   * through acquire_remaining's zero edge and the hand-off to the run.  A slot
   * with own_copy has no descriptor: the word is then the block's length. */
  union {
    arts_shared_ptr_t pin;
    uint64_t own_length;
  };
  /* The storage kind, an arts_db_types_t (arts_dep_subtype): written before
   * the handler, or by the alias fill; the release routes on it. */
  uint8_t subtype;
  /* An alias on another slot's acquisition (arts_dep_sort_and_classify),
   * decided before anything fires. */
  bool alias;
  /* A read slot of an EDT that moved here (arts/coherence/move.h): it has a
   * count on a buffer in no cache, which ptr alone names (NULL: no bytes), and
   * no descriptor and no pin, but own_length.  Written with ptr, by the slot's
   * one resolver; an alias's too. */
  bool own_copy : 1;
  /* While false on a slot in DB_MODE_RO or DB_MODE_RW, no live entry of the
   * EDT's queue names the slot's block: set on the block's owner and its
   * aliases by every operation of the EDT that enters one
   * (arts_dep_named, arts_db_hold_named), never cleared.  Read and written by
   * the queue's producer alone: the thread that runs the EDT and, before an
   * EDT that moved here is queued, the frame that installs it.  An operation at
   * its turn does neither.  It shares its byte with `own_copy`, which the
   * resolver of a read slot writes and which no entry's slot has. */
  bool named : 1;
  /* Written by Debug builds only: the slot's one resolver exchanges it to 1,
   * and a second resolution aborts.  Relaxed: only its own value. */
  _Atomic(uint8_t) resolved;
  /* The acquisition's aliases, a list from its owner's record: the next one's
   * slot plus one, 0 for none.  Decided with `alias`, and ordered as it is. */
  uint32_t next_alias;
  /* The start of the block the slot's word names (arts_db_start), or the word
   * itself for a slot the phase does not acquire: written once, by
   * arts_dep_sort_and_classify, before anything fires; every frame reads it
   * after that, ordered as `alias` is. */
  arts_guid_t start;
#if ARTS_DB_CENSUS
  /* The census's verdict on the slot's acquisition: ARTS_DB_SERVE_LOCAL or
   * ARTS_DB_SERVE_REMOTE, ARTS_DB_SERVE_NONE for a slot the census counts
   * nothing for. */
  uint8_t census;
#endif
#if ARTS_DB_ACQUIRE_TIMED
  /* The stamp at which the slot was handed to its block's arm, and the
   * nanoseconds from there to its resolution. */
  uint64_t fired;
  uint64_t wait_ns;
#endif
};

/* The slot's acquisition is handed to its block's arm. */
static inline void arts_dep_census_fired(struct arts_dep_acq_s *rec) {
#if ARTS_DB_ACQUIRE_TIMED
  rec->fired = arts_get_time_stamp();
#else
  (void)rec;
#endif
}

/* The slot's one resolver records the verdict its acquisition was counted
 * with, and the wait under that verdict's timer. */
static inline void arts_dep_census_record(struct arts_dep_acq_s *rec,
                                          uint8_t verdict) {
#if ARTS_DB_CENSUS
  rec->census = verdict;
#if ARTS_DB_ACQUIRE_TIMED
  uint64_t wait = arts_get_time_stamp() - rec->fired;
  rec->wait_ns = wait;
  if (verdict == ARTS_DB_SERVE_REMOTE) {
    INCREMENT_TIME_DB_ACQUIRE_REMOTE_BY(wait);
  } else {
    INCREMENT_TIME_DB_ACQUIRE_LOCAL_BY(wait);
  }
#endif
#else
  (void)rec;
  (void)verdict;
#endif
}

/* The storage kind slot `slot` of `edt` resolved to. */
static inline arts_db_types_t arts_dep_subtype(const struct arts_edt_s *edt,
                                               uint32_t slot) {
  return (arts_db_types_t)edt->dep_acq[slot].subtype;
}

/* Every resolution's first act, before the record, the pin, the alias bit or
 * depv is read: a Debug build aborts on a slot resolved after its EDT's
 * acquire phase ended or resolved twice.  A Release build checks nothing. */
#ifndef NDEBUG
void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot);
#else
static inline void arts_dep_acq_resolve_once(struct arts_edt_s *edt,
                                             uint32_t slot) {
  (void)edt;
  (void)slot;
}
#endif

/* A waiting entry (a parked reader, a pending writer, an EXCL waiter,
 * FLUSH's fetch round) names its EDT by address, which stays valid while the
 * entry is linked: the EDT cannot run before the entry's resolver accounts
 * its slot.  Under ARTS_DEBUG_WAKE_GUID the entry also keeps the EDT's GUID,
 * set from the parking frame's own EDT and copied, never re-derived, by
 * whatever rebuilds an entry from another; every wake through the entry
 * compares it with the GUID its pointer now holds before anything else of
 * the EDT is read, so an entry that outlived its EDT stops the run.  Without
 * the facility the field does not exist and the macros expand to nothing. */
#ifdef ARTS_DEBUG_WAKE_GUID
void arts_dep_waiter_check(const struct arts_edt_s *edt, arts_guid_t edt_guid,
                           unsigned int slot);
#define ARTS_DEP_WAITER_SET(w, e) ((w)->edt_guid = (e)->guid)
#define ARTS_DEP_WAITER_COPY(dst, src) ((dst)->edt_guid = (src)->edt_guid)
#define ARTS_DEP_WAITER_CHECK(e, g, slot)                                      \
  arts_dep_waiter_check((e), (g), (slot))
#else
#define ARTS_DEP_WAITER_SET(w, e) ((void)0)
#define ARTS_DEP_WAITER_COPY(dst, src) ((void)0)
#define ARTS_DEP_WAITER_CHECK(e, g, slot) ((void)0)
#endif

/* A dependence that the frame which fired it resolved on the spot (a local
 * hit).  Such a slot never parked, so this frame is its one resolver. */
static inline void arts_db_acquire_local_hit(struct arts_edt_s *edt,
                                             uint32_t slot, void *ptr) {
  arts_dep_acq_resolve_once(edt, slot);
  edt->dep_acq[slot].ptr = ptr;
}

/* The census's count of such a hit, by the frame that resolved it and before
 * the slot's account. */
static inline void arts_db_census_local_hit(struct arts_edt_s *edt,
                                            uint32_t slot) {
  INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(1);
  arts_dep_census_record(&edt->dep_acq[slot], ARTS_DB_SERVE_LOCAL);
}

/* Begins the acquire phase, once an EDT, of one that arrives with what it
 * holds: its acquire record, its dependence vector classified and its walk
 * ordered (arts_dep_sort_and_classify), and acquire_remaining at its bias plus
 * what the EDT waits for, which is returned: the slots that acquire, and
 * `extra`. */
uint32_t arts_db_acquire_prepare(struct arts_edt_s *edt, uint32_t extra);

void arts_db_acquire_all(struct arts_edt_s *edt);

/* The three steps of a moved EDT's slots (arts/coherence/move.h).
 *   arts_dep_drop_storage, on the giver: the slot's counts on its buffer and on
 *     its descriptor go, and the slot names nothing any more; the hold the
 *     counts stood for has left with the EDT.
 *   arts_dep_own_copy, on the taker: a read slot that owns an acquisition is
 *     resolved onto a buffer of its own, whose count it takes (NULL: no bytes).
 *   arts_dep_moved_in, on the taker: a written slot is, whose payload, kind and
 *     pin its cell has written into the record, after
 *     arts_dep_acq_resolve_once.
 * The last two resolve the slot's aliases and account them all: the EDT is not
 * the caller's after it. */
void arts_dep_drop_storage(struct arts_edt_s *edt, uint32_t slot);
void arts_dep_own_copy(struct arts_edt_s *edt, uint32_t slot,
                       arts_shared_ptr_t own, uint64_t length);
void arts_dep_moved_in(struct arts_edt_s *edt, uint32_t slot);

/* This rank's descriptor of a block homed on another rank, pinned: the one
 * installed, or the first-touch cache installed here. */
arts_shared_ptr_t arts_db_first_touch(arts_guid_t db_guid);

/* Whether a dep's acquisition is ordered by the EDT's serialized (RW-cursor)
 * walk: the arm's answer for its mode, whatever the block's storage kind (no
 * arm serializes a device-side internal mode).  A pure function of the
 * slot. */
bool arts_dep_is_serialized(const arts_edt_dep_t *depv, uint32_t i);

/* The entries arts_dep_sort_and_classify needs in `order` for this vector: 0 on
 * an arm that serializes nothing, unless many slots are in a read or write
 * mode. */
size_t arts_dep_order_room(const arts_edt_dep_t *depv, uint32_t depc);

/* Ends a walk's order: no slot has this index. */
#define ARTS_DEP_WALK_END UINT32_MAX

/* Classify one EDT's dependence vector and order its walk, once, before any
 * of it fires.  `acq`, depc records, and `order`, of `room` entries, the
 * vector's arts_dep_order_room, are zero-filled.  Returns the number of slots
 * that acquire.
 *
 * `acq[].start` receives every slot's start: the start of the block its word
 * names for a slot that acquires, the word itself for any other.
 *
 * The slots in a read or write mode that name one block, whichever of its
 * words each names, share one acquisition.  Its owner is the slot of the
 * strongest mode, the lowest slot among equals; every other is its alias:
 * `acq[].alias` is set, and the owner's `next_alias` leads through all of
 * them.  No other slot is owner or alias.
 *
 * With any room, `order` receives the walk: the owners whose acquisitions the
 * arm serializes, by ascending start, which is one order for every EDT of the
 * run, then ARTS_DEP_WALK_END.
 *
 * A pure function of depv, with no runtime state behind it: what every later
 * frame reads is decided here and nowhere else. */
uint32_t arts_dep_sort_and_classify(const arts_edt_dep_t *depv,
                                    struct arts_dep_acq_s *acq, uint32_t depc,
                                    uint32_t *order, size_t room);

/* Advance one EDT's serialized-acquire cursor past `slot`, which the cursor
 * must be at: a serialized slot is fired only at the cursor, the cursor moves
 * only past a secured slot, and the slot has one resolver.  It fires no
 * dependence of its own: it either flags the walk running in this execution
 * context to continue, or appends the EDT to the flat resume worklist below —
 * so the calling frame grows the stack by nothing.
 *
 * Returns true when it appended the EDT.  The caller's account for `slot` then
 * belongs to the worklist entry: the drain issues it after the walk, so the
 * walk runs while the EDT still owes an account and nothing can schedule it.
 * On false the caller accounts the slot itself.
 *
 * Call it only once the slot's payload is published.  Passing the cursor is
 * what entitles the next frame to fire the following slot, and that frame may
 * read this slot's payload as final; a cursor ahead of an unpublished payload
 * is therefore a state no reader may observe. */
bool arts_db_rw_secure(struct arts_edt_s *edt, unsigned int slot);

/* Run the serialized-acquire walk of every EDT on the flat resume worklist, in
 * one loop at this level, each followed by the account its entry carries.  A
 * no-op while a walk is already in progress in this execution context, or
 * while a drain is running: the outermost frame owns the drain, which is what
 * keeps a wake enqueued deep in a nest from stacking a second walk on the
 * first. */
void arts_db_drain_resume_list(void);

/* Free the calling thread's resume worklist.  Called once the thread has left
 * its scheduler loop, when nothing can append to the list any more. */
void arts_db_resume_list_free(void);

/* The slot of `edt`'s dependence vector that owns its acquisition of the block
 * whose start is `start`, or depc when none does.  `from`, any value, is where
 * the search starts and never changes its answer: it reads the slots `from`,
 * `from` - 1, `from` + 1, `from` - 2 and so on, each at most once. */
uint32_t arts_dep_owner(const struct arts_edt_s *edt,
                        const arts_edt_dep_t *depv, arts_guid_t start,
                        uint32_t from);
#ifndef NDEBUG
/* How many slots the calling thread's last arts_dep_owner read. */
uint32_t arts_dep_owner_read(void);
#endif

/* An entry of the EDT's queue names the block whose acquisition slot `owner`
 * owns: marks the slot and its aliases. */
void arts_dep_named(struct arts_edt_s *edt, uint32_t owner);

/* The running EDT entered an entry naming the block `start` in its queue other
 * than by a release, a downgrade or a publish: its hold on the block, if it has
 * one, is marked so. */
void arts_db_hold_named(arts_guid_t start);

void arts_release_dbs(struct arts_edt_s *edt, bool gpu);
void arts_release_created_dbs(void);
void arts_prep_dbs(struct arts_edt_s *edt, bool gpu);

#ifndef NDEBUG
/* Whether the EDT this thread runs holds the block `word` names for writing:
 * its own create's hold not downgraded, or a slot in DB_MODE_RW. */
bool arts_db_held_for_write(arts_guid_t word);
#endif

void arts_db_free(void *ptr);

#ifdef ARTS_DEBUG_TEARDOWN
/* The teardown sweep's hand-off of each object it retires (the `detach` of
 * arts_route_table_node_sweep): a coherent descriptor goes to its arm's rows
 * (arts_db_sweep_open_items); any other object is left as it is. */
void arts_db_sweep_detach(arts_shared_ptr_t h);
/* The sweep's `leave`: true for a coherent home whose destroy round has
 * begun, which the retired-home walk owns whole, its route slot included
 * (arts_db_retired_home_sweep). */
bool arts_db_sweep_leaves(arts_shared_ptr_t h);
#endif

/* Free a coherent descriptor's storage.  Under ARTS_DEBUG_DB_QUARANTINE it is
 * filled and held back instead, and checked when it leaves the quarantine and,
 * in a tree with the teardown, at the teardown that nothing wrote to it. */
void arts_db_descriptor_free(struct arts_db_s *db);
#ifdef ARTS_DEBUG_DB_QUARANTINE
/* Check and free every descriptor still held back.  Called once every other
 * thread that can free a descriptor has stopped and its stop was acquired. */
void arts_db_descriptor_quarantine_drain(void);
/* How many coherent descriptors this rank has ended (their destructor ran).
 * Only its own value. */
uint64_t arts_db_descriptors_ended(void);
#endif

/* A create whose home is another rank, and the names it takes, called by
 * the wire dispatcher on the packet; none waits for an EDT.
 *   arts_handler_db_create — the create's arrival at the home
 *       (MSG_DB_CREATE): the home's descriptor built for the creator the
 *       header names (the creator as first holder and on the roster, or, for
 *       a create that takes no hold, the home as the idle owner), the name
 *       counted with the allocator, the block installed into the name's
 *       route slot, whose parked messages run on it, and, where a credit
 *       answer is owed, that answer.
 *   arts_handler_db_create_return — the credit answer at the creator
 *       (MSG_DB_CREATE_RETURN, ARTS_DB_CREATE_ANSWERS), on the descriptor its
 *       token names, looking nothing up.
 *   arts_handler_db_name_refill — a lease's request at the home
 *       (MSG_DB_NAME_REFILL): a batch of free names, counted against the
 *       asking rank before the answer leaves.
 *   arts_handler_db_name_batch — the answer at the creator
 *       (MSG_DB_NAME_BATCH): installed into the lease, whose waiting creates
 *       it serves are posted. */
struct arts_msg_db_create_packet_s;
struct arts_msg_db_create_return_packet_s;
struct arts_msg_name_refill_packet_s;
struct arts_msg_name_batch_packet_s;
void arts_handler_db_create(const struct arts_msg_db_create_packet_s *p);
void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p);
void arts_handler_db_name_refill(const struct arts_msg_name_refill_packet_s *p);
void arts_handler_db_name_batch(const struct arts_msg_name_batch_packet_s *p);
#ifdef ARTS_DEBUG_INJECTION
/* Recording hooks, NULL unless a test sets them before the runtime starts;
 * each may read and record, and never holds its thread or calls the
 * runtime.  arts_db_create_arrival_hook: called by a create's arrival at the
 * home with the block's GUID at stage 0, before its install, and at stage 1,
 * after the install and its drain and before the credit answer.
 * arts_db_name_batch_hook: called by the home's answer to a refill with the
 * class, the asking rank and the names it carries, at
 * ARTS_DB_NAME_BATCH_BEFORE_SEND (after the names are counted against the
 * rank) and ARTS_DB_NAME_BATCH_AFTER_SEND. */
enum arts_db_name_batch_stage_e {
  ARTS_DB_NAME_BATCH_BEFORE_SEND,
  ARTS_DB_NAME_BATCH_AFTER_SEND,
};
extern void (*arts_db_create_arrival_hook)(arts_guid_t name, int stage);
extern void (*arts_db_name_batch_hook)(unsigned int cls, unsigned int rank,
                                       uint32_t count, int stage);
#endif

/* A message or an acquire on a rank other than the block's home that names a
 * data block this rank must hold a descriptor of, and finds none, or a
 * self-send on a descriptor the caller holds that is no longer live.  Inside
 * the destroy contract none does: every rank but the home installs its
 * descriptor before the home can name it in anything it sends, the home's
 * own descriptors are installed before any of its holders knew the name, and
 * a destroy follows the release of every hold.  So a miss is a block used
 * after its destroy, and it ends the run in every build (ARTS_ERROR: printed
 * at every log level, status 1, origin RUNTIME_ERROR), naming the block,
 * `what` (the message or operation) and this rank.  It does not return.  A
 * read request of VAL, INV or EXCL, or on VAL, INV and EXCL·RETAIN a hop of
 * one, is not such a message, whether it came over the wire or this rank sent
 * it to itself: one that finds no block is answered GONE and judged at its
 * requester (arts_send_db_gone).  At the block's home a message or an acquire
 * that finds no block enters the out-of-order engine instead
 * (arts_db_resolve). */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_db_miss(arts_guid_t db_guid, const char *what);

/* This rank's descriptor of db_guid, for a message or an acquire that names
 * the block: a handle the caller releases.  On a rank other than the block's
 * home a block found gone is the miss (arts_db_miss), which does not return.
 * On the home a miss enters the out-of-order engine as `kind` with `args`
 * (`args_size` bytes, copied when it parks): the block not yet installed, or
 * destroyed and in its round, whose engine rule answers a read GONE and parks
 * anything else (ooo.h); NULL then, and the caller runs no body. */
arts_shared_ptr_t arts_db_resolve(arts_guid_t db_guid, const char *what,
                                  ooo_kind_t kind, const void *args,
                                  uint32_t args_size);

/* The body of a wire message that names a data block it finds here, on `db`,
 * the descriptor the caller resolved and holds across the call: the packet
 * decoded into the message's arguments and its handler run on `db`.  The
 * packet is read during the call alone, and the body is all the message does
 * to the block (the wire dispatcher's case before it decodes only what its
 * resolve needs).  A type with no such body on this build ends the run. */
struct arts_msg_header_s;
void arts_db_packet_body(const struct arts_msg_header_s *packet,
                         struct arts_db_s *db);

/* The out-of-order engine's data-block handlers (ooo.h), each on the block
 * the engine pinned, `args` the parked copy:
 *   arts_handler_db_packet, arts_handler_db_read — a message's body
 *       (arts_db_packet_body) on the block, the copy its packet;
 *   arts_db_acquire_refire — a home-rank acquire's slot re-fired on the
 *       block, the copy a struct arts_ooo_args_db_acquire_s.
 * arts_db_read_gone answers GONE, from a read request's or hop's parked copy,
 * to the request's requester, echoing its token and the cookie of its
 * landing: the engine's answer to a read that meets the block's destroyed
 * home in its round. */
void arts_handler_db_packet(void *item, void *args);
void arts_handler_db_read(void *item, void *args);
void arts_db_acquire_refire(void *item, void *args);
void arts_db_read_gone(const struct arts_msg_header_s *packet);

/* User-visible payload pointer for a DB: a coherent DB's installed coherence
 * buffer, and the inline payload after the wrapping struct for every other
 * subtype.  Defined in the per-protocol-compiled runtime so the inline offset
 * always matches that protocol's actual struct arts_db_s size — a caller
 * linked across protocol variants cannot compute it from its own view of the
 * protocol-conditional layout.  NULL-safe; NULL if no buffer is yet installed
 * on a coherent DB. */
void *arts_db_user_ptr(struct arts_db_s *db);

#ifdef __cplusplus
}
#endif
#endif /* artsDBFUNCTIONS_H */
