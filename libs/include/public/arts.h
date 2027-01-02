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
/**
 * @file arts.h
 * @brief Public API for the ARTS (Abstract Runtime System).
 *
 * This header exposes every user-facing function in ARTS.  Include it as
 * @code
 * #include "arts.h"
 * @endcode
 *
 * @see arts_rt, arts_shutdown
 */
#ifndef ARTS_H
#define ARTS_H
#ifdef __cplusplus
extern "C" {
#endif

#ifndef __cplusplus
#include <stdatomic.h>
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ========================================================================= */
/** @defgroup core_types Core Types
 *  Fundamental typedefs shared by the entire runtime.
 *  @{ */

/** Globally Unique Identifier — a 64-bit word: the home rank plus one in its
 *  top 12 bits, then an EDT's or an event's key and 2-bit tag, or a data
 *  block's size class and position (see the words of a DataBlock, in the
 *  DataBlocks group).  No bit is a kind; a word whose top 12 bits are zero
 *  names nothing. */
typedef intptr_t arts_guid_t;

/** Sentinel value representing an invalid or absent GUID. */
#define NULL_GUID ((arts_guid_t)0x0)

/** The lowest bit of a GUID's rank field, bits 63–52, which holds the home
 *  rank plus one in every GUID. */
#define ARTS_WORD_RANK_SHIFT 52

/** The lowest bit of a DataBlock word's size class, bits 51–42; the bits
 *  below it are the word's position. */
#define ARTS_WORD_CLASS_SHIFT 42

/** A DataBlock word's position, bits 41–0. */
#define ARTS_WORD_POSITION_MASK ((UINT64_C(1) << ARTS_WORD_CLASS_SHIFT) - 1)

/** The most ranks a run may have: rank r's field is r + 1, and the field's 0
 *  (no name) and 4095 are no rank's.  A larger run is refused before any rank
 *  starts. */
#define ARTS_RANK_LIMIT 4094u

/** @} */ /* end core_types */

/* ========================================================================= */
/** @defgroup type_enum Type / Access-Mode Enumeration
 *  Object kinds, access modes and storage subtypes.
 *  @{ */

/**
 * @brief GUID object kind.
 *
 * What kind of object a GUID names, as @c arts_guid_get_kind decodes it from
 * the object's own name: a word whose rank field (its top 12 bits) is zero
 * is RESERVED (NULL_GUID among them); otherwise a clear lowest bit is a
 * DataBlock's name, and the two lowest bits 01 an event's GUID and 11 an
 * EDT's.  No bit of a GUID is a kind field.
 *
 * All datablocks share the single ARTS_GUID_DB kind; the DB storage
 * subtype is specified via arts_db_types_t at creation time.
 * Access modes (read/write) are separate — see arts_db_access_mode_t.
 */
typedef enum {
  ARTS_GUID_RESERVED = 0, /**< Names nothing: a zero rank field (NULL_GUID). */
  ARTS_GUID_DB = 1,       /**< DataBlock (lowest bit clear). */
  ARTS_GUID_EVENT = 2,    /**< Latch-based synchronization event (tag 01). */
  ARTS_GUID_EDT = 3,      /**< Event-Driven Task (tag 11). */
  ARTS_GUID_LAST = 4      /**< Sentinel — first invalid kind value (= 4). */
} arts_guid_kind_t;

/**
 * @brief What a dependency slot's word is, and how the EDT accesses it
 * (stored in @c arts_edt_dep_t.mode).
 *
 * The mode alone says what the word is.  The word's bits decide in one place,
 * the @c source of @c arts_add_dependence, whose lowest bit tells an event
 * from a word to deliver; a value, which may have any bits, goes to
 * @c arts_edt_satisfy_slot, or in DB_MODE_SCALAR in the @c depv of
 * @c arts_edt_create.  Every satisfaction of an EDT's slot carries
 * DB_MODE_RO, DB_MODE_RW or DB_MODE_SCALAR: a call that would satisfy or
 * register an EDT's slot in any other mode, DB_MODE_NULL included, ends the run
 * with a fatal error on the calling rank.
 */
typedef enum {
  /** No mode: the slot holds nothing, not satisfied yet or released; in the
   *  @c depv of @c arts_edt_create, not given by the creation. */
  DB_MODE_NULL = 0,
  /** A DataBlock's word, read-only (shared readers, no publish);
   *  @c NULL_GUID: no block in this slot. */
  DB_MODE_RO = 1,
  /** A DataBlock's word, read-write (one writer node, concurrent local
   *  writers); @c NULL_GUID: no block in this slot. */
  DB_MODE_RW = 2,
  /** A 64-bit value, delivered as given; no DB access.  @c NULL_GUID in this
   *  mode is a notification that carries no value. */
  DB_MODE_SCALAR = 3,
  /** Values >= this are reserved for runtime-internal dispatch (GPU LC
   * sync/alloc, GPU memset).  They never appear in user-facing
   * arts_add_dependence() arguments.  The enumerator itself only anchors
   * the reserved range inside the type's value range, so storing an
   * internal mode in an arts_db_access_mode_t object is well-defined in
   * C++ translation units as well. */
  DB_MODE_INTERNAL_BASE = 64,
} arts_db_access_mode_t;

/**
 * @brief DataBlock subtype (stored in @c arts_db_s.db_type, NOT in the GUID).
 *
 * Specifies the storage class of a DataBlock.  All subtypes share the same
 * @c ARTS_GUID_DB kind; the subtype is carried inside the DB descriptor.
 * Naming convention: ARTS_DB_<storage>.  For ARTS_DB, consistency is
 * governed by the build-time memory model and coherence protocol; the GPU
 * subtypes carry no DB-level coherence (hardware coherence only).
 * See @c docs/programming_model/datablocks.rst and
 * @c docs/programming_model/coherence_protocols.rst for the full model.
 *
 *   ARTS_DB         — regular DRAM; contract/protocol selected at build time
 *   ARTS_DB_GPU     — GPU staging; concurrent per-device replicas merged by
 *                     reduction at release (app-ordered); needs a runtime
 *                     built with ARTS_USE_GPU, else arts_db_create aborts
 *   ARTS_DB_GPU_PIN — GPU staging, no DB-level coherence
 */
typedef enum {
  ARTS_DB = 0, /**< Regular DRAM; contract/protocol selected at build time. */
  ARTS_DB_GPU, /**< GPU staging; per-device replicas merged at release
                  (app-ordered style). */
  ARTS_DB_GPU_PIN, /**< GPU staging (host pinned + per-device replica). */
} arts_db_types_t;

/**
 * @brief DataBlock creation property bits (OCR-spec flags).
 *
 * Passed via the @c flags parameter of @c arts_db_create.  Selects
 * creator-side ownership semantics.
 *
 *   ARTS_DB_PROP_NONE        — Standard: creator EDT auto-acquires RW
 *                              (the block starts held by its creator).
 *   ARTS_DB_PROP_NO_ACQUIRE  — Creator does NOT auto-acquire; the home rank
 *                              is the initial idle owner.  arts_db_create
 *                              returns *addr = NULL.  First consumer EDT
 *                              must perform a normal acquire to obtain
 *                              ownership.
 */
#define ARTS_DB_PROP_NONE 0x0000u
#define ARTS_DB_PROP_NO_ACQUIRE 0x0001u

/**
 * @brief EDT subtype (stored in @c arts_edt_s.edt_type, NOT in the GUID).
 *
 * All EDTs share the single @c ARTS_GUID_EDT kind and tag; the subtype
 * is carried inside the EDT descriptor.  CPU and GPU EDTs differ in scheduling
 * and execution but share the same GUID kind.
 */
typedef enum {
  ARTS_EDT_CPU = 0, /**< CPU EDT (standard). */
  ARTS_EDT_GPU = 1, /**< GPU EDT (CUDA kernel or library host function). */
} arts_edt_types_t;

/** @} */ /* end type_enum */

/* ========================================================================= */
/** @defgroup hint_type Hint Type
 *  Advisory metadata for EDT and DataBlock creation.
 *  @{ */

/** Sentinel: use the node that is running the current EDT. */
#define ARTS_HINT_CURRENT_RANK ((unsigned int)-1)

/** Sentinel route for @c arts_guid_reserve_range: the resulting range is
 *  distributed across all nodes round-robin by index — same `(range, idx)`
 *  on every rank yields the same GUID, but the home rank is `idx % nrank`.
 *  Used by the OCR shim's @c ocrGuidRangeCreate to honor OCR's "any EDT
 *  with same input → same GUID" invariant while keeping the range's homes
 *  distributed across ranks. */
#define ARTS_HINT_ROUND_ROBIN ((unsigned int)-2)

/** Sentinel: no placement preference — let the runtime pick the rank (see
 *  arts_edt_create's hint==NULL behavior, which this is equivalent to).
 *  Distinct from @c ARTS_HINT_CURRENT_RANK (explicit self) and from passing
 *  a NULL hint pointer: usable by callers that must still populate other
 *  hint fields (group, completion_event, id, same_depth) while leaving
 *  placement itself unpinned.  It names no rank, and so goes with no named
 *  worker. */
#define ARTS_HINT_ANY_RANK ((unsigned int)-3)

/** @defgroup hint_structs Creation hints (purpose-specific)
 *
 *  Three independent hint structs so each creation API can grow features
 *  that do not apply to the others.
 *  @{ */

/** Sentinel for arts_edt_hint_t.worker: no worker is named. */
#define ARTS_HINT_ANY_WORKER ((unsigned int)-1)

/** Hint passed to @c arts_edt_create.  What it says of the EDT's place is read
 *  from @c rank and @c worker; a reserved @c guid names a rank, its own,
 *  whatever @c rank holds:
 *    - no rank (ARTS_HINT_ANY_RANK) and no worker: the runtime places the EDT,
 *      for any worker;
 *    - a rank and no worker: the EDT is created and first queued on that rank,
 *      for any worker;
 *    - a worker and no rank: an error at the creation, which ends the run;
 *    - a rank and a worker: that worker of that rank alone runs the body.
 *  A NULL hint names neither and gives no id.
 *  The two event slots, @c group and @c completion_event, are independent:
 *  either, both or neither may be set. */
typedef struct {
  /** The rank the EDT is created on, where it is first queued: a rank of the
   *  run, or ARTS_HINT_CURRENT_RANK (the calling rank, the value of
   *  ARTS_EDT_HINT_DEFAULTS).  With the configuration key edt_steal set, an
   *  EDT that is ready and waits for a worker may be run by another rank,
   *  unless it names a worker or was created under a reserved GUID.  It moves
   *  with the data blocks it has acquired: it keeps every hold, acquires
   *  nothing again, and reads in a DB_MODE_RO block the bytes it held on the
   *  rank it left.  ARTS_HINT_ANY_RANK names no rank, and the runtime chooses
   *  it.  @c worker is the one field that fixes where the body runs.  With a
   *  reserved @c guid the rank is the GUID's and this field is ignored. */
  unsigned int rank;
  /** The worker that runs the EDT's body, or ARTS_HINT_ANY_WORKER (the value
   *  of ARTS_EDT_HINT_DEFAULTS) for no preference.  0 is a worker: a hint
   *  whose initializer leaves this field out names worker 0, so a creation
   *  that names a rank and no particular worker writes ARTS_HINT_ANY_WORKER
   *  here or starts from ARTS_EDT_HINT_DEFAULTS.  A worker is one of a named
   *  rank: with ARTS_HINT_ANY_RANK and no reserved @c guid, naming one ends
   *  the run with an error.  A reserved @c guid names the rank, so it may go
   *  with a worker whatever @c rank holds.  Workers are numbered from 0 as
   *  @c arts_get_current_worker numbers them on their rank, and the number is
   *  judged against that rank's own count of workers, which may differ from
   *  the caller's.  One at or above it ends the run with an error: on the
   *  calling rank, before the creation makes anything, when the EDT is homed
   *  there; otherwise on the EDT's rank, when the creation arrives.  A number
   *  of 65535 or above names a worker no rank has and is refused on the
   *  calling rank.
   *
   *  The body runs on that worker and on no other: the EDT is never stolen,
   *  and it waits for as long as its worker is inside another body.  It is
   *  queued for its worker only once its data blocks are acquired, as for any
   *  EDT by whichever thread makes it ready, so while it waits it HOLDS them:
   *  EDTs of this or another rank that need those blocks wait with it,
   *  whichever workers are idle.  Its group, its completion and its depth are
   *  as with no worker named.  A worker takes first the EDTs that named it, in
   *  the order they became runnable, but for those that a push still in
   *  progress on another thread hides from that look; then it takes work as it
   *  does without them, by default from its own deque, newest first, and then
   *  what it can steal (the configuration key scheduler).  Those still queued
   *  when the run ends are abandoned, as an EDT in a deque is.
   *
   *  Name a worker only for work whose worker is free when the work becomes
   *  runnable and that returns to data that worker touched before, such as the
   *  successive parts of one thread of an SPMD region.  For tasks name none:
   *  the runtime balances them over the workers, which it cannot do for an EDT
   *  that named one.  Where edt_steal is set, name a worker also for a body
   *  that reads or writes its process's memory or takes the current rank as
   *  its identity: without one it may run on another rank.  A GPU EDT is
   *  queued by its device, and names no worker. */
  unsigned int worker;
  /** The EDT's kind, or 0 for none.  A program or its compiler that gives EDTs
   *  one id promises that they are expected to take about the same time.  Where
   *  the configuration key edt_steal is set, the ids 1 to 4,095 keep a few long
   *  bodies of a rare kind from standing for how long this rank's bodies are,
   *  which decides how long an idle worker waits before its rank asks another
   *  one for EDTs, and nothing else; an EDT with a larger id is treated as one
   *  without.  A program gives an id the same meaning on every rank.  It
   *  changes nothing the program computes. */
  uint32_t id;
  /** The EDT's depth, its level in the creation tree, is its creator's instead
   *  of one more.  It changes the depth alone: the EDT is placed as without
   *  it, by its rank or, with no rank preference, by its creator's depth. */
  bool same_depth;
  /** Pre-reserved GUID.  NULL_GUID = auto-allocate (default).  When set, it
   *  is an EDT GUID (@c ARTS_GUID_EDT); a GUID of another kind ends the run
   *  with an error.  The GUID's rank is the EDT's home and @c rank is
   *  ignored.  A create of a GUID whose EDT is live (neither completed nor
   *  destroyed) waits, parked at the home, until that EDT completes or is
   *  destroyed, and then installs as the GUID's next EDT.  Two creates of one
   *  GUID with no end of life between them are undefined: one of them stays
   *  parked. */
  arts_guid_t guid;
  /** Group to join.  NULL_GUID = the creator's current group (default; an
   *  EDT created outside any EDT has none).  A group is counted by a simple
   *  latch event.  The creating rank INCRs it before this EDT can run, and
   *  the EDT DECRs it once, when it completes (after its data blocks are
   *  released, so a successor the latch wakes sees its writes) or when it is
   *  destroyed instead.  What this EDT creates joins the same group unless
   *  its own hint names another.  The latch must be an event created on the
   *  creating rank with the default rank, which is installed here when its
   *  create returns, since only a local INCR is ordered before the member's
   *  DECR.  An EDT that names in a hint a group that its own body neither
   *  created nor got from its own call of @c arts_current_group() must itself
   *  name a worker where edt_steal is set: run by another rank, it would name
   *  another rank's latch.  Naming another rank's latch is undefined (a Debug
   *  build refuses it), and so is a latch homed here whose create was made on
   *  another rank (not refused: its install may not have reached this rank).
   *  A member that runs on another rank joins through a local proxy of the
   *  latch.
   *
   *  Opening a group: create the latch with count 1, the opener's own count
   *  (@c ARTS_EVENT_HINT_LATCH(1)); create the members with this field set;
   *  wire the successor (@c arts_add_dependence of the latch); then DECR the
   *  latch (@c arts_event_satisfy_slot on @c ARTS_EVENT_LATCH_DECR_SLOT).  A
   *  group with no member fires at that DECR.  The opener makes every
   *  registration on the latch before its DECR, from the latch's home, and
   *  DECRs only after its last direct create of a member: a later create or
   *  registration may meet a fired latch.  The DECR is an ordinary satisfy:
   *  a successor sees the opener's writes to a block only if the opener
   *  released the block before it.  A successor is not a member of the
   *  group it waits for (one created by a member would wait for itself).
   *
   *  Groups are independent counters: an EDT has one group, and naming one
   *  here leaves the creator's group.  For the opener's current group to wait
   *  for the new group too, the opener INCRs @c arts_current_group() and
   *  wires the new latch's fire to its DECR slot, both before its own DECR of
   *  the new latch.  The latch's lifetime (lingering, @c arts_event_destroy,
   *  @c auto_destroy, a consumer count) is the program's choice, as for any
   *  event. */
  arts_guid_t group;
  /** Completion event.  NULL_GUID = none (default).  When set, the runtime
   *  DECRs this event once, when this EDT completes, after its data blocks
   *  have been released, carrying the result GUID the body registered with
   *  @c arts_edt_set_result (NULL_GUID if it registered none).  An EDT
   *  destroyed instead of run does not satisfy it.  Never inherited, and
   *  unrelated to @c group: it fires at this EDT's own completion, while
   *  the EDT's group may still be open.  The event's latch count is the
   *  number of completions it waits for. */
  arts_guid_t completion_event;
} arts_edt_hint_t;

/* The hint macros below are C compound literals with designated initializers;
 * C++ code value-initializes the hint struct and assigns its fields.  A field
 * an initializer leaves out is zero, and a zero-initialised EDT hint names rank
 * 0 and worker 0: give rank and worker, or start from the defaults. */
#define ARTS_EDT_HINT_DEFAULTS                                                 \
  ((arts_edt_hint_t){.rank = ARTS_HINT_CURRENT_RANK,                           \
                     .worker = ARTS_HINT_ANY_WORKER,                           \
                     .id = 0u,                                                 \
                     .same_depth = false,                                      \
                     .guid = NULL_GUID,                                        \
                     .group = NULL_GUID,                                       \
                     .completion_event = NULL_GUID})

/** Hint passed to @c arts_db_create.
 *
 *  @c access_offset and @c access_size are reserved for a future
 *  fine-grained slicing feature.  The current runtime accepts but
 *  ignores them; downstream code may already pass slice info that will
 *  become live in a follow-up patch. */
typedef struct {
  /** Target node rank.  ARTS_HINT_CURRENT_RANK | a rank of the run (any
   *  other value ends the run at the create).  Default
   *  ARTS_HINT_CURRENT_RANK. */
  unsigned int rank;
  /** Reserved for future fine-grained slice access.  Default 0. */
  uint64_t access_offset;
  /** Reserved for future fine-grained slice access.  Default UINT64_MAX
   *  (= entire DB). */
  uint64_t access_size;
} arts_db_hint_t;

#define ARTS_DB_HINT_DEFAULTS                                                  \
  ((arts_db_hint_t){.rank = ARTS_HINT_CURRENT_RANK,                            \
                    .access_offset = 0,                                        \
                    .access_size = UINT64_MAX})

/** @} */

/** @} */ /* end hint_type */

/* ========================================================================= */
/** @defgroup dep_types Dependency Types
 *  Structures and function-pointer types used to wire EDT dependencies.
 *  @{ */

/**
 * @brief Describes a single dependency slot delivered to an EDT, or given to
 * its creation (@c arts_edt_create, which reads @c guid and @c mode).
 *
 * The mode is the one the slot's satisfaction carried: that of
 * @c arts_edt_satisfy_slot or @c arts_add_dependence, that of the slot's entry
 * in the creation's @c depv, or, for a slot an event satisfies, that of the
 * registration (@c arts_event_add_dependence_to_edt, @c arts_add_dependence or
 * @c arts_event_try_dependence_to_edt).  A try that took nothing leaves
 * @c NULL_GUID in DB_MODE_SCALAR, whatever mode it asked for.  In the body,
 * @c arts_db_downgrade_release() turns the DB_MODE_RW of the block's slots into
 * DB_MODE_RO, @c arts_db_release() and the holder's own @c arts_db_destroy()
 * clear them (@c NULL_GUID, NULL, DB_MODE_NULL), and @c arts_db_publish()
 * leaves them as they are.
 * User EDTs typically read @c guid / @c ptr and ignore @c mode.
 */
typedef struct {
  /** The word the slot was given: in DB_MODE_RO or DB_MODE_RW a DataBlock's
   *  word, its start or any other word of the block, or @c NULL_GUID for no
   *  block; in DB_MODE_SCALAR a 64-bit value. */
  arts_guid_t guid;
  /** In DB_MODE_RO or DB_MODE_RW, the address on this rank of the byte
   *  @c guid names (arts_db_offset bytes past the block's first byte, an
   *  offset below the block's length); NULL when the slot holds no payload:
   *  DB_MODE_SCALAR, @c NULL_GUID, or a block of size zero. */
  void *ptr;
  /** The mode, as above; DB_MODE_NULL in a slot that holds nothing: one the
   *  body has released, or one that was never satisfied because another slot
   *  was satisfied twice. */
  arts_db_access_mode_t mode;
} arts_edt_dep_t;

/**
 * @brief Function signature for Event-Driven Tasks (CPU and GPU).
 */
typedef void (*arts_edt_t)(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]);

/** @} */ /* end dep_types */

/* ========================================================================= */
/** @defgroup program_entry Program entry
 *  @{ */

/**
 * @brief The program's one entry, which a program must define.
 *
 * The runtime creates it on rank 0 once rank 0's threads are up, with
 * @c paramv[0] = @c argc and @c paramv[1] = @c argv (rank 0's process
 * arguments, a pointer valid on rank 0 only).  Everything else, on every
 * rank, starts from EDTs it creates (see "Program Structure" in
 * @c docs/getting_started/quickstart.rst).
 *
 * The program defines it in an object file the link includes.  This
 * declaration gives it default visibility, so a program compiled with hidden
 * visibility by default still exports it to the shared runtime library.  The
 * runtime library refers to it by a weak reference, so a program that calls
 * @c arts_rt with no definition links, and arts_rt refuses to start it; a
 * definition only in an archive member nothing else pulls (a weak reference
 * pulls none) is refused the same way.
 *
 * @param paramc Number of static parameters (2).
 * @param paramv Parameter array: paramv[0]=argc, paramv[1]=(uint64_t)argv.
 * @param depc   Number of dependency slots (0).
 * @param depv   Dependency array (empty).
 */
extern __attribute__((visibility("default"))) void
main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
         arts_edt_dep_t depv[]);

/** @} */ /* end program_entry */

/* ========================================================================= */
/** @defgroup event_slots Event Slot Types
 *  @{ */

/** Slot constants for latch-event signaling. */
typedef enum {
  ARTS_EVENT_LATCH_DECR_SLOT = 0, /**< Decrement the latch counter. */
  ARTS_EVENT_LATCH_INCR_SLOT = 1, /**< Increment the latch counter. */
} arts_latch_event_slot_t;

/** @} */ /* end event_slots */

/* ========================================================================= */
/**
 * @defgroup event_hint Event creation hint
 *
 * Every ARTS event is one of two kinds, selected by `channel`:
 *
 *   - simple (latch) — `latch` is the initial trigger counter; each
 *     LATCH_DECR satisfy decrements it, each LATCH_INCR satisfy increments
 *     it, and the event fires when a decrement brings it to exactly 0 —
 *     never at creation and never on an increment.  Default 1 (single
 *     satisfy fires).  Firing is once per event: the event lingers,
 *     serving every later `add_dependence` from the stored fire data until
 *     it is reclaimed, by `arts_event_destroy`, at the fire when
 *     `auto_destroy`, or when a declared `nb_deps` consumer count reaches
 *     zero.  A satisfy past the fire is silently absorbed while the event
 *     lingers.
 *   - channel — multi-fire FIFO; it pairs satisfies with dependences and
 *     tries in arrival order.  All fields except `rank` and `guid` are
 *     ignored.
 *  @{ */
typedef struct {
  /** Target node rank.  ARTS_HINT_CURRENT_RANK = current node (default). */
  unsigned int rank;
  /** Initial latch counter.  Default 1.  Fires when a LATCH_DECR satisfy
   *  (one decrement per satisfy) brings it to exactly 0. */
  int32_t latch;
  /** If true, this is a CHANNEL event: a multi-fire FIFO that pairs
   *  satisfies with dependences and tries in arrival order.  All other hint
   *  fields except `rank` and `guid` are ignored.  Default false. */
  bool channel;
  /** Pre-reserved GUID.  NULL_GUID = auto-allocate (default).  When non-zero,
   *  it is an event GUID (@c ARTS_GUID_EVENT); a GUID of another kind ends
   *  the run with an error.  The GUID's home rank is authoritative and
   *  overrides @c rank above.  A create of a GUID whose event is live waits,
   *  parked at the home, until that event is destroyed, and then installs as
   *  the GUID's next event.  Two creates of one GUID with no destroy between
   *  them are undefined: one of them stays parked. */
  arts_guid_t guid;
  /** If true, the event is detached from its GUID the instant it fires
   *  instead of lingering for late binders, so every dependence added on it
   *  and every other satisfy of it must reach it before the satisfy that
   *  fires it: one that arrives later finds no event.  Immutable after
   *  creation — there is no runtime setter.  Default false
   *  (fire-and-linger). */
  bool auto_destroy;
  /** Discard incoming payloads and publish NULL_GUID when a simple event fires.
   *  Default false; ignored for channels. Immutable after creation. */
  bool discard_data;
  /** Number of dependences this event expects, for the single-fire flavours
   *  that declare one.  0 = undeclared, and the event then lingers after it
   *  fires: with no count the runtime cannot tell "no more consumers" from
   *  "one still in flight", and ARTS delivers messages out of order across
   *  ranks, so a bind can legally arrive after the satisfy it depends on.
   *  Declaring the count is what makes reclaiming the event safe — it is the
   *  standard's OCR_EVENT_COUNTED_T, and the only way to get a single-fire
   *  event back.  Over-declaring leaks it; under-declaring destroys it while a
   *  bind is still coming, and that bind then waits forever. */
  uint32_t nb_deps;
} arts_event_hint_t;

/** OCR LATCH_T — counter event.  Argument is the initial counter value;
 *  fires when a DECR satisfy brings the counter to exactly 0. */
#define ARTS_EVENT_HINT_LATCH(counter_init)                                    \
  ((arts_event_hint_t){.rank = ARTS_HINT_CURRENT_RANK,                         \
                       .latch = (counter_init),                                \
                       .channel = false,                                       \
                       .guid = NULL_GUID})

/** Default values: single satisfy fires, then fire-and-linger.  The lingering
 *  single-fire OCR flavors (ONCE, IDEMPOTENT, STICKY) are this event: their
 *  distinct auto-destroy timing and over-satisfy error are subsumed by the
 *  fire-and-linger + silent-over-satisfy model.  COUNTED is not — its
 *  declared consumer count is real and is what reclaims the event (see the
 *  macro below). */
#define ARTS_EVENT_HINT_DEFAULTS ARTS_EVENT_HINT_LATCH(1)

/** OCR COUNTED_T — fires once, then self-destroys when all `n` declared
 *  dependences have registered.  See arts_event_hint_t::nb_deps. */
#define ARTS_EVENT_HINT_COUNTED(n)                                             \
  ((arts_event_hint_t){.rank = ARTS_HINT_CURRENT_RANK,                         \
                       .latch = 1,                                             \
                       .channel = false,                                       \
                       .nb_deps = (n),                                         \
                       .guid = NULL_GUID})

/** OCR CHANNEL_T — multi-fire FIFO event that pairs satisfies with
 *  dependences and tries in arrival order. */
#define ARTS_EVENT_HINT_CHANNEL                                                \
  ((arts_event_hint_t){                                                        \
      .rank = ARTS_HINT_CURRENT_RANK, .channel = true, .guid = NULL_GUID})
/** @} */

/* ========================================================================= */

/**
 * @brief Thread-safe printf that serializes output across ARTS workers.
 * @return Number of characters written (excluding the rank prefix).
 */
int arts_printf(const char *format, ...);

/* ========================================================================= */
/** @defgroup runtime Runtime Lifecycle
 *  @{ */

/**
 * @brief Entry point to the ARTS runtime.
 *
 * Reads @c arts.cfg, initializes threading and networking, schedules
 * main_edt() on rank 0, and runs the rank until its end.  A program defines
 * main_edt() as described there; arts_rt refuses one the runtime sees none
 * of, with a non-zero return.
 *
 * Past that check arts_rt never returns: a rank ends its process itself
 * (see arts_shutdown), and a process that starts the ranks of a run ends
 * with the highest status a rank ended with.
 *
 * @param argc Argument count from main().
 * @param argv Argument vector from main().
 * @return 1 when no main_edt reached the runtime; it returns in no other
 *         case.
 * @see arts_shutdown
 * @see arts_app_exit_status
 */
int arts_rt(int argc, char **argv);

/**
 * @brief The program's own exit status, folded into the rank's.
 *
 * The runtime defines a weak default returning 0; a program defines it to
 * carry a verdict its tasks reached out of the run.  The runtime reads it
 * when a rank's end begins and again as it ends the process, on the thread
 * that ends the rank while other runtime threads may still run, and the
 * rank's status is the highest of it and the end's own.
 */
int arts_app_exit_status(void);

/**
 * @brief End the run.
 *
 * Does not return to its caller: the calling thread ends its rank, which
 * ends its process with status 0 or a higher status set by
 * arts_app_exit_status(), and tells the peers it has contacted.  The caller
 * loses every statement after the call and its EDT's completion: the body
 * does not return, its dependences and creator holds are not released, its
 * completion event is not satisfied, its group is not decremented and the
 * runtime does not count it as finished.  A call made after another thread
 * began the end does not return either.  Nothing waits for another EDT or
 * for another rank.
 *
 * @see arts_rt
 */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_shutdown(void);

/**
 * @brief End the run with an error code.
 *
 * Ends the run as arts_shutdown() does, with a status of at least
 * @p error_code, and does not return.  It may be called from any thread.
 * The end flushes every stdio stream, as exit() does, and therefore waits
 * for a stream another thread is in the middle of using; a stream held
 * longer than the end's time bound ends the process at that bound.
 *
 * @param error_code Process exit code (0-255).
 */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_abort(uint8_t error_code);

/** @} */ /* end runtime */

/* ========================================================================= */
/** @defgroup guid GUID Management
 *  Globally Unique Identifiers (GUIDs) and GUID ranges.
 *  @{ */

/**
 * @brief Reserve a GUID of the given @p kind on node @p rank.
 *
 * A reserved GUID is private to the reserving EDT and is shared only by
 * passing it on (see "Names shared across ranks" in
 * @c docs/programming_model/guids.rst).
 *
 * @param kind  @c ARTS_GUID_EDT or @c ARTS_GUID_EVENT; any other value ends
 *              the run with an error (a data block's GUID is issued by its
 *              create).
 * @param rank  A live rank (below the rank count), or
 *              @c ARTS_HINT_CURRENT_RANK for the calling rank; any other
 *              value is refused.
 * @return A new GUID.
 */
arts_guid_t arts_guid_reserve(arts_guid_kind_t kind, unsigned int rank);

/**
 * @brief Check whether @p guid is local to this node.
 *
 * @param guid GUID to test.
 * @return @c true if the GUID's home is this node (@c arts_guid_get_rank),
 *         @c false otherwise, NULL_GUID included.
 */
bool arts_guid_is_local(arts_guid_t guid);

/**
 * @brief Return the rank of the node that owns @p guid.
 *
 * The GUID's top 12 bits hold its home rank plus one, so a run has at most
 * ARTS_RANK_LIMIT (4094) ranks.  A word whose top 12 bits are zero (NULL_GUID
 * among them) decodes to 4095 and a round-robin range's start word to 4094;
 * neither is a rank of any run.  Every word of a DataBlock decodes to the
 * block's home (as arts_db_home).
 *
 * @param guid GUID to query.
 * @return Node rank.
 */
unsigned int arts_guid_get_rank(arts_guid_t guid);

/**
 * @brief Return the kind of the object @p guid names (see arts_guid_kind_t).
 *
 * It answers for an object's own name: an EDT's or an event's GUID, a
 * DataBlock's start (the name its create returned), NULL_GUID
 * (@c ARTS_GUID_RESERVED).  It cannot tell a value from a name: a value whose
 * top 12 bits are not zero decodes to the kind its low bits spell, and so does
 * a word inside a DataBlock other than its start.
 *
 * @param guid GUID to query.
 * @return The kind its bits decode to.
 */
arts_guid_kind_t arts_guid_get_kind(arts_guid_t guid);

/**
 * @brief Reserve a contiguous range of @p size GUIDs on node @p route.
 *
 * Returns the start GUID of the range.  Use @c arts_guid_from_index() to
 * access individual GUIDs within the range.  A reserved range is private to
 * the reserving EDT and is shared only by passing it on (see "Names shared
 * across ranks" in @c docs/programming_model/guids.rst).
 *
 * @param kind  @c ARTS_GUID_EDT or @c ARTS_GUID_EVENT, the kind of every GUID
 *              in the range; any other value ends the run with an error (a
 *              data block's GUID is issued by its create).
 * @param size  Number of GUIDs to allocate.
 * @param rank  Target node rank.  Special values:
 *              - @c ARTS_HINT_CURRENT_RANK — pin all GUIDs to the calling rank
 *              - @c ARTS_HINT_ROUND_ROBIN — distribute homes across ranks
 *                (`home = idx % nrank` in @c arts_guid_from_index).  The
 *                returned range GUID encodes a sentinel rank field; only
 *                @c arts_guid_from_index / @c arts_guid_index_from
 *                interpret it correctly.  Caller must broadcast this range
 *                GUID to every rank that will derive children.
 * @return The start GUID of the range, or @c NULL_GUID when @p size is 0.  A
 *         rank that is not live (and not one of the special values above) or
 *         an exhausted GUID slice aborts the run.
 * @see arts_guid_from_index, arts_guid_index_from
 */
arts_guid_t arts_guid_reserve_range(arts_guid_kind_t kind, unsigned int size,
                                    unsigned int rank);

/**
 * @brief Get the GUID at @p idx offset from @p range_guid (no bounds check).
 *
 * This is the OCR-style index-based accessor.  The caller is responsible
 * for ensuring @p idx is within the range.
 *
 * @param range_guid The start GUID of a range of EDTs or events.  A GUID of
 *                   any other kind (a data block's, NULL_GUID) names no range
 *                   and ends the run with an error.
 * @param idx        Zero-based offset.
 * @return The GUID at the requested offset.
 */
arts_guid_t arts_guid_from_index(arts_guid_t range_guid, unsigned int idx);

/**
 * @brief Compute the index of @p guid relative to @p range_guid.
 *
 * Returns -1 if the two GUIDs differ in type or rank, or if
 * @p guid precedes @p range_guid.
 *
 * @param range_guid The start GUID of a range of EDTs or events.  A GUID of
 *                   any other kind (a data block's, NULL_GUID) names no range
 *                   and ends the run with an error.
 * @param guid       The GUID to look up.
 * @return Zero-based index, or -1 on mismatch.
 */
int64_t arts_guid_index_from(arts_guid_t range_guid, arts_guid_t guid);

/** @} */ /* end guid */

/* ========================================================================= */
/** @defgroup edt Event-Driven Tasks (EDT)
 *  Create, signal, and destroy asynchronous task units.
 *  @{ */

/**
 * @brief Create an EDT.
 *
 * The EDT will execute @p func_ptr once all @p depc dependency slots have
 * been satisfied: by the creation, through @p depv, or later, by
 * @c arts_edt_satisfy_slot, @c arts_add_dependence or an event's fire.  All
 * optional fields (target rank, worker, pre-reserved GUID, group, completion
 * event, depth) are carried in the hint struct.  Pass @c NULL, or a hint with
 * @c rank == ARTS_HINT_ANY_RANK, for "no placement preference": the EDT is
 * placed by its creating node's rotation over the ranks while its creator's
 * depth is below the configuration key nohint_edt_spread_depth, and on the
 * creating rank otherwise.  The rotation gives each rank turns in proportion to
 * its workers, spread evenly; where all have as many workers it is rank 0 to
 * the last, again and again.  An EDT's depth is its level in the creation tree:
 * 0 for the main EDT and, for every other, its creator's plus one, or its
 * creator's own when the hint sets same_depth; the hint's rank never changes
 * it.  The key's default is above every depth.  A NULL hint also inherits the
 * caller's current group.
 *
 * @par The slots given at creation
 * @p depv is NULL, and no slot is given, or an array of @p depc entries, one a
 * slot, each read by its @c mode alone:
 *   - DB_MODE_RO, DB_MODE_RW or DB_MODE_SCALAR: the creation satisfies the
 *     slot with @c guid in this mode, as
 *     @c arts_edt_satisfy_slot(edt, i, guid, mode) by the creator.  @c guid is
 *     the slot's word, any 64 bits: in DB_MODE_RO or DB_MODE_RW always a
 *     DataBlock's word, at any offset, and in DB_MODE_SCALAR a value; it is
 *     never read as an event.  It travels with the creation to the EDT's home,
 *     whichever rank that is;
 *   - DB_MODE_NULL: the slot is not given and @c guid is ignored.  A later
 *     satisfy, or the fire of an event the EDT is registered on, brings the
 *     slot's word and mode.  A zero-initialised entry is such an entry;
 *   - any other value ends the run with a fatal error.
 *
 * An event is never given here: its slot is left DB_MODE_NULL, and the EDT is
 * registered on it (@c arts_event_add_dependence_to_edt) after the creation, or
 * before it under a reserved GUID (@c arts_edt_hint_t.guid).
 *
 * The EDT waits for as many satisfactions as it has slots not given.  One with
 * none is ready at its creation, as one with no slot is, and may run before the
 * call returns.  A given slot has been satisfied: a later satisfy of it is a
 * second one, which overwrites the slot and is counted like any other.
 *
 * @param func_ptr Function to execute.
 * @param paramc   Number of static parameters.
 * @param paramv   Array of @p paramc uint64_t values copied into the closure.
 * @param depc     Number of dependency slots.
 * @param depv     The slots given at creation, as above: NULL, or @p depc
 *                 entries, read during the call, before the EDT can run, so
 *                 the array may lie in a block the EDT writes.  @c ptr is
 *                 ignored.
 * @param hint     Placement and optional features (rank, worker, id,
 *                 same_depth, guid, group, completion_event).
 *                 NULL = no preference, as above.
 * @return GUID of the EDT (== hint->guid when pre-reserved), whether the
 *         create installed at once or parked behind the GUID's live EDT;
 *         NULL_GUID if the EDT could not be built.
 * @see arts_add_dependence, arts_edt_satisfy_slot, arts_edt_destroy
 */
arts_guid_t arts_edt_create(arts_edt_t func_ptr, uint32_t paramc,
                            const uint64_t *paramv, uint32_t depc,
                            const arts_edt_dep_t *depv,
                            const arts_edt_hint_t *hint);

/**
 * @name Process arguments as EDT parameters
 * The parameter words that carry an argument vector:
 * @c [argc][len_0][bytes_0 ...][len_1][bytes_1 ...]..., each argument's bytes
 * NUL-terminated and padded to a word; @c len_i counts the bytes without the
 * NUL.  Parameters are copied with the EDT, so a block packed on one rank
 * reads the same on every rank.
 * @{ */

/** Words the block takes, or 0 when argc is negative or the block would not
 *  fit in a uint32_t (a valid block always takes at least one word). */
uint32_t arts_argv_paramc(int argc, const char *const *argv);

/** Packs @p argv into @p paramv, which holds arts_argv_paramc(argc, argv)
 *  words. */
void arts_argv_to_params(int argc, const char *const *argv, uint64_t *paramv);

/** argc of the block in paramv[0, paramc), or -1 when it is malformed or runs
 *  past @p paramc. */
int arts_argv_count(const uint64_t *paramv, uint32_t paramc);

/** Fills argv[0..argc) with pointers into @p paramv (read-only, valid for the
 *  EDT body) and argv[argc] = NULL.  Returns argc, or -1 (argv untouched) when
 *  the block is malformed or runs past @p paramc, or when argc >= @p max. */
int arts_argv_from_params(const uint64_t *paramv, uint32_t paramc,
                          const char **argv, int max);

/** @} */

/**
 * @brief Register the calling EDT's result.
 *
 * Call from inside an EDT body.  The runtime delivers the registered result
 * by satisfying the EDT's completion event
 * (@c arts_edt_hint_t.completion_event) strictly after the EDT's data blocks
 * have been released, so a consumer woken by the completion event can never
 * acquire one of this EDT's data blocks before the writes are published.  A
 * later call replaces the value; without a call the completion event fires
 * with NULL_GUID.  No-op for EDTs created without a completion event, or
 * outside a running EDT.  A DB_MODE_SCALAR consumer receives opaque bits; RO/RW
 * consumers acquire the payload as a DB GUID.
 */
void arts_edt_set_result(arts_guid_t result_guid);

/** How a slot of the running EDT got its block, as the acquire census of the
 *  runtime's counters classified it. */
typedef enum {
  ARTS_ACQUIRE_UNKNOWN = 0, /**< No verdict. */
  /** This rank held what the acquisition needed. */
  ARTS_ACQUIRE_LOCAL = 1,
  /** The permission or the copy came from another rank. */
  ARTS_ACQUIRE_REMOTE = 2,
} arts_acquire_kind_t;

/** The answer of @c arts_edt_dep_acquire. */
typedef struct {
  arts_acquire_kind_t kind;
  /** Nanoseconds from the acquisition reaching its block's protocol to its
   *  resolution; 0 unless the runtime was built with a TIME_DB_ACQUIRE_*
   *  counter. */
  uint64_t wait_ns;
} arts_dep_acquire_t;

/**
 * @brief The acquisition behind a slot of the running EDT, as the runtime
 * measured it.
 *
 * A measurement, not a property of the program: the verdict is the one
 * NUM_DB_ACQUIRE_LOCAL_HIT and NUM_DB_ACQUIRE_REMOTE count the acquisition
 * with, and it exists only in a runtime built with one of those counters, of
 * TIME_DB_ACQUIRE_LOCAL and TIME_DB_ACQUIRE_REMOTE or of the four
 * TIME_WORKER_IDLE_* parts.  A runtime built with none of these keeps no
 * verdict and answers ARTS_ACQUIRE_UNKNOWN and 0 for every slot.  A program
 * that knows what each of its slots holds can tally the answers by its own
 * kinds of block.
 *
 * @c kind is also ARTS_ACQUIRE_UNKNOWN when no EDT runs on the calling
 * thread, when @p slot is not a slot of the running EDT, and for a slot whose
 * acquisition those counters do not count: one that acquired no block
 * (DB_MODE_SCALAR, NULL_GUID) among them, and for every slot of an EDT that
 * runs on another rank than the one that acquired its blocks (edt_steal).
 * Slots of one EDT that name one block share one acquisition, and each of
 * them reports it.  A block the body holds by its own call (the hold of
 * @c arts_db_create) has no slot.
 *
 * @param slot A dependence slot of the running EDT.
 */
arts_dep_acquire_t arts_edt_dep_acquire(uint32_t slot);

/**
 * @brief Store this rank's counters, as they stand now, in this rank's
 * counter record under @p mark.
 *
 * Call it from an EDT; a call from a thread that is not one of the runtime's
 * does nothing.
 *
 * A measurement, not a property of the program: the call changes nothing a
 * program can observe, and in a runtime built with no counter it does
 * nothing.  Each call adds one entry to the rank's record: @p mark, two
 * instants, and a value of every counter the runtime was built with, the
 * first instant taken before any counter is read and the second after the
 * last.  A value is the reduction of the rank's per-thread rows, each read
 * once, and each row's value is one the row had at some instant between the
 * two, a timer that is running counted up to the instant it was read.  A
 * timer whose thread sat inside a start or a stop of it for longer than the
 * call waits for (one second) is taken without its open interval, and the
 * call may wait that long for each such timer.  A reading that overlaps the
 * start of a timer may also miss an interval no longer than the delay of one
 * store, never the time its thread was off its CPU; one that overlaps a stop
 * may count up to its own instant, past the stop's, and no later reading
 * returns less.
 *
 * The entries hold values since the start of the run, so what a part of the
 * run counted is the difference of the entries at its two ends.  The time a
 * rank's threads spent in states that exclude one another, from one entry to
 * a later one, is no more than the number of threads times the span from the
 * first instant of the one to the second instant of the other, to within that
 * delay of a store, unless the earlier entry left a timer's open interval
 * out, which the later one then counts from its start.
 *
 * An entry takes under a kilobyte and is kept until the rank writes its
 * record at the end of the run, so the call belongs at the ends of a
 * program's phases, not in a loop.
 *
 * The call acts on the calling rank alone.  A program that wants a part of
 * its run on every rank creates, once that part's work is complete, one EDT
 * on each rank that makes the call (with edt_steal set each names a worker,
 * so that it runs on the rank it is created for), and makes what follows
 * depend on them.  An entry then holds every count made by work that happens
 * before its call and none of the work that follows: creations, acquisitions
 * with their local or remote verdict, and completions are counted before the
 * body they belong to runs or before its completion is signalled.  What the
 * runtime counts after a completion was signalled or on a message's way may
 * fall into the next entry, for example: bytes and messages sent and received,
 * invalidation rounds and their acknowledgements, the time of a payload's
 * transfer, the destruction of an event after it fired, and the time of the
 * satisfy and of the walk that made the calling EDT ready.
 *
 * A call made while other work of the rank runs reads the rows one after
 * another, so its entry is not one cut through all of them.  A counter that
 * only grows then lies between its values at the entry's two instants; one
 * whose rows rise on one thread and fall on another (the memory footprint,
 * the held bytes) is a sum in which what moved between two reads is counted
 * on one side only.
 *
 * @param mark The program's number for this point; the record keeps every
 *             call, ordered by the entries' first instants.
 */
void arts_counter_mark(uint32_t mark);

/**
 * @brief Cancel a freshly-created EDT, removing its GUID from the routing
 * table.
 *
 * A pre-runnable EDT (unsatisfied dependency slots remain) is detached and
 * never runs.  An EDT whose dependences are all satisfied must not be
 * destroyed: it may already run, or be on another rank, and the call then has
 * no EDT to act on.
 *
 * The caller MUST NOT access the EDT's GUID via arts_add_dependence,
 * arts_event_add_dependence_to_edt or arts_event_try_dependence_to_edt (as
 * destination) or arts_edt_satisfy* concurrently with, or after, the destroy:
 * using a destroyed GUID is undefined, and so is a satisfy that races the
 * destroy.  In practice the safe pattern is to
 * cancel a just-created EDT before wiring any dependence into it, which holds
 * only while a slot of it is not given: one whose creation gave every slot, as
 * one with no slot, is runnable at once and may have run.
 *
 * A completed EDT needs no destroy: its completion retires its GUID, and a
 * destroy that reaches the home after that waits for the GUID's next install.
 * @c NULL_GUID names no EDT: the call does nothing and sends nothing.
 *
 * @param guid GUID of the EDT to cancel.
 */
void arts_edt_destroy(arts_guid_t guid);

/** @} */ /* end edt */

/* ========================================================================= */
/** @defgroup event Events
 *  Latch-based event synchronization primitives.
 *  @{ */

/**
 * @brief Create a generic event with the given hint.
 *
 * Behavior is fully determined by @p hint.  Pass @c NULL for OCR ONCE_T
 * defaults.  The runtime is kind-unaware: there is no event type tag.
 *
 * When @c hint->guid is non-zero the GUID is pre-reserved (labeled-GUID
 * path) and the GUID's rank is the event home.  A create of a GUID whose
 * event is live waits, parked at the home, until that event is destroyed, and
 * then installs as the GUID's next generation.
 *
 * @param hint Hint snapshot (NULL = ARTS_EVENT_HINT_DEFAULTS).
 * @return The event GUID (== hint->guid when pre-reserved), whether the
 *         create installed at once or parked.  An allocation failure aborts
 *         the run, on the creating rank or at the home that receives a remote
 *         create; the call never returns NULL_GUID.
 * @see arts_event_satisfy_slot, arts_event_destroy
 */
arts_guid_t arts_event_create(const arts_event_hint_t *hint);

/**
 * @brief Satisfy an event with the conventional DECR slot.
 *
 * Convenience wrapper equivalent to
 * @c arts_event_satisfy_slot(event_guid, data_guid,
 * ARTS_EVENT_LATCH_DECR_SLOT). Aligned with OCR's @c ocrEventSatisfy(g, d). Use
 * this in the common case; only call @c arts_event_satisfy_slot directly when
 * you need INCR.
 */
void arts_event_satisfy(arts_guid_t event_guid, arts_guid_t data_guid);

/**
 * @brief Signal an event slot.
 *
 * Slots: ARTS_EVENT_LATCH_DECR_SLOT (decrement counter, optionally
 * carrying a data GUID), ARTS_EVENT_LATCH_INCR_SLOT (increment counter; a
 * fatal error for a @c channel event).  A simple event fires when a
 * decrement brings its counter to exactly 0; after the fire both slots are
 * absorbed.
 *
 * Cross-rank: the call is forwarded to the event's home rank via
 * MSG_EVENT_SATISFY_SLOT.  Callers MUST NOT attempt to
 * inspect fire state locally (no public API exposes it).  @c NULL_GUID as
 * @p event_guid names no event: the call does nothing and sends nothing (and
 * so does arts_event_satisfy).
 */
void arts_event_satisfy_slot(arts_guid_t event_guid, arts_guid_t data_guid,
                             uint32_t slot);

/**
 * @brief Supply a dependency slot on an EDT directly.
 *
 * Writes @p data_guid / @p mode into @p edt_guid's @p slot and decrements its
 * pending-dependency count, scheduling the EDT once the last dependency
 * lands.  Home-routed: the home rank's handler does the work (forwarded via
 * MSG_EDT_SATISFY_SLOT when @p edt_guid is remote).
 * @p mode says what @p data_guid is: in DB_MODE_RO or DB_MODE_RW a DataBlock's
 * word, any word of the block, or @c NULL_GUID for no block; in
 * DB_MODE_SCALAR an opaque uint64 value, preserved without DB lookup or
 * acquisition, the slot pointer remaining NULL (@c NULL_GUID for a satisfy
 * that only notifies).  Any other mode, DB_MODE_NULL included, ends the run
 * with a fatal error on the calling rank.
 * A @p slot at or above the EDT's @c depc names no dependence of it: the rank
 * that holds the EDT ends the process with a fatal error naming the EDT, the
 * slot and the count, since the caller, possibly on another rank, cannot be
 * told.
 * An EDT takes exactly as many satisfies as its creation left slots not given
 * (@c depc when its @c depv is NULL), control dependences included.  A
 * satisfy that reaches the EDT, while it is still installed, after all of them
 * is the same kind of program error: that rank ends the process with a fatal
 * error naming the EDT and its dependence count.  @c NULL_GUID as
 * @p edt_guid names no EDT: the call does nothing and sends nothing, whatever
 * @p mode is.
 */
void arts_edt_satisfy_slot(arts_guid_t edt_guid, uint32_t slot,
                           arts_guid_t data_guid, arts_db_access_mode_t mode);

/**
 * @brief Register an EDT as a dependent of an event.
 *
 * When @p event fires, its data is delivered to @p edt's @p slot with
 * @p mode, as by @c arts_edt_satisfy_slot.  A dependent registered after the
 * fire is served at once from the data the event keeps while it lingers:
 * until @c arts_event_destroy, and not on an @c auto_destroy event, which is
 * reclaimed at its fire, nor on a counted event whose declared dependents
 * have all registered.  A @c channel event has no such state: it gives each
 * registration one satisfy, in the arrival order of its satisfies,
 * dependences and tries.  Home-routed: the event's home rank does the work
 * (forwarded via MSG_EVENT_ADD_DEPENDENCE when @p event is remote).
 *
 * The entry, not the GUID, tells the event's home what its dependent is, so
 * the calling rank checks both names first: an @p event that is not an event
 * or an @p edt that is not an EDT ends the run with a fatal error naming
 * both GUIDs.  A reserved GUID of the right kind passes before its object is
 * created.  @p mode is the one the event's data is delivered in: DB_MODE_RO,
 * DB_MODE_RW or DB_MODE_SCALAR.  Any other, DB_MODE_NULL included, ends the run
 * there the same way.
 */
void arts_event_add_dependence_to_edt(arts_guid_t event, arts_guid_t edt,
                                      uint32_t slot,
                                      arts_db_access_mode_t mode);

/**
 * @brief Register an event as a dependent of an event.
 *
 * When @p event fires, its data satisfies @p dest_event's @p slot
 * (ARTS_EVENT_LATCH_DECR_SLOT or ARTS_EVENT_LATCH_INCR_SLOT), as by
 * @c arts_event_satisfy_slot, which takes no access mode.  A dependent
 * registered after the fire, or on a @c channel event, is served as
 * @c arts_event_add_dependence_to_edt describes, and the call is home-routed
 * the same way.  An @p event or a @p dest_event that is not an event ends the
 * run with a fatal error naming both GUIDs, on the calling rank.
 */
void arts_event_add_dependence_to_event(arts_guid_t event,
                                        arts_guid_t dest_event, uint32_t slot);

/**
 * @brief Try a channel for an EDT's slot, without queueing.
 *
 * Home-routed, like @c arts_event_add_dependence_to_edt: at the home of
 * @p channel, in the one arrival order of the channel's satisfies,
 * dependences and tries, the oldest satisfy no dependence or try has taken is
 * delivered to @p edt's @p slot with @p mode, as a dependence registered at
 * that moment would receive it; when none is left, the slot is satisfied with
 * @c NULL_GUID in @c DB_MODE_SCALAR and the try leaves nothing on the channel.
 * In @c DB_MODE_SCALAR a taken satisfy whose data is @c NULL_GUID reads like a
 * try that took nothing; a program that must tell them apart tries in
 * @c DB_MODE_RO or @c DB_MODE_RW, or satisfies the channel with non-null
 * words.
 *
 * A try that reaches the home while no event is installed under @p channel
 * waits, as a dependence does, for the next create of that GUID and is
 * decided against it; with no later create it is never answered.
 *
 * The calling rank checks both names first: a @p channel that is not an
 * event or an @p edt that is not an EDT ends the run with a fatal error
 * naming both GUIDs, and so does a @p mode other than DB_MODE_RO, DB_MODE_RW
 * and DB_MODE_SCALAR.  That the event is a channel is checked at its home,
 * which ends the run there with a fatal error naming both GUIDs and the slot,
 * since the caller, possibly on another rank, cannot be told.
 */
void arts_event_try_dependence_to_edt(arts_guid_t channel, arts_guid_t edt,
                                      uint32_t slot,
                                      arts_db_access_mode_t mode);

/**
 * @brief Release a generic event.
 *
 * Removes the route_table entry via atomic claim-and-NULL.  The same GUID
 * may be re-created afterward (the destroyed slot is indistinguishable
 * from an uninitialized slot). Any in-flight satisfies, add_dependences and
 * tries for this GUID are routed through the OoO queue automatically.
 * @c NULL_GUID names no event: the call does nothing and sends nothing.  A
 * channel's unmatched satisfactions and dependences are freed undelivered.
 */
void arts_event_destroy(arts_guid_t guid);

/**
 * @brief Return the group the calling EDT currently belongs to.
 *
 * Returns the group the running EDT joined or inherited, or NULL_GUID if
 * it belongs to none (outside any EDT, too).  For an EDT running on another
 * rank than its group's latch the result is its local proxy of the latch, so
 * the GUID is always homed on the calling rank and an INCR of it is applied
 * locally.
 */
arts_guid_t arts_current_group(void);

/**
 * @brief Wire a source (event, DB or value) to a destination (EDT or event).
 *
 * OCR's polymorphic entry: it reads the kind of @p destination from its GUID
 * and the lowest bit of @p source, and acts as one of the four typed entries —
 * no own wire or handler:
 *   - @c source is an event, @c destination is an EDT
 *                            → as @c arts_event_add_dependence_to_edt;
 *   - @c source is an event, @c destination is an event
 *                            → as @c arts_event_add_dependence_to_event
 *                              (@p mode is not used);
 *   - @c source's lowest bit is clear, @c destination is an EDT
 *                            → @c arts_edt_satisfy_slot;
 *   - @c source's lowest bit is clear, @c destination is an event
 *                            → @c arts_event_satisfy_slot
 *                              (@p mode is not used).
 * A source whose lowest bit is clear (NULL_GUID, a DataBlock's start or any
 * other even word) is delivered at once as a value, whether or not it names a
 * block; @p mode says what it is, and a read or write slot whose word's home
 * is no rank of the run ends the run when the EDT acquires it, while one
 * whose word names no block of its home waits there for that block's create.
 * A DataBlock is passed here by its start: a word inside a block at an odd
 * offset has its lowest bit set and is read as an event's GUID.  Such a word,
 * and a value that may be odd, goes to @c arts_edt_satisfy_slot, or in the
 * @c depv of the EDT's creation, in its mode.  Any other
 * pair is a program error: a @p destination that is neither an EDT nor an
 * event, or a
 * @p source whose lowest bit is set and that names no event (an EDT's GUID
 * among them), ends the run with a fatal error naming both GUIDs.
 * The dep mode rides on the satisfy at fire time (stored in the event's
 * waiter metadata), so there is no separate up-front mode-set message.
 *
 * @param source      Source event GUID, or a value (@c NULL_GUID, a DB's
 *                    name, any even word).
 * @param destination Destination EDT or event GUID.
 * @param slot        Dependency slot on the destination.
 * @param mode        For an EDT, what the slot's word is: @c DB_MODE_RO,
 *                    @c DB_MODE_RW or @c DB_MODE_SCALAR; any other ends the
 *                    run with a fatal error on the calling rank.
 */
void arts_add_dependence(arts_guid_t source, arts_guid_t destination,
                         uint32_t slot, arts_db_access_mode_t mode);

/** @} */ /* end event */

/* ========================================================================= */
/** @defgroup db DataBlocks (DB)
 *  Fixed-size data objects shared between tasks under the build-time memory
 *  model (see docs/programming_model/datablocks.rst and
 *  docs/programming_model/coherence_protocols.rst).
 *  @{ */

/** The largest DataBlock, in bytes: 62 * 2^36 (about 4.26e12).  Beyond it a
 *  block's size has no size-hint encoding; @c arts_db_create ends the run
 *  with an error for a longer one.  A size at or below it that the host cannot
 *  back is populated like any registered allocation and ends through the
 *  kernel's out-of-memory handling. */
#define ARTS_DB_SIZE_MAX ((uint64_t)62 << 36)

/**
 * @name The words of a DataBlock
 *
 * A DataBlock's word is [rank + 1 : 12 | class : 10 | position : 42]: the home
 * rank plus one (ARTS_WORD_RANK_SHIFT), the block's size class
 * (ARTS_WORD_CLASS_SHIFT) and a position (ARTS_WORD_POSITION_MASK).  The class
 * is the size hint of the block's length, [exp : 5 | man : 5] over 64-byte
 * granules; classes 0 to ARTS_DB_CLASS_COUNT - 1 exist, class 0 holding the
 * blocks of size zero and ARTS_DB_SIZE_MAX encoding as the last.  The name
 * arts_db_create returns is the block's start, whose position is a multiple
 * of its class's stride (ARTS_DB_STRIDE_OF_HINT); the word start + k, for k
 * below the block's length, names the block and its byte k, and a block of
 * size zero is named by its start alone.  A word at or past the block's
 * length names nothing defined, though it reduces to the same start: a Debug
 * build ends the run on one wherever the length is known.  Every entry that
 * takes a DataBlock takes any word of it (a dependence slot, arts_db_get_size,
 * arts_db_release, arts_db_downgrade_release, arts_db_publish,
 * arts_db_destroy) and acts on the block its start names; arts_add_dependence
 * takes a block by its start.
 * After a block's destroy its words name nothing defined, and a later block
 * of its size class may take its start.
 *
 * The queries are pure functions of the word, defined on every word and
 * meaningful on a word of a block's form (rank field 1 to ARTS_RANK_LIMIT,
 * class below ARTS_DB_CLASS_COUNT); they say nothing of whether a block of
 * that start exists.  arts_db_start and arts_db_offset read the class table;
 * the others are arithmetic.
 * @{
 */

/** The size classes: hint values 0 to ARTS_DB_CLASS_COUNT - 1.  The class
 *  field's all-ones value, ARTS_DB_CLASS_COUNT, is no class. */
#define ARTS_DB_CLASS_COUNT 1023u

/** The bound in bytes of size class @p h [exp : 5 | man : 5], in 64-bit
 *  arithmetic: 64 * ((32 + man) << (exp - 1)) when exp > 0, else 64 * man.
 *  No block of the class is longer. */
#define ARTS_DB_BOUND_OF_HINT(h)                                               \
  (((uint64_t)(h) >> 5) != 0                                                   \
       ? (UINT64_C(32) + ((uint64_t)(h) & 31u)) << (((uint64_t)(h) >> 5) + 5u) \
       : ((uint64_t)(h) & 31u) << 6)

/** The stride of size class @p h: the bytes from one start of the class to
 *  the next on one rank — its bound, or 64 for class 0. */
#define ARTS_DB_STRIDE_OF_HINT(h)                                              \
  ((uint64_t)(h) == 0 ? UINT64_C(64) : ARTS_DB_BOUND_OF_HINT(h))

/** A size class's row: its stride (ARTS_DB_STRIDE_OF_HINT) and
 *  mul = ceil(2^(63 + s) / stride) with s = ceil(log2 stride), so that
 *  floor(p / stride) = ((2p * mul) >> 64) >> s for every p below 2^63. */
typedef struct {
  uint64_t stride;
  uint64_t mul;
} arts_db_class_t;

/** Row h for every value h of the class field, row ARTS_DB_CLASS_COUNT
 *  included so that the queries are defined on every word.  Constant: the
 *  library defines it with its initializer. */
extern const arts_db_class_t arts_db_class_table[ARTS_DB_CLASS_COUNT + 1];

#ifndef __SIZEOF_INT128__
#error "arts.h needs a compiler that provides unsigned __int128"
#endif

/** The byte of its block that @p word names: its position less its start's,
 *  below its class's stride. */
static inline uint64_t arts_db_offset(arts_guid_t word) {
  const uint64_t w = (uint64_t)word;
  const arts_db_class_t *row =
      &arts_db_class_table[(w >> ARTS_WORD_CLASS_SHIFT) &
                           ((UINT64_C(1) << (ARTS_WORD_RANK_SHIFT -
                                             ARTS_WORD_CLASS_SHIFT)) -
                            1)];
  const uint64_t p = w & ARTS_WORD_POSITION_MASK;
  const unsigned int s = 64u - (unsigned int)__builtin_clzll(row->stride - 1u);
  const uint64_t slot =
      (uint64_t)((__extension__(unsigned __int128)(p + p) * row->mul) >> 64) >>
      s;
  return p - slot * row->stride;
}

/** The start of the block @p word names: @p word less its offset. */
static inline arts_guid_t arts_db_start(arts_guid_t word) {
  return (arts_guid_t)((uint64_t)word - arts_db_offset(word));
}

/** The stride of @p word's size class. */
static inline uint64_t arts_db_stride(arts_guid_t word) {
  return ARTS_DB_STRIDE_OF_HINT(
      ((uint64_t)word >> ARTS_WORD_CLASS_SHIFT) &
      ((UINT64_C(1) << (ARTS_WORD_RANK_SHIFT - ARTS_WORD_CLASS_SHIFT)) - 1));
}

/** The bound in bytes of @p word's size class: no block of the class is
 *  longer; 0 for class 0, the blocks of size zero. */
static inline uint64_t arts_db_size_bound(arts_guid_t word) {
  return ARTS_DB_BOUND_OF_HINT(
      ((uint64_t)word >> ARTS_WORD_CLASS_SHIFT) &
      ((UINT64_C(1) << (ARTS_WORD_RANK_SHIFT - ARTS_WORD_CLASS_SHIFT)) - 1));
}

/** The home rank @p word names: its rank field less one, modulo 4096, as
 *  arts_guid_get_rank answers. */
static inline unsigned int arts_db_home(arts_guid_t word) {
  return (unsigned int)((((uint64_t)word >> ARTS_WORD_RANK_SHIFT) + 4095u) &
                        4095u);
}

/** @} */

/**
 * @brief Create a DataBlock of @p len bytes.
 *
 * A DataBlock (DB) is the main memory abstraction used in ARTS to share data
 * between tasks.  Access mode is specified at dependency time via
 * arts_add_dependence(), not at creation.
 *
 * The block's name is one of its home rank's.  A create whose home is the
 * calling rank returns at once; one whose home is another rank takes the
 * name from the calling rank's supply of that rank's names of the block's
 * size class and returns at once too, with or without
 * @c ARTS_DB_PROP_NO_ACQUIRE, but for one that finds the supply empty, whose
 * calling worker sleeps until the home's batch of names brings it one (the EDT
 * does not switch).  In a build that keeps payloads in a CXL store
 * (ARTS_USE_CXL), a create of an @c ARTS_DB block with bytes, whatever its
 * home, also takes the block's slot in the store under a lock the ranks share,
 * and waits while another rank holds it.  A home that is no rank of the run
 * ends the run with an error before anything is sent, for every @p db_type,
 * the GPU kinds included; a GPU kind (ARTS_DB_GPU_PIN, ARTS_DB_GPU) lives on
 * its creating rank, so one hinted at another rank of the run gets
 * @c NULL_GUID with a warning.
 *
 * @param[out] addr    Receives a pointer to the DB payload's first byte
 *                     (uninitialized), 64-byte aligned on every rank.  Set to
 *                     @c NULL when @p flags includes
 *                     @c ARTS_DB_PROP_NO_ACQUIRE.
 * @param      len     Length in bytes, at most @c ARTS_DB_SIZE_MAX; a longer
 *                     block ends the run with an error at the create.
 * @param      db_type Storage/coherence class (ARTS_DB, ARTS_DB_GPU_PIN,
 *                     ARTS_DB_GPU).  ARTS_DB_GPU aborts the run in a
 *                     runtime built without ARTS_USE_GPU.
 * @param      flags   Property bits (@c ARTS_DB_PROP_NONE / @c
 *                     ARTS_DB_PROP_NO_ACQUIRE).
 * @param      hint    Advisory metadata.  @c hint->rank selects the home
 *                     node, a rank of the run; ARTS_HINT_CURRENT_RANK =
 *                     current node.  NULL = no preference: the build's
 *                     no-hint DB home policy picks the rank
 *                     (ARTS_NOHINT_DB_HOME: CREATOR default — first-touch —
 *                     or ROUNDROBIN).
 * @return The block's start: its name, one of its home's, a word of the size
 *         class of @p len whose position is a multiple of the class's stride
 *         (see the words of a DataBlock).
 * @see arts_db_destroy
 */
arts_guid_t arts_db_create(void **addr, uint64_t len, arts_db_types_t db_type,
                           uint16_t flags, const arts_db_hint_t *hint);

/**
 * @brief The size in bytes of a DataBlock the calling EDT holds: the @c len its
 * arts_db_create() was given.
 *
 * An EDT holds a block through a dependence slot in DB_MODE_RO or DB_MODE_RW
 * that acquired it, and through the hold its own arts_db_create() gave it (no
 * @c ARTS_DB_PROP_NO_ACQUIRE), until it releases or destroys the block or
 * ends; arts_db_downgrade_release() and arts_db_publish() keep the hold.  A
 * DB_MODE_SCALAR slot holds nothing.  A call for a block the calling EDT does
 * not hold, NULL_GUID and a word that is no block's included, or from outside
 * any EDT, ends the run with an error.  A word at or past the block's length
 * names nothing defined, as for every entry that takes a block's word.
 * arts_db_size_bound() needs no hold and gives only the bound of the word's
 * size class.
 *
 * The call sends no message and waits for nothing.  It acts on the holds of the
 * EDT running on the calling thread, including from functions its body calls on
 * that thread.
 *
 * @param db Any word of the DataBlock.
 * @return The size of the whole block that @p db 's start (arts_db_start)
 *         names, whichever byte of it @p db names; 0 for a block of size zero.
 */
uint64_t arts_db_get_size(arts_guid_t db);

/**
 * @brief Release the calling EDT's access to a DataBlock before it returns.
 *
 * When an EDT creates a DB without ARTS_DB_PROP_NO_ACQUIRE, the runtime
 * automatically holds WRITE access (OCR RW semantics), wherever the block is
 * homed; a dependence slot holds the access its mode names.  Call this to
 * release that access early — before the EDT function returns — so that
 * consumer EDTs waiting on the DB can proceed.
 *
 * An EDT that, in its body, hands a DB it wrote to work that may acquire the
 * DB before the EDT's hold is released publishes its writes before the
 * hand-off: by this call, by arts_db_downgrade_release() when it goes on
 * reading, or by arts_db_publish() when it goes on writing.  A destroy is
 * ordered after the release of every hold on the block (see arts_db_destroy):
 * work that reaches the DB's destroyer other than through the EDT's completion
 * is started only after this call, which then comes right after the EDT's last
 * access to the DB.
 *
 * Releasing a dependence clears each @c depv slot that acquired the DB, by
 * whichever of its words (guid @c NULL_GUID, ptr @c NULL, mode
 * @c DB_MODE_NULL), so a caller that needs the GUID afterwards saves it
 * first.
 *
 * Calling this on a DB the EDT neither created nor acquired (or already
 * released) is a no-op, whether or not a block of that start exists; so is a
 * word whose start is @c NULL_GUID.
 *
 * The call returns without waiting for another rank, whichever coherence
 * protocol the build runs.  Where a release awaits an answer (a write-back's
 * or a publish's acknowledgement, an invalidation round, the answer to a
 * hand-back of the write right), the EDT's later synchronizing operations and
 * its later operations on the block take effect only once the release has
 * completed.
 *
 * The call releases the calling EDT's hold on the block, whatever mode the
 * hold was acquired in; a hold arts_db_downgrade_release() turned into a read
 * hold is released like any other.  It acts on the holds of the EDT running on
 * the calling thread, including from functions its body calls on that thread,
 * and does nothing on a thread that runs no EDT.
 *
 * @param guid Any word of the DataBlock to release: the call acts on the
 *             block its start (arts_db_start) names.
 */
void arts_db_release(arts_guid_t guid);

/**
 * @brief Give up the calling EDT's write access to a DataBlock and keep read
 *        access to it.
 *
 * For a DataBlock the calling EDT holds for writing (a dependence in
 * DB_MODE_RW, or its own create's hold), the writes made so far are
 * published exactly as arts_db_release() publishes them: an EDT ordered after
 * the call sees them when it acquires the block.  The EDT keeps reading the
 * block: each depv slot that acquired it keeps its guid and ptr and reads
 * DB_MODE_RO, and the pointer its create returned stays valid.  The EDT does
 * not write the block afterwards.  While the read hold lasts, a read of a
 * location that no EDT concurrent with the caller writes returns the last
 * write to that location that happens-before the read: the caller's own,
 * another EDT's write ordered before the read, or the value the location held
 * when the caller acquired the block.  A read of a location such an EDT
 * writes races, and its value is unspecified.
 *
 * The remaining read hold ends as any hold does: arts_db_release(),
 * arts_db_destroy() by the same EDT, or the EDT's end.  A destroy by another
 * EDT is ordered after that release.
 *
 * The call acts on the holds of the EDT running on the calling thread,
 * including from functions its body calls on that thread, and does nothing
 * on a thread that runs no EDT.  It is a release: it returns without waiting
 * for another rank, as arts_db_release() does.  On a block held only for
 * reading, no longer held, or not held, it does nothing.
 *
 * @param guid Any word of the DataBlock: the call acts on the block its start
 *             (arts_db_start) names, as arts_db_release() does.
 */
void arts_db_downgrade_release(arts_guid_t guid);

/**
 * @brief Publish the calling EDT's writes to a DataBlock and keep its write
 *        access.
 *
 * For a DataBlock the calling EDT holds for writing (a dependence in
 * DB_MODE_RW, or its own create's hold), the writes made so far are
 * published exactly as arts_db_release() publishes them: an EDT ordered after
 * the call sees them when it acquires the block.  The EDT keeps its write
 * hold: each depv slot that acquired the block keeps its guid, ptr and mode,
 * the pointer its create returned stays valid, and the EDT may write the
 * block again.  A write made after the call is published by the EDT's next
 * arts_db_publish(), by its arts_db_downgrade_release() or by the release of
 * the hold.  For an EDT ordered after the call, a read of a location returns
 * the last write to that location that happens-before the read, provided no
 * write unordered with the read writes that location; otherwise the read
 * races, and its value is unspecified.  A write the caller makes after the
 * call is unordered with such a read until a later publication of the hold
 * is ordered before the read's acquisition.  The call promises no isolation:
 * a write made after it may become visible before its publication.
 *
 * The call gives nothing up: the hold ends when it would have, and whatever
 * waits for that end waits for it as before: under a coherence protocol that
 * orders write acquisitions at run time, an EDT on another node that acquires
 * the block for writing, and, under one that admits a reader on another node
 * only while no node holds the block for writing, such a reader too.  Under
 * the CDAG model the call ends no write acquisition: the program still
 * orders every other write acquisition of the block after the hold's
 * release.  An EDT that acquired the block before the call is not promised
 * the writes.  A destroy by another EDT is ordered after the hold's release,
 * as for any hold, so a hand-off made after the call must not reach the
 * block's destroyer before that release.
 *
 * The call acts on the holds of the EDT running on the calling thread,
 * including from functions its body calls on that thread, and does nothing
 * on a thread that runs no EDT.  It is the write half of a release: it
 * returns without waiting for another rank, as arts_db_release() does.  On a
 * block held only for reading, no longer held, or not held, it does nothing.
 *
 * @param guid Any word of the DataBlock: the call acts on the block its start
 *             (arts_db_start) names, as arts_db_release() does.
 */
void arts_db_publish(arts_guid_t guid);

#ifdef __cplusplus
void arts_db_sync_before_store(arts_guid_t db);
void arts_db_sync_after_load(void);
#else
/** @cond */
/* The header's own: what the two calls below test.  A program does not use
 * them, and a program and the library it links are built from one header. */
#define ARTS_DB_SYNC_OUTSTANDING_BITS 28
extern _Atomic(uint64_t) *const arts_db_sync_outstanding;
/* The calling thread's: text that may continue on another thread reads it there
 * anew, its address never carried from one thread to the other. */
extern __attribute__((tls_model(
    "initial-exec"))) _Thread_local unsigned char arts_db_sync_unannounced;
void arts_db_sync_before_store_call(arts_guid_t db);
void arts_db_sync_after_load_call(void);
/** @endcond */

/**
 * @brief Announce the calling EDT's earlier operations through the atomic
 *        store that follows, into a word of a DataBlock it holds for writing.
 *
 * EDTs of one node that hold a block for writing at the same time may
 * synchronize through an atomic word of it.  C11 orders their memory accesses;
 * this call and arts_db_sync_after_load() order what they hand on.  Let an EDT
 * X call arts_db_sync_before_store(B) and then store into a word of B with
 * release order (release, acq_rel or seq_cst).  Let an EDT Y read that value,
 * or a value made from it by atomic updates of the word, with acquire order
 * (acquire, acq_rel or seq_cst), and then call arts_db_sync_after_load(); one
 * call covers every such value Y has read before it.  Then whatever X did
 * before its call, and whatever happens before that call, happens before
 * whatever Y does after its call: an EDT that Y starts, and one that acquires
 * B after Y gave it up, sees what X had published.  What Y has learned from B
 * in this way, its own later stores into B pass on when it makes this call
 * before them; no arts_db_sync_after_load() is needed again.  X and Y each
 * hold B for writing when they access the word.
 *
 * With an explicit flush beside a relaxed atomic, the flush stands between the
 * call and the access on both sides: X calls, flushes, then stores; Y loads,
 * flushes, then calls.  The calls themselves are no flush.
 *
 * An atomic that both reads and writes (an exchange, a fetch-and-add, a
 * compare-and-swap) takes this call before it if it has release order, and
 * arts_db_sync_after_load() after it if it has acquire order; a
 * compare-and-swap takes the calls of both orders it names, since its outcome
 * is not known before it.  A synchronizing store with no call before it
 * announces nothing.
 *
 * Neither call waits, publishes or releases anything: what X wants seen it
 * publishes first (arts_db_publish()).  Where a publication the call announces
 * has not completed, the EDT's later synchronizing operations and its later
 * operations on B take effect only once it has, as after a release; so do Y's
 * later synchronizing operations and its later destroys, whatever they
 * destroy.  Where none is outstanding on the node, a
 * call is a few loads.
 *
 * Use the pair where an EDT hands work or data on because of a value another
 * EDT stored.  It is not needed for accesses to the blocks both EDTs hold for
 * writing, which the atomics order, nor where an event, a dependence or an
 * EDT's completion already leads from X to Y.  A block Y holds for reading may
 * be an older copy, and neither the atomics nor the calls bring X's writes
 * into it: an EDT that Y starts after its call reads them.
 *
 * The calls give this order under every coherence protocol but CDAG.  Under
 * CDAG a program in which two EDTs hold the flag's block for writing with no
 * order between them is outside the contract, and the calls do nothing for it.
 *
 * The call does nothing on a thread that runs no EDT.  A Debug build ends the
 * run when the calling EDT does not hold the block for writing.
 *
 * @param db Any word of the DataBlock the store writes into.
 * @see arts_db_sync_after_load
 */
inline void arts_db_sync_before_store(arts_guid_t db) {
  if (__builtin_expect(
          arts_db_sync_unannounced != 0 ||
              (atomic_load_explicit(arts_db_sync_outstanding,
                                    memory_order_acquire) &
               ((UINT64_C(1) << ARTS_DB_SYNC_OUTSTANDING_BITS) - 1u)) != 0,
          0)) {
    arts_db_sync_before_store_call(db);
  }
}

/**
 * @brief Take part in what the values the calling EDT read by synchronizing
 *        atomic loads announced.
 *
 * Called after an atomic load, one with acquire order or one followed by a
 * flush, of a word of a DataBlock the EDT holds for writing.  What the calling
 * EDT hands on afterwards follows what the storers of those values did before
 * their arts_db_sync_before_store(), which states the whole contract.  The call
 * names no block, does not wait, and does nothing on a thread that runs no EDT.
 *
 * @see arts_db_sync_before_store
 */
inline void arts_db_sync_after_load(void) {
  if (__builtin_expect(
          (atomic_load_explicit(arts_db_sync_outstanding,
                                memory_order_acquire) &
           ((UINT64_C(1) << ARTS_DB_SYNC_OUTSTANDING_BITS) - 1u)) != 0,
          0)) {
    arts_db_sync_after_load_call();
  }
}
#endif

/**
 * @brief Destroy all copies of a DataBlock system-wide, from any rank.
 *
 * The program orders the destroy after the release of every hold that any
 * other EDT has on the block: RO and RW dependence holds and creator holds
 * alike, a hold arts_db_downgrade_release() left or arts_db_publish() kept
 * included, under every coherence protocol.  The calling EDT's own hold (its
 * create's auto-acquire or a dependence, downgraded or not) is the exception:
 * it is released first, as by arts_db_release, which also says which EDT's
 * holds the call finds.  A hold released after the destroy is a program error,
 * and so is an acquire still pending when the destroy is issued: the runtime
 * need not serve it, and it may never complete.  A block is destroyed once: a
 * second destroy of it is a program error too.  One issued on the block's
 * home rank by an EDT that still holds the block, once the block is retired,
 * ends the run with an error naming the block.  Any other reaches the home:
 * there, while the block is not yet retired, it does nothing more or, under
 * some coherence protocols, ends the run with that error; once the block is
 * retired it waits at the home and destroys the next block created under the
 * name, as one issued once the name names a later block does.
 *
 * The destroy is fire-and-forget for its caller: the call returns without
 * waiting for the teardown.  The block's home tears the block down and tells
 * every rank that caches it, and runs an internal round that ends when every
 * rank it told has answered; the caller observes none of it.  A release
 * message sent before the destroy may still reach the home after it, since
 * nothing orders the delivery of the two messages; the runtime absorbs it.
 * Storage is freed when that round has ended and the last outstanding
 * reference drops.
 *
 * @c NULL_GUID names no block: the call prints a warning and returns.  Any
 * other word whose home is no rank of this run names no block either, and
 * ends the run with an error naming it before anything is sent; any other
 * word goes to its home as its start (arts_db_start), and a start that names
 * no block of that home waits there for that block's create, whose arrival
 * runs it.
 *
 * @param guid Any word of the DataBlock: the call destroys the block its start
 *             names, and its own hold is found as arts_db_release() finds it.
 */
void arts_db_destroy(arts_guid_t guid);

/** @} */ /* end db */

/* ========================================================================= */
/** @defgroup util Utility Functions
 *  Query runtime state and miscellaneous helpers.
 *  @{ */

/** @brief Return the GUID of the currently executing EDT. */
arts_guid_t arts_edt_get_current_guid(void);

/** @brief Return the rank of this node. */
unsigned int arts_get_current_rank(void);

/** @brief Return the total number of ranks. */
unsigned int arts_get_total_ranks(void);

/** @brief Called in an EDT's body, return the number of the worker that runs
 *  it: 0 to @c arts_get_workers_per_rank() - 1 on its rank.  Anywhere else the
 *  value names no worker. */
unsigned int arts_get_current_worker(void);

/**
 * @brief Workers of the calling rank (excluding progress threads).
 *
 * The ranks of a run may have different counts: arts_get_first_worker() tells
 * every rank's.
 */
unsigned int arts_get_workers_per_rank(void);

/**
 * @brief The number of workers on the ranks below @p rank.
 *
 * It numbers the run's workers from 0, rank by rank: rank r's are
 * @c arts_get_first_worker(r) to @c arts_get_first_worker(r + 1) - 1, as many
 * as r has, and the one that arts_get_current_worker() calls w on r is
 * @c arts_get_first_worker(r) + w.  Progress threads are not counted.  The
 * answer is the same on every rank, from main_edt on and to the end of the
 * process, in arts_app_exit_status() too.  Before the ranks have told each
 * other their counts, where that function may ask when a rank's startup fails,
 * it is 0.
 *
 * @param rank 0 to arts_get_total_ranks(), which itself gives the run's
 *             total.  A greater one is a program error and ends the run with a
 *             fatal error.
 */
unsigned int arts_get_first_worker(unsigned int rank);

/**
 * @brief The run's workers, every rank's together (excluding progress
 * threads): @c arts_get_first_worker(arts_get_total_ranks()), 0 as that one is
 * before the ranks have told each other their counts.
 */
unsigned int arts_get_total_workers(void);

/**
 * @brief Return the NUMA domain id of the current thread.
 * @return NUMA domain index. Returns 0 when HWLOC is not available.
 */
unsigned int arts_get_current_numa_domain(void);

/**
 * @brief Return the total number of NUMA domains.
 * @return Number of NUMA domains. Returns 1 when HWLOC is not available.
 */
unsigned int arts_get_total_numa_domains(void);

/**
 * @brief GPUs visible to this rank (per-rank count).
 */
unsigned int arts_get_gpus_per_rank(void);

/** @brief Return a monotonic timestamp in nanoseconds.  Its origin is
 *  unspecified, so only the difference of two stamps taken on one rank means
 *  anything. */
uint64_t arts_get_time_stamp(void);

/** @brief Return a timestamp in nanoseconds on rank 0's monotonic clock, from
 *  any rank.
 *
 *  It is the calling rank's arts_get_time_stamp() less its distance from rank
 *  0's, which the runtime measures once, before the rank runs any EDT.  From
 *  then on the stamps of one rank never go back, and their differences are as
 *  exact as that function's.  On rank 0, and on every rank under
 *  launcher=local, it equals arts_get_time_stamp().
 *
 *  The difference of two ranks' stamps is an estimate.  Each of the two that
 *  is not rank 0 adds an error of at most half of the shortest round trip it
 *  measured with rank 0 at the start, and what its node's clock and rank 0's
 *  have drifted apart since then.  The drift grows with the time since the
 *  start of the run, not with the time between the stamps: clocks that run
 *  10 parts per million apart drift 0.6 ms a minute and 36 ms an hour, and
 *  only a time service on the nodes keeps them closer.  A stamp taken later
 *  on another rank may therefore be the smaller one: take the difference as a
 *  signed number, and never order events by it.
 *
 *  Before the measurement, in particular before arts_rt is called, it equals
 *  arts_get_time_stamp(); on a rank other than 0 such a stamp must not be
 *  compared with a later one. */
uint64_t arts_get_cluster_time_stamp(void);

/** @} */ /* end util */

#ifdef __cplusplus
}
#endif
#endif
