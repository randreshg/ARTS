/* SPDX-License-Identifier: Apache-2.0
 *
 * Coherence protocol data structures.
 *
 * Per-DB state under the home-directory + node-cache protocol.  This
 * header captures only the struct layouts the runtime needs to
 * manipulate.
 *
 * Atomic discipline: this header declares no shared word itself; the words
 * the runtime reads and writes concurrently live in the layouts it pulls in.
 * A word declared `_Atomic(T)` is accessed only through atomic_*_explicit
 * (arts/utils/stdatomic_compat.h).  Every field that is not `_Atomic` is
 * plain, ordered by the atomic word or the lock its declaration names
 * (`time_stamp` by the block's staging rwlock).
 *
 * Routing pointer convention: 48-bit virtual address space.  Tagged-
 * pointer encodings (lock-free stack `top`, marked-list `next`) live
 * at the primitive layer; this header just embeds those primitives.
 */

#ifndef ARTS_COHERENCE_COHERENCE_H
#define ARTS_COHERENCE_COHERENCE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "arts/coherence/cut.h" /* struct arts_cut_s */
#include "arts/utils/stdatomic_compat.h"

#include <stdbool.h>
#include <stdint.h>

/* The DB coherence layout structs (arts_db_buffer_s, arts_db_rw_waiter_s,
 * arts_home_grantreq_queue_s + node, arts_db_cache_s, arts_db_s) live in
 * coherence/types.h (pulled in via runtime_types.h), because struct arts_db_s
 * embeds arts_db_cache_s by value as its first member and inlines the
 * home-directory fields, so it needs the complete cache type.  This header
 * keeps only the protocol function declarations. */
#include "arts/runtime_types.h"
#include "arts/utils/shared.h" /* arts_shared_ptr_t */

#include <assert.h>

/*--- A descriptor's token and the counts an open item holds on it ---------
 * A token is the descriptor's address on the rank that issued it; only that
 * rank turns it back into a pointer, which the count an open item holds keeps
 * valid (the contract below and the destroy round's, further on).  A take is
 * a relaxed increment made before the send whose answer drops it.  FLUSH uses
 * the home token only for the destroy round. */
static inline uint64_t arts_db_token(struct arts_db_s *db) {
  return (uint64_t)(uintptr_t)db;
}
static inline struct arts_db_s *arts_db_from_token(uint64_t token,
                                                   arts_guid_t db_guid) {
  struct arts_db_s *db = (struct arts_db_s *)(uintptr_t)token;
  assert(db != NULL && db->cache.db_guid == db_guid &&
         "an answer's token names the block its request was for");
  (void)db_guid;
  return db;
}
static inline void arts_db_axis_take(struct arts_db_s *db) {
  (void)arts_shared_copy(db->self_cb);
}
/* Drops n counts.  With none to drop it reads nothing: a caller that closed
 * no axis may hold no count on db any more. */
static inline void arts_db_axis_drop(struct arts_db_s *db, unsigned int n) {
  if (n == 0u) {
    return;
  }
  arts_shared_ptr_t cb = db->self_cb;
  while (n-- != 0u) {
    arts_shared_ptr_t h = cb;
    arts_shared_release(&h);
  }
}

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
/*--- Request axes and their answer tokens ----------------------------------
 * A rank has at most one request out per axis of a block -- the read request,
 * the write request and, on VAL and INV, the publish flight -- and each open
 * axis owns one count on the requester's descriptor.  The CAS that opens the
 * axis takes it, after it commits and before the request leaves; whichever
 * frame commits a transition that closes the axis drops it at its own end,
 * after its last access: the answer (on EXCL·RETAIN the owner's answer to its
 * own forwarded read request included) or, for an axis a cut shutdown left
 * open on a descriptor still installed at teardown, the teardown sweep
 * (arts_db_sweep_open_items, in a sanitizer build, once the other runtime
 * threads have stopped); a descriptor retired with an axis open keeps that
 * count to the process exit.
 * The count belongs to the axis, never to a message: a hop (a redirect,
 * INV·OWNER's bounce of a holder that shipped the write grant and the home's
 * hold of it until a CONFIRM, which carry the request's own landing and
 * token, EXCL·RETAIN's forward) or a flight's
 * relaunch leaves it where it is, and on VAL the answer that closes a window
 * and opens the next cohort's request keeps it for that request.
 *
 * The request names the descriptor as its token (protocol.h) and the answer
 * acts on it.  The count keeps the descriptor's memory, so the one question
 * is whether it was retired since, which its control block's tag answers: a
 * retire changes it (a cache's clears it, a home's stores its window tag),
 * and nothing restamps it to its key.  An answer that finds the
 * descriptor retired only ends its landing and drops the count, since a
 * teardown resumes nothing.  A rendezvous pairing context of an answer
 * borrows the count; its callback decides "retired" the same way, and its
 * discard never reads the descriptor.  The answers to a read request of VAL,
 * INV and EXCL (and their pairing callbacks; on EXCL·RETAIN also the owner's
 * answer to its own forwarded read request) are the exception: the destroy's
 * answer may wait for this request (arts_db_notice_defer, and EXCL·RETAIN's
 * arts_excl_notice_step), so each decides from the owed bit in the pre-image
 * of its own closing CAS on the word that holds the read axis, after it
 * installed or ended the request's landing (GONE, which moved no bytes, ends
 * it through the cookie it echoes; EXCL's landing is the stable buffer,
 * which nothing ends), and no tag decides; on owed it closes the request,
 * serves nothing, sends the destroy's answer (arts_send_db_notice_owed) and
 * drops the count, and what it installed is nothing anyone reads (EXCL·PURGE's
 * read grant never finds owed: the notice follows the home's zero counts,
 * which wait for that grant's return; EXCL·RETAIN's read answer then also
 * returns the grant's count at the home).  On EXCL, whose landing is the
 * descriptor's own stable buffer, an answer that finds it retired while its
 * bytes may still be in flight does not drop at once: the pairing context it
 * registers owns the count instead, and its callback, once the bytes have
 * landed (a read grant through its commit), or its discard drops it through
 * the descriptor, whose memory that count keeps.
 *
 * A round a rank starts for answers it waits on is an axis of that rank's
 * descriptor under the same rule, its messages carrying a token of that
 * descriptor (the INV round's round token, the others' home token): the INV
 * invalidation round, run by the home under HOME and by the rank that holds
 * the write grant under OWNER (taken just before its ack count is armed,
 * dropped by the ack that ends the round, after the round's finish), and, at
 * the home,
 * where the home revokes the write right, the transfer baton's tenure (taken
 * by the claim that lifts the baton off zero, carried across every pop of
 * the tenure, dropped by the put-down that ends it).  An answer to a round
 * that finds the home retired still takes the round's counting step on the
 * descriptor (an ack's decrement, a CONFIRM's put-down) and nothing else: it
 * finishes, serves, sends and resumes nothing, and the step that ends the
 * round drops its count.  EXCL·RETAIN's home holds no such count: its
 * migrations and read serves are counted in its lock word (w and r), and the
 * block's destroy marks that word, keeping its counts, so the home stays
 * installed until the counting step that takes the marked word to zero
 * counts retires it; an EXCL_CONFIRM, a RORET and a cancelled grant's answer
 * act through the home token on a descriptor their own unit keeps installed,
 * and decide on the word: on the marked word each takes its counting step
 * alone, and one whose CAS lands before the mark takes the live row (a
 * CONFIRM's actions, which can follow the retire another step makes, run
 * under a count of its own).  As for a request axis, the teardown sweep
 * drops the count of a round a cut shutdown left open on a home still
 * installed at teardown; on a retired home, which the retired-home registry
 * lists from its destroy round on, the teardown's retired-home sweep drops it
 * once the writes are shut out, as when the shutdown cuts a CONFIRM under HOME
 * that legally trails the home's teardown.
 *
 * Orders.  The take is a relaxed increment made before the send, so the
 * deliveries that cause the answer order it before the answer's acq_rel
 * decrement.  The window between the CAS that opens the axis and the take is
 * covered by the count the opener runs under (the slot's pin under the
 * acquire phase's or a drain's account, the releasing EDT's pin for a
 * flight) and,
 * beneath that count, by the install's hold in the control block's count.
 * The install's only retire is the home's teardown (on another rank,
 * the CACHE_DESTROY that teardown sends).  The request leaves only after the
 * take, and no legal destroy precedes the take, whatever serves the request's
 * waiters: an opener takes it inside the frame that holds its EDT back (the
 * acquire phase's +1-biased account or a drain's, the releasing EDT's own
 * frame for a flight), so that EDT can neither run nor release, and no
 * destroy can follow it, before the take and the send; and a request a closer
 * opens for the next cohort (VAL's next window, a flight's relaunch) carries
 * the count of the one it closes and takes none.  A home round's take runs
 * under the frame that starts the round: the request body whose claim lifts
 * the baton, the release body that runs the round, or a finisher, under the
 * count of the round it ends, for a round it re-arms.  The tag load is
 * relaxed: the descriptor stays valid either way, and a body that runs while
 * a retire is under way copes with it as one a lookup pinned before the
 * retire does. */
static inline bool arts_db_token_retired(struct arts_db_s *db,
                                         arts_guid_t db_guid) {
  return arts_shared_tag(db->self_cb) != (uint64_t)db_guid;
}
#endif /* VAL, INV, EXCL */

/*--- Self-sends -------------------------------------------------------------
 * A message whose target is this rank runs inline the body that, from the
 * wire, runs under the pin the dispatcher's resolution takes; here the
 * descriptor is the caller's own, and the block's name is never resolved
 * again.  On the home rank every descriptor a caller holds is the home's,
 * installed before any holder knew the name, so one that is no longer live
 * was retired by a destroy, which the program orders after every hold:
 * outside the destroy contract, and the self-send ends the run naming the
 * block and the message (arts_db_miss), as a wire message that finds no block
 * does.  A read request and a hop of one take the wire's rule instead, since a
 * read request is no hold: one a closer opens for the next cohort is sent
 * under no reader's acquire, so only that cohort's wait for the request's
 * answer orders the send before a legal destroy, and the rule does not rest
 * on what serves a cohort.  So a read request this rank sends itself
 * (arts_db_read_on_self) and VAL·OWNER's redirect of one to the home's own
 * rank, which finds the descriptor no longer live, are answered GONE to
 * their requester, inline when that is this rank, and judged by the
 * handler that judges the wire's GONE, which ends the request's landing
 * first (an EXCL request has none: its landing is the stable buffer):
 * readers parked on the request then end the run naming the block;
 * with none the request closes and sends the destroy's answer it owes (on
 * the home rank, consuming the home's own unit).
 *
 * A request's body can answer this rank's own request inline too, dropping
 * that request's count and running on after it, and the caller may be
 * running under that very count (VAL's answer that opens the next cohort's
 * request, a flight's relaunch).  So every self-sent request runs its body
 * under a count of its own, released once the body returns, which stands in
 * for that pin and leaves the body depending on nothing its caller holds: a
 * copy of the descriptor's control block while it is live
 * (arts_route_table_copy_live), which arts_db_on_self takes, and
 * arts_db_read_on_self for a read request.  The requests (GRANT_REQUEST,
 * SNAPSHOT_REQUEST, INV_REQUEST, EXCL_REQUEST, whose body can answer the
 * request inline: PURGE's grant, RETAIN's self-grant or the owner's answer to
 * its own read request) and a publish flight (its round can end inline, the
 * PUBLISH_ACK landing the flight whose count a relaunching caller runs under)
 * take it.  So does the EXCL·RETAIN home's FORWARD to itself as owner, a hop
 * whose wire entry pins the block by its resolution (a migrate to this rank can
 * grant the write turn and CONFIRM it inline, dropping the write request's
 * count).
 *
 * The new owner's CONFIRM to its own rank, an answer to the home's own
 * tenure, takes none: its body is reached through the home token and runs
 * under the tenure's count.  Under OWNER the CONFIRM_ACK it sends inline
 * drops the count of the write request its committing caller runs under, so
 * that caller sends the CONFIRM as its last access.  An EXCL_CONFIRM to its
 * own home takes none: its body never drops the write request's count its
 * callers run under (it runs its actions under a count of its own, and its
 * read drain can forward this rank's own read request back to it, whose
 * answer drops that request's count), and they drop it after it returns.  A
 * self-sent answer
 * (on EXCL also the PURGE home's grant, and the RETAIN home's FORWARD that
 * serves its own read request, which acts on the request's token as its wire
 * entry does) takes none: it drops its count as its last access, and its
 * caller runs under another count: a request's body under such a count, a
 * resolution's or a drain's; an answer frame that reaches it (an INV deliver
 * whose copy a round killed) under its own axis count.  The GONE that answers
 * a read request this rank sends itself is the one whose caller may run under
 * the count it drops: it is the last access of that request's sender, and
 * every caller of that sender makes the send its own last access.
 *
 * The bodies that drop no count their caller runs under borrow the caller's
 * descriptor once it was found live: a snapshot redirect (whose sender
 * answers GONE instead when it is not), and, through arts_db_self_live, the
 * home's GRANT_INVALIDATE to its own rank, whose holder body's last access is
 * the send of the ship its zero edge may make, to another rank: that ship's
 * CONFIRM may end the tenure the caller runs under, on another thread, after
 * the body is done with the descriptor.  An INV round's INVALIDATE and its
 * ack always go to another rank.
 * A DESTROY runs on the destroyer's own reference, checked the same way, and
 * resolves the name only when the destroyer held nothing
 * (arts_send_db_destroy).  EXCL·RETAIN's RECALL keeps a miss of its own: it
 * runs on the descriptor while it is live and on what a lookup finds
 * otherwise, and drops a miss, since a recall sent for a stale retainer bit
 * may trail the notice.  Its RO_RETURN runs on the descriptor its caller
 * holds, the home's, whatever its state (its callers, a recall body, a read
 * release, a read grant's answer and the owner's answer to its own read
 * request, run under a pin or a count no body drops; on the marked word its
 * body can retire the home and consume the round's retire unit). */

/* Run `body` on `db`, the descriptor the caller holds of a block this rank
 * sends a message to itself about, under a count of the call's own, released
 * after the body returns; `db` no longer live ends the run naming the block
 * and `what` (arts_db_miss).  `args` is the body's args struct.  The body's
 * call goes through ARTS_DB_ON_SELF_BODY (coherence.c). */
void arts_db_on_self(struct arts_db_s *db, const char *what,
                     void (*body)(void *db, void *args), void *args);

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
/* arts_db_on_self for a read request this rank sends itself, under the
 * request's count: `db` no longer live is answered GONE to this rank's own
 * request, inline (arts_send_db_gone), with the request's token and the
 * cookie of the landing it advertised (0: none). */
void arts_db_read_on_self(struct arts_db_s *db, const char *what,
                          void (*body)(void *db, void *args), void *args,
                          uint64_t token, uint64_t cookie);
#endif

/* The check of a self-send whose body borrows the caller's count: returns
 * when `db` is live, and ends the run naming the block and `what`
 * (arts_db_miss) otherwise. */
void arts_db_self_live(struct arts_db_s *db, const char *what);

/*--- Pending RW Treiber-stack lifecycle helpers --------------------------
 * The per-cache RW waiter chain belongs to the shared grant plane, so it
 * exists in every arm whose write right migrates: it parks same-node RW EDTs
 * that piggyback on an in-flight ownership round. */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
void arts_pending_rw_queue_init(arts_lf_stack_t *q);
/* Push a waiter (multi-producer).  Caller fills edt/slot before
 * calling.  Waiter must be heap-allocated; the stack takes ownership, and the
 * chain wake or destroy frees it. */
void arts_pending_rw_queue_push(arts_lf_stack_t *q,
                                struct arts_db_rw_waiter_s *w);
/* Destroy: free every queued waiter (single-threaded at teardown). */
void arts_pending_rw_queue_destroy(arts_lf_stack_t *q);
#endif /* shared grant plane */

/* Cache_s init kinds — selects how writer_count and the home struct get
 * initialized; the create that builds the descriptor installs its buffer. */
typedef enum {
  /* Home side, the home as the block's holder: a create on its home rank
   * (writer_count = the right plus the creator EDT's hold), or the arrival at
   * the home of another rank's create that takes no hold, whose seeded hold
   * is then collapsed to the idle owner.  Home struct with self as the
   * initial holder. */
  ARTS_DB_INIT_CREATOR_HOME = 0,
  /* Creator side, home != self, built by the create before it leaves for the
   * home: writer_count = the right plus the creator EDT's hold, no home
   * struct. */
  ARTS_DB_INIT_CREATOR_REMOTE,
  /* Home side, the arrival of an acquiring creator's create from another
   * rank: writer_count = 0, home struct with creator_rank as the initial
   * holder, on the roster. */
  ARTS_DB_INIT_HOME_RECV,
  /* Stub install by a dependence's first touch on a rank that is not the
   * block's home: no buffer, writer_count = 0. */
  ARTS_DB_INIT_STUB,
} arts_db_init_kind_t;

/* Initialize a coherence cache_s in place for db_guid.  The cache is
 * embedded by value as the first member of struct arts_db_s; the caller
 * allocates (and zeroes) the db_s and passes &db->cache.  Used by the create
 * (its home's descriptor, on the home rank, and an acquiring creator's on
 * another rank) and stub install on consumer ranks.  creator_rank: only
 * consulted when kind == ARTS_DB_INIT_HOME_RECV (the initial holder, which a
 * revoking home names in rw_holder).
 * Defined by each arm, around its own cache fields. */
void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank);

/* Cache_s destructor: drops the buffer slot's shared_ptr ref (the cb deleter
 * ends the buffer once the last in-flight acquirer releases) and tears down
 * home_s in place.
 * Called from arts_db_free.  Because the cache is embedded by value as the
 * first member of arts_db_s, the caller frees the wrapping db_s after this
 * routine returns (arts_db_descriptor_free) — it does NOT free the cache
 * separately.  Defined by each arm, around its own cache fields. */
void arts_db_cache_destructor(struct arts_db_cache_s *cache);

/*--- Acquire path --------------------------------------------------------
 *
 * Implements the 8-case dispatcher (is_home × is_owner × {RO, RW}, one body
 * per read source), the remote acquire helpers (GRANT_REQUEST for RW,
 * SNAPSHOT_REQUEST for RO), the GRANT/SNAPSHOT_RESPONSE-side drain routines,
 * and the OWNER first-touch cache_s allocation for foreign ranks.
 *
 * Result enum, returned by the remote acquire helpers
 * (arts_db_acquire_remote_ro / arts_db_acquire_remote_rw): OK means data was
 * resolved synchronously into the slot; PARK means the EDT was parked on the
 * coherence protocol and a later wake (SNAPSHOT_RESPONSE / GRANT / TRANSFER)
 * will deliver it.  The acquire handler itself (arts_handler_db_acquire, below)
 * is a void self-accounting body: a synchronous resolve calls
 * arts_db_acquire_resolved (count the dep + advance the RW cursor); a remote
 * request parks. */
typedef enum {
  ARTS_DB_ACQUIRE_OK = 0,
  ARTS_DB_ACQUIRE_PARK,
} arts_db_acquire_result_t;

/* The acquire's first touch of a remote-owned DB, into `slot`, the slot one
 * reservation of db_guid returned and found empty: installs a size-unknown
 * cache-only stub there, or, when another install got there first, returns
 * that occupant pinned instead (arts_route_table_install_or_get).  Never
 * NULL; the caller owns the returned handle. */
struct arts_route_item_s;
arts_shared_ptr_t
arts_db_cache_stub_install_into(struct arts_route_item_s *slot,
                                arts_guid_t db_guid);

/* The coherent acquire of one dep (per model).  item = the installed db_s;
 * args = arts_db_acquire_args_s {edt, db_guid, slot} (coherence/handlers.h).
 * Attempts the one dep's acquire (mode x ownership dispatch): a local hit
 * records its payload and calls arts_db_acquire_resolved, an in-frame serve
 * resolves the slot through the arm's resolver, anything else parks.  Called
 * only by the driver's acquire_one_dep.  The slot's subtype and descriptor
 * pin are in its acquire record before the call.
 *
 * A handler publishes the slot to its one resolver -- the RMW that links its
 * waiter, its push, or the send that names (edt, slot) -- or resolves it in
 * its own frame.  After that it touches neither the slot's acquire record nor
 * the EDT (its depv included): the resolver may already have accounted the
 * slot, and the EDT may have run.  It may keep using the descriptor it was
 * called with.  The frame that called it keeps the descriptor alive: the
 * acquire phase's own frame (its first pass and the walk, under the phase's
 * bias) or a resume drain, through the account it still owes, so the EDT
 * cannot run, and the record's pin stays, until the handler returns.  A
 * first-pass read's request leaves before anything can serve its slot, which
 * only its answer does. */
void arts_handler_db_acquire(void *item, void *args);

/* Decrement acquire_remaining; schedule the EDT if it reaches 0. Caller must
 * not touch the EDT afterward (it may have been scheduled + run). */
void arts_db_acquire_account(struct arts_edt_s *edt);

/* A dep the firing frame resolved locally (its acquire record written): if it
 * is serialized, advance the cursor, which is at it (the acquire loop, not
 * this call, fires the next one); hand the payload to the slots that alias it;
 * then count the dep down, which may schedule the EDT. */
void arts_db_acquire_resolved(struct arts_edt_s *edt, unsigned int slot);

/* An EDT acquires each distinct block ONCE: the owner slot asks an arm for it,
 * every other slot naming it is an alias that requests nothing and skips the
 * arm's release.  This hands the block's payload to those aliases — the same
 * address, a per-slot buffer ref and descriptor pin, one account each — and is
 * the ONLY place an alias is resolved, on every arm.  Call it from the owner's
 * one resolver, where its pointer becomes final, BEFORE accounting the owner
 * (that account may schedule the EDT, after which nothing may read its acquire
 * state); a NULL payload resolves the aliases to NULL, the value a block with
 * no bytes reads as.  One pass over the owner's list of aliases in the calling
 * frame: no dispatch, no recursion.
 *
 * The aliases copy the owner's record pin, which every owner carries
 * whatever its storage kind: an alias must never end with a buffer ref and no
 * descriptor pin (a release that cannot derive the buffer from the payload
 * address finds it through the descriptor), and a fresh lookup could miss
 * under a concurrent destroy while the payload is still alive under the
 * owner's own pin. */
void arts_db_fill_aliases(struct arts_edt_s *edt, unsigned int owner_slot);

/* Per-protocol classification used by the arts_db_acquire_all driver: returns
 * true for the dep modes whose acquire can wait for what another EDT holds
 * until that EDT releases it, which the engine must therefore fire in one
 * global GUID order, so that no cycle of EDTs each holding what the next
 * waits for can form.  A mode stays off that walk only while its acquire
 * waits for nothing an EDT that is itself waiting for an acquire can hold
 * back: messages in flight, and answers a home or a holder gives without
 * waiting for such an EDT.
 * DB_MODE_SCALAR and DB_MODE_NULL acquire nothing and are never serialized.
 * Defined in each arm's own read-source TU. */
bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode);

/*--- Release path --------------------------------------------------------
 *
 * Each arm defines its own RW release.  Under VAL and INV it is two steps in
 * sequence.  The write half, which on a run of one rank does nothing (no
 * other rank asks for a version there and no round has a target), bumps the
 * buffer's version and, where the arm has an answer to await, opens a record
 * in the releasing EDT's queue, whose answer's unit runs what follows —
 * VAL·HOME publishes the payload to the home from any other rank; INV runs
 * the release's invalidation round: under HOME the publish asks the home for
 * it, carrying the payload from a rank other than the home, and under OWNER
 * the rank that holds the write grant runs it on its own cache, its finish
 * taking the record's unit, unless the write half finds no copy left to retire
 * and nothing of its EDT open: then it is complete, with no round and no
 * record.  Then the retention's count-dropping edge: the last writer of a
 * revoked grant ships it to the target the round named, and a voluntarily
 * returned grant goes back to the home, riding the publish where there is one.
 * arts_db_publish_rw and arts_db_publish_created run the write half alone, so
 * the write right stays on the rank. */

/* Release a RW acquire taken as a DEPENDENCE.  payload is the releasing EDT's
 * pointer into its hold; arms whose release does not move the EDT's own bytes
 * ignore it, and an arm that does has nothing to move when it is NULL. */
void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload);

/* Release the hold a CREATE took.  A separate entry point because the two are
 * statically distinct callers, not two readings of one pointer: a creating
 * EDT's bytes are wherever the arm put them at create time, while a
 * dependence's are the ones the acquire resolved.  Defined once per protocol
 * TU beside arts_db_release_rw. */
void arts_db_release_created(struct arts_db_cache_s *cache);

/* The write half of arts_db_release_rw with the hold kept: what the arm's
 * write release does before its count-dropping edge, and nothing else.  The
 * caller holds the block for writing on this rank through a dependence;
 * payload is its pointer into the hold, as for arts_db_release_rw.  Takes no
 * hand-back claim and reaches no count edge, so the write right stays where
 * it is and the caller's bytes and pointer stay valid.  Returns without
 * waiting for another rank, as the release's write half does. */
void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload);

/* The same for the hold a create took.  An arm that would hand a creator's
 * storage back at its release keeps it here. */
void arts_db_publish_created(struct arts_db_cache_s *cache);

/* Release a read hold: an RO acquire taken as a dependence, or a write hold
 * (a dependence's or a create's) that arts_db_downgrade_release turned into one
 * after arts_db_join_read counted it.  An arm whose read hold keeps protocol
 * state (EXCL's read count) drops it here; on the others it does nothing.  Any
 * buffer ref is the caller's to drop. */
void arts_db_release_ro(struct arts_db_cache_s *cache);

/* Count the caller as a reader of the write turn its own write hold keeps
 * open on this rank, before that hold's write release, so the read hold a
 * downgrade leaves is the one an RO acquisition joining the turn would have
 * made and arts_db_release_ro ends it.  Nothing is sent and nobody is woken.
 * An arm whose read hold is the EDT's buffer ref alone counts nothing.  The
 * caller holds the block for writing on this rank. */
void arts_db_join_read(struct arts_db_cache_s *cache);

/* ===== Shared coherence services (defined in coherence.c) ============
 * Model TUs (and the retention TU) call back into these model-agnostic
 * helpers.  These are the genuinely shared coherence internals the per-model
 * handler bodies reuse; they carry no model #ifdef. */

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* The publish to the DB's home of a write half, on a cell of the HOME read
 * source, whose write halves are records in the releasing EDT's queue: the
 * frame opens its record in the calling EDT's queue (edt_queue.h), pins the
 * block's descriptor for it, registers its waiter on the cache's publish
 * flight, claims or joins the flight, drops its own unit and returns.  At
 * most one publish is in flight per (DB, rank), a payload flight ships the
 * cache buffer's CURRENT bytes under its current version, and releases that
 * land mid-flight coalesce into at most one trailing flight.  The EDT's later
 * synchronizing operations and its later operations on the block wait behind
 * the record until an acknowledged publish covers `version` and, for a
 * claimer, its own flight is acknowledged; the thread whose unit closes that
 * phase then runs, when `edge`, the release's count-dropping edge with
 * whatever ship or hand-back it owes (arts_db_grant_release_acked), and, once
 * the record's last phase has ended, the operations parked behind the record.
 * `hand_back` is a release's won hand-back claim
 * (arts_db_grant_release_claim): it rides the flight this call claims, or,
 * when the call joined another flight, leaves on its own once that phase
 * ended, as the record's next phase.  A credit-less claimer's announce is
 * answered by a CTS; whichever of the CTS's unit and the frame's own drop on
 * the record's CTS counter reads the counter's zero runs
 * arts_db_publish_cleared: the PUT and the commit leg.  The caller holds the
 * block's descriptor across the call and calls from an EDT's body or end, or
 * from its queued operation at its turn. */
#ifdef ARTS_READ_SOURCE_HOME
void arts_db_publish_cut(struct arts_db_cache_s *cache, uint64_t version,
                         bool edge, bool hand_back);
void arts_db_publish_cleared(struct arts_cut_s *cut);
#endif
#ifdef ARTS_DEBUG_INJECTION
#ifdef ARTS_READ_SOURCE_HOME
/* The steps of a block's publish flight, each reported by the thread that
 * takes it:
 *   PUSHED      a write half pushed its waiter and has not looked at the
 *               flight word (`last`: its release won the hand-back claim)
 *   ACK         a flight's acknowledgement entered its handler, before its
 *               drain
 *   LOOKED      that handler sorted the waiters a drain took into covered
 *               and parked, before its landing CAS or its relaunch
 *   LANDED      that handler landed the flight
 *   RELAUNCHED  that handler's relaunch left
 * The handler takes the covered waiters' units after LANDED or RELAUNCHED,
 * and PUSHED is reported by whichever thread runs the write half: the EDT's
 * worker at the call, or the thread advancing its queue, a progress thread
 * included, at its turn.
 * `version` is the pushed waiter's (PUSHED) or the acknowledged flight's. */
enum arts_db_publish_step_e {
  ARTS_DB_PUBLISH_STEP_PUSHED,
  ARTS_DB_PUBLISH_STEP_ACK,
  ARTS_DB_PUBLISH_STEP_LOOKED,
  ARTS_DB_PUBLISH_STEP_LANDED,
  ARTS_DB_PUBLISH_STEP_RELAUNCHED,
};
/* Called at each step with the block's GUID.  NULL unless a test sets it,
 * before the runtime starts, to order a flight's steps against each other:
 * no lock is held, and the hook may hold its thread but where stated.  On
 * the block's home rank under INV a flight's acknowledgement, from ACK on,
 * runs under the block's invalidation round, on the thread that finishes the
 * round: when the round has no copy to retire, the thread that ran it (a
 * releasing worker's own call, which may be running another EDT's write
 * half at its turn; another writer's call whose held round took the pushed
 * entry; a progress thread that held the round for another rank's publish,
 * or for an earlier round's last ack, and took it), whose finish closes
 * other EDTs' records; else the progress thread that handles the round's
 * last ack.  A release that meets the held round pushes its entry and
 * returns, so a hold there delays only the round's later entries and, on a
 * progress thread, the messages behind it in that thread's batch.  It never
 * calls the runtime for that block. */
extern void (*arts_db_publish_step_hook)(arts_guid_t db, unsigned int step,
                                         uint64_t version, bool last);
#endif
#if defined(ARTS_VALIDITY_INV)
/* Called by an INVALIDATE's handler with the block's GUID before the
 * handler's transition of the reader word, holding no lock and no
 * completion-queue token.  NULL unless a test sets it, before the runtime
 * starts.  It may hold its thread, which delays only the messages behind the
 * INVALIDATE in that progress thread's batch, and it never calls the
 * runtime. */
extern void (*arts_db_inv_invalidate_hook)(arts_guid_t db);
#endif
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The steps of a block's reader list and round under OWNER, each reported by
 * the thread that takes it:
 *   REDIRECT_IN    a holder's redirect handler entered, the reader's bit not
 *                  yet set
 *   REDIRECT       that handler set the reader's bit and has not loaded its
 *                  writer count
 *   BOUNCED        that load read 0, and the bounce has not left
 *   HELD           the home pushed a bounce on its held list
 *   DRAINED        a drain of the held list (the CONFIRM's, or the re-check
 *                  of the frame that pushed it) took a read and has not
 *                  redirected it
 *   STALE          the home redirected at once a bounce of an earlier tenure
 *   ROUND_CLAIMED  a write half claimed its rank's round, before the run
 *   ROUND_PUSHED   a write half pushed its entry on its rank's held round
 *   SHIPPED        a ship exchanged its rank's list into the trailer, before
 *                  its GRANT_RESPONSE leaves
 *   SERVE          a holder's redirect handler found the right here and has not
 *                  loaded the buffer
 * Called holding no lock and no completion-queue token.  NULL unless a test
 * sets it, before the runtime starts; it never calls the runtime.  It may
 * hold its thread at REDIRECT_IN, REDIRECT, SERVE, BOUNCED and ROUND_CLAIMED
 * alone:
 * a held progress thread delays the messages behind the held one in its
 * batch, and a held write half the round's later entries. */
enum arts_db_inv_list_step_e {
  ARTS_DB_INV_LIST_STEP_REDIRECT_IN,
  ARTS_DB_INV_LIST_STEP_REDIRECT,
  ARTS_DB_INV_LIST_STEP_BOUNCED,
  ARTS_DB_INV_LIST_STEP_HELD,
  ARTS_DB_INV_LIST_STEP_DRAINED,
  ARTS_DB_INV_LIST_STEP_STALE,
  ARTS_DB_INV_LIST_STEP_ROUND_CLAIMED,
  ARTS_DB_INV_LIST_STEP_ROUND_PUSHED,
  ARTS_DB_INV_LIST_STEP_SHIPPED,
  ARTS_DB_INV_LIST_STEP_SERVE,
};
extern void (*arts_db_inv_list_step_hook)(arts_guid_t db, unsigned int step);
#define ARTS_DB_INV_LIST_STEP(db, step)                                        \
  do {                                                                         \
    if (arts_db_inv_list_step_hook != NULL) {                                  \
      arts_db_inv_list_step_hook((db), ARTS_DB_INV_LIST_STEP_##step);          \
    }                                                                          \
  } while (0)
#else
#define ARTS_DB_INV_LIST_STEP(db, step) ((void)0)
#endif
/* The steps of a block's write axis on this rank, each reported by the
 * thread that takes it:
 *   REFUSED   the write acquire found no word it may join and its waiter is
 *             not yet pushed (the acquiring thread, inside its walk)
 *   ASKED     the write axis's winner, its re-test refused, committed a
 *             request that has not left yet
 *   TAKEN     a grant's drain took the waiters and its re-arm's loop is done,
 *             before the drain adds their holds (`value`: the merged chain's
 *             length)
 *   SERVED    the write axis's winner, its re-test positive, woke the waiters
 *             it took (`value`: how many)
 *   UNSERVED  the write axis's winner's re-test refused, before its commit:
 *             the winner holds the axis open
 *   ACCEPTED  (PURGE) the home's tail accepted a hand-back: possession is set
 *             and the acceptance's fence passed, before the tail's serve
 *             looks at its queue (the thread that consumed the latch: the
 *             hand-back's arrival or a holder of the serving baton, a
 *             progress thread or a home worker)
 *   CLOSED    the write axis's winner, an acquire's or an opener's, met a
 *             closed word in its re-test, before it gives the axis back
 *   NOTED     (RETAIN) an order's next owner is stored on this rank and its
 *             CAS of the word is still to come (`value`: the order's number)
 *   KEPT      (RETAIN) the home stored an order that came back and has not
 *             read the name again (`value`: its number)
 *   OWN_FRONT (PURGE) the home's tail found the home's own request at its
 *             queue's front and the right at the home, before it takes a hold
 *   REMOTE_FRONT (PURGE) the same with another rank's request, before the tail
 *             takes the right (`value`: the rank)
 * `value` is 0 where none is named. */
enum arts_db_grant_step_e {
  ARTS_DB_GRANT_STEP_REFUSED,
  ARTS_DB_GRANT_STEP_ASKED,
  ARTS_DB_GRANT_STEP_TAKEN,
  ARTS_DB_GRANT_STEP_SERVED,
  ARTS_DB_GRANT_STEP_UNSERVED,
  ARTS_DB_GRANT_STEP_ACCEPTED,
  ARTS_DB_GRANT_STEP_CLOSED,
  ARTS_DB_GRANT_STEP_OWN_FRONT,
  ARTS_DB_GRANT_STEP_NOTED,
  ARTS_DB_GRANT_STEP_KEPT,
  ARTS_DB_GRANT_STEP_REMOTE_FRONT,
};
/* Called at each step with the block's GUID, holding no lock and no
 * completion-queue token.  NULL unless a test sets it, before the runtime
 * starts; it never calls the runtime.  It may hold its thread at REFUSED, at
 * UNSERVED, at CLOSED, at OWN_FRONT, at REMOTE_FRONT, at NOTED and at KEPT
 * alone, and whether that is safe is the caller's to establish.  At the first
 * three: a worker running an EDT body that readied the walk, at the walk's
 * first dependence, never a progress thread, never with an earlier dependence
 * of the walk held, never inside the PURGE home's tail.  At OWN_FRONT and
 * REMOTE_FRONT the thread is that tail, held with its baton, and at NOTED and
 * KEPT an order's handler: nothing the hold waits for may need it.  At UNSERVED
 * and at CLOSED the rank's write axis stays open while the thread is held,
 * which blocks no thread: a pusher whose claim meets the open axis parks and
 * returns at once, no grant can come while no request of the rank is out, and a
 * hand-back's acceptance never reads the axis. */
extern void (*arts_db_grant_step_hook)(arts_guid_t db, unsigned int step,
                                       uint64_t value);
#define ARTS_DB_GRANT_STEP(db, step, value)                                    \
  do {                                                                         \
    if (arts_db_grant_step_hook != NULL) {                                     \
      arts_db_grant_step_hook((db), ARTS_DB_GRANT_STEP_##step, (value));       \
    }                                                                          \
  } while (0)
#else
#define ARTS_DB_GRANT_STEP(db, step, value) ((void)0)
#define ARTS_DB_INV_LIST_STEP(db, step) ((void)0)
#endif
#endif

#ifdef ARTS_DEBUG_TEARDOWN
/* What the walk below exempts: the EDTs that called the rank's end, which
 * never return, and the descriptors they hold.  An exempt EDT is not counted
 * as admitted, and an exempt descriptor's rows judge it as after a shutdown
 * that left work undone. */
struct arts_teardown_exempt_s {
  const struct arts_edt_s *const *edts;
  unsigned int edt_count;
  const struct arts_db_s *const *dbs;
  unsigned int db_count;
};

/* Debug-only one-shot teardown-time invariant check over every live DB (see
 * the definition): once every other runtime thread has stopped, prints
 * QUIESCENCE-DEBUG markers for states the protocol can never leave behind
 * and, after a shutdown that abandoned no work, for residues a quiescent run
 * must not leave either.  ab_queued is how many runnable EDTs the shutdown left
 * in the deques and the workers' queues, and ab_ops how many entries of EDTs'
 * queues it left linked and not retired (edt_queue.h); other_viol counts the
 * unreachable states the caller found outside the block walk, which the summary
 * adds to its own.  Its body is empty below ARTS_LOG_LEVEL DEBUG: the walk
 * exists only where its messages do. */
void arts_db_debug_quiescence_check(const struct arts_teardown_exempt_s *ex,
                                    unsigned int ab_queued, unsigned int ab_ops,
                                    unsigned int other_viol);
#endif /* ARTS_DEBUG_TEARDOWN */

/* The teardown sweep's per-arm rows, run once for each coherent descriptor it
 * retires, after every other runtime thread stopped and while the install's
 * count is still held, so none of the rows' releases is the last.  An item the
 * shutdown left open (a request or round whose answer it cut, or, on
 * EXCL·PURGE in rank memory, a landing-less release's continuation whose CTS
 * it cut) that owns a count of `cb`, the descriptor's own cb, would have
 * dropped it with that answer; the rows drop it, one release per such item,
 * and a continuation's buffer reference with it.  An arm whose open
 * items own none has no row.  A descriptor retired before the sweep is not
 * among them: its request axes keep their counts to the process exit, and so
 * does a non-home rank's armed round under INV·OWNER, while a home's rounds,
 * its own armed round included, are the retired-home sweep's (below). */
void arts_db_sweep_open_items(struct arts_db_s *db, arts_shared_ptr_t cb);

#if !defined(ARTS_VALIDITY_FLUSH)
/* The home's rows of the sweep: how many rounds the home started and has not
 * ended (an armed INV round, a held {VAL,INV}·RETAIN baton), each owning one
 * count of the home's descriptor; under INV·OWNER, whose round runs at the
 * rank that holds the
 * write grant, an armed round of this rank, home or not, owning one count of
 * this rank's descriptor.  On a cache-only stub only that round is counted.
 * EXCL has no row: its homes count their requests in the lock word.  Read
 * relaxed, after every other thread stopped. */
unsigned int arts_db_home_open_rows(struct arts_db_s *db);
#endif

/*--- The home's destroy round ----------------------------------------------
 * A destroy's frame, under the count it runs under, begins one round on the
 * home (arts_db_destroy_begin): one CAS of destroy_round.due that sets begun
 * with the units the frame owes from the start, its own (on EXCL·RETAIN also
 * one for the home's retire, which the counting step that takes the marked
 * word to zero counts consumes after that retire).  A begin that finds begun
 * set, the round open or ended, fails and starts nothing, so one destroy of a
 * block begins its round; the frame of a failed begin does nothing on VAL,
 * INV and FLUSH, never has one on EXCL·PURGE (its teardown has one claimant,
 * the step that reaches the marked word's zero edge) and ends the run on
 * EXCL·RETAIN (arts_db_destroy_second).  The winner takes one count of the
 * descriptor for the round and lists the home in the retired-home registry.
 * The home's retire is a step of its own (arts_db_destroy_retire), taken by
 * the frame right after its begin and on EXCL·RETAIN by the counting step
 * that takes the marked word to zero counts.  For each remote rank of the
 * arm's own roster the frame charges one unit (arts_db_destroy_charge) before
 * it sends that rank its CACHE_DESTROY, which carries the home's token; its
 * own finish (arts_db_destroy_finish) consumes its unit.  Each rank answers
 * its notice once, whether its lookup hit or missed, and the answer consumes
 * one unit through the token, after the arm's step for what the notice
 * cancelled (EXCL·RETAIN's read grant: its step on the marked word's r, which
 * the home's own cancelled grant takes in the frame).  A rank whose read
 * request for the block is out answers only
 * when that request closes (arts_db_notice_defer; EXCL·RETAIN's
 * arts_excl_notice_step).  Under the OWNER read source (VAL, INV and
 * EXCL·RETAIN) the home rank's own read request can be out too, and the home
 * tells its own rank nothing: the frame charges one more unit before its
 * first notice and either defers it to that request's closer, which consumes
 * it with the finish, or consumes it at once.  (EXCL·PURGE's home rank sends
 * its read request inline from its opener's frame, and the home counts it
 * until its read grant is returned, so none is out at its teardown.)  Only
 * these steps write due while the runtime runs; each but the begin is an
 * acq_rel RMW, so the one that takes the units from 1 to 0 reads every
 * earlier one, and that step alone ends the round: it removes the home from
 * its route slot (the install's count goes with it, and what parked on the
 * slot is sent on by its own name), drops the round's count, the
 * descriptor's last use through the round, gives the name back and leaves
 * begun set.  A step that leaves units above zero does not touch the
 * descriptor again: an answer may consume the last unit at once, on another
 * thread.  The descriptor's last count, the round's or another's (a dispatch
 * pin, a home round's), runs its destructor, which releases its buffer.  A
 * run cut with a round open keeps the descriptor, in its route slot: the
 * teardown's retired-home sweep takes it from the slot and closes the round
 * once the writes are shut out, and nothing else does.
 *
 * Settle counts (ARTS_DEBUG_LANDING_BALANCE): the rounds this rank started,
 * monotone, and those not yet ended.  A winning begin adds one to the
 * outstanding count (relaxed) and then one to the started count (release);
 * the round's end, after its count is dropped, takes one from the outstanding
 * count (release).  A reader that acquire-loads the started count at a value
 * it expects and then acquire-loads the outstanding count at zero has seen
 * those rounds end. */
bool arts_db_destroy_begin(struct arts_db_s *db, uint32_t units);
/* The home's retire, under a count the caller holds: its control block's tag
 * set to its window tag (arts_route_window_tag), so no lookup finds it, no
 * handle of it is live and every answer on it reads it retired, while it stays
 * the value of its route slot until the round's end removes it.  Returns
 * whether the home was live in its slot until this call. */
bool arts_db_destroy_retire(struct arts_db_s *db);
uint64_t arts_db_destroy_charge(struct arts_db_s *db);
void arts_db_destroy_finish(struct arts_db_s *db);
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
/* A second destroy of one block ends the run naming the block. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_db_destroy_second(arts_guid_t db_guid);
#endif
/* A full home's round fields at construction: no round, no registry node. */
void arts_db_destroy_round_init(struct arts_db_s *db);
#ifdef ARTS_DEBUG_LANDING_BALANCE
uint64_t arts_db_destroy_rounds_started(void);
int64_t arts_db_destroy_rounds_outstanding(void);
#endif

/* The retired-home sweep's per-home step, once every other thread stopped and
 * the writes are shut out: it reads due, the home's rows and its cb first,
 * then closes a round left open (units > 0: the home taken out of its route
 * slot, which keeps it until the round's end, and a failed take ends the run;
 * one round, its units cut, the units cleared with begun kept, the slot's
 * count and the round's count dropped and the outstanding count debited
 * once) and drops one count for each home row still armed (tenure pins).
 * Any of those drops can be the descriptor's last.  Its counts are added to
 * *acc; cut_units sums the units of every round the rank's sweep closed, each
 * up to the rank count, so it is 64 bits wide. */
struct arts_db_retired_sweep_s {
  unsigned int rounds;
  uint64_t cut_units;
  unsigned int tenure_pins;
};
void arts_db_retired_home_sweep(struct arts_db_s *db,
                                struct arts_db_retired_sweep_s *acc);

#ifdef ARTS_RETIRED_HOME_REGISTRY
/* The retired-home registry: per runtime thread, the homes whose destroy
 * round that thread started (one node each, linked by the winning frame
 * before its first notice), so a home a cut run left retired stays reachable:
 * the teardown's retired-home sweep finds it, and without the teardown a leak
 * checker sees it reachable.  The descriptor's destructor clears its node (its
 * last access to it); the list's own thread frees cleared nodes when it next
 * links one, or at the prune entry.  init allocates the lists before any
 * runtime thread exists (a harness calls it with one thread). */
void arts_db_retired_home_registry_init(unsigned int threads);
/* The destructor's clear of a full home's node, if it has one. */
void arts_db_retired_home_clear(struct arts_db_s *db);
/* The calling thread's prune, now. */
void arts_db_retired_home_prune(void);
/* Thread `thread`'s list: its nodes, those that read cleared, and those not
 * cleared that list block `guid`'s home, told by the block's name each node
 * keeps: the probe never reads a listed descriptor, so its caller needs no
 * count of one.  A reader other than the list's own thread is ordered after
 * the links it reads. */
struct arts_db_retired_home_probe_s {
  unsigned int nodes;
  unsigned int cleared;
  unsigned int named;
};
struct arts_db_retired_home_probe_s
arts_db_retired_home_probe(unsigned int thread, arts_guid_t guid);
/* The teardown's walk over every list, once every other thread stopped: with
 * the writes shut out it runs the per-home step on each live node; otherwise
 * it drops nothing.  It reports the live nodes it found, what the steps
 * dropped, and the nodes left live (retained). */
struct arts_db_retired_walk_s {
  unsigned int live;
  struct arts_db_retired_sweep_s swept;
  unsigned int retained;
};
void arts_db_retired_home_walk(bool writes_shut_out,
                               struct arts_db_retired_walk_s *out);
/* After the transport's reclaim, whose discards may still have ended a
 * listed descriptor: frees every cleared node, and the lists themselves when
 * no node is left live. */
void arts_db_retired_home_registry_reclaim(void);
#endif

/* Take the EDT's strong buffer ref and return buf->data (NULL when no buffer is
 * installed).  Used by the per-protocol acquire bodies. */
void *arts_db_acquire_local(struct arts_db_cache_s *cache);

/* PARK the (edt, slot) read on the cache's combining window, which sends at
 * most one SNAPSHOT_REQUEST per cache at a time.  Used by the VAL acquire
 * bodies. */
#if defined(ARTS_VALIDITY_VAL)
arts_db_acquire_result_t
arts_db_acquire_remote_ro(struct arts_db_cache_s *cache, struct arts_edt_s *edt,
                          unsigned int slot);
#endif

/* The one resolution of an owner slot the EDT's acquire phase handed to an
 * arm, by the frame that fired it or the one frame a plane's take hands its
 * waiter to.  Whether the slot also holds up the EDT's SERIALIZED acquire walk
 * is read off the slot itself: a resolution of a serialized owner slot lets
 * the walk past it in the same frame — after the payload is published, before
 * the account that may schedule the EDT — and any other slot leaves the walk
 * where it stands.  The slot's descriptor pin, stored before the arm's handler
 * ran, keeps the descriptor alive.  A Debug build aborts on a second
 * resolution of the slot or one after the EDT's acquire phase ended; a wake
 * through a waiting entry runs the entry's ARTS_DEP_WAITER_CHECK first.
 *
 * arts_db_resolve_slot resolves to buf_h, which it CONSUMES (it becomes the
 * slot's hold; NULL resolves a block with no bytes): an arm that gives every
 * EDT a private copy passes that copy, and one whose slot can lose its buffer
 * the ref it found there. */
#if defined(ARTS_VALIDITY_FLUSH) || defined(ARTS_VALIDITY_INV)
void arts_db_resolve_slot(struct arts_edt_s *edt, unsigned int slot,
                          arts_shared_ptr_t buf_h);
#endif

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||               \
    defined(ARTS_VALIDITY_EXCL)
/* The cache-slot form of the resolution: the buffer is whatever this rank's
 * cache holds for the block, read through the descriptor the slot pins.  Used
 * by the in-frame serves, the drain paths and the response handlers of every
 * arm whose readers share the rank's own copy. */
void arts_db_resolve_slot_cached(struct arts_edt_s *edt, unsigned int slot);
#endif

#ifdef ARTS_VALIDITY_VAL
/* Response-terminal hook of the remote-read combining window, the window's
 * closing CAS, which decides from its own pre-image: with no answer owed it
 * resumes the window's cohort against the now-current buffer (nobody, once a
 * cover took it), then opens the next window for the readers parked since, or
 * closes the read axis; with the destroy's answer owed (the descriptor
 * retired) it closes the window and its chains, serving and opening nothing,
 * and sends that answer.  Call at every point the response path resumes the
 * on-wire requester, after any install; a call with no window out is fatal.
 * Returns whether the read axis closed (a re-armed window keeps it open),
 * whose count the caller then drops at its end. */
bool arts_db_ro_combine_on_terminal(struct arts_db_cache_s *cache);
/* GONE's closing CAS on the window: it closes the window and its chains;
 * readers parked on it end the run naming the block (arts_db_gone_parked),
 * and an answer the destroy owes is sent.  A call with no window out is
 * fatal.  The caller drops the read axis's count at its end. */
void arts_db_ro_gone(struct arts_db_cache_s *cache);
#endif

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||               \
    (defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE))
/* The step that may defer the destroy's answer, on a descriptor already
 * retired, under a count its caller holds: the notice at a caching rank,
 * after its retire, and the home rank's own destroy frame on the two OWNER
 * read sources of VAL and INV, after its retire and its charge of one more
 * unit.  It stores home_token in the descriptor, then decides in one step on
 * the word that holds the read axis: a read request out takes owed by a CAS,
 * which the closer of that request finds in its own CAS's pre-image and
 * answers (true: the answer and the token are the closer's, and the caller
 * neither answers nor touches the token again; the OWNER destroy frame goes
 * on with its roster under its own unit); no request out leaves the word as
 * it is (false: the caller answers now).  A call that finds an answer still
 * owed is fatal: a descriptor is told of its destroy once.  (EXCL·RETAIN's
 * step, which also cancels a read grant, is arts_excl_notice_step.) */
bool arts_db_notice_defer(struct arts_db_s *db, uint64_t home_token);
#endif

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
/* A read request answered GONE with readers parked on it: they wait for a
 * block that no longer exists, so the run ends naming the block. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void arts_db_gone_parked(arts_guid_t db_guid);
#endif

#if (defined(ARTS_VALIDITY_INV) || defined(ARTS_VALIDITY_EXCL)) &&             \
    defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
/* Adds n to the teardown's count of the destroy answers this rank deferred
 * to a read request and has not sent (coherence.c, the walk's information
 * line): +1 by the deferring step, -1 by the closer that sends the answer.
 * Relaxed: the walk reads it only after every other thread stopped. */
void arts_db_notice_answers_owed_add(int64_t n);
#endif

/* Shared cache_s construct/destruct sub-helpers.  The per-protocol
 * arts_db_cache_init / arts_db_cache_destructor wrap these, preserving the
 * exact order: protocol field-init runs BEFORE arts_db_cache_common_init on
 * construct; on destruct the wrapper runs arts_db_cache_common_destroy_pre
 * (buffer-NULL) → protocol field-destroy → arts_db_cache_common_destroy_post
 * (snapshot drain → home teardown).  Splitting the destruct into pre/post lets
 * the protocol field-destroy land between the buffer-NULL and the snapshot/home
 * teardown. */
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
void arts_db_cache_common_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                               uint64_t db_size, arts_db_init_kind_t kind,
                               unsigned int creator_rank);
void arts_db_cache_common_destroy_pre(struct arts_db_cache_s *cache);
void arts_db_cache_common_destroy_post(struct arts_db_cache_s *cache);
#endif

#ifdef ARTS_USE_CXL
/* Record this block's slot in a cache that has none; a cache that already
 * names a slot keeps it.  Every slot has one origin: the block's creator mints
 * it from the arena (before its create leaves when the home is another rank),
 * and every other rank learns it from the create or a grant.  True
 * when this call installed addr; false when the cache already named a slot or
 * addr is 0. */
bool arts_db_cxl_slot_record(struct arts_db_cache_s *cache, uint64_t addr);
/* Allocate a slot of db_size bytes out of the arena for a create whose home
 * is another rank, before its descriptor exists; 0 for a zero-size block,
 * which has none. */
uint64_t arts_db_cxl_slot_mint(uint64_t db_size);
/* Allocate out of the arena, for the size the cache DECLARES, and
 * record it.  False when the block is zero-size (db_size == 0) or
 * already carries a slot — in which case nothing was allocated.  The caller
 * must have recorded cache->db_size first, as the create's cache init does.
 * Only a create that MADE the block may call it, and only for
 * db_type == ARTS_DB — a kind that keeps no coherence state has no funnel to
 * read the slot.
 *
 * The slot is not written: a fresh slot's contents are unspecified until a
 * holder writes them. */
bool arts_db_cxl_slot_create(struct arts_db_cache_s *cache);
/* The slot this rank knows for the block, 0 when it knows none. */
static inline uint64_t
arts_db_cxl_slot_addr(const struct arts_db_cache_s *cache) {
  return atomic_load_explicit(&cache->cxl_addr, memory_order_acquire);
}
#endif /* ARTS_USE_CXL */

/* The arm's decision, at the arrival at the home of an acquiring creator's
 * create from another rank (arts_handler_db_create), whether the home holds a
 * buffer from the create: one the creator's first release lands in where the
 * home holds the canonical copy, none where the payload lives with its owner.
 * Defined once per protocol TU. */
void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size);

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* The write-request axis of the arm's request word, for the shared grant
 * plane.  claim: IDLE -> OPEN (true = won); the winner owns the OPEN, and
 * nothing else moves the axis until it commits or gives it back.
 * commit: OPEN -> SENT.  giveback: OPEN -> IDLE with nothing to ask for.
 * Either from any other state is fatal: the caller does not hold the OPEN.
 * clear: SENT -> IDLE where a grant's waiters are taken (under HOME the
 * commit's drain after the install and, under PURGE, the home's drain of
 * its own front, where nothing installs; under the OWNER read source the
 * CONFIRM_ACK); it serves no reader: the install's cover does
 * (arts_db_grant_cover).  The axis
 * counts: a commit's caller takes the write axis's before it sends the
 * request; clear closes it, and its count passes to the frame that runs the
 * grant. */
bool arts_db_rw_req_claim(struct arts_db_cache_s *cache);
void arts_db_rw_req_commit(struct arts_db_cache_s *cache);
void arts_db_rw_req_giveback(struct arts_db_cache_s *cache);
void arts_db_rw_req_clear(struct arts_db_cache_s *cache);

/* The home's teardown, run by the destroy: the destroy round's begin, then,
 * when that begin opened the round, the home's retire (the slot return) and
 * the round over the roster, so the block's CACHE_DESTROYs leave once. */
void arts_db_home_destroy_now(struct arts_db_s *db);

/* The parked-reader pool (struct arts_db_reader_pool_s, reader_pool.c).
 * alloc hands out an index the caller owns until it links the node; free
 * returns one owned node; free_chain returns a chain the caller owns, linked
 * head to tail through next, with one push; serve_chain wakes every node of a
 * chain a CAS took and then returns it.  destroy frees the storage, with no
 * thread left to touch the pool; a node still linked is freed, not woken. */
void arts_db_reader_pool_init(struct arts_db_reader_pool_s *p);
uint32_t arts_db_reader_alloc(struct arts_db_reader_pool_s *p);
struct arts_db_reader_node_s *
arts_db_reader_node(struct arts_db_reader_pool_s *p, uint32_t idx);
void arts_db_reader_free(struct arts_db_reader_pool_s *p, uint32_t idx);
void arts_db_reader_free_chain(struct arts_db_reader_pool_s *p, uint32_t head,
                               uint32_t tail);
void arts_db_reader_serve_chain(struct arts_db_reader_pool_s *p,
                                uint32_t head);
#ifdef ARTS_VALIDITY_INV
/* The same from `held`, on which each reader takes a ref of its own. */
void arts_db_reader_serve_chain_from(struct arts_db_reader_pool_s *p,
                                     uint32_t head, arts_shared_ptr_t held);
#endif
void arts_db_reader_pool_destroy(struct arts_db_reader_pool_s *p);
#endif

/* Retract whatever the create-time seed claimed about this rank holding a
 * READER copy of the block.  Called only where the create takes no hold
 * (ARTS_DB_PROP_NO_ACQUIRE), which is exactly where the claim is false: an
 * arm that seeds "the creator's copy is valid — it holds the bytes it is
 * about to write" is describing a creator that was given storage, and a
 * create that acquires nothing is given none.  Left standing, the claim
 * answers this rank's own reads from a copy it never had.  A no-op on every
 * arm whose reader plane keeps no durable copy claim. */
void arts_db_create_retract_creator_copy(struct arts_db_s *db);


#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* Single-owner ownership machinery shared by every grant-bearing arm (VAL,
 * INV) (defined in coherence/grant.c).  Called by the HOME/OWNER
 * arts_handler_db_acquire bodies; the RO-path predicate is the only divergence
 * between HOME and OWNER, so it stays inline in each protocol's handler.
 *
 * arts_db_acquire_remote_rw: the remote-RW acquire path.  Pushes a
 * pending_rw waiter and drives the stack — returns PARK. */
arts_db_acquire_result_t
arts_db_acquire_remote_rw(struct arts_db_cache_s *cache, struct arts_edt_s *edt,
                          unsigned int slot);

/* The write turn's test and its hold in one CAS: false on a word no writer
 * may join, which *refused then holds. */
bool arts_db_grant_take_hold(struct arts_db_cache_s *cache,
                             unsigned int *refused);
/* Whether the right this rank has came without a request of its own: with an
 * EDT that moved here, or, on the home of a cell whose grants come back
 * unasked, by a hand-back.  Read after an acquire load of a word that shows the
 * right, by a frame whose rank has no request out, so no grant can bring
 * another. */
static inline bool
arts_db_right_came_unasked(const struct arts_db_cache_s *cache) {
#ifdef ARTS_RETENTION_PURGE
  return arts_guid_get_rank(cache->db_guid) == arts_global_rank_id ||
         atomic_load_explicit(&cache->right_moved, memory_order_relaxed) != 0u;
#else
  return (atomic_load_explicit(&cache->tenure, memory_order_relaxed) &
          ARTS_DB_TENURE_MOVED) != 0u;
#endif
}
/* The defensive entry guard of a write release and of a publish: true when the
 * word counts no writer, so there is nothing to drop. */
bool arts_db_grant_release_skip(struct arts_db_cache_s *cache);
/* The loop of the write axis's winner, alone: claims the axis and, while a
 * writer is parked, serves the parked on a joinable word, sends the one
 * GRANT_REQUEST on a word without the right, and on a closed one gives the axis
 * back and asks nobody.  The caller's write that made it look (a push, an
 * opening, an emptying of the word) is followed by a seq_cst fence before the
 * call. */
void arts_db_grant_drive(struct arts_db_cache_s *cache);
/* The hold of the one EDT that holds the block here for writing goes into
 * transit: one CAS from a sole word.  False: the word is as it was.  The
 * closer opens the word again or empties it. */
bool arts_db_grant_close(struct arts_db_cache_s *cache);
/* Takes ARTS_GRANT_CLOSED off, fences, drives the parked: the undo on the
 * rank that gives, the home's answer on the rank that takes.  Where an order
 * noted on the closed word names this rank itself, the right stays, in the
 * same step, and the rank's request is answered here (below). */
void arts_db_grant_reopen(struct arts_db_cache_s *cache);
#ifdef ARTS_RETENTION_PURGE
/* The opening's part at the home: a look at the queued requests, behind the
 * opening's fence (coherence/grant_purge.c). */
void arts_db_grant_opened(struct arts_db_cache_s *cache);
#endif
#ifndef ARTS_RETENTION_PURGE
#ifdef ARTS_READ_SOURCE_OWNER
/* What goes with the right from this rank, by a ship or with an EDT, once the
 * word is empty: INV's list of the ranks that have a copy, taken, with this
 * rank added; VAL's version map, with `buf`'s version as this rank's, empty
 * where `buf` is NULL.  Returns the bytes written at `out`, a multiple of 8, at
 * most arts_db_grant_trailer_max(). */
uint32_t arts_db_grant_trailer_max(void);
uint32_t arts_db_grant_trailer_compose(struct arts_db_cache_s *cache,
                                       const struct arts_db_buffer_s *buf,
                                       void *out);
#ifdef ARTS_VALIDITY_INV
/* The list that came with the right, `n` words, joins this rank's.  After the
 * install's step on the word, before the message whose answer lets the first
 * writer begin. */
void arts_db_grant_list_join(struct arts_db_cache_s *cache,
                             const uint64_t *words, unsigned int n);
#endif
#endif
/* This rank's own request came up at the home while the right is here: under
 * a hold of the frame, which it drops, the request's writers are woken on it
 * and its landing goes back.  The caller then ends the round and drops the
 * request's count. */
void arts_db_grant_wake_own(struct arts_db_cache_s *cache,
                            const struct arts_rdzv_landing_s *landing);
/* The home's order "hand the right on to X", standalone or on a CONFIRM_ACK.
 * On a word with the right: X another rank, or the word closed: noted, the
 * right goes with the last hold; X this rank: its writers are woken and the
 * home is told that the round is over (TURN_OVER).  On a word without the
 * right: back to the home.  On the home itself what follows from the order's
 * end runs here too, in a loop. */
struct arts_db_grant_invalidate_args_s;
void arts_db_grant_order(struct arts_db_s *db,
                         const struct arts_db_grant_invalidate_args_s *a);
/* MOVED's write of the name: a CAS that keeps the newer number.  The two calls
 * here are the name's writers after the init.  True: this call wrote it. */
bool arts_db_holder_advance(struct arts_db_s *db, unsigned int rank,
                            unsigned int number);
/* A CONFIRM's write of the name: only over the number before its own, so that
 * it can trail by any number of moves but whole turns of the number. */
bool arts_db_holder_confirm(struct arts_db_s *db, unsigned int rank,
                            unsigned int number);
/* After MOVED's write of the name, whether or not this frame's was the newer:
 * takes what is in the slot and sends it to the rank now named.  An order it
 * sends can end the tenure, so the caller has a count of the descriptor besides
 * the tenure's.  A CONFIRM has no such call: its message is itself the end of
 * the one order that is out, so the slot is empty. */
void arts_db_kept_order_drain(struct arts_db_s *db);
#endif

/* ===== Retention seams (coherence/grant_purge.c / grant_retain.c) =====
 * WHO initiates the grant's return is the retention's whole question, and
 * these points are where the two answers differ.  Under RETAIN the home
 * drives every hand-over (it revokes the current holder and the holder ships
 * onward), so the request arrival starts a round, the new owner's CONFIRM
 * names it as the holder the next revocation targets, the baton holder
 * advances or puts the baton down, and the count-dropping edges only ship when
 * a round has already named a target.  Under PURGE the holder gives the right
 * back at its own idle edge and the home hands it out from there, so the
 * request arrival only queues unless the home holds the right, the home's
 * own possession is its whole directory (no holder is named, no CONFIRM is
 * sent, and no round outlives the serve that grants it), and the
 * count-dropping edges are the return itself.
 *
 * arrived:      home-side GRANT_REQUEST tail, with the requester queued.
 * advance:      the baton holder's next step (RETAIN only): order the
 *               current holder to hand on to the next linked requester, or put
 *               the baton down.  `seen` is the claim count the caller looked
 *               behind: 1 for the claim that won it, and for a CONFIRM, which
 *               inherits the hold through the round's messages, a value it
 *               loaded with acquire before its own look; `looked` says the
 *               caller has just found no linked requester.  The put-down
 *               drops the tenure's count, so the caller touches nothing of
 *               the descriptor after this returns.
 * end_tenure:   the step of a round's last message on a home retired meanwhile
 *               (RETAIN only): the baton goes down with nothing popped, and
 *               the tenure's count goes last.
 * release_commit: the count-dropping edge of a writer's own release; the
 *               install's own hold is closed by commit_drain / commit_finish
 *               below.
 * Every one of them is called with the arm's own state already settled: the
 * release's publish has been acknowledged. */
void arts_db_grant_request_arrived(struct arts_db_cache_s *cache,
                                   struct arts_db_s *db,
                                   unsigned int requester);
#ifndef ARTS_RETENTION_PURGE
void arts_db_grant_advance(struct arts_db_cache_s *cache, struct arts_db_s *db,
                           bool looked, uint64_t seen);
void arts_db_grant_end_tenure(struct arts_db_s *db);
#endif
void arts_db_grant_release_commit(struct arts_db_cache_s *cache);
/* The install's drain, and what closes it.  Under RETAIN the commit keeps a
 * hold of its own across the walk and drops it at the end; under PURGE the
 * commit's hold BECOMES the waiters' holds in one step before any of them is
 * woken, so the last of them to release sees a word carrying exactly its own
 * hold and can hand the right back on its own publish.  commit_drain returns
 * how many waiters it woke and commit_finish is given that count: where the
 * hold became the waiters', at least one waiter must have taken it.
 * commit_drain closes the write axis; the commit drops its count once
 * commit_finish has returned. */
unsigned int arts_db_grant_commit_drain(struct arts_db_cache_s *cache);
void arts_db_grant_commit_finish(struct arts_db_cache_s *cache,
                                 unsigned int drained);
/* Chain primitives for a commit that counts before it wakes (grant_queue.c). */
arts_lf_link_t *arts_pending_rw_queue_take(arts_lf_stack_t *q);
/* Whether any waiter is parked (a snapshot: a push may land right after). */
bool arts_pending_rw_queue_pending(arts_lf_stack_t *q);
unsigned int arts_pending_rw_chain_count(arts_lf_link_t *chain);
/* A grant's arrival: take every waiter it serves and release the coalescing
 * flag, then merge into the chain every waiter its re-arm finds pushed after
 * the take, under the caller's hold, opening no request.  The caller counts
 * and wakes the returned chain.  It closes the write axis: the caller drops
 * that axis's count at its own end (arts_db_axis_drop). */
arts_lf_link_t *arts_db_grant_take_waiters(struct arts_db_cache_s *cache);
/* Hand every waiter of a taken chain to cb, then free it.  cb gets the waiter
 * itself, live for the call, and reads its EDT; this walk reads none. */
void arts_pending_rw_chain_wake(arts_lf_link_t *chain,
                                void (*cb)(const struct arts_db_rw_waiter_s *w,
                                           void *ctx),
                                void *ctx);
/* ===== The hand-back as a rider on the release's own publish =============
 * A release under HOME already sends the home its payload, and the home is
 * exactly who the write right goes back to — so the two travel together when
 * they can.  The home may take the right back only once every payload leg of
 * the holder's tenure has landed, and only the thread that claimed a flight
 * knows that its leg is the tenure's last.  So the hand-back has exactly one
 * discharger, the release that takes its rank's last hold, and it rides only
 * a flight that release claimed itself, never a relaunch.
 *
 * claim:  before the publish, and only where a hand-back is owed at all, take
 *         the whole write right in ONE attempt.  A single attempt on purpose:
 *         any other word means other writers are still live, and that release
 *         belongs to the ordinary count-dropping edge instead.  A won claim
 *         makes its caller the tenure's last writer, which must NOT run that
 *         edge and now owes the hand-back.
 * publish: the winner's publish (arts_db_publish_cut: every cell whose
 *         releases hand the right back queues its records) either claims the
 *         flight, whose commit leg then carries the hand-back, or joins a
 *         flight in the air, carrying nothing; either way its waiter's phase
 *         ends once an ACK covered its version.
 * acked: the continuation of the record's acknowledged phase, on whichever
 *         thread took its last unit, makes the choice, together with the
 *         count-dropping edge of a release that did not win the claim:
 *         nothing left when its own flight carried the hand-back; otherwise a
 *         hand-back that leaves on its own as its own message, with every leg
 *         of the tenure landed — the won claim's, or the one the edge owes at
 *         its idle edge — re-charges the record for its answer, a phase of its
 *         own.  Returns true when that answer is still owed: the record is no
 *         longer the caller's.
 * leg_landed: a payload leg's landing at the home, before its stamp.  The
 *         leg's rank holds the write right.
 * arrived: the home side of a hand-back, however it travelled.  `reply` is
 *         what the returner awaits — the standalone form's cut record, or
 *         the carried form's publish acknowledgement — and is sent by
 *         whoever APPLIES the hand-back, never on its arrival alone. */
bool arts_db_grant_release_claim(struct arts_db_cache_s *cache,
                                 bool will_publish);
bool arts_db_grant_release_acked(struct arts_db_cache_s *cache,
                                 struct arts_cut_s *cut);
void arts_db_grant_leg_landed(struct arts_db_s *db);
struct arts_db_grant_return_reply_s {
  uint64_t cut;     /* echoed verbatim */
  uint64_t token;   /* a carried publish's flight token (cut 0), else 0 */
  uint64_t version; /* the covering version of a carried publish, else 0 */
  bool ack;         /* the returner awaits a reply */
  bool credit;      /* the reply refills the returner's in-place credit */
};
void arts_db_grant_return_arrived(
    struct arts_db_s *db, unsigned int returner,
    const struct arts_db_grant_return_reply_s *reply);
/* The install's possession-setting transition: the right and the drain guard
 * in one step. */
void arts_db_grant_install(struct arts_db_cache_s *cache);
/* The cover: the readers parked on this rank's read request, served by the
 * write permission the caller just installed, from the copy that install put
 * in place.  The shared installs call it after the install and before the
 * first writer the grant serves is woken (under HOME before the commit's
 * drain, under OWNER before the CONFIRM whose answer wakes them), under the
 * install's hold and the write request's count: the grant cannot leave this
 * rank before the cover, so the copy it serves is still the newest, and a
 * reader ordered after a release of the tenure the grant opens finds the
 * word holding and does not park.  VAL defines it once, INV per read
 * source.  VAL: one CAS of the request word takes the window's cohort and
 * the readers parked for its next window and serves both chains; the window
 * stays out, covered, until its own answer, which then serves no one taken
 * here, or GONE closes it; a word with nobody on its chains is left
 * untouched, and a reader that read the permission before the install and
 * parks after this step is served by its own request, as it was before the
 * install, or by a later install's cover.  INV: one CAS of the reader word
 * takes the chain parked on the fetch out and serves it; the fetch stays out,
 * covered, until its reply, which then serves only the readers parked since,
 * or GONE closes it; a word with nobody parked is left untouched, and a
 * reader that read the permission before the install and parks after this
 * step joins or opens a fetch, and is served by its reply or by a later
 * install's cover.  Under the OWNER read source the cover comes before the
 * merge of the trailer that the grant brought, and a reader that reads the
 * install, confirmed or not, is a local hit. */
void arts_db_grant_cover(struct arts_db_cache_s *cache);
#endif /* shared grant plane */

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* arts_db_acquire_rw_local_fast: the case-2/6 RW local fast path.
 * CAS-increments writer_count "if joinable"; on success resolves slot `slot`
 * of `edt` (acquire_local) and returns true.  The CAS is the whole admission
 * test, not a commit behind one: writer_count carries "this rank holds
 * the grant" (not 0), "the home has published the directory flip"
 * (ARTS_GRANT_UNCONFIRMED clear) and "no hold is in transit"
 * (ARTS_GRANT_CLOSED clear), so callers must NOT pre-test any of them —
 * a separate load cannot be atomic with the take, and a grant lost and
 * re-granted in between would read like one never lost.  Returns false for a
 * count of 0 (no grant), an unconfirmed hold and a closed word alike, so the
 * caller falls through to arts_db_acquire_remote_rw, which parks. */
bool arts_db_acquire_rw_local_fast(struct arts_db_cache_s *cache,
                                   struct arts_edt_s *edt, unsigned int slot);

#endif /* shared grant plane */

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* GRANT drain: install the granted waiters — takes every pending_rw waiter,
 * those its re-arm finds pushed after the take included, and adds their holds
 * to writer_count in one step before waking any of them.  Called where a
 * write grant commits on this rank: the OWNER CONFIRM_ACK handler, RETAIN's
 * commit drain, and a PURGE home that serves its own request from the head of
 * its grant queue.  It closes the write axis (arts_db_grant_take_waiters):
 * the calling frame drops its count at its end. */
void arts_db_drain_pending_rw_after_grant(struct arts_db_cache_s *cache);
#endif /* shared grant plane */

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_COHERENCE_H */
