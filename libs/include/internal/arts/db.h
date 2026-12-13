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

#define DB_MODE_NAME                                                           \
  const char *const arts_db_mode_name[] = {"DB_MODE_NULL", "DB_MODE_RO",       \
                                           "DB_MODE_RW"};                      \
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
 * NULL_GUID there is a value (the start of a slot that names no block). */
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
   * through acquire_remaining's zero edge and the hand-off to the run. */
  arts_shared_ptr_t pin;
  /* The storage kind: written before the handler, or by the alias fill; the
   * release routes on it. */
  arts_db_types_t subtype;
  /* An alias on another slot's acquisition (arts_dep_sort_and_classify),
   * decided before anything fires. */
  bool alias;
  /* Written by Debug builds only: the slot's one resolver exchanges it to 1,
   * and a second resolution aborts.  Relaxed: only its own value. */
  _Atomic(uint8_t) resolved;
  /* The start of the block the slot's word names (arts_db_start), or the word
   * itself for a slot the phase does not acquire: written once, by
   * arts_dep_sort_and_classify, before anything fires; every frame reads it
   * after that, ordered as `alias` is. */
  arts_guid_t start;
};

/* The storage kind slot `slot` of `edt` resolved to. */
static inline arts_db_types_t arts_dep_subtype(const struct arts_edt_s *edt,
                                               uint32_t slot) {
  return edt->dep_acq[slot].subtype;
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

/* Begin one EDT's acquire phase: allocate its acquire record and visit order
 * and classify its dependence vector (arts_dep_sort_and_classify), once.  A
 * no-op for an EDT whose phase has begun or that has no dependence. */
void arts_db_acquire_prepare(struct arts_edt_s *edt);

void arts_db_acquire_all(struct arts_edt_s *edt);

/* Whether a dep's acquisition is ordered by the EDT's serialized (RW-cursor)
 * walk: the arm's answer for its mode, whatever the block's storage kind (no
 * arm serializes a device-side internal mode).  A pure function of the
 * slot. */
bool arts_dep_is_serialized(const arts_edt_dep_t *depv, uint32_t i);

/* Order one EDT's dependence vector and classify it, once, before any of it
 * fires.  `acq[].start` receives every slot's start: the start of the block
 * its word names for a slot the phase acquires, the word itself for any
 * other.  `sorted` receives the visit order: by start (same-block deps
 * adjacent, whichever of the block's words they name, so a serialized walk
 * takes blocks in one global order), strongest mode first within a block, ties
 * keeping slot order.  `acq[].alias` receives the classification: the first
 * slot of each block's group owns that block's single acquisition, every
 * later slot naming it is an alias on that acquisition.  Slots that acquire
 * nothing — NULL GUID, DB_MODE_NULL, a slot already carrying a pointer — are
 * neither, and their alias bit is left untouched.
 *
 * A pure function of depv, with no runtime state behind it: the classification
 * every later frame reads is decided here and nowhere else. */
void arts_dep_sort_and_classify(const arts_edt_dep_t *depv,
                                struct arts_dep_acq_s *acq, uint32_t depc,
                                uint32_t *sorted);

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

void arts_release_dbs(struct arts_edt_s *edt, bool gpu);
void arts_release_created_dbs(void);
void arts_prep_dbs(struct arts_edt_s *edt, bool gpu);

void arts_db_free(void *ptr);

#ifdef ARTS_DEBUG_TEARDOWN
/* The teardown sweep's hand-off of each object it retires (the `detach` of
 * arts_route_table_node_sweep): a coherent descriptor goes to its arm's rows
 * (arts_db_sweep_open_items); any other object is left as it is. */
void arts_db_sweep_detach(arts_shared_ptr_t h);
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

/* The two halves of a create whose home is another rank (MSG_DB_CREATE and
 * its answer, MSG_DB_CREATE_RETURN), called by the wire dispatcher on the
 * packet.  The request body runs on the home: it issues the block's name
 * (arts_db_name_issue), builds the home's descriptor for the creator the header
 * names (the creator as first holder and on the roster, or, for a create that
 * takes no hold, the home as the idle owner), installs it, and only then
 * answers with the name and, on the cells that have one, the creator's first
 * credit.  The answer body runs on the creator's rank: it writes the name and
 * the credit into the creating worker's cut record the packet's cut names and
 * takes its unit, looking nothing up.  Neither waits for an EDT. */
struct arts_msg_db_create_packet_s;
struct arts_msg_db_create_return_packet_s;
void arts_handler_db_create(const struct arts_msg_db_create_packet_s *p);
void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p);
#ifdef ARTS_DEBUG_INJECTION
/* Called by the home's request body with the block's GUID after its install
 * and before its answer leaves, on the progress thread that dispatched the
 * request, which holds a reference of its own to the installed descriptor
 * and the dispatched packet, no lock and no completion-queue token; the
 * creating worker sleeps until the answer leaves, after the call returns.
 * NULL unless a test sets it, before the runtime starts, to act on the block
 * or the run from that thread in that window: it may hold the thread (the
 * rank's other progress threads keep reaping and dispatching), but nothing it
 * does may wait for the create to return or for this thread's dispatch, and
 * the messages this thread reaped in the same burst after the request are
 * dispatched only once the call returns. */
extern void (*arts_db_create_answer_hook)(arts_guid_t db_guid);
#endif

/* A message, a self-send or an acquire on the block's home that names a data
 * block this rank must hold a descriptor of, and finds none.  Inside the
 * destroy contract none does: a block's name exists only once its home
 * installed it, every other rank installs its descriptor before the home can
 * name it in anything it sends, and a destroy follows the release of every
 * hold.  So a miss is a block used after its destroy, and it ends the run in
 * every build (ARTS_ERROR: printed at every log level, status 1, origin
 * RUNTIME_ERROR), naming the block, `what` (the message or operation) and
 * this rank.  It does not return.  A read request of VAL, INV or EXCL, or on
 * VAL, INV and EXCL·RETAIN a hop of one, is not such a message, whether it
 * came over the wire or this rank sent it to itself: one that finds no block
 * is answered GONE and judged at its requester (arts_send_db_gone). */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_db_miss(arts_guid_t db_guid, const char *what);

/* This rank's descriptor of db_guid, for a message or an acquire that names
 * the block: a handle the caller releases, never NULL; a block found gone is
 * the miss (arts_db_miss), which does not return. */
arts_shared_ptr_t arts_db_resolve(arts_guid_t db_guid, const char *what);

/* The body of a wire message that names a data block it finds here, on `db`,
 * the descriptor the caller resolved and holds across the call: the packet
 * decoded into the message's arguments and its handler run on `db`.  The
 * packet is read during the call alone, and the body is all the message does
 * to the block (the wire dispatcher's case before it decodes only what its
 * resolve needs).  A type with no such body on this build ends the run. */
struct arts_msg_header_s;
void arts_db_packet_body(const struct arts_msg_header_s *packet,
                         struct arts_db_s *db);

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
