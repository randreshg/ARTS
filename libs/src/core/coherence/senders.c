/* SPDX-License-Identifier: Apache-2.0
 *
 * Coherence protocol wire-message SENDERS.
 *
 * Each arts_send_db_* helper fills a wire packet (header + body) and either
 * dispatches the matching handler inline (when the destination is the local
 * rank — arts_transport_send_async drops self-sends, and the coherence protocol
 * uses uniform "send to home" semantics including home == self) or hands the
 * packet to the transport layer; bulk payloads travel one-sided into
 * receiver-advertised rendezvous landings, never on the control plane.
 *
 * The receive-side bodies (arts_handler_db_*) and the home-side dedup /
 * transfer helpers live in handlers.c and the arms' TUs.
 *
 * Single-node note: arts_transport_send_async drops messages whose
 * destination is the local rank (net_target_ok warns and drops them).  The
 * coherence protocol uses uniform "send to home" semantics including home ==
 * self, so we dispatch handlers directly when rank == self instead of going
 * over the network.
 */

#include "arts/coherence/handlers.h"

#include "arts/coherence/buffer.h" /* landing alloc / ref-release cb */
#include "arts/coherence/census.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "arts/coherence/coherence.h" /* the self-send helpers */
#include "arts/db.h" /* struct arts_db_s, arts_db_resolve */
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h" /* outbound send helpers */
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h" /* arts_shared_get / arts_shared_release */
#include "arts/counter/Preamble.h"

/* ===== Sender helpers ============================================== */

/* arts_send_db_grant_request / _invalidate / _confirm and the
 * GRANT_RESPONSE sender (arts_db_send_grant_response) all live in
 * coherence/grant.c, shared by HOME and OWNER. */

/* Every cell that publishes at a release: VAL and INV under the HOME read
 * source.  Under OWNER a release publishes nothing; the dispatcher refuses
 * the publish messages there. */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&             \
    defined(ARTS_READ_SOURCE_HOME)
void arts_send_db_publish(struct arts_db_s *db, uint64_t version, uint64_t cut,
                          uint64_t data_size, uint64_t rdzv_txid,
                          uint64_t rdzv_cookie, bool return_grant) {
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  struct arts_msg_publish_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.version = version;
  p.cut = cut;
  p.data_size = data_size;
  p.rdzv_txid = rdzv_txid;
  p.rdzv_cookie = rdzv_cookie;
  p.flags = return_grant ? ARTS_PUBLISH_FLAG_GRANT_RETURN : 0ULL;
  p.token = arts_db_token(db);
  /* Local hit: the home is this rank, whose one descriptor of the block is
   * the releaser's own, so the publish body runs on it. */
  if (home_rank == arts_global_rank_id) {
    /* A home-resident releaser's buffer is the canonical copy, so its flight
     * moves no bytes: the args carry the ordering round alone.  The round can
     * end inline, its PUBLISH_ACK landing this flight, whose count a
     * relaunching caller runs under: the body runs under a count of its
     * own. */
    struct arts_db_publish_args_s args = {
        .releaser = p.header.rank,
        .db_guid = db_guid,
        .version = version,
        .cut = cut,
        .data_size = data_size,
        .rdzv_txid = 0,
        .rdzv_cookie = 0,
        .returns_grant = return_grant ? 1u : 0u,
        .token = p.token,
    };
    arts_db_on_self(db, "MSG_DB_PUBLISH", arts_handler_db_publish, &args);
    return;
  }
  /* Remote: the packet is control-only in every phase — announce
   * (data_size>0, txid 0), commit (txid set), or a data-less ordering round
   * (data_size 0).  The dirty payload itself travels one-sided (the publish
   * flight PUTs it between announce and commit). */
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

#endif /* cells that publish at a release */

/* PUBLISH_CTS — home → releaser: the home's stable buffer, advertised in
 * place, as the landing for an announced dirty publish (a HOME payload publish
 * under VAL or INV).  Never a self-send (a same-rank publish is an ordering
 * round alone).  EXCL·PURGE in rank memory, the other build whose dispatcher
 * accepts the message, sends it for a landing-less release from
 * coherence/excl/purge.c, in its own landing's layout. */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_READ_SOURCE_HOME)
void arts_send_db_publish_cts(unsigned int releaser_rank, arts_guid_t db_guid,
                                const struct arts_rdzv_landing_s *landing,
                                uint64_t cut) {
  struct arts_msg_publish_cts_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_CTS);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.landing.addr = landing->addr;
  p.landing.key = landing->key;
  p.landing.txid = landing->txid;
  p.landing.cookie = landing->cookie;
  p.cut = cut;
  arts_transport_send_async((int)releaser_rank, (char *)&p, sizeof(p));
}
#endif /* a HOME payload publish */

/* PUBLISH_ACK answers a publish flight — the HOME read source's payload
 * publish — and, under PURGE, a grant return sent on its own.  Under OWNER a
 * release publishes nothing (ownership moves owner to owner, and INV's round
 * runs at the owner), so its cells never send or receive PUBLISH_ACK and
 * their dispatchers refuse the wire message. */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&             \
    defined(ARTS_READ_SOURCE_HOME)
void arts_send_db_publish_ack(unsigned int releaser_rank, struct arts_db_s *db,
                              uint64_t cut, uint64_t version, bool credit,
                              uint64_t token) {
  arts_guid_t db_guid = db->cache.db_guid;
  struct arts_msg_publish_ack_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_ACK);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.cut = cut;
  p.version = version;
  p.token = token;
  p.credit_addr = 0;
  p.credit_rkey = 0;
  p.credit_txid = 0;
  /* Mint the releaser's next in-place publish credit: the stable buffer's
   * wire advertisement plus a fresh pairing txid.  Receiver-minted by the
   * rendezvous contract (the pairing table is local to this rank).  No
   * expectation is registered at issue time — the commit packet registers the
   * pairing on arrival — so an unused credit is only a burned counter value.
   * A self-rank releaser never PUTs to itself: no credit.  A home with no
   * buffer yet simply teaches no credit, and the releaser's next flight
   * takes the announce leg — this path never has to materialize one. */
  uint64_t home_size =
      credit ? atomic_load_explicit(&db->cache.db_size, memory_order_relaxed)
             : 0u;
  if (home_size > 0 && releaser_rank != arts_global_rank_id &&
      arts_global_rank_count > 1) {
    arts_shared_ptr_t mh = arts_db_buf_acquire(&db->cache);
    struct arts_db_buffer_s *master =
        (struct arts_db_buffer_s *)arts_shared_get(mh);
    uint64_t addr = 0, rkey = 0;
    if (master != NULL &&
        arts_net_rdzv_local(master->data, home_size, &addr, &rkey)) {
      p.credit_addr = addr;
      p.credit_rkey = rkey;
      p.credit_txid = arts_net_rdzv_txid_next();
    }
    arts_db_buf_release(&mh);
  }
  if (releaser_rank == arts_global_rank_id) {
    /* Self-send: the answer, as on the wire (the token names the releaser's
     * descriptor, which is this rank's one descriptor of the block). */
    struct arts_db_publish_ack_args_s args = {.db_guid = db_guid,
                                              .token = token,
                                              .cut = cut,
                                              .version = version,
                                              .credit_addr = p.credit_addr,
                                              .credit_rkey = p.credit_rkey,
                                              .credit_txid = p.credit_txid};
    arts_handler_db_publish_ack(&args);
    return;
  }
  arts_transport_send_async((int)releaser_rank, (char *)&p, sizeof(p));
}
#endif /* arms whose release is acknowledged by the home */

/* The versioned-snapshot read path: VAL only.  INV's readers hold
 * durable copies and fetch with INV_REQUEST instead. */
#if defined(ARTS_VALIDITY_VAL)
/* One request on the wire per combining window. */
void arts_send_db_snapshot_request(struct arts_db_cache_s *cache) {
  INCREMENT_NUM_SNAPSHOT_REQUEST_BY(1);
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  /* Advertise a fresh snapshot landing sized by the exact size when known,
   * else by the GUID's szhint bound; a zero-size block advertises none. */
  struct arts_rdzv_landing_s rdzv = ARTS_RDZV_NO_LANDING;
  uint64_t fetch_size = arts_db_first_fetch_size(cache);
  if (fetch_size > 0) {
    arts_db_buf_held(arts_db_buf_landing_alloc(fetch_size, &rdzv), db_guid);
  }
  struct arts_msg_snapshot_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_SNAPSHOT_REQUEST);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.rdzv.addr = rdzv.addr;
  p.rdzv.key = rdzv.key;
  p.rdzv.txid = rdzv.txid;
  p.rdzv.cookie = rdzv.cookie;
  p.token = arts_db_token(arts_db_of_cache(cache));
  if (home_rank == arts_global_rank_id) {
    /* Self-send: the requester's cache is the home's descriptor, on which the
     * request body runs, or which GONE answers once it is no longer live.
     * Either can answer the request inline, dropping the read request's
     * count, which the answer that opened this request for the next cohort
     * runs under, so this send is its caller's last access; the body runs on
     * under a count of its own. */
    struct arts_db_snapshot_request_args_s args = {
        .requester = p.header.rank,
        .db_guid = db_guid,
        .rdzv = rdzv,
        .token = p.token,
    };
    arts_db_read_on_self(arts_db_of_cache(cache), "MSG_DB_SNAPSHOT_REQUEST",
                         arts_handler_db_snapshot_request, &args, p.token,
                         rdzv.cookie);
    return;
  }
  if (!arts_net_send_held_read((int)home_rank, (char *)&p, sizeof(p))) {
    arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  }
}

void arts_send_db_snapshot_response(unsigned int requester_rank, uint64_t token,
                                    arts_guid_t db_guid, uint64_t version,
                                    uint32_t kind, uint64_t db_size,
                                    const struct arts_rdzv_landing_s *landing,
                                    arts_shared_ptr_t src_h) {
  struct arts_db_buffer_s *src =
      (struct arts_db_buffer_s *)arts_shared_get(src_h);
  struct arts_msg_snapshot_response_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_SNAPSHOT_RESPONSE);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.version = version;
  p.data_present = kind;
  p.pad = 0u;
  p.db_size = db_size;
  p.rdzv_txid = 0;
  p.rdzv_cookie = (landing != NULL) ? landing->cookie : 0;
  p.token = token;
  if (requester_rank == arts_global_rank_id) {
    /* Self-serve (under OWNER a REDIRECT round-trip can land back on the
     * requester rank): the version served is this rank's own copy's, so no
     * bytes move; the answer returns our own unused landing (cookie), or
     * adopts it as storage when the reply says nothing is held, on the
     * descriptor the token names, whose retire, if any, the window's CAS
     * decides. */
    struct arts_db_snapshot_response_args_s args = {
        .db_guid = db_guid,
        .token = token,
        .data_present = kind,
        .version = version,
        .db_size = db_size,
        .rdzv_txid = 0,
        .rdzv_cookie = (landing != NULL) ? landing->cookie : 0,
    };
    uint8_t census = arts_db_census_serving(false);
    arts_handler_db_snapshot_response(&args);
    arts_db_census_served(census);
    if (src != NULL) {
      arts_db_buf_release(&src_h);
    }
    return;
  }
  /* A kind-0 reply is a ledger hit or a holder with nothing to serve: its
   * sites count what each is. */
  if (kind == 1) {
    /* One-sided serve: PUT straight from the live buffer into the
     * requester's landing — zero copy at the source.  The strong buffer ref
     * transfers to the PUT's local completion, keeping the bytes valid until
     * the fabric no longer reads them. */
    if (src == NULL || landing == NULL || landing->txid == 0) {
      ARTS_ERROR("coherence: data-bearing snapshot response without a source "
                 "buffer or landing (txid=%llx)",
                 (unsigned long long)(landing != NULL ? landing->txid : 0));
    }
    p.rdzv_txid = landing->txid;
    arts_net_put_payload((int)requester_rank, landing->addr, landing->key,
                         landing->txid, src->data, db_size,
                         arts_db_buf_ref_release_cb, (void *)src_h);
  } else if (src != NULL) {
    arts_db_buf_release(&src_h);
  }
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
}
#endif /* the versioned-snapshot read path */

void arts_send_db_destroy(arts_guid_t db_guid, arts_shared_ptr_t held) {
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  if (home_rank == arts_global_rank_id) {
    /* The home is this rank.  The destroy body runs on the descriptor `held`
     * names, with no count of its own: `held` is the caller's own reference,
     * which the body never drops; one no longer live was retired by an
     * earlier destroy, and this second destroy ends the run.  With no handle
     * (the destroyer held nothing) it runs on the descriptor the name
     * resolves to, and a miss parks the destroy on the name's route slot
     * (arts_db_resolve): the block not yet installed, whose create's arrival
     * runs it, or destroyed already, a program error the runtime does not
     * tell from the first. */
    struct arts_db_destroy_args_s args = {
        .requester = arts_global_rank_id,
        .db_guid = db_guid,
    };
    if (held != NULL) {
      struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(held);
      arts_db_self_live(db, "arts_db_destroy");
      arts_handler_db_destroy(db, &args);
      return;
    }
    arts_shared_ptr_t h = arts_db_resolve(db_guid, "arts_db_destroy",
                                          OOO_DB_DESTROY, &args, sizeof(args));
    if (h != NULL) {
      arts_handler_db_destroy(arts_shared_get(h), &args);
      arts_shared_release(&h);
    }
    return;
  }
  struct arts_msg_destroy_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_DESTROY);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

void arts_send_db_cache_destroy(unsigned int sharer_rank, arts_guid_t db_guid,
                                uint64_t home_token) {
  /* Every roster fan-out skips the home's own rank: the home retires its
   * descriptor itself. */
  assert(sharer_rank != arts_global_rank_id);
  struct arts_msg_cache_destroy_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CACHE_DESTROY);
  p.db_guid = db_guid;
  p.home_token = home_token;
  arts_transport_send_async((int)sharer_rank, (char *)&p, sizeof(p));
}

void arts_send_db_cache_destroy_ack(unsigned int home_rank, arts_guid_t db_guid,
                                    uint64_t home_token, uint32_t cancelled) {
  assert(home_rank != arts_global_rank_id);
  struct arts_msg_cache_destroy_ack_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_CACHE_DESTROY_ACK);
  p.db_guid = db_guid;
  p.home_token = home_token;
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
  p.cancelled = cancelled;
  p.pad = 0u;
#else
  assert(cancelled == 0u && "only EXCL·RETAIN's notice cancels a grant");
  (void)cancelled;
#endif
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
void arts_send_db_notice_owed(struct arts_db_s *db, uint64_t home_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
#ifdef ARTS_READ_SOURCE_OWNER
  if (home_rank == arts_global_rank_id) {
    /* The home rank's own request: the unit its destroy frame charged. */
    assert(home_token == arts_db_token(db) &&
           "the home rank's owed unit is its own round's");
    arts_db_destroy_finish(db);
    return;
  }
#endif
  arts_send_db_cache_destroy_ack(home_rank, db_guid, home_token, 0u);
}

void arts_send_db_gone(unsigned int requester_rank, arts_guid_t db_guid,
                       uint64_t token, uint64_t cookie) {
  INCREMENT_NUM_DB_GONE_BY(1);
  struct arts_msg_gone_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GONE);
  p.db_guid = db_guid;
  p.token = token;
#ifdef ARTS_VALIDITY_EXCL
  assert(cookie == 0u && "an EXCL request's landing is its stable buffer");
  (void)cookie;
#else
  p.cookie = cookie;
#endif
  if (requester_rank == arts_global_rank_id) {
    /* Self-send of an answer: it acts on the descriptor its token names
     * under the read request's count, which it drops as its last access.  Its
     * caller holds no such count (the dispatcher's miss, or VAL·OWNER's
     * redirect body, EXCL·PURGE's request body at the torn-down word or
     * EXCL·RETAIN's at the marked word, or a frame that answers a read held
     * at the marked word, under a count of its own), or is a self-sent read
     * request's sender, whose caller may run under the very count this drops
     * and makes the send its last access (arts_db_read_on_self). */
    arts_handler_db_gone(&p);
    return;
  }
  arts_transport_send_async((int)requester_rank, (char *)&p, sizeof(p));
}
#endif /* the read axis's answers on VAL, INV and EXCL */

/* The OWNER-only senders (CONFIRM_ACK, SNAPSHOT_REDIRECT) live in
 * coherence/grant_owner.c and coherence/val/owner.c alongside their handlers;
 * the VAL GRANT_RESPONSE senders live in coherence/grant.c (shared by HOME and
 * OWNER). */
