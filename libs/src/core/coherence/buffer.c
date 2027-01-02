/* SPDX-License-Identifier: Apache-2.0
 *
 * Buffer lifecycle implementation.  See buffer.h for the contract.
 *
 * The buffer is managed as an arts_shared_ptr_t: cache.buffer is the atomic
 * slot, the slot holds the "cache-hold" ref, and every acquirer holds one more.
 * The cb deleter ends the buffer's life on the last drop.  Because the split-
 * reference-counting load pins the cb without dereferencing it, an in-flight
 * acquire is immune to a concurrent destroy: the bytes live until the final
 * holder releases.  That final holder can be anyone (a transfer's local
 * completion included) and can come after the block's descriptor was
 * destroyed, so a buffer names no cache and the deleter returns it to the
 * registered pool and touches nothing else.
 */

#include "arts/coherence/buffer.h"

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "arts.h" /* arts_db_size_bound */
#include "arts/memory/regpool.h"
#include "arts/system/print.h"  /* ARTS_ERROR (unadvertisable landing) */
#include "arts/transport/net.h" /* arts_net_rdzv_local / _txid_next */
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

#if ARTS_DB_HELD_COUNTED
static void buf_unheld(const struct arts_db_buffer_s *b) {
  /* Every draw is given its class before the buffer can be returned. */
  assert(b->held_class != ARTS_DB_HELD_NONE);
  if (b->held_class == ARTS_DB_HELD_HOME) {
    DECREMENT_BYTES_DB_HELD_HOME_BY(b->held_bytes);
  } else {
    DECREMENT_BYTES_DB_HELD_COPY_BY(b->held_bytes);
  }
}
#else
static inline void buf_unheld(const struct arts_db_buffer_s *b) { (void)b; }
#endif

/* cb deleter — runs once, on the last strong drop, which can come after the
 * block's descriptor was destroyed. */
static void buffer_deleter(void *obj) {
  buf_unheld((const struct arts_db_buffer_s *)obj);
  arts_regpool_free(obj);
}

#ifndef ARTS_CXL_DIRECT
/* Memory drawn for a buffer of `db_size` payload bytes, NULL for none. */
static struct arts_db_buffer_s *buf_sized(struct arts_db_buffer_s *b,
                                          uint64_t db_size) {
#if ARTS_DB_HELD_COUNTED
  if (b != NULL) {
    b->held_bytes = db_size;
    b->held_class = ARTS_DB_HELD_NONE;
  }
#else
  (void)db_size;
#endif
  return b;
}
#endif

/* 64-byte aligned so buf->data (offset 64) lands on a cache-line boundary.
 * Drawn from the registered pool so every DB payload buffer falls inside a
 * slab that is (or will be) pinned and pre-registered with the fabric,
 * resolvable by arts_regpool_lookup for one-sided RDMA.  The caller fills the
 * fields and wraps it in a control block; until then it is the caller's. */
static struct arts_db_buffer_s *buf_alloc(uint64_t db_size) {
#ifdef ARTS_CXL_DIRECT
  /* The payload is not the descriptor's to size: a descriptor leaves this call
   * naming no storage. */
  (void)db_size;
  struct arts_db_buffer_s *b =
      (struct arts_db_buffer_s *)arts_regpool_alloc_aligned(
          sizeof(struct arts_db_buffer_s), 64);
  if (b != NULL) {
    b->data = NULL;
#if ARTS_DB_HELD_COUNTED
    b->held_bytes = 0; /* the payload is the store's, not this rank's */
    b->held_class = ARTS_DB_HELD_NONE;
#endif
  }
  return b;
#else
  return buf_sized((struct arts_db_buffer_s *)arts_regpool_alloc_aligned(
                       sizeof(struct arts_db_buffer_s) + db_size, 64),
                   db_size);
#endif
}

arts_shared_ptr_t arts_db_buf_detached(uint64_t db_size,
                                       struct arts_db_buffer_s **out) {
#ifdef ARTS_CXL_DIRECT
  (void)db_size;
  (void)out;
  ARTS_ERROR("coherence: a detached payload has no meaning where the store "
             "is not this rank's");
  return NULL;
#else
  struct arts_db_buffer_s *b = buf_alloc(db_size);
  if (b == NULL) {
    ARTS_ERROR("coherence: detached buffer alloc failed (%llu bytes)",
               (unsigned long long)db_size);
  }
  atomic_init(&b->version, 0);
  b->cb = arts_shared_make(b, buffer_deleter);
  *out = b;
  return b->cb;
#endif
}

arts_shared_ptr_t arts_db_buf_acquire(struct arts_db_cache_s *cache) {
  /* Acquire-and-validate load: returns a caller-owned strong ref (keeps the
   * buffer alive) or NULL if no buffer is installed.  Caller releases via
   * arts_db_buf_release. */
  return arts_shared_slot_load(&cache->buffer);
}

void arts_db_buf_release(arts_shared_ptr_t *h) { arts_shared_release(h); }

/* The states of payload_pending.  Whoever empties the slot stores PENDING, and
 * no thread makes the buffer or waits for one then: the cache's end has the
 * cache alone, and a created copy's release under FLUSH is off the home, where
 * no thread ever does.  Only INV's retire of a dead copy leaves PRESENT: a rank
 * that lost its copy makes no image. */
enum {
  BUF_PRESENT = 0, /* the slot has a buffer, or its copy was retired */
  BUF_PENDING = 1, /* it has none, and no thread makes one */
  BUF_CLAIMED = 2, /* one thread makes it */
  BUF_AWAITED = 3, /* and another may be asleep for it */
};

/* Who waits for a claim's end, of any block.  The mutex is held for the test
 * and the wake alone, and the sleeper holds no other lock of the runtime, the
 * pool or the fabric: no step of an allocation waits for one. */
static pthread_mutex_t g_made_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_made_cv = PTHREAD_COND_INITIALIZER;

/* Whoever takes the byte out of AWAITED wakes the sleepers.  They set and test
 * it under the mutex, so each one that saw AWAITED sleeps by the time the mutex
 * is taken here. */
static ARTS_ATTRIBUTE(__noinline__) void buf_made_wake(void) {
  pthread_mutex_lock(&g_made_lock);
  pthread_cond_broadcast(&g_made_cv);
  pthread_mutex_unlock(&g_made_lock);
}

/* One place records that the payload slot is no longer empty, so the
 * per-acquire question "does this block still need materializing" is a byte
 * load instead of a refcounted look at the slot.  Called wherever a non-NULL
 * buffer ends up in the slot — including an install-if-absent that LOST,
 * since the winner's buffer is in there either way.  Release: the install
 * that put that buffer in the slot happens before the store, and the fast
 * exit's acquire load hands it to a caller that reads the slot next. */
static inline void buf_note_present(struct arts_db_cache_s *cache) {
  /* Relaxed: who stored a 0 woke the sleepers, and a buffer newer than it is
   * ordered by the slot's own load. */
  if (atomic_load_explicit(&cache->payload_pending, memory_order_relaxed) !=
          BUF_PRESENT &&
      atomic_exchange_explicit(&cache->payload_pending, (uint8_t)BUF_PRESENT,
                               memory_order_release) == BUF_AWAITED) {
    buf_made_wake();
  }
}

#ifdef ARTS_CXL_DIRECT
bool arts_db_buf_adopt_external(struct arts_db_cache_s *cache, void *payload,
                                uint64_t version, uint64_t db_size) {
  if (payload == NULL) {
    /* A rank that has not learned the block's store, or a block with none,
     * has nothing to adopt. */
    return false;
  }
  /* No pre-gate: the install CAS below is this call's first access to the
   * slot, and it is the only arbiter.  A cheaper look first could only report
   * the slot as it was, and the answer a caller needs is the slot as it is
   * when the descriptor goes in. */
  struct arts_db_buffer_s *nb = buf_alloc(0);
  if (nb == NULL) {
    return false; /* OOM — caller decides how to surface. */
  }
  arts_db_buf_held(nb, cache->db_guid);
  atomic_init(&nb->version, version);
  nb->data = (char *)payload;
  arts_shared_ptr_t cb = arts_shared_make(nb, buffer_deleter);
  nb->cb = cb;
  if (!arts_shared_slot_compare_exchange(&cache->buffer, NULL, cb)) {
    arts_shared_release(&cb); /* last ref: the deleter ends nb */
    /* One descriptor serves a block for its whole life: the store does not
     * move, so a second descriptor would be two names for one range and
     * arts_db_buf_for_payload could not answer.  Losing this CAS to the SAME
     * store is an ordinary race between two first users; losing it to a
     * different pointer is two stores for one block. */
    arts_shared_ptr_t cur = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *inc =
        (struct arts_db_buffer_s *)arts_shared_get(cur);
    /* Where the store is external only the cache's destructor empties its
     * slot, and the caller holds the cache: the winner's descriptor stays. */
    assert(inc != NULL);
    if ((void *)inc->data != payload) {
      ARTS_ERROR("coherence: a block already has a descriptor naming other "
                 "storage");
    }
    arts_db_buf_release(&cur);
    buf_note_present(cache);
    return false;
  }
  arts_db_cache_learn_size(cache, db_size);
  buf_note_present(cache);
  return true;
}

struct arts_db_buffer_s *arts_db_buf_for_payload(struct arts_db_cache_s *cache,
                                                 void *payload) {
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (b != NULL && (void *)b->data != payload) {
    b = NULL;
  }
  arts_db_buf_release(&h);
  return b;
}
#endif /* ARTS_CXL_DIRECT */

#ifndef ARTS_CXL_DIRECT
/* Take the making of this cache's first buffer (true), or sleep while another
 * thread has it, until the slot has a buffer (false). */
static bool buf_claim(struct arts_db_cache_s *cache) {
  for (;;) {
    uint8_t s =
        atomic_load_explicit(&cache->payload_pending, memory_order_acquire);
    if (s == BUF_PRESENT) {
      return false;
    }
    if (s == BUF_PENDING) {
      if (atomic_compare_exchange_strong_explicit(
              &cache->payload_pending, &s, (uint8_t)BUF_CLAIMED,
              memory_order_acquire, memory_order_relaxed)) {
        return true;
      }
      continue;
    }
    pthread_mutex_lock(&g_made_lock);
    /* Relaxed: only the value counts here; the load above acquires. */
    s = BUF_CLAIMED;
    if (atomic_compare_exchange_strong_explicit(
            &cache->payload_pending, &s, (uint8_t)BUF_AWAITED,
            memory_order_relaxed, memory_order_relaxed)) {
      s = BUF_AWAITED;
    }
    while (s == BUF_AWAITED) {
      pthread_cond_wait(&g_made_cv, &g_made_lock);
      s = atomic_load_explicit(&cache->payload_pending, memory_order_relaxed);
    }
    pthread_mutex_unlock(&g_made_lock);
  }
}

/* Give a claim back with nothing made, unless a buffer came by another way:
 * each thread that waited tries for itself. */
static void buf_unclaim(struct arts_db_cache_s *cache) {
  uint8_t s = BUF_CLAIMED;
  while (s != BUF_PRESENT &&
         !atomic_compare_exchange_weak_explicit(
             &cache->payload_pending, &s, (uint8_t)BUF_PENDING,
             memory_order_release, memory_order_relaxed)) {
  }
  if (s == BUF_AWAITED) {
    buf_made_wake();
  }
}
#endif

bool arts_db_buf_ensure(struct arts_db_cache_s *cache, uint64_t db_size) {
  /* A byte load answers the common case: once anything has installed a
   * buffer, no later use has to materialize one, and asking the slot itself
   * would cost every acquire a refcount round-trip on a shared line.
   * Acquire: a caller that stops here reads the pointer from the slot next,
   * and must find there the buffer whose install this 0 follows — a sized
   * block's EDT would otherwise be handed NULL. */
  if (atomic_load_explicit(&cache->payload_pending, memory_order_acquire) ==
      BUF_PRESENT) {
    return false;
  }
  if (db_size == 0) {
    /* A zero-sized block has no storage to hold: NULL is its defined
     * value. */
    return false;
  }
#ifdef ARTS_CXL_DIRECT
  return arts_db_buf_adopt_external(
      cache, (void *)(uintptr_t)arts_db_cxl_slot_addr(cache), 1u, db_size);
#else
  if (!buf_claim(cache)) {
    return false;
  }
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  if (arts_shared_get(h) != NULL) {
    arts_db_buf_release(&h);
    buf_note_present(cache);
    return false;
  }
  struct arts_db_buffer_s *nb = buf_alloc(db_size);
  if (nb == NULL) {
    buf_unclaim(cache);
    return false; /* OOM — caller decides how to surface. */
  }
  arts_db_buf_held(nb, cache->db_guid);
  /* Version 1, not 0: the block's first image is its VALUE, served like any
   * published copy, and the first real bytes arrive above it (see
   * buf_publish). */
  atomic_init(&nb->version, 1);
  arts_shared_ptr_t cb = arts_shared_make(nb, buffer_deleter);
  nb->cb = cb;
  /* Install-if-absent, never the version-conditional publish: this buffer
   * may only ever fill a hole.  The claim keeps out the other first users;
   * a buffer that came meanwhile by another way stays, and this one, which
   * holds no value anyone wrote, goes back. */
  if (!arts_shared_slot_compare_exchange(&cache->buffer, NULL, cb)) {
    arts_shared_release(&cb); /* last ref: the deleter ends nb */
    buf_note_present(cache);
    return false;
  }
  arts_db_cache_learn_size(cache, db_size);
  buf_note_present(cache);
  return true;
#endif
}

/* Version-conditional publish of a fully-initialized private buffer (fields +
 * payload bytes already set; no cb yet).  Shared by the copy install
 * (arts_db_buf_install) and the rendezvous landed install
 * (arts_db_buf_install_landed).  On a stale loss the private buffer's life
 * ends and the newer installed buffer is returned.  The publishing CAS's
 * release carries new_buf's bytes and version to every later loader of the
 * slot; what a reader decides from its arm's state word is ordered by that
 * arm's CAS after this one (arts_db_buf_install). */
static struct arts_db_buffer_s *buf_publish(struct arts_db_cache_s *cache,
                                            struct arts_db_buffer_s *new_buf,
                                            uint64_t new_version) {
  /* Wrap the buffer in a fresh control block (strong = 1).  The slot will
   * take this ref as the cache-hold on a successful publish.  Stash the cb in
   * the buffer so a holder can recover it (buf->cb) to release without
   * threading the handle through the acquire call chain. */
  arts_shared_ptr_t new_cb = arts_shared_make(new_buf, buffer_deleter);
  new_buf->cb = new_cb;

  for (;;) {
    arts_shared_ptr_t old_h = arts_shared_slot_load(&cache->buffer);
    struct arts_db_buffer_s *old =
        (struct arts_db_buffer_s *)arts_shared_get(old_h);
    /* The publish decision reads a version another rank's release may be
     * bumping in place; an acquire load pairs with that read-modify-write so
     * the comparison never observes a torn or reordered value. */
    if (old != NULL &&
        atomic_load_explicit(&old->version, memory_order_acquire) >=
            new_version) {
      /* Stale install: a newer (or equal) buffer is already published.
       * Drop our load ref, abandon the unpublished cb (keeps new_buf ours)
       * and end new_buf.  old stays alive via the slot's sentinel ref.
       *
       * The comparison is what keeps an INVENTED first image from displacing
       * real bytes, so the two live at different stamps by construction: an
       * invented image — the one a first user materializes for a block whose
       * create left it no storage — is version 1, and the first real bytes
       * of such a block arrive at 2 or above, because whoever writes them
       * bumps past the image it was handed.  An install that arrives at 1
       * against a 1 already there is therefore the other first user, and
       * keeping the published one is right. */
      arts_shared_release(&old_h);
      arts_shared_abandon(&new_cb);
      buffer_deleter(new_buf); /* never shared: end it here */
      buf_note_present(cache);
      return old;
    }
    /* Conditional publish: install new_cb only while the slot still holds
     * old_h.  old_h pins old's cb (strong >= 1) so the raw-pointer compare
     * cannot ABA.  On success the slot drops its ref on the old value. */
    if (arts_shared_slot_compare_exchange(&cache->buffer, old_h, new_cb)) {
      if (old_h != NULL) {
        arts_shared_release(&old_h); /* our load ref on old */
      }
      buf_note_present(cache);
      return new_buf;
    }
    /* CAS lost — cache.buffer changed concurrently; re-evaluate. */
    if (old_h != NULL) {
      arts_shared_release(&old_h);
    }
  }
}

struct arts_db_buffer_s *arts_db_buf_install(struct arts_db_cache_s *cache,
                                             uint64_t new_version,
                                             const void *data_payload,
                                             uint64_t db_size) {
#ifdef ARTS_CXL_DIRECT
  if (data_payload != NULL) {
    ARTS_ERROR("coherence: a payload cannot be published into the block's "
               "store");
  }
  (void)arts_db_buf_adopt_external(
      cache, (void *)(uintptr_t)arts_db_cxl_slot_addr(cache), new_version,
      db_size);
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(h);
  arts_db_buf_release(&h);
  return b;
#else
  struct arts_db_buffer_s *new_buf = buf_alloc(db_size);
  if (new_buf == NULL) {
    return NULL; /* OOM — caller decides how to surface. */
  }
  arts_db_buf_held(new_buf, cache->db_guid);
  atomic_init(&new_buf->version, new_version);
  /* Publish bytes into the buffer's payload (canonical user-visible storage). */
  if (db_size > 0 && data_payload != NULL) {
    memcpy(new_buf->data, data_payload, (size_t)db_size);
  }
  /* Lazy-installed caches start with db_size==0; the first install learns
   * the real size from the wire payload. */
  arts_db_cache_learn_size(cache, db_size);
  return buf_publish(cache, new_buf, new_version);
#endif
}

/* In-place publish commit: stamp the stable buffer with the published
 * version.  The bytes are already in place ("imm seen => landing valid"
 * precedes this call); the release-store pairs with the serve side's
 * acquire-loads.  The single-flight publish discipline makes a
 * non-increasing version unreachable — hard-error rather than retreat
 * (this is NOT buf_publish: the shared install path keeps its documented
 * stale-retreat contract for the grant plane). */
void arts_db_buf_bump_inplace(struct arts_db_cache_s *cache,
                              uint64_t version) {
#ifdef ARTS_CXL_DIRECT
  (void)cache;
  (void)version;
  ARTS_ERROR("coherence: a version bump publishes nothing where the store is "
             "not this rank's");
#else
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf == NULL) {
    ARTS_ERROR("coherence: publish commit with no stable buffer installed");
  }
  uint64_t cur = atomic_load_explicit(&buf->version, memory_order_acquire);
  if (version < cur) {
    /* Publishes to one home are serialized (one flight per rank, and the
     * write right migrates only between flights), so a version below the
     * buffer's is not reordering — it is corruption. */
    ARTS_ERROR("coherence: publish commit version regressed (%llu < %llu)",
               (unsigned long long)version, (unsigned long long)cur);
  }
  /* A buffer at version 0 is the home's copy of a block whose creator, on
   * another rank, has not published.  That creator's buffer starts at 1, so
   * its first publication stamps at least 2: above the version any read
   * answered before it was given. */
  assert(cur != 0u || version >= 2u);
  if (version > cur) {
    /* An equal version is an idempotent republish: a releaser whose waiter
     * was covered while it raced for the flight claim ships the same bytes
     * under the same stamp — the ACK matters, the stamp is a no-op. */
    atomic_store_explicit(&buf->version, version, memory_order_release);
  }
  arts_db_buf_release(&h);
#endif
}

/* ===== Rendezvous landing lifecycle (see buffer.h) ======================= */

#ifdef ARTS_DEBUG_LANDING_BALANCE
/* This rank's landings drawn and not yet ended: a count polled for zero and
 * printed, which orders nothing else.  Relaxed: only its own value. */
static _Atomic(int64_t) landings_out;

int64_t arts_db_landings_outstanding(void) {
  return atomic_load_explicit(&landings_out, memory_order_relaxed);
}
#endif

#ifndef ARTS_USE_CXL
#ifdef ARTS_DEBUG_LANDING_BALANCE
static inline void landing_count(int64_t d) {
  (void)atomic_fetch_add_explicit(&landings_out, d, memory_order_relaxed);
}
#else
static inline void landing_count(int64_t d) { (void)d; }
#endif

/* The buffer just drawn is a landing from here on: its advertisement. */
static void landing_advertise(struct arts_db_buffer_s *b, uint64_t db_size,
                              struct arts_rdzv_landing_s *out) {
  if (!arts_net_rdzv_local(b->data, db_size, &out->addr, &out->key)) {
    /* The buffer lies in no fabric-registered slab, so no peer can PUT into
     * it.  One-sided bulk transfer requires the registered arena pool. */
    ARTS_ERROR("coherence: landing buffer is not fabric-registered — "
               "one-sided payloads require the registered pool "
               "(ARTS_MALLOC=mimalloc)");
  }
  out->txid = arts_net_rdzv_txid_next();
#ifndef ARTS_VALIDITY_EXCL
  out->cookie = (uint64_t)(uintptr_t)b;
#endif
  landing_count(1);
}

struct arts_db_buffer_s *
arts_db_buf_landing_try(uint64_t db_size, struct arts_rdzv_landing_s *out) {
  struct arts_db_buffer_s *b =
      buf_sized((struct arts_db_buffer_s *)arts_regpool_try_alloc_aligned(
                    sizeof(struct arts_db_buffer_s) + db_size, 64),
                db_size);
  if (b != NULL) {
    landing_advertise(b, db_size, out);
  }
  return b;
}

struct arts_db_buffer_s *
arts_db_buf_landing_alloc(uint64_t db_size, struct arts_rdzv_landing_s *out) {
  struct arts_db_buffer_s *b = buf_alloc(db_size);
  if (b == NULL) {
    ARTS_ERROR("coherence: rendezvous landing alloc failed (%llu bytes)",
               (unsigned long long)db_size);
  }
  landing_advertise(b, db_size, out);
  return b;
}

arts_shared_ptr_t arts_db_buf_landing_own(struct arts_db_buffer_s *landing) {
  landing_count(-1); /* from here on it is a buffer, not a landing */
  atomic_init(&landing->version, 0);
  landing->cb = arts_shared_make(landing, buffer_deleter);
  return landing->cb;
}

void arts_db_buf_landing_return(struct arts_db_buffer_s *b) {
  if (b == NULL) {
    return;
  }
  landing_count(-1);
  buffer_deleter(b);
}
#endif /* a fresh landing */

#ifndef ARTS_VALIDITY_EXCL
bool arts_db_buf_adopt_landing(struct arts_db_cache_s *cache, uint64_t version,
                               struct arts_db_buffer_s *landing,
                               uint64_t db_size) {
  if (landing == NULL) {
    return false;
  }
  if (db_size == 0) {
    /* A zero-sized block has no storage to hold: NULL is its defined value. */
    arts_db_buf_landing_return(landing);
    return false;
  }
  landing_count(-1); /* from here on it is a buffer, not a landing */
#ifndef NDEBUG
  const bool had = atomic_load_explicit(&cache->payload_pending,
                                        memory_order_acquire) == BUF_PRESENT;
#endif
  atomic_init(&landing->version, version);
  arts_shared_ptr_t cb = arts_shared_make(landing, buffer_deleter);
  landing->cb = cb;
  /* Install-if-absent, NOT the version-conditional publish: this landing
   * carries no data, so it may only ever fill a hole.  A buffer already in the
   * slot holds real bytes at some version — replacing it, at any version,
   * would destroy them. */
  if (!arts_shared_slot_compare_exchange(&cache->buffer, NULL, cb)) {
    arts_shared_release(&cb); /* last ref: the deleter ends the landing */
    buf_note_present(cache);
    return false;
  }
  assert(!had && "a rank whose bytes went is never answered without bytes");
  arts_db_cache_learn_size(cache, db_size);
  buf_note_present(cache);
  return true;
}

struct arts_db_buffer_s *
arts_db_buf_install_landed(struct arts_db_cache_s *cache, uint64_t new_version,
                           struct arts_db_buffer_s *landing,
                           uint64_t db_size) {
  landing_count(-1);
  atomic_init(&landing->version, new_version);
  arts_db_cache_learn_size(cache, db_size);
  return buf_publish(cache, landing, new_version);
}
#endif /* a fresh landing installed */

void arts_db_buf_ref_release_cb(void *arg) {
  arts_shared_ptr_t h = (arts_shared_ptr_t)arg;
  arts_shared_release(&h);
}

uint64_t arts_db_first_fetch_size(const struct arts_db_cache_s *cache) {
  /* The exact size once this rank has learned it (from any wire-carried
   * declaration), else the bound of the name's size class — good enough to
   * size a first-fetch landing.  0 = advertise no landing, only for a
   * zero-size block. */
  uint64_t size = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  return size ? size : arts_db_size_bound(cache->db_guid);
}

void arts_db_buf_prepare_inplace(struct arts_db_cache_s *cache,
                                 uint64_t capacity) {
#ifdef ARTS_CXL_DIRECT
  /* A first touch adopts the block's own store, so a capacity bound sizes
   * nothing and declares nothing. */
  (void)capacity;
  (void)arts_db_buf_adopt_external(
      cache, (void *)(uintptr_t)arts_db_cxl_slot_addr(cache), 0u,
      atomic_load_explicit(&cache->db_size, memory_order_relaxed));
#else
  /* First-touch variant that sizes the ALLOCATION without declaring the
   * DB's size: `cache->db_size` only ever records a wire-derived exact
   * value, so a requester materializing its stable buffer from a GUID size
   * BOUND must not let the bound become the size — a bound recorded there
   * would later travel as an exact wire length (an over-long PUT into a
   * peer's exactly-sized landing).  The buffer may be larger than the size
   * the wire later declares; nothing reads a buffer's length (size lives
   * solely in the descriptor).  Same install-if-absent discipline as
   * write_inplace's first touch; an established buffer is left as is. */
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  if (arts_shared_get(h) != NULL) {
    arts_shared_release(&h);
    return;
  }
  struct arts_db_buffer_s *nb = buf_alloc(capacity);
  if (nb == NULL) {
    return; /* OOM — caller decides how to surface. */
  }
  arts_db_buf_held(nb, cache->db_guid);
  atomic_init(&nb->version, 0);
  arts_shared_ptr_t cb = arts_shared_make(nb, buffer_deleter);
  nb->cb = cb;
  if (!arts_shared_slot_compare_exchange(&cache->buffer, NULL, cb)) {
    /* Lost the install race: adopt the winner (the fetch overwrites
     * either). */
    arts_shared_release(&cb);
  }
  buf_note_present(cache);
#endif
}

void arts_db_buf_write_inplace(struct arts_db_cache_s *cache, const void *data,
                               uint64_t db_size) {
#ifdef ARTS_CXL_DIRECT
  if (data != NULL) {
    ARTS_ERROR("coherence: a payload cannot be published into the block's "
               "store");
  }
  (void)arts_db_buf_adopt_external(
      cache, (void *)(uintptr_t)arts_db_cxl_slot_addr(cache), 0u, db_size);
#else
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf != NULL) {
    /* Established stable buffer: overwrite in place.  The address is fixed, so
     * a DB holding internal self-pointers stays valid.  Safe because the
     * caller's protocol guarantees no concurrent reader during the write. */
    if (db_size > 0 && data != NULL) {
      memcpy(buf->data, data, (size_t)db_size);
    }
    arts_db_cache_learn_size(cache, db_size);
    arts_shared_release(&h);
    return;
  }
  /* First touch: allocate the one stable buffer (no further realloc).
   *
   * First touches CAN race: independent acquisition paths materialize the
   * same cache's buffer concurrently (e.g. two request rounds whose replies
   * arrive on different progress threads).  Publish with an
   * install-if-absent CAS, never an unconditional store — a losing store
   * would REPLACE the winner's established buffer, detaching any
   * fixed-address landing already advertised on it (silently discarding
   * data already landed there) while later readers re-derive their pointers
   * from the fresh, never-written instance. */
  struct arts_db_buffer_s *nb = buf_alloc(db_size);
  if (nb == NULL) {
    return; /* OOM — caller decides how to surface. */
  }
  arts_db_buf_held(nb, cache->db_guid);
  atomic_init(&nb->version, 0);
  if (db_size > 0 && data != NULL) {
    memcpy(nb->data, data, (size_t)db_size);
  }
  arts_db_cache_learn_size(cache, db_size);
  arts_shared_ptr_t cb = arts_shared_make(nb, buffer_deleter);
  nb->cb = cb;
  if (!arts_shared_slot_compare_exchange(&cache->buffer, NULL, cb)) {
    /* Lost the install race.  A first touch without data holds no value
     * anyone wrote, so adopting the winner loses nothing; a data-carrying
     * caller (whose write the coherence protocol serializes
     * against every reader) writes its bytes through the established buffer
     * instead. */
    arts_shared_release(&cb);
    if (db_size > 0 && data != NULL) {
      arts_shared_ptr_t wh = arts_db_buf_acquire(cache);
      struct arts_db_buffer_s *wbuf =
          (struct arts_db_buffer_s *)arts_shared_get(wh);
      if (wbuf != NULL) {
        memcpy(wbuf->data, data, (size_t)db_size);
      }
      arts_shared_release(&wh);
    }
  }
  buf_note_present(cache);
#endif
}
