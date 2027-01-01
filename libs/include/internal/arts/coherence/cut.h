/* SPDX-License-Identifier: Apache-2.0
 *
 * A cut record: one wait of a release for answers from another rank, in the
 * releasing EDT's queue (edt_queue.h), and the state those answers bring.
 *
 * A record counts the units still owed on it.  The frame that opens it owes
 * one; it charges one more for each answer before that answer can exist (the
 * send or the push that exposes the answer follows the charge), and drops its
 * own unit after its last charge.  An answer writes what it carries into the
 * record and then takes its unit (arts_edt_queue_unit, or
 * arts_edt_queue_cts_unit on the CTS counter).  The unit that reads 1 takes
 * the counter to zero, and only one does: when the frame's own drop is that
 * unit, every answer already came; otherwise the thread whose unit took the
 * counter to zero runs the continuation.  A unit that finds the counter at
 * zero was never charged.
 *
 * A record's address travels as an answer's `cut` and is interpreted only on
 * the rank that opened it.
 */

#ifndef ARTS_COHERENCE_CUT_H
#define ARTS_COHERENCE_CUT_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts.h"                     /* arts_guid_t */
#include "arts/utils/lockfree_lifo.h" /* arts_lf_link_t */
#include "arts/utils/shared.h"        /* arts_shared_ptr_t */
#include "arts/utils/stdatomic_compat.h"

#include <stdbool.h>
#include <stdint.h>

/* The wait a record is.  A cell that comes to open one while a word of another
 * block can already be read by an EDT of the rank belongs in
 * ARTS_DB_SYNC_MARKS (db_sync.h). */
enum arts_cut_site_e {
  /* A write half's publish: its waiter, its flight's gate when the frame
   * claimed the flight, and, on the CTS counter, the CTS of a flight that
   * found no credit; then, on a release whose hand-back leaves on its own,
   * that hand-back's answer. */
  ARTS_CUT_PUBLISH = 1,
  ARTS_CUT_GRANT_RETURN, /* a hand-back sent on its own */
  ARTS_CUT_WRITE_BACK,   /* a write-back: its CTS, then its ACK */
  /* A write half's entry on the invalidation round of the rank that holds
   * the write grant (INV under OWNER): the round's finish takes its unit. */
  ARTS_CUT_INV_ROUND,
  /* An EDT's wait for a mark of its rank (db_sync.h): the mark's end takes its
   * unit, and held.pin is the wait's count on the mark. */
  ARTS_CUT_SYNC_MARK,
  /* A block a moved EDT writes: its one unit is the answer of the block's home,
   * which then knows this rank.  Opened before the EDT is queued, by the frame
   * that installs it. */
  ARTS_CUT_MOVED,
};

/* What a queued publish record of a release owes the home of the write
 * right: the release's hand-back claim and the flight its frame claimed or
 * joined decide it. */
enum arts_cut_hand_back_e {
  ARTS_CUT_HAND_BACK_NONE = 0, /* no claim won: the release's own edge */
  ARTS_CUT_HAND_BACK_OWED,     /* won, and the frame joined a flight */
  ARTS_CUT_HAND_BACK_CARRIED,  /* won, and the frame's own flight carries it */
};

/* The counts a queued record's continuations act under, each taken by its
 * frame before it exposes the first answer whose continuation reads it (NULL
 * where the site, or the frame's path, takes none).
 * Released by the continuation of the record's last phase or, on a record
 * whose answer the end cut, by the queue's sweep where the teardown runs one
 * (edt_queue.h). */
struct arts_cut_held_s {
  arts_shared_ptr_t pin;    /* on the block's descriptor, or on the mark awaited
                             * (ARTS_CUT_SYNC_MARK) */
  arts_shared_ptr_t source; /* on the buffer its transfer is posted from */
};

struct arts_cut_s;

/* A publish record's node on its block's waiter stack (pub_waiters): one unit
 * of the record's due, taken once a publish of at least `version` is
 * acknowledged.  A wait for a mark pushes it on the mark's list, with no
 * version.  Written before its push; after the drain that takes it, the
 * drainer alone writes its link, and nothing touches it after its unit. */
struct arts_db_pub_waiter_s {
  arts_lf_link_t link;    /* FIRST — Treiber membership */
  uint64_t version;       /* covered once a publish >= this is ACKed */
  struct arts_cut_s *cut; /* the releaser's record */
};

/* What a queued record carries beside its counters: its held counts and, on a
 * publish record (ARTS_CUT_PUBLISH), the nodes its frame pushes (the waiter,
 * and the flight's gate when the frame claimed the flight).  The frame writes
 * each before the push or send that exposes it: the nodes to the
 * acknowledgement's drain, the gate's version also to the CTS counter's
 * zero-taker, the held counts to the continuation that reads them after its
 * counter's zero.  A named member of the record, since a node holds an atomic
 * link. */
struct arts_cut_queued_s {
  struct arts_cut_held_s held;
  struct arts_db_pub_waiter_s waiter;
  struct arts_db_pub_waiter_s gate;
};

struct arts_cut_s {
  /* The units owed: the frame's own and one per answer awaited.  Charged
   * relaxed by the frame while it holds its own unit, or, to re-open a record
   * a phase took to zero, by its frame or by a queued record's continuation
   * (arts_cut_charge); every unit is an acq_rel fetch_sub, whose release half
   * publishes what its thread wrote into the record and whose acquire half,
   * in the unit that reads 1, takes every earlier unit's. */
  _Atomic(uint32_t) due;
  /* The CTS counter of a publish flight that found no credit: the claimer
   * frame's unit and the CTS's, both charged before the announce leaves; the
   * same orders as due's.  Its zero is followed by the flight's PUT and
   * commit leg, which the gate's unit on due waits for: the thread whose unit
   * took this counter to zero sends them.  Only a publish record is charged
   * on it. */
  _Atomic(uint32_t) cts;
  /* 1 once the record's last phase has ended and its continuation has run;
   * stored with release by the close. */
  _Atomic(uint8_t) done;
  uint8_t site; /* enum arts_cut_site_e, written at the open */
  /* On a queued publish record (ARTS_CUT_PUBLISH) and a round record
   * (ARTS_CUT_INV_ROUND): true on a release's record, whose continuation at
   * the answer runs the release's count-dropping edge, false on a publish's,
   * which has none.  Written by the frame before its first push or submit;
   * false on every other record. */
  bool edge;
  /* On a queued publish record of a release: enum arts_cut_hand_back_e,
   * written by the frame, OWED or NONE before its first push and CARRIED
   * before the drive of the flight it claimed; read by that drive, by what
   * follows the CTS and by the continuation at the acknowledgement.  NONE on
   * every other record. */
  uint8_t hand_back;
  /* What the answer that takes a unit brings, written by it before that unit
   * and read after the counter's zero, by the frame or by the record's
   * continuation: the landing a CTS names, the line a write-back's CTS
   * names, or a credit an answer refills (cookie only where the cell's
   * landing has one). */
  struct {
    uint64_t addr;
    uint64_t key;
    uint64_t txid;
    uint64_t cookie;
  } landing;
  struct arts_cut_queued_s q;
};

/* Opens a record for one wait of `site`: due 1 (the frame's unit), the CTS
 * counter 0, done 0, and no held count.  The record is the frame's alone
 * until a charged answer exposes it. */
void arts_cut_open(struct arts_cut_s *cut, enum arts_cut_site_e site);

/* Charges n units on due, each for an answer not yet exposed.  Called by the
 * frame while it holds its own unit, or, to re-open a record whose due a phase
 * took to zero for its next phase, with its own unit counted in n. */
void arts_cut_charge(struct arts_cut_s *cut, uint32_t n);

/* The frame's own unit on due, after its last charge.  True when it took due
 * to zero: every answer came.  False when an answer is still owed: that
 * answer's unit runs the continuation, and the frame touches the record no
 * more. */
bool arts_cut_frame_drop(struct arts_cut_s *cut);

/* The CTS counter of a record: charged with the claimer frame's unit and the
 * CTS's before the announce leaves, then dropped by the frame.  The CTS's own
 * unit, taken after it wrote the landing, is arts_edt_queue_cts_unit
 * (edt_queue.h). */
void arts_cut_cts_charge(struct arts_cut_s *cut);
bool arts_cut_cts_frame_drop(struct arts_cut_s *cut);

/* Ends a record after its last phase, every counter at zero: done is
 * stored. */
void arts_cut_close(struct arts_cut_s *cut);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_CUT_H */
