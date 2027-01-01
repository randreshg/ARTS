/* SPDX-License-Identifier: Apache-2.0
 *
 * VAL and INV: a written block moves with the one EDT of its rank that holds it
 * for writing (arts/coherence/move.h).
 *
 * The write right is at every moment in one place: the giver's word, the GIVE,
 * or the taker's word.  The giver's word is closed before the block is offered
 * and emptied in the frame that sends the GIVE; the taker's is closed from its
 * install to the home's answer, so no writer joins the EDT, and none releases,
 * before the home knows the taker.  A move publishes nothing and retires no
 * copy: the EDT's release does.
 *
 *   RETAIN  A next owner the giver had noted goes with the right; an order that
 *           comes to the giver later finds no right and goes back to the home.
 *   PURGE   The home names no holder and orders none: the hand-back that ends
 *           the EDT's turn says where the right was.  A request the taker had
 *           sent before waits at the home for it like any other.  A move to the
 *           home itself sets its possession outside the serving baton, and
 *           whoever opens the word there looks at the requests that came
 *           meanwhile (arts_db_grant_opened).
 *
 *   OWNER  the giver's trailer goes along as in a ship: INV's list of the ranks
 *          that have a copy, the giver among them, or VAL's version map.  The
 *          EDT begins once the home has answered: until then a read is
 *          redirected to the giver.
 *   HOME   no trailer.  The EDT begins with its bytes; its first operation on
 *          the block, and whatever announces its writes, waits for the answer,
 *          which brings a credit for the first write-back.  On the home itself
 *          the right comes without bytes: every earlier writer's hold went only
 *          once its bytes were in the home's buffer.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/coherence/move.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"

bool arts_db_move_look(struct arts_db_cache_s *cache,
                       arts_db_access_mode_t mode) {
  /* A reader holds bytes and is counted nowhere. */
  return mode == DB_MODE_RO || arts_grant_sole(atomic_load_explicit(
                                   &cache->writer_count, memory_order_acquire));
}

bool arts_db_move_close(struct arts_db_cache_s *cache) {
  return arts_db_grant_close(cache);
}

void arts_db_move_undo(struct arts_db_cache_s *cache) {
  arts_db_grant_reopen(cache);
}

uint32_t arts_db_move_trailer_max(void) {
#ifdef ARTS_READ_SOURCE_OWNER
  return arts_db_grant_trailer_max();
#else
  return 0;
#endif
}

bool arts_db_move_needs_bytes(const struct arts_db_s *db,
                              arts_db_access_mode_t mode) {
#ifdef ARTS_READ_SOURCE_HOME
  return mode != DB_MODE_RW || db == NULL ||
         arts_guid_get_rank(db->cache.db_guid) != arts_global_rank_id;
#else
  (void)db;
  (void)mode;
  return true;
#endif
}

struct arts_db_buffer_s *
arts_db_move_land(struct arts_db_s *db, uint64_t size,
                  struct arts_msg_move_landing_s *out) {
  (void)db;
  return arts_move_landing_draw(size, out);
}

#ifndef ARTS_RETENTION_PURGE
/* The order the closed word had noted, which nobody else writes: a block has
 * one order out, and this one is out until the right went on to its target. */
static void next_leaves(struct arts_db_cache_s *cache,
                        struct arts_msg_move_right_s *r) {
  const struct arts_rdzv_landing_s to = cache->incoming_new_owner_rdzv;
  assert(cache->incoming_new_owner != ARTS_NO_PENDING_OWNER &&
         "a word lost the right to an order that noted its next owner");
  r->flags |= ARTS_MOVE_NEXT;
  r->next = cache->incoming_new_owner;
  r->next_have = cache->incoming_new_owner_have;
  r->next_token = cache->incoming_new_owner_token;
  r->next_home_token = cache->incoming_new_owner_home_token;
  r->next_landing[0] = to.addr;
  r->next_landing[1] = to.key;
  r->next_landing[2] = to.txid;
  r->next_landing[3] = to.cookie;
  arts_db_grant_order_clear(cache);
}

static void next_arrives(struct arts_db_cache_s *cache,
                         const struct arts_msg_move_right_s *r) {
  cache->incoming_new_owner_rdzv =
      (struct arts_rdzv_landing_s){.addr = r->next_landing[0],
                                   .key = r->next_landing[1],
                                   .txid = r->next_landing[2],
                                   .cookie = r->next_landing[3]};
  cache->incoming_new_owner_have = r->next_have;
  cache->incoming_new_owner_token = r->next_token;
  cache->incoming_new_owner_home_token = r->next_home_token;
  cache->incoming_new_owner = r->next;
}
#endif

uint64_t arts_db_move_give(struct arts_db_s *db, unsigned int taker,
                           struct arts_msg_move_right_s *r, void *trailer) {
  struct arts_db_cache_s *cache = &db->cache;
  arts_shared_ptr_t held = arts_db_buf_acquire(cache);
  const struct arts_db_buffer_s *buf =
      (const struct arts_db_buffer_s *)arts_shared_get(held);
  r->version = buf != NULL
                   ? atomic_load_explicit(&buf->version, memory_order_acquire)
                   : 0u;
#ifndef ARTS_RETENTION_PURGE
  const unsigned int tenure =
      atomic_load_explicit(&cache->tenure, memory_order_relaxed);
  r->number = (tenure + 1u) & ARTS_DB_HOLDER_NUMBER_MASK;
#ifndef NDEBUG
  /* While the word is still closed: another right may come here once it is
   * empty. */
  atomic_store_explicit(&cache->tenure, tenure | ARTS_DB_TENURE_LEFT,
                        memory_order_relaxed);
#endif
#endif
  /* The count and the right leave in one step.  Under RETAIN an order that has
   * not taken the right off yet finds none after it, and goes back. */
  const unsigned int was =
      atomic_exchange_explicit(&cache->writer_count, 0u, memory_order_acq_rel);
  assert((was & ~ARTS_GRANT_OWN) == (ARTS_GRANT_CLOSED | 1u) &&
         "the word of a block that leaves counts its EDT alone");
#ifndef ARTS_RETENTION_PURGE
  if (!ARTS_GRANT_OWN_OF(was)) {
    next_leaves(cache, r);
  } else
#endif
  {
    assert(ARTS_GRANT_OWN_OF(was) && "a hold has the right under it");
    r->flags |= ARTS_MOVE_OWN;
  }
  ARTS_MOVE_STEP(COUNTED, cache->db_guid, taker);
  uint64_t size = 0;
#ifdef ARTS_READ_SOURCE_OWNER
  size = arts_db_grant_trailer_compose(cache, buf, trailer);
#else
  (void)trailer;
#endif
  arts_db_buf_release(&held);
  /* seq_cst fence: the emptied word's side of the pairs of the closed word
   * (arts_db_acquire_remote_rw; arts_db_grant_drive's refusal).  Whoever
   * parked asks the home now, one request for all. */
  atomic_thread_fence(memory_order_seq_cst);
  /* No word of the block is touched after this frame, so the request leaves
   * before GIVE does.  Under RETAIN the home can still name this rank then, and
   * its order comes back from here; under PURGE the request waits at the home
   * for the hand-back. */
  arts_db_grant_drive(cache);
  return size;
}

#ifdef ARTS_READ_SOURCE_OWNER
static void trailer_check(const struct arts_move_in_s *in, bool readable) {
  if (!readable) {
    ARTS_ERROR("DB[Guid:%lu] came from rank %u with a trailer of %lu bytes "
               "that this rank cannot read",
               (unsigned long)in->db_guid, in->giver,
               (unsigned long)in->right.trailer_size);
  }
}
#endif

void arts_db_move_install(struct arts_move_in_s *in) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(in->db);
  struct arts_db_cache_s *cache = &db->cache;
  const struct arts_msg_move_right_s *r = &in->right;
  /* By version, as a grant's bytes: a copy this rank has at that version or a
   * later one is as good. */
  if (in->landing != NULL) {
    (void)arts_db_buf_install_landed(cache, r->version, in->landing, in->size);
    in->landing = NULL;
  } else {
    arts_db_cache_learn_size(cache, in->right.length);
    (void)arts_db_buf_ensure(cache, in->size);
  }
#if defined(ARTS_READ_SOURCE_OWNER) && defined(ARTS_VALIDITY_VAL)
  trailer_check(in, r->trailer_size >= 2u * sizeof(uint32_t) &&
                        r->trailer_size ==
                            (2u * sizeof(uint32_t)) +
                                (*(const uint32_t *)in->trailer *
                                 sizeof(struct arts_msg_rank_version_pair_s)) &&
                        arts_rank_u64_map_load(cache->cached_version,
                                               in->trailer, r->trailer_size));
#endif
#ifndef ARTS_RETENTION_PURGE
  /* Only a next owner that came: an order for this rank may stand between its
   * note, in these fields, and its step on the word. */
  if ((r->flags & ARTS_MOVE_NEXT) != 0u) {
    next_arrives(cache, r);
  }
  atomic_store_explicit(&cache->tenure, r->number | ARTS_DB_TENURE_MOVED,
                        memory_order_relaxed);
#else
  if ((r->flags & (ARTS_MOVE_OWN | ARTS_MOVE_NEXT)) != ARTS_MOVE_OWN) {
    ARTS_ERROR("DB[Guid:%lu] came from rank %u with a write right that this "
               "cell does not have",
               (unsigned long)in->db_guid, in->giver);
  }
#ifndef NDEBUG
  atomic_store_explicit(&cache->right_moved, (uint8_t)1, memory_order_relaxed);
#endif
#endif
  const unsigned int was = atomic_fetch_add_explicit(
      &cache->writer_count,
      ((r->flags & ARTS_MOVE_OWN) != 0u ? ARTS_GRANT_OWN : 0u) +
          (ARTS_GRANT_CLOSED | 1u),
      memory_order_acq_rel);
  /* The word of a rank without the right counts nobody, and a block has one
   * right. */
  if (was != 0u) {
    ARTS_ERROR("DB[Guid:%lu] came from rank %u with a write right to a rank "
               "whose grant word was %#x, not 0",
               (unsigned long)in->db_guid, in->giver, was);
  }
  /* This rank's parked readers, as at a grant's install and for its reason: no
   * writer runs before the home's answer. */
  uint8_t census = arts_db_census_serving(true);
  arts_db_grant_cover(cache);
  arts_db_census_served(census);
#if defined(ARTS_READ_SOURCE_OWNER) && defined(ARTS_VALIDITY_INV)
  /* Before MOVED, whose answer lets the first writer of this rank begin, and so
   * before the first round. */
  trailer_check(in, r->trailer_size == cache->served.nwords * sizeof(uint64_t));
  arts_db_grant_list_join(cache, (const uint64_t *)in->trailer,
                          cache->served.nwords);
#endif
  const uint32_t at = in->slot;
  struct arts_dep_acq_s *rec = &in->edt->dep_acq[at];
  rec->subtype = ARTS_DB;
  rec->ptr = arts_db_acquire_local(cache);
  rec->pin = in->db;
  in->db = NULL;
  arts_free(in->trailer);
  in->trailer = NULL;
  arts_move_tell_home(in);
}

void arts_db_move_home(struct arts_db_s *db,
                       const struct arts_msg_db_moved_packet_s *p) {
  const unsigned int taker = p->header.rank;
  const arts_guid_t db_guid = db->cache.db_guid;
  ARTS_MOVE_STEP(MOVED_IN, db_guid, taker);
  /* A destroy, which follows the EDT's release and so this frame's answer, must
   * reach the taker. */
  if (taker != arts_global_rank_id) {
    arts_rank_bitset_note(&db->cached_ranks, taker);
  }
#ifndef ARTS_RETENTION_PURGE
  const bool named = arts_db_holder_advance(db, taker, p->number);
  assert(named && "the taker's tenure has an end only after this answer");
  (void)named;
#endif
  ARTS_MOVE_STEP(NAMED, db_guid, taker);
#ifdef ARTS_READ_SOURCE_OWNER
  arts_db_grant_holder_left(db, p->from);
#endif
#ifndef ARTS_RETENTION_PURGE
  arts_db_kept_order_drain(db);
#endif
  struct arts_msg_move_landing_s credit = {0, 0, 0};
#ifdef ARTS_READ_SOURCE_HOME
  uint64_t addr, key, txid;
  arts_db_publish_credit(db, taker, &addr, &key, &txid);
  credit.addr = addr;
  credit.key = key;
  credit.txid = txid;
#endif
  arts_move_answer(taker, db_guid, p->in, &credit);
}

void arts_db_move_answered(struct arts_move_in_s *in,
                           const struct arts_msg_move_landing_s *credit) {
  struct arts_db_s *db =
      (struct arts_db_s *)arts_shared_get(in->edt->dep_acq[in->slot].pin);
  struct arts_db_cache_s *cache = &db->cache;
#ifdef ARTS_READ_SOURCE_HOME
  /* Into an empty place alone: a credit this rank has may already pair with a
   * flight under way.  Every teacher writes one address and one key. */
  if (credit->txid != 0u) {
    uint64_t none = 0u;
    atomic_store_explicit(&cache->home_pub_addr, credit->addr,
                          memory_order_relaxed);
    atomic_store_explicit(&cache->home_pub_rkey, credit->key,
                          memory_order_relaxed);
    (void)atomic_compare_exchange_strong_explicit(
        &cache->home_pub_txid, &none, credit->txid, memory_order_release,
        memory_order_relaxed);
  }
#else
  (void)credit;
#endif
  const arts_guid_t db_guid = cache->db_guid;
  arts_db_grant_reopen(cache);
  ARTS_MOVE_STEP(OPENED, db_guid, 0u);
}

bool arts_db_move_gates(void) {
#ifdef ARTS_READ_SOURCE_OWNER
  return true;
#else
  return false;
#endif
}
