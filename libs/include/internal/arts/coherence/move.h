/* SPDX-License-Identifier: Apache-2.0
 *
 * An acquired EDT that has not begun moves to another rank with what it holds.
 *
 * No hold is released and none is acquired: until GIVE leaves, the EDT holds
 * its blocks on the giver; from then on the message holds them; from its
 * install on, it holds them on the taker.  A block it only reads travels as the
 * bytes it held, into a buffer of its own that nobody writes; a block it writes
 * travels with the right to write it.
 *
 *   giver                          taker                       a block's home
 *   may go?  close.  OFFER ----->  a landing for each block
 *        <------------------ TAKE
 *   PUT each block's bytes
 *   the rights and holds leave
 *   GIVE ----------------------->  install; each block in:
 *                                  a written one: MOVED ---->  names the taker
 *                                          <--------- MOVED_ANSWER
 *
 * Where no byte is to come, GIVE answers the ask.  OFFER, TAKE and GIVE are
 * acted on by the named thread (edt_steal.h) alone; bytes, MOVED and its answer
 * by the thread they arrive on.
 *
 * On the giver an EDT is at every moment in one place: a deque, the named
 * thread's hands or its table of offers, or nowhere once GIVE has left.  The
 * taker can refuse an offer it has no memory for: nothing has changed on either
 * rank then but the giver's closes, which it undoes.
 *
 * A moved EDT's queue has one producer.  The records that wait for the homes'
 * answers are opened by the frame that installs the EDT, all before the first
 * landing's expectation is registered; the EDT's body is the producer after it
 * was queued, which the last account of its acquire count publishes.
 */
#ifndef ARTS_COHERENCE_MOVE_H
#define ARTS_COHERENCE_MOVE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts/runtime_types.h"
#include "arts/transport/protocol.h"
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"

#include <stdbool.h>
#include <stdint.h>

struct arts_cut_s;

/* The most EDTs of one gift. */
#define ARTS_MOVE_EDTS_MAX 32u
/* The most blocks of one gift, a block counted for each EDT that names it. */
#define ARTS_MOVE_BLOCKS_MAX 1024u
/* The most bytes of blocks one gift brings, which its taker must have room for
 * at once. */
#define ARTS_MOVE_BYTES_MAX (UINT64_C(256) << 20)

/* The taker's record of one block of an offer, from OFFER, or from a GIVE that
 * had none before it, to the block's last step here.  Drawn by the named
 * thread; a record's fields are published to another thread by what makes that
 * thread act on it: the expectation, the parked step, a message. */
struct arts_move_in_s {
  /* 1 from the draw; 0, stored with release by whoever ends the record, whose
   * last access that is; read with acquire before the record is drawn again. */
  _Atomic(uint8_t) live;
  uint8_t mode; /* DB_MODE_RO or DB_MODE_RW */
  uint32_t slot;
  uint32_t giver; /* the rank that gave the EDT; from GIVE on, as slot */
  arts_guid_t db_guid;
  uint64_t size; /* the block's bytes; 0: the slot has none */
  /* NULL until GIVE.  From then on the EDT stays installed while the record is
   * live: a read's account of the slot, or a written block's record in the
   * EDT's queue, is still owed. */
  struct arts_edt_s *edt;
  /* A written block's descriptor, a count of this record's until the slot takes
   * it over as its pin. */
  arts_shared_ptr_t db;
  /* Memory drawn for the bytes, this record's until they are in; the end
   * returns it if they never come.  NULL: none to come. */
  struct arts_db_buffer_s *landing;
  struct arts_msg_move_landing_s to; /* what TAKE says of it */
  struct arts_cut_s *cut; /* a written block's record in the EDT's queue */
  struct arts_msg_move_right_s right;
  void *trailer; /* the right's trailer_size bytes, owned; NULL: none */
  struct arts_move_in_s *next; /* the offer's next block, until GIVE */
  /* From the read that has the landing, the next one of the gift that shares
   * its bytes; `shared` in each but the first. */
  struct arts_move_in_s *shares;
  bool shared;
};

/* ---- EDT-wide: the named thread's, unless said ---- */

/* The bytes of one gift's GIVE this EDT takes at most, and the bytes of blocks
 * it brings at most.  The EDT has been taken from a deque. */
uint64_t arts_move_message_bytes(const struct arts_edt_s *edt);
uint64_t arts_move_block_bytes(const struct arts_edt_s *edt);
/* Whether the EDT, its acquire phase begun, holds a block. */
bool arts_move_holds(const struct arts_edt_s *edt);
/* No EDT that holds a block ever leaves a rank in this cell. */
#ifdef ARTS_VALIDITY_EXCL
#define ARTS_MOVE_BLOCKS_STAY true
#else
#define ARTS_MOVE_BLOCKS_STAY false
#endif
/* The blocks the EDT names, each once. */
unsigned int arts_move_blocks(const struct arts_edt_s *edt);
/* Whether the EDT, taken from a deque, may go in a message with `room` bytes
 * left for it: its flags, its slots, its part of the message, and each block it
 * holds by its cell's look; the bytes and the number of its blocks are the
 * caller's to bound.  A snapshot: what another thread's hold decides is decided
 * by the close. */
bool arts_move_may_go(const struct arts_edt_s *edt, uint64_t room);
/* Closes the blocks the EDT writes to every acquisition of this rank.  False:
 * one could not be, and those closed are open again. */
bool arts_move_close(struct arts_edt_s *edt);
/* Opens them again: the EDT stays. */
void arts_move_undo(struct arts_edt_s *edt);
/* `n` closed EDTs, 1 to ARTS_MOVE_EDTS_MAX, that fit one message, for `taker`,
 * whose ask this answers and which has no other offer of this rank.  True: GIVE
 * has left, and the EDTs are gone; false: it leaves once the taker has its
 * landings. */
bool arts_move_send(unsigned int taker, struct arts_edt_s *const *edts,
                    unsigned int n);
void arts_move_offered(const struct arts_msg_edt_steal_offer_packet_s *offer);
/* The EDTs given, GIVE having left; 0: the taker refused, and they are back in
 * this thread's deque and in the counts of their kinds, their blocks open: the
 * caller answers the ask. */
unsigned int
arts_move_taken(const struct arts_msg_edt_steal_take_packet_s *take);
/* The EDTs installed.  `asked`: the tick of the ask that the gift answers,
 * which each of them carries. */
unsigned int
arts_move_given(const struct arts_msg_edt_steal_give_packet_s *give,
                uint32_t asked);
/* The end, once every other runtime thread stopped.  arts_move_discard returns
 * the EDTs offered and not given, which are in no deque, and forgets them.
 * arts_move_landings_discard, once no peer's write can land any more, returns
 * the landings of offers whose GIVE never came, and frees the records. */
unsigned int arts_move_discard(void);
void arts_move_landings_discard(void);
#ifdef ARTS_DEBUG_TEARDOWN
/* The live records of installed EDTs: each is a wait of an EDT of this rank. */
unsigned int arts_move_waits(void);
/* The live records of no EDT that are not the open offer's: none in any legal
 * end, since a record of an offer is the offer's until its gift or its
 * refusal. */
unsigned int arts_move_forgotten(void);
#endif

/* OOO_DB_MOVE_LAND: a written block's landing on its home, whose create had not
 * arrived when the block was offered.  args: the address of its record. */
void arts_handler_db_move_land(void *item, void *args);
/* MOVED_ANSWER, on any thread. */
void arts_move_answer_arrived(
    const struct arts_msg_db_moved_answer_packet_s *answer);

/* ---- the arm's part: one definition a cell ---- */

/* Whether an EDT that holds the block in `mode` may take it along.  A
 * snapshot. */
bool arts_db_move_look(struct arts_db_cache_s *cache,
                       arts_db_access_mode_t mode);
/* A written block closed to this rank's acquisitions; false: it could not be.
 */
bool arts_db_move_close(struct arts_db_cache_s *cache);
void arts_db_move_undo(struct arts_db_cache_s *cache);
/* The most bytes a written block's trailer has, a multiple of 8. */
uint32_t arts_db_move_trailer_max(void);
/* On the taker: whether a block's bytes come.  `db` is NULL where the rank has
 * no descriptor of it: none is made for a gift that may still be refused, since
 * the home knows nothing of it. */
bool arts_db_move_needs_bytes(const struct arts_db_s *db,
                              arts_db_access_mode_t mode);
/* The landing of a written block of `size` bytes; NULL: no memory for it. */
struct arts_db_buffer_s *arts_db_move_land(struct arts_db_s *db, uint64_t size,
                                           struct arts_msg_move_landing_s *out);
/* On the giver, once the block's bytes were posted: the right leaves this rank
 * into `r`.  Returns the bytes written at `trailer`, a multiple of 8. */
uint64_t arts_db_move_give(struct arts_db_s *db, unsigned int taker,
                           struct arts_msg_move_right_s *r, void *trailer);
/* On the taker, the bytes in: the rank gets the right, the slot's record the
 * payload and the descriptor's pin, the home MOVED, which goes last.  The
 * record may be ended when it returns, by the answer. */
void arts_db_move_install(struct arts_move_in_s *in);
/* On the home: it knows the taker, and answers. */
void arts_db_move_home(struct arts_db_s *db,
                       const struct arts_msg_db_moved_packet_s *p);
/* On the taker, the home's answer: what it brings, before the block's record in
 * the EDT's queue is closed. */
void arts_db_move_answered(struct arts_move_in_s *in,
                           const struct arts_msg_move_landing_s *credit);
/* Whether the EDT waits for the home's answer before it begins. */
bool arts_db_move_gates(void);

/* For the arm.
 * Fresh memory for `size` bytes that come to this rank, and where they go;
 * NULL: there is none. */
struct arts_db_buffer_s *
arts_move_landing_draw(uint64_t size, struct arts_msg_move_landing_s *out);
/* MOVED for `in` to the block's home, another rank or this one. */
void arts_move_tell_home(struct arts_move_in_s *in);
/* The home's answer to `rank`, another one or this. */
void arts_move_answer(unsigned int rank, arts_guid_t db_guid, uint64_t in,
                      const struct arts_msg_move_landing_s *credit);

#ifdef ARTS_DEBUG_INJECTION
/* Each NULL unless a test sets it, before any runtime thread exists.
 *
 * In place of the giver: called on the named thread when an ask is answered;
 * returns how many EDTs it put in `edts`, at most `most`, each taken from a
 * deque. */
extern unsigned int (*arts_move_pick_hook)(unsigned int asker,
                                           struct arts_edt_s **edts,
                                           unsigned int most);
/* Whether the memory for a landing of `db` is refused. */
extern bool (*arts_move_refuse_hook)(arts_guid_t db, uint64_t size);
/* May hold its thread. */
extern void (*arts_move_step_hook)(unsigned int step, arts_guid_t object,
                                   uint64_t value);
enum arts_move_step_e {
  ARTS_MOVE_STEP_UNDONE,
  ARTS_MOVE_STEP_OFFERED,   /* value: the taker */
  ARTS_MOVE_STEP_TAKE_SENT, /* value: the landings in it; none: refused or no
                               byte is to come */
  ARTS_MOVE_STEP_COUNTED,   /* the word given up, its trailer not yet taken */
  ARTS_MOVE_STEP_GIVEN,     /* an EDT left; value: the taker */
  ARTS_MOVE_STEP_INSTALLED, /* an EDT */
  ARTS_MOVE_STEP_MOVED_IN,  /* a block, on its home; value: the taker */
  ARTS_MOVE_STEP_NAMED,     /* the name written, held things not yet sent on */
  ARTS_MOVE_STEP_ANSWERED,  /* a block, on the taker */
  ARTS_MOVE_STEP_OPENED,
  ARTS_MOVE_STEP_SHUT,   /* one written block of an EDT is closed */
  ARTS_MOVE_STEP_STARTED /* an EDT waits for no more than bytes and answers */
};
#define ARTS_MOVE_STEP(step, object, value)                                    \
  do {                                                                         \
    if (arts_move_step_hook != NULL) {                                         \
      arts_move_step_hook(ARTS_MOVE_STEP_##step, (object), (value));           \
    }                                                                          \
  } while (0)
#else
#define ARTS_MOVE_STEP(step, object, value) ((void)(object), (void)(value))
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_MOVE_H */
