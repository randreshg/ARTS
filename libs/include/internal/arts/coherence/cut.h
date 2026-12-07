/* SPDX-License-Identifier: Apache-2.0
 *
 * A cut record: one wait of a release or of a create for answers from
 * another rank, and the state those answers bring.
 *
 * A record counts the units still owed on it.  The frame that opens it owes
 * one; it charges one more for each answer before that answer can exist (the
 * send or the push that exposes the answer follows the charge), and drops its
 * own unit after its last charge.  An answer writes what it carries into the
 * record and then takes its unit.  The unit that reads 1 takes the counter to
 * zero, and only one does: when the frame's own drop is that unit, every
 * answer already came.  Otherwise, on a record its frame sleeps on, the
 * answer whose unit it is posts the record's semaphore (arts_cut_unit) and
 * touches the record no more; on a record in an EDT's queue (edt_queue.h)
 * the unit is arts_edt_queue_unit, which posts nothing, and the thread whose
 * unit took the counter to zero runs the continuation.  A unit that finds
 * the counter at zero was never charged.
 *
 * A record's address travels as an answer's `cut` and is interpreted only on
 * the rank that opened it.
 */

#ifndef ARTS_COHERENCE_CUT_H
#define ARTS_COHERENCE_CUT_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts.h" /* arts_guid_t */
#include "arts/utils/shared.h" /* arts_shared_ptr_t */
#include "arts/utils/stdatomic_compat.h"

#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>

/* The wait a record is. */
enum arts_cut_site_e {
  /* A write half's publish: its waiter, its flight's gate when the frame
   * claimed the flight, and, on the CTS counter, the CTS of a flight that
   * found no credit. */
  ARTS_CUT_PUBLISH = 1,
  ARTS_CUT_GRANT_RETURN,  /* a hand-back sent on its own */
  ARTS_CUT_EXCL_ANNOUNCE, /* an exclusive write release with no landing */
  ARTS_CUT_WRITE_BACK,    /* a write-back: its CTS, then its ACK */
  ARTS_CUT_CREATE,        /* a create whose home is another rank */
};

/* The counts a queued record's continuation acts under, taken by its frame
 * before it exposes the first answer (NULL where the site takes none).
 * Released by the continuation of the record's last phase or, on a record
 * whose answer the end cut, by the queue's sweep where the teardown runs one
 * (edt_queue.h). */
struct arts_cut_held_s {
  arts_shared_ptr_t pin;    /* on the block's descriptor */
  arts_shared_ptr_t source; /* on the buffer its transfer is posted from */
};

struct arts_cut_s {
  /* The units owed: the frame's own and one per answer awaited.  Charged
   * relaxed by the frame while it holds its own unit, or, to re-open a record
   * a phase took to zero, by its frame or by a queued record's continuation
   * (arts_cut_charge); every unit is an acq_rel fetch_sub, whose release half
   * publishes what its thread wrote into the record and whose acquire half,
   * in the unit that reads 1, takes every earlier unit's. */
  _Atomic(uint32_t) due;
  /* The CTS counter of a publish flight that found no credit, on a record
   * its frame sleeps on: the claimer frame's unit and the CTS's, both charged
   * before the announce leaves; the same orders as due's.  The frame's unit
   * on due keeps due above zero while the frame waits on this one. */
  _Atomic(uint32_t) cts;
  /* 1 once the record's last phase has ended and what follows it has run:
   * the frame's own code after its wait, or a queued record's continuation;
   * stored with release by the close. */
  _Atomic(uint8_t) done;
  uint8_t site; /* enum arts_cut_site_e, written at the open */
  /* 1 on a record in an EDT's queue, 0 on a record its frame sleeps on:
   * written at the open, before the record is exposed, and read by a unit
   * before it takes itself, while it still keeps its counter above zero, and
   * by the close.  It names the live member of the union below. */
  uint8_t queued;
  /* What the answer that takes a unit brings, written by it before that unit
   * and read after the counter's zero, by the frame or by a queued record's
   * continuation: a create's issued name, and the landing a CTS names, the
   * line a write-back's CTS names, or a credit an answer refills (cookie only
   * where the cell's landing has one). */
  arts_guid_t name;
  struct {
    uint64_t addr;
    uint64_t key;
    uint64_t txid;
    uint64_t cookie;
  } landing;
  /* One member is live, chosen by `queued` at the open, before the record is
   * exposed: on a record its frame sleeps on, the frame's sleep, posted only
   * by an answer's unit that takes a counter to zero, so once per sleep; on a
   * queued record, which no unit posts and no frame waits on, its held
   * counts. */
  union {
    sem_t sem;
    struct arts_cut_held_s held;
  };
};

/* Opens a record for one wait of `site`: due 1 (the frame's unit), the CTS
 * counter 0, done 0.  A record its frame sleeps on (queued false) gets its
 * semaphore at 0; a queued record (edt_queue.h) holds nothing yet.  The
 * record is the frame's alone until a charged answer exposes it. */
void arts_cut_open(struct arts_cut_s *cut, enum arts_cut_site_e site,
                   bool queued);

/* Charges n units on due, each for an answer not yet exposed.  Called by the
 * frame while it holds its own unit, or, to re-open a record whose due a phase
 * took to zero for its next phase, with its own unit counted in n. */
void arts_cut_charge(struct arts_cut_s *cut, uint32_t n);

/* An answer's unit on due of a record its frame sleeps on, after the answer
 * wrote what it brings.  Returns true when it took due to zero: it has posted
 * the semaphore and touches the record no more. */
bool arts_cut_unit(struct arts_cut_s *cut);

/* The frame's own unit on due, after its last charge.  True when it took due
 * to zero: every answer came and nothing posts.  False when an answer is still
 * owed: on a record its frame sleeps on, that answer's unit posts the
 * semaphore; on a queued record, it runs the continuation, and the frame
 * touches the record no more. */
bool arts_cut_frame_drop(struct arts_cut_s *cut);

/* The CTS counter: charged with the claimer frame's unit and the CTS's before
 * the announce leaves; the CTS's unit, after it wrote the landing; and the
 * frame's drop.  Each returns, posts and touches the record as its twin on
 * due does.  A record its frame sleeps on only: arts_cut_cts_unit refuses a
 * queued record. */
void arts_cut_cts_charge(struct arts_cut_s *cut);
bool arts_cut_cts_unit(struct arts_cut_s *cut);
bool arts_cut_cts_frame_drop(struct arts_cut_s *cut);

/* Ends a record after its last phase, every counter at zero: done is stored,
 * and the semaphore of a record its frame sleeps on destroyed. */
void arts_cut_close(struct arts_cut_s *cut);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_CUT_H */
