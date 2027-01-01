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
#ifndef ARTS_COUNTER_COUNTER_H
#define ARTS_COUNTER_COUNTER_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

#include "arts/counter/Preamble.h"
#include "arts/defs.h"
#include "arts/utils/stdatomic_compat.h"

// X-macro: Define all counter types in one place.
// Format: X(counterName)
// Both the enum and string array are generated from this single list.
#define ARTS_COUNTER_LIST                                                      \
  /* Time: EDT lifecycle */                                                    \
  X(TIME_EDT_EXEC)                                                             \
  X(TIME_EDT_CREATE)                                                           \
  X(TIME_EDT_SIGNAL)                                                           \
  /* Time: a thread's walk that makes EDTs runnable (the outermost one on the  \
   * thread; a walk beneath it, and a walk it resumes, are inside it), and the \
   * part of it that finds the slots of one block and orders the serialized    \
   * acquisitions */                                                           \
  X(TIME_EDT_READY)                                                            \
  X(TIME_EDT_SORT)                                                             \
  /* Num: EDT lifecycle */                                                     \
  X(NUM_EDT_CREATE)                                                            \
  X(NUM_EDT_ACQUIRE)                                                           \
  X(NUM_EDT_FINISH)                                                            \
  X(NUM_EDT_SIGNAL)                                                            \
  X(NUM_EDT_SIGNAL_NULL_GUID)                                                  \
  /* Num: EDT creations by slots, placement and depth */                       \
  X(NUM_EDT_SLOT)                                                              \
  X(NUM_EDT_CREATE_SPREAD)                                                     \
  X(NUM_EDT_CREATE_LOCAL)                                                      \
  X(NUM_EDT_CREATE_REMOTE)                                                     \
  X(NUM_EDT_CREATE_SAME_DEPTH)                                                 \
  X(NUM_EDT_DEPTH_0)                                                           \
  X(NUM_EDT_DEPTH_1)                                                           \
  X(NUM_EDT_DEPTH_2)                                                           \
  X(NUM_EDT_DEPTH_3)                                                           \
  X(NUM_EDT_DEPTH_4_7)                                                         \
  X(NUM_EDT_DEPTH_8_15)                                                        \
  X(NUM_EDT_DEPTH_16_UP)                                                       \
  X(NUM_EDT_MAX_DEPTH)                                                         \
  /* Num: deliveries of a fire made by another thread than the firing one */   \
  X(NUM_EDT_FANOUT_HELPED)                                                     \
  /* Time: DB lifecycle */                                                     \
  X(TIME_DB_CREATE)                                                            \
  X(TIME_DB_ACQUIRE_LOCAL)                                                     \
  X(TIME_DB_ACQUIRE_REMOTE)                                                    \
  /* Num: DB lifecycle.  A create is counted on the creating rank whatever     \
   * the block's home.  An acquisition is one (EDT, block) pair, counted       \
   * once in the strongest mode the EDT's slots name the block in, on the      \
   * EDT's rank where the arm takes it; a create's hold is a write             \
   * acquisition of its own. */                                                \
  X(NUM_DB_CREATE)                                                             \
  X(NUM_DB_CREATE_NO_ACQUIRE)                                                  \
  /* Num: requests for names a rank sent another rank's home: each refill of   \
   * its supply of that home's names of a size class, sent ahead once the      \
   * supply runs low and when a create finds it empty and no request is out */ \
  X(NUM_DB_NAME_REFILL)                                                        \
  X(NUM_DB_DESTROY)                                                            \
  X(NUM_DB_ACQUIRE_READ)                                                       \
  X(NUM_DB_ACQUIRE_WRITE)                                                      \
  /* Num: coherence — every acquisition READ and WRITE count, classified     \
   * once on its rank by where what it needs is: LOCAL_HIT when this rank      \
   * holds the write right (a write) or a valid copy or right covering the     \
   * read (a read), REMOTE when it had to come from another rank.  Under the   \
   * PURGE retention the write right is the home's, so whatever the            \
   * home rank acquires is LOCAL_HIT.  The state at the decision classifies:   \
   * one that parks holding what it needs (a gated install) is LOCAL_HIT,      \
   * any other by where what it waits for comes from, whichever serve          \
   * takes it; one a shutdown leaves parked is in neither. */                  \
  X(NUM_DB_ACQUIRE_LOCAL_HIT)                                                  \
  X(NUM_DB_ACQUIRE_REMOTE)                                                     \
  /* Bytes: DB data */                                                         \
  X(BYTES_DB_CREATE)                                                           \
  /* Bytes: the payload buffers a rank holds, by where their block is homed.   \
   * The thread that comes to hold a buffer adds its bytes to its own row      \
   * and the thread that drops it subtracts them from its own: a thread's      \
   * value wraps, and the rank's is the SUM of the rows. */                    \
  X(BYTES_DB_HELD_HOME)                                                        \
  X(BYTES_DB_HELD_COPY)                                                        \
  /* Bytes/Num/Time: datablock payloads put on the fabric one-sided, one per   \
   * payload however many pieces the provider's ceiling cut it into.  The      \
   * time runs from the PUT's post to its last piece's local completion --     \
   * the provider done reading the source, not the bytes visible at the        \
   * peer -- and is added by whichever thread reaps that completion. */        \
  X(BYTES_DB_PAYLOAD_SENT)                                                     \
  X(NUM_DB_PAYLOAD_SENT)                                                       \
  X(TIME_DB_PAYLOAD_PUT)                                                       \
  /* Bytes: memory */                                                          \
  X(BYTES_MEMORY_FOOTPRINT)                                                    \
  /* Num: allocations of the registered pool that left its fast path (the      \
   * thread's arena refused them), and those among them another NUMA node's    \
   * memory served because the thread's own node could not grow. */            \
  X(NUM_POOL_CASCADE)                                                          \
  X(NUM_POOL_SPILL)                                                            \
  /* Num: grows of the pool that read a node with no room for a slab.  Bytes:  \
   * what the pool has mapped, added by the thread that maps and taken out by  \
   * the one that unmaps, and the part of it asked for outside the rank's own  \
   * node set. */                                                              \
  X(NUM_POOL_NODE_FULL)                                                        \
  X(BYTES_POOL_MAPPED)                                                         \
  X(BYTES_POOL_MAPPED_OUTSIDE)                                                 \
  /* Bytes: pages of the pool's one-node mappings that the thread populating   \
   * them found on another node and moved to the mapping's, and those not on   \
   * it when that check ended. */                                              \
  X(BYTES_POOL_MOVED)                                                          \
  X(BYTES_POOL_STRAY)                                                          \
  /* Bytes: network — two-sided messages and one-sided payloads together */    \
  X(BYTES_REMOTE_SENT)                                                         \
  X(BYTES_REMOTE_RECEIVED)                                                     \
  /* Num: network — two-sided messages only */                                 \
  X(NUM_REMOTE_SEND)                                                           \
  X(NUM_REMOTE_RECEIVE)                                                        \
  /* Num/Bytes/Time: CXL data-block flushes, counted where every one of them   \
   * runs (arts_cxl_store_flush): the sweep and its fence, never the staged    \
   * copy beside it.  PRODUCER is the purge that publishes a turn's writes,    \
   * CONSUMER the fetch that drops stale private lines before a grant is       \
   * read; the bytes are the block's declared size.  The flushes of the        \
   * arena table's own metadata and of the tournament lock are not counted.    \
   * Inert in a build without a CXL store. */                                  \
  X(NUM_CXL_FLUSH_PRODUCER)                                                    \
  X(NUM_CXL_FLUSH_CONSUMER)                                                    \
  X(BYTES_CXL_FLUSH_PRODUCER)                                                  \
  X(BYTES_CXL_FLUSH_CONSUMER)                                                  \
  X(TIME_CXL_FLUSH_PRODUCER)                                                   \
  X(TIME_CXL_FLUSH_CONSUMER)                                                   \
  /* Num: events */                                                            \
  X(NUM_EVENT_CREATE)                                                          \
  X(NUM_EVENT_DESTROY)                                                         \
  /* Time: a worker between a scheduler pass that found nothing and its next   \
   * EDT or delivery, and the parts of it that ended with an EDT, by what      \
   * that EDT waited for last.  The parts stand first: a reading takes the     \
   * counters of one level in this order, so none holds a span its whole does  \
   * not where both are captured at one level. */                              \
  X(TIME_WORKER_IDLE_ACQUIRE_REMOTE)                                           \
  X(TIME_WORKER_IDLE_ACQUIRE_LOCAL)                                            \
  X(TIME_WORKER_IDLE_SIGNAL_REMOTE)                                            \
  X(TIME_WORKER_IDLE_SIGNAL_LOCAL)                                             \
  X(TIME_WORKER_IDLE)                                                          \
  /* Num: scheduling */                                                        \
  X(NUM_STEAL_SUCCESS)                                                         \
  /* Num/Bytes/Time: EDT stealing between ranks (edt_steal.h).  The asker's    \
   * named thread counts its asks and the HARMs it saw; the giver's, each ask  \
   * it answers, once, as a gift or under the reason of its NONE, and what a   \
   * gift takes along, as it leaves.  LATE and WAIT_WORKER are of the EDTs     \
   * given to this rank, on the row of the worker that runs each. */           \
  X(NUM_EDT_STEAL_ASK)                                                         \
  X(NUM_EDT_STEAL_GIFT)                                                        \
  X(NUM_EDT_STEAL_GIVEN)                                                       \
  X(BYTES_EDT_STEAL_GIVEN)                                                     \
  X(NUM_EDT_STEAL_NONE_UNMEASURED)                                             \
  X(NUM_EDT_STEAL_NONE_EMPTY)                                                  \
  X(NUM_EDT_STEAL_NONE_HELD)                                                   \
  X(NUM_EDT_STEAL_NONE_SHORT)                                                  \
  X(NUM_EDT_STEAL_HARM)                                                        \
  X(NUM_EDT_STEAL_LATE)                                                        \
  X(TIME_EDT_STEAL_WAIT_WORKER)                                                \
  X(TIME_EDT_STEAL_EXPECT_STAY)                                                \
  X(TIME_EDT_STEAL_EXPECT_MOVE)                                                \
  /* Num: out-of-order */                                                      \
  X(NUM_OO_ENQUEUE)                                                            \
  /* Num: route table.  PROBE = one per key search (each retry pass counts)    \
   * and per fresh reservation (its claim and scan are not counted); PIN =     \
   * one per pin at a checked lookup that hits, a non-create OoO dispatch on   \
   * an installed object, a create that finds its slot occupied, a             \
   * first-touch install that finds an occupant (it returns that occupant),    \
   * or an acquire that resolves its block's slot to the installed object. */  \
  X(NUM_ROUTE_PROBE)                                                           \
  X(NUM_ROUTE_PIN)                                                             \
  /* Num: validation arm.  A reply with no payload is one the version ledger   \
   * saved.  A window is a read request; a reader that sends none of its own   \
   * waits for the next window.  Inert unless the build compiles VAL in. */    \
  X(NUM_SNAPSHOT_REQUEST)                                                      \
  X(NUM_SNAPSHOT_HEADER_ONLY)                                                  \
  X(NUM_RO_COMBINE_WINDOW)                                                     \
  X(NUM_RO_COMBINE_JOINED)                                                     \
  /* Num: invalidation arm — the rounds this rank ran (the home under HOME,  \
   * the write grant's holder under OWNER), each covering at least one         \
   * release (a round batches every release queued when it starts), and the    \
   * copies they targeted, one ack each. */                                    \
  X(NUM_INVALIDATE_ROUND)                                                      \
  X(NUM_INVALIDATE_ACK)                                                        \
  /* Num: migrating write permission — a write request a rank committed      \
   * versus a write turn a later local writer took on a grant it still held    \
   * (the sticky grant).  Live in the arms whose ownership migrates. */        \
  X(NUM_GRANT_MIGRATE)                                                         \
  X(NUM_GRANT_LOCAL_REUSE)                                                     \
  /* Num: exclusion arm — requests, read or write, the home could not grant  \
   * at its decision and queued: the reader/writer serialization its           \
   * philosophy pays for. */                                                   \
  X(NUM_EXCL_QUEUE_WAIT)                                                       \
  /* Num: retention arm — the cost of making the relinquish involuntary.     \
   * RECALL_SENT counts every "give the read grant back" the home fans out;    \
   * RECALL_EARLY counts the subset that landed on a request still in flight   \
   * and had to be remembered rather than acted on.  Their ratio is the        \
   * erosion metric: a recall that retires a live grant is the protocol        \
   * working, while one that demotes a later, unrelated grant is a re-fetch    \
   * RETAIN exists to avoid.  A campaign where RECALL_SENT stays zero          \
   * recalled no retained read grant at all.                                   \
   */                                                                          \
  X(NUM_EXCL_RECALL_SENT)                                                      \
  X(NUM_EXCL_RECALL_EARLY)                                                     \
  /* Num: write-through publish flight machine.  These count the RARE          \
   * transitions a green suite cannot prove exercised — a campaign where one \
   * stays zero ran no coverage of that path, not a healthy path.  FLIGHT =    \
   * payload/control flights launched; JOIN = releases coalesced into an       \
   * open flight (the write-combining win); TRAILING = relaunches for          \
   * waiters the ACK left uncovered; CTS_FALLBACK = credit-less announce       \
   * legs (steady nonzero = the credit teachers are not covering a             \
   * workload). */                                                             \
  X(NUM_PUB_FLIGHT)                                                            \
  X(NUM_PUB_FLIGHT_JOIN)                                                       \
  X(NUM_PUB_FLIGHT_TRAILING)                                                   \
  X(NUM_PUB_CTS_FALLBACK)                                                      \
  /* Num: grant plane rare paths.  BATON_RECLAIM = a baton holder's            \
   * put-down met a claim made since it last looked and kept the baton to      \
   * look again, or a holder that gave up for live home writers re-claimed     \
   * the baton at their idle edge; HOME_DATALESS = a write request the home    \
   * sends its own directory under HOME, asking for the permission             \
   * alone (it already holds the newest bytes). */                             \
  X(NUM_GRANT_BATON_RECLAIM)                                                   \
  X(NUM_GRANT_HOME_DATALESS)                                                   \
  /* Num: the PURGE retention.  RETURN = write rights handed                   \
   * back at a holder's own idle edge in a message of their own; FLAG =        \
   * hand-backs that rode a release's own publish instead.  RETURN and FLAG    \
   * are the two vehicles and do not overlap: their sum is every hand-back,    \
   * and RETURN alone is what the fallback still costs.  ACCEPT = hand-backs   \
   * the home took, so RETURN plus FLAG minus ACCEPT across the cluster is     \
   * what is still in flight; LATCHED = hand-backs parked because another      \
   * thread was inside the home's serving tail, the contended hand-off the     \
   * single-slot latch exists for.                                             \
   * REGRANT_DEDUP = grants served with the permission alone because the       \
   * requester's own copy was already the current one — the payload a        \
   * re-acquisition would otherwise have re-sent to its last writer. */        \
  X(NUM_GRANT_PURGE_RETURN)                                                    \
  X(NUM_GRANT_PURGE_FLAG)                                                      \
  X(NUM_GRANT_PURGE_ACCEPT)                                                    \
  X(NUM_GRANT_PURGE_LATCHED)                                                   \
  X(NUM_GRANT_REGRANT_DEDUP)                                                   \
  /* Num: the PURGE retention on every arm -- hand-backs of a permission,      \
   * with its bytes if any, that a rank sends the block's home, counted on     \
   * the returning rank (the home's own idle edge sends nothing).  On the      \
   * grant plane it is RETURN plus FLAG above; under exclusion it is every     \
   * read and write turn a rank other than the home gives back. */             \
  X(NUM_PURGE_RETURN)                                                          \
  /* Num: a block's destroy that meets a read request, on the validation,      \
   * invalidation and exclusion arms.  GONE = GONE answers this rank sent, one \
   * per read request or hop of one that found no block here or, on the        \
   * exclusion arm, the block's lock word torn down or marked (one to this     \
   * rank's own request included); NOTICE_DEFERRED = destroy answers this rank \
   * deferred to the close of its read request out at the time; under the      \
   * OWNER read source the home rank's own request is included (no notice      \
   * reaches the home rank: its destroy frame defers the unit it charged for   \
   * that request). */                                                         \
  X(NUM_DB_GONE)                                                               \
  X(NUM_DB_NOTICE_DEFERRED)                                                    \
  /* Num: write permission serving reads, on the validation, invalidation      \
   * and exclusion arms.  The arrivals of this rank's write permission that    \
   * served readers parked on its read request (VAL: the request's readers     \
   * and those waiting for its next window; INV: the fetch's; EXCL: the        \
   * request's, holders then under the write turn or, under RETAIN, the        \
   * owner bit), one per arrival that found any; the request stays out and     \
   * its answer serves no one it took. */                                      \
  X(NUM_DB_READ_COVERED)
/* End-to-end wall time is not a counter: it is the env-gated "[E2E] <ns>"
 * stderr marker (rank 0; see runtime.c / shutdown.c), identical
 * across arts/xsocr/ocr-vx. */

// Generate enum from X-macro
typedef enum arts_counter_type_t {
#define X(name) name,
  ARTS_COUNTER_LIST
#undef X
      NUM_COUNTER_TYPES,
} arts_counter_type_t;

// Generate string array from X-macro (using stringification operator #)
static const char *const arts_counter_names[] = {
#define X(name) #name,
    ARTS_COUNTER_LIST
#undef X
};

typedef enum arts_counter_reduce_method_t {
  ARTS_COUNTER_REDUCE_SUM = 0,
  ARTS_COUNTER_REDUCE_MAX,
  ARTS_COUNTER_REDUCE_MIN,
  ARTS_COUNTER_REDUCE_MASTER, // Thread 0's value; across ranks, rank 0's
} arts_counter_reduce_method_t;

// Counter mode: determines when/how often counters are captured
typedef enum arts_counter_mode_t {
  ARTS_COUNTER_MODE_OFF = 0,  // Counter disabled
  ARTS_COUNTER_MODE_ONCE = 1, // Single value at the end (no periodic capture)
  ARTS_COUNTER_MODE_PERIODIC = 2, // Periodic capture during execution
} arts_counter_mode_t;

// Counter level: determines the aggregation level for output
typedef enum arts_counter_level_t {
  ARTS_COUNTER_LEVEL_THREAD = 0, // Per-thread output (no reduction)
  ARTS_COUNTER_LEVEL_NODE = 1,   // Per-node output (reduce across threads)
} arts_counter_level_t;

/* One counter of a thread's row.
 *
 * A row has exactly one writer, its worker or progress thread.  So an update
 * is a load, an add and a store: no other store of the word can fall between
 * the two, and the load reads the thread's own last one.  The words are atomic
 * for the readers: a load of a count returns a value its writer stored, whole,
 * and never an older one than a load before it did (C11's coherence of one
 * word).  A count orders nothing but itself, so its accesses are relaxed.
 *
 * A timer's thread writes `start` and `count` between an odd `seq` and the
 * next even one.  Any thread reads a value with arts_counter_value. */
typedef struct {
  _Atomic(uint64_t) count;
  _Atomic(uint64_t) start; /* 0 = timer stopped, else its start stamp */
  _Atomic(uint64_t) seq;
} arts_counter_t;

// Captured counter value with epoch information for PERIODIC mode.
// Epoch is the interval number (e.g., 1 for first interval, 100 for 100th).
// This allows proper reduction even when some intervals are skipped.
typedef struct {
  uint64_t epoch; // Interval number when captured
  uint64_t value; // Counter value at this epoch
} arts_counter_capture_t;

/* The calling thread's counters, on cache lines no other thread writes.  They
 * are a row of the rank's statistics once arts_node_info.live_counters names
 * them, which only a worker or progress thread's registration does; what any
 * other thread (the capture thread, the signal watcher) adds to its own is
 * read by nobody. */
extern ARTS_THREAD_LOCAL_IE ARTS_ALIGNED(ARTS_CACHE_LINE_SIZE)
    arts_counter_t arts_thread_local_counters[NUM_COUNTER_TYPES];

// Note: the capture history (PERIODIC) is stored directly in arts_node_info:
// - capture_arrays[thread_id][counter_index]

// We do not implement system-wide counters due to the overhead of
// synchronization and network communication
// Also, we exclude most of the calculation part to reduce the impact on
// performance

// Counter initialization is handled internally by runtime init/cleanup.

/* Thread 0 calls this before the startup barrier that lets this rank's
 * workers and progress threads run: the master fixes the instant the run's
 * capture epochs count from, which its answers carry; a rank other than the
 * master sends its time-sync request here, and arts_counter_capture_start,
 * after the barriers, waits for the response. */
void arts_counter_capture_sync_begin(void);
void arts_counter_capture_start();
void arts_counter_capture_stop();
#ifdef ARTS_DEBUG_INJECTION
/* Called by the capture start after it created the thread and stored its
 * handle, and before it moves the capture word.  NULL unless a test sets it,
 * before the runtime starts, to act on the start from another thread in that
 * window. */
extern void (*arts_capture_started_hook)(void);
/* The capture word: 0 not started, 1 running, 2 stopped (acquire load). */
unsigned int arts_counter_capture_state(void);
#endif
/* The updates, by the row's thread alone. */
static inline void arts_counter_increment_by(arts_counter_t *counter,
                                             uint64_t num) {
  uint64_t count = atomic_load_explicit(&counter->count, memory_order_relaxed);
  atomic_store_explicit(&counter->count, count + num, memory_order_relaxed);
}
static inline void arts_counter_decrement_by(arts_counter_t *counter,
                                             uint64_t num) {
  uint64_t count = atomic_load_explicit(&counter->count, memory_order_relaxed);
  atomic_store_explicit(&counter->count, count - num, memory_order_relaxed);
}
/* The counter becomes `value` if that is larger: the largest value its thread
 * has seen, which a MAX reduction carries to the node and across ranks. */
static inline void arts_counter_raise_to(arts_counter_t *counter,
                                         uint64_t value) {
  if (atomic_load_explicit(&counter->count, memory_order_relaxed) < value) {
    atomic_store_explicit(&counter->count, value, memory_order_relaxed);
  }
}
void arts_counter_timer_start(arts_counter_t *counter);
void arts_counter_timer_end(arts_counter_t *counter);
/* The counter's value, from any thread: its count and, for a timer its thread
 * has running, the time from its start to an instant inside the call as well;
 * or the largest value a call returned for the timer before, if that is more.
 * A call that happens after another so returns no less than it did, while the
 * counter is only added to.  A call that has found no state of the timer
 * between two moves for ARTS_COUNTER_READ_WAIT_NS stops looking and leaves the
 * open interval out: the timer's thread ended or lost its CPU inside a move,
 * or the caller itself did not run.
 *
 * `seen` is the counter's readers' word: the largest value one of them returned
 * for the timer while it ran.  Every reading of one counter, on whatever
 * thread, passes the same one, 0 before the first: each raises it by
 * compare-exchange before it returns and returns no less than it, so of
 * readings made at once none lowers it, and one that happens after another
 * finds that one's value there.  Only readers write it, and it lies off the
 * row, so no reading writes a line the counter's thread writes. */
#define ARTS_COUNTER_READ_WAIT_NS 1000000000ull
uint64_t arts_counter_value(const arts_counter_t *counter,
                            _Atomic(uint64_t) *seen);
/* The rank's counter record, on the thread that took its shutdown point,
 * after the capture thread's stop, each value as of the instant it is read (a
 * timer still running counts up to it): n<rank>.json whenever a counter is
 * compiled in (the metadata, the NODE-level counters and the marks) and
 * n<rank>_t<t>.json for each thread when a THREAD-level one is, in the folder
 * the rank was published with, each written whole under a temporary name and
 * renamed.  A file that cannot be written prints one WARN and changes no
 * status; with counters compiled out nothing is written. */
void arts_counter_record(void);
/* The lists arts_counter_mark appends to, one a runtime thread: made before
 * the threads run, each taken by its thread, freed once no thread runs.  They
 * exist only where a counter is compiled in. */
void arts_counter_marks_create(unsigned int threads);
void arts_counter_marks_register(unsigned int thread);
void arts_counter_marks_destroy(void);
/* The record's size bound in bytes: 0 when it writes no file, else 4,096
 * plus 160 per enabled counter (and per thread for a THREAD-level one) plus
 * 40 per history entry it writes plus, for each mark made, 144 and 72 per
 * enabled counter.  Both calls are the ending thread's; the first of the two
 * to run takes the marks the record holds. */
uint64_t arts_counter_record_estimate(void);

/* How this rank's clock relates to the master rank's: RTT where the counter
 * capture's time sync ran (on the master, whose offset is 0, and on a rank
 * whose response arrived), TIMEOUT where its wait for the response timed out,
 * NONE where no sync ran. */
enum arts_clock_sync {
  ARTS_CLOCK_SYNC_NONE,
  ARTS_CLOCK_SYNC_RTT,
  ARTS_CLOCK_SYNC_TIMEOUT,
};
enum arts_clock_sync arts_counter_clock_sync(void);

// RTT-based time synchronization for precise epoch alignment.
// Worker initiates sync request, master responds, worker calculates offset.
// The time-offset state lives in counter.c (co-located with these handlers).
void arts_send_time_sync_request(void); // Worker sends request to master
void arts_handler_time_sync_request(void *pack);  // Master handles request
void arts_handler_time_sync_response(void *pack); // Worker handles response

#ifdef __cplusplus
}
#endif
#endif /* ARTS_COUNTER_COUNTER_H */
