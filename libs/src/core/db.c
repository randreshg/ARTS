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

#include "arts/db.h"

#include <assert.h>
#include <errno.h>
#include <semaphore.h>
#include <stdint.h>
#include <string.h>

#ifdef ARTS_DEBUG_DB_QUARANTINE
#include <sanitizer/asan_interface.h>
#endif

#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/counter/Preamble.h"
#include "arts/edt.h"
#include "arts/edt_context.h" /* arts_current_edt + created-DB tracking */
#include "arts/edt_queue.h"   /* each operation's admission */
#include "arts/gas/db_lease.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/idle_cause.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h" /* arts_shared_ptr_t, get/release */

#ifdef ARTS_USE_GPU
#include "arts/gpu/gpu_internal.h"
#endif

/* No-hint DB home policy: CREATOR (default) keeps the home on the creating
 * rank — first-touch, so a block inherits whatever distribution the placement
 * of its creating task achieved, and create/destroy directory traffic stays
 * local.  ROUNDROBIN distributes homes across all ranks regardless of the
 * creation site.  An explicit hint rank always wins.
 * CMake sets this for every libarts compile; the fallback covers any TU that
 * pulls in db.c outside the normal build (e.g. direct inclusion). */
#ifndef ARTS_NOHINT_DB_ROUNDROBIN
#define ARTS_NOHINT_DB_ROUNDROBIN 0
#endif

ARTS_DB_TYPE_NAME;
DB_MODE_NAME;

/*
 * arts_db_user_ptr — the user-visible payload pointer for a DB.
 *
 * A coherent DB's payload is its installed coherence buffer; every other
 * subtype's payload is inline after the struct.  NULL when `db` is NULL, or
 * when a coherent DB has no buffer installed yet — which a caller must read
 * as "no payload here", not as an error.
 */
void *arts_db_user_ptr(struct arts_db_s *db) {
  if (db == NULL) {
    return NULL;
  }
  if (db->db_type == ARTS_DB) {
    /* Deliberately NOT a first-use point, although asking for the pointer
     * looks like one: a create that takes no hold is handed no pointer at
     * all, so no caller here can be a no-hold block's first user — and
     * "this is the home" is not the right to materialize a block on either
     * arm whose payload lives with its owner.  The arms' acquire paths are
     * where that right is established, and they are the only points that
     * materialize. */
    /* Single-owner context: acquire a ref, read the payload pointer, release.
     * buf->data is the buffer's payload and stays valid for the single owner that
     * consumes the returned pointer. */
    arts_shared_ptr_t buf_h = arts_db_buf_acquire(&db->cache);
    struct arts_db_buffer_s *buf =
        (struct arts_db_buffer_s *)arts_shared_get(buf_h);
    void *ptr = buf ? (void *)buf->data : NULL;
    arts_db_buf_release(&buf_h);
    return ptr;
  }
  return (void *)(db + 1);
}

/*
 * arts_db_auto_acquire — Track the creator's hold on a DB.
 *
 * For ARTS_DB: the coherence cache_s was seeded with possession plus the
 * creator's own hold via ARTS_DB_INIT_CREATOR_HOME or
 * ARTS_DB_INIT_CREATOR_REMOTE, so that hold is already counted in the
 * coherence state machine and release_rw is what drops it.
 *
 * For the GPU kinds (GPU_PIN, GPU): there is no DB-level coherence to
 * track; the creator just owns the pointer until it explicitly destroys or
 * hands it off via events.
 *
 * In both cases the descriptor's handle `h` (its ref moves in) is recorded on
 * the creating thread's created-DB list.  Every create runs inside an EDT, so
 * the entry is that EDT's hold: an explicit release, its own destroy or a
 * downgrade acts on it mid-body, and the EDT's epilogue releases what is
 * still there.
 */
static void arts_db_auto_acquire(arts_shared_ptr_t h, arts_guid_t guid) {
  arts_created_track(h, guid);
#ifndef NDEBUG
  arts_created_find(guid)->renamed = !arts_edt_queue_at_call(
      arts_current_edt_queue(), ARTS_EDT_QUEUE_DATA_OP, guid);
#endif
}

/* Bytes a descriptor allocation must span.  A coherent DB's payload is its
 * coherence buffer, allocated apart from the descriptor; every other subtype
 * keeps its payload inline after the struct. */
static inline uint64_t db_descriptor_span(arts_db_types_t db_type,
                                          uint64_t len) {
  return sizeof(struct arts_db_s) + ((db_type == ARTS_DB) ? 0 : len);
}

/* The descriptor allocation.  A GPU kind carries its payload inline, lives
 * on the rank that created it and names the memory that payload has to come
 * from, so the subtype also picks the allocator; a coherent descriptor is
 * plain shared storage. */
static void *db_descriptor_alloc(arts_db_types_t db_type, uint64_t span) {
  (void)db_type;
  void *ptr = NULL;
#ifdef ARTS_USE_GPU
  if (arts_node_info.gpu) {
    /* The GPU subtype carries a shadow image of itself for version
     * reconciliation, so its allocation is twice the descriptor span. */
    if (db_type == ARTS_DB_GPU)
      ptr = arts_cuda_malloc_host(span * 2);
    else if (db_type == ARTS_DB_GPU_PIN)
      ptr = arts_cuda_malloc_host(span);
  }
#endif
  if (!ptr) {
    /* The descriptor sits at offset 0 of the allocation and is shared across
     * threads, so it must start on a cache line. */
    ptr = arts_malloc_aligned(span, ARTS_CACHE_LINE_SIZE);
  }
  return ptr;
}

#ifdef ARTS_DEBUG_DB_QUARANTINE
/* A freed coherent descriptor is filled and held back for the next
 * DB_QUARANTINE_SLOTS frees made by the same thread before the allocator gets
 * it, and its fill is checked when it leaves.  A reference that outlives the
 * descriptor and writes through it changes the fill and is reported, instead
 * of landing in whatever object the allocator places there next; a write that
 * comes after the descriptor has left goes unseen, so the window is counted in
 * frees, not in time.  In a tree with the teardown, the descriptors still held
 * there are checked once no completion can run any more; without it they are
 * not checked.  The whole allocation is filled, a home descriptor's directory
 * as much as a stub's cache.  Under AddressSanitizer a held descriptor is
 * poisoned too, so a stray access is reported where it happens, with its stack.
 * Each thread holds its own frees, so the quarantine orders no thread's free
 * with another's: a thread sanitizer sees no synchronization between them that
 * the program does not have. */
#define DB_QUARANTINE_SLOTS 1024u
#define DB_FREED_FILL 0xDF
#define DB_FREED_WORD ((arts_guid_t)0xDFDFDFDFDFDFDFDFull)

struct db_quarantine_ring_s {
  struct db_quarantine_ring_s *next; /* every thread's ring, for the drain */
  unsigned int head;
  struct arts_db_s *slot[DB_QUARANTINE_SLOTS];
};
static ARTS_THREAD_LOCAL struct db_quarantine_ring_s *tl_db_quarantine;
/* Every thread's ring, pushed once per thread and taken whole by the drain.
 * Only its own value: a ring's contents reach the drain through the
 * acquired stops that precede it. */
static _Atomic(struct db_quarantine_ring_s *) g_db_quarantine_rings;

static void db_quarantine_release(struct arts_db_s *db) {
  size_t span = arts_malloc_usable_size(db);
  ASAN_UNPOISON_MEMORY_REGION(db, span);
  const unsigned char *p = (const unsigned char *)db;
  for (size_t i = 0; i < span; i++) {
    if (p[i] != DB_FREED_FILL) {
      ARTS_ERROR("freed data-block descriptor %p was written at byte %zu",
                 (void *)db, i);
    }
  }
  arts_free(db);
}
#endif

void arts_db_descriptor_free(struct arts_db_s *db) {
  if (db == NULL) {
    return;
  }
#ifdef ARTS_DEBUG_DB_QUARANTINE
  /* A live descriptor's GUID word names a data block, so it is never the fill
   * word; a held one's always is, the fill below being its store.  Two racing
   * frees of one descriptor are a data race a thread sanitizer reports; under
   * AddressSanitizer a later second free is reported by the load of the
   * poisoned word. */
  if (db->cache.db_guid == DB_FREED_WORD) {
    ARTS_ERROR("data-block descriptor %p freed twice", (void *)db);
  }
  size_t span = arts_malloc_usable_size(db);
  memset(db, DB_FREED_FILL, span);
  ASAN_POISON_MEMORY_REGION(db, span);
  struct db_quarantine_ring_s *ring = tl_db_quarantine;
  if (ring == NULL) {
    ring = (struct db_quarantine_ring_s *)arts_calloc(
        1, sizeof(struct db_quarantine_ring_s));
    ring->next =
        atomic_load_explicit(&g_db_quarantine_rings, memory_order_relaxed);
    while (!atomic_compare_exchange_weak_explicit(
        &g_db_quarantine_rings, &ring->next, ring, memory_order_relaxed,
        memory_order_relaxed)) {
    }
    tl_db_quarantine = ring;
  }
  struct arts_db_s *evicted = ring->slot[ring->head];
  ring->slot[ring->head] = db;
  ring->head = (ring->head + 1u) % DB_QUARANTINE_SLOTS;
  if (evicted != NULL) {
    db_quarantine_release(evicted);
  }
#else
  arts_free(db);
#endif
}

#ifdef ARTS_DEBUG_DB_QUARANTINE
void arts_db_descriptor_quarantine_drain(void) {
  /* Every other runtime thread, each a thread that can free a descriptor,
   * has stopped and the caller acquired its stop, so each ring is complete
   * and visible here. */
  struct db_quarantine_ring_s *ring = atomic_exchange_explicit(
      &g_db_quarantine_rings, NULL, memory_order_relaxed);
  while (ring != NULL) {
    for (unsigned int i = 0; i < DB_QUARANTINE_SLOTS; i++) {
      if (ring->slot[i] != NULL) {
        db_quarantine_release(ring->slot[i]);
      }
    }
    struct db_quarantine_ring_s *next = ring->next;
    arts_free(ring);
    ring = next;
  }
  tl_db_quarantine = NULL;
}
#endif

#ifdef ARTS_DEBUG_DB_QUARANTINE
/* Relaxed: only its own value. */
static _Atomic(uint64_t) g_db_descriptors_ended;
uint64_t arts_db_descriptors_ended(void) {
  return atomic_load_explicit(&g_db_descriptors_ended, memory_order_relaxed);
}
#endif

void arts_db_free(void *ptr) {
  struct arts_db_s *db = (struct arts_db_s *)ptr;
  /* Chain into coherence cache teardown if this DB has one.  Only ARTS_DB
   * carries coherence state; other subtypes leave the embedded cache zeroed.
   * The cache is embedded by value as the first member of db_s, so the
   * destructor tears down its sub-resources (the buffer slot's shared_ptr ref +
   * home_s) in place, and the descriptor free reclaims the db_s. */
  if (db->db_type == ARTS_DB) {
#ifdef ARTS_DEBUG_DB_QUARANTINE
    atomic_fetch_add_explicit(&g_db_descriptors_ended, 1u,
                              memory_order_relaxed);
#endif
    arts_db_cache_destructor(&db->cache);
    arts_db_descriptor_free(db);
    return;
  }
#ifdef ARTS_USE_GPU
  if (db->db_type == ARTS_DB_GPU) {
    pthread_rwlock_destroy(db->gpu_lock);
    arts_free(db->gpu_lock);
  }
  if (arts_node_info.gpu &&
      (db->db_type == ARTS_DB_GPU_PIN || db->db_type == ARTS_DB_GPU)) {
    arts_cuda_free_host(ptr);
    ptr = NULL;
  }
#endif
  if (ptr) {
    arts_free(ptr);
  }
}

/*
 * arts_db_deleter — shared_t deleter (called by route_table.c free_item once
 * the slot's lock count hits 0 with DELETE set).  Entry point that
 * consolidates DB teardown through the route_table generic dispatch.  The
 * cleanup logic itself lives in arts_db_free (hierarchical: cache_destructor
 * → cache_s → GPU-host free → struct).
 */
/* cb deleter (route_table deleter-by-kind for ARTS_GUID_DB).  External
 * linkage so route_table.c references it directly.  `self` is the cb object
 * pointer = &db->cache (cache is the first member), which aliases arts_db_s. */
void arts_db_deleter(void *self) { arts_db_free(self); }

#ifdef ARTS_DEBUG_TEARDOWN
void arts_db_sweep_detach(arts_shared_ptr_t h) {
  if (arts_shared_deleter(h) != arts_db_deleter) {
    return;
  }
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  if (db->db_type == ARTS_DB) {
    arts_db_sweep_open_items(db, h);
  }
}

/* After every other thread stopped: the round word read relaxed, and only on
 * a full home, since a cache-only stub carries no round. */
bool arts_db_sweep_leaves(arts_shared_ptr_t h) {
  if (arts_shared_deleter(h) != arts_db_deleter) {
    return false;
  }
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  return db->db_type == ARTS_DB && db->home_initialized &&
         (atomic_load_explicit(&db->destroy_round.due, memory_order_relaxed) &
          ARTS_DB_ROUND_BEGUN) != 0u;
}
#endif

/* Publish the DB cb deleter into the route_table's per-kind table at startup
 * (decoupled registration — see arts_route_table_register_deleter). */
__attribute__((constructor)) static void arts_db_register_cb_deleter(void) {
  arts_route_table_register_deleter(ARTS_GUID_DB, arts_db_deleter);
}

#ifdef ARTS_USE_GPU
/* The staging lock of an ARTS_DB_GPU block.  Writer-preferring: staging and
 * the LC merges must not starve behind CPU EDTs that keep the read side
 * across their whole bodies. */
static pthread_rwlock_t *db_gpu_lock_create(void) {
  pthread_rwlock_t *lock =
      (pthread_rwlock_t *)arts_malloc(sizeof(pthread_rwlock_t));
  pthread_rwlockattr_t attr;
  pthread_rwlockattr_init(&attr);
  pthread_rwlockattr_setkind_np(&attr,
                                PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
  if (pthread_rwlock_init(lock, &attr) != 0) {
    ARTS_ERROR("db: the GPU staging lock could not be initialized");
  }
  pthread_rwlockattr_destroy(&attr);
  return lock;
}
#endif

/* A coherent block whose create takes no hold (ARTS_DB_PROP_NO_ACQUIRE),
 * built on its home with the home as holder (ARTS_DB_INIT_CREATOR_HOME),
 * whether the create ran there or came from another rank: the
 * creator never acquires or releases, so the home is the sole idle owner.
 * The init seeded the creator's hold, but nothing tracks or releases a hold
 * for a create that takes none, so the seed is undone while the descriptor
 * is still private.  Left in place, the unreleased hold blocks every future
 * writer. */
static void db_create_no_acquire_idle(struct arts_db_s *db) {
  /* The creator was given no storage, so any create-time claim to a reader
   * copy of it is false and goes with the write hold. */
  arts_db_create_retract_creator_copy(db);
#if defined(ARTS_VALIDITY_EXCL)
#if defined(ARTS_RETENTION_RETAIN)
  /* RETAIN: data lives with the owner, not the home — with no creator hold
   * there is no owner unless we make one.  This rank, the block's home,
   * becomes the IDLE data owner with owner-bit set but rw_st=IDLE, wc=0.  Its
   * buffer does not exist yet: with no creator to place it for, the first
   * user allocates it — a remote writer in the buffer it prepares for the
   * migration, which then carries the size and no bytes, or the acquiring
   * thread when the first user is local.  lock_state is the idle directory
   * naming this rank as owner. */
  atomic_store_explicit(&db->cache.cache_state,
                        CACHE_MAKE_FULL(1u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                                        ARTS_EXCL_NO_TARGET, 0u, 0u),
                        memory_order_relaxed);
  atomic_store_explicit(&db->lock_state,
                        LOCK_MAKE(EXCL_PHASE_IDLE, arts_global_rank_id, 0u, 0u),
                        memory_order_relaxed);
#else  /* ARTS_RETENTION_PURGE */
  /* PURGE: the home holds the canonical buffer and grants from it; both words
   * go idle, so the first request is granted rather than blocked behind a
   * hold no EDT will ever release. */
  atomic_store_explicit(&db->cache.cache_state, 0ULL, memory_order_relaxed);
  atomic_store_explicit(&db->lock_state, 0ULL, memory_order_relaxed);
#endif /* ARTS_RETENTION_* */
#elif defined(ARTS_VALIDITY_FLUSH)
  /* An arm that keeps no permission state has no seed to undo: the
   * retraction above is the whole normalization. */
#else
  /* Grant-bearing arms: this rank becomes the idle owner — possession, and no
   * hold under it.  The directory already names it: the init made it the
   * holder where the home revokes, and this possession is the whole directory
   * where grants come back unasked.  No request can be queued yet, so there
   * is nothing to serve. */
  atomic_store_explicit(&db->cache.writer_count, ARTS_GRANT_SEED_IDLE,
                        memory_order_relaxed);
#endif
}

/*
 * db_home_descriptor — the one builder of a block's descriptor on its home
 * rank, private until the caller installs it.
 *
 * `req` is the create of a creator on another rank, NULL for a create on
 * this rank, and the init kind follows from it: a create on this rank, and
 * the create of a creator that takes no hold, make the home the block's
 * holder (ARTS_DB_INIT_CREATOR_HOME, normalized to the idle owner where the
 * create takes no hold); the create of an acquiring creator makes that
 * creator the holder the home names, on the home's roster
 * (ARTS_DB_INIT_HOME_RECV).  Only ARTS_DB is homed on another rank.
 *
 * `acquires` says whether the create takes the creator's hold, which also
 * decides who allocates the payload.  A create on this rank that acquires has
 * its first user right here and allocates for it, while one that does not
 * leaves the buffer to the first acquirer (arts_db_buf_ensure); for a creator
 * on another rank the arm decides whether the home holds a buffer from the
 * create (arts_db_create_install_home_buffer), and a create that takes no
 * hold gives it none.
 */
static struct arts_db_s *
db_home_descriptor(arts_guid_t guid, uint64_t len, arts_db_types_t db_type,
                   bool acquires,
                   const struct arts_msg_db_create_packet_s *req) {
  uint64_t span = db_descriptor_span(db_type, len);
  struct arts_db_s *db = (struct arts_db_s *)db_descriptor_alloc(db_type, span);
  if (db == NULL) {
    /* A silent NULL_GUID here would surface as arbitrary downstream
     * failures instead of the real cause. */
    ARTS_ERROR("arts_db_create: descriptor allocation of %lu bytes failed",
               (unsigned long)span);
  }
  /* The allocation is not necessarily zeroed: the descriptor is zeroed before
   * its init, an inline payload is not (its contents are unspecified by
   * contract).  Lifecycle and deleter come with the route table's cb at the
   * install; self_cb, the alias to that cb, is armed by the caller once the
   * cb is made. */
  memset(db, 0, sizeof(*db));
#ifdef ARTS_GPU_LAYOUT
  atomic_store_explicit(&db->version, 0u, memory_order_relaxed);
  db->time_stamp = 0;
  db->gpu_lock = NULL;
#endif
#ifdef ARTS_USE_GPU
  if (db_type == ARTS_DB_GPU) {
    db->gpu_lock = db_gpu_lock_create();
  }
#endif
  db->db_type = db_type;
  /* Every DB — coherent or not — records its payload length in the cache.
   * Size lives here (cache->db_size), not in a separate per-object header: a
   * DB always carries its own length. */
  struct arts_db_cache_s *cache = &db->cache;
  atomic_store_explicit(&cache->db_size, len, memory_order_relaxed);
  cache->db_guid = guid;
  if (db_type == ARTS_DB) {
    /* ARTS_DB enters the coherence protocol at create time. */
    bool remote = (req != NULL);
    arts_db_cache_init(cache, guid, len,
                       (remote && acquires) ? ARTS_DB_INIT_HOME_RECV
                                            : ARTS_DB_INIT_CREATOR_HOME,
                       remote ? req->header.rank : arts_global_rank_id);
    if (!acquires) {
      db_create_no_acquire_idle(db);
    }
#ifdef ARTS_USE_CXL
    /* The block's slot, in place while the cache is still private.  Its
     * creator mints it: here for a create on this rank, before its create
     * leaves for a creator on another rank, whose create names it.  After the
     * cache's init, which is what zeroes the field, and before the buffer
     * install, which adopts the slot on the residency that keeps no copy, and
     * the route install.  Inside the coherent branch on purpose — a kind that
     * keeps no coherence state has no funnel to read a slot. */
    if (remote) {
      (void)arts_db_cxl_slot_record(cache, req->cxl_addr);
    } else {
      (void)arts_db_cxl_slot_create(cache);
    }
#endif
    if (acquires && remote) {
      /* The target of the creator's first publish or write-back, on the arms
       * whose home holds one: it exists before either can arrive. */
      arts_db_create_install_home_buffer(cache, len);
    } else if (acquires && len > 0) {
      /* The creator's own buffer, placed on the creating thread's node: the
       * pointer the create hands out points into its payload, and the write
       * half of the hold's release publishes what the creator writes there.
       * No initial value: the payload an acquiring create hands out is
       * uninitialized by contract. */
      arts_db_buf_install(cache, /*new_version=*/1, /*data_payload=*/NULL,
                          len);
    }
  }
  /* The GPU kinds (ARTS_DB_GPU_PIN, ARTS_DB_GPU) live on their creating rank
   * and have no DB-level coherence: the embedded cache stays zeroed. */
#ifdef ARTS_USE_GPU
  if (db_type == ARTS_DB_GPU) {
    /* The shadow descriptor: this subtype keeps no coherence state, so the
     * zero fill is every atomic member's initial value. */
    struct arts_db_s *shadow =
        (struct arts_db_s *)(((char *)db) + sizeof(struct arts_db_s) + len);
    memset(shadow, 0, sizeof(*shadow));
    shadow->db_type = db_type;
    atomic_store_explicit(&shadow->cache.db_size, len, memory_order_relaxed);
    shadow->cache.db_guid = guid;
  }
#endif
  return db;
}

/* Install a descriptor a create built on this rank, named by the control
 * block made for it (its self_cb), on the fresh path: its name was issued by
 * the caller on the block's home, or taken from the caller's lease of the
 * home's names, and the caller has named it to no other thread, so no other
 * reservation of it can exist on this rank and the install cannot lose; a
 * loss ends the run.  The slot takes over the ref `cb` carries. */
static void db_create_install(arts_shared_ptr_t cb, arts_guid_t guid) {
  assert(arts_db_start(guid) == guid &&
         "a data block installs under its start");
  /* The install hands the passed ref to the slot before it writes the cb's
   * home and drains on it, so it runs under a ref of this call's own. */
  arts_shared_ptr_t pin = arts_shared_copy(cb);
  if (!arts_route_table_install_handle_fresh(cb, guid)) {
    ARTS_ERROR("arts_db_create: data block %lu: a freshly issued GUID found "
               "its route slot taken",
               (unsigned long)guid);
  }
  arts_shared_release(&pin);
}

/* A creator's descriptor, built privately on this rank, entering the route
 * table: the creator's hold is recorded on the created-DB list when the
 * create takes one (that list's reference keeps the descriptor for the
 * creator's later operations on its block), the descriptor installs, and the
 * pointer handed out is its image, NULL for a create that takes no hold. */
static void db_create_enter(struct arts_db_s *db, arts_guid_t guid,
                            bool acquires, void **addr) {
  arts_shared_ptr_t cb = arts_route_table_make_handle(db, guid, ARTS_GUID_DB);
  db->self_cb = cb;
  if (acquires) {
    arts_db_auto_acquire(arts_shared_copy(cb), guid);
  }
  db_create_install(cb, guid);
  *addr = acquires ? arts_db_user_ptr(db) : NULL;
}

/* The request of this rank's lease of (home, cls) that a take or an
 * installer's closing step decided (`out`), counted and sent. */
static void db_name_refill_send(unsigned int home, unsigned int cls,
                                const struct arts_db_lease_out_s *out) {
  struct arts_msg_name_refill_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_NAME_REFILL);
  p.waiting_edt = out->waiting_edt;
  p.cls = (uint16_t)cls;
  p.want = (uint16_t)out->want;
  p.waiting = (uint16_t)out->waiting;
  p.pad = 0;
  INCREMENT_NUM_DB_NAME_REFILL_BY(1);
  arts_transport_send_async((int)home, (char *)&p, sizeof(p));
}

/* A name of class `cls` homed on `home`, another rank, from this rank's lease
 * of (home, cls), and in *source where the lease had it (0 this rank's share,
 * 1 a batch).  A lease that holds none has this worker sleep on its node,
 * which the installer of the home's batch posts once it wrote the name into
 * it: the one wait of a create. */
static arts_guid_t db_name_lease(unsigned int home, unsigned int cls,
                                 unsigned int *source) {
  struct arts_db_lease_s *lease = arts_db_lease_of(home, cls);
  struct arts_db_lease_waiter_s node;
  sem_init(&node.posted, 0, 0);
  node.edt = arts_current_edt != NULL ? arts_current_edt->guid : NULL_GUID;
  struct arts_db_lease_out_s out;
  enum arts_db_lease_act_e act = arts_db_lease_take(lease, &node, &out);
  if (act == ARTS_DB_LEASE_ASK) {
    db_name_refill_send(home, cls, &out);
  }
  arts_guid_t name = out.name;
  *source = out.source;
  if (name == NULL_GUID) {
    while (sem_wait(&node.posted) != 0) {
      if (errno != EINTR) {
        ARTS_ERROR("arts_db_create: a wait for a name of size class %u homed "
                   "on rank %u failed: %s",
                   cls, home, strerror(errno));
      }
    }
    name = arts_db_name_make(home, cls, node.slot);
    *source = 1u;
  }
  sem_destroy(&node.posted);
  return name;
}

/* A create of a coherent block homed on another rank.  Its name comes from
 * this rank's lease of the home's names of its class (db_name_lease), its
 * slot from the store (CXL), and an acquiring creator builds its descriptor
 * here, installs it and holds it before the create leaves, so every message
 * the home sends this rank about the block after its own install finds it.
 * MSG_DB_CREATE carries the name; nothing waits for an answer.  Where the
 * home answers with the creator's first credit (ARTS_DB_CREATE_ANSWERS, a
 * block with bytes), the creator takes a count of its descriptor for that
 * answer and names the descriptor as the create's token.  One that takes no
 * hold builds nothing and is on no roster. */
static arts_guid_t db_create_remote(unsigned int home, uint64_t len,
                                    bool acquires, void **addr) {
  /* A progress thread asleep here could be the installer that must post
   * it. */
  assert(arts_thread_info.role != ARTS_ROLE_PROGRESS &&
         "a block homed on another rank is created by a worker");
  unsigned int cls = (unsigned int)arts_db_szhint_encode(len);
  unsigned int source;
  arts_guid_t guid = db_name_lease(home, cls, &source);
#ifdef ARTS_USE_CXL
  uint64_t slot = arts_db_cxl_slot_mint(len);
#endif
  uint64_t token = 0;
  if (acquires) {
    /* The cache-only descriptor: arts_db_cache_stub_size() spans cache +
     * db_type but not the home fields, which this rank never touches. */
    uint64_t stub_sz = arts_db_cache_stub_size();
    struct arts_db_s *db =
        (struct arts_db_s *)arts_malloc_aligned(stub_sz, ARTS_CACHE_LINE_SIZE);
    memset(db, 0, stub_sz);
    db->db_type = ARTS_DB;
    arts_db_cache_init(&db->cache, guid, len, ARTS_DB_INIT_CREATOR_REMOTE,
                       arts_global_rank_id);
#ifdef ARTS_USE_CXL
    /* Still private: the slot is in place before the buffer install, which
     * adopts it on the residency that keeps no copy, and before anything can
     * be admitted to the block or handed a pointer into it. */
    (void)arts_db_cxl_slot_record(&db->cache, slot);
#endif
    /* CREATOR_REMOTE init installs no buffer; the creator's writes land in
     * this one, which its release publishes. */
    if (len > 0) {
      arts_db_buf_install(&db->cache, /*new_version=*/1,
                          /*data_payload=*/NULL, len);
    }
#if ARTS_DB_CREATE_ANSWERS
    if (len > 0) {
      atomic_store_explicit(&db->cache.credit_owed, (uint8_t)1,
                            memory_order_relaxed);
    }
#endif
    db_create_enter(db, guid, true, addr);
#if ARTS_DB_CREATE_ANSWERS
    if (len > 0) {
      arts_db_axis_take(db);
      token = arts_db_token(db);
    }
#endif
  } else {
    *addr = NULL;
  }
  struct arts_msg_db_create_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CREATE);
  p.db_guid = guid;
  p.db_size = len;
  p.token = token;
#ifdef ARTS_USE_CXL
  p.cxl_addr = slot;
#endif
  p.flags = acquires ? ARTS_DB_PROP_NONE : ARTS_DB_PROP_NO_ACQUIRE;
  p.source = (uint8_t)source;
  memset(p.pad, 0, sizeof(p.pad));
  arts_transport_send_async((int)home, (char *)&p, sizeof(p));
  return guid;
}

#ifdef ARTS_DEBUG_INJECTION
void (*arts_db_create_arrival_hook)(arts_guid_t name, int stage) = NULL;
void (*arts_db_name_batch_hook)(unsigned int cls, unsigned int rank,
                                uint32_t count, int stage) = NULL;
#define DB_ARRIVAL_STEP(name, stage)                                           \
  do {                                                                         \
    if (arts_db_create_arrival_hook != NULL) {                                 \
      arts_db_create_arrival_hook((name), (stage));                            \
    }                                                                          \
  } while (0)
#define DB_BATCH_STEP(cls, rank, count, stage)                                 \
  do {                                                                         \
    if (arts_db_name_batch_hook != NULL) {                                     \
      arts_db_name_batch_hook((cls), (rank), (count), (stage));                \
    }                                                                          \
  } while (0)
#else
#define DB_ARRIVAL_STEP(name, stage) ((void)0)
#define DB_BATCH_STEP(cls, rank, count, stage) ((void)0)
#endif

#if ARTS_DB_CREATE_ANSWERS
/* The creator's first credit, sent to the creator for a create whose token
 * is not 0: the home buffer's wire advertisement plus a fresh pairing txid,
 * receiver-minted by the rendezvous contract.  No expectation is registered
 * at issue time (a commit that carries the txid registers its pairing on
 * arrival), so a credit the creator never uses is only a burned counter
 * value.  A home buffer no registered slab holds teaches none.  It reads the
 * descriptor under the arrival's own count and the buffer under a count of
 * its own, so a destroy that retired the home meanwhile frees neither. */
static void
db_create_credit_answer(struct arts_db_s *db,
                        const struct arts_msg_db_create_packet_s *p) {
  struct arts_msg_db_create_return_packet_s a;
  arts_fill_packet_header(&a.header, sizeof(a), MSG_DB_CREATE_RETURN);
  a.token = p->token;
  a.db_guid = p->db_guid;
  a.credit_addr = 0;
  a.credit_rkey = 0;
  a.credit_txid = 0;
  arts_shared_ptr_t mh = arts_db_buf_acquire(&db->cache);
  struct arts_db_buffer_s *home_buf =
      (struct arts_db_buffer_s *)arts_shared_get(mh);
  uint64_t addr = 0, rkey = 0;
  if (home_buf != NULL &&
      arts_net_rdzv_local(home_buf->data, p->db_size, &addr, &rkey)) {
    a.credit_addr = addr;
    a.credit_rkey = rkey;
    a.credit_txid = arts_net_rdzv_txid_next();
  }
  arts_db_buf_release(&mh);
  arts_transport_send_async((int)p->header.rank, (char *)&a, sizeof(a));
}
#endif

/* A create's arrival at its home, on the progress thread that dispatches it.
 * The name was handed to the sender by rule (its share) or by a batch, and no
 * other create of it is in flight.  The home builds its descriptor
 * privately, has the allocator cover, mark and count the name
 * (arts_db_names_arrive), then installs the block into the name's route slot
 * through the out-of-order engine's reservation: the slot that messages of the
 * block which arrived first reserved and parked on, or a new one, whose parked
 * messages the install's drain runs on the installed block.  From the install's
 * home store every resolution at the home finds the block live (one that
 * pinned it before that store parks for the install's drain instead), so a
 * destroy can begin and even end its round before this body's drain finishes;
 * nothing after the install writes the name's allocator state.  The credit
 * answer follows the install. */
void arts_handler_db_create(const struct arts_msg_db_create_packet_s *p) {
  unsigned int creator = p->header.rank;
  arts_guid_t guid = p->db_guid;
  unsigned int cls = (unsigned int)ARTS_GUID_DB_GET_SZHINT(guid);
  uint64_t slot = arts_db_name_slot(guid);
  bool acquires = (p->flags & ARTS_DB_PROP_NO_ACQUIRE) == 0;
#ifndef NDEBUG
  if (arts_guid_get_rank(guid) != arts_global_rank_id ||
      creator == arts_global_rank_id ||
      cls != (unsigned int)arts_db_szhint_encode(p->db_size) ||
      arts_db_start(guid) != guid || p->source > 1u) {
    ARTS_ERROR("arts_db_create: rank %u created a block of %llu bytes homed "
               "here under %lu, which no name of its lease of this rank can "
               "be",
               creator, (unsigned long long)p->db_size, (unsigned long)guid);
  }
  if (p->source == 0u) {
    uint64_t k = arts_db_names_share(cls);
    if (k == 0u || slot / k != creator ||
        slot >= (uint64_t)arts_global_rank_count * k) {
      ARTS_ERROR("arts_db_create: rank %u created block %lu from its share, "
                 "outside that share of size class %u",
                 creator, (unsigned long)guid, cls);
    }
  }
#endif
#if !ARTS_DB_CREATE_ANSWERS
  assert(p->token == 0u && "no credit answer is owed on this cell");
#endif
  struct arts_db_s *db =
      db_home_descriptor(guid, p->db_size, ARTS_DB, acquires, p);
  arts_db_names_arrive(cls, slot, p->source, creator);
  arts_shared_ptr_t cb = arts_route_table_make_handle(db, guid, ARTS_GUID_DB);
  db->self_cb = cb;
  /* This body's own reference: the install's, which the drain runs on, and
   * its reads after the install. */
  arts_shared_ptr_t mine = arts_shared_copy(cb);
  DB_ARRIVAL_STEP(guid, 0);
  arts_sched_fuzz_point(); /* widen the window before the install commits */
  if (!arts_route_table_install_reserved(cb, guid)) {
    ARTS_ERROR("data block %lu: a create from rank %u found its home's slot "
               "taken",
               (unsigned long)guid, creator);
  }
  DB_ARRIVAL_STEP(guid, 1);
#if ARTS_DB_CREATE_ANSWERS
  if (p->token != 0u) {
    db_create_credit_answer(db, p);
  }
#endif
  arts_shared_release(&mine);
}

#if ARTS_DB_CREATE_ANSWERS
/* The credit answer, on the creator's descriptor its token names, which the
 * count the creator took for it keeps, retired or not.  The credit lands only
 * in an empty txid word: a refill already there (an acknowledgement, or on
 * EXCL·PURGE a write grant's landing) wins, and this answer's txid is never
 * used.  Every teacher writes the same address and key, the home's one
 * stable buffer, so they are stored relaxed before the compare-and-swap that
 * publishes them. */
void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  struct arts_db_cache_s *cache = &db->cache;
  if (p->credit_txid != 0u) {
    uint64_t none = 0u;
#if defined(ARTS_VALIDITY_FLUSH)
    atomic_store_explicit(&cache->home_line_addr, p->credit_addr,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_line_rkey, p->credit_rkey,
                          memory_order_relaxed);
    (void)atomic_compare_exchange_strong_explicit(
        &cache->flush_txid, &none, p->credit_txid, memory_order_release,
        memory_order_relaxed);
#elif defined(ARTS_VALIDITY_EXCL)
    atomic_store_explicit(&cache->home_pub_rdzv.addr, p->credit_addr,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_pub_rdzv.key, p->credit_rkey,
                          memory_order_relaxed);
    (void)atomic_compare_exchange_strong_explicit(
        &cache->home_pub_rdzv.txid, &none, p->credit_txid, memory_order_release,
        memory_order_relaxed);
#else
    atomic_store_explicit(&cache->home_pub_addr, p->credit_addr,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_pub_rkey, p->credit_rkey,
                          memory_order_relaxed);
    (void)atomic_compare_exchange_strong_explicit(
        &cache->home_pub_txid, &none, p->credit_txid, memory_order_release,
        memory_order_relaxed);
#endif
  }
  (void)atomic_exchange_explicit(&cache->credit_owed, (uint8_t)0,
                                 memory_order_relaxed);
  arts_db_axis_drop(db, 1u);
}
#endif

/* A refill request from `p`'s sender, on the home's progress thread.  The
 * batch takes at most `want` free names of the class from the allocator, in
 * the order of every take, and counts them against the sender before the
 * answer leaves.  A take that finds none answers an advance request with no
 * name and ends the run when a create of the sender waits on it. */
void arts_handler_db_name_refill(
    const struct arts_msg_name_refill_packet_s *p) {
  unsigned int rank = p->header.rank;
  unsigned int cls = p->cls;
  uint64_t want = p->want;
  if (cls >= ARTS_DB_CLASS_COUNT || want == 0u ||
      want > ARTS_DB_LEASE_BATCH_MAX || p->waiting > 1u ||
      rank == arts_global_rank_id) {
    ARTS_ERROR("data block names: rank %u asked for %lu names of size class "
               "%u (waiting %u), which no lease asks",
               rank, (unsigned long)want, cls, (unsigned int)p->waiting);
  }
  size_t bytes = sizeof(struct arts_msg_name_batch_packet_s) +
                 (size_t)want * sizeof(uint64_t);
  struct arts_msg_name_batch_packet_s *b =
      (struct arts_msg_name_batch_packet_s *)arts_malloc(bytes);
  uint64_t *slots = (uint64_t *)(b + 1);
  uint64_t n = arts_db_names_hand_out(cls, want, rank, slots);
  if (n == 0u && p->waiting != 0u) {
    arts_db_names_exhausted(cls, rank, p->waiting_edt);
  }
  arts_fill_packet_header(&b->header, sizeof(*b) + (size_t)n * sizeof(uint64_t),
                          MSG_DB_NAME_BATCH);
  b->cls = (uint16_t)cls;
  b->count = (uint16_t)n;
  b->pad = 0;
  DB_BATCH_STEP(cls, rank, (uint32_t)n, ARTS_DB_NAME_BATCH_BEFORE_SEND);
  arts_transport_send_async((int)rank, (char *)b,
                            (unsigned int)(sizeof(*b) + n * sizeof(uint64_t)));
  DB_BATCH_STEP(cls, rank, (uint32_t)n, ARTS_DB_NAME_BATCH_AFTER_SEND);
  arts_free(b);
}

/* A batch from `p`'s sender, the answer to this rank's one request out on
 * its lease of (sender, class), on a progress thread, which holds the lease's
 * request slot until the lease's closing step: it installs the batch, posts
 * each waiting create the batch serves, and then frees the slot or sends the
 * next request. */
void arts_handler_db_name_batch(const struct arts_msg_name_batch_packet_s *p) {
  unsigned int home = p->header.rank;
  unsigned int cls = p->cls;
  uint64_t n = p->count;
  if (cls >= ARTS_DB_CLASS_COUNT || n > ARTS_DB_LEASE_BATCH_MAX ||
      home == arts_global_rank_id ||
      p->header.size != sizeof(*p) + n * sizeof(uint64_t)) {
    ARTS_ERROR("data block names: rank %u answered a refill of size class %u "
               "with %lu names in a %lu-byte batch",
               home, cls, (unsigned long)n, (unsigned long)p->header.size);
  }
  struct arts_db_lease_s *lease = arts_db_lease_of(home, cls);
  if (n == 0u) {
    arts_db_lease_dry(lease);
  } else {
    uint64_t slots[ARTS_DB_LEASE_BATCH_MAX];
    memcpy(slots, p + 1, n * sizeof(uint64_t));
    arts_db_lease_install(lease, slots, n);
  }
  struct arts_db_lease_out_s out;
  for (;;) {
    enum arts_db_lease_act_e act = arts_db_lease_serve_next(lease, &out);
    if (act == ARTS_DB_LEASE_SERVE) {
      sem_post(&out.node->posted);
      continue;
    }
    if (act == ARTS_DB_LEASE_ASK) {
      db_name_refill_send(home, cls, &out);
    }
    break;
  }
}

/*
 * arts_db_create — Unified DataBlock creation.
 *
 * Handles all DB subtypes (ARTS_DB, ARTS_DB_GPU_PIN, ARTS_DB_GPU).  The home
 * is the hint's rank, or the no-hint policy's; a home that is no rank of the
 * run ends the run before anything is sent.  The block's name is one of its
 * home's.  On this rank the create issues it, builds the home's descriptor,
 * installs it on the GUID's empty slot and returns.  On another rank (ARTS_DB
 * only: a GPU kind lives on its creating rank and gets NULL_GUID with a
 * warning) the create takes the name from this rank's lease of the home's
 * names, an acquiring creator installs its own descriptor, and the create
 * leaves for the home without waiting for an answer; only a lease that holds
 * no name has the worker wait for one (db_name_lease).  Nothing names the
 * block before the create returns its GUID, and the pointer handed out is the
 * image in this rank's descriptor.
 */
arts_guid_t arts_db_create(void **addr, uint64_t len, arts_db_types_t db_type,
                           uint16_t flags, const arts_db_hint_t *hint) {
  if (len > ARTS_DB_SIZE_MAX) {
    ARTS_ERROR("arts_db_create: a block of %llu bytes exceeds the largest "
               "block, ARTS_DB_SIZE_MAX = %llu bytes",
               (unsigned long long)len, (unsigned long long)ARTS_DB_SIZE_MAX);
  }
#ifndef ARTS_USE_GPU
  /* The GPU subtype's descriptor carries a shadow image only the GPU
   * allocation path makes room for. */
  if (db_type == ARTS_DB_GPU) {
    ARTS_ERROR("arts_db_create: ARTS_DB_GPU needs a runtime built with the "
               "GPU path (ARTS_USE_GPU)");
  }
#endif
  TIME_DB_CREATE_START();
  /* Route resolution:
   *   hint == NULL                          -> policy-selected home
   *                                             (ARTS_NOHINT_DB_ROUNDROBIN;
   *                                             creator-local by default).
   *   hint->rank == ARTS_HINT_CURRENT_RANK -> caller explicitly requested
   *                                             current node.
   *   hint->rank == specific rank          -> caller-specified rank.
   */
  unsigned int rank;
  if (hint == NULL) {
#if ARTS_NOHINT_DB_ROUNDROBIN
    rank = atomic_fetch_add_explicit(&arts_node_info.db_rr_route, 1U,
                                     memory_order_relaxed) %
           arts_global_rank_count;
#else
    rank = arts_global_rank_id;
#endif
  } else if (hint->rank == ARTS_HINT_CURRENT_RANK) {
    rank = arts_global_rank_id;
  } else {
    rank = hint->rank;
  }
  if (rank >= arts_global_rank_count) {
    /* A rank past the run's last, or a placement sentinel other than
     * ARTS_HINT_CURRENT_RANK: no rank could answer a request sent there. */
    ARTS_ERROR("arts_db_create: hint rank %u names no rank of this run (%u "
               "ranks)",
               rank, arts_global_rank_count);
  }
  bool acquires = (flags & ARTS_DB_PROP_NO_ACQUIRE) == 0;
  if (rank != arts_global_rank_id && db_type != ARTS_DB) {
    /* The GPU kinds (ARTS_DB_GPU_PIN, ARTS_DB_GPU) live on the creator
     * rank.  Creating one on a different rank is a programming error —
     * return NULL_GUID.  Cross-rank distribution must use ARTS_DB. */
    ARTS_WARN("arts_db_create: only ARTS_DB (coherent) DataBlocks support "
              "remote create; %s cannot be homed on rank %u: a GPU kind "
              "lives on its creating rank. Returning NULL_GUID.",
              GET_DB_TYPE_NAME(db_type), rank);
    *addr = NULL;
    TIME_DB_CREATE_STOP();
    return NULL_GUID;
  }
  /* Counted before the block can be seen, so a record taken at an end its
   * install or request causes includes the create. */
  INCREMENT_NUM_DB_CREATE_BY(1);
  INCREMENT_BYTES_DB_CREATE_BY(len);
  if (!acquires) {
    INCREMENT_NUM_DB_CREATE_NO_ACQUIRE_BY(1);
  } else {
    /* The creator's hold is a write acquisition, held from the create on. */
    INCREMENT_NUM_DB_ACQUIRE_WRITE_BY(1);
    INCREMENT_NUM_DB_ACQUIRE_LOCAL_HIT_BY(1);
  }
  arts_guid_t guid;

  if (rank == arts_global_rank_id) {
    guid = arts_db_name_issue(len);
    struct arts_db_s *db = db_home_descriptor(guid, len, db_type, acquires,
                                              /*req=*/NULL);
    db_create_enter(db, guid, acquires, addr);
    ARTS_DEBUG("arts_db_create: DB[Guid:%lu, Type:%s, Size:%lu] "
               "created locally",
               guid, GET_DB_TYPE_NAME(db_type), len);
  } else {
    guid = db_create_remote(rank, len, acquires, addr);
    ARTS_DEBUG("arts_db_create: DB[Guid:%lu, Type:%s, Size:%lu] "
               "homed on rank %u",
               guid, GET_DB_TYPE_NAME(db_type), len, rank);
  }
  TIME_DB_CREATE_STOP();
  return guid;
}

static arts_shared_ptr_t db_release_hold(arts_guid_t word, arts_guid_t start,
                                         const char *what, bool keep);

/* A destroy at its turn: the block's start and the handle the released hold
 * kept (NULL for none), which the destroy drops once sent. */
struct db_destroy_op_s {
  arts_guid_t start;
  arts_shared_ptr_t held;
};
static_assert(sizeof(struct db_destroy_op_s) <= ARTS_EDT_QUEUE_ARGS,
              "a destroy fits a queued operation");

static void db_destroy_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct db_destroy_op_s op;
  memcpy(&op, args, sizeof(op));
  arts_send_db_destroy(op.start, op.held);
  arts_shared_release(&op.held);
}

static ARTS_ATTRIBUTE(__noinline__) void db_destroy_queued(
    struct arts_edt_queue_s *q, arts_guid_t start, arts_shared_ptr_t held) {
  struct db_destroy_op_s op = {.start = start, .held = held};
  arts_edt_queue_issue(q, ARTS_EDT_QUEUE_RETIRE_OP, start, db_destroy_run, &op,
                       sizeof(op));
}

/*
 * arts_db_destroy — destroy a DataBlock system-wide, from any rank.
 *
 * An acquire the calling EDT holds on the block (its own create's hold or a
 * dependence slot) is released first.  The destroy then goes to the block's
 * home, derived from the GUID: the home's destroy body retires a GPU kind,
 * which lives on its creating rank (its home) alone, and hands a coherent
 * block to its arm, which tears it down and notifies every caching rank.  A
 * home on this rank runs the destroy on the descriptor the released hold
 * named, and resolves the GUID when the EDT held nothing; a held descriptor
 * that is no longer live is a second destroy and ends the run, and a GUID
 * that resolves to no live block parks at the home (arts_db_resolve): its
 * block not yet installed, or a second destroy, which meets the next block
 * of the name.  A home on another rank gets the destroy by name, as a
 * message, which resolves there the same way.  Storage goes when the last
 * outstanding reference drops.  NULL_GUID names nothing and is warned of; any
 * other word whose home is no rank of this run names no block and ends the run
 * here, before any hold or table is searched.  Any other word names the block
 * of its start, which keeps the word's rank field and so is never NULL_GUID:
 * the hold is searched and the destroy sent by that start.  The implicit
 * release is a data operation of the running EDT on the block, and the destroy
 * a retire operation on it, behind every live operation of that EDT on the
 * block.
 */
void arts_db_destroy(arts_guid_t guid) {
  if (guid == NULL_GUID) {
    ARTS_WARN("arts_db_destroy called with NULL_GUID");
    return;
  }
  if (arts_guid_get_rank(guid) >= arts_global_rank_count) {
    ARTS_ERROR("arts_db_destroy: %lu names no data block (its home is no "
               "rank of this run)",
               (unsigned long)guid);
  }
  INCREMENT_NUM_DB_DESTROY_BY(1);

  /* Implicit release (OCR ocrDbDestroy semantics): the hold is released
   * first, and the handle it held is kept across the destroy. */
  arts_guid_t start = arts_db_start(guid);
  arts_shared_ptr_t held =
      db_release_hold(guid, start, "arts_db_destroy", true);
  struct arts_edt_queue_s *q = arts_current_edt_queue();
  if (q != NULL) {
    db_destroy_queued(q, start, held);
  } else {
    arts_send_db_destroy(start, held);
    arts_shared_release(&held);
  }
}

void arts_db_miss(arts_guid_t db_guid, const char *what) {
  ARTS_ERROR("data block %lu: %s found no block on rank %u",
             (unsigned long)db_guid, what, arts_global_rank_id);
}

arts_shared_ptr_t arts_db_resolve(arts_guid_t db_guid, const char *what,
                                  ooo_kind_t kind, const void *args,
                                  uint32_t args_size) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(db_guid);
  if (arts_guid_get_rank(db_guid) != arts_global_rank_id) {
    if (h == NULL) {
      arts_db_miss(db_guid, what);
    }
    return h;
  }
  /* At the home a body runs only on a live block: one pinned between its
   * arrival's install and that install's home store is not yet, and the
   * engine parks the message for the install's drain. */
  if (h != NULL && !arts_route_table_live(h, db_guid)) {
    arts_shared_release(&h);
  }
  if (h == NULL) {
    arts_ooo_dispatch_or_defer_guid(db_guid, kind, args, args_size);
  }
  return h;
}

/* The block's exact length where this rank knows it, else 0. */
static uint64_t db_length(const struct arts_db_s *db) {
  return atomic_load_explicit(&db->cache.db_size, memory_order_relaxed);
}

/* The exact length of the block that an acquired slot holds: its own record's,
 * or its descriptor's.  That is its pin's, or, for an alias of a GPU kind,
 * which carries the payload and no pin, the one before that inline payload. */
static uint64_t dep_length(const struct arts_dep_acq_s *rec) {
  if (rec->own_copy) {
    return rec->own_length;
  }
  if (rec->pin != NULL) {
    return db_length((const struct arts_db_s *)arts_shared_get(rec->pin));
  }
  assert(rec->subtype != ARTS_DB && rec->ptr != NULL &&
         "a hold knows its block");
  return db_length((const struct arts_db_s *)rec->ptr - 1);
}

#ifndef NDEBUG
/* A word of a block names a byte below the block's length: only the start
 * names a block of size zero, and where the exact length is known (`len` is not
 * 0) the offset is below it.  Where only the class's bound is known nothing is
 * checked. */
static void db_word_check(arts_guid_t word, arts_guid_t start, uint64_t len,
                          const char *what) {
  uint64_t offset = (uint64_t)word - (uint64_t)start;
  if (offset == 0 ||
      (ARTS_GUID_DB_GET_SZHINT(start) != 0 && (len == 0 || offset < len))) {
    return;
  }
  ARTS_ERROR("data block %lu: word %lu names byte %lu, past the block's %lu "
             "bytes (%s)",
             (unsigned long)start, (unsigned long)word, (unsigned long)offset,
             (unsigned long)len, what);
}
#define DB_WORD_CHECK(word, start, len, what)                                  \
  db_word_check((word), (start), (len), (what))
#else
#define DB_WORD_CHECK(word, start, len, what)                                  \
  ((void)(word), (void)(start), (void)(what))
#endif

/**********************DB MEMORY MODEL*************************************/

/* One EDT acquisition of a block, counted in the mode its owner slot carries
 * (the strongest any of the EDT's slots names the block in) where the slot is
 * handed to the block's arm, before the arm can publish the slot. */
static void db_acquire_census_mode(struct arts_dep_acq_s *rec,
                                   arts_db_access_mode_t mode) {
  if (mode == DB_MODE_RO) {
    INCREMENT_NUM_DB_ACQUIRE_READ_BY(1);
  } else if (mode == DB_MODE_RW) {
    INCREMENT_NUM_DB_ACQUIRE_WRITE_BY(1);
  }
  arts_dep_census_fired(rec);
}

#if ARTS_DB_CENSUS
_Static_assert((int)ARTS_ACQUIRE_UNKNOWN == ARTS_DB_SERVE_NONE &&
                   (int)ARTS_ACQUIRE_LOCAL == ARTS_DB_SERVE_LOCAL &&
                   (int)ARTS_ACQUIRE_REMOTE == ARTS_DB_SERVE_REMOTE,
               "a slot's census verdict is handed out as it is stored");
#endif

arts_dep_acquire_t arts_edt_dep_acquire(uint32_t slot) {
  arts_dep_acquire_t out = {.kind = ARTS_ACQUIRE_UNKNOWN, .wait_ns = 0u};
#if ARTS_DB_CENSUS
  const struct arts_edt_s *edt = arts_current_edt;
  if (edt == NULL || slot >= edt->depc || edt->dep_acq == NULL) {
    return out;
  }
  out.kind = (arts_acquire_kind_t)edt->dep_acq[slot].census;
#if ARTS_DB_ACQUIRE_TIMED
  out.wait_ns = edt->dep_acq[slot].wait_ns;
#endif
#else
  (void)slot;
#endif
  return out;
}

#ifndef NDEBUG
void arts_dep_acq_resolve_once(struct arts_edt_s *edt, uint32_t slot) {
  /* The resolver's own slot is unaccounted, so the zero edge, which needs its
   * account, cannot have been read here: 0 means the EDT is past its acquire
   * phase. */
  if (atomic_load_explicit(&edt->acquire_remaining, memory_order_relaxed) ==
      0u) {
    ARTS_ERROR("db: slot %u of EDT %p resolved after its acquire phase ended",
               slot, (void *)edt);
  }
  if (atomic_exchange_explicit(&edt->dep_acq[slot].resolved, (uint8_t)1,
                               memory_order_relaxed) != 0u) {
    ARTS_ERROR("db: slot %u of EDT[Guid:%lu] resolved twice", slot,
               (unsigned long)edt->guid);
  }
}
#endif

#ifdef ARTS_DEBUG_WAKE_GUID
/* edt->guid has one writer, the create, before the EDT can be made ready, so
 * every wake through a live entry is ordered after it. */
void arts_dep_waiter_check(const struct arts_edt_s *edt, arts_guid_t edt_guid,
                           unsigned int slot) {
  if (edt->guid != edt_guid) {
    ARTS_ERROR("db: a waiter for slot %u of EDT[Guid:%lu] points at %p, "
               "which no longer holds that EDT",
               slot, (unsigned long)edt_guid, (const void *)edt);
  }
}
#endif

/* The descriptor on this rank of depv[i]'s block, pinned, for a slot that
 * holds none yet; NULL when the out-of-order engine took the acquire instead.
 * A dependence names the block only after its create returned the name, so a
 * creating rank's own descriptor is installed by then, while the home's may
 * not be: a create homed on another rank does not wait for its arrival.  On
 * the block's home the acquire resolves the installed descriptor by lookup,
 * and a miss parks it on the name's route slot (arts_db_resolve), to re-fire
 * on the block the arrival's install drains it on (arts_db_acquire_refire).
 * On another rank it is that rank's first touch (arts_db_first_touch). */
static arts_shared_ptr_t acquire_resolve(struct arts_edt_s *edt,
                                         const arts_edt_dep_t *depv,
                                         uint32_t i) {
  arts_guid_t guid = edt->dep_acq[i].start;
  if (arts_guid_get_rank(guid) == arts_global_rank_id) {
    struct arts_ooo_args_db_acquire_s a = {
        .edt = edt,
        .slot = i,
        .serialized = arts_dep_is_serialized(depv, i),
#ifdef ARTS_DEBUG_WAKE_GUID
        .edt_guid = edt->guid,
#endif
    };
    return arts_db_resolve(guid, "an acquire", OOO_DB_ACQUIRE, &a, sizeof(a));
  }
  return arts_db_first_touch(guid);
}

/* The first touch takes ONE reservation of the block's route slot: its
 * occupant, or the first-touch cache this rank installs into that slot
 * (arts_db_cache_stub_install_into, which returns the occupant instead when
 * another install got there first). */
arts_shared_ptr_t arts_db_first_touch(arts_guid_t guid) {
  assert(arts_db_start(guid) == guid &&
         "a data block installs under its start");
  arts_route_item_t *slot;
  arts_route_table_reserve_or_lookup(guid, &slot);
  for (;;) {
    /* A returned slot answers for another GUID now (or none): follow the
     * GUID to the slot that names it. */
    if (atomic_load_explicit(&slot->key, memory_order_acquire) != guid) {
      arts_route_table_reserve_or_lookup(guid, &slot);
      continue;
    }
    arts_shared_ptr_t h = arts_shared_slot_load(&slot->value);
    if (h == NULL) {
      break;
    }
    /* The pinned cb's tag names the key its object was installed under; a
     * mismatch is a slot that changed hands between the key check and the
     * load. */
    if (arts_shared_tag(h) == (uint64_t)guid) {
      INCREMENT_NUM_ROUTE_PIN_BY(1);
      return h;
    }
    arts_shared_release(&h);
    arts_route_table_reserve_or_lookup(guid, &slot);
  }
  return arts_db_cache_stub_install_into(slot, guid);
}

/* acquire_one_dep — attempt the single DB dependency depv[i].
 *
 * On a synchronous resolve it writes the slot's acquire record (NULL is a
 * valid payload: a zero-size / version-0 / no-payload DB) and self-accounts
 * via arts_db_acquire_resolved;
 * when the EDT must park (a remote ownership/data round, or a block not yet
 * installed at its home) it leaves the slot to its one resolver (the frame a
 * plane's take hands the waiter to) or to its re-fire
 * (arts_db_acquire_refire), and does NOT account.  The block's descriptor is
 * the one a re-fire set as the slot's pin, or the one acquire_resolve finds;
 * either way its handle becomes the slot's pin, which the release consumes and
 * an alias copies.  The caller (arts_db_acquire_all / rw_fire_from_cursor)
 * has already filtered NULL_GUID / DB_MODE_SCALAR / pre-filled slots, so
 * depv[i] is a not-yet-acquired slot whose mode says its word is a block's,
 * and the record holds that block's start: the arm is handed the start, and
 * the slot's payload is recorded as the block's base. */
static void acquire_one_dep(struct arts_edt_s *edt, arts_edt_dep_t *depv,
                            uint32_t i) {
  struct arts_dep_acq_s *rec = &edt->dep_acq[i];
  arts_db_access_mode_t access_mode = depv[i].mode;
  unsigned int owner = arts_guid_get_rank(depv[i].guid);

  /* A word whose home is no rank of this run cannot be routed, and one with
   * a zero rank field can equal a route-table marker: it names no block, and
   * the run ends here, before any table is touched.  Any other word goes to
   * its home, where a word of no block misses. */
  if (owner >= arts_global_rank_count) {
    ARTS_ERROR("EDT %lu slot %u: %lu in mode %u names no data block (its "
               "home is no rank of this run)",
               (unsigned long)edt->guid, i, (unsigned long)depv[i].guid,
               (unsigned int)access_mode);
  }

  ARTS_INFO("Acquiring DB[Guid:%lu, AccessMode:%u, Owner:%u, Rank:%u] in "
            "EDT[Guid:%lu, Slot:%u]",
            rec->start, access_mode, owner, arts_global_rank_id, edt->guid, i);

  arts_shared_ptr_t h = rec->pin;
  rec->pin = NULL;
  if (h == NULL) {
    h = acquire_resolve(edt, depv, i);
    if (h == NULL) {
      return;
    }
  }
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);

  /* Coherent ARTS_DB path (any protocol, either read source): the arm's
   * arts_handler_db_acquire.  The handler resolves the slot in its own frame,
   * or publishes it to its one resolver and touches neither the slot nor the
   * EDT again.  So the subtype and the descriptor pin go in first: the handle
   * is MOVED into the slot's pin, which the resolver reads the descriptor
   * from and release_one_dep consumes, so the release reaches this
   * descriptor even after a destroy has retired its GUID. */
  if (db->db_type == ARTS_DB &&
      (access_mode == DB_MODE_RO || access_mode == DB_MODE_RW)) {
    rec->subtype = ARTS_DB;
    rec->pin = h;
    struct arts_db_acquire_args_s a = {
        .edt = edt, .db_guid = rec->start, .slot = i};
    db_acquire_census_mode(rec, access_mode);
    uint8_t census = arts_db_census_deciding();
    arts_handler_db_acquire(db, &a);
    arts_db_census_served(census);
    return;
  }

  /* The GPU kinds (ARTS_DB_GPU_PIN, ARTS_DB_GPU) live only on their creator
   * rank, and a coherent DB reaches here only in a mode outside the
   * coherence protocol (device-side sync modes): either way the local payload
   * is handed back, wherever the subtype keeps it.  The handle stays in the
   * slot as its pin, as a coherent one does: an alias copies it, and the
   * release drops it. */
  if (owner != arts_global_rank_id) {
    ARTS_WARN("arts_db_acquire_all: non-coherent DB[Guid:%lu, Type:%s] "
              "referenced from non-creator rank %u (owner=%u). Only ARTS_DB "
              "is internode relocatable.",
              rec->start, GET_DB_TYPE_NAME(db->db_type), arts_global_rank_id,
              owner);
  }
  rec->subtype = db->db_type;
  rec->pin = h;
  bool counted = access_mode == DB_MODE_RO || access_mode == DB_MODE_RW;
  if (counted) {
    db_acquire_census_mode(rec, access_mode);
  }
  arts_db_acquire_local_hit(edt, i, arts_db_user_ptr(db));
  if (counted) {
    arts_db_census_local_hit(edt, i);
  }
  arts_db_acquire_resolved(edt, i);
}

/* A dep the acquire phase resolves: a slot whose mode says its word is a
 * block's name (not DB_MODE_SCALAR's, a value),
 * naming a word other than NULL_GUID and carrying no pointer yet.  The mode
 * alone decides; a word that names no block ends the run at its acquire
 * (acquire_one_dep) or at its home.  A pure function of depv, which no frame
 * writes until the acquire phase ends.  A slot no satisfaction wrote (another
 * was satisfied twice) has no word either. */
static bool dep_needs_acquire(const arts_edt_dep_t *depv, uint32_t i) {
  return depv[i].guid != NULL_GUID && depv[i].mode != DB_MODE_SCALAR &&
         depv[i].ptr == NULL;
}

/* A dep that shares its block's one coherence acquisition with every other such
 * dep on the block.  One in a device-side internal mode (DB_MODE_LC_SYNC /
 * MEMSET and the like) does not: the coherence protocol does not acquire it,
 * and it resolves on its own per-mode terms. */
static bool dep_shares(const arts_edt_dep_t *depv, uint32_t i) {
  return dep_needs_acquire(depv, i) &&
         (depv[i].mode == DB_MODE_RO || depv[i].mode == DB_MODE_RW);
}

/* Up to this many deps that share, comparing each with the others is cheaper
 * than a table to find those on one block. */
#define DEP_FEW 16u

/* Up to this many places, inserting each slot of a walk at its own is cheaper
 * than a heap. */
#define DEP_INSERTED 64u

size_t arts_dep_order_room(const arts_edt_dep_t *depv, uint32_t depc) {
  uint32_t shares = depc;
  if (depc > DEP_FEW) {
    shares = 0u;
    for (uint32_t i = 0; i < depc; i++) {
      shares += dep_shares(depv, i) ? 1u : 0u;
    }
    if (shares > DEP_FEW) {
      /* A table, a power of two of entries that at most half fill, and then,
       * in its place, the shorter walk. */
      return (size_t)1 << (64 - __builtin_clzll(2u * (uint64_t)shares - 1u));
    }
  }
  /* An arm that serializes no write serializes nothing. */
  return arts_db_acquire_is_serialized(DB_MODE_RW) ? (size_t)shares + 1u : 0u;
}

/* The first entry a start looks at.  A search goes on to the first empty entry
 * or its own, so its length is bounded by the blocks met before it and, with
 * at most half the entries full, expected to be a few, given that the starts
 * spread evenly.  The runtime makes the names, and a program's many blocks of
 * one size are starts at one stride: one multiply crowds them into a few
 * entries at some strides, and the second one breaks that up. */
static inline size_t dep_table_first(arts_guid_t start, unsigned int bits) {
  uint64_t x = (uint64_t)start;
  x = (x ^ (x >> 32)) * 0xff51afd7ed558ccdull;
  x = (x ^ (x >> 33)) * 0xc4ceb9fe1a85ec53ull;
  return (size_t)(x >> (64u - bits));
}

/* Slot i joins the group of the block `owner` owns so far; returns the group's
 * owner: the stronger mode, since a write acquisition subsumes a read one, and
 * the lower slot among equals, which `owner` is.  An owner that gives way
 * keeps its list, behind it on the new owner's. */
static inline uint32_t dep_join(const arts_edt_dep_t *depv,
                                struct arts_dep_acq_s *acq, uint32_t owner,
                                uint32_t i) {
  if (depv[i].mode == DB_MODE_RW && depv[owner].mode == DB_MODE_RO) {
    acq[owner].alias = true;
    acq[i].next_alias = owner + 1u;
    return i;
  }
  acq[i].alias = true;
  acq[i].next_alias = acq[owner].next_alias;
  acq[owner].next_alias = i + 1u;
  return owner;
}

/* Moves the slot at `at` down to its place in the heap of the n slots of
 * `order`, whose top is the greatest start. */
static void dep_heap_down(uint32_t *order, uint32_t at, uint32_t n,
                          const struct arts_dep_acq_s *acq) {
  const uint32_t slot = order[at];
  while (at < n / 2u) {
    uint32_t child = 2u * at + 1u;
    if (child + 1u < n &&
        acq[order[child]].start < acq[order[child + 1u]].start) {
      child++;
    }
    if (acq[order[child]].start < acq[slot].start) {
      break;
    }
    order[at] = order[child];
    at = child;
  }
  order[at] = slot;
}

/* Adds slot i to a walk of n slots, which stays in order up to DEP_INSERTED of
 * them. */
static inline void dep_walk_add(uint32_t *order, uint32_t n, uint32_t i,
                                const struct arts_dep_acq_s *acq) {
  if (n < DEP_INSERTED) {
    for (; n > 0u && acq[order[n - 1u]].start > acq[i].start; n--) {
      order[n] = order[n - 1u];
    }
  }
  order[n] = i;
}

/* Orders a walk of n slots, more than DEP_INSERTED. */
static void dep_walk_sort(uint32_t *order, uint32_t n,
                          const struct arts_dep_acq_s *acq) {
  uint32_t k = DEP_INSERTED;
  while (k < n && acq[order[k - 1u]].start < acq[order[k]].start) {
    k++;
  }
  if (k == n) {
    return;
  }
  for (k = n / 2u; k-- > 0u;) {
    dep_heap_down(order, k, n, acq);
  }
  for (k = n - 1u; k > 0u; k--) {
    const uint32_t greatest = order[0];
    order[0] = order[k];
    order[k] = greatest;
    dep_heap_down(order, 0u, k, acq);
  }
}

/* An EDT acquires each distinct block ONCE.  The owner is the only slot of a
 * block that asks an arm for it; an alias shares the owner's payload pointer,
 * requests nothing and skips the arm's release, holding only its own buffer
 * ref and descriptor pin.  The owner carries the strongest mode any slot asks
 * for: a write released as a read is not exclusive and, on an arm whose
 * release is what carries the bytes home, is dropped outright.  Two copies of
 * one block inside one EDT would also be written back over each other, and the
 * copy the EDT never wrote through can be the one that lands last.
 *
 * A word 1..63 in a read or write slot has the start NULL_GUID, and it owns
 * its group like any other: its acquire ends the run, where an alias of an
 * owner that does not exist would wait for ever. */
uint32_t arts_dep_sort_and_classify(const arts_edt_dep_t *depv,
                                    struct arts_dep_acq_s *acq, uint32_t depc,
                                    uint32_t *order, size_t room) {
  /* The owners met so far: the first `met` places of two lists while they are
   * few, else a table in `order` of their slots plus one, 0 where empty. */
  const unsigned int bits =
      room > DEP_FEW + 1u ? (unsigned int)__builtin_ctzll(room) : 0u;
  arts_guid_t starts[DEP_FEW];
  uint32_t owners[DEP_FEW];
  uint32_t met = 0u;
  arts_guid_t greatest = NULL_GUID; /* no start in the lists is above it */
  uint32_t acquired = 0u;
  for (uint32_t i = 0; i < depc; i++) {
    if (!dep_needs_acquire(depv, i)) {
      acq[i].start = depv[i].guid;
      continue;
    }
    acquired++;
    const arts_guid_t start = arts_db_start(depv[i].guid);
    acq[i].start = start;
    if (!dep_shares(depv, i)) {
      continue;
    }
    if (bits == 0u) {
      assert(met < DEP_FEW);
      starts[met] = start; /* ends the search */
      uint32_t k = met;
      if (start > greatest) {
        greatest = start;
      } else {
        for (k = 0u; starts[k] != start; k++) {
        }
      }
      if (k == met) {
        owners[met++] = i;
      } else {
        owners[k] = dep_join(depv, acq, owners[k], i);
      }
      continue;
    }
    size_t k = dep_table_first(start, bits);
    while (order[k] != 0u && acq[order[k] - 1u].start != start) {
      k = (k + 1u) & (room - 1u);
    }
    order[k] =
        1u + (order[k] == 0u ? i : dep_join(depv, acq, order[k] - 1u, i));
  }
  if (room == 0u) {
    return acquired;
  }
  uint32_t n = 0u;
  if (bits == 0u) {
    for (uint32_t k = 0; k < met; k++) {
      if (arts_dep_is_serialized(depv, owners[k])) {
        dep_walk_add(order, n++, owners[k], acq);
      }
    }
  } else {
    for (uint32_t i = 0; i < depc; i++) {
      if (!acq[i].alias && dep_shares(depv, i) &&
          arts_dep_is_serialized(depv, i)) {
        dep_walk_add(order, n++, i, acq);
      }
    }
    if (n > DEP_INSERTED) {
      dep_walk_sort(order, n, acq);
    }
  }
  order[n] = ARTS_DEP_WALK_END;
  return acquired;
}

/* Ownership-serialized (RW cursor) dep? */
bool arts_dep_is_serialized(const arts_edt_dep_t *depv, uint32_t i) {
  return arts_db_acquire_is_serialized(depv[i].mode);
}

/* Decrement-and-maybe-schedule. Caller must not touch the EDT afterward.
 *
 * The decrement that reaches zero has acquired every frame's slot work, so it
 * alone may read the record whole: it hands each slot that resolved to a
 * payload the address of the byte its word names, the base plus the word's
 * offset from the block's start, in the public depv the EDT runs on, and
 * leaves every other slot as its satisfy left it (a fired slot's depv pointer
 * is NULL, so a slot that resolved to NULL reads the same either way). */
void arts_db_acquire_account(struct arts_edt_s *edt) {
  if (atomic_fetch_sub_explicit(&edt->acquire_remaining, 1u,
                                memory_order_acq_rel) == 1u) {
    arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
    const struct arts_dep_acq_s *acq = edt->dep_acq;
    for (uint32_t i = 0; i < edt->depc; i++) {
      if (depv[i].guid != acq[i].start) {
        DB_WORD_CHECK(depv[i].guid, acq[i].start, dep_length(&acq[i]),
                      "an acquire");
      }
      if (acq[i].ptr != NULL) {
        depv[i].ptr = (char *)acq[i].ptr +
                      ((uint64_t)depv[i].guid - (uint64_t)acq[i].start);
      }
    }
    arts_schedule_ready_edt(edt);
  }
}

/* The EDT whose serialized-acquire loop is in progress in THIS execution
 * context right now (the resume_k loop below records it for its own duration).
 * When a dep is resolved INTRA-RANK and synchronously — reached from inside
 * that running loop (a same-rank grant whose handler runs directly on this
 * rank, no wire) — the running loop already advances to the next dep, so it
 * must NOT re-enter (re-firing would recurse once per dep).  A resume that is
 * NOT for the acquire in progress here (a parked EDT woken by an inter-rank
 * grant or a release grant) sees a different (or NULL) value
 * and DOES re-enter to drive that EDT.  Execution-context state, not per-EDT
 * state. */
static ARTS_THREAD_LOCAL struct arts_edt_s *tl_acquiring = NULL;

/* ===== Flat resume trampoline ==========================================
 * A grant/drain that secures a dep for a PARKED EDT (one that is not the EDT
 * whose acquire loop is currently running, i.e. edt != tl_acquiring) must
 * resume that EDT's serialized acquire — but it MUST NOT call
 * rw_fire_from_cursor inline: that EDT's loop would then nest on top of the
 * currently-running loop (continuation recursion, O(depth) stack and O(depc²)
 * repeated work).  Instead the woken EDT is appended to a thread-local
 * worklist and the resume runs FLAT: when control returns to the top level
 * (no acquire loop in progress, tl_acquiring == NULL) the drain below walks
 * the worklist in a while loop, calling rw_fire_from_cursor once per entry.
 * Re-entrancy-guarded (tl_in_drain) + top-level-guarded (tl_acquiring) so
 * rw_fire_from_cursor can never appear twice on the stack.
 *
 * An entry carries one account the EDT still owes, and the drain issues it
 * only after the walk.  Every walk therefore runs while the EDT is
 * unschedulable, and the account that may schedule it is the frame's last
 * touch.  The same owed account keeps the raw pointer valid: an EDT that
 * cannot be scheduled has not run, so the reference arts_handle_ready_edt took
 * for the runnable phase is still held.  The entry never names the EDT by its
 * GUID, which may name a later EDT once this one completes. */
struct resume_entry_s {
  struct arts_edt_s *edt;
#if ARTS_IDLE_CAUSED
  /* What the EDT becomes runnable by if this entry's account schedules it: the
   * acquisition whose resolution made the entry. */
  uint8_t idle_cause;
#endif
};
static ARTS_THREAD_LOCAL struct resume_entry_s *tl_resume_buf = NULL;
static ARTS_THREAD_LOCAL uint32_t tl_resume_len = 0;
static ARTS_THREAD_LOCAL uint32_t tl_resume_cap = 0;
static ARTS_THREAD_LOCAL bool tl_in_drain = false;

/* Continuation-ownership signal for the resume_k loop: set when the dep the
 * loop just fired was resolved IN-FRAME (a synchronous local resolve or a
 * same-thread nested serve — arts_db_rw_secure / arts_db_acquire_resolved with
 * edt == tl_acquiring).  The loop continues ONLY on this signal; otherwise it
 * breaks and the serving side owns the continuation (its arts_db_rw_secure
 * enqueued the flat resume on its own thread).  A cursor comparison cannot
 * make this call: a CONCURRENT other-thread serve also advances the cursor, and
 * reading "advanced" as "resolved in-frame" lets two threads drive the same
 * EDT's loop at once — double-firing the next dep (double count, one release,
 * and a double acquire_remaining account).  Being thread-local, this flag is
 * untouchable by other threads' serves, so ownership is race-free. */
static ARTS_THREAD_LOCAL bool tl_inline_advanced = false;

static void resume_enqueue(struct arts_edt_s *edt, uint8_t idle_cause) {
  if (tl_resume_len == tl_resume_cap) {
    uint32_t ncap = tl_resume_cap ? tl_resume_cap * 2u : 16u;
    tl_resume_buf = (struct resume_entry_s *)arts_realloc(
        tl_resume_buf, ncap * sizeof(struct resume_entry_s));
    tl_resume_cap = ncap;
  }
  struct resume_entry_s *entry = &tl_resume_buf[tl_resume_len++];
  entry->edt = edt;
#if ARTS_IDLE_CAUSED
  entry->idle_cause = idle_cause;
#else
  (void)idle_cause;
#endif
}

static inline uint8_t resume_entry_cause(const struct resume_entry_s *entry) {
#if ARTS_IDLE_CAUSED
  return entry->idle_cause;
#else
  (void)entry;
  return ARTS_IDLE_NONE;
#endif
}

#if ARTS_IDLE_CAUSED
/* The EDT one of whose unserialized slots this thread re-fires: a resolution
 * in that frame ends a wait, where one in the acquire phase's own frame ended
 * none.  Compared, never followed. */
static ARTS_THREAD_LOCAL const struct arts_edt_s *tl_refired;
#endif

/* The cause under which the frame that fired a slot of `edt` and resolved it
 * on the spot accounts it. */
static inline uint8_t on_the_spot_cause(const struct arts_edt_s *edt) {
#if ARTS_IDLE_CAUSED
  return edt == tl_refired ? ARTS_IDLE_ACQUIRE_LOCAL : arts_idle_cause;
#else
  (void)edt;
  return ARTS_IDLE_NONE;
#endif
}

/* What a slot its resolver took from a park makes the EDT runnable by: the
 * verdict that resolver recorded before the cursor step. */
static inline uint8_t parked_slot_cause(const struct arts_edt_s *edt,
                                        unsigned int slot) {
#if ARTS_IDLE_CAUSED
  return arts_db_census_idle_cause(edt->dep_acq[slot].census);
#else
  (void)edt;
  (void)slot;
  return ARTS_IDLE_NONE;
#endif
}

/* A home-rank acquire the out-of-order engine parked on its block's route
 * slot (acquire_resolve), run by the thread that drains it, on the block the
 * engine pinned (`item`): the slot re-fires on that block, never on a second
 * resolution of its name.  The slot is unaccounted and parked, so nothing
 * else touches its record or the EDT's acquire state, and the EDT is valid
 * while acquire_remaining counts the slot.  A serialized slot is the one the
 * walk is parked at: its re-fire is a resume entry, carrying one account of
 * its own, added while the slot's account is still owed.  What the slot waited
 * for until here, its block's install, is a wait on this rank. */
void arts_db_acquire_refire(void *item, void *args) {
  const struct arts_ooo_args_db_acquire_s *a =
      (const struct arts_ooo_args_db_acquire_s *)args;
  struct arts_edt_s *edt = a->edt;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_dep_waiter_check(edt, a->edt_guid, a->slot);
#endif
  struct arts_db_s *db = (struct arts_db_s *)item;
  edt->dep_acq[a->slot].pin = arts_shared_copy(db->self_cb);
  if (a->serialized) {
    unsigned int owed = atomic_fetch_add_explicit(&edt->acquire_remaining, 1u,
                                                  memory_order_relaxed);
    assert(owed > 0u && "a parked slot's account is still owed");
    (void)owed;
    resume_enqueue(edt, ARTS_IDLE_ACQUIRE_LOCAL);
  } else {
#if ARTS_IDLE_CAUSED
    const struct arts_edt_s *outer = tl_refired;
    tl_refired = edt;
#endif
    acquire_one_dep(edt, (arts_edt_dep_t *)arts_get_depv(edt), a->slot);
#if ARTS_IDLE_CAUSED
    tl_refired = outer;
#endif
  }
  arts_db_drain_resume_list();
}

/* Drain the resume worklist as a flat loop — see db.h.  No-op when called from
 * inside an acquire loop (tl_acquiring != NULL) or an in-progress drain — the
 * outermost caller owns it, so a wake enqueued deep in the nest is picked up by
 * that single top-level while loop, never by a nested rw_fire_from_cursor. */
static void rw_fire_from_cursor(struct arts_edt_s *edt);
void arts_db_drain_resume_list(void) {
  if (tl_acquiring != NULL || tl_in_drain) {
    return;
  }
  tl_in_drain = true;
  while (tl_resume_len > 0) {
    struct resume_entry_s e = tl_resume_buf[--tl_resume_len];
    rw_fire_from_cursor(e.edt); /* flat: tl_acquiring is NULL here */
    uint8_t cause = arts_idle_cause_enter(resume_entry_cause(&e));
    arts_db_acquire_account(e.edt);
    arts_idle_cause_leave(cause);
  }
  tl_in_drain = false;
}

void arts_db_resume_list_free(void) {
  arts_free(tl_resume_buf);
  tl_resume_buf = NULL;
  tl_resume_len = 0;
  tl_resume_cap = 0;
}

/* resume_k loop: walk the serialized deps from the cursor, firing each.  A dep
 * that resolves LOCALLY advances the cursor (arts_db_acquire_resolved — advance
 * only, no re-fire) and the loop picks up the next one; a dep that PARKS (its
 * grant is not local) leaves the cursor put and we return — the matching async
 * grant re-enters here (arts_db_rw_secure enqueues, the drain calls) to
 * continue.  Driving the
 * walk as a LOOP (not the handler re-firing recursively) keeps the stack O(1)
 * however many serialized deps resolve in a row — required for EXCL, where RW
 * AND RO are both serialized so an EDT can have very many serialized deps. */
static void rw_fire_from_cursor(struct arts_edt_s *edt) {
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  const uint32_t *walk = edt->rw_sorted; /* decided ONCE in acquire_all */
  if (walk == NULL) {
    return;
  }
  /* A walk can run beneath another's acquire_one_dep, on another EDT that
   * frame made ready, and sets the signal for its own deps: both words come
   * back as the enclosing walk left them, so that walk reads the outcome of
   * its own dep. */
  struct arts_edt_s *prev_acquiring = tl_acquiring;
  bool prev_inline_advanced = tl_inline_advanced;
  tl_acquiring = edt;
  /* An alias is not on the walk.  It holds no acquisition of its own, so it can
   * neither wait on another EDT's release nor be waited on, and there is
   * nothing about it to order: the owner's resolve hands it the block's
   * payload (arts_db_fill_aliases).  Issuing an acquisition for it instead
   * would, under a protocol that lets one holder at a time write, queue the
   * request behind the EDT's own unreleased hold and self-deadlock. */
  uint32_t i;
  while ((i = walk[edt->rw_cursor]) != ARTS_DEP_WALK_END) {
    tl_inline_advanced = false;
    /* A dependence fires only for an EDT that still owes an account: once
     * every account is in, the EDT is scheduled and its acquire state belongs
     * to its run, so a walk arriving here past that point would charge a
     * second acquisition to a task that is already running. */
    assert(atomic_load_explicit(&edt->acquire_remaining,
                                memory_order_relaxed) > 0u);
    acquire_one_dep(
        edt, depv,
        i); /* local hit advances the cursor; remote/contended parks */
    if (!tl_inline_advanced) {
      /* Parked: the serving side owns the continuation — its
       * arts_db_rw_secure enqueues the flat resume on its own thread.  Do NOT
       * infer "resolved" from cursor movement: a concurrent other-thread serve
       * also advances the cursor, and continuing here would put two threads in
       * the same EDT's loop (double-firing the next dep). */
      break;
    }
    /* resolved in-frame — the loop picks up the next serialized dep */
  }
  tl_acquiring = prev_acquiring;
  tl_inline_advanced = prev_inline_advanced;
}

/* Async grant resume — see db.h.  This is the path a slot's one resolver
 * takes when the slot is the serialized dep the walk is parked at (remote
 * grant / release grant / an in-frame serve).  The SYNCHRONOUS local resolve
 * does NOT come through here; it uses arts_db_acquire_resolved (advance only)
 * and the running loop picks up the next dep, so consecutive local resolves
 * never recurse.
 *
 * The frame this runs in grows by nothing: the two outcomes are a thread-local
 * flag and an append to the worklist, neither of which fires a dependence. */
bool arts_db_rw_secure(struct arts_edt_s *edt, unsigned int slot) {
  /* A wake follows an acquisition the walk issued, at the cursor. */
  assert(edt->rw_sorted != NULL && edt->rw_sorted[edt->rw_cursor] == slot);
  (void)slot;
  edt->rw_cursor++;
  /* If this resume is for THIS thread's in-flight EDT (a same-rank grant
   * whose handler ran synchronously inside the running loop), signal the
   * loop to continue — it owns the continuation.  Otherwise it is a PARKED
   * EDT woken by a grant: enqueue it for the flat resume drain (NOT an
   * inline rw_fire_from_cursor, which would nest on the running loop =
   * recursion).  Exactly one side continues the loop, never both. */
  if (edt != tl_acquiring) {
    resume_enqueue(edt, parked_slot_cause(edt, slot));
    return true;
  }
  tl_inline_advanced = true;
  return false;
}

/* Resolve ONE alias slot onto the block's payload: the same bytes at the same
 * address, the slot's own buffer ref (release drops one per slot) and its own
 * descriptor pin.
 *
 * `subtype` is the owner's, because it is the acquisition's: for a coherent
 * block the payload is a buffer's data and carries a ref; for a GPU-kind
 * block it is the descriptor's inline storage and carries none.
 *
 * `pin_src` is a handle on the descriptor the payload belongs to, borrowed from
 * the caller.  INVARIANT: an alias never ends with a buffer ref and no
 * descriptor pin, because a release that cannot derive the buffer from the
 * payload address finds it through the descriptor.  The pin is therefore
 * COPIED from the handle that resolved the payload, never looked up again: a
 * lookup can miss under a concurrent destroy while the payload and its
 * descriptor are still alive under the owner's own pin.
 *
 * An owner whose bytes are a copy of its own has no pin, and neither has its
 * alias, which counts on that copy as any alias does on its owner's buffer.
 *
 * The owner's one resolver is the alias's one filler, so every store is
 * plain; the caller owes the slot's account, which publishes them and which
 * is the caller's because it may schedule the EDT. */
static void fill_one_alias(struct arts_edt_s *edt, uint32_t slot,
                           const struct arts_dep_acq_s *owner) {
  void *payload = owner->ptr;
  const arts_db_types_t subtype = (arts_db_types_t)owner->subtype;
  arts_dep_acq_resolve_once(edt, slot);
  struct arts_dep_acq_s *rec = &edt->dep_acq[slot];
  rec->subtype = subtype;
#ifndef ARTS_CXL_DIRECT /* where no EDT that holds a block moves */
  if (owner->own_copy) {
    rec->own_copy = true;
    rec->own_length = owner->own_length;
    if (payload != NULL) {
      (void)arts_shared_copy(arts_db_buf_from_data(payload)->cb);
      rec->ptr = payload;
    }
    return;
  }
#endif
  arts_shared_ptr_t pin_src = owner->pin;
  if (payload == NULL) {
    rec->pin = arts_shared_copy(pin_src);
    return;
  }
  if (subtype != ARTS_DB) {
    /* A non-coherent block's payload is its descriptor's own storage: no
     * buffer, no ref, and a release with nothing to give back. */
    rec->ptr = payload;
    return;
  }
#ifdef ARTS_CXL_DIRECT
  /* Header-relative arithmetic on the payload lands in the block's store, not
   * in a header, so the descriptor comes from the cache the caller has already
   * pinned.  pin_src is the owner's record pin, which every owner carries,
   * and the owner slot's own ref keeps this descriptor alive across the
   * acquire.  The handle is OWNED: it
   * is the slot's buffer ref, which its release drops through the pin.  A
   * block that no longer names a descriptor takes the same shape here as any
   * other block with no bytes to hand out: NULL, and no ref. */
  struct arts_db_s *pin_db = (struct arts_db_s *)arts_shared_get(pin_src);
  arts_shared_ptr_t buf_h = arts_db_buf_acquire(&pin_db->cache);
  struct arts_db_buffer_s *ob =
      (struct arts_db_buffer_s *)arts_shared_get(buf_h);
  if (ob == NULL) {
    arts_db_buf_release(&buf_h);
    rec->pin = arts_shared_copy(pin_src);
    return;
  }
  if ((void *)ob->data != payload) {
    ARTS_ERROR("db: a block's descriptor names storage other than the payload "
               "an alias was handed");
  }
#else
  /* A ref on the owner's buffer, not on whatever the block's cache holds now,
   * which is what makes the two slots the same address by construction.  The
   * slot's release drops it through the payload's buffer. */
  arts_shared_ptr_t buf_h =
      arts_shared_copy(arts_db_buf_from_data(payload)->cb);
#endif
  (void)buf_h;
  rec->pin = arts_shared_copy(pin_src);
  rec->ptr = payload;
  /* Not counted: an alias is not an acquisition.  One block, one acquisition,
   * one census entry — the owner's. */
}

/* Hand the block's payload to every slot that aliases the acquisition just
 * resolved on `owner_slot`.  This is the one place an alias is ever resolved,
 * on every arm: it runs where an owner's pointer becomes final — the
 * synchronous resolve (arts_db_acquire_resolved) and the owner's one resolver
 * (coherence.c) — and nowhere else.
 *
 * The owner's record pin is the descriptor handle the aliases copy, borrowed
 * for the call: every owner fires with its descriptor's handle in its record,
 * whatever its storage kind (acquire_one_dep), so a payload never reaches an
 * alias without the descriptor it belongs to.  A moved read slot has none: its
 * bytes belong to no descriptor, and its aliases share its own copy.
 *
 * One pass over the owner's list in this frame, no recursion and no dispatch:
 * an alias needs nothing from the network, and the list was decided before
 * anything fired.  An owner with no alias has an empty one, as has a slot of a
 * device-side internal mode, which shares no acquisition and resolves on its
 * own terms.
 *
 * The accounts are issued at the end.  An account may schedule the EDT, and
 * the loop must not read it after that; deferring them is safe because the
 * caller still owes the owner's own account, so the count cannot reach zero
 * while this loop runs. */
void arts_db_fill_aliases(struct arts_edt_s *edt, unsigned int owner_slot) {
  struct arts_dep_acq_s *acq = edt->dep_acq;
  uint32_t next = acq[owner_slot].next_alias;
  if (next == 0u) {
    return;
  }
  assert(acq[owner_slot].own_copy || acq[owner_slot].pin != NULL);
  /* A slot this loop resolves is a slot nobody has accounted, so the EDT
   * cannot have run yet and the owner's payload is alive under its own ref. */
  uint32_t owed = 0;
  for (; next != 0u; next = acq[next - 1u].next_alias) {
    const uint32_t k = next - 1u;
    assert(acq[k].alias && acq[k].start == acq[owner_slot].start);
    fill_one_alias(edt, k, &acq[owner_slot]);
#if ARTS_DB_CENSUS
    acq[k].census = acq[owner_slot].census;
#endif
#if ARTS_DB_ACQUIRE_TIMED
    acq[k].wait_ns = acq[owner_slot].wait_ns;
#endif
    owed++;
  }
  while (owed-- > 0) {
    arts_db_acquire_account(edt);
  }
}

/* The slot's acquisition arrived resolved with its EDT: no walk is at it and no
 * census counts it.  The aliases before the slot's own account, which may be
 * the one that schedules the EDT. */
void arts_dep_moved_in(struct arts_edt_s *edt, uint32_t slot) {
  arts_db_fill_aliases(edt, slot);
  arts_db_acquire_account(edt);
}

void arts_dep_own_copy(struct arts_edt_s *edt, uint32_t slot,
                       arts_shared_ptr_t own, uint64_t length) {
  arts_dep_acq_resolve_once(edt, slot);
  struct arts_dep_acq_s *rec = &edt->dep_acq[slot];
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(own);
  rec->subtype = ARTS_DB;
  rec->own_copy = true;
  rec->own_length = length;
  rec->ptr = buf != NULL ? buf->data : NULL;
  arts_dep_moved_in(edt, slot);
}

/* A SYNCHRONOUS local resolve (the firing frame wrote the slot's record, in
 * the running acquire loop or the acquire phase's first pass).  For a
 * serialized dep, advance the cursor ONLY — the running rw_fire_from_cursor
 * loop picks up the next dep, so this never re-fires recursively (that is the
 * whole point of the loop: acquire_all is the continuation unit, the loop
 * walks deps, and only an ASYNC resume — arts_db_rw_secure — re-enters the
 * loop).
 * Then account THIS dep, the frame's last touch: it may be the decrement that
 * schedules the EDT. */
void arts_db_acquire_resolved(struct arts_edt_s *edt, unsigned int slot) {
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  if (arts_dep_is_serialized(depv, slot)) {
    /* A serialized slot is fired only by the walk, which runs on this thread
     * and is parked at it; nothing but this flag continues the walk. */
    assert(edt == tl_acquiring);
    assert(edt->rw_sorted != NULL && edt->rw_sorted[edt->rw_cursor] == slot);
    edt->rw_cursor++; /* advance only; the loop fires the next dep */
    tl_inline_advanced = true;
  }
  /* The block's payload is final for this EDT: hand it to every slot that
   * aliases this acquisition BEFORE accounting the owner, because the owner's
   * account may be the one that schedules the EDT. */
  arts_db_fill_aliases(edt, slot);
  uint8_t cause = arts_idle_cause_enter(on_the_spot_cause(edt));
  arts_db_acquire_account(
      edt); /* count THIS dep's data; outermost may schedule */
  arts_idle_cause_leave(cause);
}

/* Classify owner vs alias and order the walk ONCE for the whole acquire phase,
 * BEFORE anything fires: both are pure functions of depv (fixed once the EDT
 * is ready), so rw_fire_from_cursor / arts_db_rw_secure /
 * arts_db_acquire_resolved / arts_db_fill_aliases all consume the one answer
 * and none re-derives it.  It gives every frame that meets a slot the same
 * verdict about which slot owns its block.  The walk shares the record's
 * allocation, which is freed with the EDT (arts_edt_free). */
static ARTS_ALWAYS_INLINE uint32_t acquire_prepare(struct arts_edt_s *edt) {
  edt->rw_cursor = 0;
  const uint32_t depc = edt->depc;
  if (depc == 0u) {
    return 0u;
  }
  assert(edt->dep_acq == NULL && "an EDT's acquire phase begins once");
  const arts_edt_dep_t *depv = (const arts_edt_dep_t *)arts_get_depv(edt);
  const size_t room = arts_dep_order_room(depv, depc);
  struct arts_dep_acq_s *acq = (struct arts_dep_acq_s *)arts_calloc(
      1, depc * sizeof(struct arts_dep_acq_s) + room * sizeof(uint32_t));
  uint32_t *order = (uint32_t *)(acq + depc);
  edt->dep_acq = acq;
  edt->rw_sorted = room != 0u ? order : NULL;
  TIME_EDT_SORT_START();
  const uint32_t acquired =
      arts_dep_sort_and_classify(depv, acq, depc, order, room);
  TIME_EDT_SORT_STOP();
  return acquired;
}

/* What the EDT waits for: a bias of 1 and `owed` accounts more.  In place
 * before any of them can be paid, and before another frame can act on the EDT.
 */
static ARTS_ALWAYS_INLINE void acquire_owes(struct arts_edt_s *edt,
                                            uint32_t owed) {
  atomic_store_explicit(&edt->acquire_remaining, 1u + owed,
                        memory_order_relaxed);
}

/* Apart from the acquire phase of every other EDT, which has the steps in
 * line. */
uint32_t arts_db_acquire_prepare(struct arts_edt_s *edt, uint32_t extra) {
  const uint32_t owed = acquire_prepare(edt) + extra;
  acquire_owes(edt, owed);
  return owed;
}

/* Driver: fire all non-serialized deps (Pass 1), then fire the serialized ones
 * from the cursor (Pass 2; the handler's resolved path self-continues the RW
 * chain). acquire_remaining is +1-biased so data arrivals during the fire
 * cannot schedule before the fire completes; an EDT with nothing to acquire
 * is scheduled at once and never touches it. Called once per EDT from
 * arts_handle_ready_edt. */
void arts_db_acquire_all(struct arts_edt_s *edt) {
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  uint32_t depc = edt->depc;
  uint32_t n = acquire_prepare(edt);
  const struct arts_dep_acq_s *acq = edt->dep_acq;
  if (n == 0u) {
    arts_schedule_ready_edt(edt);
    arts_db_drain_resume_list();
    return;
  }
  acquire_owes(edt, n);

  /* Pass 1: every non-serialized real DB dep that OWNS its block's single
   * acquisition, order-independent: each is issued whatever became of the ones
   * before it, so none is held back while another waits (the handler
   * self-accounts via arts_db_acquire_resolved on a local hit; remote parks).
   * An alias asks for nothing — the owner's resolve fills it
   * (arts_db_fill_aliases). */
  for (uint32_t i = 0; i < depc; i++) {
    if (acq[i].alias || !dep_needs_acquire(depv, i) ||
        arts_dep_is_serialized(depv, i)) {
      continue;
    }
    acquire_one_dep(edt, depv, i);
  }

  /* Pass 2: fire the serialized owners from the cursor. */
  rw_fire_from_cursor(edt);

  /* Remove the +1 bias; this decrement may be the one that reaches 0. */
  arts_db_acquire_account(edt);

  /* Drain any cross-EDT resumes enqueued while this EDT's loop ran (flat). */
  arts_db_drain_resume_list();
}

/*
 * arts_prep_dbs — Prepare DB dependencies just before EDT execution.
 *
 * A coherent block needs nothing here: its protocol did its work at acquire.
 * In GPU builds, a CPU EDT takes the read side of every ARTS_DB_GPU block's
 * staging lock for each slot not in DB_MODE_LC_SYNC and bumps the block's LC
 * version; a DB_MODE_LC_SYNC slot syncs the GPU shadow copies instead.
 *
 * Called from arts_run_edt() after all DB pointers have been resolved.
 */
void arts_prep_dbs(struct arts_edt_s *edt, bool gpu) {
  (void)gpu;
  uint32_t depc = edt->depc;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  const struct arts_dep_acq_s *acq = edt->dep_acq;
  for (unsigned int i = 0; i < depc; i++) {
    arts_db_access_mode_t access_mode = depv[i].mode;
    if (acq[i].start == NULL_GUID || acq[i].ptr == NULL) {
      continue;
    }
    /* For coherent ARTS_DB, the base is buf->data and pointer arithmetic to
     * recover db_s would not land on a db_s.  Skip via the subtype recorded
     * at acquire — NOT a borrowed (non-refcounted) route pointer, which would
     * use-after-free if a concurrent destroy freed the arts_db_s while we read
     * db->db_type through it.  Coherent ARTS_DB drives invalidation inside
     * the coherence layer; the GPU kinds (ARTS_DB_GPU_PIN, ARTS_DB_GPU) have
     * no DB-level coherence and fall through to their per-subtype prep (their
     * base is db+1, so the recovery below is valid for them). */
    if (arts_dep_subtype(edt, i) == ARTS_DB) {
      continue;
    }
#ifdef ARTS_USE_GPU
    if (!gpu && access_mode != DB_MODE_LC_SYNC) {
      struct arts_db_s *db = ((struct arts_db_s *)acq[i].ptr) - 1;
      if (db->db_type == ARTS_DB_GPU) {
        pthread_rwlock_rdlock(db->gpu_lock);
        atomic_fetch_add_explicit(&db->version, 1u, memory_order_acq_rel);
      }
    }

    if (!gpu && access_mode == DB_MODE_LC_SYNC) {
      struct arts_db_s *db = ((struct arts_db_s *)acq[i].ptr) - 1;
      ARTS_DEBUG("internalLCSync %lu %p", acq[i].start, db);
      internal_lc_sync_gpu(acq[i].start, db);
    }
#endif
  }
}

/* What a release needs of one slot: the block's start and the payload's base,
 * the mode the EDT's body left, and the storage kind and the alias verdict
 * its acquire recorded. */
struct arts_dep_release_s {
  arts_guid_t guid;
  void *ptr;
  arts_db_access_mode_t mode;
  arts_db_types_t subtype;
  bool alias;
};

/* The release view of depv[i]: the run thread owns both depv and the record
 * once the EDT is scheduled.  The start and the base come from the record,
 * never from the slot's word or pointer, which can name a byte inside the
 * block. */
static struct arts_dep_release_s dep_release_of(const struct arts_edt_s *edt,
                                                const arts_edt_dep_t *depv,
                                                uint32_t i) {
  return (struct arts_dep_release_s){.guid = edt->dep_acq[i].start,
                                     .ptr = edt->dep_acq[i].ptr,
                                     .mode = depv[i].mode,
                                     .subtype = arts_dep_subtype(edt, i),
                                     .alias = edt->dep_acq[i].alias};
}

/* The descriptor pin slot i holds, for its release to consume. */
static arts_shared_ptr_t dep_release_pin(const struct arts_edt_s *edt,
                                         uint32_t i) {
  const struct arts_dep_acq_s *rec = &edt->dep_acq[i];
  return rec->own_copy ? NULL : rec->pin;
}

/* A resolved coherent slot's count on the buffer its payload lies in goes,
 * through the buffer's own cb: that count kept the buffer (hence buf->cb) alive
 * up to here. */
static void dep_drop_buffer(void *ptr, arts_shared_ptr_t db_pin) {
  if (ptr == NULL) {
    return;
  }
#ifdef ARTS_CXL_DIRECT
  /* Header-relative arithmetic on the payload lands in the shared store, not
   * in a header, so the descriptor is the one this slot's own pin names:
   * every site that takes this ref installs that pin in the same frame, so
   * the two name one object.  The pin defers the descriptor's destructor,
   * the only thing that empties a published cache's slot, and a block has
   * one descriptor for its whole life on this residency, so the lookup
   * answers the descriptor this ref was taken on. */
  if (db_pin == NULL) {
    ARTS_ERROR("db: a resolved dep carries a buffer ref with no "
               "descriptor pin");
  }
  struct arts_db_s *pin_db = (struct arts_db_s *)arts_shared_get(db_pin);
  struct arts_db_buffer_s *buf = arts_db_buf_for_payload(&pin_db->cache, ptr);
#else
  (void)db_pin;
  struct arts_db_buffer_s *buf = arts_db_buf_from_data(ptr);
#endif
  if (buf != NULL) {
    arts_shared_ptr_t buf_cb = buf->cb;
    arts_db_buf_release(&buf_cb);
  }
}

void arts_dep_drop_storage(struct arts_edt_s *edt, uint32_t slot) {
  struct arts_dep_acq_s *rec = &edt->dep_acq[slot];
  assert(!rec->own_copy && "an EDT moves once");
  dep_drop_buffer(rec->ptr, rec->pin);
  rec->ptr = NULL;
  arts_shared_release(&rec->pin);
}

/* The release of a read slot whose bytes are a copy of its own.  It ends
 * nothing of the block on this rank, so it waits behind no operation of its
 * EDT. */
static ARTS_ATTRIBUTE(__noinline__) void dep_release_own(
    struct arts_dep_acq_s *rec) {
  dep_drop_buffer(rec->ptr, NULL);
  rec->ptr = NULL;
}

/*
 * release_one_dep — Single source of truth for "release one dep slot".
 *
 * Used by:
 *   - arts_release_dbs (EDT epilogue, all dep slots)
 *   - arts_db_release Path 2 (mid-EDT release of one depv slot)
 *
 * Per access mode:
 *   - DB_MODE_RO / DB_MODE_RW: only ARTS_DB needs DB-level coherence
 *     work; route through the coherent release entry points
 *     (arts_db_release_ro / arts_db_release_rw).  The GPU kinds have no
 *     DB-level coherence — release is a no-op.
 *   - ARTS_DB_GPU subtype (GPU build, a CPU EDT's non-LC_SYNC slot): drop
 *     the staging lock's read side arts_prep_dbs took.
 *
 * `db_pin` is the descriptor pin the slot holds (NULL for none); it is
 * returned for the caller to release (or keep, as a destroy keeps the hold's
 * handle), after everything that reads through it here.  Does NOT nullify
 * caller-visible state (guid/ptr/mode).  Callers that need to mark the slot
 * as released (mid-EDT release) do that themselves.
 */
static arts_shared_ptr_t release_one_dep(const struct arts_dep_release_s *dep,
                                         arts_shared_ptr_t db_pin, bool gpu) {
  arts_db_access_mode_t access_mode = dep->mode;
  /* A NULL_GUID slot was never acquired, whatever its mode: dep_needs_acquire
   * skips it.  Every other word in a read or write slot was acquired, or
   * ended the run at its acquire.  The caller passes no value slot and no
   * cleared one. */
  assert(arts_db_mode_names_block(access_mode));
  if (dep->guid == NULL_GUID) {
    return db_pin; /* NULL for such a slot */
  }

  /* Coherent release path for ARTS_DB.  Routed by dep->subtype (recorded at
   * acquire), NOT by recovering the subtype from dep->ptr: for a coherent DB
   * dep->ptr is cache->buffer->data (NOT (db+1)), so the GPU-kind
   * pointer arithmetic below would read a wild address.  The EDT's
   * per-acquire buffer ref (taken by the slot's one resolver: acquire_local,
   * the resolver's cache-slot read, or the landed private copy) is dropped at
   * the tail of this block via the buffer's own cb: the EDT's ref kept the
   * buffer (hence buf->cb) alive up to there, so the deref is never
   * use-after-free.  The arm's release runs against the descriptor the slot's
   * pin names; a destroy is ordered after this release, so the block is still
   * installed here, and the pin keeps the descriptor valid even for a program
   * that breaks that order. */
  if (dep->subtype == ARTS_DB &&
      (access_mode == DB_MODE_RO || access_mode == DB_MODE_RW)) {
    /* Alias slot (a slot naming a DB whose single acquisition another slot of
     * the same EDT owns): it took a buffer ref when that acquisition's payload
     * was handed to it (so the tail drop balances it) but never a coherence
     * hold.  Skip release_rw/ro so the hold is dropped exactly once per
     * distinct DB.  The alias bit is decided before the acquire phase fires
     * (arts_dep_sort_and_classify), NOT re-derived here, so a mid-EDT release
     * that nulls the owning slot's GUID cannot make an alias masquerade as the
     * owner.  Still drop the alias's own pin. */
    if (!dep->alias) {
      /* An RO/RW owner whose subtype is ARTS_DB went through
       * acquire_one_dep's coherent branch, which stored the pin before the
       * handler ran. */
      assert(db_pin != NULL);
      struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(db_pin);
      if (access_mode == DB_MODE_RW) {
        arts_db_release_rw(&db->cache, dep->ptr);
      } else {
        arts_db_release_ro(&db->cache);
      }
    }
    /* Drop the EDT's per-acquire buffer ref AFTER the arm's release: an arm
     * whose release moves the EDT's own bytes needs them alive until its
     * transfer has completed.  An alias slot takes this path too — it holds
     * a ref of its own, it just never held the coherence hold.  The descriptor
     * pin last: the drop can resolve the buffer through it. */
    dep_drop_buffer(dep->ptr, db_pin);
    return db_pin;
  }

  /* Reaching this point means the dep is for a GPU kind (ARTS_DB_GPU_PIN,
   * ARTS_DB_GPU) or a special access mode (LC_*, MEMSET) — none of which
   * carry DB-level coherence.  The subtype is
   * the one the acquire recorded, as arts_prep_dbs reads it: a coherent block's
   * dep->ptr is buffer data, with no descriptor before it. */
  arts_db_types_t db_subtype = dep->subtype;

  ARTS_DEBUG("Releasing DB[Guid:%lu] [AccessMode:%s, DbSubtype:%s]", dep->guid,
             GET_DB_MODE_NAME(access_mode), GET_DB_TYPE_NAME(db_subtype));

#ifdef ARTS_USE_GPU
  /* The read side arts_prep_dbs took, under exactly the condition it took
   * it. */
  if (!gpu && access_mode != DB_MODE_LC_SYNC && db_subtype == ARTS_DB_GPU &&
      dep->guid != NULL_GUID && dep->ptr != NULL) {
    struct arts_db_s *db = ((struct arts_db_s *)dep->ptr) - 1;
    pthread_rwlock_unlock(db->gpu_lock);
  }
#else
  (void)gpu;
#endif
  /* GPU_PIN, or RW / RO on a GPU kind: nothing to release at the
   * DB-coherence level.  Hardware coherence and
   * application-level event ordering handle the rest. */
  return db_pin;
}

/* A dependence slot's release at its turn: the slot's release view and the
 * pin the release consumes, both taken out of the slot at the call. */
struct db_dep_release_op_s {
  struct arts_dep_release_s dep;
  arts_shared_ptr_t pin;
  bool gpu;
};
static_assert(sizeof(struct db_dep_release_op_s) <= ARTS_EDT_QUEUE_ARGS,
              "a slot's release fits a queued operation");

static void db_dep_release_run(struct arts_edt_queue_entry_s *turn,
                               void *args) {
  (void)turn;
  struct db_dep_release_op_s op;
  memcpy(&op, args, sizeof(op));
  arts_shared_ptr_t pin = release_one_dep(&op.dep, op.pin, op.gpu);
  arts_shared_release(&pin);
}

/* The rule of a hold's mark, checked where a data operation relies on it. */
static inline void db_mark_check(struct arts_edt_queue_s *q, bool named,
                                 arts_guid_t start) {
  assert((named || start == NULL_GUID ||
          arts_edt_queue_at_call(q, ARTS_EDT_QUEUE_DATA_OP, start)) &&
         "a live entry of the queue names the block of an unmarked hold");
  (void)q;
  (void)named;
  (void)start;
}

static inline void db_created_mark_check(struct arts_edt_queue_s *q,
                                         const struct arts_created_db_s *e) {
  db_mark_check(q, e->named || e->renamed, e->guid);
}

/* A data operation of an EDT whose queue is `q` (not NULL) on a block it holds
 * runs at the call; with `named` false no entry that names the block is live,
 * so none is looked for. */
static inline bool db_data_op_at_call(struct arts_edt_queue_s *q, bool named,
                                      arts_guid_t start) {
  return !named || arts_edt_queue_at_call(q, ARTS_EDT_QUEUE_DATA_OP, start);
}

void arts_dep_named(struct arts_edt_s *edt, uint32_t owner) {
  struct arts_dep_acq_s *acq = edt->dep_acq;
  acq[owner].named = true;
  for (uint32_t next = acq[owner].next_alias; next != 0u;
       next = acq[next - 1u].next_alias) {
    acq[next - 1u].named = true;
  }
}

/* Slot i's release by an EDT that has a queue, as db_dep_release runs it;
 * out of line, as every *_queued function is.  At its turn it consumes the
 * pin, and the caller gets a copy of it with `keep` and NULL without. */
static ARTS_ATTRIBUTE(__noinline__) arts_shared_ptr_t
    db_dep_release_queued(struct arts_edt_s *edt, const arts_edt_dep_t *depv,
                          uint32_t i, bool gpu, bool keep) {
  struct db_dep_release_op_s op = {.dep = dep_release_of(edt, depv, i),
                                   .pin = dep_release_pin(edt, i),
                                   .gpu = gpu};
  /* A slot in a device-side internal mode is on no owner's list, so its block's
   * entries mark it nowhere. */
  const bool named = edt->dep_acq[i].named ||
                     (op.dep.mode != DB_MODE_RO && op.dep.mode != DB_MODE_RW);
  db_mark_check(edt->q, named, op.dep.guid);
  if (db_data_op_at_call(edt->q, named, op.dep.guid)) {
    const uint64_t appended = arts_edt_queue_appended(edt->q);
    arts_shared_ptr_t pin = release_one_dep(&op.dep, op.pin, gpu);
    if (arts_edt_queue_appended(edt->q) != appended) {
      arts_dep_named(edt, i);
    }
    return pin;
  }
  /* The kept copy is taken before the frame is appended: a holder on another
   * thread may run it, and drop the pin, as soon as it is. */
  arts_shared_ptr_t kept = keep ? arts_shared_copy(op.pin) : NULL;
  arts_edt_queue_append(edt->q, op.dep.guid, db_dep_release_run, &op,
                        sizeof(op));
  return kept;
}

/* Slot i's release, a data operation of `edt` on the slot's block (its
 * recorded start): release_one_dep at the call when the EDT's queue admits
 * it, returning the pin for the caller to release or keep; else at its
 * turn.  A slot with a copy of its own holds no pin and asks nobody. */
static ARTS_ALWAYS_INLINE arts_shared_ptr_t
db_dep_release(struct arts_edt_s *edt, const arts_edt_dep_t *depv, uint32_t i,
               bool gpu, bool keep) {
  if (ARTS_UNLIKELY(edt->dep_acq[i].own_copy)) {
    dep_release_own(&edt->dep_acq[i]);
    return NULL;
  }
  if (edt->q != NULL) {
    return db_dep_release_queued(edt, depv, i, gpu, keep);
  }
  struct arts_dep_release_s dep = dep_release_of(edt, depv, i);
  arts_shared_ptr_t pin = release_one_dep(&dep, dep_release_pin(edt, i), gpu);
  if (edt->q != NULL) {
    arts_dep_named(edt, i);
  }
  return pin;
}

/* Where this thread's next search for an owner starts: behind the slot its last
 * one found.  It decides what a search costs and never what it finds, so any
 * value is allowed; a CPU EDT's end puts it back to 0, where the next body's
 * first search is likeliest to end at once. */
static ARTS_THREAD_LOCAL_IE uint32_t tl_owner_from = 0;

/*
 * arts_release_dbs — Release DB dependencies after EDT execution completes.
 * Thin loop over depv calling the single-source-of-truth release_one_dep,
 * each slot's release a data operation of the EDT on the slot's block.
 */
void arts_release_dbs(struct arts_edt_s *edt, bool gpu) {
  uint32_t depc = edt->depc;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  tl_owner_from = 0;
  for (uint32_t i = 0; i < depc; i++) {
    /* A value slot holds no pin, and the body's release consumed the pin of a
     * slot it cleared. */
    if (!arts_db_mode_names_block(depv[i].mode)) {
      continue;
    }
    /* Alias-vs-owner is decided before the acquire phase fires
     * (arts_dep_sort_and_classify): an alias slot drops only its buffer ref,
     * the owner also releases the single coherence hold.  See
     * struct arts_dep_acq_s / release_one_dep. */
    arts_shared_ptr_t pin = db_dep_release(edt, depv, i, gpu, false);
    arts_shared_release(&pin);
  }
}

/*
 * release_one_created — Release a single created DB's hold through the
 * descriptor handle its create recorded, and return that handle for the
 * caller to release or keep.
 *
 * No route lookup: the creator's hold is on the descriptor its create built
 * and installed before it returned.  For ARTS_DB the creator's write hold is
 * the arm's own state, seeded at ARTS_DB_INIT_CREATOR_HOME /
 * ARTS_DB_INIT_CREATOR_REMOTE and released through the arm's create-hold
 * entry point with no buffer ref to drop; a downgraded hold is a read hold,
 * released as an RO acquisition is, and then drops the buffer ref the
 * downgrade took.  The creator of a GPU kind (ARTS_DB_GPU_PIN,
 * ARTS_DB_GPU) holds nothing to release: no coherence hold, and no side of a
 * GPU staging lock, which only arts_prep_dbs takes.
 */
static arts_shared_ptr_t release_one_created(struct arts_created_db_s *entry) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(entry->db);
  if (db->db_type == ARTS_DB) {
    if (entry->read_only) {
      arts_db_release_ro(&db->cache);
      /* The buffer ref before the handle, as a dependence drops its buffer
       * ref before its pin. */
      arts_db_buf_release(&entry->read);
    } else {
      /* The creating EDT's bytes are wherever the arm put them when the block
       * was made, which is not something a dependence's pointer could name. */
      arts_db_release_created(&db->cache);
    }
  }
  return entry->db;
}

static void db_created_release_run(struct arts_edt_queue_entry_s *turn,
                                   void *args) {
  (void)turn;
  struct arts_created_db_s entry;
  memcpy(&entry, args, sizeof(entry));
  arts_shared_ptr_t h = release_one_created(&entry);
  arts_shared_release(&h);
}
static_assert(sizeof(struct arts_created_db_s) <= ARTS_EDT_QUEUE_ARGS,
              "a created hold's release fits a queued operation");

/* A created hold's release by an EDT whose queue is `q` (not NULL), as
 * db_dep_release_queued runs a slot's. */
static ARTS_ATTRIBUTE(__noinline__) arts_shared_ptr_t
    db_created_release_queued(struct arts_edt_queue_s *q,
                              struct arts_created_db_s entry, bool keep) {
  arts_guid_t start = entry.guid;
  db_created_mark_check(q, &entry);
  if (db_data_op_at_call(q, entry.named, start)) {
    return release_one_created(&entry);
  }
  /* The kept copy is taken before the frame is appended: a holder on another
   * thread may run it, and drop the handle, as soon as it is. */
  arts_shared_ptr_t kept = keep ? arts_shared_copy(entry.db) : NULL;
  arts_edt_queue_append(q, start, db_created_release_run, &entry,
                        sizeof(entry));
  return kept;
}

/* A created hold's release, the entry already off the thread's list: a data
 * operation of the EDT whose queue is `q` on the entry's block, as
 * db_dep_release runs a slot's. */
static ARTS_ALWAYS_INLINE arts_shared_ptr_t db_created_release(
    struct arts_created_db_s *entry, struct arts_edt_queue_s *q, bool keep) {
  if (q != NULL) {
    return db_created_release_queued(q, *entry, keep);
  }
  return release_one_created(entry);
}

/* Whether slot i owns the coherent acquisition of the block at `start`. */
static inline bool dep_owns(const struct arts_edt_s *edt,
                            const arts_edt_dep_t *depv, arts_guid_t start,
                            uint32_t i) {
  return edt->dep_acq[i].start == start && !edt->dep_acq[i].alias &&
         (depv[i].mode == DB_MODE_RO || depv[i].mode == DB_MODE_RW);
}

#ifndef NDEBUG
static ARTS_THREAD_LOCAL_IE uint32_t tl_owner_read;
#define OWNER_READ_SET(n) (tl_owner_read = (n))
#define OWNER_READ_ADD() (tl_owner_read++)
uint32_t arts_dep_owner_read(void) { return tl_owner_read; }
#else
#define OWNER_READ_SET(n) ((void)0)
#define OWNER_READ_ADD() ((void)0)
#endif

/* Reads slot i: true when it is the owner; else a slot of the block in a
 * device-side internal mode lowers *unclassified to i. */
static ARTS_ALWAYS_INLINE bool dep_owner_look(const struct arts_dep_acq_s *acq,
                                              const arts_edt_dep_t *depv,
                                              arts_guid_t start, uint32_t i,
                                              uint32_t *unclassified) {
  OWNER_READ_ADD();
  if (ARTS_LIKELY(acq[i].start != start)) {
    return false;
  }
  if (acq[i].alias || !arts_db_mode_names_block(depv[i].mode)) {
    return false;
  }
  if (depv[i].mode == DB_MODE_RO || depv[i].mode == DB_MODE_RW) {
    return true;
  }
  *unclassified = i < *unclassified ? i : *unclassified;
  return false;
}

/*
 * arts_dep_owner — The slot of `edt`'s dependence vector that owns its
 * acquisition of the block whose start is `start`, or depc when none does.
 *
 * An EDT acquires each distinct block once and every other slot naming it is
 * an alias on that one acquisition, so a block has exactly ONE non-alias slot
 * in a dependence vector, and a mid-body operation on the EDT's hold acts on
 * that slot.  Acting on an alias instead would release or downgrade nothing —
 * an alias carries no coherence hold — and leave the acquisition as it was
 * until the epilogue, exposing the block (a satisfy later in the same body)
 * before the release that carries the bytes home has run.
 *
 * Whether a slot names DB_MODE_RO or DB_MODE_RW therefore picks nothing
 * among the slots that SHARE the block's acquisition: the owner's acquisition
 * is the strongest mode the EDT asked for and is the only one there is.  A
 * device-side internal mode is not part of that acquisition and is not
 * classified, so it is never the owner while a coherent slot names the same
 * block: the search takes the block's RO/RW owner and falls back to the lowest
 * unclassified slot only when the block has no coherent acquisition here.
 * Releasing the internal-mode slot first would retire the acquisition's
 * aliases while the acquisition itself stayed held, so the bytes would reach
 * the home later than the program asked.
 *
 * The search walks outward from `from` on both sides in turn, each to its edge:
 * an owner g slots from there is found within 2g + 1 reads.
 */
ARTS_ATTRIBUTE(__noinline__)
uint32_t arts_dep_owner(const struct arts_edt_s *edt,
                        const arts_edt_dep_t *depv, arts_guid_t start,
                        uint32_t from) {
  const uint32_t depc = edt->depc;
  /* A slot in a read or write mode holds nothing only when its word is
   * NULL_GUID, whose start is NULL_GUID; every other such word was acquired
   * or ended the run at its acquire.  So a start of NULL_GUID (NULL_GUID
   * itself, or a word 1..63) is no hold, and any other start is compared with
   * the starts the slots recorded. */
  OWNER_READ_SET(0u);
  if (start == NULL_GUID) {
    return depc;
  }
  const struct arts_dep_acq_s *acq = edt->dep_acq;
  uint32_t unclassified = depc;
  uint32_t up = from < depc ? from : depc; /* the slots at and above it ... */
  uint32_t down = up;                      /* ... and below it are unread */
  for (; up < depc && down > 0u; up++) {
    if (dep_owner_look(acq, depv, start, up, &unclassified)) {
      return up;
    }
    if (dep_owner_look(acq, depv, start, --down, &unclassified)) {
      return down;
    }
  }
  for (; up < depc; up++) {
    if (dep_owner_look(acq, depv, start, up, &unclassified)) {
      return up;
    }
  }
  while (down > 0u) {
    if (dep_owner_look(acq, depv, start, --down, &unclassified)) {
      return down;
    }
  }
  return unclassified;
}

/* The running EDT's search for the owner of the block at `start`, not
 * NULL_GUID. */
static inline uint32_t db_dep_owner(const struct arts_edt_s *edt,
                                    const arts_edt_dep_t *depv,
                                    arts_guid_t start) {
  const uint32_t from = tl_owner_from;
  const uint32_t owner = from < edt->depc && dep_owns(edt, depv, start, from)
                             ? from
                             : arts_dep_owner(edt, depv, start, from);
  if (owner != edt->depc) {
    tl_owner_from = owner + 1u;
  }
  return owner;
}

/*
 * db_release_hold — Release the calling EDT's hold on a single DB mid-EDT.
 *
 * Two search paths, in this order (db_hold_find, the search of
 * arts_db_downgrade_release and arts_db_publish, takes the same two):
 *   1. the created list — DBs the current EDT created (held from the create).
 *   2. depv — DBs received as dependencies (RW or RO mode).
 *
 * Both paths funnel through release_one_dep / release_one_created so the
 * per-mode, per-subtype and route-table-ref rules live in exactly one
 * place.  The slot/entry is marked released after the unwind so the
 * epilogue (arts_release_dbs / arts_release_created_dbs) skips it cleanly.
 * The search and the mark run at the call; each hold's release is a data
 * operation of the running EDT on the block.  Returns the handle the released
 * hold held on the block's descriptor (the created-list entry, or the owner
 * slot's pin), which the caller releases, when the release ran at the call;
 * when it takes its turn later, a copy of that handle with `keep` and NULL
 * without.  NULL when the EDT held nothing.  `word` is the caller's word,
 * `start` its block's start (arts_db_start), by which both paths search; a
 * start of NULL_GUID is no hold.
 */
static arts_shared_ptr_t db_release_hold(arts_guid_t word, arts_guid_t start,
                                         const char *what, bool keep) {
  if (start == NULL_GUID) {
    return NULL;
  }
  /* Path 1: the hold leaves the list before its release, which works on a copy
   * of the entry. */
  struct arts_created_db_s entry;
  if (arts_created_take(start, &entry)) {
    DB_WORD_CHECK(
        word, start,
        db_length((const struct arts_db_s *)arts_shared_get(entry.db)), what);
    return db_created_release(&entry, arts_current_edt_queue(), keep);
  }

  /* Path 2: the owner slot, then every alias of it.  The aliases retire with
   * the owner: each still drops its own buffer ref and pin exactly once, and
   * the epilogue then skips every slot naming the block. */
  if (!arts_current_edt) {
    return NULL;
  }
  struct arts_edt_s *edt = arts_current_edt;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  uint32_t depc = edt->depc;
  uint32_t owner = db_dep_owner(edt, depv, start);
  if (owner == depc) {
    return NULL;
  }
  DB_WORD_CHECK(word, start, dep_length(&edt->dep_acq[owner]), what);
  /* The flag arts_prep_dbs ran this EDT's slots with. */
  bool gpu = edt->edt_type == ARTS_EDT_GPU;
  arts_shared_ptr_t held = db_dep_release(edt, depv, owner, gpu, keep);
  depv[owner].guid = NULL_GUID;
  depv[owner].ptr = NULL;
  depv[owner].mode = DB_MODE_NULL;
  for (uint32_t next = edt->dep_acq[owner].next_alias; next != 0u;
       next = edt->dep_acq[next - 1u].next_alias) {
    const uint32_t i = next - 1u;
    /* buffer ref + descriptor pin only */
    arts_shared_ptr_t pin = db_dep_release(edt, depv, i, gpu, false);
    arts_shared_release(&pin);
    depv[i].guid = NULL_GUID;
    depv[i].ptr = NULL;
    depv[i].mode = DB_MODE_NULL;
  }
  return held;
}

/* arts_db_release — release the calling EDT's hold on one DB mid-EDT
 * (db_release_hold), named by any of its words; the block decides what it
 * releases. */
void arts_db_release(arts_guid_t guid) {
  arts_shared_ptr_t held =
      db_release_hold(guid, arts_db_start(guid), "arts_db_release", false);
  arts_shared_release(&held);
}

/* The calling EDT's hold on the block `word` names that a mid-body call acts
 * on, searched by the block's start as db_release_hold searches: the
 * created-list entry when this EDT created the block (whatever that entry's
 * state), else the owner slot of its dependence vector.  False when it holds
 * none, a start of NULL_GUID included. */
struct db_hold_ref_s {
  arts_guid_t start;               /* the block's start */
  struct arts_created_db_s *entry; /* a create's hold, else NULL */
  struct arts_edt_s *edt;          /* a dependence's hold: its EDT ... */
  arts_edt_dep_t *depv;
  uint32_t owner;                  /* ... and owner slot */
};
static bool db_hold_find(arts_guid_t word, struct db_hold_ref_s *h,
                         const char *what) {
  arts_guid_t start = arts_db_start(word);
  h->start = start;
  h->entry = NULL;
  if (start == NULL_GUID) {
    return false;
  }
  h->entry = arts_created_find(start);
  if (h->entry != NULL) {
    DB_WORD_CHECK(
        word, start,
        db_length((const struct arts_db_s *)arts_shared_get(h->entry->db)),
        what);
    return true;
  }
  struct arts_edt_s *edt = arts_current_edt;
  if (!edt) {
    return false;
  }
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  uint32_t owner = db_dep_owner(edt, depv, start);
  if (owner == edt->depc) {
    return false;
  }
  DB_WORD_CHECK(word, start, dep_length(&edt->dep_acq[owner]), what);
  h->edt = edt;
  h->depv = depv;
  h->owner = owner;
  return true;
}

/* A hold knows the block's exact size on every rank: its descriptor has its
 * create's, or the one the answer that gave the rank the block declared, and a
 * slot that came without one has it beside its copy. */
uint64_t arts_db_get_size(arts_guid_t db) {
  struct db_hold_ref_s h;
  if (!db_hold_find(db, &h, "arts_db_get_size")) {
    ARTS_ERROR("arts_db_get_size: the calling EDT holds no data block named by "
               "%lu",
               (unsigned long)db);
  }
  return h.entry != NULL
             ? db_length((const struct arts_db_s *)arts_shared_get(h.entry->db))
             : dep_length(&h.edt->dep_acq[h.owner]);
}

void arts_db_hold_named(arts_guid_t start) {
  struct db_hold_ref_s h;
  if (!db_hold_find(start, &h, "arts_db_sync_before_store")) {
    return;
  }
  if (h.entry != NULL) {
    h.entry->named = true;
  } else {
    arts_dep_named(h.edt, h.owner);
  }
}

#ifndef NDEBUG
bool arts_db_held_for_write(arts_guid_t word) {
  struct db_hold_ref_s h;
  if (!db_hold_find(word, &h, "arts_db_sync_before_store")) {
    return false;
  }
  return h.entry != NULL ? !h.entry->read_only
                         : h.depv[h.owner].mode == DB_MODE_RW;
}
#endif

/* A hold's write half at its turn — a downgrade's join and write release, or
 * a publish: the descriptor, borrowed under the hold's own reference (the
 * created entry's handle, or the slot's pin), which only a later operation of
 * the EDT on the block releases, so after this one; and the slot's payload
 * base, NULL for a created hold. */
struct db_write_half_op_s {
  struct arts_db_s *db;
  void *ptr;
  bool created;
};
static_assert(sizeof(struct db_write_half_op_s) <= ARTS_EDT_QUEUE_ARGS,
              "a write half fits a queued operation");

static void db_downgrade_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct db_write_half_op_s op;
  memcpy(&op, args, sizeof(op));
  arts_db_join_read(&op.db->cache);
  if (op.created) {
    arts_db_release_created(&op.db->cache);
  } else {
    arts_db_release_rw(&op.db->cache, op.ptr);
  }
}

static void db_publish_run(struct arts_edt_queue_entry_s *turn, void *args) {
  (void)turn;
  struct db_write_half_op_s op;
  memcpy(&op, args, sizeof(op));
  if (op.created) {
    arts_db_publish_created(&op.db->cache);
  } else {
    arts_db_publish_rw(&op.db->cache, op.ptr);
  }
}

/* A write half of an EDT that has a queue, on a hold whose mark is `named`:
 * `run` is db_downgrade_run or db_publish_run. */
static ARTS_ATTRIBUTE(__noinline__) void db_write_half_queued(
    struct arts_edt_queue_s *q, bool named, arts_guid_t start,
    arts_edt_queue_run_t run, struct arts_db_s *db, void *ptr, bool created) {
  struct db_write_half_op_s op = {.db = db, .ptr = ptr, .created = created};
  if (db_data_op_at_call(q, named, start)) {
    run(NULL, &op);
  } else {
    arts_edt_queue_append(q, start, run, &op, sizeof(op));
  }
}

/*
 * arts_db_downgrade_release — turn the calling EDT's write hold on one DB into
 * a read hold: the hold's write release runs exactly as arts_db_release would
 * run it, and what remains is the read hold an RO acquisition on this rank
 * would have.  The hold is found as db_release_hold finds it.  Per hold, in
 * order:
 *
 *   1. The read hold's storage.  A dependence slot already holds a buffer ref
 *      and a descriptor pin, which it keeps.  A creator hold has no buffer
 *      ref, so it takes one first: the write release may be what lets the
 *      creator's buffer go (an arm that writes a copy back and empties the
 *      slot, or an install that replaces it), and under the creator's own
 *      write hold the installed buffer is the one its pointer names.
 *   2. The join (arts_db_join_read), on an arm that counts readers: before the
 *      write release, whose zero edge would otherwise end the rank's turn
 *      and let the next grant land in place under the reader.
 *   3. The arm's write release, unchanged.
 *   4. The record: every slot that named the block in DB_MODE_RW reads
 *      DB_MODE_RO, or the created entry is marked read-only.  Only the
 *      running EDT's thread reads or writes either once the EDT runs.
 *
 * The record gates the write release, so a second call finds a read hold and
 * does nothing.  A GPU kind carries no DB-level coherence: its slot is only
 * rewritten, and its created hold left as it is.  The storage and the record
 * are taken at the call; the join and the write release are one data
 * operation of the running EDT on the block, at the call or at its turn.
 */
void arts_db_downgrade_release(arts_guid_t guid) {
  struct db_hold_ref_s h;
  if (!db_hold_find(guid, &h, "arts_db_downgrade_release")) {
    return;
  }
  if (h.entry != NULL) {
    struct arts_created_db_s *entry = h.entry;
    struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(entry->db);
    if (entry->read_only || db->db_type != ARTS_DB) {
      return;
    }
    /* Nothing below adds to or removes from this thread's list, so `entry`
     * stays valid across the release. */
    entry->read = arts_db_buf_acquire(&db->cache);
    struct arts_edt_queue_s *q = arts_current_edt_queue();
    const uint64_t appended = arts_edt_queue_appended(q);
    if (q != NULL) {
      db_created_mark_check(q, entry);
      db_write_half_queued(q, entry->named, h.start, db_downgrade_run, db, NULL,
                           true);
    } else {
      arts_db_join_read(&db->cache);
      arts_db_release_created(&db->cache);
    }
    if (arts_edt_queue_appended(arts_current_edt_queue()) != appended) {
      entry->named = true;
    }
    entry->read_only = true;
    return;
  }

  struct arts_edt_s *edt = h.edt;
  arts_edt_dep_t *depv = h.depv;
  uint32_t owner = h.owner;
  if (depv[owner].mode != DB_MODE_RW) {
    return;
  }
  if (edt->dep_acq[owner].subtype == ARTS_DB) {
    struct arts_db_s *db =
        (struct arts_db_s *)arts_shared_get(dep_release_pin(edt, owner));
    const uint64_t appended = arts_edt_queue_appended(edt->q);
    if (edt->q != NULL) {
      db_mark_check(edt->q, edt->dep_acq[owner].named, h.start);
      db_write_half_queued(edt->q, edt->dep_acq[owner].named, h.start,
                           db_downgrade_run, db, edt->dep_acq[owner].ptr,
                           false);
    } else {
      arts_db_join_read(&db->cache);
      arts_db_release_rw(&db->cache, edt->dep_acq[owner].ptr);
    }
    if (arts_edt_queue_appended(edt->q) != appended) {
      arts_dep_named(edt, owner);
    }
  }
  depv[owner].mode = DB_MODE_RO;
  for (uint32_t next = edt->dep_acq[owner].next_alias; next != 0u;
       next = edt->dep_acq[next - 1u].next_alias) {
    depv[next - 1u].mode = DB_MODE_RO;
  }
}

/*
 * arts_db_publish — publish the calling EDT's writes to one DB and keep its
 * write hold: the write half of the hold's release runs (arts_db_publish_rw /
 * arts_db_publish_created) and nothing else.  The hold is found as
 * arts_db_downgrade_release finds it.  No slot, entry or pin is written but for
 * the hold's mark (arts_dep_acq_s's `named`), so the hold ends as it would
 * have.  A GPU kind carries no DB-level coherence and is left as it is.  The
 * write half is a data operation of the running EDT on the block, at the call
 * or at its turn.
 */
void arts_db_publish(arts_guid_t guid) {
  struct db_hold_ref_s h;
  if (!db_hold_find(guid, &h, "arts_db_publish")) {
    return;
  }
  if (h.entry != NULL) {
    struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h.entry->db);
    if (!h.entry->read_only && db->db_type == ARTS_DB) {
      struct arts_edt_queue_s *q = arts_current_edt_queue();
      const uint64_t appended = arts_edt_queue_appended(q);
      if (q != NULL) {
        db_created_mark_check(q, h.entry);
        db_write_half_queued(q, h.entry->named, h.start, db_publish_run, db,
                             NULL, true);
      } else {
        arts_db_publish_created(&db->cache);
      }
      if (arts_edt_queue_appended(arts_current_edt_queue()) != appended) {
        h.entry->named = true;
      }
    }
    return;
  }
  if (h.depv[h.owner].mode == DB_MODE_RW &&
      h.edt->dep_acq[h.owner].subtype == ARTS_DB) {
    struct arts_db_s *db =
        (struct arts_db_s *)arts_shared_get(dep_release_pin(h.edt, h.owner));
    const uint64_t appended = arts_edt_queue_appended(h.edt->q);
    if (h.edt->q != NULL) {
      db_mark_check(h.edt->q, h.edt->dep_acq[h.owner].named, h.start);
      db_write_half_queued(h.edt->q, h.edt->dep_acq[h.owner].named, h.start,
                           db_publish_run, db, h.edt->dep_acq[h.owner].ptr,
                           false);
    } else {
      arts_db_publish_rw(&db->cache, h.edt->dep_acq[h.owner].ptr);
    }
    if (arts_edt_queue_appended(h.edt->q) != appended) {
      arts_dep_named(h.edt, h.owner);
    }
  }
}

/*
 * arts_release_created_dbs — EDT epilogue helper: release every entry in
 * the thread's created list that hasn't already been explicitly
 * released by arts_db_release.  Every entry leaves the list here; each
 * release is a data operation of the running EDT on the entry's block.
 */
void arts_release_created_dbs(void) {
  /* Epilogue: whatever is still held was never released.  The trip count is
   * taken ONCE: a release must not grow this list, and a bounded loop turns
   * that contract violation into a leftover entry, which a Debug build reports
   * when the next EDT starts, rather than a livelock here. */
  assert(arts_created_check(NULL, NULL) && "the created list and its index");
  struct arts_edt_s *self = arts_current_edt;
  struct arts_created_db_s entry;
  for (uint64_t remaining = arts_vector_count(arts_get_created_db_list());
       remaining > 0 && arts_created_take_last(&entry); remaining--) {
    arts_shared_ptr_t h =
        db_created_release(&entry, self != NULL ? self->q : NULL, false);
    arts_shared_release(&h);
  }
}
