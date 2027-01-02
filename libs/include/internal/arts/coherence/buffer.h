/* SPDX-License-Identifier: Apache-2.0
 *
 * Buffer lifecycle for the coherence protocol.
 *
 * Each DB version is a separate arts_db_buffer_s wrapped in an
 * arts_shared_ptr_t (cb).  cache.buffer is the atomic slot; the slot holds the
 * "cache-hold" strong ref and every acquirer holds one more.  Every buffer is
 * drawn from the registered pool, and the deleter returns it there on the last
 * strong drop.
 *
 * Three primitives manage every buffer during a DB's lifetime:
 *
 *   arts_db_buf_acquire  — race-safe acquire.  arts_shared_slot_load returns
 *                          a caller-owned strong ref (keeping the buffer alive
 *                          against a concurrent destroy) or NULL if none is
 *                          installed.
 *   arts_db_buf_release  — drops one strong ref; the cb deleter ends the
 *                          buffer on the last drop.
 *   arts_db_buf_install  — version-conditional shared-ptr compare-exchange of a
 *                          new buffer at cache.buffer.  Stale installs
 *                          (old->version >= new_version) retreat and end the
 *                          new buffer; the slot drops its ref on the retired
 *                          buffer (its cb deleter ends it once the last
 *                          in-flight acquirer releases).
 *
 * Together these eliminate use-after-free without SMR / hazard pointers /
 * mutexes:
 *   - the cb keeps the buffer bytes valid for any in-flight acquirer even
 *     across a concurrent destroy, and the release path touches no cache
 *     whose storage could be gone: a buffer names no cache.
 *   - version monotonicity: the version stamp inside the buffer is monotonic
 *     per DB, so a reader observing the installed buffer necessarily observes a
 *     version >= its acquire-time version — exactly what the protocol promises.
 *
 * Convention: all shared-object access is via caller-owned cb handles
 * (lookup_* / _acquire → handle; release required). No raw no-ref peeks.
 */

#ifndef ARTS_COHERENCE_BUFFER_H
#define ARTS_COHERENCE_BUFFER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <assert.h>

#include "arts.h" /* arts_db_home */
#include "arts/coherence/coherence.h"
#include "arts/counter/counter.h" /* the held-bytes counters */
#include "arts/system/identity.h" /* arts_global_rank_id */
#include "arts/utils/shared.h"    /* arts_shared_ptr_t */

/* Add a buffer drawn for the block `db_guid` to the held payload bytes of
 * that block's class, on the calling thread's row; the thread that returns the
 * buffer takes it out on its own.  Whoever draws a buffer without naming a
 * cache (a detached buffer, a fresh landing) calls it before the buffer is
 * shared; a buffer drawn for a cache is counted by the draw.  A draw or a
 * return made by a thread that has no counter row is in no counter; none is
 * made before the record. */
static inline void arts_db_buf_held(struct arts_db_buffer_s *b,
                                    arts_guid_t db_guid) {
#if ARTS_DB_HELD_COUNTED
  assert(b->held_class == ARTS_DB_HELD_NONE);
  if (arts_db_home(db_guid) == arts_global_rank_id) {
    b->held_class = ARTS_DB_HELD_HOME;
    INCREMENT_BYTES_DB_HELD_HOME_BY(b->held_bytes);
  } else {
    b->held_class = ARTS_DB_HELD_COPY;
    INCREMENT_BYTES_DB_HELD_COPY_BY(b->held_bytes);
  }
#else
  (void)b;
  (void)db_guid;
#endif
}

/* A buffer installed in no slot, stamped version 0: its last drop returns it
 * to the registered pool.  The caller owns the one strong ref and reads the
 * buffer through *out. */
arts_shared_ptr_t arts_db_buf_detached(uint64_t db_size,
                                       struct arts_db_buffer_s **out);

/* Race-safe acquire: returns a caller-owned strong ref to the installed
 * buffer (keeping it alive against a concurrent destroy), or NULL if no
 * buffer is currently installed.  Recover the buffer via arts_shared_get;
 * release via arts_db_buf_release when done.
 *
 * When it can hand back NULL for a SIZED block: only before the block's
 * first use.  A rank that HOLDS the block — it took a hold, was granted
 * ownership, or had a copy delivered to it — is guaranteed storage, because
 * every path that establishes a hold has passed one of the
 * arts_db_buf_ensure points above.  So a release, a publish, or any other
 * step under a hold can treat NULL as "zero-sized block" alone.  In INV also
 * after an invalidation round retired this rank's copy (inv_copy_retire,
 * inv/engine.c): whoever decided from a right or a valid copy and then finds
 * NULL for a sized block has lost both since. */
arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache);

/* Drop a strong ref taken via acquire_buf.  On the last drop the cb deleter
 * ends the buffer.  Sets *h = NULL. */
void arts_db_buf_release(arts_shared_ptr_t *h);

/* Materialize this cache's payload buffer if it has none: db_size bytes at
 * version 1, whose contents are unspecified — nobody has written the block.
 * Returns whether this call installed it.
 *
 * Exists because a block created WITHOUT an acquire has no first user at
 * creation, so allocating its payload there would place it for a thread that
 * may never touch it.  The allocation is deferred to the first use instead,
 * and lands on the node of whichever thread that turns out to be.  Every
 * point that may BE that first use calls this before reading the buffer or
 * handing it out; it is a no-op everywhere else.  Of racing first users one
 * makes the buffer and the others sleep until it is there, so a caller holds
 * no lock an allocation needs.  Where a failed allocation does not end the
 * run, its caller returns with the slot empty, and those that waited try for
 * themselves.
 *
 * Only a rank ENTITLED to hold the block may call it: the caller must
 * already have established that its own copy is the one to answer from (it
 * is the home of a home-canonical arm, or it holds the block's ownership).
 * A rank that installs an image without that right invents a value.
 *
 * Where the payload is external this call adopts the block's store and
 * invents nothing, so installing a value without the right to cannot arise;
 * a caller that has not yet learned the store gets false, and only a create
 * site may read that as normal. */
bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size);

#ifdef ARTS_CXL_DIRECT
/* Make `payload` this cache's payload if the cache has none, stamped
 * `version`.  The descriptor does not own the bytes: its deleter ends the
 * descriptor and never touches them.  Returns whether this call installed it;
 * install-if-absent, so two first users of one store agree — the loser is told
 * false and the installed descriptor stands.  `payload == NULL` installs
 * nothing and returns false — a rank that has not learned the block's store
 * yet, or a zero-sized block, has nothing to adopt.  A second adopt naming a
 * DIFFERENT pointer is not a race but two stores for one block: fatal here,
 * since one descriptor serves a block for its life.
 *
 * Install-once makes the first adopt's version final, so the two version
 * conventions of this file (0 from the in-place entries, 1 from ensure and
 * install) can no longer disagree and no stale-retreat comparison is reachable
 * on this arm. */
bool arts_db_buf_adopt_external(struct arts_db_cache_s *cache, void *payload,
                                uint64_t version, uint64_t db_size);

/* The descriptor this cache installed, when it is the one `payload` belongs
 * to, else NULL.  Borrowed, no ref taken: the caller already holds the very
 * ref it is about to drop, which is what keeps the descriptor alive across
 * this call — the same precondition arts_db_buf_from_data carries where the
 * payload is inline.
 *
 * The match is by ADDRESS, so it answers for the caller's descriptor only
 * because no other descriptor can have taken that address in the meantime:
 * where the store is external, a live cache's slot keeps its one descriptor
 * until the cache's destructor, and this caller is a holder. */
struct arts_db_buffer_s *arts_db_buf_for_payload(struct arts_db_cache_s *cache,
                                                 void *payload);
#endif

#ifndef ARTS_CXL_DIRECT
/* Recover the enclosing arts_db_buffer_s from a data pointer (which aliases
 * the buffer's payload).  Header-relative pointer arithmetic, so it is valid
 * only where the descriptor CARRIES the payload: where the store is external
 * the same arithmetic addresses the store, not a header, which is why the
 * declaration is absent there rather than answering wrongly.  It does NOT
 * touch the buffer, so it is safe even if the buffer has since been freed
 * (the caller must already hold a ref or know the buffer is alive). */
static inline struct arts_db_buffer_s *arts_db_buf_from_data(void *data) {
  if (data == NULL) {
    return NULL;
  }
  return (struct arts_db_buffer_s *)((char *)data -
                                     offsetof(struct arts_db_buffer_s, data));
}
#endif

/* Install a new buffer carrying `new_version` at cache.buffer.
 *
 * data_payload semantics:
 *   NULL  ⇒ the new buffer's bytes are unspecified (a create's image).
 *   non-NULL ⇒ memcpy db_size bytes from data_payload.
 *
 * Returns the buffer that became (or remains) cache.buffer.  Stale installs
 * (new_version <= old->version) retreat and return the old buffer unchanged.
 * Publishes via a version-conditional shared-ptr compare-exchange; the slot
 * takes the cache-hold ref and the retired buffer's ref is dropped (its cb
 * deleter ends it once the last in-flight acquirer releases).  That
 * compare-exchange's release carries the buffer, its bytes and its version to
 * every thread that loads the slot after it; it says nothing about the arm's
 * state word.  Where a reader decides from that word that its rank's copy
 * covers it before loading the slot (INV's VALID, EXCL's grant), the arm's own
 * CAS after the install is what orders the install before the decision.
 *
 * db_size == 0 installs nothing on either representation: a zero-sized block
 * has no storage to hold and NULL is its defined value, which is the same
 * answer arts_db_buf_ensure gives it. */
struct arts_db_buffer_s *arts_db_buf_install(struct arts_db_cache_s *cache,
                                             uint64_t new_version,
                                             const void *data_payload,
                                             uint64_t db_size);

/* ===== Rendezvous landing lifecycle =========================================
 * A landing is a buffer the RECEIVER of a bulk payload advertises
 * (addr/key/txid/cookie) to the sender, which fi_writedata's the payload
 * straight into landing->data.  A fresh landing from
 * arts_db_buf_landing_alloc becomes the installed buffer on {metadata,
 * write-completion} pairing via arts_db_buf_install_landed, so concurrent
 * readers of the old buffer keep a valid snapshot and neither end copies; a
 * publish instead lands in the home's stable buffer in place.  EXCL installs no
 * fresh landing: each of its payloads lands in place, in a stable buffer.
 *
 * A block an EDT brings along when it moves (move.h) lands in a fresh landing
 * in every cell but on the CXL store, and becomes a buffer in no cache by
 * arts_db_buf_landing_own. */

#ifdef ARTS_DEBUG_LANDING_BALANCE
/* This rank's landings drawn and not yet returned, adopted or installed. */
int64_t arts_db_landings_outstanding(void);
#endif

#ifndef ARTS_USE_CXL
/* arts_db_buf_landing_alloc for a caller that can do without: NULL when there
 * is no memory for it. */
struct arts_db_buffer_s *
arts_db_buf_landing_try(uint64_t db_size, struct arts_rdzv_landing_s *out);
/* A landing whose payload is in becomes a buffer in no slot, stamped version 0:
 * the caller's one count on it, whose last drop returns it to the pool. */
arts_shared_ptr_t arts_db_buf_landing_own(struct arts_db_buffer_s *landing);

/* Allocate a fresh landing for `db_size` payload bytes and fill its wire
 * advertisement (addr per negotiated mr_mode, MR key, fresh txid, cookie =
 * the landing pointer, where the cell's landing has one).  Fails loudly if the
 * buffer cannot be advertised (payloads cannot move one-sided without a
 * fabric-registered pool). */
struct arts_db_buffer_s *
arts_db_buf_landing_alloc(uint64_t db_size, struct arts_rdzv_landing_s *out);

/* End a landing that will never be installed, either because no payload
 * moved into it (a dedup'd response, an unused advertisement) or because
 * its block was destroyed while it was out,
 * whether or not a payload landed in it: it goes back to the registered pool
 * at once.  As a dedup answer this is correct only where the requester
 * provably already holds storage — an acquire that completes owes its EDT a
 * pointer of the DB's declared size, so a landing returned by a rank that has
 * no buffer for a SIZED block loses that guarantee.  Where the reply's
 * silence means "the sender had no bytes either", use
 * arts_db_buf_adopt_landing instead. */
void arts_db_buf_landing_return(struct arts_db_buffer_s *b);
#endif

#ifndef ARTS_VALIDITY_EXCL
/* Make an unused landing this cache's buffer IF the cache has none, its bytes
 * unspecified and stamped `version`; return it otherwise.  Returns whether it
 * was adopted.
 *
 * This is the answer to a reply that grants access but carries no payload
 * because the SENDER held none: the block has a declared size, so its holder is
 * entitled to storage of that size whatever its contents, and the landing the
 * requester already allocated is exactly that storage.  The install is
 * unconditional-if-absent rather than version-conditional precisely because
 * these bytes are not data: they may fill a hole but must never displace a
 * buffer that holds a real payload, at any version.  db_size == 0 (a
 * zero-size block) adopts nothing — NULL is its defined value. */
bool arts_db_buf_adopt_landing(struct arts_db_cache_s *cache, uint64_t version,
                               struct arts_db_buffer_s *landing,
                               uint64_t db_size);

/* Install a PUT-landed buffer carrying `new_version` at cache.buffer — the
 * no-copy twin of arts_db_buf_install (the payload bytes are already in
 * landing->data), publishing them the same way.  Stale installs retreat, end
 * the landing, and return the newer installed buffer unchanged. */
struct arts_db_buffer_s *
arts_db_buf_install_landed(struct arts_db_cache_s *cache, uint64_t new_version,
                           struct arts_db_buffer_s *landing, uint64_t db_size);
#endif /* a fresh landing installed */

/* One-shot completion callback releasing the strong buffer ref passed as arg —
 * the PUT source-lifetime gate (the ref keeps the source buffer's bytes valid
 * until the fabric's local completion says it no longer reads them). */
void arts_db_buf_ref_release_cb(void *arg);

/* Write into the cache's single stable buffer in place.
 *
 * Unlike arts_db_buf_install (versioned realloc-on-write — a fresh buffer is
 * allocated and swapped on every call, so concurrent readers of the old buffer
 * keep a valid snapshot), this keeps the buffer at a FIXED address from its
 * first allocation until destroy.  DBs that store internal absolute pointers
 * into their own backing store therefore stay valid across writes.
 *
 * The first call (no buffer yet) allocates the one stable buffer; every call
 * memcpy's `data` into the buffer's data in place; data == NULL writes
 * nothing, so a first call without data leaves the bytes unspecified.  Never
 * reallocates or version-swaps once established.
 *
 * Correct ONLY when no concurrent reader holds the buffer while it is written:
 * the caller's protocol must serialize access so an overwrite never races a
 * read (an exclusive-lock protocol guarantees this; snapshot protocols do not
 * and MUST use arts_db_buf_install instead). */
void arts_db_buf_write_inplace(struct arts_db_cache_s *cache, const void *data,
                               uint64_t db_size);

/* In-place publish commit: version-stamp the stable buffer (bytes already
 * landed).  Hard-errors on a non-increasing version — the single-flight
 * publish discipline makes that unreachable in a legal run. */
void arts_db_buf_bump_inplace(struct arts_db_cache_s *cache, uint64_t version);

/* First-touch stable-buffer materialization from a size BOUND: allocates at
 * `capacity`, bytes unspecified until a fetch lands in it, WITHOUT recording
 * `cache->db_size` — the size is only ever declared by a wire-carried exact
 * value, never by a locally decoded bound (a bound recorded as the size would
 * later be sent as an exact wire length).  Established buffers are left
 * untouched. */
void arts_db_buf_prepare_inplace(struct arts_db_cache_s *cache,
                                 uint64_t capacity);

/* Size to allocate/advertise for this rank's FIRST fetch of a DB: the known
 * exact size, else the GUID's szhint bound.  0 (= no landing) only for a
 * zero-size block. */
uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *cache);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_BUFFER_H */
