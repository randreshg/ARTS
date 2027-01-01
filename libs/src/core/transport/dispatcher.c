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
#include "arts/transport/dispatcher.h"

#include <assert.h>
#ifdef ARTS_DEBUG_INJECTION
#include <pthread.h>
#include <string.h>
#endif
#include <unistd.h>

#include "arts.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h" /* arts_handler_db_grant_* bodies */
#include "arts/coherence/handlers.h"
#include "arts/coherence/move.h"
#include "arts/counter/counter.h" /* arts_handler_time_sync_* */
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_queue.h" /* a queued record's CTS unit */
#include "arts/edt_steal.h"
#include "arts/event.h"
#include "arts/gas/route_table.h" /* the notice's lookup (CACHE_DESTROY) */
#include "arts/memory/regpool.h" /* push-rendezvous landing alloc */
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h" /* arts_shared_get / arts_shared_release */
#include "arts/utils/stdatomic_compat.h"

/* What a read request or a hop of one names: its block, the rank whose
 * request it is, that request's token and the cookie of the landing it
 * advertised (0 on EXCL, whose landing is the requester's stable buffer).
 * False for any other packet. */
static bool db_read_subject(const struct arts_msg_header_s *packet,
                            arts_guid_t *db_guid, unsigned int *requester,
                            uint64_t *token, uint64_t *cookie) {
  switch (packet->message_type) {
#ifdef ARTS_VALIDITY_VAL
  case MSG_DB_SNAPSHOT_REQUEST: {
    const struct arts_msg_snapshot_request_packet_s *pack =
        (const struct arts_msg_snapshot_request_packet_s *)(packet);
    *db_guid = pack->db_guid;
    *requester = pack->header.rank;
    *token = pack->token;
    *cookie = pack->rdzv.cookie;
    return true;
  }
#ifdef ARTS_READ_SOURCE_OWNER
  case MSG_DB_SNAPSHOT_REDIRECT: {
    const struct arts_msg_snapshot_redirect_packet_s *pack =
        (const struct arts_msg_snapshot_redirect_packet_s *)(packet);
    *db_guid = pack->db_guid;
    *requester = pack->requester_rank;
    *token = pack->token;
    *cookie = pack->rdzv.cookie;
    return true;
  }
#endif
#endif
#ifdef ARTS_VALIDITY_INV
  case MSG_DB_INV_REQUEST: {
    const struct arts_msg_inv_request_packet_s *pack =
        (const struct arts_msg_inv_request_packet_s *)(packet);
    *db_guid = pack->db_guid;
#ifdef ARTS_READ_SOURCE_OWNER
    /* The subject, not the sender: a holder's bounce re-sends a read on its
     * reader's behalf. */
    *requester = pack->requester;
#else
    *requester = pack->header.rank;
#endif
    *token = pack->token;
    *cookie = pack->rdzv.cookie;
    return true;
  }
#ifdef ARTS_READ_SOURCE_OWNER
  case MSG_DB_INV_REDIRECT: {
    const struct arts_msg_inv_redirect_packet_s *pack =
        (const struct arts_msg_inv_redirect_packet_s *)(packet);
    *db_guid = pack->db_guid;
    *requester = pack->requester;
    *token = pack->token;
    *cookie = pack->rdzv.cookie;
    return true;
  }
#endif
#endif
#ifdef ARTS_VALIDITY_EXCL
  case MSG_DB_EXCL_REQUEST: {
    const struct arts_msg_excl_request_packet_s *pack =
        (const struct arts_msg_excl_request_packet_s *)(packet);
    if ((arts_db_access_mode_t)pack->mode == DB_MODE_RW) {
      return false;
    }
    *db_guid = pack->db_guid;
    *requester = pack->header.rank;
    *token = pack->token;
    *cookie = 0u;
    return true;
  }
#endif
  default:
    return false;
  }
}

void arts_db_read_gone(const struct arts_msg_header_s *packet) {
  arts_guid_t db_guid = NULL_GUID;
  unsigned int requester = 0;
  uint64_t token = 0, cookie = 0;
  if (!db_read_subject(packet, &db_guid, &requester, &token, &cookie)) {
    ARTS_ERROR("a data-block message of type %u from rank %u is no read "
               "request, and has no GONE",
               packet->message_type, packet->rank);
  }
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
  arts_send_db_gone(requester, db_guid, token, cookie);
#endif
}

void arts_handler_db_packet(void *item, void *args) {
  arts_db_packet_body((const struct arts_msg_header_s *)args,
                      (struct arts_db_s *)item);
}

void arts_handler_db_read(void *item, void *args) {
  arts_db_packet_body((const struct arts_msg_header_s *)args,
                      (struct arts_db_s *)item);
}

void arts_db_packet_body(const struct arts_msg_header_s *packet,
                         struct arts_db_s *db) {
  switch (packet->message_type) {
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
  case MSG_DB_GRANT_REQUEST: {
    const struct arts_msg_grant_request_packet_s *pack =
        (const struct arts_msg_grant_request_packet_s *)(packet);
    struct arts_db_grant_request_args_s args = {
        .requester = pack->header.rank,
        .db_guid = pack->db_guid,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
        .have_version = pack->have_version,
        .token = pack->token,
    };
    arts_handler_db_grant_request(db, &args);
    break;
  }
#endif
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_PURGE)
  case MSG_DB_GRANT_RETURN: {
    const struct arts_msg_grant_return_packet_s *pack =
        (const struct arts_msg_grant_return_packet_s *)(packet);
    struct arts_db_grant_return_args_s args = {
        .returner = pack->header.rank,
        .db_guid = pack->db_guid,
        .cut = pack->cut,
    };
    arts_handler_db_grant_return(db, &args);
    break;
  }
#endif
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_RETAIN)
  case MSG_DB_GRANT_INVALIDATE: {
    const struct arts_msg_grant_invalidate_packet_s *pack =
        (const struct arts_msg_grant_invalidate_packet_s *)(packet);
    struct arts_db_grant_invalidate_args_s args = {
        .db_guid = pack->db_guid,
        .new_owner_rank = pack->new_owner_rank,
        .new_owner_rdzv = {.addr = pack->new_owner_rdzv.addr,
                           .key = pack->new_owner_rdzv.key,
                           .txid = pack->new_owner_rdzv.txid,
                           .cookie = pack->new_owner_rdzv.cookie},
        .new_owner_have = pack->new_owner_have,
        .new_owner_token = pack->new_owner_token,
        .home_token = pack->home_token,
        .number = pack->number,
    };
    arts_handler_db_grant_invalidate(db, &args);
    break;
  }
#endif
#ifdef ARTS_VALIDITY_VAL
  case MSG_DB_SNAPSHOT_REQUEST: {
    const struct arts_msg_snapshot_request_packet_s *pack =
        (const struct arts_msg_snapshot_request_packet_s *)(packet);
    struct arts_db_snapshot_request_args_s args = {
        .requester = pack->header.rank,
        .db_guid = pack->db_guid,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
        .token = pack->token,
    };
    arts_handler_db_snapshot_request(db, &args);
    break;
  }
#endif
  case MSG_DB_DESTROY: {
    const struct arts_msg_destroy_packet_s *pack =
        (const struct arts_msg_destroy_packet_s *)(packet);
    struct arts_db_destroy_args_s args = {
        .requester = pack->header.rank,
        .db_guid = pack->db_guid,
    };
    arts_handler_db_destroy(db, &args);
    break;
  }
  case MSG_DB_MOVED: {
    arts_db_move_home(db, (const struct arts_msg_db_moved_packet_s *)(packet));
    break;
  }
#if defined(ARTS_VALIDITY_FLUSH)
  case MSG_DB_FETCH_REQUEST: {
    const struct arts_msg_fetch_request_packet_s *pack =
        (const struct arts_msg_fetch_request_packet_s *)(packet);
    struct arts_db_fetch_request_args_s args = {
        .requester = pack->header.rank,
        .db_guid = pack->db_guid,
        .edt_cookie = pack->edt_cookie,
        .slot = pack->slot,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
    };
    ARTS_DEP_WAITER_COPY(&args, pack);
    arts_handler_db_fetch_request(db, &args);
    break;
  }
  case MSG_DB_FLUSH_COMMIT: {
    const struct arts_msg_flush_commit_packet_s *pack =
        (const struct arts_msg_flush_commit_packet_s *)(packet);
    struct arts_db_flush_commit_args_s args = {.releaser = pack->header.rank,
                                               .db_guid = pack->db_guid,
                                               .txid = pack->txid,
                                               .cut = pack->cut};
    arts_handler_db_flush_commit(db, &args);
    break;
  }
  case MSG_DB_FLUSH_ANNOUNCE: {
    const struct arts_msg_flush_announce_packet_s *pack =
        (const struct arts_msg_flush_announce_packet_s *)(packet);
    struct arts_db_flush_announce_args_s args = {.releaser = pack->header.rank,
                                                 .db_guid = pack->db_guid,
                                                 .cut = pack->cut};
    arts_handler_db_flush_announce(db, &args);
    break;
  }
#endif /* ARTS_VALIDITY_FLUSH */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_READ_SOURCE_HOME)
  case MSG_DB_PUBLISH: {
    const struct arts_msg_publish_packet_s *pack =
        (const struct arts_msg_publish_packet_s *)(packet);
    /* Control-only in every phase (announce / commit / data-less) — the dirty
     * payload travels one-sided and pairs by rdzv_txid inside the handler. */
    struct arts_db_publish_args_s args = {
        .releaser = pack->header.rank,
        .db_guid = pack->db_guid,
        .version = pack->version,
        .cut = pack->cut,
        .data_size = pack->data_size,
        .rdzv_txid = pack->rdzv_txid,
        .rdzv_cookie = pack->rdzv_cookie,
        .returns_grant =
            (pack->flags & ARTS_PUBLISH_FLAG_GRANT_RETURN) ? 1u : 0u,
        .token = pack->token,
    };
    arts_handler_db_publish(db, &args);
    break;
  }
#endif
#if defined(ARTS_VALIDITY_VAL) && defined(ARTS_READ_SOURCE_OWNER)
  case MSG_DB_SNAPSHOT_REDIRECT: {
    const struct arts_msg_snapshot_redirect_packet_s *pack =
        (const struct arts_msg_snapshot_redirect_packet_s *)(packet);
    struct arts_db_snapshot_redirect_args_s args = {
        .db_guid = pack->db_guid,
        .requester_rank = pack->requester_rank,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
        .token = pack->token,
    };
    arts_handler_db_snapshot_redirect(db, &args);
    break;
  }
#endif
#ifdef ARTS_VALIDITY_EXCL
  case MSG_DB_EXCL_REQUEST: {
    const struct arts_msg_excl_request_packet_s *pack =
        (const struct arts_msg_excl_request_packet_s *)(packet);
    struct arts_db_excl_request_args_s args = {
        .requester = pack->header.rank,
        .db_guid = pack->db_guid,
        .mode = pack->mode,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid},
        .token = pack->token,
    };
    arts_handler_db_excl_request(db, &args);
    break;
  }
#ifdef ARTS_RETENTION_PURGE
  case MSG_DB_EXCL_RELEASE: {
    const struct arts_msg_excl_release_packet_s *pack =
        (const struct arts_msg_excl_release_packet_s *)(packet);
    /* Control-only: a dirty RW release PUT its bytes into the grant's home
     * landing and pairs by rdzv_txid inside the handler. */
    struct arts_db_excl_release_args_s args = {
        .releaser = pack->header.rank,
        .db_guid = pack->db_guid,
        .mode = pack->mode,
        .data_size = pack->data_size,
        .token = pack->token,
        .rdzv_txid = pack->rdzv_txid,
    };
    arts_handler_db_excl_release(db, &args);
    break;
  }
#endif /* ARTS_RETENTION_PURGE */
#endif /* ARTS_VALIDITY_EXCL */
#ifdef ARTS_VALIDITY_INV
  case MSG_DB_INV_REQUEST: {
    const struct arts_msg_inv_request_packet_s *pack =
        (const struct arts_msg_inv_request_packet_s *)(packet);
    struct arts_db_inv_request_args_s args = {
#ifdef ARTS_READ_SOURCE_OWNER
        /* The subject, not the sender: a holder that cannot serve re-sends a
         * read request on the reader's behalf. */
        .requester = pack->requester,
        .bounce = (pack->flags & ARTS_INV_REQ_BOUNCE) != 0u,
        /* A bounce's sender is the holder that returned it, and its flags
         * echo the number of the redirect that holder answered. */
        .bouncer = pack->header.rank,
        .number = ARTS_INV_REQ_NUMBER(pack->flags),
#else
        .requester = pack->header.rank,
#endif
        .db_guid = pack->db_guid,
        .mode = (arts_db_access_mode_t)pack->mode,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
        .token = pack->token,
    };
    arts_handler_db_inv_request(db, &args);
    break;
  }
  case MSG_DB_INV_INVALIDATE: {
    const struct arts_msg_inv_invalidate_packet_s *pack =
        (const struct arts_msg_inv_invalidate_packet_s *)(packet);
    arts_handler_db_inv_invalidate(db, pack->header.rank, pack->round_token);
    break;
  }
#ifdef ARTS_READ_SOURCE_OWNER
  case MSG_DB_INV_REDIRECT: {
    const struct arts_msg_inv_redirect_packet_s *pack =
        (const struct arts_msg_inv_redirect_packet_s *)(packet);
    struct arts_db_inv_redirect_args_s args = {
        .requester = pack->requester,
        .number = pack->number,
        .db_guid = pack->db_guid,
        .rdzv = {.addr = pack->rdzv.addr,
                 .key = pack->rdzv.key,
                 .txid = pack->rdzv.txid,
                 .cookie = pack->rdzv.cookie},
        .token = pack->token,
    };
    arts_handler_db_inv_redirect(db, &args);
    break;
  }
#endif /* ARTS_READ_SOURCE_OWNER */
#endif /* ARTS_VALIDITY_INV */
  default: {
    ARTS_ERROR("a data-block message of type %u from rank %u has no body on "
               "this build",
               packet->message_type, packet->rank);
    break;
  }
  }
}

/* The wire half of a data-block message that names its block: the block
 * resolved by name (arts_db_resolve: a miss ends the run naming `what`, or at
 * the block's home enters the out-of-order engine with the packet), then the
 * body on it, under the resolution's count. */
static void db_packet_resolved(const struct arts_msg_header_s *packet,
                               arts_guid_t db_guid, const char *what) {
  arts_shared_ptr_t h = arts_db_resolve(db_guid, what, OOO_DB_PACKET, packet,
                                        (uint32_t)packet->size);
  if (h != NULL) {
    arts_db_packet_body(packet, (struct arts_db_s *)arts_shared_get(h));
    arts_shared_release(&h);
  }
}

#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV) ||                \
    defined(ARTS_VALIDITY_EXCL)
/* The wire half of a read request or a hop of one: the block resolved by
 * name, then the body on it, under the resolution's count.  A miss runs no
 * body: at the block's home, where a hit is a live block (as in
 * arts_db_resolve), it enters the out-of-order engine with the packet, which
 * parks it until the block's install or, the block destroyed and in its
 * round, answers it GONE; on another rank it is answered GONE to the
 * requester, echoing its token and its landing's cookie (0 on EXCL), and the
 * requester judges it. */
static void db_packet_read(const struct arts_msg_header_s *packet) {
  arts_guid_t db_guid = NULL_GUID;
  unsigned int requester = 0;
  uint64_t token = 0, cookie = 0;
  bool read = db_read_subject(packet, &db_guid, &requester, &token, &cookie);
  assert(read && "a read request's entry decodes a read request");
  (void)read;
  arts_shared_ptr_t h = arts_route_table_lookup_db(db_guid);
  bool home = arts_guid_get_rank(db_guid) == arts_global_rank_id;
  if (home && h != NULL && !arts_route_table_live(h, db_guid)) {
    arts_shared_release(&h);
  }
  if (h == NULL) {
    if (home) {
      arts_ooo_dispatch_or_defer_guid(db_guid, OOO_DB_READ, packet,
                                      (uint32_t)packet->size);
    } else {
      arts_send_db_gone(requester, db_guid, token, cookie);
    }
    return;
  }
  arts_db_packet_body(packet, (struct arts_db_s *)arts_shared_get(h));
  arts_shared_release(&h);
}
#endif

static void dispatch_act(struct arts_msg_header_s *packet);

#ifdef ARTS_DEBUG_INJECTION
bool (*arts_dispatch_aside_hook)(const struct arts_msg_header_s *packet) = NULL;

/* The messages put aside, in the order they were. */
struct dispatch_aside_s {
  struct dispatch_aside_s *next;
  bool let_go;
  _Alignas(16) char packet[];
};
static pthread_mutex_t g_aside_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct dispatch_aside_s *g_aside; /* under the mutex, every field */
/* Whether a node may be let go: what a pass reads without the mutex. */
static _Atomic(unsigned int) g_aside_let_go;

bool arts_dispatch_put_aside(const struct arts_msg_header_s *packet) {
  if (arts_dispatch_aside_hook == NULL) {
    return false;
  }
  /* The hook under the mutex: who learns from it that a message was put aside
   * then finds it in the list. */
  pthread_mutex_lock(&g_aside_mutex);
  bool aside = arts_dispatch_aside_hook(packet);
  if (aside) {
    struct dispatch_aside_s *n = (struct dispatch_aside_s *)arts_malloc(
        sizeof(*n) + (size_t)packet->size);
    n->next = NULL;
    n->let_go = false;
    memcpy(n->packet, packet, (size_t)packet->size);
    struct dispatch_aside_s **at = &g_aside;
    while (*at != NULL) {
      at = &(*at)->next;
    }
    *at = n;
  }
  pthread_mutex_unlock(&g_aside_mutex);
  return aside;
}

void arts_dispatch_let_go(unsigned int n) {
  pthread_mutex_lock(&g_aside_mutex);
  struct dispatch_aside_s *a = g_aside;
  while (a != NULL && n-- != 0u) {
    a = a->next;
  }
  if (a == NULL || a->let_go) {
    ARTS_ERROR("no message put aside to let go");
  }
  a->let_go = true;
  pthread_mutex_unlock(&g_aside_mutex);
  atomic_fetch_add_explicit(&g_aside_let_go, 1u, memory_order_release);
}

bool arts_dispatch_run_let_go(void) {
  /* One pass takes one message; its node stays, emptied, so that a later
   * let-go counts it. */
  unsigned int due =
      atomic_load_explicit(&g_aside_let_go, memory_order_acquire);
  if (due == 0u || !atomic_compare_exchange_strong_explicit(
                       &g_aside_let_go, &due, due - 1u, memory_order_acq_rel,
                       memory_order_relaxed)) {
    return false;
  }
  pthread_mutex_lock(&g_aside_mutex);
  struct dispatch_aside_s *a = g_aside;
  while (!a->let_go || ((struct arts_msg_header_s *)a->packet)->size == 0u) {
    a = a->next;
  }
  size_t size = (size_t)((struct arts_msg_header_s *)a->packet)->size;
  void *packet = arts_malloc(size);
  memcpy(packet, a->packet, size);
  ((struct arts_msg_header_s *)a->packet)->size = 0u;
  pthread_mutex_unlock(&g_aside_mutex);
  dispatch_act((struct arts_msg_header_s *)packet);
  arts_free(packet);
  return true;
}
#endif

void arts_transport_dispatch_packet(struct arts_msg_header_s *packet) {
  if (!arts_dispatch_put_aside(packet)) {
    dispatch_act(packet);
  }
}

static void dispatch_act(struct arts_msg_header_s *packet) {
  switch (packet->message_type) {
  case MSG_SHUTDOWN:
    /* Recognized by the reap that takes it in, and never dispatched. */
    break;
  case MSG_EDT_SATISFY_SLOT: {
    struct arts_msg_edt_satisfy_slot_packet_s *pack =
        (struct arts_msg_edt_satisfy_slot_packet_s *)(packet);
    /* RX is at the EDT's home — route straight into the OoO engine, same as
     * arts_edt_satisfy_slot's home==self branch. */
    struct arts_ooo_args_edt_satisfy_s a = {.edt_guid = pack->edt,
                                            .data_guid = pack->db,
                                            .slot = pack->slot,
                                            .mode = pack->mode};
    arts_ooo_dispatch_or_defer_guid(pack->edt, OOO_EDT_SATISFY_SLOT, &a,
                                    sizeof(a));
    break;
  }
  case MSG_EVENT_SATISFY_SLOT: {
    struct arts_msg_event_satisfy_slot_packet_s *pack =
        (struct arts_msg_event_satisfy_slot_packet_s *)(packet);
    /* RX is at the event's home — route straight into the OoO engine, same as
     * arts_event_satisfy_slot's home==self branch. */
    struct arts_ooo_args_event_satisfy_s a = {
        .event_guid = pack->event, .data_guid = pack->db, .slot = pack->slot};
    arts_ooo_dispatch_or_defer_guid(pack->event, OOO_EVENT_SATISFY_SLOT, &a,
                                    sizeof(a));
    break;
  }
  case MSG_EVENT_ADD_DEPENDENCE: {
    ARTS_DEBUG("Dependence Received");
    struct arts_msg_add_dependence_packet_s *pack =
        (struct arts_msg_add_dependence_packet_s *)(packet);
    /* The source is an event homed here (a NULL or data-block source
     * satisfies at once and is never shipped), and the packet states what the
     * destination is — route straight into the OoO engine, same as
     * arts_event_add_dependence_on's home==self branch.  No kind is derived
     * from either GUID. */
    assert(pack->kind == ARTS_GUID_EDT || pack->kind == ARTS_GUID_EVENT);
    struct arts_ooo_args_event_add_dep_s a = {.source = pack->source,
                                              .destination = pack->destination,
                                              .slot = pack->slot,
                                              .mode = pack->mode,
                                              .kind = pack->kind};
    arts_ooo_dispatch_or_defer_guid(pack->source, OOO_EVENT_ADD_DEPENDENCE, &a,
                                    sizeof(a));
    break;
  }
  case MSG_EVENT_TRY_DEPENDENCE: {
    struct arts_msg_event_try_dependence_packet_s *pack =
        (struct arts_msg_event_try_dependence_packet_s *)(packet);
    struct arts_ooo_args_event_try_dep_s a = {.channel = pack->channel,
                                              .edt = pack->edt,
                                              .slot = pack->slot,
                                              .mode = pack->mode};
    arts_ooo_dispatch_or_defer_guid(pack->channel, OOO_EVENT_TRY_DEPENDENCE, &a,
                                    sizeof(a));
    break;
  }
  case MSG_EDT_CREATE: {
    ARTS_DEBUG("EDT Create Received");
    struct arts_msg_object_blob_packet_s *pack =
        (struct arts_msg_object_blob_packet_s *)(packet);
    if (pack->header.size < sizeof(*pack) + sizeof(struct arts_edt_s)) {
      ARTS_ERROR("EDT create blob of %lu bytes, below the minimum %lu bytes",
                 (unsigned long)pack->header.size,
                 (unsigned long)(sizeof(*pack) + sizeof(struct arts_edt_s)));
    }
    arts_edt_create_enter(pack, pack + 1,
                          (uint32_t)(pack->header.size - sizeof(*pack)));
    break;
  }
  case MSG_EVENT_CREATE: {
    ARTS_DEBUG("Event Create Received");
    struct arts_msg_object_blob_packet_s *pack =
        (struct arts_msg_object_blob_packet_s *)(packet);
    if (pack->header.size !=
        sizeof(*pack) + sizeof(struct arts_event_s)) {
      ARTS_ERROR("event create blob of %lu bytes, expected %lu",
                 (unsigned long)pack->header.size,
                 (unsigned long)(sizeof(*pack) + sizeof(struct arts_event_s)));
    }
    arts_event_create_enter(pack, pack + 1);
    break;
  }
  case MSG_TIME_SYNC_REQUEST: {
    ARTS_DEBUG("Time Sync Request Received");
    arts_handler_time_sync_request(packet);
    break;
  }
  case MSG_TIME_SYNC_RESPONSE: {
    ARTS_DEBUG("Time Sync Response Received");
    arts_handler_time_sync_response(packet);
    break;
  }
  case MSG_EDT_STEAL_ASK:
  case MSG_EDT_STEAL_GIVE:
  case MSG_EDT_STEAL_NONE:
  case MSG_EDT_STEAL_OFFER:
  case MSG_EDT_STEAL_TAKE: {
    arts_steal_receive(packet);
    break;
  }
  /* A moved EDT's written block, at its home, which may not have it yet: the
   * create of a holder that gave the block away can still be on its way. */
  case MSG_DB_MOVED: {
    ARTS_DEBUG("Coh MOVED Received");
    db_packet_resolved(
        packet, ((const struct arts_msg_db_moved_packet_s *)(packet))->db_guid,
        "MSG_DB_MOVED");
    break;
  }
  /* The answer, for the record its token names. */
  case MSG_DB_MOVED_ANSWER: {
    ARTS_DEBUG("Coh MOVED_ANSWER Received");
    arts_move_answer_arrived(
        (const struct arts_msg_db_moved_answer_packet_s *)(packet));
    break;
  }
  /* ===== coherence wire-message dispatch =============
   * No coherence message carries a block's payload on the wire: payloads
   * travel one-sided and pair with their packet by rdzv_txid inside the
   * handler.  Two have a trailer: NAME_BATCH, its names, and GRANT_RESPONSE,
   * on INV·OWNER the old owner's list of the ranks it served, on every other
   * cell that sends one a dedup map, which only VAL·OWNER fills.
   *
   * Each entry of a message that names a block reads from the packet only
   * what its resolve needs, resolves the block once and runs the message's
   * body (arts_db_packet_body, which decodes the packet) on the descriptor,
   * held across the call.  At the block's home a create homed on another
   * rank may arrive after messages that name its block, so a message that
   * finds no block there enters the out-of-order engine with its packet
   * (arts_db_resolve, db_packet_read), which runs it on the block the create's
   * arrival installs, or, the block destroyed and in its round, answers a read
   * GONE and parks anything else.  Every other rank installs its descriptor
   * before the request that makes the home name it, so there a block found
   * gone is a message the program sent for a block it had destroyed, and
   * arts_db_miss ends the run naming the block and the message.  Three keep
   * a miss of their own: CACHE_DESTROY answers it, EXCL·RETAIN's RECALL drops
   * it, and a read request, or on VAL, INV and EXCL·RETAIN a hop of one,
   * answers it GONE (db_packet_read; EXCL·RETAIN's read FORWARD in its own
   * entry), which the requester judges.  The answers resolve nothing.
   *
   * GRANT_REQUEST: shared by the arms with a migrating grant (VAL, INV)
   * under both read sources, but EXCL has no such concept.  Fatal in
   * EXCL builds to catch binary mode mismatch.
   * GRANT_INVALIDATE is handled in its own block below: a direct call under
   * both read sources of a RETAIN build, and refused by every other build.
   */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_VALIDITY_EXCL)
  case MSG_DB_GRANT_REQUEST: {
    ARTS_ERROR("EXCL build received exclusivity message type %d from rank "
               "%u — this protocol has no migrating grant; binary mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#else  /* VAL, INV: full handlers */
  case MSG_DB_GRANT_REQUEST: {
    ARTS_DEBUG("Coh GRANT_REQUEST Received");
    const struct arts_msg_grant_request_packet_s *pack =
        (const struct arts_msg_grant_request_packet_s *)(packet);
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_GRANT_REQUEST");
    break;
  }
#endif /* model dispatch for MSG_DB_GRANT_REQUEST */
  /* GRANT_RETURN — the voluntary hand-back of a migrating grant, which
   * exists only where VAL or INV run the PURGE retention.  Under RETAIN
   * the home revokes the grant, and EXCL has no migrating grant, so receiving
   * one is a mode mismatch. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&            \
    defined(ARTS_RETENTION_PURGE)
  case MSG_DB_GRANT_RETURN: {
    ARTS_DEBUG("Coh GRANT_RETURN Received");
    const struct arts_msg_grant_return_packet_s *pack =
        (const struct arts_msg_grant_return_packet_s *)(packet);
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_GRANT_RETURN");
    break;
  }
#else
  case MSG_DB_GRANT_RETURN: {
    ARTS_ERROR("this build received a voluntary grant return from rank %u — "
               "only a PURGE build of VAL or INV hands a migrating grant "
               "back; binary mode mismatch?",
               packet->rank);
    break;
  }
#endif /* grant-arm PURGE */
  /* GRANT_INVALIDATE — protocol-split.
   *   VAL, INV under RETAIN (HOME and OWNER): home publishes the invalidate
   *           target (rw_holder) after that rank's cache install (the CONFIRM
   *           owner-swap, post-install in both read sources), or, for the
   *           creator, at the create's arrival, which follows the creator's
   *           install; so the target's cache is installed when INVALIDATE
   *           arrives.  Call the pure handler body with the resolved
   *           cache.
   *   EXCL: no migrating grant; PURGE: the holder returns the grant itself.
   *           Both refuse the message below. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_VALIDITY_EXCL)
  case MSG_DB_GRANT_INVALIDATE: {
    ARTS_ERROR("EXCL build received INVALIDATE from rank %u — "
               "this protocol has no migrating grant; binary mode mismatch?",
               packet->rank);
    break;
  }
#elif defined(ARTS_RETENTION_PURGE)
  case MSG_DB_GRANT_INVALIDATE: {
    ARTS_ERROR("PURGE build received INVALIDATE from rank %u — "
               "under this retention the grant comes back at the "
               "holder's own idle edge and the home never asks for it; "
               "binary mode mismatch?",
               packet->rank);
    break;
  }
#else /* VAL and INV under RETAIN share the direct-call body */
  case MSG_DB_GRANT_INVALIDATE: {
    ARTS_DEBUG("Coh GRANT_INVALIDATE Received");
    const struct arts_msg_grant_invalidate_packet_s *pack =
        (const struct arts_msg_grant_invalidate_packet_s *)(packet);
    /* The resolution pins the db_s for the handler's duration (the embedded
     * cache is its FIRST member, offset 0) so a concurrent DESTROY on another
     * progress thread cannot free it mid-handler.  The home sends an
     * INVALIDATE only for a request that names the block, which follows the
     * holder's cache install (above), so the db_s is present for every
     * program within the destroy contract; a holder retired since was
     * destroyed while the requester's acquire was pending, and the miss ends
     * the run. */
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_GRANT_INVALIDATE");
    break;
  }
#endif /* model dispatch for MSG_DB_GRANT_INVALIDATE */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_VALIDITY_EXCL) || defined(ARTS_VALIDITY_INV)
  case MSG_DB_SNAPSHOT_REQUEST:
  case MSG_DB_SNAPSHOT_RESPONSE: {
    ARTS_ERROR("EXCL/INV build received snapshot message type %d from rank %u — "
               "this protocol has no RO snapshot round; binary mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#else  /* VAL: snapshot handlers */
  case MSG_DB_SNAPSHOT_REQUEST: {
    ARTS_DEBUG("Coh SNAPSHOT_REQUEST Received");
    db_packet_read(packet);
    break;
  }
  case MSG_DB_SNAPSHOT_RESPONSE: {
    ARTS_DEBUG("Coh SNAPSHOT_RESPONSE Received");
    struct arts_msg_snapshot_response_packet_s *pack =
        (struct arts_msg_snapshot_response_packet_s *)(packet);
    /* An answer: the snapshot payload travels one-sided and pairs by
     * rdzv_txid inside the handler, which acts on the descriptor the token
     * names; the window's closing CAS decides whether it was retired. */
    struct arts_db_snapshot_response_args_s args = {
        .db_guid = pack->db_guid,
        .token = pack->token,
        .data_present = pack->data_present,
        .version = pack->version,
        .db_size = pack->db_size,
        .rdzv_txid = pack->rdzv_txid,
        .rdzv_cookie = pack->rdzv_cookie,
    };
    /* A read answer on the wire comes from another rank. */
    uint8_t census = arts_db_census_serving(true);
    arts_handler_db_snapshot_response(&args);
    arts_db_census_served(census);
    break;
  }
#endif /* model dispatch for MSG_DB_SNAPSHOT_REQUEST and _RESPONSE */
  case MSG_DB_CREATE: {
    ARTS_DEBUG("Coh DB_CREATE Received");
    /* The create's arrival installs the block, through the reservation of
     * its name that messages which reached the home first parked on: there
     * is nothing to look up. */
    arts_handler_db_create((const struct arts_msg_db_create_packet_s *)packet);
    break;
  }
#if ARTS_DB_CREATE_ANSWERS
  case MSG_DB_CREATE_RETURN: {
    ARTS_DEBUG("Coh CREATE_RETURN Received");
    /* An answer, on the creator's descriptor its token names. */
    arts_handler_db_create_return(
        (const struct arts_msg_db_create_return_packet_s *)packet);
    break;
  }
#else
  case MSG_DB_CREATE_RETURN: {
    ARTS_ERROR("this build received a create's credit answer from rank %u — "
               "no create of this cell is answered; binary mode mismatch?",
               packet->rank);
    break;
  }
#endif
  case MSG_DB_NAME_REFILL: {
    ARTS_DEBUG("Coh NAME_REFILL Received");
    arts_handler_db_name_refill(
        (const struct arts_msg_name_refill_packet_s *)packet);
    break;
  }
  case MSG_DB_NAME_BATCH: {
    ARTS_DEBUG("Coh NAME_BATCH Received");
    /* An answer, to this rank's lease of the sender's names of its class. */
    arts_handler_db_name_batch(
        (const struct arts_msg_name_batch_packet_s *)packet);
    break;
  }
  case MSG_DB_DESTROY: {
    ARTS_DEBUG("Coh DESTROY_REQ Received");
    const struct arts_msg_destroy_packet_s *pack =
        (const struct arts_msg_destroy_packet_s *)(packet);
    /* At the home a destroy that finds no live block parks there
     * (db_packet_resolved): its block not yet installed, whose create's
     * arrival runs it, or a second destroy, which meets the next block of
     * the name. */
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_DESTROY");
    break;
  }
  case MSG_DB_CACHE_DESTROY: {
    ARTS_DEBUG("Coh CACHE_DESTROY Received");
    struct arts_msg_cache_destroy_packet_s *pack =
        (struct arts_msg_cache_destroy_packet_s *)(packet);
    /* One pinned lookup: a hit retires this rank's cache (parked acquirers
     * are freed with it, never resumed) and answers, on every arm but FLUSH
     * once this rank's read request for the block closes when one is out; a
     * miss answers all the same, since the home's round owes a unit for
     * every notice. */
    struct arts_db_cache_destroy_args_s args = {
        .db_guid = pack->db_guid,
        .home_token = pack->home_token,
        .sender = pack->header.rank,
    };
    arts_shared_ptr_t h = arts_route_table_lookup_db(pack->db_guid);
    arts_handler_db_cache_destroy(arts_shared_get(h), &args);
    arts_shared_release(&h);
    break;
  }
  case MSG_DB_CACHE_DESTROY_ACK: {
    ARTS_DEBUG("Coh CACHE_DESTROY_ACK Received");
    struct arts_msg_cache_destroy_ack_packet_s *pack =
        (struct arts_msg_cache_destroy_ack_packet_s *)(packet);
    /* An answer: no lookup; the home's descriptor is the token's, which the
     * unit this answer consumes keeps (the home stays in its route slot until
     * its round's end, which this answer can be; on EXCL·RETAIN it stays
     * live, marked, until its last count is answered, and there the answer
     * also reports the read grants the notice cancelled). */
    struct arts_db_cache_destroy_args_s args = {
        .db_guid = pack->db_guid,
        .home_token = pack->home_token,
        .sender = pack->header.rank,
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
        .cancelled = pack->cancelled,
#endif
    };
    arts_handler_db_cache_destroy_ack(&args);
    break;
  }
  /* GONE: the answer to a read request, or on VAL, INV and EXCL·RETAIN a hop
   * of one, that found no block (on EXCL also the marked or torn-down word).
   * FLUSH refuses it with its other rounds, below. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#else  /* VAL, INV, EXCL */
  case MSG_DB_GONE: {
    ARTS_DEBUG("Coh GONE Received");
    /* An answer, on the requester's descriptor the token names. */
    arts_handler_db_gone((const struct arts_msg_gone_packet_s *)packet);
    break;
  }
#endif /* model dispatch for MSG_DB_GONE */
  /* The FLUSH arm's own rounds: the fetch that serves an acquire, and the
   * write-back round that serves an RW release. */
#if defined(ARTS_VALIDITY_FLUSH)
  case MSG_DB_FETCH_REQUEST: {
    const struct arts_msg_fetch_request_packet_s *pack =
        (const struct arts_msg_fetch_request_packet_s *)(packet);
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_FETCH_REQUEST");
    break;
  }
  case MSG_DB_FETCH_RESPONSE: {
    struct arts_msg_fetch_response_packet_s *pack =
        (struct arts_msg_fetch_response_packet_s *)(packet);
    struct arts_db_fetch_response_args_s args = {
        .edt_cookie = pack->edt_cookie, .slot = pack->slot, .kind = pack->kind,
        .db_size = pack->db_size, .rdzv_txid = pack->rdzv_txid,
        .rdzv_cookie = pack->rdzv_cookie, .line_addr = pack->line_addr,
        .line_rkey = pack->line_rkey, .flush_txid = pack->flush_txid};
    ARTS_DEP_WAITER_COPY(&args, pack);
    /* An answer: it reaches the block through the parked EDT it names. */
    arts_handler_db_fetch_response(&args);
    break;
  }
  case MSG_DB_FLUSH_COMMIT: {
    const struct arts_msg_flush_commit_packet_s *pack =
        (const struct arts_msg_flush_commit_packet_s *)(packet);
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_FLUSH_COMMIT");
    break;
  }
  case MSG_DB_FLUSH_ACK: {
    struct arts_msg_flush_ack_packet_s *pack =
        (struct arts_msg_flush_ack_packet_s *)(packet);
    struct arts_db_flush_ack_args_s args = {.cut = pack->cut,
                                            .next_txid = pack->next_txid};
    arts_handler_db_flush_ack(&args);
    break;
  }
  case MSG_DB_FLUSH_ANNOUNCE: {
    const struct arts_msg_flush_announce_packet_s *pack =
        (const struct arts_msg_flush_announce_packet_s *)(packet);
    /* The leg of a write-back that found no credit.  Its sender holds the
     * block, and every destroy inside the contract waits for the write-back's
     * cut, so it finds the block installed, or, sent by the creator before
     * its create arrived, parks at the home until the create's install. */
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_FLUSH_ANNOUNCE");
    break;
  }
  case MSG_DB_FLUSH_CTS: {
    struct arts_msg_flush_cts_packet_s *pack =
        (struct arts_msg_flush_cts_packet_s *)(packet);
    struct arts_db_flush_cts_args_s args = {
        .cut = pack->cut, .line_addr = pack->line_addr,
        .line_rkey = pack->line_rkey, .txid = pack->txid};
    arts_handler_db_flush_cts(&args);
    break;
  }
#else
  case MSG_DB_FETCH_REQUEST:
  case MSG_DB_FETCH_RESPONSE:
  case MSG_DB_FLUSH_COMMIT:
  case MSG_DB_FLUSH_ACK:
  case MSG_DB_FLUSH_ANNOUNCE:
  case MSG_DB_FLUSH_CTS: {
    ARTS_ERROR("this build received a FLUSH-arm message (type %d) from rank %u "
               "— binary mode mismatch?", packet->message_type, packet->rank);
    break;
  }
#endif /* ARTS_VALIDITY_FLUSH */
  /* GRANT_RESPONSE: the single ownership-transfer wire message, one header
   * with the cell's trailer (protocol.h) after it; the payload travels
   * one-sided.  EXCL has no ownership transfer and fatals to catch a binary
   * mode mismatch. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_VALIDITY_EXCL)
  case MSG_DB_GRANT_RESPONSE: {
    ARTS_ERROR("EXCL build received ownership-transfer message type %d "
               "from rank %u — this protocol has no migrating grant; binary "
               "mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#else  /* VAL, INV: one header */
  case MSG_DB_GRANT_RESPONSE: {
    ARTS_DEBUG("Coh GRANT_RESPONSE Received");
    /* The trailer immediately follows the header and nothing follows it; the
     * buffer payload travels one-sided and pairs by rdzv_txid inside the
     * handler. */
    arts_handler_db_grant_response((void *)packet, (size_t)packet->size);
    break;
  }
#endif /* model dispatch for MSG_DB_GRANT_RESPONSE */
/* The CTS leg exists only when a publish or a release carries payload — i.e.
 * under HOME (and EXCL·PURGE·HOME in rank memory).  A release under OWNER
 * publishes nothing, and every release of the CXL store is control-only, so
 * none of them announces. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif (defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)) ||       \
    (defined(ARTS_VALIDITY_EXCL) && defined(ARTS_USE_CXL)) ||                  \
    (!defined(ARTS_VALIDITY_EXCL) && defined(ARTS_READ_SOURCE_OWNER))
  case MSG_DB_PUBLISH_CTS: {
    ARTS_ERROR("this build received PUBLISH_CTS from rank %u — none of its "
               "releases or publishes asks for a landing; binary mode "
               "mismatch?",
               packet->rank);
    break;
  }
#elif defined(ARTS_VALIDITY_EXCL)
  /* PUBLISH_CTS: the answer to EXCL·PURGE's landing-less RW release (a
   * creator-seeded hold that never received a grant), on the releaser's
   * descriptor its token names: the continuation that release registered
   * there runs here, the PUT and the commit, with no lookup. */
  case MSG_DB_PUBLISH_CTS: {
    ARTS_DEBUG("Coh PUBLISH_CTS Received");
    arts_handler_db_excl_cts(
        (const struct arts_msg_publish_cts_packet_s *)packet);
    break;
  }
#else
  /* PUBLISH_CTS: the announce leg of a HOME payload publish (VAL, INV). */
  case MSG_DB_PUBLISH_CTS: {
    ARTS_DEBUG("Coh PUBLISH_CTS Received");
    struct arts_msg_publish_cts_packet_s *pack =
        (struct arts_msg_publish_cts_packet_s *)(packet);
    /* An answer by pointer identity — the unit of the claimer's queued cut
     * record on its CTS counter (every cell whose publish carries payload
     * queues its records).  Cache-independent: write the landing fields,
     * THEN take the unit (its release half publishes them to the thread that
     * takes the counter to zero).  The unit that does, this one or the
     * frame's own drop, sends the PUT and the commit leg; the record stays
     * open across them, its gate's unit owed to the commit's ACK.  A unit
     * that leaves the counter above zero touches the record no more. */
    struct arts_cut_s *cut = (struct arts_cut_s *)(uintptr_t)pack->cut;
    if (cut != NULL) {
      cut->landing.addr = pack->landing.addr;
      cut->landing.key = pack->landing.key;
      cut->landing.txid = pack->landing.txid;
      cut->landing.cookie = pack->landing.cookie;
      if (arts_edt_queue_cts_unit(cut)) {
        arts_db_publish_cleared(cut);
      }
    }
    break;
  }
#endif /* arm dispatch for MSG_DB_PUBLISH_CTS */
/* Every cell that publishes at a release: the HOME read source's (payload
 * write-through; under INV also the request for the home's invalidation
 * round).  Under OWNER a release publishes nothing: VAL's ownership moves
 * owner to owner, and INV's owner runs its round itself. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm publishes nothing at a release. */
#elif defined(ARTS_VALIDITY_EXCL) || defined(ARTS_READ_SOURCE_OWNER)
  case MSG_DB_PUBLISH:
  case MSG_DB_PUBLISH_ACK: {
    ARTS_ERROR("this build received publish message type %d from rank %u — "
               "its releases publish nothing; binary mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#else  /* full handlers */
  case MSG_DB_PUBLISH: {
    ARTS_DEBUG("Coh PUBLISH Received");
    const struct arts_msg_publish_packet_s *pack =
        (const struct arts_msg_publish_packet_s *)(packet);
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_PUBLISH");
    break;
  }
  case MSG_DB_PUBLISH_ACK: {
    ARTS_DEBUG("Coh PUBLISH_ACK Received");
    struct arts_msg_publish_ack_packet_s *pack =
        (struct arts_msg_publish_ack_packet_s *)(packet);
    /* No lookup either way.  A nonzero cut is a cache-independent
     * pointer-identity unit (the cut record of a grant return sent on its
     * own), which must reach the returner's record whatever became of the
     * block.  cut == 0 is a flight's completion, an answer on the releaser
     * descriptor its token names. */
    struct arts_db_publish_ack_args_s args = {.db_guid = pack->db_guid,
                                              .token = pack->token,
                                              .cut = pack->cut,
                                              .version = pack->version,
                                              .credit_addr = pack->credit_addr,
                                              .credit_rkey = pack->credit_rkey,
                                              .credit_txid = pack->credit_txid};
    arts_handler_db_publish_ack(&args);
    break;
  }
#endif /* arm dispatch for MSG_DB_PUBLISH and _PUBLISH_ACK */
  case MSG_EVENT_DESTROY: {
    ARTS_DEBUG("Event Destroy Received");
    /* Decode the GUID and route into the OoO engine.  A DESTROY that races
     * ahead of the event's CREATE (before-create wire reorder) defers on the
     * slot and replays on the create handler's drain; otherwise the pure body
     * (arts_handler_event_destroy) runs inline on the live event. */
    struct arts_msg_guid_only_packet_s *pack =
        (struct arts_msg_guid_only_packet_s *)(packet);
    struct arts_ooo_args_event_destroy_s args = {.guid = pack->guid};
    arts_ooo_dispatch_or_defer_guid(pack->guid, OOO_EVENT_DESTROY, &args,
                                    sizeof(args));
    break;
  }
  case MSG_EDT_DESTROY: {
    ARTS_DEBUG("EDT Destroy Received");
    /* Decode the GUID and route into the OoO engine (symmetric with
     * MSG_EVENT_DESTROY).  Before-create reorder defers; otherwise the pure
     * body (arts_handler_edt_destroy) runs inline on the live EDT. */
    struct arts_msg_guid_only_packet_s *pack =
        (struct arts_msg_guid_only_packet_s *)(packet);
    struct arts_ooo_args_edt_destroy_s args = {.guid = pack->guid};
    arts_ooo_dispatch_or_defer_guid(pack->guid, OOO_EDT_DESTROY, &args,
                                    sizeof(args));
    break;
  }
  /* The versioned-snapshot redirect: VAL·OWNER's read path, where the home
   * holds no bytes and forwards the read to the owner.  INV has its own
   * reader plane (INV_REDIRECT) and EXCL its own FORWARD, so both are
   * excluded. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_READ_SOURCE_OWNER) && !defined(ARTS_VALIDITY_EXCL) &&       \
    !defined(ARTS_VALIDITY_INV)
  case MSG_DB_SNAPSHOT_REDIRECT: {
    ARTS_DEBUG("Coh SNAPSHOT_REDIRECT Received");
    /* Serves SNAPSHOT_RESPONSE from the resolved owner-side db_s.  The home
     * names only an installed owner, so a miss is a block torn down after the
     * home took the read in, answered GONE to the reader. */
    db_packet_read(packet);
    break;
  }
#else
  case MSG_DB_SNAPSHOT_REDIRECT: {
    ARTS_ERROR("this build received a snapshot redirect from rank %u — it has "
               "no versioned-snapshot read path; binary mode mismatch?",
               packet->rank);
    break;
  }
#endif /* VAL·OWNER snapshot redirect */

/* CONFIRM_ACK is the OWNER read source's confirm gate: a new owner may not run
 * until the home has published the directory flip.  Every grant-bearing arm
 * needs it under OWNER — the gate belongs to the read source, not the
 * validity. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_READ_SOURCE_OWNER) && !defined(ARTS_VALIDITY_EXCL)
  case MSG_DB_GRANT_CONFIRM_ACK: {
    ARTS_DEBUG("Coh GRANT_CONFIRM_ACK Received");
    struct arts_msg_grant_confirm_ack_packet_s *pack =
        (struct arts_msg_grant_confirm_ack_packet_s *)(packet);
    /* An answer, on the descriptor the token names. */
    arts_handler_db_grant_confirm_ack(pack);
    break;
  }
#else
  case MSG_DB_GRANT_CONFIRM_ACK: {
    ARTS_ERROR("this build received GRANT_CONFIRM_ACK from rank %u — it "
               "has no OWNER confirm gate; binary mode mismatch?",
               packet->rank);
    break;
  }
#endif /* OWNER confirm gate */
  /* GRANT_CONFIRM: both read sources of the revoking retention (new
   * owner C → home A flips rw_holder + advances the round).  OWNER additionally
   * replies with CONFIRM_ACK; HOME's home handler does not (the new owner
   * already drained at GRANT_RESPONSE).  EXCL has no ownership transfer and a
   * voluntarily returned grant names no holder, so both fatal. */
#if defined(ARTS_VALIDITY_FLUSH)
/* Refused in one place below: this arm has none of these rounds. */
#elif defined(ARTS_VALIDITY_EXCL)
  case MSG_DB_GRANT_CONFIRM: {
    ARTS_ERROR("EXCL build received GRANT_CONFIRM from rank %u — "
               "this protocol has no migrating grant; binary mode mismatch?",
               packet->rank);
    break;
  }
#elif defined(ARTS_RETENTION_PURGE)
  case MSG_DB_GRANT_CONFIRM: {
    ARTS_ERROR("PURGE build received GRANT_CONFIRM from rank %u — "
               "under this retention the hand-back is the only message "
               "a holder sends the home; binary mode mismatch?",
               packet->rank);
    break;
  }
#else /* VAL, INV under the revoking retention */
  case MSG_DB_GRANT_CONFIRM: {
    ARTS_DEBUG("Coh GRANT_CONFIRM Received");
    struct arts_msg_grant_confirm_packet_s *pack =
        (struct arts_msg_grant_confirm_packet_s *)(packet);
    /* An answer to the home's transfer, on the home descriptor the home token
     * names; on a retired one it only ends the baton's tenure.  The new owner
     * is pending_install_owner; its token rides for the CONFIRM_ACK. */
    arts_handler_db_grant_confirm(pack);
    break;
  }
#endif /* GRANT_CONFIRM model dispatch */
  /* ORDER_BACK and TURN_OVER: how an order ends at the home without a
   * transfer, where the home gives orders (VAL and INV under RETAIN).  Each
   * acts on the home descriptor its home token names. */
#if (defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)) &&              \
    defined(ARTS_RETENTION_RETAIN)
  case MSG_DB_ORDER_BACK: {
    ARTS_DEBUG("Coh ORDER_BACK Received");
    arts_handler_db_order_back(
        (const struct arts_msg_order_back_packet_s *)(packet));
    break;
  }
  case MSG_DB_TURN_OVER: {
    ARTS_DEBUG("Coh TURN_OVER Received");
    arts_handler_db_turn_over(
        (const struct arts_msg_turn_over_packet_s *)(packet));
    break;
  }
#else
  case MSG_DB_ORDER_BACK:
  case MSG_DB_TURN_OVER: {
    ARTS_ERROR("this build received a returned order's message (type %u) from "
               "rank %u — its homes give no order; binary mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#endif
  /* EXCL has its own REQUEST wire (both retentions) and retention-specific
   * grant/release messages.  In an EXCL build each shared grant, snapshot
   * and publish case above is a refusal (guarded there). */
#ifdef ARTS_VALIDITY_EXCL
  /* MSG_DB_EXCL_REQUEST is shared: both PURGE and RETAIN run it at the
   * home. */
  case MSG_DB_EXCL_REQUEST: {
    ARTS_DEBUG("Coh EXCL_REQUEST Received");
    const struct arts_msg_excl_request_packet_s *pack =
        (const struct arts_msg_excl_request_packet_s *)(packet);
    /* A request that finds no live block at the home parks there: a read
     * request is answered GONE, echoing its token, when it meets the block
     * retired in its window (db_packet_read), and a write request waits
     * (db_packet_resolved). */
    if ((arts_db_access_mode_t)pack->mode == DB_MODE_RW) {
      db_packet_resolved(packet, pack->db_guid, "MSG_DB_EXCL_REQUEST");
    } else {
      db_packet_read(packet);
    }
    break;
  }
#ifdef ARTS_RETENTION_PURGE
  /* PURGE-only: the grant and the release that returns it; nothing
   * acknowledges a release. */
  case MSG_DB_EXCL_GRANT: {
    ARTS_DEBUG("Coh EXCL_GRANT Received");
    /* An answer: it acts on the descriptor its token names, which the
     * request's count keeps. */
    arts_handler_db_excl_grant((void *)packet, (size_t)packet->size);
    break;
  }
  case MSG_DB_EXCL_RELEASE: {
    ARTS_DEBUG("Coh EXCL_RELEASE Received");
    const struct arts_msg_excl_release_packet_s *pack =
        (const struct arts_msg_excl_release_packet_s *)(packet);
    /* A release's sender holds the block, and a release cannot outlive its
     * DB: every release still owed is counted in the home's lock_state, and a
     * destroy only MARKS that word — the teardown that begins the round and
     * retires the home runs at the zero edge, after the last owed release has
     * landed and decremented.  So a release message that arrives after the
     * destroy (the program released first, but nothing orders the two
     * deliveries) still finds the marked home, and the release runs on the
     * resolved db_s; one the creator sent before its create arrived parks at
     * the home until the create's install. */
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_EXCL_RELEASE");
    break;
  }

#endif /* ARTS_RETENTION_PURGE */
#ifdef ARTS_RETENTION_RETAIN
  /* RETAIN-only: async migration/serve protocol, each handler called on the
   * packet.  FORWARD and RECALL resolve the block once where they arrive (a
   * FORWARD is a hop, whose miss answers a read GONE and ends the run on a
   * migration; a RECALL unsolicited, whose miss is dropped).  DELIVER,
   * CONFIRM, RORET and the FORWARD that serves this rank its own read request
   * are answers and act on the descriptor their token names: the requester's,
   * or for CONFIRM and RORET the home's.  A migration's unit in w keeps the
   * home installed however late its CONFIRM lands, and a read grant's unit in
   * r however late its RORET lands, the block's destroy included: the destroy
   * marks the word and keeps its counts, and the home's retire waits for them
   * all. */
  case MSG_DB_EXCL_FORWARD: {
    ARTS_DEBUG("Coh EXCL_FORWARD Received");
    arts_handler_db_excl_forward((void *)packet);
    break;
  }
  case MSG_DB_EXCL_DELIVER: {
    ARTS_DEBUG("Coh EXCL_DELIVER Received");
    arts_handler_db_excl_deliver((void *)packet, (size_t)packet->size);
    break;
  }
  case MSG_DB_EXCL_CONFIRM: {
    ARTS_DEBUG("Coh EXCL_CONFIRM Received");
    arts_handler_db_excl_confirm((void *)packet);
    break;
  }
  case MSG_DB_EXCL_RORET: {
    ARTS_DEBUG("Coh EXCL_RORET Received");
    arts_handler_db_excl_roret((void *)packet);
    break;
  }
  case MSG_DB_EXCL_RECALL: {
    ARTS_DEBUG("Coh EXCL_RECALL Received");
    arts_handler_db_excl_recall((void *)packet);
    break;
  }
#endif /* ARTS_RETENTION_RETAIN */
#endif /* ARTS_VALIDITY_EXCL */
#ifdef ARTS_VALIDITY_INV
  /* INV wire arm.  REQUEST (a holder's bounce included), INVALIDATE and
   * REDIRECT name the block and resolve it; DELIVER and INVALIDATE_ACK are
   * answers on the descriptor their token names. */
  case MSG_DB_INV_REQUEST: {
    ARTS_DEBUG("Coh INV_REQUEST Received");
    /* A read request, or a holder's bounce of one, that finds the block
     * torn down is answered GONE to its subject, like any read request. */
    db_packet_read(packet);
    break;
  }
  case MSG_DB_INV_DELIVER: {
    ARTS_DEBUG("Coh INV_DELIVER Received");
    /* An answer to the receiver's own request: the handler acts on the
     * descriptor the token names; the commit's CAS decides whether it was
     * retired. */
    arts_handler_db_inv_deliver((void *)packet, (size_t)packet->size);
    break;
  }
  case MSG_DB_INV_INVALIDATE: {
    ARTS_DEBUG("Coh INV_INVALIDATE Received");
    const struct arts_msg_inv_invalidate_packet_s *pack =
        (const struct arts_msg_inv_invalidate_packet_s *)(packet);
    /* The round runs for a release whose EDT's later operations wait in a
     * record of the EDT's queue for the round's end, and every rank the
     * round targets installed its descriptor before the read that put it on
     * the round's list, so inside the destroy contract the sharer's cache is
     * installed; a miss ends the run, but on the block's home, where it parks
     * (arts_db_resolve). */
    db_packet_resolved(packet, pack->db_guid, "MSG_DB_INV_INVALIDATE");
    break;
  }
  case MSG_DB_INV_INVALIDATE_ACK: {
    ARTS_DEBUG("Coh INV_INVALIDATE_ACK Received");
    struct arts_msg_inv_invalidate_ack_packet_s *pack =
        (struct arts_msg_inv_invalidate_ack_packet_s *)(packet);
    /* An answer to a round, on the descriptor of the rank that runs it,
     * which the round token names; on a retired one (the block destroyed
     * with a round open, outside the destroy contract) it only takes the
     * round's count step. */
    arts_handler_db_inv_invalidate_ack(pack);
    break;
  }
#ifdef ARTS_READ_SOURCE_OWNER
  /* The home holds no bytes, so a read request it cannot answer is forwarded
   * to the rank the directory names. */
  case MSG_DB_INV_REDIRECT: {
    ARTS_DEBUG("Coh INV_REDIRECT Received");
    /* The home names a holder after that holder's install (its CONFIRM), or
     * names the creator after it installed (the creator installs before its
     * create leaves), and a redirect follows a request that names the block,
     * which reaches no reader before the creator installed its descriptor, so
     * a miss is a cache destroyed since, answered GONE to the reader. */
    db_packet_read(packet);
    break;
  }
#else
  case MSG_DB_INV_REDIRECT: {
    ARTS_ERROR("HOME build received a redirect from rank %u — the "
               "home serves reads itself under this read source; binary mode "
               "mismatch",
               ((struct arts_msg_header_s *)packet)->rank);
    break;
  }
#endif /* ARTS_READ_SOURCE_OWNER */
#endif /* ARTS_VALIDITY_INV */
  /* Every coherence round this arm does not run.  The FLUSH arm fetches a
   * private copy at each remote acquire and writes it back at each remote RW
   * release: it has no grant to migrate, no snapshot to validate, no
   * invalidation round, no exclusion queue and no read request a miss
   * answers GONE, so any of those messages on the wire means the ranks were
   * not built alike. */
#ifdef ARTS_VALIDITY_FLUSH
  case MSG_DB_GRANT_REQUEST:
  case MSG_DB_GRANT_RESPONSE:
  case MSG_DB_GRANT_INVALIDATE:
  case MSG_DB_GRANT_CONFIRM:
  case MSG_DB_GRANT_CONFIRM_ACK:
  case MSG_DB_GRANT_RETURN:
  case MSG_DB_PUBLISH:
  case MSG_DB_PUBLISH_ACK:
  case MSG_DB_PUBLISH_CTS:
  case MSG_DB_SNAPSHOT_REQUEST:
  case MSG_DB_SNAPSHOT_RESPONSE:
  case MSG_DB_SNAPSHOT_REDIRECT:
  case MSG_DB_INV_REQUEST:
  case MSG_DB_INV_DELIVER:
  case MSG_DB_INV_INVALIDATE:
  case MSG_DB_INV_INVALIDATE_ACK:
  case MSG_DB_INV_REDIRECT:
  case MSG_DB_EXCL_REQUEST:
  case MSG_DB_EXCL_GRANT:
  case MSG_DB_EXCL_RELEASE:
  case MSG_DB_EXCL_FORWARD:
  case MSG_DB_EXCL_DELIVER:
  case MSG_DB_EXCL_CONFIRM:
  case MSG_DB_EXCL_RORET:
  case MSG_DB_EXCL_RECALL:
  case MSG_DB_GONE: {
    ARTS_ERROR("FLUSH build received an OCR-model coherence message (type %d) "
               "from rank %u — binary mode mismatch?",
               packet->message_type, packet->rank);
    break;
  }
#endif /* ARTS_VALIDITY_FLUSH */
  default: {
    ARTS_ERROR("received a message of unknown type %u (%lu bytes) from rank "
               "%u — binary mode mismatch or a corrupt packet?",
               packet->message_type, (unsigned long)packet->size, packet->rank);
    break;
  }
  }
}
