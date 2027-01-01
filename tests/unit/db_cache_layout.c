/* SPDX-License-Identifier: Apache-2.0
 *
 * DB cache / db_s layout: the static invariants every protocol's descriptor
 * keeps, and C-vs-C++ parity of the cell's DB structs.
 *
 * A non-home / stub-installed / creator-remote DB is allocated as a
 * *cache-only stub* of arts_db_cache_stub_size() bytes instead of the full
 * sizeof(struct arts_db_s).  The cache destructor reads db->home_initialized
 * on EVERY free to decide whether to tear the home directory down; on a stub
 * it must read a (zeroed) false and skip teardown.  Therefore the following
 * MUST hold, by construction, for every protocol:
 *
 *   1. stub_size > offsetof(arts_db_s, db_type)         — db_type in bounds
 *      (every coherence lookup/free reads db_type through a stub).
 *   2. stub_size > offsetof(arts_db_s, home_initialized) — home_initialized in
 *      bounds (the destructor reads it on a stub).
 *   3. stub_size == offsetof(arts_db_s, <first home-arm field>) — the stub ends
 *      exactly at the first home-directory field (for VAL rw_holder, or
 *      pending_rw where the home names no holder; lock_state for EXCL; for
 *      INV the round under the HOME read source and bounced under OWNER), so
 *      it INCLUDES home_initialized but omits the bulky home directory.
 *   4. home_initialized is laid out AFTER db_type which is AFTER the cache —
 *      i.e. offsetof(cache)==0 < offsetof(db_type) <
 * offsetof(home_initialized).
 *   4a. self_cb lies after db_type, wholly inside the stub, so a cache-only
 *      stub carries the alias to its control block (every descriptor is
 *      installed with one and retired through it).
 *   5. The buffer's payload member lands at offset 64 (cache-line
 *      boundary), whether it is the inline bytes or a pointer to storage
 *      the descriptor does not own.
 *   6. arts_db_total_size(db) spans the descriptor allocation:
 *      sizeof(arts_db_s) alone for a coherent DB (whose payload is its
 *      coherence buffer), and sizeof(arts_db_s) + db->cache.db_size for a
 *      subtype whose payload is inline after the struct.
 *   7. The home's destroy round (its due word and, where the tree defines
 *      ARTS_RETIRED_HOME_REGISTRY, the back-pointer to its registry node)
 *      lies wholly in the home region, past the cache-only stub: only the
 *      home's full descriptor carries it.
 *   8. (EXCL·RETAIN) The cache's ro_home_token, the home token a read grant
 *      keeps, lies wholly inside the cache-only stub: every rank that holds a
 *      read grant keeps one.
 *   9. (EXCL·PURGE in rank memory) The cache's announce_source, where a
 *      release that found no landing in the home's copy registers its
 *      continuation, lies wholly inside the cache-only stub: that release is
 *      a creator's on another rank than the home, whose descriptor is a stub.
 *  10. (VAL, INV, EXCL) notice_home_token, the home token of the destroy's
 *      answer a rank defers to its read request's closer (VAL's in the
 *      cache, INV's and EXCL's in the descriptor's head), lies wholly inside
 *      the cache-only stub: a notice reaches ranks whose descriptor is a
 *      stub.  The word that holds the read axis carries owed in its highest
 *      spare bit: bit 60 of VAL's req_state, bit 58 of INV's cache_state,
 *      bit 59 of EXCL·PURGE's cache_state, bit 43 of EXCL·RETAIN's, the
 *      word's other fields where they were.  On EXCL neither grows anything:
 *      home_initialized lies in the hole after db_type, the token takes its
 *      old place before lock_state, the stub's end, and the cache, the stub
 *      and the descriptor keep their sizes (EXCL·PURGE in rank memory: 96,
 *      120, 256; on the CXL store: 80, 104, 256; EXCL·RETAIN: 128, 152,
 *      320).
 *  11. (INV) The invalidation round's three words are one struct.  Under
 *      the HOME read source it is the descriptor's first home-arm field (3),
 *      wholly in the home region, and the publication axis hver follows it.
 *      The cache's owed_ack_rank, the rank a kill-marked fetch's owed ack
 *      goes to, lies in the hole between writer_count and the buffer's slot
 *      and costs no byte: the slot stays at the first offset its alignment
 *      allows after writer_count.
 *  12. (INV under the OWNER read source) The round runs at the rank that
 *      holds the write grant, which can be any rank: the list of the ranks
 *      it served (served) and the round's struct lie in the cache, in that
 *      order at its end, and so wholly inside the cache-only stub, and the
 *      descriptor's home region carries no round.  The home's held reads
 *      (bounced) are the descriptor's first home-arm field (3), one
 *      lock-free stack head wholly in the home region, before the destroy
 *      roster.  Where the cache carries the census flag of its last install
 *      and no GPU staging state, the cache is 224 bytes, the descriptor 384
 *      (448 with the registry's back-pointer in its destroy round) and
 *      bounced lies at 344.
 *  13. (VAL and INV where the home revokes) The holder word's encoding.
 *      rw_holder, 32 bits, is [number:15 | rank:16]: a word made from a rank
 *      and a number gives both back, a rank fills its field without reaching
 *      the number's, the number is taken modulo 2^15, and a word made with
 *      number 0 is the rank itself, which a descriptor starts with; a tenure
 *      is newer than another by serial comparison, across the wrap too.  The
 *      cache's tenure fills a hole (INV's after incoming_new_owner, VAL's
 *      after writer_count) and costs no byte, and the home's slot of a
 *      returned order lies past the cache-only stub.
 *  14. (VAL and INV where the right goes home with each turn) The cache's mark
 *      of a right that came with an EDT, right_moved, lies in the hole after
 *      credit_owed, which ends at req_state (VAL) or pub_flight (INV), and
 *      costs no byte.
 *
 * The descriptors have ONE definition per cell.  Their atomic members are
 * spelled _Atomic(T), which a C++ translation unit (the CUDA sources, and
 * the C sources a GPU build compiles as CUDA) sees as std::atomic<T>, and
 * such a unit shares the descriptors with the C runtime.  This source is
 * compiled both as C and as C++; each compilation prints one line of the
 * cell's DB struct sizes and member offsets, and a ctest of its own compares
 * the two lines.
 *
 * This is a pure static-layout test: it starts no runtime and links nothing.
 * Built per protocol; the first home-arm field and the member set are
 * protocol-dependent and selected by the same #if ladder the runtime header
 * (coherence/types.h) uses.
 */

#include "arts/coherence/types.h"

#include <assert.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The protocol-dependent first home-arm field, mirroring
 * arts_db_cache_stub_size() in coherence/types.h. */
#if defined(ARTS_VALIDITY_EXCL)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, lock_state)
#elif defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, bounced)
#elif defined(ARTS_VALIDITY_INV)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, round)
#elif defined(ARTS_VALIDITY_FLUSH)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, sharers)
#elif defined(ARTS_VALIDITY_VAL) && defined(ARTS_RETENTION_PURGE)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, pending_rw)
#elif defined(ARTS_VALIDITY_VAL)
#define FIRST_HOME_ARM_OFF offsetof(struct arts_db_s, rw_holder)
#endif

/* --- Compile-time invariants (the load-bearing ones) ------------------- */

/* (5) the buffer's payload member at offset 64. */
static_assert(offsetof(struct arts_db_buffer_s, data) == 64,
              "the buffer's payload member must land at offset 64 "
              "(cache-line boundary)");

/* (4) cache first, then db_type, then home_initialized. */
static_assert(offsetof(struct arts_db_s, cache) == 0,
              "cache must be the FIRST member of arts_db_s");
static_assert(offsetof(struct arts_db_s, db_type) >
                  offsetof(struct arts_db_s, cache),
              "db_type must follow the cache");
static_assert(offsetof(struct arts_db_s, home_initialized) >
                  offsetof(struct arts_db_s, db_type),
              "home_initialized must follow db_type");
/* (4a) self_cb inside the stub's span, before the home fields. */
static_assert(offsetof(struct arts_db_s, self_cb) >
                  offsetof(struct arts_db_s, db_type),
              "self_cb must follow db_type");
static_assert(offsetof(struct arts_db_s, self_cb) + sizeof(arts_shared_ptr_t) <=
                  FIRST_HOME_ARM_OFF,
              "self_cb must lie inside the cache-only stub");
/* (7) the destroy round past the stub, inside the full descriptor. */
static_assert(offsetof(struct arts_db_s, destroy_round) >= FIRST_HOME_ARM_OFF,
              "the destroy round must lie past the cache-only stub");
static_assert(offsetof(struct arts_db_s, destroy_round) +
                      sizeof(struct arts_db_destroy_round_s) <=
                  sizeof(struct arts_db_s),
              "the destroy round must lie inside the full descriptor");

#ifdef __cplusplus
#define LAYOUT_LANG "cpp"
#else
#define LAYOUT_LANG "c"
#endif

/* One struct's size and alignment, then one member's offset and size. */
#define TYPE(t) printf(" " #t "=%zu/%zu", sizeof(t), (size_t)alignof(t))
#define MEMBER(t, m)                                                           \
  printf(" " #t "." #m "=%zu/%zu", offsetof(t, m), sizeof(((t *)0)->m))
/* A member whose size is not the struct's to state (a flexible array). */
#define OFFSET(t, m) printf(" " #t "." #m "=%zu", offsetof(t, m))

typedef struct arts_db_cache_s cache_t;
typedef struct arts_db_s db_t;
typedef struct arts_db_buffer_s buffer_t;
typedef struct arts_db_rw_waiter_s rw_waiter_t;
typedef struct arts_db_destroy_round_s destroy_round_t;
#ifndef ARTS_VALIDITY_FLUSH
typedef struct arts_home_grantreq_node_s grantreq_node_t;
typedef struct arts_home_grantreq_queue_s grantreq_queue_t;
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
typedef struct arts_db_reader_pool_s reader_pool_t;
typedef struct arts_db_reader_node_s reader_node_t;
#endif
#ifdef ARTS_VALIDITY_INV
typedef struct arts_db_inv_round_s inv_round_t;
#ifdef ARTS_READ_SOURCE_OWNER
typedef struct arts_db_inv_bounced_s inv_bounced_t;
#endif
#endif
#ifdef ARTS_VALIDITY_EXCL
typedef struct arts_lock_ro_node_s lock_ro_node_t;
typedef struct arts_db_excl_waiter_s excl_waiter_t;
#endif

/* Every member of the cell's DB structs, so the sibling compilation can be
 * compared byte for byte: size and alignment alone cannot detect two members
 * moving within unchanged padding. */
static void print_fingerprint(void) {
  printf("DB_LAYOUT %s", LAYOUT_LANG);

  TYPE(buffer_t);
  MEMBER(buffer_t, version);
  MEMBER(buffer_t, cb);
  OFFSET(buffer_t, data);
  TYPE(rw_waiter_t);
  MEMBER(rw_waiter_t, link);
  MEMBER(rw_waiter_t, edt);
#ifdef ARTS_DEBUG_WAKE_GUID
  MEMBER(rw_waiter_t, edt_guid);
#endif
  MEMBER(rw_waiter_t, slot);
#if ARTS_DB_CENSUS
  MEMBER(rw_waiter_t, census_held);
#endif
#ifndef ARTS_VALIDITY_FLUSH
  TYPE(grantreq_node_t);
  MEMBER(grantreq_node_t, next);
  MEMBER(grantreq_node_t, rank);
  MEMBER(grantreq_node_t, have_version);
  MEMBER(grantreq_node_t, rdzv);
  MEMBER(grantreq_node_t, token);
  TYPE(grantreq_queue_t);
  MEMBER(grantreq_queue_t, tail);
  MEMBER(grantreq_queue_t, head);
  MEMBER(grantreq_queue_t, stub);
#endif

  TYPE(cache_t);
#if defined(ARTS_VALIDITY_INV) || defined(ARTS_VALIDITY_EXCL)
  MEMBER(cache_t, cache_state);
#endif
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE) &&            \
    !defined(ARTS_USE_CXL)
  MEMBER(cache_t, announce_source);
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  MEMBER(cache_t, writer_count);
#endif
  MEMBER(cache_t, buffer);
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  MEMBER(cache_t, pending_rw);
#ifdef ARTS_VALIDITY_VAL
  MEMBER(cache_t, req_state);
#endif
#ifndef ARTS_RETENTION_PURGE
  MEMBER(cache_t, incoming_new_owner);
  MEMBER(cache_t, tenure);
  MEMBER(cache_t, incoming_new_owner_rdzv);
  MEMBER(cache_t, incoming_new_owner_have);
  MEMBER(cache_t, incoming_new_owner_token);
  MEMBER(cache_t, incoming_new_owner_home_token);
#endif
  MEMBER(cache_t, cached_version);
#ifdef ARTS_READ_SOURCE_HOME
  MEMBER(cache_t, pub_flight);
  MEMBER(cache_t, pub_waiters);
  MEMBER(cache_t, pub_parked);
  MEMBER(cache_t, home_pub_addr);
  MEMBER(cache_t, home_pub_rkey);
  MEMBER(cache_t, home_pub_txid);
#endif
#ifdef ARTS_RETENTION_PURGE
  MEMBER(cache_t, right_moved);
#endif
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  MEMBER(cache_t, reader_pool);
#if defined(ARTS_READ_SOURCE_OWNER) && ARTS_DB_CENSUS
  MEMBER(cache_t, census_install_remote);
#endif
#ifdef ARTS_VALIDITY_INV
  MEMBER(cache_t, owed_ack_token);
  MEMBER(cache_t, owed_ack_rank);
  MEMBER(db_t, notice_home_token);
#else
  MEMBER(cache_t, notice_home_token);
#endif
  TYPE(reader_pool_t);
  MEMBER(reader_pool_t, chunks);
  MEMBER(reader_pool_t, next_fresh);
  MEMBER(reader_pool_t, free_head);
  TYPE(reader_node_t);
  MEMBER(reader_node_t, next);
  MEMBER(reader_node_t, slot);
  MEMBER(reader_node_t, edt);
#ifdef ARTS_DEBUG_WAKE_GUID
  MEMBER(reader_node_t, edt_guid);
#endif
#if ARTS_DB_CENSUS
  MEMBER(reader_node_t, census_held);
#endif
#endif
#ifdef ARTS_VALIDITY_EXCL
  TYPE(lock_ro_node_t);
  MEMBER(lock_ro_node_t, link);
  MEMBER(lock_ro_node_t, rank);
  MEMBER(lock_ro_node_t, rdzv);
  MEMBER(lock_ro_node_t, token);
  TYPE(excl_waiter_t);
  MEMBER(excl_waiter_t, link);
  MEMBER(excl_waiter_t, edt);
#ifdef ARTS_DEBUG_WAKE_GUID
  MEMBER(excl_waiter_t, edt_guid);
#endif
  MEMBER(excl_waiter_t, slot);
  MEMBER(cache_t, ro_pending);
  MEMBER(cache_t, rw_pending);
#if defined(ARTS_RETENTION_RETAIN)
  MEMBER(cache_t, ro_serve);
  MEMBER(cache_t, migrate_rdzv);
  MEMBER(cache_t, migrate_token);
  MEMBER(cache_t, migrate_home_token);
  MEMBER(cache_t, ro_home_token);
#elif !defined(ARTS_USE_CXL)
  MEMBER(cache_t, home_pub_rdzv);
#endif
#ifdef ARTS_USE_CXL
  MEMBER(cache_t, cxl_addr);
#endif
#endif
#ifdef ARTS_VALIDITY_FLUSH
  MEMBER(cache_t, home_line_addr);
  MEMBER(cache_t, home_line_rkey);
  MEMBER(cache_t, flush_txid);
#endif
  MEMBER(cache_t, db_guid);
  MEMBER(cache_t, db_size);
  MEMBER(cache_t, payload_pending);
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  MEMBER(cache_t, served);
  MEMBER(cache_t, round);
#endif

  TYPE(db_t);
  MEMBER(db_t, cache);
  MEMBER(db_t, db_type);
  MEMBER(db_t, self_cb);
  MEMBER(db_t, home_initialized);
#if defined(ARTS_VALIDITY_EXCL)
  MEMBER(db_t, notice_home_token);
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
#ifndef ARTS_RETENTION_PURGE
  MEMBER(db_t, rw_holder);
  MEMBER(db_t, pending_install_owner);
  MEMBER(db_t, kept_order);
#else
  MEMBER(db_t, pending_return_from);
  MEMBER(db_t, pending_return_cut);
  MEMBER(db_t, pending_return_token);
  MEMBER(db_t, pending_return_version);
  MEMBER(db_t, pending_return_ack);
  MEMBER(db_t, pending_return_credit);
#endif
  MEMBER(db_t, pending_rw);
  MEMBER(db_t, grant_baton);
  MEMBER(db_t, cached_ranks);
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_HOME)
  MEMBER(db_t, cached_version);
#endif
#ifdef ARTS_VALIDITY_INV
#ifdef ARTS_READ_SOURCE_HOME
  MEMBER(db_t, round);
#endif
  TYPE(inv_round_t);
  MEMBER(inv_round_t, round_queue);
  MEMBER(inv_round_t, round_acks);
  MEMBER(inv_round_t, round_entries);
#ifdef ARTS_READ_SOURCE_HOME
  MEMBER(db_t, hver);
  MEMBER(db_t, roster);
#else
  MEMBER(db_t, bounced);
  TYPE(inv_bounced_t);
  MEMBER(inv_bounced_t, link);
  MEMBER(inv_bounced_t, requester);
  MEMBER(inv_bounced_t, rdzv);
  MEMBER(inv_bounced_t, token);
#endif
#endif
#ifdef ARTS_VALIDITY_EXCL
  MEMBER(db_t, lock_state);
  MEMBER(db_t, rw_waiters);
  MEMBER(db_t, ro_waiters);
  MEMBER(db_t, cached_ranks);
#ifdef ARTS_RETENTION_RETAIN
  MEMBER(db_t, ro_retainers);
#endif
#endif
#ifdef ARTS_VALIDITY_FLUSH
  MEMBER(db_t, sharers);
  MEMBER(db_t, sharer_words);
#endif
  MEMBER(db_t, destroy_round);
  TYPE(destroy_round_t);
  MEMBER(destroy_round_t, due);
#ifdef ARTS_RETIRED_HOME_REGISTRY
  MEMBER(destroy_round_t, registry);
#endif
#ifdef ARTS_GPU_LAYOUT
  MEMBER(db_t, gpu_lock);
  MEMBER(db_t, version);
  MEMBER(db_t, time_stamp);
#endif

  printf("\n");
}

int main(void) {
  int rc = 0;
  uint64_t stub = arts_db_cache_stub_size();
  size_t off_db_type = offsetof(struct arts_db_s, db_type);
  size_t off_home_init = offsetof(struct arts_db_s, home_initialized);
  size_t off_first_home = FIRST_HOME_ARM_OFF;

  /* (1) db_type in bounds of the stub. */
  if (!(stub > off_db_type)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: stub_size(%llu) must be > "
                  "offsetof(db_type)=%zu\n",
                  (unsigned long long)stub, off_db_type);
    rc = 1;
  }
  /* (2) home_initialized in bounds. */
  if (!(stub > off_home_init)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: stub_size(%llu) must be > "
                  "offsetof(home_initialized)=%zu (the teardown reads it)\n",
                  (unsigned long long)stub, off_home_init);
    rc = 1;
  }
  /* (4a) The stub carries the whole self_cb. */
  size_t off_self_cb = offsetof(struct arts_db_s, self_cb);
  if (!(stub >= off_self_cb + sizeof(((struct arts_db_s *)0)->self_cb))) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: stub_size(%llu) truncates self_cb "
                  "(end=%zu)\n",
                  (unsigned long long)stub,
                  off_self_cb + sizeof(((struct arts_db_s *)0)->self_cb));
    rc = 1;
  }
  /* The stub must still leave room to read the whole bool home_initialized. */
  if (!(stub >=
        off_home_init + sizeof(((struct arts_db_s *)0)->home_initialized))) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: stub_size(%llu) truncates "
                  "home_initialized (end=%zu)\n",
                  (unsigned long long)stub,
                  off_home_init +
                      sizeof(((struct arts_db_s *)0)->home_initialized));
    rc = 1;
  }
  /* (3) stub ends exactly at the first home-arm field. */
  if (stub != off_first_home) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: stub_size(%llu) != "
                  "offsetof(first home-arm field)=%zu\n",
                  (unsigned long long)stub, off_first_home);
    rc = 1;
  }
  /* first home-arm field must be at or after home_initialized. */
  if (!(off_first_home >= off_home_init)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: first home-arm off(%zu) precedes "
                  "home_initialized(%zu)\n",
                  off_first_home, off_home_init);
    rc = 1;
  }
  /* (7) the destroy round, every field of it, in the home region. */
  size_t off_round = offsetof(struct arts_db_s, destroy_round);
  size_t off_due = off_round + offsetof(struct arts_db_destroy_round_s, due);
  if (!(off_round >= stub && off_due >= stub &&
        off_round + sizeof(struct arts_db_destroy_round_s) <=
            sizeof(struct arts_db_s))) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: the destroy round [%zu, %zu) is not "
                  "in the home region [%llu, %zu)\n",
                  off_round, off_round + sizeof(struct arts_db_destroy_round_s),
                  (unsigned long long)stub, sizeof(struct arts_db_s));
    rc = 1;
  }
#ifdef ARTS_RETIRED_HOME_REGISTRY
  size_t off_registry =
      off_round + offsetof(struct arts_db_destroy_round_s, registry);
  if (!(off_registry >= stub &&
        off_registry + sizeof(((struct arts_db_destroy_round_s *)0)->registry) <=
            sizeof(struct arts_db_s))) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: the registry back-pointer at %zu is "
                  "not in the home region [%llu, %zu)\n",
                  off_registry, (unsigned long long)stub,
                  sizeof(struct arts_db_s));
    rc = 1;
  }
#endif

  /* (6) total_size spans the descriptor allocation, which the subtype decides:
   * the struct alone when the payload lives in the coherence buffer, struct +
   * payload when it is inline. */
  struct arts_db_s db;
  memset((void *)&db, 0, sizeof(db));
  uint64_t sizes[] = {0, 1, 64, 4096};
  for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    atomic_store_explicit(&db.cache.db_size, sizes[i], memory_order_relaxed);
    db.db_type = ARTS_DB;
    uint64_t got = arts_db_total_size(&db);
    if (got != (uint64_t)sizeof(struct arts_db_s)) {
      (void)fprintf(stderr,
                    "FAIL db_cache_layout: coherent total_size(db_size=%llu)"
                    "=%llu, expected %llu\n",
                    (unsigned long long)sizes[i], (unsigned long long)got,
                    (unsigned long long)sizeof(struct arts_db_s));
      rc = 1;
    }
    db.db_type = ARTS_DB_GPU_PIN;
    uint64_t want = (uint64_t)sizeof(struct arts_db_s) + sizes[i];
    got = arts_db_total_size(&db);
    if (got != want) {
      (void)fprintf(stderr,
                    "FAIL db_cache_layout: inline total_size(db_size=%llu)"
                    "=%llu, expected %llu\n",
                    (unsigned long long)sizes[i], (unsigned long long)got,
                    (unsigned long long)want);
      rc = 1;
    }
  }
  db.db_type = ARTS_DB;

#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE)
  /* The exclusion arm's two words under PURGE.  Cache word:
   * [rw_state:2 (63..62) | ro_state:2 (61..60) | owed:1 (59) | spare:1 (58) |
   *  rw_count:28 (57..30) | ro_count:30 (29..0)].  Home lock_state:
   * [teardown:1 (63) | state_bit:1 (62) | spare:18 (61..44) |
   *  w:22 (43..22) | r:22 (21..0)], whose counts hold one request per rank
   * of the rank space (ARTS_RANK_LIMIT ranks). */
  if (CACHE_OWED_BIT != (uint64_t)1 << 59 ||
      (CACHE_MAKE(3u, 3u, CACHE_RW_CNT_MASK, CACHE_CNT_MASK) &
       CACHE_OWED_BIT) != 0u ||
      (CACHE_MAKE(3u, 3u, CACHE_RW_CNT_MASK, CACHE_CNT_MASK) |
       CACHE_OWED_BIT) != ~((uint64_t)1 << 58) ||
      CACHE_MAKE(0u, 0u, CACHE_RW_CNT_MASK, 0u) != (uint64_t)0x0fffffffULL
                                                       << 30) {
    (void)fprintf(stderr, "FAIL db_cache_layout: owed is not bit 59 of the "
                          "cache word, or its fields do not fill bits 63..59 "
                          "and 57..0\n");
    rc = 1;
  }
  if (LOCK_MAKE_STATE_TD(1u, 1u, EXCL_STATE_W_MASK, EXCL_STATE_R_MASK) !=
          (uint64_t)0xc0000fffffffffffULL ||
      LOCK_MAKE_STATE_TD(1u, 0u, 0u, 0u) != (uint64_t)1 << 63 ||
      LOCK_MAKE_STATE(1u, 0u, 0u) != (uint64_t)1 << 62 ||
      LOCK_MAKE_STATE(0u, EXCL_STATE_W_MASK, 0u) != (uint64_t)0x3fffffULL
                                                        << 22 ||
      EXCL_STATE_W_MASK < (uint64_t)ARTS_RANK_LIMIT ||
      EXCL_STATE_R_MASK < (uint64_t)ARTS_RANK_LIMIT) {
    (void)fprintf(stderr, "FAIL db_cache_layout: lock_state's fields do not "
                          "fill bits 63..62 and 43..0, or a count cannot "
                          "hold every rank\n");
    rc = 1;
  }
#endif
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  /* The exclusion arm's cache word under RETAIN: [ro_granted:1 (63) |
   * owner:1 (62) | rw_st:2 (61..60) | ro_st:2 (59..58) | migrate_target:14
   * (57..44) | owed:1 (43) | spare:1 (42) | wc:20 (41..22) | rc:22
   * (21..0)]. */
  uint64_t retain_fields =
      CACHE_MAKE_FULL(1u, 3u, 3u, CACHE_OWNER_MT_MASK, CACHE_OWNER_WC_MASK,
                      CACHE_OWNER_RC_MASK) |
      CACHE_OWNER_LEASED_MASK;
  if (CACHE_OWED_BIT != (uint64_t)1 << 43 ||
      (retain_fields & CACHE_OWED_BIT) != 0u ||
      (retain_fields | CACHE_OWED_BIT) != ~((uint64_t)1 << 42) ||
      CACHE_MAKE_FULL(0u, 0u, 0u, 0u, CACHE_OWNER_WC_MASK, 0u) !=
          (uint64_t)0xfffffULL << 22) {
    (void)fprintf(stderr, "FAIL db_cache_layout: owed is not bit 43 of the "
                          "RETAIN cache word, or its fields do not fill bits "
                          "63..43 and 41..0\n");
    rc = 1;
  }
  /* (8) the read grant's home token inside the cache-only stub. */
  size_t end_ro_home_token =
      offsetof(struct arts_db_s, cache) +
      offsetof(struct arts_db_cache_s, ro_home_token) +
      sizeof(((struct arts_db_cache_s *)0)->ro_home_token);
  if (!(end_ro_home_token <= stub)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: ro_home_token ends at %zu, past the "
                  "cache-only stub (%llu)\n",
                  end_ro_home_token, (unsigned long long)stub);
    rc = 1;
  }
#endif
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_PURGE) &&            \
    !defined(ARTS_USE_CXL)
  /* (9) the continuation's slot inside the cache-only stub. */
  size_t end_announce_source =
      offsetof(struct arts_db_s, cache) +
      offsetof(struct arts_db_cache_s, announce_source) +
      sizeof(((struct arts_db_cache_s *)0)->announce_source);
  if (!(end_announce_source <= stub)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: announce_source ends at %zu, past the "
                  "cache-only stub (%llu)\n",
                  end_announce_source, (unsigned long long)stub);
    rc = 1;
  }
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
  /* (10) the deferred answer's home token inside the cache-only stub, and
   * owed's bit in the word that holds the read axis. */
#ifndef ARTS_VALIDITY_VAL
  size_t end_notice_home_token =
      offsetof(struct arts_db_s, notice_home_token) +
      sizeof(db.notice_home_token);
  size_t size_notice_home_token = sizeof(db.notice_home_token);
#else
  size_t end_notice_home_token =
      offsetof(struct arts_db_s, cache) +
      offsetof(struct arts_db_cache_s, notice_home_token) +
      sizeof(((struct arts_db_cache_s *)0)->notice_home_token);
  size_t size_notice_home_token = sizeof(db.cache.notice_home_token);
#endif
  if (!(end_notice_home_token <= stub) ||
      size_notice_home_token != sizeof(uint64_t)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: notice_home_token ends at %zu, past "
                  "the cache-only stub (%llu), or is not 64 bits\n",
                  end_notice_home_token, (unsigned long long)stub);
    rc = 1;
  }
  /* Its place costs no byte: INV's and EXCL's in the descriptor's head, past
   * the cache and self_cb; VAL's in the cache, in the hole between
   * writer_count and the buffer's 16-aligned slot. */
#ifndef ARTS_VALIDITY_VAL
  if (!(offsetof(struct arts_db_s, notice_home_token) >=
            sizeof(struct arts_db_cache_s) &&
        offsetof(struct arts_db_s, notice_home_token) >=
            off_self_cb + sizeof(((struct arts_db_s *)0)->self_cb))) {
    (void)fprintf(stderr, "FAIL db_cache_layout: notice_home_token is not in "
                          "the descriptor's head past the cache and "
                          "self_cb\n");
    rc = 1;
  }
#else
  if (!(offsetof(struct arts_db_cache_s, notice_home_token) >=
            offsetof(struct arts_db_cache_s, writer_count) +
                sizeof(((struct arts_db_cache_s *)0)->writer_count) &&
        end_notice_home_token <= offsetof(struct arts_db_cache_s, buffer))) {
    (void)fprintf(stderr, "FAIL db_cache_layout: VAL's notice_home_token is "
                          "not in the cache's hole between writer_count and "
                          "buffer\n");
    rc = 1;
  }
#endif
#endif
#if defined(ARTS_VALIDITY_EXCL)
  /* home_initialized in the hole after db_type, before self_cb; the token
   * right before lock_state, the stub's end. */
  size_t off_home_init_x = offsetof(struct arts_db_s, home_initialized);
  if (!(off_home_init_x == off_db_type + sizeof(arts_db_types_t) &&
        off_home_init_x + sizeof(bool) <= off_self_cb &&
        offsetof(struct arts_db_s, notice_home_token) + sizeof(uint64_t) ==
            stub)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: home_initialized is not in "
                          "the hole after db_type, or notice_home_token does "
                          "not end where the stub does\n");
    rc = 1;
  }
#ifndef ARTS_GPU_LAYOUT
#if defined(ARTS_RETENTION_RETAIN)
  const size_t want_cache = 128u, want_stub = 152u, want_db = 320u;
#elif defined(ARTS_USE_CXL)
  const size_t want_cache = 80u, want_stub = 104u, want_db = 256u;
#else
  const size_t want_cache = 96u, want_stub = 120u, want_db = 256u;
#endif
  if (sizeof(struct arts_db_cache_s) != want_cache || stub != want_stub
#ifdef ARTS_RETIRED_HOME_REGISTRY
      || sizeof(struct arts_db_s) != want_db
#endif
  ) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: the cache is %zu bytes and the stub "
                  "%llu, the descriptor %zu; expected %zu, %zu and %zu\n",
                  sizeof(struct arts_db_cache_s), (unsigned long long)stub,
                  sizeof(struct arts_db_s), want_cache, want_stub, want_db);
    rc = 1;
  }
#endif
#endif
#ifdef ARTS_VALIDITY_VAL
  /* [rw:2 (63..62) | ro:1 (61) | owed:1 (60) | spare:2 (59..58) |
   *  group:29 (57..29) | next:29 (28..0)] */
  if (VREQ_OWED_BIT != (uint64_t)1 << 60 ||
      (VREQ_MAKE(3u, 1u, VREQ_HEAD_MASK, VREQ_HEAD_MASK) | VREQ_OWED_BIT) !=
          ~((uint64_t)3 << 58)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: owed is not bit 60 of the "
                          "request word, or its fields do not fill bits "
                          "63..60 and 57..0\n");
    rc = 1;
  }
#endif
#ifdef ARTS_VALIDITY_INV
  /* [ro:2 (63..62) | inflight:1 (61) | rw:2 (60..59) | owed:1 (58) |
   *  spare:29 (57..29) | head_ro:29 (28..0)] */
  if (INV_CACHE_OWED_BIT != (uint64_t)1 << 58 ||
      (INV_CACHE_WITH_REQ(INV_CACHE_MAKE(3u, 1u, INV_CACHE_HEAD_MASK), 3u) |
       INV_CACHE_OWED_BIT) !=
          (((uint64_t)0x3f << 58) | (uint64_t)0x1fffffffULL)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: owed is not bit 58 of the "
                          "cache word, or its fields do not fill bits 63..58 "
                          "and 28..0\n");
    rc = 1;
  }
  /* (11) under the HOME read source the round in the home region and hver
   * after it; owed_ack_rank in a hole. */
#ifdef ARTS_READ_SOURCE_HOME
  size_t off_inv_round = offsetof(struct arts_db_s, round);
  if (!(off_inv_round >= stub &&
        off_inv_round + sizeof(struct arts_db_inv_round_s) <=
            sizeof(struct arts_db_s))) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: the invalidation round [%zu, %zu) is "
                  "not in the home region [%llu, %zu)\n",
                  off_inv_round,
                  off_inv_round + sizeof(struct arts_db_inv_round_s),
                  (unsigned long long)stub, sizeof(struct arts_db_s));
    rc = 1;
  }
  if (!(offsetof(struct arts_db_s, hver) >=
        off_inv_round + sizeof(struct arts_db_inv_round_s))) {
    (void)fprintf(stderr, "FAIL db_cache_layout: hver does not follow the "
                          "invalidation round\n");
    rc = 1;
  }
#else
  /* (12) the list and the round at the cache's end, inside the stub; the
   * held reads the first home-arm field, in the home region before the
   * destroy roster. */
  size_t off_served = offsetof(struct arts_db_cache_s, served);
  size_t off_cache_round = offsetof(struct arts_db_cache_s, round);
  if (!(off_served >=
            offsetof(struct arts_db_cache_s, payload_pending) +
                sizeof(((struct arts_db_cache_s *)0)->payload_pending) &&
        off_cache_round >= off_served + sizeof(struct arts_rank_bitset_s) &&
        off_cache_round + sizeof(struct arts_db_inv_round_s) <=
            sizeof(struct arts_db_cache_s) &&
        sizeof(struct arts_db_cache_s) <= stub)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: served [%zu, %zu) and the round "
                  "[%zu, %zu) are not the last members of the cache (%zu "
                  "bytes), inside the cache-only stub (%llu)\n",
                  off_served, off_served + sizeof(struct arts_rank_bitset_s),
                  off_cache_round,
                  off_cache_round + sizeof(struct arts_db_inv_round_s),
                  sizeof(struct arts_db_cache_s), (unsigned long long)stub);
    rc = 1;
  }
  size_t off_bounced = offsetof(struct arts_db_s, bounced);
  if (!(off_bounced == stub &&
        sizeof(((struct arts_db_s *)0)->bounced) == sizeof(arts_lf_stack_t) &&
        off_bounced + sizeof(arts_lf_stack_t) <=
            offsetof(struct arts_db_s, cached_ranks) &&
        offsetof(struct arts_db_inv_bounced_s, link) == 0)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: bounced at %zu is not one stack head "
                  "at the stub's end (%llu), before the destroy roster (%zu), "
                  "or a held read's link is not its first member\n",
                  off_bounced, (unsigned long long)stub,
                  offsetof(struct arts_db_s, cached_ranks));
    rc = 1;
  }
#if ARTS_DB_CENSUS && !defined(ARTS_GPU_LAYOUT)
#ifdef ARTS_RETIRED_HOME_REGISTRY
#define DB_BYTES 448u
#else
#define DB_BYTES 384u
#endif
  if (sizeof(struct arts_db_cache_s) != 224u ||
      sizeof(struct arts_db_s) != DB_BYTES || off_bounced != 344u) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: the cache is %zu bytes, the "
                  "descriptor %zu and bounced lies at %zu; expected 224, %u "
                  "and 344\n",
                  sizeof(struct arts_db_cache_s), sizeof(struct arts_db_s),
                  off_bounced, DB_BYTES);
    rc = 1;
  }
#endif
#endif
  size_t wc_end = offsetof(struct arts_db_cache_s, writer_count) +
                  sizeof(((struct arts_db_cache_s *)0)->writer_count);
  size_t buffer_align = __alignof__(((struct arts_db_cache_s *)0)->buffer);
  size_t off_owed_rank = offsetof(struct arts_db_cache_s, owed_ack_rank);
  if (!(off_owed_rank >= wc_end &&
        off_owed_rank + sizeof(((struct arts_db_cache_s *)0)->owed_ack_rank) <=
            offsetof(struct arts_db_cache_s, buffer) &&
        offsetof(struct arts_db_cache_s, buffer) ==
            (wc_end + buffer_align - 1u) / buffer_align * buffer_align)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: owed_ack_rank at %zu is not in the "
                  "hole between writer_count (end %zu) and the buffer's slot "
                  "(%zu, aligned %zu)\n",
                  off_owed_rank, wc_end,
                  offsetof(struct arts_db_cache_s, buffer), buffer_align);
    rc = 1;
  }
#endif
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_PURGE)
  /* (14) the mark of a right that moved. */
#ifdef ARTS_VALIDITY_VAL
  const size_t after = offsetof(struct arts_db_cache_s, req_state);
  const size_t align = __alignof__(((struct arts_db_cache_s *)0)->req_state);
#else
  const size_t after = offsetof(struct arts_db_cache_s, pub_flight);
  const size_t align = __alignof__(((struct arts_db_cache_s *)0)->pub_flight);
#endif
  const size_t owed_end = offsetof(struct arts_db_cache_s, credit_owed) + 1u;
  if (offsetof(struct arts_db_cache_s, right_moved) != owed_end ||
      after != (owed_end + align - 1u) / align * align || after <= owed_end) {
    (void)fprintf(stderr, "FAIL db_cache_layout: right_moved is not in the "
                          "hole after credit_owed\n");
    rc = 1;
  }
#endif
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    !defined(ARTS_RETENTION_PURGE)
  /* (13) the holder word. */
  if (sizeof(db.rw_holder) != sizeof(uint32_t)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: rw_holder is not 32 bits\n");
    rc = 1;
  }
  const unsigned int top_rank = (unsigned int)ARTS_RANK_LIMIT - 1u;
  if (arts_db_holder_word(top_rank, 0x7FFFu) !=
          (((unsigned int)0x7FFFu << 16) | top_rank) ||
      arts_db_holder_rank(arts_db_holder_word(top_rank, 0x7FFFu)) != top_rank ||
      arts_db_holder_number(arts_db_holder_word(top_rank, 0x7FFFu)) !=
          0x7FFFu ||
      arts_db_holder_rank(arts_db_holder_word(1u, 0x5A5Au)) != 1u ||
      arts_db_holder_number(arts_db_holder_word(1u, 0x5A5Au)) != 0x5A5Au ||
      arts_db_holder_number(arts_db_holder_word(top_rank, 0u)) != 0u ||
      arts_db_holder_word(top_rank, 0u) != top_rank ||
      arts_db_holder_word(3u, 0x7FFFu + 1u) != arts_db_holder_word(3u, 0u) ||
      arts_db_holder_word(3u, 0x7FFFu + 2u) != arts_db_holder_word(3u, 1u) ||
      (arts_db_holder_word(top_rank, 0x7FFFu) >> 31) != 0u ||
      arts_db_holder_word(2u, 1u) == arts_db_holder_word(2u, 2u) ||
      arts_db_holder_word(2u, 1u) == arts_db_holder_word(1u, 1u)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: the holder word is not "
                          "[number:15 | rank:16], its number modulo 2^15\n");
    rc = 1;
  }
  if (!arts_tenure_newer(1u, 0u) || arts_tenure_newer(0u, 1u) ||
      arts_tenure_newer(7u, 7u) || !arts_tenure_newer(0u, 0x7FFFu) ||
      arts_tenure_newer(0x7FFFu, 0u) || !arts_tenure_newer(0x3FFFu, 0u) ||
      arts_tenure_newer(0x4000u, 0u) || !arts_tenure_newer(2u, 0x7FFEu)) {
    (void)fprintf(stderr, "FAIL db_cache_layout: a tenure's number is not "
                          "compared serially modulo 2^15\n");
    rc = 1;
  }
  size_t off_tenure = offsetof(struct arts_db_cache_s, tenure);
#ifdef ARTS_VALIDITY_VAL
  size_t hole = offsetof(struct arts_db_cache_s, writer_count) +
                sizeof(db.cache.writer_count);
  size_t hole_end = offsetof(struct arts_db_cache_s, notice_home_token);
#else
  size_t hole = offsetof(struct arts_db_cache_s, incoming_new_owner) +
                sizeof(db.cache.incoming_new_owner);
  size_t hole_end = offsetof(struct arts_db_cache_s, incoming_new_owner_rdzv);
#endif
  if (off_tenure != hole || hole_end != hole + sizeof(db.cache.tenure)) {
    (void)fprintf(stderr,
                  "FAIL db_cache_layout: tenure at %zu does not fill "
                  "the hole at %zu\n",
                  off_tenure, hole);
    rc = 1;
  }
  if (offsetof(struct arts_db_s, kept_order) < FIRST_HOME_ARM_OFF) {
    (void)fprintf(stderr, "FAIL db_cache_layout: kept_order lies inside the "
                          "cache-only stub\n");
    rc = 1;
  }
#endif

  /* arts_db_of_cache round-trip (cache is first ⇒ same address; NULL-safe). */
  if (arts_db_of_cache(&db.cache) != &db) {
    (void)fprintf(stderr, "FAIL db_cache_layout: of_cache(&db.cache) != &db\n");
    rc = 1;
  }
  if (arts_db_of_cache(NULL) != NULL) {
    (void)fprintf(stderr, "FAIL db_cache_layout: of_cache(NULL) != NULL\n");
    rc = 1;
  }

  if (rc != 0) {
    return 1;
  }
  print_fingerprint();
  printf("PASS db_cache_layout [%s]: stub=%llu db_type=%zu home_init=%zu "
         "first_home_arm=%zu destroy_round=%zu data=64\n",
         LAYOUT_LANG, (unsigned long long)stub, off_db_type, off_home_init,
         off_first_home, off_round);
  return 0;
}
