/* SPDX-License-Identifier: Apache-2.0
 *
 * The per-EDT queue: an EDT's operations that wait behind its open cuts, and
 * the cut records themselves.
 *
 * An EDT's queue block is made by its producer (the thread that runs its body
 * and then its end) at the EDT's first cut and freed with the EDT.  An EDT that
 * moved here has another producer first, the frame that installs it: that frame
 * makes the block and appends the cuts the EDT begins with before the EDT is
 * queued, and the last account of the EDT's acquire count and the push order
 * all of it before the body.  Its entries are one list in program order,
 * appended by the producer alone: an OP, an operation with its captured
 * arguments, or a CUT, an operation's record (struct arts_cut_s) awaiting its
 * answers.  Each entry names the object its operation acts on and is live until
 * it is retired.
 *
 * The baton qw = [FINAL:1 | END:1 | CLAIMS:62]: CLAIMS 0 is free.  A claimant
 * publishes first (a link, a record's done, the end) and then claims with an
 * acq_rel fetch_add; the claim that reads CLAIMS 0 holds the baton and
 * advances: it retires done CUTs and runs OPs at their turn from the head,
 * with no bound, until an open CUT or the list's end, and puts the baton down
 * only by a CAS from the value it last looked behind.  A newer claim fails
 * that CAS, whose acquire hands the holder every publication the claims
 * carry, and the holder looks again; so a claim and a put-down are same-word
 * paired, and no entry is left runnable with nobody holding.  END is the
 * producer's last claim; the put-down that finds END and an empty list writes
 * FINAL and drops the EDT's runnable-phase reference, and a claim that reads
 * FINAL touches nothing but its own reference.  An advance that would run an
 * OP after the rank's end began stops there, keeping the baton: the queue is
 * abandoned, and later claims leave it as it is.  An abandoned EDT keeps what
 * it holds until the process exits, but for the counts of its open records,
 * which the teardown's sweep releases where one runs (arts_edt_queue_sweep).
 *
 * The calls around a synchronizing atomic (db_sync.h) append entries of the
 * two kinds with no question asked: a wait for another EDT's mark, a CUT, and
 * an OP that ends the EDT's own mark or only names a block.  Like any live
 * entry each holds back the EDT's synchronizing operations, and the later
 * operations on the block it names.
 *
 * References on the EDT: its runnable-phase reference is the body's until its
 * END claim and the queue's from then on; each open record holds one more,
 * taken when the record opens and dropped as the last access of the thread
 * that runs its continuation.  The queue block, its chunks and its records
 * are freed with the EDT, at its last reference, so a thread that holds one
 * touches live storage.
 *
 * Seams a whitebox unit may define before it includes edt_queue.c:
 * ARTS_EDT_QUEUE_STEP(q, step) is called at every point where the queue's
 * threads decide, q the queue block (struct arts_edt_queue_s *) and step an
 * enum arts_edt_queue_step_e (edt_queue.c); by default it is
 * arts_sched_fuzz_point(), its arguments not evaluated, which may delay the
 * calling thread: no entry of the queue is called under a completion-queue
 * token or from a signal handler.
 * ARTS_EDT_QUEUE_RANK_END() says whether the rank's end began; by default it
 * is arts_shutdown_taken().
 */

#ifndef ARTS_EDT_QUEUE_H
#define ARTS_EDT_QUEUE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts.h" /* arts_guid_t */
#include "arts/coherence/cut.h"
#include "arts/db_sync.h" /* ARTS_DB_SYNC_MARKS */
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARTS_EDT_QUEUE_FINAL (UINT64_C(1) << 63)
#define ARTS_EDT_QUEUE_END (UINT64_C(1) << 62)
#define ARTS_EDT_QUEUE_CLAIMS (ARTS_EDT_QUEUE_END - 1u)

#define ARTS_EDT_QUEUE_INLINE 4
#define ARTS_EDT_QUEUE_CHUNK 16
#define ARTS_EDT_QUEUE_ARGS 64

/* An entry's stage.  Every entry is linked as an OP or a CUT; an OP becomes
 * a CUT in place when its frame, run at its turn, opens a cut; an entry
 * retired is never live again. */
enum arts_edt_queue_stage_e {
  ARTS_EDT_QUEUE_OP = 1,
  ARTS_EDT_QUEUE_CUT,
  ARTS_EDT_QUEUE_RETIRED,
};

/* What the producer issues, by the question its admission asks. */
enum arts_edt_queue_class_e {
  /* A synchronizing operation: a satisfy, a dependence registration, an EDT
   * create's install or send, another EDT's destroy (its home DECRs the
   * destroyed EDT's group), the completion satisfy, the group DECR.  Runs at
   * the call only when no entry is live. */
  ARTS_EDT_QUEUE_SYNC_OP = 1,
  /* The EDT's own GUID retire at its end.  No entry names the EDT, yet it
   * asks as a synchronizing operation: the EDT stays installed while any cut
   * of its own is open, so its retire follows every earlier entry. */
  ARTS_EDT_QUEUE_OWN_RETIRE,
  /* A data operation on a block, obj the block's start: a write or read
   * release, a downgrade's write half, a publish, a destroy's implicit
   * release, an EDT-end release.  Runs at the call when no live entry names
   * the block. */
  ARTS_EDT_QUEUE_DATA_OP,
  /* A retire of another object, obj its GUID: the destroy of a block or of
   * an event.  Runs at the call when no live entry names obj, the entries
   * naming what this EDT did to it.  An EDT that joined marks (sync_joined
   * written) may have learned of other EDTs' operations on obj, which its
   * waits stand for and name nothing: its retire runs at the call only when no
   * entry is live. */
  ARTS_EDT_QUEUE_RETIRE_OP,
  /* An obtain (a create's GUID or name, a reservation, an object build, an
   * event create's install) or a query.  Depends on no earlier operation of
   * the EDT and asks nothing: it always runs at the call. */
  ARTS_EDT_QUEUE_OBTAIN_OP,
};

struct arts_edt_queue_s;
struct arts_edt_queue_entry_s;

/* An OP's frame, run at its turn by the baton's holder: `turn` is the entry
 * (the list's head), `args` a copy of the bytes the operation captured, valid
 * for the call.  A frame that reaches a point where it awaits an answer opens
 * its cut with arts_edt_queue_open_cut(..., turn, ...), which converts the
 * entry in place. */
typedef void (*arts_edt_queue_run_t)(struct arts_edt_queue_entry_s *turn,
                                     void *args);

/* A record's continuation, run by the thread whose unit took its due to zero
 * (arts_edt_queue_continue).  Returns true when it re-charged the record for
 * a next phase that is still awaited, false when the record's last phase has
 * ended.  After its own unit's drop that did not take due to zero it touches
 * neither the record nor the EDT: the next phase may already have run. */
typedef bool (*arts_edt_queue_cont_t)(struct arts_cut_s *cut);

struct arts_edt_queue_entry_s {
  /* The next entry in program order, NULL at the list's end: stored once, with
   * release, by the producer when it links that entry, which publishes the
   * entry's fields; the holder loads it with acquire.  The producer reads its
   * own links relaxed. */
  _Atomic(struct arts_edt_queue_entry_s *) next;
  /* enum arts_edt_queue_stage_e.  Set before the link; changed only by the
   * holder: OP to CUT when its frame opens a cut at its turn (relaxed: the
   * producer's verdict is the same on both), and to RETIRED with release,
   * after the entry's run and, for a CUT, its continuation.  The producer's
   * admission loads it with acquire; the holder reads its own and the link's
   * writes relaxed. */
  _Atomic(uint8_t) stage;
  /* The object the operation acts on (a block's start, an event or an EDT;
   * NULL_GUID for none): written by the producer before the link, never
   * changed. */
  arts_guid_t obj;
  /* The block this entry is in: written before the link, never changed. */
  struct arts_edt_queue_s *q;
  union {
    /* OP: written by the producer before the link; read by the holder, who
     * runs the frame on a copy of the `size` bytes captured. */
    struct {
      arts_edt_queue_run_t run;
      uint64_t args[ARTS_EDT_QUEUE_ARGS / sizeof(uint64_t)];
      uint8_t size;
    } op;
    /* CUT: the record, written by the frame that opens it before any answer
     * is exposed; its own words' orders are cut.h's. */
    struct arts_cut_s cut;
  } u;
};

struct arts_edt_queue_chunk_s {
  struct arts_edt_queue_chunk_s *next; /* the producer's chunk list */
  struct arts_edt_queue_entry_s entry[ARTS_EDT_QUEUE_CHUNK];
};

struct arts_edt_queue_s {
  /* The baton, [FINAL | END | CLAIMS] (above).  Every claim and the END
   * claim are acq_rel fetch_adds; every put-down, FINAL's included, is an
   * acq_rel CAS from the value the holder last looked behind, with acquire on
   * failure. */
  _Atomic(uint64_t) qw;
  /* Entries retired: incremented with release by the holder after it stored
   * the entry's RETIRED; loaded with acquire by the producer's admission,
   * against its own `appended`.  Entries retire in list order. */
  _Atomic(uint64_t) retired;
  /* The EDT's control block, set by the producer before the block is
   * reachable from any other thread; every reference the queue takes or
   * drops is a count on it. */
  arts_shared_ptr_t cb;
  /* The holder's: the link to load for the head.  Passed from one holder to
   * the next through qw. */
  _Atomic(struct arts_edt_queue_entry_s *) *head_link;
  /* The producer's: the link the next append stores, the entries appended,
   * the next free entry and the end of its chunk, the chunks it allocated,
   * and its admission scan's first entry not known retired. */
  _Atomic(struct arts_edt_queue_entry_s *) *tail_link;
  uint64_t appended;
  struct arts_edt_queue_entry_s *fill;
  struct arts_edt_queue_entry_s *fill_end;
  struct arts_edt_queue_chunk_s *chunks;
  struct arts_edt_queue_chunk_s *last_chunk;
  struct arts_edt_queue_entry_s *scan;
  uint64_t scan_index;
#ifdef ARTS_DB_SYNC_MARKS
  /* The producer's, written by the two calls around a synchronizing atomic
   * (db_sync.c): the entries appended up to which nothing of the EDT's own is
   * unannounced; the marks counted in the rank's place that the EDT waits
   * for or found ended (UINT64_MAX: none, a value no count of marks takes);
   * and the entry whose retire implies that those marks and the EDT's own
   * have ended, NULL when they had when it was written, read only once a call
   * wrote sync_joined or made a mark. */
  uint64_t sync_marked;
  uint64_t sync_joined;
  struct arts_edt_queue_entry_s *sync_entry;
#endif
  /* The link to the first entry; written once, by the block's first append. */
  _Atomic(struct arts_edt_queue_entry_s *) first;
  struct arts_edt_queue_entry_s entry[ARTS_EDT_QUEUE_INLINE];
};

/* The admission, for an EDT that cut (q its queue block, not NULL): true when
 * the operation of class cls on obj runs at the call, false when the producer
 * appends it.  Each class's question is stated with the class.  The producer
 * asks before every operation but a data operation on a block whose hold is
 * not marked `named` (arts_dep_acq_s, arts_created_db_s), which runs at the
 * call unasked.
 *
 * INVARIANT: whoever appends an entry (arts_edt_queue_append) or opens a cut at
 * the call (arts_edt_queue_open_cut) that names a block the EDT holds marks
 * that hold before the EDT's next operation (arts_db_hold_named, or
 * arts_dep_named where the slot is known); the calls that act on a hold (db.c)
 * do so for the entries their operations leave.  An unmarked hold whose block a
 * live entry names is released ahead of that entry. */
bool arts_edt_queue_admits(struct arts_edt_queue_s *q,
                           enum arts_edt_queue_class_e cls, arts_guid_t obj);

/* The entries the producer has appended.  Asked before and after an operation
 * it runs at the call, the two differ when the operation opened a cut. */
static inline uint64_t
arts_edt_queue_appended(const struct arts_edt_queue_s *q) {
  return q != NULL ? q->appended : 0u;
}

/* The admission for any EDT: one that never cut (q NULL) runs every
 * operation at the call, and the producer's one plain load of q decides it
 * with no call. */
static inline bool arts_edt_queue_at_call(struct arts_edt_queue_s *q,
                                          enum arts_edt_queue_class_e cls,
                                          arts_guid_t obj) {
  return q == NULL || arts_edt_queue_admits(q, cls, obj);
}

/* An operation the admission did not let run at the call: the producer
 * appends it as an OP naming obj, whose frame `run` runs at its turn on the
 * `size` bytes of `args` (at most ARTS_EDT_QUEUE_ARGS), and claims; a claim
 * that finds the baton free advances on this thread before returning.  q is
 * not NULL: something is live. */
void arts_edt_queue_append(struct arts_edt_queue_s *q, arts_guid_t obj,
                           arts_edt_queue_run_t run, const void *args,
                           size_t size);

/* An operation that never opens a cut, for an EDT that cut (q not NULL): its
 * frame `run` on the `size` bytes of `args` runs at once, with no entry
 * (turn NULL), when the admission lets the operation of class cls on obj run
 * at the call, and otherwise is appended to run at its turn.  An entry calls
 * it from a function of its own that is never inlined, so the entry's path for
 * an EDT with no queue carries none of it. */
static inline void arts_edt_queue_issue(struct arts_edt_queue_s *q,
                                        enum arts_edt_queue_class_e cls,
                                        arts_guid_t obj,
                                        arts_edt_queue_run_t run, void *args,
                                        size_t size) {
  if (arts_edt_queue_at_call(q, cls, obj)) {
    run(NULL, args);
  } else {
    arts_edt_queue_append(q, obj, run, args, size);
  }
}

#ifdef ARTS_DB_SYNC_MARKS
/* The producer's last entry.  q has one; the entry may be retired already, and
 * its storage lives as long as the EDT. */
static inline struct arts_edt_queue_entry_s *
arts_edt_queue_last(struct arts_edt_queue_s *q) {
  char *at =
      (char *)q->tail_link - offsetof(struct arts_edt_queue_entry_s, next);
  return (struct arts_edt_queue_entry_s *)(void *)at;
}

/* Asked by the producer: whether a live entry, `from` or a later one, names
 * obj.  An entry before `from` does not count: it may retire first. */
bool arts_edt_queue_live_names_from(struct arts_edt_queue_s *q,
                                    struct arts_edt_queue_entry_s *from,
                                    arts_guid_t obj);
#endif

/* Opens a cut for the operation a frame runs, taking a reference on the EDT
 * for the record, and returns the record with due 1, the frame's own unit,
 * marked queued (cut.h): its answers take their units with
 * arts_edt_queue_unit.  At the call (turn NULL) the producer appends a CUT
 * naming obj to the queue *qp, making the block for the control block cb
 * when *qp is NULL.  At a turn the holder converts the entry `turn`, the head
 * OP it runs, in place (qp, cb and obj are not read).  The frame then charges
 * and exposes each answer (arts_cut_charge) and drops its own unit
 * (arts_cut_frame_drop); a drop that took due to zero means every answer
 * already came, and the frame runs arts_edt_queue_continue itself. */
struct arts_cut_s *arts_edt_queue_open_cut(struct arts_edt_queue_s **qp,
                                           arts_shared_ptr_t cb,
                                           struct arts_edt_queue_entry_s *turn,
                                           arts_guid_t obj,
                                           enum arts_cut_site_e site);

/* Opens the cut of the data operation on obj whose frame the calling thread
 * runs, as arts_edt_queue_open_cut does: at its turn, by converting the entry
 * the holder runs, which the holder marks for the frame and restores after it
 * (a frame's runtime call can close another EDT's cut and run that EDT's
 * frames); at the call, by appending a CUT to the queue of the EDT the thread
 * runs.  A GPU EDT's end runs on a thread that runs no EDT, so a frame of it
 * that would open a cut has no queue and ends the run. */
struct arts_cut_s *arts_edt_queue_open_frame_cut(arts_guid_t obj,
                                                 enum arts_cut_site_e site);

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* Asked by a data operation's frame before it would open a cut: true when it
 * runs at the call of a CPU EDT none of whose entries is live, so nothing the
 * EDT issued before the operation is still waited for.  A frame at its turn
 * answers false, its own entry being live.  The answer holds until the
 * calling thread appends: no other thread does, and entries only retire. */
bool arts_edt_queue_frame_alone(void);
#endif

/* An answer's unit on a queued record, after the answer wrote what it brings
 * into it.  True when it took due to zero: the caller runs
 * arts_edt_queue_continue, at once or after its own state transition.
 * False: the record is no longer the caller's; it touches it no more. */
bool arts_edt_queue_unit(struct arts_cut_s *cut);

/* The CTS's unit on a queued record's CTS counter (cut.h), after the CTS
 * wrote its landing into the record.  True when it took the counter to zero:
 * the caller runs what follows the CTS.  False: the frame's own drop on that
 * counter will; the caller touches the record no more.  Whichever runs it,
 * the record stays open across it: an answer still owed on due waits for
 * what follows the CTS. */
bool arts_edt_queue_cts_unit(struct arts_cut_s *cut);

/* The continuation of a record whose due a unit took to zero: runs `cont`
 * (none when NULL); unless it re-charged the record, stores done, claims, and
 * advances when the claim finds the baton free and FINAL clear; and drops the
 * record's reference on the EDT last.  A claim that reads FINAL does nothing
 * but drop that reference. */
void arts_edt_queue_continue(struct arts_cut_s *cut,
                             arts_edt_queue_cont_t cont);

/* The producer's end, after its end's operations were issued: true when the
 * EDT never cut (q NULL), and the caller drops the runnable-phase reference
 * itself; false when the END claim passed it to the queue, whose FINAL
 * put-down drops it.  The END claim is the producer's last access to the
 * EDT unless it found the baton free, and then the producer advances first. */
bool arts_edt_queue_end(struct arts_edt_queue_s *q);

/* The end of a run that left the queue: for every open record, a CUT whose
 * continuation never stored done, releases what that continuation would
 * have released, the record's held counts (cut.h) and its reference on the
 * EDT.  Called once, after every other thread stopped; nothing when q is
 * NULL.  It frees nothing directly; its last drop may free the EDT, and with
 * it the block, which the caller touches no more. */
void arts_edt_queue_sweep(struct arts_edt_queue_s *q);

#ifdef ARTS_DEBUG_TEARDOWN
/* The rank's entries linked and not yet retired, read by the teardown's
 * quiescence walk after every other thread stopped: an operation that never
 * ran or a cut that never closed. */
uint64_t arts_edt_queue_entries_live(void);
#endif

/* Frees the block and its chunks, with the EDT, at its last reference;
 * nothing when q is NULL. */
void arts_edt_queue_free(struct arts_edt_queue_s *q);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EDT_QUEUE_H */
