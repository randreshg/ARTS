/* SPDX-License-Identifier: Apache-2.0
 *
 * Coherence protocol wire-message handlers: the per-message bodies the wire
 * dispatcher and the self-send shortcuts call.
 *
 * Handlers run concurrently on every progress thread, and a self-send's
 * handler runs inline on the sending thread, a worker included, so no thread
 * is any field's sole writer by role.  A field a handler shares with a worker
 * or with another handler is accessed atomically, or written plainly before
 * a release read-modify-write on a count or state word that its reader
 * acquires first.
 *
 * Resolution — the messages that name a block, and the answers:
 *   A message that names a block by its GUID (a request, a release leg, a
 *     destroy, a hop, a home's invalidate or redirect — e.g. GRANT_REQUEST /
 *     PUBLISH / DESTROY / GRANT_INVALIDATE / SNAPSHOT_REDIRECT /
 *     FLUSH_COMMIT) is resolved once by the wire dispatcher
 *     (arts_db_resolve, db.h), which calls the pure (item, args) body on the
 *     descriptor, held across the call.  At the block's home a message can
 *     precede the block (a create homed elsewhere does not wait for its
 *     home): a miss there enters the out-of-order engine, which runs the
 *     body on the block the create installs, answers a read GONE in a
 *     destroyed home's window and parks anything else.  Every other rank
 *     installed its descriptor before the request that made the home name
 *     it, so a block found gone there is a message the program sent for a
 *     block it had destroyed, outside the destroy contract: arts_db_miss
 *     ends the run with an error naming the block and the message, in every
 *     build.  Three keep a miss of their own there:
 *     CACHE_DESTROY answers it (the home's round owes a unit for every
 *     notice), EXCL·RETAIN's RECALL, which a stale retainer bit may send
 *     after the notice, drops it, and a read request of VAL, INV or EXCL,
 *     or on VAL, INV and EXCL·RETAIN a hop of one (SNAPSHOT_REQUEST,
 *     SNAPSHOT_REDIRECT, INV_REQUEST and its bounce, INV_REDIRECT,
 *     EXCL_REQUEST in a read mode, EXCL·RETAIN's read EXCL_FORWARD), answers
 *     it GONE, which the requester judges.
 *   An (item, args) body is handed its block already resolved and held and
 *   does not look it up to operate on it.  A message handed over as the
 *   whole packet (the EXCL·RETAIN FORWARD and RECALL) has a wire entry that
 *   resolves its block once and a body on the object (a FORWARD that serves
 *   this rank its own read request is an answer, below).
 *   A self-send acts on the descriptor its caller holds and never resolves
 *   the name (coherence.h, "Self-sends"): arts_db_on_self runs the body under
 *   a count of its own, and a body that drops no count its caller runs under
 *   borrows the caller's once arts_db_self_live found it live; a descriptor
 *   no longer live ends the run as a wire miss does, but for a read request
 *   this rank sends itself (arts_db_read_on_self) and VAL·OWNER's redirect of
 *   one to the home's own rank, a hop, which are answered GONE as on the
 *   wire.
 *   Answers (VAL, INV: SNAPSHOT_RESPONSE, GRANT_RESPONSE,
 *     GRANT_CONFIRM_ACK, PUBLISH_ACK, INV_DELIVER, GONE; EXCL: EXCL_GRANT,
 *     EXCL_DELIVER and GONE): no lookup.  The entry takes the requester's
 *     descriptor from the token the answer echoes, under the count its open
 *     request holds.  An answer to a VAL or INV read request
 *     (SNAPSHOT_RESPONSE, INV_DELIVER, GONE), and on EXCL GONE and
 *     EXCL·RETAIN's forward of the owner's own read request, reads no tag: it
 *     decides whether the descriptor was retired from the destroy's owed
 *     answer in the pre-image of its own closing CAS, after it installed or
 *     ended the request's landing (GONE, which moved no bytes, ends it
 *     through the cookie it echoes; an EXCL landing is the stable buffer,
 *     which nothing ends); on owed it closes the request, serves nothing,
 *     sends the destroy's answer and drops that count.  An EXCL read grant
 *     commits whatever the tag shows: its closing CAS decides (EXCL·PURGE's
 *     finds owed fatal, the destroy's notice following the home's zero
 *     counts, which wait for the grant's return; EXCL·RETAIN's, on owed,
 *     admits nothing, returns the grant and sends the destroy's answer).  Any
 *     other answer runs the body on the descriptor unless its tag shows it
 *     retired, when it commits nothing, ends the landing and drops that count
 *     (coherence.h; on EXCL, whose landing is the descriptor's own stable
 *     buffer, once any bytes in flight have landed).  The answers to a round
 *     a rank started (INV_INVALIDATE_ACK, which reaches the home under HOME
 *     and the write grant's holder under OWNER, GRANT_CONFIRM, and
 *     EXCL_CONFIRM, which ends a migration) take that rank's descriptor from
 *     the token the round's messages carried (INV_INVALIDATE_ACK's round
 *     token, the others' home token) the same way, under the round's count
 *     (on EXCL the CONFIRM's own unit in w, which keeps the home installed),
 *     and on a retired one take only the round's counting step.
 *     EXCL·RETAIN's RORET, a read grant's return, takes the home's descriptor
 *     from the home token the grant's serve carried, under that grant's unit
 *     in r, which keeps the home installed: the destroy marks the word and
 *     keeps its counts, and the step that takes the marked word to zero
 *     counts retires the home.  On a live word it takes the live row; on the
 *     marked word its counting step alone.  CACHE_DESTROY_ACK answers the
 *     destroy round the home starts on every arm, FLUSH's included (its one
 *     begin comes before the home's retire, on every arm): it takes
 *     the home's descriptor from the home token under the unit it consumes
 *     and takes that counting step; under EXCL·RETAIN an answer that reports
 *     a read grant its notice cancelled first takes that grant's step on r.
 *     On every arm but FLUSH the answer a notice deferred is sent by the
 *     closer of the read request it waited for (EXCL·PURGE's: GONE), and
 *     under the OWNER read source (VAL, INV and EXCL·RETAIN) the home rank's
 *     own read request's closer takes that step itself, on the home's
 *     descriptor, for the unit the destroy frame charged for it.  The wire
 *     and a self-send call the same entry, except that an INV self-serve, its
 *     landing already settled, runs the INV_DELIVER body (inv_deliver_on); an
 *     EXCL_CONFIRM self-send calls excl_confirm_answer, the body its wire
 *     entry unpacks the packet into, and a RORET to its own home runs the
 *     return's body on the descriptor its caller holds, the home's, whatever
 *     its state.  Under EXCL·RETAIN the FORWARD that serves the owner its own
 *     read request is such an answer, on the requester's token: its wire
 *     entry and the home's self-send call one answer body.
 *     Under EXCL·PURGE in rank memory the PUBLISH_CTS that answers a
 *     landing-less release's announce takes the releaser's descriptor from
 *     the token it echoes the same way, under the count the release took when
 *     it registered its continuation there, and runs that continuation: the
 *     home tears the block down only after the commit the continuation sends,
 *     so no notice has retired the descriptor when the CTS arrives.
 *     FLUSH's own answers resolve nothing either: a fetch
 *     response reaches the block through the parked EDT it names, and an ACK or
 *     a CTS takes a unit of the write-back's cut record, whose held pin keeps
 *     the descriptor.  A create's credit answer (CREATE_RETURN) takes the
 *     creator's descriptor from its token, under the count the creator took
 *     for it. */

#ifndef ARTS_COHERENCE_HANDLERS_H
#define ARTS_COHERENCE_HANDLERS_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts/transport/protocol.h"

/* Forward declaration for OWNER handler parameters. */
struct arts_db_cache_s;

/* ===== Body args =======================================================
 * Each body's args are stack-built by the wire dispatcher (or a self-send)
 * from the decoded packet and passed by pointer to the body, which copies
 * what it keeps.  A by-name body's args name its block; an answer's carry the
 * token and GUID its entry acts on. */

/* arts_handler_db_acquire: the one dependence slot of `edt` an arm acquires.
 * edt is the acquiring EDT, which cannot run before the slot's account. */
struct arts_db_acquire_args_s {
  struct arts_edt_s *edt;
  arts_guid_t db_guid;
  uint32_t slot;
};

/* The home FIFO records only the requester rank (VAL orders ownership
 * rank-by-rank). */
struct arts_db_grant_request_args_s {
  unsigned int requester;
  arts_guid_t db_guid;
  struct arts_rdzv_landing_s rdzv; /* requester's transfer landing */
  uint64_t have_version;           /* version the requester already holds */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the requester's answer token */
#endif
};

/* The voluntary return carries nothing but who is giving the right back. */
struct arts_db_grant_return_args_s {
  unsigned int returner;
  arts_guid_t db_guid;
  uint64_t cut;
};

struct arts_db_snapshot_request_args_s {
  unsigned int requester;
  arts_guid_t db_guid;
  struct arts_rdzv_landing_s rdzv; /* requester's snapshot landing */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the requester's answer token */
#endif
};

struct arts_db_destroy_args_s {
  unsigned int requester;
  arts_guid_t db_guid;
};

/* DB publish.  The shapes that share this args struct (see the PUBLISH wire
 * doc in protocol.h); no shape carries payload bytes:
 *   rdzv_txid == 0, data_size != 0: announce leg — home advertises its
 *       stable buffer as the landing and replies PUBLISH_CTS (nothing is
 *       published yet);
 *   rdzv_txid != 0: commit leg — the payload was PUT in place into home's
 *       stable buffer; home pairs {args, write completion}, either order,
 *       before the version is stamped;
 *   data_size == 0: data-less round — install nothing, ACK. */
struct arts_db_publish_args_s {
  unsigned int releaser;
  arts_guid_t db_guid;
  uint64_t version;
  uint64_t cut; /* announce only: the releaser's cut record, echoed in the
                 * PUBLISH_CTS; 0 on every other leg */
  uint64_t data_size;
  uint64_t rdzv_txid;
  uint64_t rdzv_cookie;
  /* The releaser gave the write right back with this publish; the home
   * owes it the same acceptance a standalone hand-back would ask for. */
  uint32_t returns_grant;
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t token; /* the releaser's flight's answer token */
#endif
};

/* DB ownership invalidate: the fields the wire
 * arts_msg_grant_invalidate_packet_s delivers.  Under both read sources the
 * holder ships its GRANT_RESPONSE to new_owner_rank, into its landing, echoing
 * its token and the home's. */
struct arts_db_grant_invalidate_args_s {
  arts_guid_t db_guid;
  unsigned int new_owner_rank;
  struct arts_rdzv_landing_s new_owner_rdzv; /* transfer landing at new owner */
  uint64_t new_owner_have; /* version the new owner reported holding */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  uint64_t new_owner_token; /* the new owner's request's answer token */
  uint64_t home_token;      /* the transfer's, for the new owner's CONFIRM */
#endif
  unsigned int number; /* the holder's tenure the home named at the send */
};

/* arts_handler_db_snapshot_response body args.  data_present mirrors the wire
 * packet's (0 = no data moved, 1 = data; any other value is refused).  A
 * data_present == 1 reply that moved bytes landed them one-sided
 * (rdzv_txid != 0; the landing is named by rdzv_cookie and install pairs by
 * txid); a same-rank serve moves none. */
struct arts_db_snapshot_response_args_s {
  arts_guid_t db_guid;
  uint64_t token; /* the request's, echoed */
  uint32_t data_present;
  uint64_t version;
  uint64_t db_size;     /* the block's size; data: landed byte count */
  uint64_t rdzv_txid;   /* != 0: payload PUT into our landing; pair by txid */
  uint64_t rdzv_cookie; /* our landing handle, echoed back */
};

/* The destroy round's two bodies' args: the notice at a caching rank
 * (arts_handler_db_cache_destroy) and its answer at the home
 * (arts_handler_db_cache_destroy_ack).  sender is the header's rank: the home
 * that sent the notice, which the answer goes to, or the rank that answers;
 * home_token is the round's, which the answer echoes unchanged.  cancelled is
 * the answer's alone: the read grants its notice cancelled at the answering
 * rank, which only EXCL·RETAIN's wire carries (0 everywhere else, and in a
 * notice's args). */
struct arts_db_cache_destroy_args_s {
  arts_guid_t db_guid;
  uint64_t home_token;
  unsigned int sender;
  uint32_t cancelled;
};

/* arts_handler_db_publish_ack args.  Two wake planes coexist: cut != 0 is
 * the pointer-identity unit of a grant return sent on its own (PURGE) —
 * cache-independent, so a torn-down cache never strands the returner's
 * record; cut == 0 is the flight-completion plane of every publish flight,
 * control-only ones included (the body drains the version-covered waiter
 * stack of the releaser descriptor the token names).  version is the
 * published version the ACK covers; the credit triple is the home's next
 * in-place publish credit (txid == 0 = none issued), which only a payload
 * flight's ACK carries. */
struct arts_db_publish_ack_args_s {
  arts_guid_t db_guid;
  uint64_t token; /* the flight's, echoed (cut == 0 only) */
  uint64_t cut; /* a standalone grant return's cut record, or 0 */
  uint64_t version;
  uint64_t credit_addr;
  uint64_t credit_rkey;
  uint64_t credit_txid;
};

#ifdef ARTS_VALIDITY_FLUSH
struct arts_db_fetch_response_args_s {
  uint64_t edt_cookie; /* the parked EDT's address on this rank */
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
  uint32_t kind;
  uint64_t db_size;
  uint64_t rdzv_txid;
  uint64_t rdzv_cookie;
  uint64_t line_addr;
  uint64_t line_rkey;
  uint64_t flush_txid;
};
struct arts_db_flush_commit_args_s {
  unsigned int releaser;
  arts_guid_t db_guid;
  uint64_t txid;
  uint64_t cut;
};
struct arts_db_flush_ack_args_s {
  uint64_t cut;
  uint64_t next_txid;
};
struct arts_db_flush_cts_args_s {
  uint64_t cut;
  uint64_t line_addr;
  uint64_t line_rkey;
  uint64_t txid;
};
struct arts_db_fetch_request_args_s {
  unsigned int requester;
  arts_guid_t db_guid;
  uint64_t edt_cookie; /* echoed uninterpreted (protocol.h) */
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
  struct arts_rdzv_landing_s rdzv; /* the requester's private copy, advertised */
};
/* The credit-less write-back's announce: the releaser's identity and the
 * cut record in the releasing EDT's queue whose unit the home's CTS takes. */
struct arts_db_flush_announce_args_s {
  unsigned int releaser;
  arts_guid_t db_guid;
  uint64_t cut;
};
/* The home's bodies of a fetch, of a write-back's announce and of its
 * commit, on the home descriptor the dispatcher resolved.  The announce's
 * sender holds the block (it is the leg of a write-back that found no
 * credit), and so does the commit's, and every destroy inside the contract
 * waits for the write-back's cut to close, so each finds the block
 * installed. */
void arts_handler_db_fetch_request(void *item_v, void *args_v);
void arts_handler_db_flush_announce(void *item_v, void *args_v);
void arts_handler_db_flush_commit(void *item_v, void *args_v);
/* Answers to this rank's own rounds, which resolve nothing.  A fetch response
 * reaches the block through the parked EDT its cookie names (that slot's
 * descriptor pin).  An ACK or a CTS writes into the write-back's cut record
 * and takes its unit; the unit that takes the record's count to zero runs the
 * phase's continuation through the record's held pin: after the CTS it
 * carries the line into the cache and sends the commit, after the ACK it
 * stores the credit, and the EDT's operations parked behind the cut run.  A
 * CTS always carries a credit: a home that cannot name its line ends the run
 * instead of answering. */
void arts_handler_db_fetch_response(
    const struct arts_db_fetch_response_args_s *a);
void arts_handler_db_flush_ack(const struct arts_db_flush_ack_args_s *a);
void arts_handler_db_flush_cts(const struct arts_db_flush_cts_args_s *a);
#endif /* ARTS_VALIDITY_FLUSH */

#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
/* arts_handler_db_snapshot_redirect body args (owner side). */
struct arts_db_snapshot_redirect_args_s {
  arts_guid_t db_guid;
  unsigned int requester_rank;
  struct arts_rdzv_landing_s rdzv; /* requester's landing, forwarded by home */
  uint64_t token;                  /* requester's, forwarded by home */
};
#endif

/* ===== Home-side handlers ============================================ */

/* The home's bodies of the requests and release legs: item_v is the home
 * db_s (cache is its first member), held across the call by the dispatcher's
 * resolution or by a self-send's count (arts_db_on_self, and for a read
 * request arts_db_read_on_self); args_v is the body's arts_db_<name>_args_s.
 *
 * GRANT_REQUEST, defined for the arms that link coherence/grant.c (VAL,
 * INV), where GRANT_REQUEST exists. */
void arts_handler_db_grant_request(void *item_v, void *args_v);
#ifdef ARTS_RETENTION_PURGE
/* GRANT_RETURN: accepts the returned write right, or parks it in the home's
 * single-slot latch for the thread already inside the serving tail.  Defined
 * in coherence/grant_purge.c. */
void arts_handler_db_grant_return(void *item_v, void *args_v);
#endif
/* SNAPSHOT_REQUEST. */
void arts_handler_db_snapshot_request(void *item_v, void *args_v);
/* PUBLISH: nothing trails the args; a payload lands one-sided in the home's
 * stable buffer (arts_send_db_publish). */
void arts_handler_db_publish(void *item_v, void *args_v);
/* DESTROY: item_v is the home's descriptor of the block, held by the
 * dispatcher's resolution or by the destroyer's own hold
 * (arts_send_db_destroy); args_v is an arts_db_destroy_args_s.  A GPU kind is
 * retired here; a coherent block goes to arts_db_destroy_arrived. */
void arts_handler_db_destroy(void *item_v, void *args_v);
/* A coherent block's destroy at its home (each arm's own): the round's one
 * begin, then the retire of `db`, both at once (EXCL·PURGE: at the marked
 * word's zero edge; EXCL·RETAIN: the begin before the mark, the retire at
 * the marked word's zero counts).  The caller holds `db`. */
void arts_db_destroy_arrived(struct arts_db_s *db);
/* A create's arrival and its credit answer are declared in db.h. */

/* ===== Sharer-side (response) handlers =============================== */

/* GRANT_RESPONSE at new owner C (an answer from another rank): payload = the
 * wire packet (header + the trailer protocol.h states, nothing after it); size
 * is its total bytes.  One signature for both read sources — HOME drains +
 * runs immediately, OWNER defers the RW drain to CONFIRM_ACK.  The entry takes
 * the descriptor from the token, loads the map (VAL·OWNER) and runs the grant
 * on it under the count of the write request it answers (a one-sided payload's
 * pairing borrows it): under HOME the commit closes the write axis and drops
 * that count; under OWNER the CONFIRM_ACK does, on the home rank inside the
 * commit (in this call, or in a one-sided payload's pairing callback), so
 * nothing runs on that count after the commit.  On a retired descriptor it
 * ends the landing and drops the write request's count. */
void arts_handler_db_grant_response(void *payload, size_t size);
/* SNAPSHOT_RESPONSE (an answer; the wire and a self-serve): the read window's
 * answer on the descriptor a->token names.  Whether that descriptor was
 * retired is decided by the window's closing CAS after the install
 * (arts_db_ro_combine_on_terminal): with the destroy's answer owed it serves
 * nothing and sends that answer. */
void arts_handler_db_snapshot_response(
    struct arts_db_snapshot_response_args_s *a);
#ifndef ARTS_VALIDITY_EXCL
/* Consume an in-flight rendezvous whose receiver-side target is gone (the
 * metadata packet reached a destroyed object): registers a discard
 * continuation so the landing frees and the txid pairing table stays
 * leak-free.  `len` is the payload the metadata names.  No-op for txid == 0.
 * Only where a landing is a fresh buffer (buffer.h): an EXCL landing is the
 * descriptor's stable buffer, which nothing returns. */
void arts_db_rdzv_discard_landing(uint64_t txid, uint64_t len,
                                  uint64_t cookie);
#endif
/* GRANT_INVALIDATE at the holder: item_v is the holder's db_s (cache is its
 * first member), resolved by the wire dispatcher or, on the home rank, the
 * home's own descriptor once arts_db_self_live found it live; args_v is an
 * arts_db_grant_invalidate_args_s.  In both read sources the revoking
 * home names as the invalidate target (rw_holder) a rank whose cache is
 * installed (the post-install CONFIRM owner-swap) or the creator, which
 * installs before any rank can request the block, so the holder's cache is
 * installed when INVALIDATE arrives.  Its body is the order
 * (arts_db_grant_order); a home whose grants come back
 * unasked sends no INVALIDATE at all. */
void arts_handler_db_grant_invalidate(void *item_v, void *args_v);
/* PUBLISH_ACK (an answer when cut == 0).  cut != 0 takes the unit of a
 * standalone grant return's cut record, naming no descriptor; cut == 0 runs
 * flight completion on the releaser descriptor the token names (credit record,
 * covered-waiter drain, trailing-flight decision), or drops the flight's
 * count on a retired one. */
void arts_handler_db_publish_ack(const struct arts_db_publish_ack_args_s *a);
/* CACHE_DESTROY's body: item_v is the db_s the dispatcher's one lookup pinned
 * (cache is its first member), or NULL on a miss, which this notice alone
 * answers rather than ending the run; args_v is an
 * arts_db_cache_destroy_args_s.  On a hit it retires the cache, then, on
 * every arm but FLUSH, defers the answer to the closer of this rank's read
 * request when one is out (arts_db_notice_defer; EXCL·RETAIN's
 * arts_excl_notice_step also cancels a read grant this rank holds);
 * otherwise, on a hit or a miss, it answers the home once
 * (CACHE_DESTROY_ACK), with the count of grants it cancelled.  Then, on a
 * hit, EXCL·RETAIN answers the reads its ro_serve still holds. */
void arts_handler_db_cache_destroy(void *item_v, void *args_v);
/* CACHE_DESTROY_ACK (an answer to the home's destroy round): no lookup; the
 * home's descriptor is the token's, under the unit the answer consumes.  The
 * arm's step for a grant the notice cancelled (EXCL·RETAIN) comes before
 * that unit's step (arts_db_destroy_finish, coherence/destroy.c), the
 * answer's last access. */
void arts_handler_db_cache_destroy_ack(
    const struct arts_db_cache_destroy_args_s *a);

/* ===== OWNER-only handlers ============================================== */

#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
/* SNAPSHOT_REDIRECT at the owner: item_v is the owner's db_s (cache is its
 * first member), resolved by the dispatcher or, on the home rank, the home's
 * own descriptor once it was found live; args_v is an
 * arts_db_snapshot_redirect_args_s.  A redirect continues a request the home
 * already took in; one that finds the block torn down since is answered GONE
 * to the reader, by the dispatcher or the home's own send, and runs no
 * body. */
void arts_handler_db_snapshot_redirect(void *item_v, void *args_v);
#endif /* VAL·OWNER */

#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    !defined(ARTS_RETENTION_PURGE)
/* CONFIRM at the home (both read sources of the revoking retention —
 * a voluntarily returned grant names no holder, so it has no CONFIRM): the
 * answer to the home's transfer, on the home descriptor the packet's
 * home_token names, under the baton tenure's count.  Records the new
 * rw_holder (read from db->pending_install_owner), then starts the next
 * transfer round or puts the baton down.  OWNER additionally replies with
 * CONFIRM_ACK, echoing the new owner's token; HOME does not (the new owner
 * already drained at GRANT_RESPONSE).  On a retired home it only ends the
 * tenure (arts_db_grant_end_tenure). */
void arts_handler_db_grant_confirm(
    const struct arts_msg_grant_confirm_packet_s *p);

/* Send CONFIRM from new owner C back to home A once the ownership transfer is
 * complete (both read sources; home flips rw_holder + advances the round).
 * db is the new owner's descriptor, which the caller holds; home_token the
 * transfer's, from its GRANT_RESPONSE. */
void arts_send_db_grant_confirm(struct arts_db_s *db, uint64_t home_token);

/* ORDER_BACK at the home, on the descriptor its home token names, under the
 * tenure's count and one of its own: keeps the order in the home's slot, or
 * sends it on when the name has moved since the order left. */
void arts_handler_db_order_back(const struct arts_msg_order_back_packet_s *p);
/* TURN_OVER at the home: the round ends with nothing moved, and the baton's
 * holder goes on; on a retired home it only ends the tenure. */
void arts_handler_db_turn_over(const struct arts_msg_turn_over_packet_s *p);
/* The caller touches nothing of the home's descriptor on the tenure's count
 * after this. */
void arts_send_db_turn_over(struct arts_db_s *db, uint64_t home_token);
#endif /* shared grant plane, revoking retention */

/* ===== Sender helpers ================================================ */

/* Send GRANT_REQUEST to the DB's home (the home FIFO orders
 * rank-by-rank).  A fresh transfer landing sized from the block's name is
 * allocated and advertised in the request; none goes for a zero-size block,
 * in a one-rank run, or with the home's own request under HOME, which asks
 * for the permission alone. */
void arts_send_db_grant_request(struct arts_db_cache_s *cache);
/* cut: nonzero only on an announce — the address of the releaser's cut
 * record (struct arts_cut_s) as uint64_t, forwarded verbatim and echoed back
 * in the PUBLISH_CTS, whose unit reaches it by pointer identity; a
 * commit and a data-less publish carry 0, and their ACK completes the
 * releaser's publish flight.  Every send is control-only: a same-rank send is
 * the ordering round of a releaser whose buffer is the canonical copy, and a
 * remote one is an announce (txid==0) or a commit (txid!=0) — the payload
 * travels one-sided between them, PUT by the publish flight. */
/* return_grant rides a PAYLOAD COMMIT leg only: it tells the home that the
 * releaser has given the write right back, and the home may act on that no
 * earlier than the moment these bytes have landed. */
/* db is the releaser's descriptor, which the caller holds; the home is its
 * GUID's rank.  The packet names db as the flight's token. */
void arts_send_db_publish(struct arts_db_s *db, uint64_t version, uint64_t cut,
                          uint64_t data_size, uint64_t rdzv_txid,
                          uint64_t rdzv_cookie, bool return_grant);
/* PUBLISH_CTS: home → releaser, advertising the home's stable buffer, in
 * place, as the landing for an announced dirty publish of the HOME read
 * source (cut echoed verbatim).  EXCL·PURGE's home answers a landing-less
 * release's announce from excl/purge.c, in its own landing's layout, echoing
 * the releaser's token. */
void arts_send_db_publish_cts(unsigned int releaser_rank, arts_guid_t db_guid,
                                const struct arts_rdzv_landing_s *landing,
                                uint64_t cut);
/* db is the home's descriptor, which the caller holds (the releaser's own
 * when releaser_rank is this rank).  credit mints and attaches the next
 * publish credit for releaser_rank (stable-buffer {addr, rkey} + a fresh rdzv
 * txid); without it (or for a data-less / self-rank / single-rank ACK) the
 * credit is zero.  token is the flight's, echoed (0 with a nonzero cut). */
void arts_send_db_publish_ack(unsigned int releaser_rank, struct arts_db_s *db,
                              uint64_t cut, uint64_t version, bool credit,
                              uint64_t token);
#ifdef ARTS_READ_SOURCE_HOME
/* A credit for `rank`'s next write-back of the block, homed here: where the
 * home's buffer lies and a fresh pairing number; all 0 for this rank itself and
 * where the home has no buffer. */
void arts_db_publish_credit(struct arts_db_s *db, unsigned int rank,
                            uint64_t *addr, uint64_t *key, uint64_t *txid);
#endif
/* db: the home's descriptor, which the caller holds, named by the message's
 * home token; holder_word: the holder and its tenure, from the caller's load of
 * rw_holder; new_owner_rank: rank home selected as next owner;
 * new_owner_rdzv: that rank's transfer landing (from its queued request),
 * forwarded so the current holder can PUT the transfer payload directly
 * (NULL = zero landing — a zero-size or data-less round); new_owner_token: that
 * request's token, which the grant echoes.  False: the holder is this rank, and
 * the caller carries the order out itself (arts_db_grant_order's body). */
bool arts_send_db_grant_invalidate(
    struct arts_db_s *db, unsigned int holder_word, unsigned int new_owner_rank,
    const struct arts_rdzv_landing_s *new_owner_rdzv, uint64_t new_owner_have,
    uint64_t new_owner_token);
/* Send SNAPSHOT_REQUEST to the DB's home, advertising a fresh snapshot
 * landing sized from the block's name (none for a zero-size block). */
void arts_send_db_snapshot_request(struct arts_db_cache_s *cache);
/* Send SNAPSHOT_RESPONSE.  kind (-> wire data_present): 0 = no data moved (a
 * non-NULL landing's cookie is echoed so the requester returns it), 1 =
 * payload (PUT from src_h's buffer into `landing`; src_h — a strong buffer
 * ref — is CONSUMED: transferred to the PUT's local completion, or released
 * after an inline self-serve).  src_h must be NULL for kind 0.  token is the
 * request's, echoed: to a requester that is this rank the reply runs on the
 * descriptor it names. */
void arts_send_db_snapshot_response(unsigned int requester_rank, uint64_t token,
                                    arts_guid_t db_guid, uint64_t version,
                                    uint32_t kind, uint64_t db_size,
                                    const struct arts_rdzv_landing_s *landing,
                                    arts_shared_ptr_t src_h);
/* The destroy of db_guid, to its home.  held is a handle the caller holds on
 * this rank's descriptor of the block, or NULL; a home on this rank runs the
 * destroy on it, and ends the run when it is no longer live (a second
 * destroy), or, with no handle, on the descriptor it resolves
 * (arts_db_resolve).  held is borrowed. */
void arts_send_db_destroy(arts_guid_t db_guid, arts_shared_ptr_t held);
/* A home's notice to a caching rank other than its own, carrying the
 * round's token, which arts_db_destroy_charge returned for this send. */
void arts_send_db_cache_destroy(unsigned int sharer_rank, arts_guid_t db_guid,
                                uint64_t home_token);
/* A caching rank's answer to the notice of home_rank's destroy round,
 * echoing the token the notice carried, with the read grants the notice
 * cancelled: 0 or 1 under EXCL·RETAIN, which alone carries the count, and 0
 * on every other cell. */
void arts_send_db_cache_destroy_ack(unsigned int home_rank, arts_guid_t db_guid,
                                    uint64_t home_token, uint32_t cancelled);

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
/* The destroy's answer a read request's closer owes: called by the closer
 * whose CAS took owed off the word, under that request's count, on the
 * descriptor the destroy retired (on EXCL·RETAIN's home rank, the marked
 * home), with the home token the deferring frame stored, which the closer
 * read after that CAS.  It sends the answer with that
 * token, or, on the home rank (OWNER read source only), consumes the unit the
 * home's destroy frame charged for its own request. */
void arts_send_db_notice_owed(struct arts_db_s *db, uint64_t home_token);
/* GONE to requester_rank, echoing token and cookie, the request's landing (0
 * where it advertised none, and always on EXCL, whose landing is the
 * requester's stable buffer, which the token names): the answer to a read
 * request or a hop of one that found no block on this rank (on EXCL also the
 * torn-down or marked word at the home).  To this rank itself it runs the
 * answer inline. */
void arts_send_db_gone(unsigned int requester_rank, arts_guid_t db_guid,
                       uint64_t token, uint64_t cookie);
/* GONE at the requester (an answer: no lookup), on the descriptor the token
 * names, under the read request's count, which it drops at its end.  On VAL
 * and INV it ends the request's landing first, on every path: no answer of
 * the request moved bytes into it.  Then one CAS on the word that holds the
 * read axis closes the request and decides from its own pre-image: readers
 * parked on it end the run naming the block (arts_db_gone_parked), and an
 * answer the destroy owes is sent. */
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p);
#endif

#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
/* Send SNAPSHOT_REDIRECT from home to the current owner, asking the owner to
 * serve SNAPSHOT_RESPONSE or a no-data response directly to requester_rank.
 * db is the home's descriptor, which the caller holds; token is the
 * requester's, forwarded for the answer. */
void arts_send_db_snapshot_redirect(struct arts_db_s *db,
                                    unsigned int owner_rank,
                                    unsigned int requester_rank,
                                    const struct arts_rdzv_landing_s *rdzv,
                                    uint64_t token);
#endif

#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_READ_SOURCE_OWNER)

/* Send CONFIRM_ACK from home to the new owner C after home has flipped
 * rw_holder to C; db is the home's descriptor, which the caller holds, and
 * new_owner_token C's request's token, from its CONFIRM.  Self-send runs the
 * handler inline.  piggyback_new_owner == ARTS_NO_PENDING_OWNER ⇒ plain
 * CONFIRM_ACK (no pending requester).  Otherwise the round advances and the
 * ack carries the next transfer target, its token and the home's (db's), so
 * the new owner's handler applies that transfer's INVALIDATE effect itself.
 * After a plain ack the next transfer's GRANT_INVALIDATE is a message of its
 * own, which the new owner may handle before the ack or after it. */
void arts_send_db_grant_confirm_ack(
    struct arts_db_s *db, unsigned int new_owner_rank, uint64_t new_owner_token,
    unsigned int piggyback_new_owner,
    const struct arts_rdzv_landing_s *piggyback_rdzv, uint64_t piggyback_have,
    uint64_t piggyback_token, unsigned int piggyback_number);
/* CONFIRM_ACK at the new owner (an answer: it closes the write request the
 * packet's token names).  Opens the gate, drains the parked RW waiters that
 * the GRANT_RESPONSE handler deferred, carries the piggybacked order out
 * (arts_db_grant_order), removes the
 * drain guard (the relocated 0-edge ship-check) and drops the write
 * request's count.  On a retired descriptor it only drops that count: the
 * gated waiters are acquires the destroy contract excludes, freed with the
 * cache and never resumed. */
void arts_handler_db_grant_confirm_ack(
    struct arts_msg_grant_confirm_ack_packet_s *p);
#endif /* (VAL or INV)·OWNER */

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* Shared owner→owner transfer ship (defined in coherence/grant.c): ship the
 * current buffer, with the trailer protocol.h states for the cell, to
 * new_owner via the GRANT_RESPONSE wire.  The target is an argument because
 * where it comes from is the retention's: a revocation round publishes
 * it on the holder's cache ahead of the right's withdrawal, a home serving
 * its own queue names the requester it just popped. */
void arts_db_send_grant_response(struct arts_db_cache_s *cache,
                                 unsigned int new_owner,
                                 const struct arts_rdzv_landing_s *new_rdzv,
                                 bool data_less, uint64_t token,
                                 uint64_t home_token);
#ifndef ARTS_RETENTION_PURGE
/* Ship to the target published on this cache by a revocation round, re-arming
 * the field to the sentinel before the send.  Called on the 0-edge of
 * release_rw / the INVALIDATE handler (both read sources) and the OWNER
 * CONFIRM_ACK / HOME GRANT_RESPONSE drain-guard removal. */
void arts_db_grant_ship_pending(struct arts_db_cache_s *cache);
/* No next owner is noted.  By the frame that takes what was: the ship, the
 * reopen's turn over, or an order that finds no right. */
static inline void arts_db_grant_order_clear(struct arts_db_cache_s *cache) {
  cache->incoming_new_owner = ARTS_NO_PENDING_OWNER;
  cache->incoming_new_owner_rdzv = ARTS_RDZV_NO_LANDING;
  cache->incoming_new_owner_have = ARTS_GRANT_VERSION_NONE;
  cache->incoming_new_owner_token = 0u;
  cache->incoming_new_owner_home_token = 0u;
}
#endif

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* The version a serve from the home may claim for the bytes it sends — the
 * arm's own canonical publication axis.  Under HOME that is
 * NOT the served buffer's own version: a home-resident writer mutates that
 * buffer in place, so its lane stands still while the data moves on, and a
 * serve stamped from it would hand two different write windows the same
 * number.  Read under the serve claim, which is what holds it still. */
uint64_t arts_db_grant_serve_version(struct arts_db_s *db);
#endif
#endif /* shared grant plane */

#ifdef ARTS_VALIDITY_INV
/* ===== INV protocol handlers / senders ================================= */

struct arts_msg_inv_invalidate_ack_packet_s;

struct arts_db_inv_request_args_s {
  unsigned int requester; /* subject of the request — NOT the wire sender: a
                             holder may re-send a read request on the reader's
                             behalf */
  arts_guid_t db_guid;
  arts_db_access_mode_t mode;      /* DB_MODE_RO or DB_MODE_RW */
  bool bounce;                     /* re-sent by a holder that shipped the
                                      write grant */
#ifdef ARTS_READ_SOURCE_OWNER
  unsigned int bouncer; /* a bounce's: the holder that re-sent it */
  unsigned int number;  /* a bounce's: the number its redirect carried */
#endif
  struct arts_rdzv_landing_s rdzv; /* deliver/grant landing; txid==0 = no
                                      payload moves here (a zero-size block,
                                      a one-rank run) */
  uint64_t token;                  /* the subject's answer token */
};

#ifdef ARTS_READ_SOURCE_OWNER
/* The home forwarding a read it cannot answer to the current grant holder.
 * The requester is the subject, never the sender: the holder replies to it
 * directly, or bounces the request back to the home if it shipped the grant
 * since. */
struct arts_db_inv_redirect_args_s {
  unsigned int requester;
  unsigned int number; /* the holder word's number the home sent */
  arts_guid_t db_guid;
  struct arts_rdzv_landing_s rdzv;
  uint64_t token; /* the requester's answer token */
};
#endif

/* The home's bodies (the request on the descriptor the dispatcher resolved or
 * a self-send's count holds): a read request is answered with the home's own
 * bytes under HOME and redirected to the current grant holder under OWNER;
 * only HOME's releases publish, so only HOME has the publish body. */
void arts_handler_db_inv_request(void *item_v, void *args_v);
#ifdef ARTS_READ_SOURCE_HOME
void arts_handler_db_publish(void *item_v, void *args_v);
#endif
void arts_handler_db_inv_deliver(void *payload, size_t size);
/* INVALIDATE at a sharer, a rank other than the round's (resolved by GUID by
 * the dispatcher); round_rank is the INVALIDATE's sender and round_token the
 * round's, which the ack echoes;
 * when the ack is owed to a kill-marked fetch, the cache keeps both until it
 * is sent.  After the ack the slot gives up the dead copy's buffer, one older
 * than `version` (inv_copy_retire, inv/engine.c); after a kill-marked fetch's,
 * its DELIVER does. */
void arts_handler_db_inv_invalidate(struct arts_db_s *db,
                                    unsigned int round_rank,
                                    uint64_t round_token, uint64_t version);
/* INVALIDATE_ACK at the rank that runs the round (an answer to its round) on
 * the descriptor the round token names, under the round's count: the
 * decrement that ends the round finishes it, unless that descriptor was
 * retired meanwhile, and drops the count. */
void arts_handler_db_inv_invalidate_ack(
    const struct arts_msg_inv_invalidate_ack_packet_s *p);
#ifdef ARTS_READ_SOURCE_OWNER
/* The home holds no bytes, so a read request is forwarded to the holder; a
 * holder that shipped the write grant bounces it back to the home, which
 * redirects it again or holds it until the CONFIRM of the tenure the
 * redirect named.  A redirect or a bounce continues a request the home
 * already took in; one that finds the block torn down since is answered GONE
 * to the reader by the dispatcher and runs no body. */
void arts_handler_db_inv_redirect(void *item_v, void *args_v);
/* Never a self-send: what the home would send itself it runs inline.
 * `number` is the holder word's number the redirect names (inv/types.h), and
 * the bounce echoes the number of the redirect it answers. */
void arts_send_db_inv_redirect(unsigned int holder_rank, arts_guid_t db_guid,
                               unsigned int requester,
                               const struct arts_rdzv_landing_s *rdzv,
                               uint64_t token, unsigned int number);
void arts_send_db_inv_request_for(arts_guid_t db_guid, unsigned int requester,
                                  const struct arts_rdzv_landing_s *rdzv,
                                  uint64_t token, unsigned int number);
/* The write half of a release (`edge`: its count-dropping edge follows the
 * round) or of a publish on the rank that holds the write grant, one that
 * did not find itself with nothing to retire (inv/owner.c): a record in
 * the calling EDT's queue, pinned on the block's descriptor, whose entry
 * joins this rank's round; the round's finish takes the record's unit, and
 * the thread whose unit closes it runs the edge and the operations parked
 * behind the record.  The caller holds the block for writing on this rank
 * and calls from an EDT's body or end, or from its queued operation at its
 * turn. */
void arts_db_inv_round_write_half(struct arts_db_cache_s *cache, bool edge);
#endif

/* Senders. */
void arts_send_db_inv_request(struct arts_db_cache_s *cache,
                              arts_db_access_mode_t mode);
/* Serve a reader from this rank's installed buffer.  The stamp the reply
 * carries is the install-lane arbitration version ONLY: it decides which of
 * two asynchronous installs wins the receiver's buffer slot, and no branch on
 * either side compares it to judge whether a copy is still valid. */

/* db is the serving descriptor, which the caller holds; token the request's,
 * echoed.  False, and nothing sent: another rank's read of a block with bytes,
 * and none here any more, for the right this rank had left it since and the
 * next round retired its copy. */
bool arts_send_db_inv_deliver(unsigned int requester_rank, struct arts_db_s *db,
                              const struct arts_rdzv_landing_s *rdzv,
                              uint64_t token);
/* db: the descriptor of the rank that runs the round, which the caller holds;
 * it is the round's token.  sharer_rank is another rank: a round never
 * targets the rank that runs it.  version: see the packet. */
void arts_send_db_inv_invalidate(struct arts_db_s *db, unsigned int sharer_rank,
                                 uint64_t version);
/* Resolves a read's slot with this rank's buffer, for a caller that found a
 * valid copy or the right here.  False, and nothing done: both went since and
 * the buffer with them, so the caller decides again. */
bool arts_db_inv_read_here(struct arts_db_cache_s *cache,
                           struct arts_edt_s *edt, unsigned int slot);
/* round_rank: the rank the ack goes to, the INVALIDATE's sender, another
 * rank; round_token: the round's, from its INVALIDATE. */
void arts_send_db_inv_invalidate_ack(unsigned int round_rank,
                                     arts_guid_t db_guid,
                                     uint64_t round_token);
#endif /* ARTS_VALIDITY_INV */

#ifdef ARTS_VALIDITY_EXCL
/* ===== EXCL protocol handlers ======================================== */

struct arts_db_excl_request_args_s {
  unsigned int requester; /* rank that sent MSG_DB_EXCL_REQUEST */
  arts_guid_t db_guid;
  arts_db_access_mode_t mode;      /* DB_MODE_RO or DB_MODE_RW */
  struct arts_rdzv_landing_s rdzv; /* requester's grant/deliver landing */
  uint64_t token;                  /* the requester's answer token */
};
/* EXCL_RELEASE: data_size is an RW release's byte count (0 for RO releases).
 * token: nonzero only on an RW release's landing-less announce — the
 * releaser's descriptor, forwarded verbatim in the PUBLISH_CTS, whose handler
 * runs the continuation registered there.  No acknowledgement answers a
 * release. */
struct arts_db_excl_release_args_s {
  unsigned int releaser; /* rank that sent MSG_DB_EXCL_RELEASE */
  arts_guid_t db_guid;
  arts_db_access_mode_t mode; /* DB_MODE_RO or DB_MODE_RW */
  uint64_t data_size;         /* 0 for RO; >0 for RW publish */
  uint64_t token;             /* RW announce: the releaser's token; else 0 */
  /* An RW release's payload was PUT into its landing (the grant's pub, or the
   * one a PUBLISH_CTS named), the home's stable buffer; rdzv_txid echoes it
   * and the home pairs the packet with the write completion by it. */
  uint64_t rdzv_txid;
};

/* EXCL_REQUEST @home: item_v is the home db_s (cache is its first member),
 * held by the dispatcher's resolution or a self-send's count; args_v is an
 * arts_db_excl_request_args_s.  A write request queues on rw_waiters and
 * then counts with one lock_state CAS; a read request counts first and then
 * queues on ro_waiters.  Grants follow the transition. */
void arts_handler_db_excl_request(void *item_v, void *args_v);

/* EXCL_RELEASE @home (PURGE): same item_v shape; args_v is an
 * arts_db_excl_release_args_s.  No bytes trail it: a remote RW release PUT
 * them into the home's stable buffer, the home's own release wrote them in
 * place, and in a CXL build they are already in the store.  The bytes are in
 * place before it transitions lock_state, then grant-sends the next
 * holder(s). */
void arts_handler_db_excl_release(void *item_v, void *args_v);

/* An answer @requester (the wire and the home's self-grant alike): payload =
 * the wire packet alone (a payload travels one-sided); size is its byte
 * count.  Acts on the descriptor the token names; on a retired one commits
 * nothing and drops the request's count once any bytes in flight have
 * landed.  Otherwise cache_state CAS (REQ→GRANT) + drain of the cache pending
 * stacks, after any one-sided payload has landed, and the request's count
 * last. */
void arts_handler_db_excl_grant(void *payload, size_t size);

#if defined(ARTS_RETENTION_PURGE) && !defined(ARTS_USE_CXL)
/* PUBLISH_CTS @releaser, the answer to a landing-less release's announce:
 * on the descriptor the token names, under the count the release took when it
 * registered its continuation there, the continuation's PUT into the landing
 * the CTS names and its commit, then that count. */
void arts_handler_db_excl_cts(const struct arts_msg_publish_cts_packet_s *p);
#endif

/* NOTE: arts_handler_db_acquire is NOT re-declared here.  It is already
 * declared protocol-agnostically in coherence.h as void
 * arts_handler_db_acquire(void *item, void *args), the coherent body the
 * driver's acquire_one_dep calls.  EXCL only *defines* it
 * (coherence/excl/purge.c and coherence/excl/retain.c). */

/* ===== EXCL senders =================================================== */
/* Send EXCL_REQUEST to the home.  A request to another rank's home advertises
 * this rank's stable buffer, sized from the block's name, as the landing of
 * the grant/deliver that answers it, for either mode (in-place install is
 * EXCL's fixed-address contract); none goes for a zero-size block or in a
 * one-rank run.  A request to this rank's own home
 * advertises none: the home's own grant moves no payload, and a payload a
 * remote owner owes it lands in a landing the home draws when it forwards.
 * Where grants carry no payload (the CXL store), no request advertises one. */
void arts_send_db_excl_request(struct arts_db_cache_s *cache,
                               arts_db_access_mode_t mode);
/* arts_send_db_excl_grant: db is the home's descriptor, which the caller
 * holds.  The grant payload PUTs into req_rdzv (the requester's advertised
 * landing; src_h — a strong ref on the home buffer — is CONSUMED); `pub`,
 * for RW grants, is home's publish landing for this grant's release
 * (NULL/zero for RO); token is the request's, which the grant echoes. */
void arts_send_db_excl_grant(struct arts_db_s *db, unsigned int requester_rank,
                             arts_db_access_mode_t mode,
                             const struct arts_rdzv_landing_s *req_rdzv,
                             const struct arts_rdzv_landing_s *pub,
                             arts_shared_ptr_t src_h, uint64_t data_size,
                             uint64_t token);
/* arts_send_db_excl_release: token is nonzero only on an RW release's
 * landing-less announce — the releaser's descriptor, which the home echoes in
 * the PUBLISH_CTS that names the landing; nothing acknowledges a release.  A
 * remote RW release PUTs the dirty bytes into its landing (the grant's `pub`,
 * or the one the PUBLISH_CTS named) first and echoes the landing's txid here.
 * Never sent to this rank's own home, whose releases commit in place. */
void arts_send_db_excl_release(unsigned int home_rank, arts_guid_t db_guid,
                               arts_db_access_mode_t mode, uint64_t token,
                               uint64_t data_size, uint64_t rdzv_txid);

#ifdef ARTS_RETENTION_RETAIN
/* ===== EXCL·RETAIN handlers (whole-packet entries) = */

/* arts_handler_db_excl_forward @owner.  item_v is the full wire packet
 * (arts_msg_excl_forward_packet_s *); the wire entry looks the db_s up by
 * ->db_guid once.  Handles home→owner forward: either migrate RW to a new
 * owner or serve one RO reader directly from the owner's buffer.  A read
 * FORWARD that finds no block returns the read's count to the home by the
 * FORWARD's home token and answers the reader GONE; a migration that finds
 * none ends the run.  A reader that is this rank itself makes it the answer
 * to its own read request, given in place on the descriptor the token
 * names, with no lookup: one CAS closes the read axis and decides on owed,
 * reading no tag. */
void arts_handler_db_excl_forward(void *item_v);

/* arts_handler_db_excl_deliver: an answer @target.  payload is the full wire
 * buffer (header + inline data); size is total bytes (data starts at
 * sizeof(arts_msg_excl_deliver_packet_s)).  On the descriptor the token
 * names: installs data + transitions cache state (GRANT or RO-hold), drains
 * any pending local acquires and drops the request's count.  On a retired
 * one a migration commits nothing and drops the count once any bytes in
 * flight have landed; a read grant commits whatever the tag shows and
 * decides on owed in its CAS. */
void arts_handler_db_excl_deliver(void *payload, size_t size);

/* arts_handler_db_excl_confirm: an answer @home.  item_v is the full wire
 * packet (arts_msg_excl_confirm_packet_s *).  New owner → home: migration
 * complete; on the descriptor the home token names, the home transitions
 * lock_state and serves the next waiter if any (the marked word takes the
 * w-- and serves nothing, and retires the home when that leaves it with zero
 * counts).  packet->rank = new owner. */
void arts_handler_db_excl_confirm(void *item_v);

/* arts_handler_db_excl_roret: an answer @home.  item_v is the full wire
 * packet (arts_msg_excl_roret_packet_s *).  Reader → home: a read grant
 * returned (data-less), on the descriptor the home token names, with no
 * lookup: the home decrements the reader count and serves the next waiter
 * when the count reaches zero; on the marked word it takes the counting step
 * alone, and retires the home when that leaves it with zero counts.
 * packet->rank = the returning reader. */
void arts_handler_db_excl_roret(void *item_v);

#ifdef ARTS_DEBUG_INJECTION
/* Called by the owner's answer to its own forwarded read request after its
 * CAS closed the read axis (and after the destroy's answer, when it owed
 * one) and before the answer's RO_RETURN leaves, with the block's GUID.  NULL
 * unless a test sets it, before the runtime starts, to act on the block from
 * another thread in that window; the caller holds the read request's count
 * and the descriptor across the call.  On the home rank the answer runs
 * inside the home's serve drain (a read request's body or a CONFIRM's flip),
 * so a hook that holds there also holds the FORWARDs of that drain's other
 * readers and, in a flip, the CONFIRM's count of its own, which that CONFIRM
 * drops after the drain. */
extern void (*arts_excl_own_read_return_hook)(arts_guid_t db_guid);
#endif

/* ===== EXCL·RETAIN senders ========================= */

/* recall, forward and roret take the descriptor of the block the caller
 * holds (the home's, or the sender's own cache).  A forward's self-send runs
 * the body on it under a count of its own (arts_db_on_self), and ends the run
 * when it is no longer live; a recall's runs the body on it while it is live,
 * and on what a lookup finds otherwise, dropping a miss; a roret's runs the
 * body on it whatever its state, never by name (a read's count keeps the
 * home installed).  confirm takes the new
 * owner's descriptor and the home token its migration carried, and a
 * self-send runs the answer on the descriptor the token names; deliver never
 * self-sends and takes the target's rank and the GUID. */
/* arts_send_db_excl_forward: home → current owner.  mode=DB_MODE_RW requests
 * migration to target rank; mode=DB_MODE_RO requests serving one RO reader. */
/* arts_send_db_excl_recall: home → a rank holding an unmarked RO grant.
 * Data-less, fire-and-forget, no ack: the completion signal is the ordinary
 * RO_RETURN it provokes.  The fan-out includes the sending rank itself. */
void arts_send_db_excl_recall(struct arts_db_s *db, unsigned int target_rank);
void arts_handler_db_excl_recall(void *item_v);

/* token: the target's request's; home_token: the home's descriptor, for a
 * migrate and a serve alike. */
void arts_send_db_excl_forward(struct arts_db_s *db, unsigned int owner_rank,
                               uint32_t mode, uint32_t target, uint32_t tag,
                               const struct arts_rdzv_landing_s *target_rdzv,
                               uint64_t token, uint64_t home_token);

/* arts_send_db_excl_deliver: owner → target.  Versionless (EXCL serialization
 * guarantees ordering).  The payload PUTs into the target's forwarded landing
 * (rdzv); src_h — a strong ref on the owner buffer — is CONSUMED.  token is
 * the target's request's, home_token the home's (a migration's, for the
 * CONFIRM, or a serve's, which the reader keeps for its return). */
void arts_send_db_excl_deliver(unsigned int target_rank, arts_guid_t db_guid,
                               uint32_t mode, uint32_t tag,
                               const struct arts_rdzv_landing_s *rdzv,
                               arts_shared_ptr_t src_h, uint64_t data_size,
                               uint64_t token, uint64_t home_token);

/* arts_send_db_excl_confirm: new owner → home: migration done, naming the
 * home by the token the migration carried. */
void arts_send_db_excl_confirm(struct arts_db_s *db, uint64_t home_token);

/* arts_send_db_excl_roret: reader → home: a read grant returned
 * (data-less), naming the home by home_token, the token the grant's serve
 * carried. */
void arts_send_db_excl_roret(struct arts_db_s *db, uint64_t home_token);

#endif /* ARTS_RETENTION_RETAIN */

#endif /* ARTS_VALIDITY_EXCL */

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_HANDLERS_H */

/* Protocol seam: the home knows that rank's tenure of the write right has
 * ended.  Called at two points: the OWNER read source's CONFIRM, after the
 * flip of rw_holder and before the CONFIRM_ACK (the holder shipped the right
 * and the new owner installed), and PURGE's accepted hand-back (the holder
 * gave the right back).  RETAIN·HOME has neither and never calls it: INV's
 * round keeps every releaser registered as it releases (inv/engine.c).  The
 * rank still has the bytes it wrote.  VAL, whose readers re-validate at every
 * acquire, does nothing.  INV under the HOME read source (its PURGE cell)
 * registers that rank as a sharer of the home's round.  INV under the OWNER
 * read source, whose new owner's list already names that rank through the
 * grant's trailer, redirects the reads the home held for this CONFIRM to the
 * new holder. */
void arts_db_grant_holder_left(struct arts_db_s *db, unsigned int rank);
