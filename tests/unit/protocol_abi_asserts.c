/* SPDX-License-Identifier: Apache-2.0
 *
 * Wire-protocol ABI frozen golden table.
 *
 * Property under test
 * -------------------
 * protocol.h is the cross-rank wire contract.  Two ranks built in DIFFERENT
 * coherence configs (VAL·HOME, VAL·OWNER, INV·HOME, INV·OWNER, EXCL·PURGE,
 * EXCL·RETAIN, FLUSH) MUST agree byte-for-byte on:
 *   (1) `enum arts_msg_type` — every ordinal contiguous 0..MSG_COUNT-1, and
 *       MSG_COUNT itself, IDENTICAL across every config (the enum members are
 *       unconditional even where their dispatcher case is #ifdef'd out, so the
 *       ordinals must not drift) — a skew = silent misroute.
 *   (2) `struct arts_msg_header_s` field offsets (message_type / size / rank)
 *       and total size — the receiver reads message_type+size from EVERY packet
 *       before it knows the type, so a header layout skew misparses everything.
 *   (3) each wire packet struct's exact sizeof — the sender ships
 * sizeof(struct) bytes then the trailing payload, and the receiver reads the
 * payload at offset sizeof(struct); a sizeof skew tears every payload.
 *
 * The golden values below are frozen per config.  The ordinals and the
 * header are identical across every config, and so is a packet's size, with
 * five exceptions.  Four are frozen per cell: the packets that carry an
 * answer token (VAL and INV), the packets that embed a landing and GONE,
 * which echoes one, whose cookie no EXCL build carries, the destroy notice's
 * answer, which carries the read
 * grants the notice cancelled under EXCL·RETAIN alone, and the create's
 * credit answer, which carries the creator's credit on the cells whose home
 * mints one.  One is frozen per build: the create, which carries the
 * block's CXL slot in a CXL build.  The protocol-gated structs differ in
 * presence: the
 * ARTS_VALIDITY_EXCL block, the ARTS_RETENTION_RETAIN subset nested inside
 * it, the ARTS_VALIDITY_INV block and the ARTS_VALIDITY_FLUSH block, each
 * frozen inside its own guard.  The FLUSH block's two fetch packets also
 * follow ARTS_DEBUG_WAKE_GUID, which every rank of one run shares as it
 * shares the cell.  This TU is meant to be COMPILED ONCE PER
 * -DARTS_VALIDITY_* config; the `_Static_assert`s catch any config that
 * drifts from the golden table at compile time.
 *
 * Runtime portion — the 8-byte payload-alignment INVARIANT
 * ---------------------------------------------------------------------------
 * protocol.h §4 documents a pad-field invariant: "Pad-fields exist to keep the
 * trailing payload on an 8-byte boundary ... the payload starts at sizeof() —
 * that offset must be 8-aligned."  The payload-carrying structs are
 * GRANT_RESPONSE, PUBLISH, SNAPSHOT_RESPONSE, the EDT_STEAL_OFFER, _TAKE and
 * _GIVE of a moving EDT with the right a GIVE carries, and — in EXCL builds —
 * EXCL_GRANT, EXCL_RELEASE, and (EXCL·RETAIN only) EXCL_DELIVER.
 * This TU checks that sizeof() of each is a multiple of 8
 * at runtime (the invariant spans a pad field whose width is itself derived
 * from other fields, so it is not expressible as a single `_Static_assert`).
 * All payload-carrying structs currently HOLD the invariant — the check exists
 * to catch a future regression (e.g. a field added to a payload struct without
 * a compensating pad), not to report a live defect.
 */

#include "arts/transport/net.h"
#include "arts/transport/protocol.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ===== (1) enum ordinals — frozen golden table, identical across every
 * config. Members are unconditional in protocol.h regardless of build. */
_Static_assert(MSG_SHUTDOWN == 0, "ordinal MSG_SHUTDOWN drifted");
_Static_assert(MSG_EDT_SATISFY_SLOT == 1,
               "ordinal MSG_EDT_SATISFY_SLOT drifted");
_Static_assert(MSG_EVENT_SATISFY_SLOT == 2,
               "ordinal MSG_EVENT_SATISFY_SLOT drifted");
_Static_assert(MSG_EVENT_ADD_DEPENDENCE == 3,
               "ordinal MSG_EVENT_ADD_DEPENDENCE drifted");
_Static_assert(MSG_EDT_CREATE == 4, "ordinal MSG_EDT_CREATE drifted");
_Static_assert(MSG_EVENT_CREATE == 5, "ordinal MSG_EVENT_CREATE drifted");
_Static_assert(MSG_TIME_SYNC_REQUEST == 6,
               "ordinal MSG_TIME_SYNC_REQUEST drifted");
_Static_assert(MSG_TIME_SYNC_RESPONSE == 7,
               "ordinal MSG_TIME_SYNC_RESPONSE drifted");
_Static_assert(MSG_DB_GRANT_REQUEST == 8,
               "ordinal MSG_DB_GRANT_REQUEST drifted");
_Static_assert(MSG_DB_GRANT_RESPONSE == 9,
               "ordinal MSG_DB_GRANT_RESPONSE drifted");
_Static_assert(MSG_DB_PUBLISH == 10, "ordinal MSG_DB_PUBLISH drifted");
_Static_assert(MSG_DB_PUBLISH_ACK == 11,
               "ordinal MSG_DB_PUBLISH_ACK drifted");
_Static_assert(MSG_DB_GRANT_INVALIDATE == 12,
               "ordinal MSG_DB_GRANT_INVALIDATE drifted");
_Static_assert(MSG_DB_SNAPSHOT_REQUEST == 13,
               "ordinal MSG_DB_SNAPSHOT_REQUEST drifted");
_Static_assert(MSG_DB_SNAPSHOT_RESPONSE == 14,
               "ordinal MSG_DB_SNAPSHOT_RESPONSE drifted");
_Static_assert(MSG_DB_CREATE == 15, "ordinal MSG_DB_CREATE drifted");
_Static_assert(MSG_DB_DESTROY == 16, "ordinal MSG_DB_DESTROY drifted");
_Static_assert(MSG_DB_CACHE_DESTROY == 17,
               "ordinal MSG_DB_CACHE_DESTROY drifted");
_Static_assert(MSG_EVENT_DESTROY == 18, "ordinal MSG_EVENT_DESTROY drifted");
_Static_assert(MSG_EDT_DESTROY == 19, "ordinal MSG_EDT_DESTROY drifted");
_Static_assert(MSG_DB_SNAPSHOT_REDIRECT == 20,
               "ordinal MSG_DB_SNAPSHOT_REDIRECT drifted");
_Static_assert(MSG_DB_GRANT_CONFIRM == 21,
               "ordinal MSG_DB_GRANT_CONFIRM drifted");
_Static_assert(MSG_DB_GRANT_CONFIRM_ACK == 22,
               "ordinal MSG_DB_GRANT_CONFIRM_ACK drifted");
_Static_assert(MSG_DB_EXCL_REQUEST == 23,
               "ordinal MSG_DB_EXCL_REQUEST drifted");
_Static_assert(MSG_DB_EXCL_GRANT == 24, "ordinal MSG_DB_EXCL_GRANT drifted");
_Static_assert(MSG_DB_EXCL_RELEASE == 25,
               "ordinal MSG_DB_EXCL_RELEASE drifted");
_Static_assert(MSG_DB_EXCL_FORWARD == 26,
               "ordinal MSG_DB_EXCL_FORWARD drifted");
_Static_assert(MSG_DB_EXCL_DELIVER == 27,
               "ordinal MSG_DB_EXCL_DELIVER drifted");
_Static_assert(MSG_DB_EXCL_CONFIRM == 28,
               "ordinal MSG_DB_EXCL_CONFIRM drifted");
_Static_assert(MSG_DB_EXCL_RORET == 29, "ordinal MSG_DB_EXCL_RORET drifted");
_Static_assert(MSG_DB_PUBLISH_CTS == 30,
               "ordinal MSG_DB_PUBLISH_CTS drifted");
_Static_assert(MSG_DB_INV_REQUEST == 31, "ordinal MSG_DB_INV_REQUEST drifted");
_Static_assert(MSG_DB_INV_DELIVER == 32, "ordinal MSG_DB_INV_DELIVER drifted");
_Static_assert(MSG_DB_INV_INVALIDATE == 33,
               "ordinal MSG_DB_INV_INVALIDATE drifted");
_Static_assert(MSG_DB_INV_INVALIDATE_ACK == 34,
               "ordinal MSG_DB_INV_INVALIDATE_ACK drifted");
_Static_assert(MSG_DB_INV_REDIRECT == 35,
               "ordinal MSG_DB_INV_REDIRECT drifted");
_Static_assert(MSG_DB_CREATE_RETURN == 36,
               "MSG_DB_CREATE_RETURN ordinal moved");
_Static_assert(MSG_DB_EXCL_RECALL == 37,
               "ordinal MSG_DB_EXCL_RECALL drifted");
_Static_assert(MSG_DB_GRANT_RETURN == 38,
               "ordinal MSG_DB_GRANT_RETURN drifted");
_Static_assert(MSG_DB_FETCH_REQUEST == 39,
               "ordinal MSG_DB_FETCH_REQUEST drifted");
_Static_assert(MSG_DB_FETCH_RESPONSE == 40,
               "ordinal MSG_DB_FETCH_RESPONSE drifted");
_Static_assert(MSG_DB_FLUSH_COMMIT == 41,
               "ordinal MSG_DB_FLUSH_COMMIT drifted");
_Static_assert(MSG_DB_FLUSH_ACK == 42, "ordinal MSG_DB_FLUSH_ACK drifted");
_Static_assert(MSG_DB_FLUSH_ANNOUNCE == 43,
               "ordinal MSG_DB_FLUSH_ANNOUNCE drifted");
_Static_assert(MSG_DB_FLUSH_CTS == 44, "ordinal MSG_DB_FLUSH_CTS drifted");
_Static_assert(MSG_DB_CACHE_DESTROY_ACK == 45,
               "ordinal MSG_DB_CACHE_DESTROY_ACK drifted");
_Static_assert(MSG_EVENT_TRY_DEPENDENCE == 46,
               "ordinal MSG_EVENT_TRY_DEPENDENCE drifted");
_Static_assert(MSG_DB_GONE == 47, "ordinal MSG_DB_GONE drifted");
_Static_assert(MSG_DB_NAME_REFILL == 48, "ordinal MSG_DB_NAME_REFILL drifted");
_Static_assert(MSG_DB_NAME_BATCH == 49, "ordinal MSG_DB_NAME_BATCH drifted");
_Static_assert(MSG_EDT_STEAL_ASK == 50, "ordinal MSG_EDT_STEAL_ASK drifted");
_Static_assert(MSG_EDT_STEAL_GIVE == 51, "ordinal MSG_EDT_STEAL_GIVE drifted");
_Static_assert(MSG_EDT_STEAL_NONE == 52, "ordinal MSG_EDT_STEAL_NONE drifted");
_Static_assert(MSG_DB_ORDER_BACK == 53, "ordinal MSG_DB_ORDER_BACK drifted");
_Static_assert(MSG_DB_TURN_OVER == 54, "ordinal MSG_DB_TURN_OVER drifted");
_Static_assert(MSG_EDT_STEAL_OFFER == 55,
               "ordinal MSG_EDT_STEAL_OFFER drifted");
_Static_assert(MSG_EDT_STEAL_TAKE == 56, "ordinal MSG_EDT_STEAL_TAKE drifted");
_Static_assert(MSG_DB_MOVED == 57, "ordinal MSG_DB_MOVED drifted");
_Static_assert(MSG_DB_MOVED_ANSWER == 58,
               "ordinal MSG_DB_MOVED_ANSWER drifted");
_Static_assert(MSG_COUNT == 59,
               "MSG_COUNT drifted (wire-compat: must be 59 in all configs)");

/* ===== (1b) the bootstrap address frame is wire too, and its header
 * transfer's size is computed from offsetof(addr) on BOTH sides of the
 * exchange.  ARTS_NET_ADDR_MAX is 256u in net.h; the sum is spelled out so
 * that a change to either number fails here and is read as a wire change,
 * which it is. ===== */
_Static_assert(offsetof(struct arts_net_addr_frame_s, rank) == 0u,
               "address frame: rank drifted");
_Static_assert(offsetof(struct arts_net_addr_frame_s, len) == 4u,
               "address frame: len drifted");
_Static_assert(offsetof(struct arts_net_addr_frame_s, run_id) == 8u,
               "address frame: run_id drifted");
_Static_assert(offsetof(struct arts_net_addr_frame_s, addr) == 16u,
               "address frame: the blob's offset drifted");
_Static_assert(sizeof(struct arts_net_addr_frame_s) == 16u + 256u,
               "address frame: total size drifted");

/* ===== (2) header layout — read before the message type is known. ===== */
_Static_assert(offsetof(struct arts_msg_header_s, message_type) == 0,
               "header.message_type offset drifted");
/* {message_type(4), size(8)@4, rank(4)@12}.  Packed → 16. */
_Static_assert(offsetof(struct arts_msg_header_s, size) == 4,
               "header.size offset drifted");
_Static_assert(offsetof(struct arts_msg_header_s, rank) == 12,
               "header.rank offset drifted");
_Static_assert(sizeof(struct arts_msg_header_s) == 16, "header size drifted");

/* ===== (3) per-packet sizeof — frozen golden table.  Each value verified
 * identical across every config, except the packets that carry an answer
 * token (VAL and INV only), which have one table per validity, and the
 * packets that embed a landing, which has no cookie in an EXCL build and is
 * 8 bytes shorter there. */
_Static_assert(sizeof(struct arts_msg_guid_only_packet_s) == 24,
               "guid_only sizeof drifted");
_Static_assert(sizeof(struct arts_msg_object_blob_packet_s) == 24,
               "object_blob sizeof drifted");
_Static_assert(sizeof(struct arts_msg_add_dependence_packet_s) == 44,
               "add_dependence sizeof drifted");
_Static_assert(offsetof(struct arts_msg_add_dependence_packet_s, kind) == 40,
               "add_dependence kind drifted");
_Static_assert(sizeof(struct arts_msg_event_try_dependence_packet_s) == 40,
               "event_try_dependence sizeof drifted");
_Static_assert(offsetof(struct arts_msg_event_try_dependence_packet_s,
                        channel) == 16,
               "event_try_dependence channel drifted");
_Static_assert(offsetof(struct arts_msg_event_try_dependence_packet_s, edt) ==
                   24,
               "event_try_dependence edt drifted");
_Static_assert(offsetof(struct arts_msg_event_try_dependence_packet_s, slot) ==
                   32,
               "event_try_dependence slot drifted");
_Static_assert(offsetof(struct arts_msg_event_try_dependence_packet_s, mode) ==
                   36,
               "event_try_dependence mode drifted");
_Static_assert(sizeof(struct arts_msg_edt_satisfy_slot_packet_s) == 40,
               "edt_satisfy_slot sizeof drifted");
_Static_assert(sizeof(struct arts_msg_event_satisfy_slot_packet_s) == 36,
               "event_satisfy_slot sizeof drifted");
_Static_assert(sizeof(struct arts_msg_time_sync_req_packet_s) == 24,
               "time_sync_req sizeof drifted");
_Static_assert(sizeof(struct arts_msg_time_sync_resp_packet_s) == 40,
               "time_sync_resp sizeof drifted");
_Static_assert(sizeof(struct arts_msg_edt_steal_ask_packet_s) == 40,
               "edt_steal_ask sizeof drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_ask_packet_s, want) == 16,
               "edt_steal_ask want drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_ask_packet_s, move_ns) == 24,
               "edt_steal_ask move_ns drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_ask_packet_s, alone) == 18,
               "edt_steal_ask alone drifted");
_Static_assert(sizeof(struct arts_msg_move_block_s) == 24,
               "move_block sizeof drifted");
_Static_assert(offsetof(struct arts_msg_move_block_s, edt) == 16,
               "move_block edt drifted");
_Static_assert(sizeof(struct arts_msg_move_landing_s) == 24,
               "move_landing sizeof drifted");
_Static_assert(offsetof(struct arts_msg_move_landing_s, txid) == 16,
               "move_landing txid drifted");
_Static_assert(sizeof(struct arts_msg_edt_steal_none_packet_s) == 24,
               "edt_steal_none sizeof drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_none_packet_s, short_of) ==
                   16,
               "edt_steal_none short_of drifted");
_Static_assert(sizeof(struct arts_msg_edt_steal_offer_packet_s) == 32,
               "edt_steal_offer sizeof drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_offer_packet_s, edts) == 24,
               "edt_steal_offer edts drifted");
_Static_assert(sizeof(struct arts_msg_edt_steal_take_packet_s) == 40,
               "edt_steal_take sizeof drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_take_packet_s, take) == 24,
               "edt_steal_take take drifted");
_Static_assert(sizeof(struct arts_msg_edt_steal_give_packet_s) == 32,
               "edt_steal_give sizeof drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_give_packet_s, take) == 16,
               "edt_steal_give take drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_give_packet_s, edts) == 24,
               "edt_steal_give edts drifted");
_Static_assert(offsetof(struct arts_msg_edt_steal_give_packet_s, blocks) == 28,
               "edt_steal_give blocks drifted");
_Static_assert(sizeof(struct arts_msg_move_right_s) == 136,
               "move_right sizeof drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, length) == 8,
               "move_right length drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, edt) == 48,
               "move_right edt drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, slot) == 52,
               "move_right slot drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, home) == 24,
               "move_right home drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, mode) == 56,
               "move_right mode drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, number) == 60,
               "move_right number drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, next_landing) == 96,
               "move_right next_landing drifted");
_Static_assert(offsetof(struct arts_msg_move_right_s, trailer_size) == 128,
               "move_right trailer_size drifted");
_Static_assert(sizeof(struct arts_msg_db_moved_packet_s) == 40,
               "db_moved sizeof drifted");
_Static_assert(offsetof(struct arts_msg_db_moved_packet_s, from) == 32,
               "db_moved from drifted");
_Static_assert(sizeof(struct arts_msg_db_moved_answer_packet_s) == 56,
               "db_moved_answer sizeof drifted");
_Static_assert(offsetof(struct arts_msg_db_moved_answer_packet_s, credit) == 32,
               "db_moved_answer credit drifted");
/* GRANT_RESPONSE's count of the trailer that follows it, in every cell. */
_Static_assert(offsetof(struct arts_msg_grant_response_packet_s,
                        trailer_count) == 32,
               "ownership_response trailer_count drifted");
_Static_assert(
    sizeof(((struct arts_msg_grant_response_packet_s *)0)->trailer_count) == 4,
    "ownership_response trailer_count width drifted");
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
/* The answer token follows the fields every cell has, and a home round's
 * home token follows it; GRANT_RESPONSE's trailer follows both: a map of
 * rank-version pairs on every cell but INV·RETAIN·OWNER, whose trailer is
 * rank words.  A request's
 * version follows its landing, 8-aligned, in every cell. */
_Static_assert(sizeof(struct arts_msg_grant_request_packet_s) == 72,
               "ownership_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_request_packet_s, have_version) ==
                   56,
               "ownership_request have_version drifted");
_Static_assert(offsetof(struct arts_msg_grant_request_packet_s, token) == 64,
               "ownership_request token drifted");
_Static_assert(sizeof(struct arts_msg_grant_response_packet_s) == 80,
               "ownership_response sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_response_packet_s, token) == 64,
               "ownership_response token drifted");
_Static_assert(offsetof(struct arts_msg_grant_response_packet_s,
                        home_token) == 72,
               "ownership_response home_token drifted");
_Static_assert(sizeof(struct arts_msg_publish_packet_s) == 80,
               "publish sizeof drifted");
_Static_assert(offsetof(struct arts_msg_publish_packet_s, token) == 72,
               "publish token drifted");
_Static_assert(sizeof(struct arts_msg_publish_ack_packet_s) == 72,
               "publish_ack sizeof drifted");
_Static_assert(offsetof(struct arts_msg_publish_ack_packet_s, token) == 64,
               "publish_ack token drifted");
_Static_assert(sizeof(struct arts_msg_grant_invalidate_packet_s) == 88,
               "ownership_invalidate sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_invalidate_packet_s,
                        new_owner_token) == 72,
               "ownership_invalidate new_owner_token drifted");
_Static_assert(offsetof(struct arts_msg_grant_invalidate_packet_s,
                        home_token) == 80,
               "ownership_invalidate home_token drifted");
_Static_assert(sizeof(struct arts_msg_grant_confirm_ack_packet_s) == 96,
               "ownership_confirm_ack sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_ack_packet_s, token) ==
                   24,
               "ownership_confirm_ack token drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_ack_packet_s,
                        new_owner_token) == 80,
               "ownership_confirm_ack new_owner_token drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_ack_packet_s,
                        home_token) == 88,
               "ownership_confirm_ack home_token drifted");
_Static_assert(offsetof(struct arts_msg_grant_response_packet_s, number) == 36,
               "ownership_response number drifted");
_Static_assert(offsetof(struct arts_msg_grant_invalidate_packet_s, number) ==
                   28,
               "ownership_invalidate number drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_ack_packet_s, number) ==
                   36,
               "ownership_confirm_ack number drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_packet_s, number) == 40,
               "ownership_confirm number drifted");
_Static_assert(sizeof(struct arts_msg_order_back_packet_s) == 88,
               "order_back sizeof drifted");
_Static_assert(offsetof(struct arts_msg_order_back_packet_s, number) == 28,
               "order_back number drifted");
_Static_assert(offsetof(struct arts_msg_order_back_packet_s, rdzv) == 32,
               "order_back rdzv drifted");
_Static_assert(offsetof(struct arts_msg_order_back_packet_s, home_token) == 80,
               "order_back home_token drifted");
_Static_assert(sizeof(struct arts_msg_turn_over_packet_s) == 32,
               "turn_over sizeof drifted");
_Static_assert(offsetof(struct arts_msg_turn_over_packet_s, home_token) == 24,
               "turn_over home_token drifted");
_Static_assert(sizeof(struct arts_msg_grant_confirm_packet_s) == 48,
               "ownership_confirm sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_packet_s, token) == 24,
               "ownership_confirm token drifted");
_Static_assert(offsetof(struct arts_msg_grant_confirm_packet_s, home_token) ==
                   32,
               "ownership_confirm home_token drifted");
#else
#ifdef ARTS_VALIDITY_EXCL
_Static_assert(sizeof(struct arts_msg_grant_request_packet_s) == 56,
               "ownership_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_request_packet_s, have_version) ==
                   48,
               "ownership_request have_version drifted");
_Static_assert(sizeof(struct arts_msg_grant_invalidate_packet_s) == 64,
               "ownership_invalidate sizeof drifted");
_Static_assert(sizeof(struct arts_msg_grant_confirm_ack_packet_s) == 64,
               "ownership_confirm_ack sizeof drifted");
#else
_Static_assert(sizeof(struct arts_msg_grant_request_packet_s) == 64,
               "ownership_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_grant_request_packet_s, have_version) ==
                   56,
               "ownership_request have_version drifted");
_Static_assert(sizeof(struct arts_msg_grant_invalidate_packet_s) == 72,
               "ownership_invalidate sizeof drifted");
_Static_assert(sizeof(struct arts_msg_grant_confirm_ack_packet_s) == 72,
               "ownership_confirm_ack sizeof drifted");
#endif
_Static_assert(sizeof(struct arts_msg_grant_response_packet_s) == 64,
               "ownership_response sizeof drifted");
_Static_assert(sizeof(struct arts_msg_publish_packet_s) == 72,
               "publish sizeof drifted");
_Static_assert(sizeof(struct arts_msg_publish_ack_packet_s) == 64,
               "publish_ack sizeof drifted");
_Static_assert(sizeof(struct arts_msg_grant_confirm_packet_s) == 24,
               "ownership_confirm sizeof drifted");
#endif
/* A read request, its redirect and its answer: the pads keep the answer's
 * and the redirect's 64-bit fields 8-aligned. */
_Static_assert(offsetof(struct arts_msg_snapshot_request_packet_s, rdzv) == 24,
               "snapshot_request rdzv drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_response_packet_s,
                        data_present) == 32,
               "snapshot_response data_present drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_response_packet_s, pad) == 36,
               "snapshot_response pad drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_response_packet_s, db_size) ==
                   40,
               "snapshot_response db_size drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_redirect_packet_s,
                        requester_rank) == 24,
               "snapshot_redirect requester_rank drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_redirect_packet_s, pad) == 28,
               "snapshot_redirect pad drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_redirect_packet_s, rdzv) ==
                   32,
               "snapshot_redirect rdzv drifted");
#ifdef ARTS_VALIDITY_VAL
_Static_assert(sizeof(struct arts_msg_snapshot_request_packet_s) == 64,
               "snapshot_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_request_packet_s, token) == 56,
               "snapshot_request token drifted");
_Static_assert(sizeof(struct arts_msg_snapshot_response_packet_s) == 72,
               "snapshot_response sizeof drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_response_packet_s, token) ==
                   64,
               "snapshot_response token drifted");
_Static_assert(sizeof(struct arts_msg_snapshot_redirect_packet_s) == 72,
               "snapshot_redirect sizeof drifted");
_Static_assert(offsetof(struct arts_msg_snapshot_redirect_packet_s, token) ==
                   64,
               "snapshot_redirect token drifted");
#else
#ifdef ARTS_VALIDITY_EXCL
_Static_assert(sizeof(struct arts_msg_snapshot_request_packet_s) == 48,
               "snapshot_request sizeof drifted");
_Static_assert(sizeof(struct arts_msg_snapshot_redirect_packet_s) == 56,
               "snapshot_redirect sizeof drifted");
#else
_Static_assert(sizeof(struct arts_msg_snapshot_request_packet_s) == 56,
               "snapshot_request sizeof drifted");
_Static_assert(sizeof(struct arts_msg_snapshot_redirect_packet_s) == 64,
               "snapshot_redirect sizeof drifted");
#endif
_Static_assert(sizeof(struct arts_msg_snapshot_response_packet_s) == 64,
               "snapshot_response sizeof drifted");
#endif
#ifdef ARTS_VALIDITY_INV
/* A read request and its redirect: the request's flags follow its mode,
 * and the redirect's number, 32 bits after its requester, keeps its 64-bit
 * fields 8-aligned.  The flags' bit 0 marks a holder's bounce and bits 15..1
 * echo the holder number of the redirect it answers: fifteen bits, the whole
 * number, which the 32-bit field of the redirect carries to the holder. */
_Static_assert(ARTS_INV_REQ_BOUNCE == 0x1u, "the bounce flag is bit 0");
_Static_assert(ARTS_INV_REQ_NUMBER_SHIFT == 1u,
               "the echoed number starts at bit 1");
_Static_assert(ARTS_INV_REQ_NUMBER(0xFFFFu) == 0x7FFFu &&
                   ARTS_INV_REQ_NUMBER(0xFFFEu) == 0x7FFFu &&
                   ARTS_INV_REQ_NUMBER(ARTS_INV_REQ_BOUNCE) == 0u &&
                   ARTS_INV_REQ_NUMBER((0x5A5Au << ARTS_INV_REQ_NUMBER_SHIFT) |
                                       ARTS_INV_REQ_BOUNCE) == 0x5A5Au,
               "the echoed number is bits 15..1 of the request's flags");
_Static_assert(
    (uint16_t)(ARTS_INV_REQ_BOUNCE | (0x7FFFu << ARTS_INV_REQ_NUMBER_SHIFT)) ==
        0xFFFFu,
    "the bounce flag and a whole number fill the request's 16 flag bits");
_Static_assert(sizeof(((struct arts_msg_inv_redirect_packet_s *)0)->number) ==
                   4,
               "inv_redirect number width drifted");
_Static_assert(offsetof(struct arts_msg_inv_request_packet_s, mode) == 24,
               "inv_request mode drifted");
_Static_assert(offsetof(struct arts_msg_inv_request_packet_s, flags) == 26,
               "inv_request flags drifted");
_Static_assert(sizeof(((struct arts_msg_inv_request_packet_s *)0)->flags) == 2,
               "inv_request flags width drifted");
_Static_assert(offsetof(struct arts_msg_inv_request_packet_s, requester) == 28,
               "inv_request requester drifted");
_Static_assert(offsetof(struct arts_msg_inv_request_packet_s, rdzv) == 32,
               "inv_request rdzv drifted");
_Static_assert(sizeof(struct arts_msg_inv_request_packet_s) == 72,
               "inv_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_inv_request_packet_s, token) == 64,
               "inv_request token drifted");
_Static_assert(sizeof(struct arts_msg_inv_deliver_packet_s) == 64,
               "inv_deliver sizeof drifted");
_Static_assert(offsetof(struct arts_msg_inv_deliver_packet_s, token) == 56,
               "inv_deliver token drifted");
_Static_assert(sizeof(struct arts_msg_inv_invalidate_packet_s) == 32,
               "inv_invalidate sizeof drifted");
_Static_assert(offsetof(struct arts_msg_inv_invalidate_packet_s, round_token) ==
                   24,
               "inv_invalidate round_token drifted");
_Static_assert(
    sizeof(((struct arts_msg_inv_invalidate_packet_s *)0)->round_token) == 8,
    "inv_invalidate round_token width drifted");
_Static_assert(sizeof(struct arts_msg_inv_invalidate_ack_packet_s) == 32,
               "inv_invalidate_ack sizeof drifted");
_Static_assert(offsetof(struct arts_msg_inv_invalidate_ack_packet_s,
                        round_token) == 24,
               "inv_invalidate_ack round_token drifted");
_Static_assert(
    sizeof(((struct arts_msg_inv_invalidate_ack_packet_s *)0)->round_token) ==
        8,
    "inv_invalidate_ack round_token width drifted");
_Static_assert(offsetof(struct arts_msg_inv_redirect_packet_s, requester) == 24,
               "inv_redirect requester drifted");
_Static_assert(offsetof(struct arts_msg_inv_redirect_packet_s, number) == 28,
               "inv_redirect number drifted");
_Static_assert(offsetof(struct arts_msg_inv_redirect_packet_s, rdzv) == 32,
               "inv_redirect rdzv drifted");
_Static_assert(sizeof(struct arts_msg_inv_redirect_packet_s) == 72,
               "inv_redirect sizeof drifted");
_Static_assert(offsetof(struct arts_msg_inv_redirect_packet_s, token) == 64,
               "inv_redirect token drifted");
#endif
/* The create's credit answer: the token echoed, the name, and on the cells
 * whose home mints the creator's credit, the credit's three words. */
_Static_assert(offsetof(struct arts_msg_db_create_return_packet_s, token) == 16,
               "db_create_return token drifted");
_Static_assert(offsetof(struct arts_msg_db_create_return_packet_s, db_guid) ==
                   24,
               "db_create_return db_guid drifted");
#if ARTS_DB_CREATE_ANSWERS
_Static_assert(sizeof(struct arts_msg_db_create_return_packet_s) == 56,
               "db_create_return sizeof drifted (credit cell)");
_Static_assert(offsetof(struct arts_msg_db_create_return_packet_s,
                        credit_addr) == 32,
               "db_create_return credit_addr drifted");
_Static_assert(offsetof(struct arts_msg_db_create_return_packet_s,
                        credit_rkey) == 40,
               "db_create_return credit_rkey drifted");
_Static_assert(offsetof(struct arts_msg_db_create_return_packet_s,
                        credit_txid) == 48,
               "db_create_return credit_txid drifted");
#else
_Static_assert(sizeof(struct arts_msg_db_create_return_packet_s) == 32,
               "db_create_return sizeof drifted (no-credit cell)");
#endif
/* The create: the name the creator took, its size, the creator's token. */
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, db_guid) == 16,
               "db_create db_guid drifted");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, db_size) == 24,
               "db_create db_size drifted");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, token) == 32,
               "db_create token drifted");
#ifdef ARTS_USE_CXL
_Static_assert(sizeof(struct arts_msg_db_create_packet_s) == 56,
               "db_create sizeof drifted (CXL build)");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, cxl_addr) == 40,
               "db_create's CXL slot must follow token");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, flags) == 48,
               "db_create flags drifted (CXL build)");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, source) == 50,
               "db_create source drifted (CXL build)");
#else
_Static_assert(sizeof(struct arts_msg_db_create_packet_s) == 48,
               "db_create sizeof drifted");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, flags) == 40,
               "db_create flags drifted");
_Static_assert(offsetof(struct arts_msg_db_create_packet_s, source) == 42,
               "db_create source drifted");
#endif
/* A lease's refill and its batch. */
_Static_assert(sizeof(struct arts_msg_name_refill_packet_s) == 32,
               "name_refill sizeof drifted");
_Static_assert(offsetof(struct arts_msg_name_refill_packet_s, waiting_edt) ==
                   16,
               "name_refill waiting_edt drifted");
_Static_assert(offsetof(struct arts_msg_name_refill_packet_s, cls) == 24,
               "name_refill cls drifted");
_Static_assert(sizeof(struct arts_msg_name_batch_packet_s) == 24,
               "name_batch sizeof drifted");
_Static_assert(offsetof(struct arts_msg_name_batch_packet_s, count) == 18,
               "name_batch count drifted");
_Static_assert(sizeof(struct arts_msg_destroy_packet_s) == 24,
               "destroy sizeof drifted");
/* The home's destroy round: the notice and its answer carry the block and
 * the home's token, the same two fields at the same offsets. */
_Static_assert(offsetof(struct arts_msg_cache_destroy_packet_s, db_guid) == 16,
               "cache_destroy db_guid drifted");
_Static_assert(offsetof(struct arts_msg_cache_destroy_packet_s, home_token) ==
                   24,
               "cache_destroy home_token drifted");
_Static_assert(sizeof(struct arts_msg_cache_destroy_packet_s) == 32,
               "cache_destroy sizeof drifted");
_Static_assert(offsetof(struct arts_msg_cache_destroy_ack_packet_s, db_guid) ==
                   16,
               "cache_destroy_ack db_guid drifted");
_Static_assert(offsetof(struct arts_msg_cache_destroy_ack_packet_s,
                        home_token) == 24,
               "cache_destroy_ack home_token drifted");
#if defined(ARTS_VALIDITY_EXCL) && defined(ARTS_RETENTION_RETAIN)
/* The answer's count of the read grants its notice cancelled. */
_Static_assert(offsetof(struct arts_msg_cache_destroy_ack_packet_s,
                        cancelled) == 32,
               "cache_destroy_ack cancelled drifted");
_Static_assert(offsetof(struct arts_msg_cache_destroy_ack_packet_s, pad) == 36,
               "cache_destroy_ack pad drifted");
_Static_assert(sizeof(struct arts_msg_cache_destroy_ack_packet_s) == 40,
               "cache_destroy_ack sizeof drifted");
#else
_Static_assert(sizeof(struct arts_msg_cache_destroy_ack_packet_s) == 32,
               "cache_destroy_ack sizeof drifted");
#endif
/* GONE: the block, the request's token and, where a landing has one, its
 * cookie. */
_Static_assert(offsetof(struct arts_msg_gone_packet_s, db_guid) == 16,
               "gone db_guid drifted");
_Static_assert(offsetof(struct arts_msg_gone_packet_s, token) == 24,
               "gone token drifted");
#ifndef ARTS_VALIDITY_EXCL
_Static_assert(offsetof(struct arts_msg_gone_packet_s, cookie) == 32,
               "gone cookie drifted");
_Static_assert(sizeof(struct arts_msg_gone_packet_s) == 40,
               "gone sizeof drifted");
#else
_Static_assert(sizeof(struct arts_msg_gone_packet_s) == 32,
               "gone sizeof drifted");
#endif
_Static_assert(sizeof(struct arts_msg_rank_version_pair_s) == 16,
               "rank_version_pair sizeof drifted");
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
/* The element of this cell's GRANT_RESPONSE trailer: one 64-bit word of a
 * rank list, so the trailer keeps what follows the header 8-aligned. */
_Static_assert(sizeof(struct arts_msg_rank_word_s) == 8,
               "rank_word sizeof drifted");
_Static_assert(offsetof(struct arts_msg_rank_word_s, bits) == 0 &&
                   sizeof(((struct arts_msg_rank_word_s *)0)->bits) == 8,
               "rank_word bits drifted");
#endif
_Static_assert(sizeof(struct arts_msg_grant_return_packet_s) == 32,
               "grant_return sizeof drifted");
_Static_assert(offsetof(struct arts_msg_publish_cts_packet_s, landing) == 24,
               "publish_cts landing drifted");
#ifndef ARTS_VALIDITY_EXCL
_Static_assert(sizeof(struct arts_msg_rdzv_landing_s) == 32,
               "rdzv_landing sizeof drifted");
_Static_assert(sizeof(struct arts_msg_publish_cts_packet_s) == 64,
               "publish_cts sizeof drifted");
_Static_assert(offsetof(struct arts_msg_publish_cts_packet_s, cut) == 56,
               "publish_cts cut drifted");
#else
/* An EXCL landing is {addr, key, txid}: its payloads land in place, and no
 * packet carries a cookie.  Every 64-bit field stays 8-aligned. */
_Static_assert(sizeof(struct arts_msg_rdzv_landing_s) == 24,
               "rdzv_landing sizeof drifted");
_Static_assert(sizeof(struct arts_msg_publish_cts_packet_s) == 56,
               "publish_cts sizeof drifted");
_Static_assert(offsetof(struct arts_msg_publish_cts_packet_s, token) == 48,
               "publish_cts token drifted");
/* The answer token follows the fields every EXCL cell has. */
_Static_assert(sizeof(struct arts_msg_excl_request_packet_s) == 64,
               "lock_request sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_request_packet_s, rdzv) == 32,
               "lock_request rdzv drifted");
_Static_assert(offsetof(struct arts_msg_excl_request_packet_s, token) == 56,
               "lock_request token drifted");
_Static_assert(sizeof(struct arts_msg_excl_grant_packet_s) == 80,
               "lock_grant sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_grant_packet_s, data_size) == 32,
               "lock_grant data_size drifted");
_Static_assert(offsetof(struct arts_msg_excl_grant_packet_s, rdzv_txid) == 40,
               "lock_grant rdzv_txid drifted");
_Static_assert(offsetof(struct arts_msg_excl_grant_packet_s, pub) == 48,
               "lock_grant pub drifted");
_Static_assert(offsetof(struct arts_msg_excl_grant_packet_s, token) == 72,
               "lock_grant token drifted");
_Static_assert(sizeof(struct arts_msg_excl_release_packet_s) == 56,
               "lock_release sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_release_packet_s, token) == 32,
               "lock_release token drifted");
_Static_assert(offsetof(struct arts_msg_excl_release_packet_s, rdzv_txid) == 48,
               "lock_release rdzv_txid drifted");
_Static_assert(offsetof(struct arts_msg_excl_request_packet_s, pad) == 28,
               "lock_request pad drifted");
#ifdef ARTS_RETENTION_RETAIN
_Static_assert(sizeof(struct arts_msg_excl_forward_packet_s) == 80,
               "lock_forward sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_forward_packet_s, tag) == 32,
               "lock_forward tag drifted");
_Static_assert(offsetof(struct arts_msg_excl_forward_packet_s, pad) == 36,
               "lock_forward pad drifted");
_Static_assert(offsetof(struct arts_msg_excl_forward_packet_s, rdzv) == 40,
               "lock_forward rdzv drifted");
_Static_assert(offsetof(struct arts_msg_excl_forward_packet_s, token) == 64,
               "lock_forward token drifted");
_Static_assert(offsetof(struct arts_msg_excl_forward_packet_s, home_token) ==
                   72,
               "lock_forward home_token drifted");
_Static_assert(sizeof(struct arts_msg_excl_deliver_packet_s) == 64,
               "lock_deliver sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_deliver_packet_s, data_size) == 32,
               "lock_deliver data_size drifted");
_Static_assert(offsetof(struct arts_msg_excl_deliver_packet_s, token) == 48,
               "lock_deliver token drifted");
_Static_assert(offsetof(struct arts_msg_excl_deliver_packet_s, home_token) ==
                   56,
               "lock_deliver home_token drifted");
_Static_assert(sizeof(struct arts_msg_excl_confirm_packet_s) == 32,
               "lock_confirm sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_confirm_packet_s, home_token) ==
                   24,
               "lock_confirm home_token drifted");
/* A read grant's return names the home by its token; a recall names the
 * block alone. */
_Static_assert(offsetof(struct arts_msg_excl_roret_packet_s, db_guid) == 16,
               "lock_roret db_guid drifted");
_Static_assert(offsetof(struct arts_msg_excl_roret_packet_s, home_token) == 24,
               "lock_roret home_token drifted");
_Static_assert(sizeof(struct arts_msg_excl_roret_packet_s) == 32,
               "lock_roret sizeof drifted");
_Static_assert(offsetof(struct arts_msg_excl_recall_packet_s, db_guid) == 16,
               "lock_recall db_guid drifted");
_Static_assert(sizeof(struct arts_msg_excl_recall_packet_s) == 24,
               "lock_recall sizeof drifted");
#endif /* ARTS_RETENTION_RETAIN */
#endif
#ifdef ARTS_VALIDITY_FLUSH
/* The fetch round carries the waiter GUID under ARTS_DEBUG_WAKE_GUID. */
#ifdef ARTS_DEBUG_WAKE_GUID
_Static_assert(sizeof(struct arts_msg_fetch_request_packet_s) == 80,
               "fetch_request sizeof drifted");
_Static_assert(sizeof(struct arts_msg_fetch_response_packet_s) == 96,
               "fetch_response sizeof drifted");
#else
_Static_assert(sizeof(struct arts_msg_fetch_request_packet_s) == 72,
               "fetch_request sizeof drifted");
_Static_assert(sizeof(struct arts_msg_fetch_response_packet_s) == 88,
               "fetch_response sizeof drifted");
#endif
_Static_assert(sizeof(struct arts_msg_flush_commit_packet_s) == 40,
               "flush_commit sizeof drifted");
_Static_assert(sizeof(struct arts_msg_flush_ack_packet_s) == 40,
               "flush_ack sizeof drifted");
_Static_assert(sizeof(struct arts_msg_flush_announce_packet_s) == 32,
               "flush_announce sizeof drifted");
_Static_assert(sizeof(struct arts_msg_flush_cts_packet_s) == 56,
               "flush_cts sizeof drifted");
#endif

/* ===== runtime: the documented 8-byte payload-alignment invariant.
 * (Cannot be a hard _Static_assert without breaking the build, and the point of
 * the test is to REPORT the violation, not to fail compilation.) */
struct payload_pkt {
  const char *name;
  size_t sz;
  int carries_payload; /* 1 = trailing buffer/inline payload after sizeof() */
};

int main(void) {
  const struct payload_pkt pkts[] = {
      {"GRANT_RESPONSE", sizeof(struct arts_msg_grant_response_packet_s), 1},
      {"PUBLISH", sizeof(struct arts_msg_publish_packet_s), 1},
      {"SNAPSHOT_RESPONSE", sizeof(struct arts_msg_snapshot_response_packet_s),
       1},
      {"EDT_STEAL_OFFER", sizeof(struct arts_msg_edt_steal_offer_packet_s), 1},
      {"EDT_STEAL_TAKE", sizeof(struct arts_msg_edt_steal_take_packet_s), 1},
      {"EDT_STEAL_GIVE", sizeof(struct arts_msg_edt_steal_give_packet_s), 1},
      {"MOVE_RIGHT", sizeof(struct arts_msg_move_right_s), 1},
#ifdef ARTS_VALIDITY_EXCL
      {"EXCL_GRANT", sizeof(struct arts_msg_excl_grant_packet_s), 1},
      {"EXCL_RELEASE", sizeof(struct arts_msg_excl_release_packet_s), 1},
#ifdef ARTS_RETENTION_RETAIN
      {"EXCL_DELIVER", sizeof(struct arts_msg_excl_deliver_packet_s), 1},
#endif
#endif
  };

  int violations = 0;
  for (size_t i = 0; i < sizeof(pkts) / sizeof(pkts[0]); i++) {
    if (pkts[i].carries_payload && (pkts[i].sz % 8) != 0) {
      fprintf(
          stderr,
          "BUG  payload-carrying %s sizeof=%zu is NOT 8-aligned — trailing "
          "payload starts at an unaligned wire offset, violating protocol.h "
          "§4 pad-field invariant\n",
          pkts[i].name, pkts[i].sz);
      violations++;
    }
  }

  if (violations > 0) {
    fprintf(stderr,
            "protocol_abi_asserts: %d payload-alignment invariant "
            "violation(s) — documented 8-byte payload alignment not held by "
            "the packed-16-byte-header layout.\n",
            violations);
    /* The compile-time golden table (ordinals/offsets/sizeofs) PASSED — those
     * are stable.  The DOCUMENTED runtime invariant is violated; REPORT it. */
    return 1;
  }

  printf("PASS protocol_abi_asserts (ordinals + header + sizeof golden table "
         "frozen; payload 8-alignment holds)\n");
  return 0;
}
