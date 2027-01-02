/* SPDX-License-Identifier: Apache-2.0
 *
 * On VAL and INV a read request, or a hop of one, that the dispatcher finds
 * no block for is answered GONE to the request's requester, echoing the
 * request's token and the cookie of the landing it advertised (0 when it
 * advertised none), and runs no body; one that finds its block runs its body
 * on the request as it came and sends no GONE.  GONE itself reaches its
 * handler as it came.  On INV an INVALIDATE runs its handler on the block it
 * names with the packet's sender, the rank every ack of the INVALIDATE goes
 * to, and the round's token; it resolves its block as a message that is no
 * read request does, by the resolve that ends the run on a miss, under its
 * own name, and is never answered GONE.
 *
 * Each read request and hop the cell dispatches is driven through the
 * dispatcher's one entry point with a whole packet whose token and cookie
 * differ from each other and from every other field: SNAPSHOT_REQUEST (VAL),
 * the owner's SNAPSHOT_REDIRECT, which the home sent on (VAL·OWNER),
 * INV_REQUEST (INV) and, under INV·OWNER, a holder's bounce of one, whose
 * requester is the subject it names and not its sender, and the holder's
 * INV_REDIRECT.  For each: a miss and a hit, and a miss of a request that
 * advertised no landing, a bounce's included: a holder that shipped the write
 * grant returns every redirect it then meets, a zero-size block's too, whose
 * request advertised none, and the bounce forwards what the redirect carried.
 *
 * Under INV·OWNER the home tells a bounce from a first request and compares
 * the holder and the holder number it carries, so the bodies receive those
 * as the packets carry them: a first request reaches its body as no bounce; a
 * bounce as one, with its sender as the holder that returned it and with the
 * number its flags echo above the bounce flag, all fifteen bits of it; a
 * redirect with the number its packet names.
 *
 * PURE test: the dispatcher compiled in; the route table's lookup, the
 * block's resolve, the GONE sender and every handler stubbed.  No arts_rt, no
 * ports, no threads.
 */
#include "transport/dispatcher.c"

#include "move_stubs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
#if ARTS_DB_CENSUS
ARTS_THREAD_LOCAL uint8_t arts_db_census_serve;
#endif

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL dispatcher_read_gone: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  printf("FAIL dispatcher_read_gone: %s: the run ended (%d)\n", g_scenario,
         rc);
  fflush(stdout);
  _exit(1);
}

/* ---- the route table: the block is found or not; a found one is a handle
 * whose object the bodies receive ---- */

static bool g_found;
static int g_object;
static int g_lookups, g_releases;
#define HANDLE ((arts_shared_ptr_t)(uintptr_t)0x5100u)

arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t guid) {
  (void)guid;
  g_lookups++;
  return g_found ? HANDLE : NULL;
}
/* Every block is homed on another rank: a miss is no early arrival. */
unsigned int arts_guid_get_rank(arts_guid_t guid) {
  (void)guid;
  return 1u;
}
void *arts_shared_get(arts_shared_ptr_t p) {
  if (p != HANDLE) {
    fail("a body was given another handle than the lookup's");
  }
  return &g_object;
}
void arts_shared_release(arts_shared_ptr_t *p) {
  if (*p != HANDLE) {
    fail("a handle was released that the lookup did not give");
  }
  *p = NULL;
  g_releases++;
}

/* ---- GONE: what the dispatcher sends, and what its own case hands on ---- */

static struct {
  unsigned int requester;
  arts_guid_t db_guid;
  uint64_t token;
  uint64_t cookie;
} g_gone;
static int g_gones;
void arts_send_db_gone(unsigned int requester_rank, arts_guid_t db_guid,
                       uint64_t token, uint64_t cookie) {
  g_gone.requester = requester_rank;
  g_gone.db_guid = db_guid;
  g_gone.token = token;
  g_gone.cookie = cookie;
  g_gones++;
}
static const struct arts_msg_gone_packet_s *g_gone_in;
static int g_gone_ins;
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p) {
  g_gone_in = p;
  g_gone_ins++;
}

/* ---- the bodies of the read requests and hops: what each received ---- */

static int g_bodies;
static void *g_body_item;
static unsigned int g_body_requester;
static uint64_t g_body_token, g_body_cookie;
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* What the request's and the redirect's bodies received of the holder's
 * return: whether the request is a bounce, the rank that returned it and the
 * holder number. */
static bool g_body_bounce;
static unsigned int g_body_bouncer, g_body_number;
#endif
static void body_ran(void *item, unsigned int requester, uint64_t token,
                     uint64_t cookie) {
  g_bodies++;
  g_body_item = item;
  g_body_requester = requester;
  g_body_token = token;
  g_body_cookie = cookie;
}
#ifdef ARTS_VALIDITY_VAL
void arts_handler_db_snapshot_request(void *item_v, void *args_v) {
  const struct arts_db_snapshot_request_args_s *a =
      (const struct arts_db_snapshot_request_args_s *)args_v;
  body_ran(item_v, a->requester, a->token, a->rdzv.cookie);
}
#ifdef ARTS_READ_SOURCE_OWNER
void arts_handler_db_snapshot_redirect(void *item_v, void *args_v) {
  const struct arts_db_snapshot_redirect_args_s *a =
      (const struct arts_db_snapshot_redirect_args_s *)args_v;
  body_ran(item_v, a->requester_rank, a->token, a->rdzv.cookie);
}
#endif
#else
void arts_handler_db_inv_request(void *item_v, void *args_v) {
  const struct arts_db_inv_request_args_s *a =
      (const struct arts_db_inv_request_args_s *)args_v;
  body_ran(item_v, a->requester, a->token, a->rdzv.cookie);
#ifdef ARTS_READ_SOURCE_OWNER
  g_body_bounce = a->bounce;
  g_body_bouncer = a->bouncer;
  g_body_number = a->number;
#endif
}
#ifdef ARTS_READ_SOURCE_OWNER
void arts_handler_db_inv_redirect(void *item_v, void *args_v) {
  const struct arts_db_inv_redirect_args_s *a =
      (const struct arts_db_inv_redirect_args_s *)args_v;
  body_ran(item_v, a->requester, a->token, a->rdzv.cookie);
  g_body_number = a->number;
}
#endif

/* ---- the INVALIDATE: its block's resolve and its handler ---- */

static bool g_invalidating;
static int g_resolves, g_invalidates;
static arts_guid_t g_resolved;
static bool g_resolved_as_invalidate;
static void *g_inv_db;
static unsigned int g_inv_rank;
static uint64_t g_inv_token;
static uint64_t g_inv_version;
arts_shared_ptr_t arts_db_resolve(arts_guid_t guid, const char *what,
                                  ooo_kind_t kind, const void *args,
                                  uint32_t args_size) {
  (void)kind;
  (void)args;
  (void)args_size;
  if (!g_invalidating) {
    fail("a message other than an INVALIDATE resolved its block");
  }
  g_resolves++;
  g_resolved = guid;
  g_resolved_as_invalidate = strcmp(what, "MSG_DB_INV_INVALIDATE") == 0;
  return HANDLE;
}
void arts_handler_db_inv_invalidate(struct arts_db_s *db,
                                    unsigned int round_rank,
                                    uint64_t round_token, uint64_t version) {
  g_invalidates++;
  g_inv_version = version;
  g_inv_db = db;
  g_inv_rank = round_rank;
  g_inv_token = round_token;
}
#endif

/* ---- everything else the dispatcher can call: never reached here ---- */

#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL dispatcher_read_gone: %s: %s reached\n", g_scenario,          \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
#ifdef ARTS_VALIDITY_VAL
UNREACHED(arts_shared_ptr_t arts_db_resolve(arts_guid_t g, const char *what,
                                            ooo_kind_t k, const void *a,
                                            uint32_t s))
#endif
UNREACHED(void arts_edt_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e, uint32_t s))
UNREACHED(void arts_event_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e))
UNREACHED(void arts_ooo_dispatch_or_defer_guid(arts_guid_t g, ooo_kind_t k,
                                               const void *a, uint32_t s))
UNREACHED(void arts_steal_receive(const struct arts_msg_header_s *p))
UNREACHED(void arts_handler_db_create(
    const struct arts_msg_db_create_packet_s *p))
UNREACHED(void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p))
UNREACHED(void arts_handler_db_name_refill(
    const struct arts_msg_name_refill_packet_s *p))
UNREACHED(void arts_handler_db_name_batch(
    const struct arts_msg_name_batch_packet_s *p))
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t key))
UNREACHED(void arts_handler_db_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_cache_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_cache_destroy_ack(
    const struct arts_db_cache_destroy_args_s *a))
UNREACHED(void arts_handler_db_grant_request(void *i, void *a))
UNREACHED(void arts_handler_db_grant_response(void *p, size_t s))
#ifdef ARTS_DEBUG_INJECTION
UNREACHED(void *arts_malloc(size_t n))
UNREACHED(void arts_free(void *p))
#endif
#ifdef ARTS_RETENTION_PURGE
UNREACHED(void arts_handler_db_grant_return(void *i, void *a))
#else
UNREACHED(void arts_handler_db_grant_confirm(
    const struct arts_msg_grant_confirm_packet_s *p))
UNREACHED(void arts_handler_db_order_back(
    const struct arts_msg_order_back_packet_s *p))
UNREACHED(
    void arts_handler_db_turn_over(const struct arts_msg_turn_over_packet_s *p))
UNREACHED(void arts_handler_db_grant_invalidate(void *i, void *a))
#endif
#ifdef ARTS_READ_SOURCE_OWNER
UNREACHED(void arts_handler_db_grant_confirm_ack(
    struct arts_msg_grant_confirm_ack_packet_s *p))
#endif
#ifdef ARTS_READ_SOURCE_HOME
UNREACHED(void arts_handler_db_publish(void *i, void *a))
UNREACHED(void arts_handler_db_publish_ack(
    const struct arts_db_publish_ack_args_s *a))
UNREACHED(void arts_db_publish_cleared(struct arts_cut_s *c))
UNREACHED(bool arts_edt_queue_cts_unit(struct arts_cut_s *c))
#endif
#ifdef ARTS_VALIDITY_VAL
UNREACHED(void arts_handler_db_snapshot_response(
    struct arts_db_snapshot_response_args_s *a))
#else
UNREACHED(void arts_handler_db_inv_deliver(void *p, size_t s))
UNREACHED(void arts_handler_db_inv_invalidate_ack(
    const struct arts_msg_inv_invalidate_ack_packet_s *p))
#endif

/* ---- scenarios ---- */

#define HOME 0u
#define REQ 1u
#define OTHER 2u
#define GUID ((arts_guid_t)0x4507997673883584ull)
#define TOKEN ((uint64_t)0x7e57001100ull)
#define COOKIE ((uint64_t)0xc00c1e2200ull)
/* Holder numbers: the bounce's, every bit of the fifteen set, and the
 * redirect's, its top and bottom bits set. */
#define BOUNCE_NUMBER 0x7FFFu
#define REDIRECT_NUMBER 0x4001u

/* A landing as a requester advertises it; none when `landing` is false. */
static struct arts_msg_rdzv_landing_s advertised(bool landing) {
  struct arts_msg_rdzv_landing_s l;
  memset(&l, 0, sizeof(l));
  if (landing) {
    l.addr = 0xadd000u;
    l.key = 0x6b;
    l.txid = 0x7d;
    l.cookie = COOKIE;
  }
  return l;
}

static void begin(const char *name, bool found) {
  g_scenario = name;
  g_found = found;
  g_lookups = 0;
  g_releases = 0;
  g_gones = 0;
  g_bodies = 0;
  g_gone_ins = 0;
  memset(&g_gone, 0, sizeof(g_gone));
}

/* The dispatch of a read request or hop whose block is gone: exactly one
 * GONE, to `requester`, naming the block, echoing the token and the cookie
 * the request advertised, and no body. */
static void answered_gone(unsigned int requester, uint64_t cookie) {
  if (g_lookups != 1 || g_bodies != 0 || g_releases != 0) {
    fail("a missed read request ran a body or was not looked up once");
  }
  if (g_gones != 1) {
    fail("a missed read request was not answered GONE once");
  }
  if (g_gone.requester != requester) {
    fail("GONE went to another rank than the request's requester");
  }
  if (g_gone.db_guid != GUID || g_gone.token != TOKEN) {
    fail("GONE did not name the block and echo the request's token");
  }
  if (g_gone.cookie != cookie) {
    fail("GONE did not echo the cookie of the landing the request "
         "advertised");
  }
  printf("ok   %s\n", g_scenario);
}

/* The dispatch of one whose block is found: its body ran once on the
 * lookup's object with the request as it came, the handle released, no
 * GONE. */
static void body_served(unsigned int requester) {
  if (g_lookups != 1 || g_gones != 0) {
    fail("a found read request was answered GONE");
  }
  if (g_bodies != 1 || g_body_item != &g_object || g_releases != 1) {
    fail("a found read request did not run its body once on the block");
  }
  if (g_body_requester != requester || g_body_token != TOKEN ||
      g_body_cookie != COOKIE) {
    fail("the body did not receive the request as it came");
  }
  printf("ok   %s\n", g_scenario);
}

#ifdef ARTS_VALIDITY_VAL
static void snapshot_request(const char *name, bool found, bool landing) {
  begin(name, found);
  struct arts_msg_snapshot_request_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_SNAPSHOT_REQUEST);
  p.header.rank = REQ;
  p.db_guid = GUID;
  p.rdzv = advertised(landing);
  p.token = TOKEN;
  arts_transport_dispatch_packet(&p.header);
  if (found) {
    body_served(REQ);
  } else {
    answered_gone(REQ, landing ? COOKIE : 0u);
  }
}
#ifdef ARTS_READ_SOURCE_OWNER
/* The home's redirect to the owner names the reader, whose landing and token
 * it forwards; the sender is the home. */
static void snapshot_redirect(const char *name, bool found, bool landing) {
  begin(name, found);
  struct arts_msg_snapshot_redirect_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_SNAPSHOT_REDIRECT);
  p.header.rank = HOME;
  p.db_guid = GUID;
  p.requester_rank = OTHER;
  p.rdzv = advertised(landing);
  p.token = TOKEN;
  arts_transport_dispatch_packet(&p.header);
  if (found) {
    body_served(OTHER);
  } else {
    answered_gone(OTHER, landing ? COOKIE : 0u);
  }
}
#endif
#else
/* A read request from REQ, or (bounce) a holder's re-send of it from OTHER,
 * which names REQ as its subject and forwards REQ's landing and token. */
static void inv_request(const char *name, bool found, bool landing,
                        bool bounce) {
  begin(name, found);
  struct arts_msg_inv_request_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_REQUEST);
  p.header.rank = bounce ? OTHER : REQ;
  p.db_guid = GUID;
  p.mode = (uint16_t)DB_MODE_RO;
  p.flags = bounce ? (uint16_t)(ARTS_INV_REQ_BOUNCE |
                                (BOUNCE_NUMBER << ARTS_INV_REQ_NUMBER_SHIFT))
                   : 0u;
  p.requester = REQ;
  p.rdzv = advertised(landing);
  p.token = TOKEN;
  arts_transport_dispatch_packet(&p.header);
  if (found) {
#ifdef ARTS_READ_SOURCE_OWNER
    if (g_bodies == 1 && g_body_bounce != bounce) {
      fail(bounce ? "a holder's bounce reached its body as a first request"
                  : "a first request reached its body as a holder's bounce");
    }
    if (g_bodies == 1 && bounce &&
        (g_body_bouncer != OTHER || g_body_number != BOUNCE_NUMBER)) {
      fail("the body did not receive the bounce's sender as the holder that "
           "returned it, with the number its flags echo");
    }
#endif
    body_served(REQ);
  } else {
    answered_gone(REQ, landing ? COOKIE : 0u);
  }
}
/* An INVALIDATE from OTHER, neither the block's home nor this rank: the
 * dispatcher resolves the block, hands its handler the packet's sender and
 * the round's token, and releases the handle. */
static void inv_invalidate(void) {
  begin("an INVALIDATE runs its handler with its sender and its round's "
        "token",
        true);
  g_resolves = 0;
  g_invalidates = 0;
  g_invalidating = true;
  struct arts_msg_inv_invalidate_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_INVALIDATE);
  p.header.rank = OTHER;
  p.db_guid = GUID;
  p.round_token = TOKEN;
  p.version = 7u;
  arts_transport_dispatch_packet(&p.header);
  g_invalidating = false;
  if (g_inv_version != 7u) {
    fail("the INVALIDATE's version did not reach its handler");
  }
  if (g_resolves != 1 || g_resolved != GUID || g_invalidates != 1 ||
      g_inv_db != &g_object || g_releases != 1) {
    fail("the INVALIDATE did not run its handler once on the block it names");
  }
  if (!g_resolved_as_invalidate || g_lookups != 0) {
    fail("the INVALIDATE did not resolve its block under its own name, by "
         "the resolve whose miss ends the run");
  }
  if (g_inv_rank != OTHER || g_inv_token != TOKEN) {
    fail("the handler was not handed the INVALIDATE's sender and token");
  }
  if (g_gones != 0 || g_bodies != 0) {
    fail("the INVALIDATE was answered GONE or ran a read request's body");
  }
  printf("ok   %s\n", g_scenario);
}

#ifdef ARTS_READ_SOURCE_OWNER
/* The home's redirect to the holder names the reader, whose landing and token
 * it forwards; the sender is the home. */
static void inv_redirect(const char *name, bool found, bool landing) {
  begin(name, found);
  struct arts_msg_inv_redirect_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_INV_REDIRECT);
  p.header.rank = HOME;
  p.db_guid = GUID;
  p.requester = REQ;
  p.number = REDIRECT_NUMBER;
  p.rdzv = advertised(landing);
  p.token = TOKEN;
  arts_transport_dispatch_packet(&p.header);
  if (found) {
    if (g_bodies == 1 && g_body_number != REDIRECT_NUMBER) {
      fail("the body did not receive the holder number the redirect names");
    }
    body_served(REQ);
  } else {
    answered_gone(REQ, landing ? COOKIE : 0u);
  }
}
#endif
#endif

/* GONE on the wire reaches its handler as it came, with no lookup. */
static void gone_handed_on(void) {
  begin("GONE reaches its handler as it came", false);
  struct arts_msg_gone_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_GONE);
  p.header.rank = HOME;
  p.db_guid = GUID;
  p.token = TOKEN;
  p.cookie = COOKIE;
  arts_transport_dispatch_packet(&p.header);
  if (g_gone_ins != 1 || g_gone_in != &p || g_lookups != 0 || g_gones != 0) {
    fail("GONE was not handed to its handler once, as it came, unresolved");
  }
  if (p.db_guid != GUID || p.token != TOKEN || p.cookie != COOKIE) {
    fail("the dispatcher changed GONE before its handler");
  }
  printf("ok   %s\n", g_scenario);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
#ifdef ARTS_VALIDITY_VAL
  snapshot_request("a read request that finds no block is answered GONE",
                   false, true);
  snapshot_request("a read request with no landing that finds no block is "
                   "answered GONE with cookie 0",
                   false, false);
  snapshot_request("a read request that finds its block runs its body", true,
                   true);
#ifdef ARTS_READ_SOURCE_OWNER
  snapshot_redirect("a redirect that finds no block is answered GONE to its "
                    "reader",
                    false, true);
  snapshot_redirect("a redirect with no landing that finds no block is "
                    "answered GONE with cookie 0",
                    false, false);
  snapshot_redirect("a redirect that finds its block runs its body", true,
                    true);
#endif
#else
  inv_request("a read request that finds no block is answered GONE", false,
              true, false);
  inv_request("a read request with no landing that finds no block is "
              "answered GONE with cookie 0",
              false, false, false);
  inv_request("a read request that finds its block runs its body", true, true,
              false);
  inv_invalidate();
#ifdef ARTS_READ_SOURCE_OWNER
  inv_request("a holder's bounce that finds no block is answered GONE to its "
              "subject",
              false, true, true);
  inv_request("a holder's bounce with no landing that finds no block is "
              "answered GONE with cookie 0",
              false, false, true);
  inv_request("a holder's bounce that finds its block runs its body", true,
              true, true);
  inv_redirect("a redirect that finds no block is answered GONE to its reader",
               false, true);
  inv_redirect("a redirect with no landing that finds no block is answered "
               "GONE with cookie 0",
               false, false);
  inv_redirect("a redirect that finds its block runs its body", true, true);
#endif
#endif
  gone_handed_on();
  printf("PASS dispatcher_read_gone\n");
  return 0;
}
