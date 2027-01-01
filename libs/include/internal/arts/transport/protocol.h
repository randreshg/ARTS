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
#ifndef ARTS_TRANSPORT_PROTOCOL_H
#define ARTS_TRANSPORT_PROTOCOL_H
#ifdef __cplusplus
extern "C" {
#endif
#include "arts/runtime_types.h"

#include <assert.h> /* static_assert, in C and in C++ alike */

enum arts_msg_type {
  MSG_SHUTDOWN,
  MSG_EDT_SATISFY_SLOT,
  MSG_EVENT_SATISFY_SLOT,
  MSG_EVENT_ADD_DEPENDENCE,
  MSG_EDT_CREATE,
  MSG_EVENT_CREATE,
  MSG_TIME_SYNC_REQUEST,
  MSG_TIME_SYNC_RESPONSE,
  /* coherence protocol messages.  The dispatcher routes these to
   * arts_handler_db_* in libs/src/core/coherence/handlers.c.
   * Members are appended in order, with no gaps and no explicit values. */
  MSG_DB_GRANT_REQUEST,
  MSG_DB_GRANT_RESPONSE,
  MSG_DB_PUBLISH,
  MSG_DB_PUBLISH_ACK,
  MSG_DB_GRANT_INVALIDATE,
  MSG_DB_SNAPSHOT_REQUEST,
  MSG_DB_SNAPSHOT_RESPONSE,
  MSG_DB_CREATE, /* creator -> home: a create homed on another rank names the
                    block the creator gave a name of its lease, for the home
                    to install */
  MSG_DB_DESTROY,
  MSG_DB_CACHE_DESTROY,
  /* Event subsystem rewrite: cross-rank
   * arts_event_destroy → mark_delete on the home rank.  Sequential append,
   * no gaps. */
  MSG_EVENT_DESTROY,
  /* Cross-rank arts_edt_destroy → home-rank destroy (symmetric with
   * MSG_EVENT_DESTROY; OoO-deferred on before-create reorder).  Sequential
   * append, no gaps. */
  MSG_EDT_DESTROY,
  /* VAL·OWNER only: the home points a snapshot request at the current owner.
   * Sequential append, no gaps. */
  MSG_DB_SNAPSHOT_REDIRECT,
  /* VAL and INV, both read sources, where the home revokes: new owner C →
   * home A, "I have installed the transferred DB."  Home reacts by flipping
   * rw_holder to C and, under OWNER, replying with CONFIRM_ACK.  A home whose
   * grants come back unasked names no holder and receives none.  Sequential
   * append, no gaps. */
  MSG_DB_GRANT_CONFIRM,
  /* OWNER-only: home A → new owner C, "the directory now names you; you
   * may run your RW EDT." Acknowledges that home has flipped rw_holder to C (in
   * reaction to C's CONFIRM). Gates C's RW execution so its write becomes
   * observable only after the directory reflects C (no stale-RO window).
   * Sequential append, no gaps. */
  MSG_DB_GRANT_CONFIRM_ACK,

  /* EXCL-protocol coherence messages (REQUEST / GRANT / RELEASE).
   * Only sent/received in ARTS_VALIDITY=EXCL builds; the
   * dispatcher's EXCL cases are #ifdef-guarded.  Sequential append, no gaps. */
  MSG_DB_EXCL_REQUEST,
  MSG_DB_EXCL_GRANT,
  MSG_DB_EXCL_RELEASE,
  /* EXCL·RETAIN-only messages (FORWARD / DELIVER / CONFIRM / RORET).
   * Used only in ARTS_VALIDITY=EXCL + ARTS_RETENTION=RETAIN
   * builds.  Sequential append, no gaps. */
  MSG_DB_EXCL_FORWARD, /* home → current owner: serve RO reader or migrate RW */
  MSG_DB_EXCL_DELIVER, /* owner → target: data + mode (no version field) */
  MSG_DB_EXCL_CONFIRM, /* new owner → home: migration complete */
  MSG_DB_EXCL_RORET,   /* reader → home: a read grant returned, by the home's
                          token (data-less) */

  /* Rendezvous data-plane control message.  Bulk payloads move one-sided
   * (fi_writedata PUT into a receiver-advertised landing buffer); this small
   * message carries the landing leg of a release whose releaser holds none
   * to PUT into.  Sequential append, no gaps. */
  MSG_DB_PUBLISH_CTS, /* home → releaser: the home's stable buffer, in place,
                           as the landing for the dirty publish the releaser
                           announced (PUBLISH with data_size>0, txid==0) or for
                           a landing-less EXCL·PURGE release; the releaser PUTs
                           then sends the final PUBLISH (EXCL_RELEASE)
                           carrying the txid. */

  /* INV-protocol coherence messages.  Only sent/received in
   * ARTS_VALIDITY=INV builds; the dispatcher's INV cases are
   * #ifdef-guarded.  Sequential append, no gaps. */
  MSG_DB_INV_REQUEST, /* requester → home: RO fetch (write acquires use the
                         shared GRANT_REQUEST); under OWNER also a holder →
                         home, bouncing it on the reader's behalf */
  MSG_DB_INV_DELIVER, /* server → requester: RO copy (payload by PUT).  The
                         version it carries arbitrates the two asynchronous
                         install lanes and nothing else — the sharer plane is
                         versionless: only an INVALIDATE retires a copy. */
  MSG_DB_INV_INVALIDATE,     /* the round's rank → sharer, another rank:
                                retire the copy (the guid and the round's
                                token, no data) */
  MSG_DB_INV_INVALIDATE_ACK, /* sharer → the round's rank: round ack (the
                                same two) */
  MSG_DB_INV_REDIRECT, /* home → current grant holder (OWNER read source only):
                          serve this reader from your bytes while a writer
                          count is held, or, for another rank's read, bounce
                          the request back once it reads 0 (the grant shipped;
                          the bytes stay); the holder's own read is answered
                          from its bytes */

  MSG_DB_CREATE_RETURN, /* home -> creator, after the home's install, on the
                         * cells whose creator writes into a home buffer
                         * (ARTS_DB_CREATE_ANSWERS): that buffer as the
                         * acquiring creator's first credit, on the
                         * descriptor its token names; it gates nothing. */
  /* EXCL·RETAIN-only: home -> retainer, "give the RO grant back".  Data-less,
   * naming the block alone.  There is no ack: the completion signal is the
   * ordinary RO_RETURN this provokes, and the home's r==0 edge is the
   * continuation that fires the RO->RW flip. */
  MSG_DB_EXCL_RECALL,

  /* Grant-arm PURGE-only: holder -> home, "the write right is yours again".
   * Sent unasked at the holder's own idle edge, which is why the reverse
   * direction (the home's GRANT_INVALIDATE) carries no traffic under that
   * retention.  Data-less: the write-through publish that preceded the
   * release already put the bytes at the home. */
  MSG_DB_GRANT_RETURN,

  /* FLUSH-arm coherence messages: the fetch that serves an acquire and the
   * write-back round that serves an RW release. */
  MSG_DB_FETCH_REQUEST,  /* FLUSH: requester → home, "PUT your line into my landing" */
  MSG_DB_FETCH_RESPONSE, /* FLUSH: home → requester, pairs with the PUT; carries the line's address */
  MSG_DB_FLUSH_COMMIT,   /* FLUSH: releaser → home, after its PUT into the line */
  MSG_DB_FLUSH_ACK,      /* FLUSH: home → releaser, once the PUT has landed; refills the credit */
  MSG_DB_FLUSH_ANNOUNCE, /* FLUSH: releaser → home, a release with no credit asks for one */
  MSG_DB_FLUSH_CTS,      /* FLUSH: home → releaser, the credit for an announced release */

  /* Every arm: a caching rank → the home, the answer to a CACHE_DESTROY,
   * whether its lookup hit or missed, echoing the home's token. */
  MSG_DB_CACHE_DESTROY_ACK,

  /* A try of a channel for an EDT's slot, routed to the channel's home. */
  MSG_EVENT_TRY_DEPENDENCE,

  /* VAL, INV and EXCL: the answer to a read request, or on VAL, INV and
   * EXCL·RETAIN to a hop of one, that found no block where it was sent (on
   * EXCL also the home's lock word torn down or marked), echoing the
   * request's token; judged at the requester.  FLUSH refuses it. */
  MSG_DB_GONE,

  /* Every arm: the names a rank gives the blocks it creates homed on another
   * rank, beyond its share.  REFILL, creator -> home, asks for a batch;
   * BATCH, home -> creator, answers it with at most ARTS_DB_LEASE_BATCH_MAX
   * names. */
  MSG_DB_NAME_REFILL,
  MSG_DB_NAME_BATCH,

  /* EDT stealing (arts/edt_steal.h): an idle rank asks another for EDTs that
   * are ready there, and is answered with one GIVE or one NONE. */
  MSG_EDT_STEAL_ASK,
  MSG_EDT_STEAL_GIVE, /* the EDTs, and the right to each block they write */
  MSG_EDT_STEAL_NONE,

  /* VAL and INV where the home revokes.  ORDER_BACK, a rank -> home: an order
   * "hand the right on to X" met a rank without the right and comes back.
   * TURN_OVER, holder -> home: the order named the holder's own rank, whose
   * writers it woke; the round ends and nothing moved. */
  MSG_DB_ORDER_BACK,
  MSG_DB_TURN_OVER,

  /* An EDT that moves with what it holds (arts/coherence/move.h).  OFFER,
   * giver -> taker: the blocks that come; TAKE, back: a landing for each, or
   * that the taker has no memory for them.  MOVED, taker -> a written block's
   * home: the block's holder is now this rank; MOVED_ANSWER, back. */
  MSG_EDT_STEAL_OFFER,
  MSG_EDT_STEAL_TAKE,
  MSG_DB_MOVED,
  MSG_DB_MOVED_ANSWER,

  MSG_COUNT, /* sentinel — keep last: the number of message types */
};

// Header
struct ARTS_PACKED arts_msg_header_s {
  unsigned int message_type;
  uint64_t size;
  unsigned int rank;
};

struct ARTS_PACKED arts_msg_guid_only_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t guid;
};

/* Object blob move (MSG_EDT_CREATE / MSG_EVENT_CREATE): the serialized object
 * trails the header inline, and the receiver derives its length from
 * header.size.  Control messages are two-sided at every size — the provider
 * tiers them internally — so there is no landing to name here. */
struct ARTS_PACKED arts_msg_object_blob_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t guid;
};

/* A dependent's registration on the event `source`.  `kind` states what
 * `destination` is, ARTS_GUID_EDT or ARTS_GUID_EVENT: the event's home takes
 * it from here, never from the GUID. */
struct ARTS_PACKED arts_msg_add_dependence_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t source;
  arts_guid_t destination;
  uint32_t slot;
  arts_db_access_mode_t mode;
  arts_guid_kind_t kind;
};

/* A try of the channel `channel` for `edt`'s `slot`: the channel's home answers
 * it with the oldest unmatched satisfy in `mode`, or NULL_GUID in
 * DB_MODE_SCALAR. */
struct ARTS_PACKED arts_msg_event_try_dependence_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t channel;
  arts_guid_t edt;
  uint32_t slot;
  arts_db_access_mode_t mode;
};

/* A satisfy carries a GUID/value reference only — fixed size, no trailing
 * payload, single-shot at the receiver. */
struct ARTS_PACKED arts_msg_edt_satisfy_slot_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t edt;
  arts_guid_t db;
  uint32_t slot;
  arts_db_access_mode_t mode;
};

struct ARTS_PACKED arts_msg_event_satisfy_slot_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t event;
  arts_guid_t db;
  uint32_t slot;
};

/* An idle rank asks for up to `want` EDTs, or more where the bodies are
 * short; where `alone` is not 0, for one and no more. */
struct ARTS_PACKED arts_msg_edt_steal_ask_packet_s {
  struct arts_msg_header_s header;
  uint16_t want;
  uint16_t alone;
  uint32_t pad;
  /* What the move of an EDT to the asker takes, ns, without blocks and with
   * some; 0: unknown, so nothing is given. */
  uint64_t move_ns[2];
};

/* `short_of`: an EDT waits too short a time for the move that the ask said, one
 * without blocks or one with some; 0: none was held against it.  Where a worker
 * of the rank asked is idle the time is 0, so that any move is too long: that
 * too counts as a refusal. */
enum { ARTS_MSG_STEAL_SHORT = 1, ARTS_MSG_STEAL_SHORT_BLOCKS = 2 };
struct ARTS_PACKED arts_msg_edt_steal_none_packet_s {
  struct arts_msg_header_s header;
  uint32_t short_of;
  uint32_t pad;
};

/* One block a moving EDT holds, by the slot that owns its acquisition.  `mode`
 * is the slot's, and with ARTS_MOVE_SHARED `size` is no length but the place in
 * the offer of an earlier read whose bytes these are. */
struct ARTS_PACKED arts_msg_move_block_s {
  arts_guid_t db;
  uint64_t size; /* the block's bytes; 0: the slot has none */
  uint32_t edt;  /* its place among the EDTs that go */
  uint32_t mode; /* arts_db_access_mode_t, and ARTS_MOVE_SHARED */
};
#define ARTS_MOVE_SHARED 0x80000000u

/* Where one block's bytes go; txid 0: none are to come. */
struct ARTS_PACKED arts_msg_move_landing_s {
  uint64_t addr;
  uint64_t key;
  uint64_t txid;
};

/* `blocks` arts_msg_move_block_s follow. */
struct ARTS_PACKED arts_msg_edt_steal_offer_packet_s {
  struct arts_msg_header_s header;
  uint64_t offer; /* the giver's; TAKE returns it */
  uint32_t edts;
  uint32_t blocks;
};

/* `blocks` arts_msg_move_landing_s follow, in the offer's order.  take 0, with
 * no block: the taker refuses the whole offer. */
struct ARTS_PACKED arts_msg_edt_steal_take_packet_s {
  struct arts_msg_header_s header;
  uint64_t offer;
  uint64_t take; /* the taker's; GIVE returns it */
  uint32_t blocks;
  uint32_t pad;
};

/* What the giver hands over of one block, by the slot that owns its
 * acquisition; the cell's trailer follows, trailer_size bytes, a multiple of
 * 8. */
struct ARTS_PACKED arts_msg_move_right_s {
  arts_guid_t db;
  uint64_t length; /* the block's, whatever bytes its slot holds */
  uint64_t version;
  struct arts_msg_move_landing_s home; /* the turn's landing at the home */
  uint32_t edt;  /* its place among the EDTs that follow */
  uint32_t slot; /* the owner slot */
  uint8_t mode;  /* the slot's, DB_MODE_RO or DB_MODE_RW */
  uint8_t flags; /* ARTS_MOVE_OWN, _BYTES, _NEXT */
  uint16_t pad;
  uint32_t number; /* the taker's tenure */
  /* With ARTS_MOVE_NEXT, the rank the right goes on to and its request's. */
  uint32_t next;
  uint32_t pad2;
  uint64_t next_have;
  uint64_t next_token;
  uint64_t next_home_token;
  uint64_t next_landing[4];
  uint64_t trailer_size;
};
enum {
  ARTS_MOVE_OWN = 1,   /* the right stays with the taker after the EDT */
  ARTS_MOVE_BYTES = 2, /* the bytes come by a one-sided write */
  ARTS_MOVE_NEXT = 4
};

/* `blocks` arts_msg_move_right_s follow, each with its trailer, then for each
 * of `edts` EDTs a uint64_t size and that many bytes of its image, a multiple
 * of 8.  After an OFFER the rights are in the offer's order; take 0: there was
 * none, since no byte is to come. */
struct ARTS_PACKED arts_msg_edt_steal_give_packet_s {
  struct arts_msg_header_s header;
  uint64_t take;
  uint32_t edts;
  uint32_t blocks;
};

/* The block of a written slot of a moved EDT is held by the sender. */
struct ARTS_PACKED arts_msg_db_moved_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t in;     /* the sender's record; the answer returns it */
  uint32_t from;   /* the rank that gave it */
  uint32_t number; /* the sender's tenure */
};

struct ARTS_PACKED arts_msg_db_moved_answer_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t in;
  struct arts_msg_move_landing_s credit; /* for the first write-back; txid 0:
                                            none */
};

// Time synchronization packets for RTT-based clock sync
// Worker sends request with its send time T1
struct ARTS_PACKED arts_msg_time_sync_req_packet_s {
  struct arts_msg_header_s header;
  uint64_t worker_send_time; // T1: worker's local time when sending request
};

// Master responds with T1 (echoed), T2 (master's receive time) and the
// instant, on its clock, the run's capture epochs count from
struct ARTS_PACKED arts_msg_time_sync_resp_packet_s {
  struct arts_msg_header_s header;
  uint64_t worker_send_time; // T1: echoed back
  uint64_t master_recv_time; // T2: master's local time when receiving request
  uint64_t capture_base;     // the same value in every response of a run
};

/* ===== coherence wire packets =======================
 * Pad-fields exist to keep the trailing payload (when present) on an
 * 8-byte boundary; senders call arts_transport_send_payload_async_free right
 * after sizeof(packet_struct) bytes, so the payload
 * starts at sizeof() — that offset must be 8-aligned.  Header is packed
 * (16 bytes), so each struct's body fields determine the pad. */

/* Rendezvous landing advertisement — embedded in request-class messages so the
 * payload sender can fi_writedata straight into the advertiser's registered
 * buffer.  `addr` follows the advertiser's negotiated mr_mode (virtual address
 * under FI_MR_VIRT_ADDR, else offset from the registered base); `key` is the
 * MR protection key; `txid` pairs the write completion with the metadata
 * packet (0 = no landing advertised / no payload moves); `cookie` is an opaque
 * advertiser-local handle (its landing-buffer pointer) echoed VERBATIM back in
 * the metadata packet — the same trust model as a `cut` record's address,
 * valid only on the advertiser rank.  It travels in the cells whose
 * requests advertise a fresh buffer (VAL, INV, FLUSH); an EXCL landing is the
 * advertiser's stable buffer, which the answer's token names, and has none. */
struct ARTS_PACKED arts_msg_rdzv_landing_s {
  uint64_t addr;
  uint64_t key;
  uint64_t txid;
#ifndef ARTS_VALIDITY_EXCL
  uint64_t cookie;
#endif
};

/* Answer token (VAL and INV): a request names the requester's descriptor in a
 * `token` field of its own, beside its landing, which the home and every hop
 * store with the request and echo verbatim in every answer to it.  Only the
 * requester dereferences it: the answer acts on that descriptor instead of
 * resolving the GUID again, the open request holding a count that keeps it
 * valid (coherence.h).  The cookie stays the landing alone.  A round the home
 * itself starts for answers it waits on (the transfer of the write right
 * where the home revokes, and on every arm the destroy round its teardown
 * starts) names the home's descriptor the same way, as a `home_token` the
 * round's messages carry to the answer, which only the home dereferences;
 * the INV invalidation round names the descriptor of the rank that runs it
 * (the home's under HOME, the write grant's holder's under OWNER) as its
 * `round_token`. */

struct ARTS_PACKED arts_msg_grant_request_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  /* Requester's landing for the incoming owner→owner transfer payload, sized
   * from the block's name.  txid==0 = no payload moves here: a zero-size
   * block, a one-rank run, or (HOME read source) the home's own request,
   * which asks for the permission alone. */
  struct arts_msg_rdzv_landing_s rdzv;
  /* The version of the copy this requester ALREADY holds, so a server can
   * tell "needs the bytes" from "needs only the permission" without asking
   * anyone.  ARTS_GRANT_VERSION_NONE = holds nothing worth keeping, which is
   * also what an unpublished copy reports: both need the bytes. */
  uint64_t have_version;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the requester's answer token */
#endif
};

/* No copy, or one whose contents were never published. */
#define ARTS_GRANT_VERSION_NONE ((uint64_t)0)

/* GRANT_RESPONSE — the single ownership-transfer wire message, ONE header
 * for both read sources, with a trailer INLINE after it; the buffer payload
 * does NOT ride the wire — it travels one-sided (this packet's sender, the
 * old owner or under PURGE the home, PUTs it into the landing the requester
 * advertised in its GRANT_REQUEST) and this packet pairs with that write
 * completion by rdzv_txid.  The trailer is a
 * serialized cached_version map (trailer_count pairs) on every cell but
 * INV·OWNER: VAL·OWNER serializes its owner-side map, and HOME (which dedups
 * RO via the home's cached_version) and INV·HOME send trailer_count=0.  On
 * INV·OWNER it is the old owner's list of the ranks it served with the old
 * owner itself, trailer_count arts_msg_rank_word_s words.
 *
 *   rdzv_txid != 0 : `data_size` payload bytes were PUT into the requester's
 *                    landing (named by rdzv_cookie, the requester's own
 *                    echoed handle); install on {packet, txid} pairing.
 *   rdzv_txid == 0 : no payload moved (a zero-size block, an ex-owner with no
 *                    bytes yet, or a requester that already holds this
 *                    version or asked for the permission alone).  A nonzero
 *                    rdzv_cookie still echoes the requester's unused landing
 *                    so it can be returned.
 *
 * A rank never sends this to itself: no rank is granted the right it holds. */
struct ARTS_PACKED arts_msg_grant_response_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t version;
  uint32_t trailer_count; /* the trailer's elements that follow the
                             header */
  uint32_t number;        /* the new owner's tenure (types_common.h); 0 where
                             the home serves the grant itself */
  uint64_t data_size;   /* the DB's size (descriptor state, always set);
                           payload presence = rdzv_txid */
  uint64_t rdzv_txid;   /* write-completion pairing id (0 = no PUT) */
  uint64_t rdzv_cookie; /* requester's landing handle, echoed verbatim */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token;      /* the new owner's request's, echoed */
  uint64_t home_token; /* the transfer's, for the CONFIRM; 0 where the home
                          serves the grant itself and asks for none */
#endif
  /* followed by the trailer's trailer_count elements, and nothing after
   * them. */
};

/* PUBLISH — the dirty payload does NOT ride the wire; it travels one-sided
 * into the home's stable buffer.  Two-phase from one packet layout:
 *   data_size > 0, rdzv_txid == 0 : announce ("I hold data_size dirty bytes")
 *       — home advertises its stable buffer as the landing and replies
 *       PUBLISH_CTS; nothing is published yet.
 *   data_size > 0, rdzv_txid != 0 : commit — the releaser PUT the bytes into
 *       that landing, or into the one a credit named (an earlier ACK's or
 *       the block's CREATE_RETURN); home pairs {packet, write completion},
 *       stamps the version, and ACKs.
 *   data_size == 0                : data-less publish (a zero-size block, or an
 *       INV release that only asks for its invalidation round) — nothing
 *       lands; home ACKs once it has processed it.
 * cut: on an announce, the address of the releaser's cut record (its CTS
 * counter and landing), valid only at the releaser rank, which home echoes
 * verbatim in PUBLISH_CTS so the answer reaches the record by pointer
 * identity (no seq tracking).  0 on a commit and a data-less publish: their
 * ACK completes the releaser's publish flight, named by the flight's
 * token. */
struct ARTS_PACKED arts_msg_publish_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t version;
  uint64_t cut;
  uint64_t data_size;
  uint64_t rdzv_txid;
  uint64_t rdzv_cookie;
  uint64_t flags; /* ARTS_PUBLISH_FLAG_* */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the releaser's answer token */
#endif
};

/* The releaser is handing the write right back with these bytes.  It rides a
 * PAYLOAD COMMIT leg only, never an announce: the home may act on it no
 * earlier than the moment the bytes it accompanies have landed, and an
 * announce is answered before any of them have. */
#define ARTS_PUBLISH_FLAG_GRANT_RETURN 0x1ULL

/* PUBLISH_CTS — home → releaser: the home landing for an announced dirty
 * publish ({VAL,INV}·HOME) or a landing-less EXCL·PURGE release in rank
 * memory, echoing what the announce carried.  {VAL,INV}·HOME: cut, the
 * releaser's cut record, into which the releaser-side handler writes the
 * landing before it takes the CTS's unit.  EXCL·PURGE: token, the releaser's
 * descriptor, on which the releaser-side handler runs the continuation the
 * release registered. */
struct ARTS_PACKED arts_msg_publish_cts_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  struct arts_msg_rdzv_landing_s landing;
#ifdef ARTS_VALIDITY_EXCL
  uint64_t token;
#else
  uint64_t cut;
#endif
};

struct ARTS_PACKED arts_msg_publish_ack_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t cut;     /* a standalone grant return's cut record, forwarded
                     * verbatim; 0 for a publish flight (a hand-back riding its
                     * commit included), whose ACK is named by `token` */
  uint64_t version; /* highest version this ACK covers (a publish flight) */
  /* Next publish credit: the DB's stable home buffer + a receiver-minted
   * txid.  The ACK of a HOME payload flight refills it while the home's block
   * lives; a rank's first credit comes from the block's CREATE_RETURN or
   * from the ACK that closes its first, credit-less publish.  Zero on a
   * standalone grant return's ACK and under OWNER. */
  uint64_t credit_addr;
  uint64_t credit_rkey;
  uint64_t credit_txid;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the flight's, echoed (unused when cut != 0) */
#endif
};

/* GRANT_INVALIDATE: both read sources name the new owner, its landing, the
 * version it holds and its answer token, so the current holder ships the
 * owner→owner GRANT_RESPONSE without a round trip to the home; and the home's
 * token, which the GRANT_RESPONSE carries on to the new owner's CONFIRM. */
struct ARTS_PACKED arts_msg_grant_invalidate_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t new_owner_rank;
  uint32_t number; /* the holder's tenure the home named when it sent this */
  /* The NEW owner's landing (from its queued GRANT_REQUEST), forwarded so
   * the current holder can PUT the transfer payload without a home
   * round-trip.  txid==0 = no payload moves to the new owner (a data-less
   * transfer): a zero-size block, a one-rank run, or (HOME read source) the
   * home's own request, which asks for the permission alone. */
  struct arts_msg_rdzv_landing_s new_owner_rdzv;
  /* The version the new owner reported holding in its GRANT_REQUEST
   * (ARTS_GRANT_VERSION_NONE when it holds none): under the OWNER read
   * source the holder ships the permission alone when its buffer is at that
   * version; under HOME the copies are stamped on the home's axis and the
   * holder does not compare it. */
  uint64_t new_owner_have;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t new_owner_token; /* the new owner's request's */
  uint64_t home_token;      /* the transfer's */
#endif
};

/* GRANT_RETURN: holder → home. Body = db_guid(8) + cut(8); the returner is
 * the header's rank.  No bytes ride it: the right is handed back whole, and a
 * writer's bytes went home with its release's publish (a writer that holds no
 * buffer wrote none). */
struct ARTS_PACKED arts_msg_grant_return_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  /* The returner's cut record, whose unit the home's answer takes once the
   * home has applied the hand-back; 0 = nobody waits. */
  uint64_t cut;
};

/* GRANT_CONFIRM_ACK: home → new owner C. No version: C already holds its
 * installed version. OWNER-only by use (HOME never sends it); the struct is
 * unconditional. */
struct ARTS_PACKED arts_msg_grant_confirm_ack_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* C's request's, from its CONFIRM: the ack answers it */
#endif
  /* The next transfer's target, when the CONFIRM found a request queued: the
   * new owner's handler carries the INVALIDATE's order out itself, and that
   * transfer sends no GRANT_INVALIDATE.  ARTS_NO_PENDING_OWNER ⇒ plain ack; the
   * next transfer's GRANT_INVALIDATE may then be handled before this ack or
   * after it.  Mirrors GRANT_INVALIDATE's new_owner_rank field. */
  uint32_t new_owner_rank;
  uint32_t number; /* C's tenure, the piggybacked order's; 0 on a plain ack */
  /* Piggybacked next-owner landing (mirrors GRANT_INVALIDATE's field). */
  struct arts_msg_rdzv_landing_s new_owner_rdzv;
  /* Piggybacked next owner's reported version (mirrors GRANT_INVALIDATE). */
  uint64_t new_owner_have;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t new_owner_token; /* piggybacked next owner's request's */
  uint64_t home_token;      /* the piggybacked transfer's; 0 on a plain ack */
#endif
};

/* SNAPSHOT_REQUEST — VAL: a rank's read request.  The window's cohort is the
 * requester's own chain, so the request names no EDT. */
struct ARTS_PACKED arts_msg_snapshot_request_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  /* Requester's landing for the snapshot payload, sized from the block's
   * name.  txid==0 = no payload moves here: a zero-size block. */
  struct arts_msg_rdzv_landing_s rdzv;
#ifdef ARTS_VALIDITY_VAL
  uint64_t token; /* the requester's answer token */
#endif
};

/* SNAPSHOT_RESPONSE — the snapshot payload does NOT ride the wire; it is PUT
 * into the landing the requester advertised.  It names no EDT: the request is
 * the rank's, and its answer serves the readers the requester's request word
 * parked for the one read request it has out.
 * data_present values:
 *   0 = no payload moved (requester's version is current, or nothing
 *       published yet).  A nonzero rdzv_cookie echoes the unused landing so
 *       the requester returns it.
 *   1 = `db_size` payload bytes were PUT into the requester's landing
 *       (rdzv_cookie); install on {packet, txid} pairing.
 * Any other value is refused. */
struct ARTS_PACKED arts_msg_snapshot_response_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t version;
  uint32_t data_present;
  uint32_t pad;         /* keeps the fields below 8-aligned; written 0 */
  uint64_t db_size;     /* payload/allocation byte count (see data_present) */
  uint64_t rdzv_txid;   /* write-completion pairing id (0 = no PUT) */
  uint64_t rdzv_cookie; /* requester's landing handle, echoed verbatim */
#ifdef ARTS_VALIDITY_VAL
  uint64_t token; /* the request's, echoed */
#endif
};

/* DB_CREATE — creator -> home, fire-and-forget, no trailing payload: 48
 * bytes, or 56 under ARTS_USE_CXL.  Only ARTS_DB is homed on another rank, so
 * the create names no storage kind.  db_guid is the name the creator took
 * from its lease of the home's names, a start of the class of db_size homed
 * at the receiver; source says where the lease had it (0 the creator's share,
 * 1 a batch).  token is the creator's descriptor, owed the credit answer
 * (MSG_DB_CREATE_RETURN), 0 when none is owed.  The block's slot is named by
 * its address alone.  The one conditional member makes the layout
 * build-conditional: every rank in a run must be built alike. */
struct ARTS_PACKED arts_msg_db_create_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t db_size;
  uint64_t token;
#ifdef ARTS_USE_CXL
  uint64_t cxl_addr; /* the block's slot, 0 for a zero-size block */
#endif
  uint16_t flags; /* ARTS_DB_PROP_NONE or ARTS_DB_PROP_NO_ACQUIRE */
  uint8_t source;
  uint8_t pad[5]; /* keeps the packet 8-aligned; written 0 */
};

/* NAME_REFILL — creator -> home: want names of size class cls for the
 * sender's lease; waiting is 1 when a create of the sender waits on the
 * answer, and waiting_edt then the EDT of the oldest such create, NULL_GUID
 * while none is known.  32 bytes. */
struct ARTS_PACKED arts_msg_name_refill_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t waiting_edt;
  uint16_t cls;
  uint16_t want; /* 1 to ARTS_DB_LEASE_BATCH_MAX */
  uint16_t waiting;
  uint16_t pad; /* written 0 */
};

/* NAME_BATCH — home -> creator: the answer to one NAME_REFILL, count slots of
 * class cls trailing the packet (header.size = 24 + 8 count), count 0 only
 * for a request with waiting 0. */
struct ARTS_PACKED arts_msg_name_batch_packet_s {
  struct arts_msg_header_s header;
  uint16_t cls;
  uint16_t count;
  uint32_t pad; /* written 0 */
  /* count uint64_t slot numbers follow */
};

struct ARTS_PACKED arts_msg_destroy_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
};

/* The home's destroy round: its notice to a caching rank, and that rank's
 * answer, which echoes both fields and, under EXCL·RETAIN, counts the read
 * grants the notice cancelled there (0 or 1).  The header names the sender:
 * the home the answer goes to, and the rank that answers.  The one
 * conditional member makes the answer's layout follow the cell: every rank
 * in a run must be built alike. */
struct ARTS_PACKED arts_msg_cache_destroy_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t home_token; /* the round's */
};

struct ARTS_PACKED arts_msg_cache_destroy_ack_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t home_token; /* the round's, echoed */
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  uint32_t cancelled;
  uint32_t pad; /* keeps the packet 8-aligned; written 0 */
#endif
};

/* ===== Wire packets some arms only send ======================================
 * Each one's comment names the arms that send it; a rank whose arm neither
 * sends nor handles one fatals on receipt (see dispatcher.c). */

/* GONE — VAL, INV, EXCL: control-only, built from the read request or hop
 * that found no block: the block's name, the request's token, on whose
 * descriptor the requester acts, and, off EXCL (whose landing is the
 * requester's stable buffer), the cookie of the landing the request
 * advertised, which the requester ends.  The one conditional member makes
 * the layout follow the cell: every rank in a run must be built alike. */
struct ARTS_PACKED arts_msg_gone_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t token; /* the request's, echoed */
#ifndef ARTS_VALIDITY_EXCL
  uint64_t cookie; /* the request's landing, echoed (0: none) */
#endif
};

/* SNAPSHOT_REDIRECT — VAL·OWNER: home forwards a SNAPSHOT_REQUEST to the
 * current owner.  The owner will send data directly to requester_rank using
 * SNAPSHOT_RESPONSE, PUTting the payload into the forwarded requester
 * landing. */
struct ARTS_PACKED arts_msg_snapshot_redirect_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t requester_rank;
  uint32_t pad; /* keeps the fields below 8-aligned; written 0 */
  /* Requester's landing, forwarded verbatim from its SNAPSHOT_REQUEST. */
  struct arts_msg_rdzv_landing_s rdzv;
#ifdef ARTS_VALIDITY_VAL
  uint64_t token; /* the requester's, forwarded for the answer */
#endif
};

/* One entry of GRANT_RESPONSE's dedup-map trailer: trailer_count of them
 * follow the GRANT_RESPONSE header.  Only VAL·OWNER sends any; every other
 * grant-bearing arm but INV·OWNER sends trailer_count = 0.  Nothing trails
 * the map: the payload travels one-sided. */
struct ARTS_PACKED arts_msg_rank_version_pair_s {
  uint32_t rank;
  uint32_t pad;
  uint64_t version;
};

#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* One word of INV·OWNER's GRANT_RESPONSE trailer: word i holds ranks 64·i to
 * 64·i + 63, rank r at bit r % 64.  trailer_count words, one per word of a
 * rank list, follow the header, and nothing trails them. */
struct ARTS_PACKED arts_msg_rank_word_s {
  uint64_t bits;
};
#endif

/* GRANT_CONFIRM — VAL and INV, both read sources, where the home revokes:
 * new owner C confirms installation of the transferred DB to home A.  It
 * answers the home's transfer, on the home descriptor `home_token` names.  The
 * home takes the new owner from pending_install_owner; C's answer token rides
 * for the home's CONFIRM_ACK under OWNER, which answers C's request. */
struct ARTS_PACKED arts_msg_grant_confirm_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token;
  uint64_t home_token; /* the transfer's, echoed from its GRANT_RESPONSE */
  uint32_t number;     /* C's tenure, from the same message */
  uint32_t pad;        /* written 0 */
#endif
};

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* ORDER_BACK — a GRANT_INVALIDATE's order, or a CONFIRM_ACK's, that met a rank
 * without the write right, whole, with the number it was sent under; to the
 * home descriptor home_token names. */
struct ARTS_PACKED arts_msg_order_back_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t new_owner;
  uint32_t number;
  struct arts_msg_rdzv_landing_s rdzv;
  uint64_t have;
  uint64_t token; /* the new owner's request's */
  uint64_t home_token;
};

/* TURN_OVER — the round whose order named its own holder is over: nothing
 * moved, and the home goes on to its next request. */
struct ARTS_PACKED arts_msg_turn_over_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t home_token;
};
#endif

/* The cells whose acquiring creator on another rank writes into a buffer the
 * block's home owns (VAL and INV under HOME, FLUSH, and EXCL·PURGE in rank
 * memory): there the home answers such a create of a block with bytes with
 * that buffer as the creator's first credit. */
#if (!defined(ARTS_VALIDITY_EXCL) && defined(ARTS_READ_SOURCE_HOME)) ||        \
    defined(ARTS_VALIDITY_FLUSH) ||                                            \
    (defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE) &&           \
     !defined(ARTS_USE_CXL))
#define ARTS_DB_CREATE_ANSWERS 1
#else
#define ARTS_DB_CREATE_ANSWERS 0
#endif

/* CREATE_RETURN — home -> creator, the credit answer to one DB_CREATE whose
 * token is not 0, sent only where ARTS_DB_CREATE_ANSWERS holds: the token
 * echoed, the block's name, and the credit triple, which mirrors the
 * publish-ACK refill fields (txid 0 when the home buffer lies in no
 * registered slab).  The conditional members make the layout follow the
 * cell: every rank in a run must be built alike. */
struct ARTS_PACKED arts_msg_db_create_return_packet_s {
  struct arts_msg_header_s header;
  uint64_t token;
  arts_guid_t db_guid;
#if ARTS_DB_CREATE_ANSWERS
  uint64_t credit_addr;
  uint64_t credit_rkey;
  uint64_t credit_txid;
#endif
};

#ifdef ARTS_VALIDITY_EXCL
/* Answer tokens (EXCL), as on VAL and INV: a request names the requester's
 * descriptor in `token`, which the home stores with the request (and under
 * RETAIN a FORWARD carries to the owner that serves it) and every answer
 * echoes: EXCL_GRANT, EXCL_DELIVER and GONE.  Under RETAIN the home's own
 * descriptor rides as `home_token` too.  A migration carries it on FORWARD,
 * DELIVER and EXCL_CONFIRM: the home counts the write request in w until
 * that CONFIRM.  A read serve carries it on FORWARD and DELIVER, the reader
 * keeps it with its read grant, and EXCL_RORET, the grant's return, echoes
 * it: the home counts the grant in r until that return, or until the
 * destroy notice's answer reports it cancelled.  The home stays installed
 * while either count is above zero: its destroy marks the word, keeping
 * both, and the counting step that takes them to zero retires it. */
struct ARTS_PACKED arts_msg_excl_request_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t mode; /* arts_db_access_mode_t: DB_MODE_RO or DB_MODE_RW */
  uint32_t pad;  /* keeps the landing below 8-aligned; written 0 */
  /* requester rank = header.rank; no edt_guid/slot (rank-granular). */
  /* Requester's landing for the grant/deliver payload, its stable buffer
   * sized from the block's name.  txid==0 = no payload moves here: a
   * zero-size block, a one-rank run, or any request of the CXL store, whose
   * payload moves through the store (the home's own request runs inline and
   * advertises none either). */
  struct arts_msg_rdzv_landing_s rdzv;
  uint64_t token; /* the requester's answer token */
};

struct ARTS_PACKED arts_msg_excl_grant_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t mode;
  uint32_t pad; /* keeps the fields below 8-aligned; written 0 */
  /* Grant payload travels by PUT into the requester's landing, its stable
   * buffer: rdzv_txid != 0 pairs this packet with the write completion.
   * data_size is the DB's size (descriptor state, ALWAYS set — a first
   * touch sized its landing from the name's bound and learns the exact size
   * from whichever reply completes it); payload presence is signaled by
   * rdzv_txid, never by data_size, and no bytes trail the packet.  txid == 0
   * = data-less grant: a zero-size block's, the home's grant to its own
   * request, which runs inline on the bytes in place, and every grant of the
   * CXL store, whose bytes the grantee reads from the store. */
  uint64_t data_size;
  uint64_t rdzv_txid;
  /* Home's landing for THIS grant's eventual RW release publish (grants and
   * releases pair 1:1): the releaser PUTs its dirty bytes here and echoes
   * its txid in EXCL_RELEASE.  txid==0 for RO grants, a zero-size block's,
   * the home's grant to its own request, and every grant of the CXL store,
   * where the address field names the block's slot. */
  struct arts_msg_rdzv_landing_s pub;
  uint64_t token; /* the request's, echoed */
};

struct ARTS_PACKED arts_msg_excl_release_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t mode;
  uint32_t pad; /* keeps the fields below 8-aligned; written 0 */
  uint64_t token; /* RW announce only: the releaser's descriptor, echoed in
                   * the PUBLISH_CTS; nothing acknowledges a release */
  /* RW dirty payload travels by PUT into the grant's `pub` landing, the
   * home's stable buffer; these echo that landing's txid and count the landed
   * bytes.  txid==0 = data-less release (RO, or a zero-size block). */
  uint64_t data_size;
  uint64_t rdzv_txid;
};


/* ===== EXCL·RETAIN-only wire packets ========================================
 * Sent only between ranks compiled with EXCL·RETAIN.  Members unconditional;
 * structs inside the ARTS_VALIDITY_EXCL guard so they share the EXCL types. */
#ifdef ARTS_RETENTION_RETAIN
/* EXCL_FORWARD: home → current owner.  mode=DB_MODE_RW → migrate ownership to
 * target; mode=DB_MODE_RO → serve one RO reader at target.  Forwards the
 * target's landing (from its EXCL_REQUEST) so the owner can PUT directly. */
struct ARTS_PACKED arts_msg_excl_forward_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t mode;   /* DB_MODE_RW = migrate, DB_MODE_RO = serve reader */
  uint32_t target; /* migrate: new-owner rank; serve: reader rank */
  /* Relinquish policy for the grant this FORWARD serves: nonzero = the grant is
   * issued pre-marked to return voluntarily at its count zero edge.  A dedicated
   * field rather than spare bits in `mode`: the mode test is an equality compare
   * today, so a stuffed bit would land in the serve arm by accident rather than
   * by contract, and `target` is copied unmasked into the serve node's rank. */
  uint32_t tag;
  uint32_t pad; /* keeps the fields below 8-aligned; written 0 */
  struct arts_msg_rdzv_landing_s rdzv; /* target's landing, forwarded */
  uint64_t token;      /* the target's request's, for the DELIVER */
  uint64_t home_token; /* the home's, for the DELIVER */
};

/* EXCL_DELIVER: owner → target.  The DB data travels by PUT into the target's
 * landing, its stable buffer; this packet pairs with the write completion by
 * rdzv_txid (data_size counts the landed bytes; txid==0 = data-less deliver).
 * NO version field — EXCL uses versionless buffer-install (exclusive-lock
 * serialization guarantees no stale write can race). */
struct ARTS_PACKED arts_msg_excl_deliver_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t mode; /* DB_MODE_RW = new owner, DB_MODE_RO = reader copy */
  uint32_t tag;  /* RO: relinquish policy carried through from the FORWARD */
  uint64_t data_size;
  uint64_t rdzv_txid;
  uint64_t token;      /* the target's request's, echoed */
  uint64_t home_token; /* the home's: RW for the CONFIRM, RO for the RORET */
};

/* EXCL_CONFIRM: new owner → home, the migration is complete.  An answer to
 * the round the home started, named by the home's token. */
struct ARTS_PACKED arts_msg_excl_confirm_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t home_token;
};

/* EXCL_RORET: reader → home, a read grant returned, data-less.  It names the
 * home by the token the grant's serve carried, and the home acts on that
 * descriptor, which the grant's unit in r keeps. */
struct ARTS_PACKED arts_msg_excl_roret_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t home_token;
};

/* EXCL_RECALL: home → retainer, data-less, naming the block, which the
 * retainer resolves by GUID. */
struct ARTS_PACKED arts_msg_excl_recall_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
};
#endif /* ARTS_RETENTION_RETAIN */
#endif /* ARTS_VALIDITY_EXCL */

/* ===== FLUSH wire packets ===================================================
 * Sent only between ranks compiled with ARTS_VALIDITY=FLUSH.
 * Members unconditional; structs guarded so they share the FLUSH types. */
#ifdef ARTS_VALIDITY_FLUSH
/* edt_cookie is the parked EDT's address on the requester rank, which the
 * home echoes uninterpreted, as it echoes the landing; under
 * ARTS_DEBUG_WAKE_GUID edt_guid, the EDT's GUID, rides beside it for the
 * requester's waiter check.  Every rank of a run is one build, so both ends
 * agree on which layout is on the wire. */
struct ARTS_PACKED arts_msg_fetch_request_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t edt_cookie; /* parked EDT to resume on the requester rank */
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
  uint8_t pad[4];
  /* The private copy's landing, sized from the block's name.  txid == 0 =
   * no payload moves here: a zero-size block. */
  struct arts_msg_rdzv_landing_s rdzv;
};
struct ARTS_PACKED arts_msg_fetch_response_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t edt_cookie;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
  uint32_t kind; /* 0 = zero-size block (NULL payload), 1 = payload PUT */
  uint64_t db_size;
  uint64_t rdzv_txid;   /* kind 1: pairs with the write completion */
  uint64_t rdzv_cookie; /* the requester's landing handle, echoed */
  uint64_t line_addr;   /* the home line's wire address (0 = none yet) */
  uint64_t line_rkey;
  uint64_t flush_txid;  /* a credit for the requester's next flush (0 = none) */
};
static_assert(sizeof(uint64_t) >= sizeof(void *),
              "the fetch round's cookie holds the requester's EDT address");
#ifdef ARTS_DEBUG_WAKE_GUID
static_assert(sizeof(struct arts_msg_fetch_request_packet_s) == 80,
              "fetch_request carries the waiter GUID");
static_assert(sizeof(struct arts_msg_fetch_response_packet_s) == 96,
              "fetch_response carries the waiter GUID");
#else
static_assert(sizeof(struct arts_msg_fetch_request_packet_s) == 72,
              "fetch_request sizeof drifted");
static_assert(sizeof(struct arts_msg_fetch_response_packet_s) == 88,
              "fetch_response sizeof drifted");
#endif
struct ARTS_PACKED arts_msg_flush_commit_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t txid; /* the credit the PUT carried as its immediate */
  uint64_t cut;  /* the releaser's cut record, echoed by the ACK */
};
struct ARTS_PACKED arts_msg_flush_ack_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t cut;
  uint64_t next_txid; /* the refilled credit; 0 (a home not live, or a line
                         it cannot name) leaves none: the releaser's next
                         write-back announces, which ends the run */
};
struct ARTS_PACKED arts_msg_flush_announce_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t cut;
};
struct ARTS_PACKED arts_msg_flush_cts_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t cut;
  uint64_t line_addr;
  uint64_t line_rkey;
  uint64_t txid; /* never 0: a home that cannot name its line ends the run
                    instead of answering */
};
#endif /* ARTS_VALIDITY_FLUSH */

/* ===== INV wire packets ======================================================
 * Sent only between ranks compiled with ARTS_VALIDITY=INV.
 * Members unconditional; structs guarded so they can share host-side types. */
#ifdef ARTS_VALIDITY_INV
/* A read request names its subject explicitly rather than relying on the
 * header's sender: under the OWNER read source a holder that shipped the
 * write grant re-sends the request on the reader's behalf, so the two differ.
 * Such a bounce echoes, in bits 15..1 of its flags, the holder number of the
 * redirect it answers (inv/types.h, the holder word). */
#define ARTS_INV_REQ_BOUNCE 0x1u
#define ARTS_INV_REQ_NUMBER_SHIFT 1u
#define ARTS_INV_REQ_NUMBER(flags)                                             \
  ((unsigned int)(((unsigned int)(flags) >> ARTS_INV_REQ_NUMBER_SHIFT) &       \
                  0x7FFFu))
struct ARTS_PACKED arts_msg_inv_request_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint16_t mode;  /* arts_db_access_mode_t — RO; writes use GRANT_REQUEST */
  uint16_t flags; /* ARTS_INV_REQ_BOUNCE: a holder's re-send for the reader,
                     with the echoed number above it */
  uint32_t requester;
  /* Requester's landing for the deliver payload, sized from the block's
   * name.  txid==0 = no payload moves here: a zero-size block or a one-rank
   * run. */
  struct arts_msg_rdzv_landing_s rdzv;
  uint64_t token; /* the subject's answer token, a bounce's included */
};

/* The version is the install-lane arbitration stamp ONLY (two asynchronous
 * installs can target one buffer slot); nothing compares it to judge validity. */
struct ARTS_PACKED arts_msg_inv_deliver_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t version;
  uint64_t data_size;
  uint64_t rdzv_txid;
  uint64_t rdzv_cookie;
  uint64_t token; /* the request's, echoed */
};

/* The round's INVALIDATE and its ACK: the ACK answers the round, on the
 * descriptor `round_token` names, that of the rank that runs the round (the
 * home's under HOME, the write grant's holder's under OWNER). */
struct ARTS_PACKED arts_msg_inv_invalidate_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t round_token; /* the round's */
};

struct ARTS_PACKED arts_msg_inv_invalidate_ack_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint64_t round_token; /* the round's, echoed */
};

/* OWNER read source only: the home forwards a read it cannot answer. */
struct ARTS_PACKED arts_msg_inv_redirect_packet_s {
  struct arts_msg_header_s header;
  arts_guid_t db_guid;
  uint32_t requester;
  uint32_t number; /* the holder word's number, which a bounce echoes */
  struct arts_msg_rdzv_landing_s rdzv;
  uint64_t token; /* the requester's, forwarded for the answer */
};
#endif /* ARTS_VALIDITY_INV */


#include "arts/system/threads.h"

static inline void arts_fill_packet_header(struct arts_msg_header_s *header,
                                           uint64_t size,
                                           unsigned int message_type) {
  header->size = size;
  header->message_type = message_type;
  header->rank = arts_global_rank_id;
}

#ifdef __cplusplus
}
#endif

#endif
