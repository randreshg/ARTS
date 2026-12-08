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
 * the unit is arts_edt_queue_unit (arts_edt_queue_cts_unit on the CTS
 * counter), which posts nothing, and the thread whose unit took the counter
 * to zero runs the continuation.  A unit that finds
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
#include "arts/utils/lockfree_lifo.h" /* arts_lf_link_t */
#include "arts/utils/shared.h" /* arts_shared_ptr_t */
#include "arts/utils/stdatomic_compat.h"

#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>

/* Whether a cell's write halves that publish to the block's home, and the
 * hand-backs its releases send on their own, are records in the releasing
 * EDT's queue (1), whose continuations run what follows their answers, or
 * records their frames sleep on (0). */
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_HOME)
#define ARTS_PUB_CUT 1
#else
#define ARTS_PUB_CUT 0
#endif

/* The wait a record is. */
enum arts_cut_site_e {
  /* A write half's publish: its waiter, its flight's gate when the frame
   * claimed the flight, and, on the CTS counter, the CTS of a flight that
   * found no credit; then, on a release whose hand-back leaves on its own,
   * that hand-back's answer. */
  ARTS_CUT_PUBLISH = 1,
  ARTS_CUT_GRANT_RETURN, /* a hand-back sent on its own */
  ARTS_CUT_WRITE_BACK,   /* a write-back: its CTS, then its ACK */
  ARTS_CUT_CREATE,       /* a create whose home is another rank */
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
  arts_shared_ptr_t pin;    /* on the block's descriptor */
  arts_shared_ptr_t source; /* on the buffer its transfer is posted from */
};

struct arts_cut_s;

/* A publish record's node on its block's waiter stack (pub_waiters): one unit
 * of the record's due, taken once a publish of at least `version` is
 * acknowledged.  Written before its push; after the drain that takes it, the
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
   * commit leg, which the gate's unit on due waits for: on a record its frame
   * sleeps on, the frame's own unit on due also keeps due above zero while
   * the frame waits on this counter; on a queued record, the thread whose
   * unit took this counter to zero sends them. */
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
  /* On a queued publish record (ARTS_CUT_PUBLISH): true on a release's
   * record, whose continuation at the acknowledgement runs the release's
   * count-dropping edge, false on a publish's, which has none.  Written by
   * the frame before its first push; false on every other record. */
  bool edge;
  /* On a queued publish record of a release: enum arts_cut_hand_back_e,
   * written by the frame, OWED or NONE before its first push and CARRIED
   * before the drive of the flight it claimed; read by that drive, by what
   * follows the CTS and by the continuation at the acknowledgement.  NONE on
   * every other record. */
  uint8_t hand_back;
  /* What the answer that takes a unit brings, written by it before that unit
   * and read after the counter's zero, by the frame or by a queued record's
   * continuation: the landing a CTS names, the line a write-back's CTS
   * names, or a credit an answer refills (cookie only where the cell's
   * landing has one). */
  struct {
    uint64_t addr;
    uint64_t key;
    uint64_t txid;
    uint64_t cookie;
  } landing;
  /* One member is live, chosen by `queued` at the open, before the record is
   * exposed.  On a record its frame sleeps on: the frame's sleep, posted only
   * by an answer's unit that takes a counter to zero, so once per sleep, and
   * the name a create's answer issues, written by that answer before its
   * unit and read by the frame after its wait.  On a queued record, which no
   * unit posts and no frame waits on: `q`. */
  union {
    struct {
      sem_t sem;
      arts_guid_t name;
    };
    struct arts_cut_queued_s q;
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
 * due does.  arts_cut_cts_unit is the unit of a record its frame sleeps on
 * and refuses a queued record, whose CTS's unit is arts_edt_queue_cts_unit
 * (edt_queue.h); the frame's drop serves both. */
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
