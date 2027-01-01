/* SPDX-License-Identifier: Apache-2.0
 *
 * FLUSH: the one protocol of the CDAG memory model.  The home holds a
 * block's single payload line.  A non-home acquire, in either mode, lands a
 * private copy of the line for the acquiring EDT alone; a non-home RW release
 * writes that copy back into the line and returns at once, and the releasing
 * EDT's later synchronizing operations and later operations on the block wait
 * in its queue until the home has seen the copy land.  Nothing is validated,
 * combined, versioned or invalidated: the program keeps a block's write
 * acquisitions exclusive, so the last write-back is the block's value and a
 * reader's copy is whatever the line held when it was fetched.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/coherence/move.h"
#include "arts/counter/Preamble.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_queue.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"

#define SHARER_BITS (8u * (unsigned)sizeof(unsigned long))

/* ===== sharer roster: who must hear the destroy ========================= */

static void sharers_mark(struct arts_db_s *db, unsigned int rank) {
  if (db->sharers == NULL || rank == arts_global_rank_id ||
      rank / SHARER_BITS >= db->sharer_words) {
    return;
  }
  /* A monotone roster whose bit carries only its own value: a set bit needs
   * no write. */
  if ((atomic_load_explicit(&db->sharers[rank / SHARER_BITS],
                            memory_order_relaxed) &
       (1UL << (rank % SHARER_BITS))) == 0u) {
    atomic_fetch_or_explicit(&db->sharers[rank / SHARER_BITS],
                             1UL << (rank % SHARER_BITS), memory_order_relaxed);
  }
}

static bool sharers_test(const struct arts_db_s *db, unsigned int rank) {
  if (db->sharers == NULL || rank / SHARER_BITS >= db->sharer_words) {
    return false;
  }
  return (atomic_load_explicit(&db->sharers[rank / SHARER_BITS],
                               memory_order_relaxed) &
          (1UL << (rank % SHARER_BITS))) != 0;
}

/* ===== home directory ==================================================== */

void arts_db_home_init(struct arts_db_s *db, unsigned int creator_rank,
                       unsigned int nranks) {
  db->sharer_words = (nranks + SHARER_BITS - 1) / SHARER_BITS;
  db->sharers = (_Atomic(unsigned long) *)arts_calloc(
      db->sharer_words, sizeof(_Atomic(unsigned long)));
  /* A remote creator holds a stub from the moment it made the block. */
  if (creator_rank < nranks) {
    sharers_mark(db, creator_rank);
  }
}

void arts_db_home_teardown(struct arts_db_s *db) {
  if (db == NULL) {
    return;
  }
  arts_free(db->sharers);
  db->sharers = NULL;
  db->sharer_words = 0;
}

/* ===== cache lifecycle =================================================== */

void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank) {
  c->db_guid = db_guid;
  atomic_init(&c->db_size, db_size);
  atomic_init(&c->payload_pending, (uint8_t)1);
  atomic_init(&c->home_line_addr, (uint64_t)0);
  atomic_init(&c->home_line_rkey, (uint64_t)0);
  atomic_init(&c->flush_txid, (uint64_t)0);
  unsigned int n = arts_global_rank_count ? arts_global_rank_count : 1;
  struct arts_db_s *db = arts_db_of_cache(c);
  if (kind == ARTS_DB_INIT_HOME_RECV) {
    arts_db_home_init(db, creator_rank, n);
    arts_db_destroy_round_init(db);
    db->home_initialized = true;
  } else if (kind == ARTS_DB_INIT_CREATOR_HOME) {
    arts_db_home_init(db, arts_global_rank_id, n);
    arts_db_destroy_round_init(db);
    db->home_initialized = true;
  }
  /* CREATOR_REMOTE and STUB are cache-only: nothing else to arm. */
}

void arts_db_cache_destructor(struct arts_db_cache_s *cache) {
  if (cache == NULL) {
    return;
  }
  arts_shared_slot_store(&cache->buffer, NULL);
  atomic_store_explicit(&cache->payload_pending, (uint8_t)1,
                        memory_order_release);
  struct arts_db_s *db = arts_db_of_cache(cache);
  if (db->home_initialized) {
    arts_db_home_teardown(db);
#ifdef ARTS_RETIRED_HOME_REGISTRY
    arts_db_retired_home_clear(db);
#endif
    db->home_initialized = false;
  }
}

/* ===== acquire: the home reads the line in place, everyone else fetches == */

/* Nothing is serialized.  An acquire here waits on no other EDT's release —
 * there is no grant to hand over, no lock to queue behind — so one EDT's
 * fetches can never deadlock against each other and need no global order. */
bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode) {
  (void)mode;
  return false;
}

static bool is_home(const struct arts_db_cache_s *cache) {
  return arts_guid_get_rank(cache->db_guid) == arts_global_rank_id;
}

/* The parked slot a fetch resolves: its EDT's address, which the home echoes
 * as a cookie, and under ARTS_DEBUG_WAKE_GUID the EDT's GUID beside it. */
struct fetch_waiter_s {
  struct arts_edt_s *edt;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
};

/* One request per parked EDT: the private copy is allocated here, sized from
 * the block's name, and advertised as the landing, so the home's PUT lands
 * straight in it.  A zero-size block sends no landing. */
static void fetch_send(struct arts_db_cache_s *cache, struct fetch_waiter_s w) {
  struct arts_msg_fetch_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FETCH_REQUEST);
  p.header.rank = arts_global_rank_id;
  p.db_guid = cache->db_guid;
  p.edt_cookie = (uint64_t)(uintptr_t)w.edt;
  ARTS_DEP_WAITER_COPY(&p, &w);
  p.slot = w.slot;
  memset(p.pad, 0, sizeof(p.pad));
  p.rdzv.addr = 0;
  p.rdzv.key = 0;
  p.rdzv.txid = 0;
  p.rdzv.cookie = 0;
  uint64_t size = arts_db_first_fetch_size(cache);
  if (size > 0) {
    struct arts_db_buffer_s *copy = NULL;
    (void)arts_db_buf_detached(size, &copy);
    arts_db_buf_held(copy, cache->db_guid);
    uint64_t addr = 0, key = 0;
    if (!arts_net_rdzv_local(copy->data, size, &addr, &key)) {
      ARTS_ERROR("coherence: private copy is not fabric-registered — "
                 "one-sided payloads require the registered pool "
                 "(ARTS_MALLOC=mimalloc)");
    }
    p.rdzv.addr = addr;
    p.rdzv.key = key;
    p.rdzv.txid = arts_net_rdzv_txid_next();
    p.rdzv.cookie = (uint64_t)(uintptr_t)copy; /* copy->cb carries the ref */
  }
  /* A fetch answers one EDT's acquire, of either mode, before the EDT runs;
   * the hook holds it as a read (no write request exists on this arm). */
  unsigned int home = arts_guid_get_rank(cache->db_guid);
  if (!arts_net_send_held_read((int)home, (char *)&p, sizeof(p))) {
    arts_transport_send_async((int)home, (char *)&p, sizeof(p));
  }
}

void arts_handler_db_acquire(void *item, void *args) {
  struct arts_db_s *db = (struct arts_db_s *)item;
  struct arts_db_acquire_args_s *a = (struct arts_db_acquire_args_s *)args;
  struct arts_edt_s *edt = a->edt;
  unsigned int slot = a->slot;
  struct arts_db_cache_s *cache = &db->cache;
  /* Every slot the engine hands an arm owns its block's single acquisition:
   * the engine classifies the EDT's whole dependence vector before anything
   * fires and resolves the aliases itself, from this acquisition's payload. */
  if (is_home(cache)) {
    /* The line is materialized at its first use when the create took no
     * hold; every later use finds it. */
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    arts_db_acquire_local_hit(edt, slot, arts_db_acquire_local(cache));
    arts_db_census_local_hit(edt, slot);
    arts_db_acquire_resolved(edt, slot);
    return;
  }
  struct fetch_waiter_s w = {.edt = edt, .slot = slot};
  ARTS_DEP_WAITER_SET(&w, edt);
  fetch_send(cache, w); /* parks; the response resumes it */
}

/* ===== the home serves a fetch =========================================== */

void arts_handler_db_fetch_request(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_cache_s *cache = &db->cache;
  struct arts_db_fetch_request_args_s *a =
      (struct arts_db_fetch_request_args_s *)args_v;
  struct arts_msg_fetch_response_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FETCH_RESPONSE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = cache->db_guid;
  p.edt_cookie = a->edt_cookie;
  ARTS_DEP_WAITER_COPY(&p, a);
  p.slot = a->slot;
  p.db_size = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
  p.rdzv_txid = 0;
  p.rdzv_cookie = a->rdzv.cookie;
  p.line_addr = 0;
  p.line_rkey = 0;
  p.flush_txid = 0;
  sharers_mark(db, a->requester);
  (void)arts_db_buf_ensure(
      cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
  arts_shared_ptr_t line_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *line = (struct arts_db_buffer_s *)arts_shared_get(line_h);
  if (atomic_load_explicit(&cache->db_size, memory_order_relaxed) == 0 ||
      line == NULL) {
    p.kind = 0; /* a zero-size block: NULL is its value */
    arts_db_buf_release(&line_h);
  } else if (a->rdzv.txid == 0) {
    /* The requester sizes its landing from the block's name: only a
     * zero-size block's request comes without one. */
    ARTS_ERROR("flush: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)cache->db_guid, a->requester,
               (unsigned long long)p.db_size);
  } else {
    p.kind = 1;
    uint64_t addr = 0, rkey = 0;
    if (!arts_net_rdzv_local(
            line->data,
            atomic_load_explicit(&cache->db_size, memory_order_relaxed), &addr,
            &rkey)) {
      /* The line lies in no fabric-registered slab, so it can neither be read
       * by a peer nor named in a credit; answering anyway would advertise a
       * zero address and drop every write-back aimed at it. */
      ARTS_ERROR("coherence: home line is not fabric-registered — "
                 "one-sided payloads require the registered pool "
                 "(ARTS_MALLOC=mimalloc)");
    }
    /* A credit for the requester's next flush: no expectation is registered
     * until its commit arrives, so an unused one is a burned counter value. */
    p.flush_txid = arts_net_rdzv_txid_next();
    p.line_addr = addr;
    p.line_rkey = rkey;
    p.rdzv_txid = a->rdzv.txid;
    /* The line ref transfers to the PUT's local completion. */
    arts_net_put_payload(
        (int)a->requester, a->rdzv.addr, a->rdzv.key, a->rdzv.txid, line->data,
        atomic_load_explicit(&cache->db_size, memory_order_relaxed),
        arts_db_buf_ref_release_cb, (void *)line_h);
  }
  arts_transport_send_async((int)a->requester, (char *)&p, sizeof(p));
}

/* ===== the requester lands its copy ====================================== */

static void copy_drop(struct arts_db_buffer_s *copy) {
  if (copy != NULL) {
    arts_shared_ptr_t h = copy->cb;
    arts_shared_release(&h);
  }
}

struct fetch_landed_ctx_s {
  struct arts_db_buffer_s *copy;
  struct arts_edt_s *edt;
#ifdef ARTS_DEBUG_WAKE_GUID
  arts_guid_t edt_guid;
#endif
  uint32_t slot;
};

static void fetch_landed_cb(void *arg) {
  struct fetch_landed_ctx_s *ctx = (struct fetch_landed_ctx_s *)arg;
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  ARTS_DEP_WAITER_CHECK(ctx->edt, ctx->edt_guid, ctx->slot);
  /* The copy's ref becomes the EDT's hold; the slot's own pin keeps the
   * block's descriptor for its release. */
  arts_db_resolve_slot(ctx->edt, ctx->slot, ctx->copy->cb);
  arts_db_census_served(census);
  arts_free(ctx);
}

/* The teardown found the payload never landed: drop the copy, the context's
 * own, and read nothing through the parked EDT, which it only names. */
static void fetch_landed_discard(void *arg) {
  struct fetch_landed_ctx_s *ctx = (struct fetch_landed_ctx_s *)arg;
  copy_drop(ctx->copy);
  arts_free(ctx);
}

static void learn_line(struct arts_db_cache_s *cache, uint64_t addr,
                       uint64_t rkey, uint64_t txid) {
  if (addr == 0) {
    return;
  }
  atomic_store_explicit(&cache->home_line_addr, addr, memory_order_relaxed);
  atomic_store_explicit(&cache->home_line_rkey, rkey, memory_order_relaxed);
  if (txid != 0) {
    /* Published last, with release order: a release that takes the credit
     * sees the address it belongs with. */
    atomic_store_explicit(&cache->flush_txid, txid, memory_order_release);
  }
}

/* An answer to this rank's own fetch.  It reaches the block through the
 * parked EDT its cookie names: the slot it resolves holds the descriptor's
 * pin from its firing until its release, and the EDT cannot run, let alone
 * release, before this answer resolves the slot.  The waiter check precedes
 * every read through the cookie. */
void arts_handler_db_fetch_response(
    const struct arts_db_fetch_response_args_s *a) {
  if (a->kind > 1u) {
    ARTS_ERROR("flush: a fetch response of unknown kind %u (slot %u)", a->kind,
               a->slot);
  }
  struct arts_edt_s *edt = (struct arts_edt_s *)(uintptr_t)a->edt_cookie;
  ARTS_DEP_WAITER_CHECK(edt, a->edt_guid, a->slot);
  struct arts_db_cache_s *cache =
      &((struct arts_db_s *)arts_shared_get(edt->dep_acq[a->slot].pin))->cache;
  arts_db_cache_learn_size(cache, a->db_size);
  learn_line(cache, a->line_addr, a->line_rkey, a->flush_txid);
  struct arts_db_buffer_s *copy = (struct arts_db_buffer_s *)(uintptr_t)a->rdzv_cookie;
  if (a->kind == 0) {
    copy_drop(copy);
    /* Only a rank other than the home fetches. */
    uint8_t census = arts_db_census_serving(true);
    arts_db_resolve_slot(edt, a->slot, NULL);
    arts_db_census_served(census);
    return;
  }
  struct fetch_landed_ctx_s *ctx =
      (struct fetch_landed_ctx_s *)arts_malloc(sizeof(*ctx));
  ctx->copy = copy;
  ctx->edt = edt;
  ARTS_DEP_WAITER_COPY(ctx, a);
  ctx->slot = a->slot;
  arts_net_rdzv_expect(a->rdzv_txid, a->db_size, fetch_landed_cb,
                       fetch_landed_discard, ctx);
}

/* ===== release: the home does nothing, everyone else writes back ======== */

void arts_db_release_ro(struct arts_db_cache_s *cache) { (void)cache; }

/* A read hold here is the EDT's copy (or, on the home, the line) by its
 * buffer ref: nothing counts readers. */
void arts_db_join_read(struct arts_db_cache_s *cache) { (void)cache; }

/* A write-back's wait for the home is a cut record in the releasing EDT's
 * queue (edt_queue.h) with two phases, each one answer's unit: the CTS, which
 * writes the line and the credit into the record's landing, and the ACK,
 * which writes the refill into its txid.  The record's held pin keeps the
 * descriptor the refill is stored into, and its held source the buffer the
 * PUT is posted from; the ACK phase's continuation releases both.  The PUT
 * takes a reference of its own on that buffer, which its local completion
 * releases: the fabric orders nothing between that completion and the home's
 * ACK, so the record's reference cannot stand in for it. */
static void send_flush_announce(unsigned int home, arts_guid_t db_guid,
                                struct arts_cut_s *cut) {
  struct arts_msg_flush_announce_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FLUSH_ANNOUNCE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.cut = (uint64_t)(uintptr_t)cut;
  arts_transport_send_async((int)home, (char *)&p, sizeof(p));
}

static void send_flush_commit(unsigned int home, arts_guid_t db_guid,
                              uint64_t txid, struct arts_cut_s *cut) {
  struct arts_msg_flush_commit_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FLUSH_COMMIT);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.txid = txid;
  p.cut = (uint64_t)(uintptr_t)cut;
  arts_transport_send_async((int)home, (char *)&p, sizeof(p));
}

/* The ACK phase's continuation: the refill becomes this rank's credit for
 * the block, and the bytes and the descriptor are let go.  An ACK whose refill
 * is 0 (a home not live, or a line it cannot name) leaves no credit, so this
 * rank's next write-back announces, and that announce ends the run. */
static bool write_back_acked(struct arts_cut_s *cut) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(cut->q.held.pin);
  if (cut->landing.txid != 0) {
    atomic_store_explicit(&db->cache.flush_txid, cut->landing.txid,
                          memory_order_release);
  }
  arts_shared_release(&cut->q.held.source);
  arts_shared_release(&cut->q.held.pin);
  return false;
}

/* The PUT of the buffer's bytes into the line the record's landing names,
 * under its credit, then the commit, whose ACK is charged before it leaves.
 * The caller owns one unit of the record, dropped last: true when that drop
 * took due to zero, the ACK having come already, and the caller runs the ACK
 * phase's continuation; false when the ACK's handler will, and the caller
 * touches the record no more. */
static bool write_back_commit(struct arts_cut_s *cut) {
  struct arts_db_cache_s *cache =
      &((struct arts_db_s *)arts_shared_get(cut->q.held.pin))->cache;
  const struct arts_db_buffer_s *b =
      (const struct arts_db_buffer_s *)arts_shared_get(cut->q.held.source);
  unsigned int home = arts_guid_get_rank(cache->db_guid);
  arts_net_put_payload(
      (int)home, cut->landing.addr, cut->landing.key, cut->landing.txid,
      b->data, atomic_load_explicit(&cache->db_size, memory_order_relaxed),
      arts_db_buf_ref_release_cb, (void *)arts_shared_copy(cut->q.held.source));
  arts_cut_charge(cut, 1u); /* the ACK's */
  send_flush_commit(home, cache->db_guid, cut->landing.txid, cut);
  return arts_cut_frame_drop(cut);
}

/* The CTS phase's continuation: the line the CTS named is learned, and the
 * ACK phase opens on the record with this continuation's own unit. */
static bool write_back_cleared(struct arts_cut_s *cut) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(cut->q.held.pin);
  if (cut->landing.txid == 0) {
    /* The CTS's one sender answers only with a credit. */
    ARTS_ERROR("flush: guid %lu: the home answered a write-back's announce "
               "with no credit",
               (unsigned long)db->cache.db_guid);
  }
  learn_line(&db->cache, cut->landing.addr, cut->landing.key, 0);
  arts_cut_charge(cut, 1u);
  if (!write_back_commit(cut)) {
    return true;
  }
  return write_back_acked(cut);
}

/* The write-back every non-home RW release or publish runs: the bytes of `b`
 * into the home's line, and a cut that holds the releasing EDT's later
 * synchronizing operations and its later operations on the block until the
 * home's ACK.  The frame returns at once.  The credit is consumed with one
 * exchange; a write-back that finds none asks for one first, and the home's
 * CTS always carries one (a home that cannot name its line ends the run
 * instead of answering). */
static void flush_write_back(struct arts_db_cache_s *cache,
                             struct arts_db_buffer_s *b) {
  struct arts_cut_s *cut =
      arts_edt_queue_open_frame_cut(cache->db_guid, ARTS_CUT_WRITE_BACK);
  struct arts_db_s *db = arts_db_of_cache(cache);
  assert(db->self_cb != NULL && "a held block's descriptor has its handle");
  cut->q.held.pin = arts_shared_copy(db->self_cb);
  cut->q.held.source = arts_shared_copy(b->cb);
  cut->landing.txid = atomic_exchange_explicit(&cache->flush_txid, (uint64_t)0,
                                               memory_order_acquire);
  if (cut->landing.txid != 0) {
    cut->landing.addr =
        atomic_load_explicit(&cache->home_line_addr, memory_order_relaxed);
    cut->landing.key =
        atomic_load_explicit(&cache->home_line_rkey, memory_order_relaxed);
    if (write_back_commit(cut)) {
      arts_edt_queue_continue(cut, write_back_acked);
    }
    return;
  }
  arts_cut_charge(cut, 1u); /* the CTS's */
  send_flush_announce(arts_guid_get_rank(cache->db_guid), cache->db_guid, cut);
  if (arts_cut_frame_drop(cut)) {
    arts_edt_queue_continue(cut, write_back_cleared);
  }
}

/* A dependence's write release has no count edge on this arm, so its release
 * and its publish are this write-back alone.  `payload` is the hold's buffer
 * data. */
static ARTS_ALWAYS_INLINE void dep_write_back(struct arts_db_cache_s *cache,
                                              void *payload) {
  if (payload == NULL) {
    return; /* a dependence that resolved NULL holds no bytes */
  }
  if (is_home(cache) ||
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) == 0) {
    return; /* the line was written in place, or there are no bytes */
  }
  flush_write_back(cache, arts_db_buf_from_data(payload));
}

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  dep_write_back(cache, payload);
}

void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  dep_write_back(cache, payload);
}

static ARTS_ALWAYS_INLINE void
created_write_back(struct arts_db_cache_s *cache, struct arts_db_buffer_s *b) {
  if (b != NULL &&
      atomic_load_explicit(&cache->db_size, memory_order_relaxed) > 0) {
    flush_write_back(cache, b);
  }
}

/* The create's own hold.  Its bytes are the copy the create installed in this
 * rank's slot, so the release writes that copy back and empties the slot: a
 * non-home rank keeps no resident copy of a block it is not holding. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  if (is_home(cache)) {
    return; /* the creator wrote the line in place */
  }
  arts_shared_ptr_t slot_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(slot_h);
  created_write_back(cache, b);
  arts_shared_slot_store(&cache->buffer, NULL);
  atomic_store_explicit(&cache->payload_pending, (uint8_t)1,
                        memory_order_release);
  arts_db_buf_release(&slot_h);
}

/* The publish writes the slot's copy back and keeps it: the creator goes on
 * holding it as its write copy. */
void arts_db_publish_created(struct arts_db_cache_s *cache) {
  if (is_home(cache)) {
    return; /* the creator writes the line in place */
  }
  arts_shared_ptr_t slot_h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(slot_h);
  created_write_back(cache, b);
  arts_db_buf_release(&slot_h);
}

/* ===== the home takes a flush ============================================ */

static void send_flush_ack(unsigned int releaser, arts_guid_t db_guid,
                           uint64_t cut, uint64_t next_txid) {
  struct arts_msg_flush_ack_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FLUSH_ACK);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.cut = cut;
  p.next_txid = next_txid;
  arts_transport_send_async((int)releaser, (char *)&p, sizeof(p));
}

/* The line's wire address, or false when the block has no line yet. */
static bool line_credential(struct arts_db_cache_s *cache, uint64_t *addr,
                            uint64_t *rkey) {
  (void)arts_db_buf_ensure(
      cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *line = (struct arts_db_buffer_s *)arts_shared_get(h);
  bool ok = line != NULL &&
            atomic_load_explicit(&cache->db_size, memory_order_relaxed) > 0 &&
            arts_net_rdzv_local(
                line->data,
                atomic_load_explicit(&cache->db_size, memory_order_relaxed),
                addr, rkey);
  arts_db_buf_release(&h);
  return ok;
}

struct flush_landed_ctx_s {
  arts_shared_ptr_t db_h; /* the home descriptor the commit arrived on */
  unsigned int releaser;
  uint64_t cut;
};

static void flush_landed_cb(void *arg) {
  struct flush_landed_ctx_s *ctx = (struct flush_landed_ctx_s *)arg;
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(ctx->db_h);
  uint64_t next = 0;
  uint64_t addr, rkey;
  /* A home not live (a destroy that overtook the write-back, outside the
   * destroy contract) mints no credit and materializes no line: it is only
   * acked, and the releaser's next write-back announces and ends the run. */
  if (arts_route_table_live(ctx->db_h, db->cache.db_guid) &&
      line_credential(&db->cache, &addr, &rkey)) {
    next = arts_net_rdzv_txid_next();
  }
  send_flush_ack(ctx->releaser, db->cache.db_guid, ctx->cut, next);
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* The teardown found the write-back never landed: drop the pin, the
 * context's own; nothing is credited or acknowledged. */
static void flush_landed_discard(void *arg) {
  struct flush_landed_ctx_s *ctx = (struct flush_landed_ctx_s *)arg;
  arts_shared_release(&ctx->db_h);
  arts_free(ctx);
}

/* No destroy inside the contract precedes the commit: the releasing EDT's own
 * destroy of the block waits in its queue behind the write-back's cut, and
 * any other EDT's destroy is ordered after it by an event, which the releasing
 * EDT's satisfies, completion and group decrement deliver only once that cut
 * closed.  So the dispatcher resolved the installed home. */
void arts_handler_db_flush_commit(void *item_v, void *args_v) {
  struct arts_db_flush_commit_args_s *a = (struct arts_db_flush_commit_args_s *)args_v;
  struct flush_landed_ctx_s *ctx =
      (struct flush_landed_ctx_s *)arts_malloc(sizeof(*ctx));
  ctx->db_h = arts_shared_copy(((struct arts_db_s *)item_v)->self_cb);
  ctx->releaser = a->releaser;
  ctx->cut = a->cut;
  arts_net_rdzv_expect(
      a->txid,
      atomic_load_explicit(&((struct arts_db_s *)item_v)->cache.db_size,
                           memory_order_relaxed),
      flush_landed_cb, flush_landed_discard, ctx);
}

/* An answer to this rank's own write-back names an open record, kept by the
 * record's own reference on its EDT.  The unit that takes due to zero runs
 * the phase's continuation and, when it finds the EDT's queue free, every
 * operation of the EDT parked behind the cut, on this thread. */
void arts_handler_db_flush_ack(const struct arts_db_flush_ack_args_s *a) {
  struct arts_cut_s *cut = (struct arts_cut_s *)(uintptr_t)a->cut;
  cut->landing.txid = a->next_txid;
  if (arts_edt_queue_unit(cut)) {
    arts_edt_queue_continue(cut, write_back_acked);
  }
}

/* The credit-less write-back's first leg, on the home descriptor the
 * dispatcher resolved.  Its releaser holds the block (the announce leaves
 * from inside a release, a downgrade or a publish of a write hold, which came
 * from a create, whose home installed the block before answering, or from a
 * fetch, which the installed home answered), and no destroy inside the
 * contract precedes it: the releasing EDT's own destroy of the block waits
 * behind the write-back's cut, and any other EDT's is ordered after that cut
 * closed, as for the commit.  The answer always
 * carries a credit: a zero-size block never announces (its release has no
 * bytes to move), so the credential fails only when the home cannot name its
 * line, and that ends the run, as it does at a fetch, before any CTS
 * leaves. */
void arts_handler_db_flush_announce(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_flush_announce_args_s *a =
      (struct arts_db_flush_announce_args_s *)args_v;
  uint64_t addr = 0, rkey = 0;
  if (!line_credential(&db->cache, &addr, &rkey)) {
    ARTS_ERROR("coherence: home line is not fabric-registered — "
               "one-sided payloads require the registered pool "
               "(ARTS_MALLOC=mimalloc)");
  }
  sharers_mark(db, a->releaser);
  struct arts_msg_flush_cts_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_FLUSH_CTS);
  p.header.rank = arts_global_rank_id;
  p.db_guid = a->db_guid;
  p.cut = a->cut;
  p.line_addr = addr;
  p.line_rkey = rkey;
  p.txid = arts_net_rdzv_txid_next();
  arts_transport_send_async((int)a->releaser, (char *)&p, sizeof(p));
}

void arts_handler_db_flush_cts(const struct arts_db_flush_cts_args_s *a) {
  struct arts_cut_s *cut = (struct arts_cut_s *)(uintptr_t)a->cut;
  cut->landing.addr = a->line_addr;
  cut->landing.key = a->line_rkey;
  cut->landing.txid = a->txid;
  if (arts_edt_queue_unit(cut)) {
    arts_edt_queue_continue(cut, write_back_cleared);
  }
}

/* A moving EDT's block (move.h).
 * No right exists here and no word names a holder: the program lets no two
 * write holds of a block overlap, so nothing is closed, and the taker's part of
 * the block is E's private copy, or the line itself where the taker is the
 * home. The home learns one thing, that the taker has the block, for the
 * destroy's roster; its answer brings the credit of the first write-back.  The
 * EDT's write-backs, release and destroy of the block wait behind that answer,
 * so the roster is complete before a destroy that follows them can arrive. */

bool arts_db_move_look(struct arts_db_cache_s *cache,
                       arts_db_access_mode_t mode) {
  (void)cache;
  (void)mode;
  return true;
}

bool arts_db_move_close(struct arts_db_cache_s *cache) {
  (void)cache;
  return true;
}

void arts_db_move_undo(struct arts_db_cache_s *cache) { (void)cache; }

uint32_t arts_db_move_trailer_max(void) { return 0; }

/* A write acquisition not yet begun holds what the line holds, so on the home
 * it goes on in the line; a read keeps the bytes it held, which the line may
 * have lost since. */
bool arts_db_move_needs_bytes(const struct arts_db_s *db,
                              arts_db_access_mode_t mode) {
  return mode != DB_MODE_RW || db == NULL || !is_home(&db->cache);
}

struct arts_db_buffer_s *
arts_db_move_land(struct arts_db_s *db, uint64_t size,
                  struct arts_msg_move_landing_s *out) {
  (void)db;
  return arts_move_landing_draw(size, out);
}

uint64_t arts_db_move_give(struct arts_db_s *db, unsigned int taker,
                           struct arts_msg_move_right_s *r, void *trailer) {
  (void)db;
  (void)taker;
  (void)r;
  (void)trailer;
  return 0;
}

void arts_db_move_install(struct arts_move_in_s *in) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(in->db);
  struct arts_db_cache_s *cache = &db->cache;
  /* A write-back moves as many bytes as the cache says the block has. */
  arts_db_cache_learn_size(cache, in->right.length);
  arts_shared_ptr_t held = NULL;
  if (in->landing != NULL) {
    held = arts_db_buf_landing_own(in->landing);
    in->landing = NULL;
  } else if (is_home(cache)) {
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    held = arts_db_buf_acquire(cache);
  }
  struct arts_db_buffer_s *buf =
      (struct arts_db_buffer_s *)arts_shared_get(held);
  struct arts_dep_acq_s *rec = &in->edt->dep_acq[in->slot];
  rec->subtype = ARTS_DB;
  rec->ptr = buf != NULL ? buf->data : NULL;
  rec->pin = in->db;
  in->db = NULL;
  arts_move_tell_home(in);
}

void arts_db_move_home(struct arts_db_s *db,
                       const struct arts_msg_db_moved_packet_s *p) {
  const unsigned int taker = p->header.rank;
  const arts_guid_t db_guid = db->cache.db_guid;
  ARTS_MOVE_STEP(MOVED_IN, db_guid, taker);
  sharers_mark(db, taker);
  ARTS_MOVE_STEP(NAMED, db_guid, taker);
  /* No expectation is registered for the credit until its commit arrives, so an
   * unused one is a burned counter value. */
  struct arts_msg_move_landing_s credit = {0, 0, 0};
  uint64_t addr = 0;
  uint64_t key = 0;
  if (taker != arts_global_rank_id &&
      line_credential(&db->cache, &addr, &key)) {
    credit.addr = addr;
    credit.key = key;
    credit.txid = arts_net_rdzv_txid_next();
  }
  arts_move_answer(taker, db_guid, p->in, &credit);
}

/* The credit goes into an empty place alone: one that another acquisition of
 * this rank brought may already pair with a write-back under way. */
void arts_db_move_answered(struct arts_move_in_s *in,
                           const struct arts_msg_move_landing_s *credit) {
  struct arts_db_cache_s *cache =
      &((struct arts_db_s *)arts_shared_get(in->edt->dep_acq[in->slot].pin))
           ->cache;
  learn_line(cache, credit->addr, credit->key, 0);
  if (credit->txid != 0) {
    uint64_t none = 0;
    (void)atomic_compare_exchange_strong_explicit(
        &cache->flush_txid, &none, credit->txid, memory_order_release,
        memory_order_relaxed);
  }
}

bool arts_db_move_gates(void) { return false; }

/* ===== create leaves ===================================================== */

/* The home's line exists from the create when the create takes a hold, so a
 * write-back can land before anything else touches the block. */
void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size) {
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  bool absent = (arts_shared_get(h) == NULL);
  arts_db_buf_release(&h);
  if (db_size > 0 && absent) {
    arts_db_buf_install(cache, /*new_version=*/1, /*data_payload=*/NULL, db_size);
  }
}

void arts_db_create_retract_creator_copy(struct arts_db_s *db) { (void)db; }

/* ===== destroy =========================================================== */

/* The teardown is immediate: a read release sends nothing, and a write-back's
 * cut holds its EDT's later synchronizing operations and its destroy of the
 * block until the home ACKs the write-back, so under the destroy contract
 * nothing a release sends can arrive after the destroy.  The destroy round's
 * begin comes first, and only the destroy that wins it retires the block (the
 * slot return), runs the round (coherence.h) and tells the sharers, so its
 * CACHE_DESTROYs leave once however many destroys arrive; the roster is read
 * after the retire, under the count the destroy runs under, and each sharer
 * is charged before its notice leaves.  The home line stays in the
 * descriptor until its destructor. */
void arts_db_destroy_arrived(struct arts_db_s *db) {
  if (!arts_db_destroy_begin(db, 1u)) {
    return;
  }
  bool detached = arts_db_destroy_retire(db);
  assert(detached && "the round's one retire found its home installed");
  (void)detached;
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int n = arts_global_rank_count;
  for (unsigned int r = 0; r < n; r++) {
    if (r != arts_global_rank_id && sharers_test(db, r)) {
      uint64_t token = arts_db_destroy_charge(db);
      arts_send_db_cache_destroy(r, db_guid, token);
    }
  }
  arts_db_destroy_finish(db);
}
