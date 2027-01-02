/* SPDX-License-Identifier: Apache-2.0
 *
 * An acquired EDT moves with what it holds (move.h): what every cell shares.
 */
#include "arts/coherence/move.h"

#include <assert.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/cut.h"
#include "arts/counter/Preamble.h"
#include "arts/counter/counter.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_queue.h"
#include "arts/edt_steal.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/system/print.h"
#include "arts/transport/net.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"

#ifdef ARTS_DEBUG_INJECTION
unsigned int (*arts_move_pick_hook)(unsigned int asker,
                                    struct arts_edt_s **edts,
                                    unsigned int most) = NULL;
bool (*arts_move_refuse_hook)(arts_guid_t db, uint64_t size) = NULL;
void (*arts_move_step_hook)(unsigned int step, arts_guid_t object,
                            uint64_t value) = NULL;
#endif

/* One block an EDT of a gift holds: the slot that owns its acquisition. */
struct move_hold_s {
  uint32_t edt; /* its place in the gift */
  uint32_t slot;
  uint32_t of; /* the hold whose bytes these are: itself, or an earlier read */
};

/* The gift one rank was offered.  The named thread's own. */
struct move_out_s {
  uint64_t offer; /* the number of the last offer made to the rank */
  unsigned int n; /* its EDTs; 0: none is out */
  unsigned int holds;
  struct move_hold_s *hold;
  struct arts_edt_s *edt[ARTS_MOVE_EDTS_MAX];
};
static struct move_out_s *move_out; /* [rank]; NULL before the first offer */

static const arts_edt_dep_t *move_depv(const struct arts_edt_s *edt) {
  return (const arts_edt_dep_t *)arts_get_depv((void *)edt);
}

/* The slot owns an acquisition.  A slot without a mode, with a value or with no
 * block has none. */
static bool move_slot_holds(const struct arts_edt_s *edt, uint32_t slot) {
  const arts_edt_dep_t *dep = &move_depv(edt)[slot];
  return dep->guid != NULL_GUID && arts_db_mode_names_block(dep->mode) &&
         !edt->dep_acq[slot].alias;
}

static struct arts_db_s *move_slot_db(const struct arts_edt_s *edt,
                                      uint32_t slot) {
  return (struct arts_db_s *)arts_shared_get(edt->dep_acq[slot].pin);
}

/* A holder's rank knows the block's exact length: whatever gave it the payload
 * said so. */
static uint64_t move_slot_length(const struct arts_edt_s *edt, uint32_t slot) {
  return atomic_load_explicit(&move_slot_db(edt, slot)->cache.db_size,
                              memory_order_relaxed);
}

/* The bytes the slot holds. */
static uint64_t move_slot_size(const struct arts_edt_s *edt, uint32_t slot) {
  const uint64_t size =
      edt->dep_acq[slot].ptr != NULL ? move_slot_length(edt, slot) : 0u;
  assert(edt->dep_acq[slot].ptr == NULL || size != 0u);
  return size;
}

bool arts_move_holds(const struct arts_edt_s *edt) {
  for (uint32_t i = 0; edt->dep_acq != NULL && i < edt->depc; i++) {
    if (move_slot_holds(edt, i)) {
      return true;
    }
  }
  return false;
}

unsigned int arts_move_blocks(const struct arts_edt_s *edt) {
  unsigned int n = 0;
  for (uint32_t i = 0; i < edt->depc; i++) {
    n += move_slot_holds(edt, i) ? 1u : 0u;
  }
  return n;
}

uint64_t arts_move_message_bytes(const struct arts_edt_s *edt) {
  uint64_t bytes = sizeof(uint64_t) + arts_edt_total_size(edt);
  for (uint32_t i = 0; i < edt->depc; i++) {
    if (move_slot_holds(edt, i)) {
      bytes += sizeof(struct arts_msg_move_right_s);
      bytes += move_depv(edt)[i].mode == DB_MODE_RW ? arts_db_move_trailer_max()
                                                    : 0u;
    }
  }
  return bytes;
}

uint64_t arts_move_block_bytes(const struct arts_edt_s *edt) {
  uint64_t bytes = 0;
  for (uint32_t i = 0; i < edt->depc; i++) {
    bytes += move_slot_holds(edt, i) ? move_slot_size(edt, i) : 0u;
  }
  return bytes;
}

/* A block of a kind that lives on one rank, or a slot in a device's mode, stays
 * where it is. */
static bool move_slot_may_go(const struct arts_edt_s *edt, uint32_t slot) {
  const arts_db_access_mode_t mode = move_depv(edt)[slot].mode;
  const struct arts_dep_acq_s *rec = &edt->dep_acq[slot];
  if ((mode != DB_MODE_RO && mode != DB_MODE_RW) || rec->subtype != ARTS_DB ||
      rec->own_copy || rec->pin == NULL) {
    return false;
  }
  return arts_db_move_look(&move_slot_db(edt, slot)->cache, mode);
}

bool arts_move_may_go(const struct arts_edt_s *edt, uint64_t room) {
  if (edt->edt_type != ARTS_EDT_CPU || edt->worker != 0u ||
      (edt->move & (ARTS_EDT_MOVE_PINNED | ARTS_EDT_MOVE_GIVEN)) != 0u ||
      edt->depc > ARTS_EDT_GIFT_SLOTS_MAX || edt->q != NULL) {
    return false;
  }
  for (uint32_t i = 0; i < edt->depc; i++) {
    if (move_slot_holds(edt, i) && !move_slot_may_go(edt, i)) {
      return false;
    }
  }
  return arts_move_message_bytes(edt) <= room;
}

static bool move_slot_writes(const struct arts_edt_s *edt, uint32_t slot) {
  return move_slot_holds(edt, slot) && move_depv(edt)[slot].mode == DB_MODE_RW;
}

/* Opens the written blocks of the slots below `end`. */
static void move_reopen(struct arts_edt_s *edt, uint32_t end) {
  for (uint32_t i = 0; i < end; i++) {
    if (move_slot_writes(edt, i)) {
      arts_db_move_undo(&move_slot_db(edt, i)->cache);
    }
  }
  ARTS_MOVE_STEP(UNDONE, edt->guid, 0u);
}

/* No close waits, so the order of the slots decides nothing. */
bool arts_move_close(struct arts_edt_s *edt) {
  for (uint32_t i = 0; i < edt->depc; i++) {
    if (!move_slot_writes(edt, i)) {
      continue;
    }
    if (!arts_db_move_close(&move_slot_db(edt, i)->cache)) {
      move_reopen(edt, i);
      return false;
    }
    ARTS_MOVE_STEP(SHUT, edt->dep_acq[i].start, i);
  }
  return true;
}

void arts_move_undo(struct arts_edt_s *edt) { move_reopen(edt, edt->depc); }

/* The buffers that the reads of one gift hold, each with the first hold that
 * has it: two reads that hold one buffer hold the same bytes, whatever the
 * block's name; two that hold different ones do not.  Open addressing, never
 * more than half full; an entry of another gift's number is free.  The named
 * thread's own. */
#define MOVE_READS (2u * ARTS_MOVE_BLOCKS_MAX)
static_assert((MOVE_READS & (MOVE_READS - 1u)) == 0u,
              "a buffer's place is taken by a mask");
struct move_read_s {
  const void *ptr;
  uint64_t gift;
  uint32_t hold;
};
static struct {
  uint64_t gift;
  struct move_read_s at[MOVE_READS];
} move_reads;

/* The buffer's entry, or the free one it would take. */
static struct move_read_s *move_read_of(const void *ptr) {
  /* The high bits of the product depend on every bit of the address. */
  uint32_t i =
      (uint32_t)(((uint64_t)(uintptr_t)ptr * 0x9e3779b97f4a7c15u) >> 32u) &
      (MOVE_READS - 1u);
  while (move_reads.at[i].gift == move_reads.gift &&
         move_reads.at[i].ptr != ptr) {
    i = (i + 1u) & (MOVE_READS - 1u);
  }
  return &move_reads.at[i];
}

/* The hold that first had the buffer: `hold`, if none had. */
static uint32_t move_read_first(const void *ptr, uint32_t hold) {
  struct move_read_s *r = move_read_of(ptr);
  if (r->gift != move_reads.gift) {
    *r =
        (struct move_read_s){.ptr = ptr, .gift = move_reads.gift, .hold = hold};
  }
  return r->hold;
}

/* Every hold of the gift, by EDT and then by slot; the caller frees them.  The
 * time is proportional to the EDTs' slots. */
static struct move_hold_s *move_holds(struct arts_edt_s *const *edts,
                                      unsigned int n, unsigned int *count) {
  unsigned int holds = 0;
  for (unsigned int e = 0; e < n; e++) {
    holds += arts_move_blocks(edts[e]);
  }
  *count = holds;
  if (holds == 0u) {
    return NULL;
  }
  struct move_hold_s *hold =
      (struct move_hold_s *)arts_malloc(holds * sizeof(*hold));
  move_reads.gift++;
  unsigned int at = 0;
  for (unsigned int e = 0; e < n; e++) {
    for (uint32_t i = 0; i < edts[e]->depc; i++) {
      if (move_slot_holds(edts[e], i)) {
        hold[at].edt = e;
        hold[at].slot = i;
        const void *ptr = edts[e]->dep_acq[i].ptr;
        hold[at].of = ptr == NULL || move_slot_writes(edts[e], i)
                          ? at
                          : move_read_first(ptr, at);
        at++;
      }
    }
  }
  return hold;
}

/* The slot's bytes into the taker's landing, from the slot's own buffer, never
 * the cache's present one; a count on it goes with the write. */
static void move_put(const struct arts_edt_s *edt, uint32_t slot,
                     unsigned int taker,
                     const struct arts_msg_move_landing_s *to) {
#ifdef ARTS_USE_CXL
  (void)taker;
  (void)to;
  ARTS_ERROR("EDT[Guid:%lu] slot %u: a block in the CXL store goes by no write",
             (unsigned long)edt->guid, slot);
#else
  void *ptr = edt->dep_acq[slot].ptr;
  arts_net_put_payload(
      (int)taker, to->addr, to->key, to->txid, ptr, move_slot_size(edt, slot),
      arts_db_buf_ref_release_cb,
      (void *)arts_shared_copy(arts_db_buf_from_data(ptr)->cb));
#endif
}

/* The right of one hold into the message at `at`; returns its end.  `to` is
 * NULL where no landing was offered. */
static unsigned char *move_give_hold(struct arts_edt_s *const *edts,
                                     const struct move_hold_s *h,
                                     unsigned int taker, bool own_bytes,
                                     const struct arts_msg_move_landing_s *to,
                                     unsigned char *at) {
  const struct arts_edt_s *edt = edts[h->edt];
  const arts_db_access_mode_t mode = move_depv(edt)[h->slot].mode;
  struct arts_msg_move_right_s r;
  memset(&r, 0, sizeof(r));
  r.db = edt->dep_acq[h->slot].start;
  r.length = move_slot_length(edt, h->slot);
  r.edt = h->edt;
  r.slot = h->slot;
  r.mode = (uint8_t)mode;
  if (own_bytes && to != NULL && to->txid != 0u) {
    move_put(edt, h->slot, taker, to);
    INCREMENT_BYTES_EDT_STEAL_GIVEN_BY(move_slot_size(edt, h->slot));
    r.flags |= ARTS_MOVE_BYTES;
  }
  if (mode == DB_MODE_RW) {
    r.trailer_size = arts_db_move_give(move_slot_db(edt, h->slot), taker, &r,
                                       at + sizeof(r));
  }
  memcpy(at, &r, sizeof(r));
  return at + sizeof(r) + r.trailer_size;
}

/* The gift leaves in one frame: every block's bytes and right, then every EDT.
 * `to`: the landings, in the holds' order; NULL: none was asked for.
 * `offered`: where they are counted as offered, NULL for none: 0 before the
 * send, in which the rank's end can begin. */
static void move_give(unsigned int taker, uint64_t take,
                      struct arts_edt_s *const *edts, unsigned int n,
                      const struct move_hold_s *hold, unsigned int holds,
                      const struct arts_msg_move_landing_s *to,
                      unsigned int *offered) {
  uint64_t most = 0;
  for (unsigned int e = 0; e < n; e++) {
    most += arts_move_message_bytes(edts[e]);
  }
  unsigned char *body = (unsigned char *)arts_malloc(most);
  unsigned char *at = body;
  for (unsigned int i = 0; i < holds; i++) {
    at = move_give_hold(edts, &hold[i], taker, hold[i].of == i,
                        to != NULL ? &to[i] : NULL, at);
  }
  for (unsigned int e = 0; e < n; e++) {
    struct arts_edt_s *edt = edts[e];
    const arts_guid_t guid = edt->guid;
    const uint64_t size = arts_edt_total_size(edt);
    memcpy(at, &size, sizeof(size));
    arts_edt_image_compose(edt, at + sizeof(size));
    INCREMENT_BYTES_EDT_STEAL_GIVEN_BY(size);
    at += sizeof(size) + size;
    for (uint32_t i = 0; edt->dep_acq != NULL && i < edt->depc; i++) {
      arts_dep_drop_storage(edt, i);
    }
    arts_edt_give_up(edt);
    ARTS_MOVE_STEP(GIVEN, guid, taker);
  }
  const uint64_t size = (uint64_t)(at - body);
  assert(size <= most);
  if (offered != NULL) {
    *offered = 0;
  }
  struct arts_msg_edt_steal_give_packet_s give = {
      .take = take, .edts = n, .blocks = holds};
  arts_fill_packet_header(&give.header, sizeof(give) + size,
                          MSG_EDT_STEAL_GIVE);
  arts_transport_send_payload_async_free((int)taker, (char *)&give,
                                         sizeof(give), (char *)body, 0, size,
                                         arts_free);
}

/* Whether the taker has to do something for the hold before the gift may
 * leave. */
static bool move_hold_waits(const struct arts_edt_s *edt, uint32_t slot) {
  return move_slot_writes(edt, slot) || move_slot_size(edt, slot) != 0u;
}

static void move_offer(unsigned int taker, const struct move_out_s *out) {
  const uint64_t size = out->holds * sizeof(struct arts_msg_move_block_s);
  struct arts_msg_move_block_s *block =
      (struct arts_msg_move_block_s *)arts_malloc(size);
  for (unsigned int i = 0; i < out->holds; i++) {
    const struct move_hold_s *h = &out->hold[i];
    const struct arts_edt_s *edt = out->edt[h->edt];
    block[i].db = edt->dep_acq[h->slot].start;
    block[i].edt = h->edt;
    block[i].mode = (uint32_t)move_depv(edt)[h->slot].mode;
    block[i].size = move_slot_size(edt, h->slot);
    if (h->of != i) {
      block[i].mode |= ARTS_MOVE_SHARED;
      block[i].size = h->of;
    }
  }
  struct arts_msg_edt_steal_offer_packet_s offer = {
      .offer = out->offer, .edts = out->n, .blocks = out->holds};
  arts_fill_packet_header(&offer.header, sizeof(offer) + size,
                          MSG_EDT_STEAL_OFFER);
  arts_transport_send_payload_async_free((int)taker, (char *)&offer,
                                         sizeof(offer), (char *)block, 0, size,
                                         arts_free);
  ARTS_MOVE_STEP(OFFERED, NULL_GUID, taker);
}

bool arts_move_send(unsigned int taker, struct arts_edt_s *const *edts,
                    unsigned int n) {
  assert(n != 0u && n <= ARTS_MOVE_EDTS_MAX);
  unsigned int holds = 0;
  struct move_hold_s *hold = move_holds(edts, n, &holds);
  assert(holds <= ARTS_MOVE_BLOCKS_MAX);
  bool waits = false;
  for (unsigned int i = 0; i < holds && !waits; i++) {
    waits = move_hold_waits(edts[hold[i].edt], hold[i].slot);
  }
  if (!waits) {
    move_give(taker, 0u, edts, n, hold, holds, NULL, NULL);
    arts_free(hold);
    return true;
  }
  if (move_out == NULL) {
    move_out = (struct move_out_s *)arts_calloc(arts_global_rank_count,
                                                sizeof(*move_out));
  }
  struct move_out_s *out = &move_out[taker];
  assert(out->n == 0u && "a rank has one ask out, and so one offer");
  out->offer++;
  out->n = n;
  out->holds = holds;
  out->hold = hold;
  memcpy(out->edt, edts, n * sizeof(edts[0]));
  move_offer(taker, out);
  return false;
}

unsigned int
arts_move_taken(const struct arts_msg_edt_steal_take_packet_s *take) {
  const unsigned int taker = take->header.rank;
  struct move_out_s *out = move_out != NULL ? &move_out[taker] : NULL;
  if (out == NULL || out->n == 0u || out->offer != take->offer ||
      (take->take != 0u && take->blocks != out->holds)) {
    ARTS_ERROR("rank %u takes an offer this rank did not make", taker);
  }
  unsigned int given = 0;
  if (take->take != 0u) {
    given = out->n;
    move_give(taker, take->take, out->edt, given, out->hold, out->holds,
              (const struct arts_msg_move_landing_s *)(const void *)(take + 1),
              &out->n);
  } else {
    for (unsigned int e = 0; e < out->n; e++) {
      arts_move_undo(out->edt[e]);
      arts_steal_kind_returns(out->edt[e]->id);
      arts_deque_push_front_noted(arts_thread_info.my_deque, out->edt[e],
                                  arts_steal_note(out->edt[e]));
    }
  }
  arts_free(out->hold);
  out->hold = NULL;
  out->n = 0;
  return given;
}

#define MOVE_CHUNK 64u
struct move_chunk_s {
  struct move_chunk_s *next;
  struct arts_move_in_s in[MOVE_CHUNK];
};
/* The named thread's: every chunk ever made, their records' number, and the
 * records the last look found ended, by `next`. */
static struct {
  struct move_chunk_s *chunks;
  unsigned int records;
  struct arts_move_in_s *free;
} move_pool;

static struct arts_move_in_s *move_pool_put(struct arts_move_in_s *in) {
  in->next = move_pool.free;
  move_pool.free = in;
  return in;
}

/* A look over all records is made only when the last one's harvest is used up,
 * and a harvest below a quarter of them is made up by a new chunk: a draw costs
 * a constant on the average. */
static void move_pool_fill(void) {
  unsigned int found = 0;
  for (struct move_chunk_s *c = move_pool.chunks; c != NULL; c = c->next) {
    for (unsigned int i = 0; i < MOVE_CHUNK; i++) {
      if (atomic_load_explicit(&c->in[i].live, memory_order_acquire) == 0u) {
        (void)move_pool_put(&c->in[i]);
        found++;
      }
    }
  }
  if (found * 4u >= move_pool.records && found != 0u) {
    return;
  }
  struct move_chunk_s *c =
      (struct move_chunk_s *)arts_calloc(1, sizeof(struct move_chunk_s));
  c->next = move_pool.chunks;
  move_pool.chunks = c;
  move_pool.records += MOVE_CHUNK;
  for (unsigned int i = 0; i < MOVE_CHUNK; i++) {
    (void)move_pool_put(&c->in[i]);
  }
}

static struct arts_move_in_s *move_in_draw(arts_guid_t db_guid, uint64_t size,
                                           arts_db_access_mode_t mode) {
  if (move_pool.free == NULL) {
    move_pool_fill();
  }
  struct arts_move_in_s *in = move_pool.free;
  move_pool.free = in->next;
  in->mode = (uint8_t)mode;
  in->slot = 0;
  in->giver = 0;
  in->db_guid = db_guid;
  in->size = size;
  in->edt = NULL;
  in->db = NULL;
  in->landing = NULL;
  memset(&in->to, 0, sizeof(in->to));
  in->cut = NULL;
  in->trailer = NULL;
  in->next = NULL;
  in->shares = NULL;
  in->shared = false;
  atomic_store_explicit(&in->live, (uint8_t)1, memory_order_relaxed);
  return in;
}

static void move_in_end(struct arts_move_in_s *in) {
  assert(in->landing == NULL && in->db == NULL && in->trailer == NULL);
  atomic_store_explicit(&in->live, (uint8_t)0, memory_order_release);
}

/* The offer this rank is answering, or whose GIVE it awaits; it has one ask
 * out, so one.  Written by the named thread before any step of it can run
 * elsewhere, and read by the step that takes `steps` to zero. */
static struct {
  unsigned int giver;
  uint64_t offer;
  unsigned int blocks;
  struct arts_move_in_s *first; /* NULL: none */
  /* The parked steps still to run and the offer's own frame.  Each ends with an
   * acq_rel decrement, which hands what it wrote to the last one. */
  _Atomic(unsigned int) steps;
  /* No memory for one: a value, which the decrement that follows publishes. */
  _Atomic(bool) refused;
} move_take;

static void move_landing_end(struct arts_db_buffer_s *landing) {
#ifndef ARTS_USE_CXL
  arts_db_buf_landing_return(landing);
#else
  assert(landing == NULL);
  (void)landing;
#endif
}

struct arts_db_buffer_s *
arts_move_landing_draw(uint64_t size, struct arts_msg_move_landing_s *out) {
#ifndef ARTS_USE_CXL
  struct arts_rdzv_landing_s to;
  struct arts_db_buffer_s *b = arts_db_buf_landing_try(size, &to);
  if (b != NULL) {
    out->addr = to.addr;
    out->key = to.key;
    out->txid = to.txid;
  }
  return b;
#else
  (void)size;
  (void)out;
  ARTS_ERROR("a block in the CXL store has no landing");
#endif
}

static bool move_land_refused(const struct arts_move_in_s *in) {
#ifdef ARTS_DEBUG_INJECTION
  return arts_move_refuse_hook != NULL &&
         arts_move_refuse_hook(in->db_guid, in->size);
#else
  (void)in;
  return false;
#endif
}

/* The step of one block, on the thread that has its descriptor or that needs
 * none. */
static void move_land(struct arts_move_in_s *in) {
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(in->db);
  const arts_db_access_mode_t mode = (arts_db_access_mode_t)in->mode;
  if (in->shared || in->size == 0u || !arts_db_move_needs_bytes(db, mode)) {
    return;
  }
  if (atomic_load_explicit(&move_take.refused, memory_order_relaxed)) {
    return; /* the offer is refused: what is drawn now is only returned */
  }
  if (!move_land_refused(in)) {
    in->landing = mode == DB_MODE_RW
                      ? arts_db_move_land(db, in->size, &in->to)
                      : arts_move_landing_draw(in->size, &in->to);
  }
  if (in->landing == NULL) {
    atomic_store_explicit(&move_take.refused, true, memory_order_relaxed);
    return;
  }
#if ARTS_DB_HELD_COUNTED
  /* A buffer the block's cache has already is counted. */
  if (in->landing->held_class == ARTS_DB_HELD_NONE) {
    arts_db_buf_held(in->landing, in->db_guid);
  }
#endif
}

/* Nothing of the offer stays. */
static void move_take_forget(struct arts_move_in_s *in) {
  while (in != NULL) {
    struct arts_move_in_s *next = in->next;
    move_landing_end(in->landing);
    in->landing = NULL;
    arts_shared_release(&in->db);
    move_in_end(in);
    in = next;
  }
}

/* The last step's: TAKE, after which GIVE may come and the next offer be
 * written, so nothing of this one is touched after the send. */
static void move_take_send(void) {
  const unsigned int giver = move_take.giver;
  struct arts_move_in_s *in = move_take.first;
  struct arts_msg_edt_steal_take_packet_s take = {.offer = move_take.offer};
  if (atomic_load_explicit(&move_take.refused, memory_order_relaxed)) {
    move_take.first = NULL;
    move_take_forget(in);
    arts_fill_packet_header(&take.header, sizeof(take), MSG_EDT_STEAL_TAKE);
    arts_transport_send_async((int)giver, (char *)&take, sizeof(take));
    ARTS_MOVE_STEP(TAKE_SENT, NULL_GUID, 0u);
    return;
  }
  take.take = (uint64_t)(uintptr_t)in;
  take.blocks = move_take.blocks;
  const uint64_t size = take.blocks * sizeof(struct arts_msg_move_landing_s);
  struct arts_msg_move_landing_s *to =
      (struct arts_msg_move_landing_s *)arts_malloc(size);
  unsigned int landings = 0;
  for (unsigned int i = 0; i < take.blocks; i++, in = in->next) {
    to[i] = in->to;
    landings += in->to.txid != 0u ? 1u : 0u;
  }
  arts_fill_packet_header(&take.header, sizeof(take) + size,
                          MSG_EDT_STEAL_TAKE);
  arts_transport_send_payload_async_free(
      (int)giver, (char *)&take, sizeof(take), (char *)to, 0, size, arts_free);
  ARTS_MOVE_STEP(TAKE_SENT, NULL_GUID, landings);
}

static void move_take_step(void) {
  if (atomic_fetch_sub_explicit(&move_take.steps, 1u, memory_order_acq_rel) ==
      1u) {
    move_take_send();
  }
}

void arts_handler_db_move_land(void *item, void *args) {
  struct arts_move_in_s *in;
  memcpy(&in, args, sizeof(in));
  in->db = arts_shared_copy(((struct arts_db_s *)item)->self_cb);
  move_land(in);
  move_take_step();
}

/* The descriptor of a written block, if this rank has one.  Its home always
 * comes to have one: false, the block's step runs when its create arrives. */
static bool move_find_db(struct arts_move_in_s *in) {
  if (arts_guid_get_rank(in->db_guid) != arts_global_rank_id) {
    in->db = arts_route_table_lookup_db(in->db_guid);
    return true;
  }
  /* The step may have run, on another thread, when the resolve returns NULL. */
  (void)atomic_fetch_add_explicit(&move_take.steps, 1u, memory_order_relaxed);
  arts_shared_ptr_t h =
      arts_db_resolve(in->db_guid, "the offer of a moving EDT",
                      OOO_DB_MOVE_LAND, &in, sizeof(in));
  if (h == NULL) {
    return false;
  }
  in->db = h;
  (void)atomic_fetch_sub_explicit(&move_take.steps, 1u, memory_order_relaxed);
  return true;
}

void arts_move_offered(const struct arts_msg_edt_steal_offer_packet_s *offer) {
  const struct arts_msg_move_block_s *block =
      (const struct arts_msg_move_block_s *)(const void *)(offer + 1);
  const unsigned int n = offer->blocks;
  if (move_take.first != NULL || n == 0u || n > ARTS_MOVE_BLOCKS_MAX ||
      offer->header.size != sizeof(*offer) + (n * sizeof(*block))) {
    ARTS_ERROR("rank %u offers %u block(s) this rank cannot answer for",
               offer->header.rank, n);
  }
  struct arts_move_in_s **in = (struct arts_move_in_s **)arts_malloc(
      n * sizeof(struct arts_move_in_s *));
  for (unsigned int i = 0; i < n; i++) {
    const bool shared = (block[i].mode & ARTS_MOVE_SHARED) != 0u;
    const uint64_t of = shared ? block[i].size : i;
    assert(!shared ||
           (of < i && !in[of]->shared && in[of]->mode == DB_MODE_RO));
    in[i] = move_in_draw(
        block[i].db, shared ? in[of]->size : block[i].size,
        (arts_db_access_mode_t)(block[i].mode & ~ARTS_MOVE_SHARED));
    in[i]->shared = shared;
    if (shared) {
      in[i]->shares = in[of]->shares;
      in[of]->shares = in[i];
    }
    if (i != 0u) {
      in[i - 1u]->next = in[i];
    }
  }
  move_take.giver = offer->header.rank;
  move_take.offer = offer->offer;
  move_take.blocks = n;
  move_take.first = in[0];
  atomic_store_explicit(&move_take.refused, false, memory_order_relaxed);
  atomic_store_explicit(&move_take.steps, 1u, memory_order_relaxed);
  for (unsigned int i = 0; i < n; i++) {
    if (in[i]->mode != DB_MODE_RW || move_find_db(in[i])) {
      move_land(in[i]);
    }
  }
  arts_free((void *)in);
  move_take_step();
}

/* A read's bytes are in, or it has none: they are every slot's that shares
 * them.  A record is ended before the account of its slot, after which its EDT
 * may be gone. */
static void move_read_in(struct arts_move_in_s *in) {
  arts_shared_ptr_t own = NULL;
#ifndef ARTS_USE_CXL
  if (in->landing != NULL) {
    own = arts_db_buf_landing_own(in->landing);
    in->landing = NULL;
  }
#endif
  while (in != NULL) {
    struct arts_move_in_s *more = in->shares;
    struct arts_edt_s *edt = in->edt;
    const uint32_t slot = in->slot;
    arts_shared_ptr_t mine = more != NULL ? arts_shared_copy(own) : own;
    const uint64_t length = in->right.length;
    move_in_end(in);
    arts_dep_own_copy(edt, slot, mine, length);
    in = more;
  }
}

static void move_written_in(struct arts_move_in_s *in) {
  struct arts_edt_s *edt = in->edt;
  const uint32_t slot = in->slot;
  arts_dep_acq_resolve_once(edt, slot);
  arts_db_move_install(in);
  arts_dep_moved_in(edt, slot);
}

/* The bytes of `arg`'s block are in its landing, or none were to come. */
static void move_landed_cb(void *arg) {
  struct arts_move_in_s *in = (struct arts_move_in_s *)arg;
  if (in->mode == DB_MODE_RW) {
    move_written_in(in);
  } else {
    move_read_in(in);
  }
}

/* The records of a gift no OFFER announced: none has a landing. */
static struct arts_move_in_s *
move_given_unoffered(const struct arts_msg_move_right_s *r) {
  if (r->mode != DB_MODE_RO || (r->flags & ARTS_MOVE_BYTES) != 0u) {
    ARTS_ERROR("data block %lu came with an EDT and was not offered",
               (unsigned long)r->db);
  }
  return move_in_draw(r->db, 0u, DB_MODE_RO);
}

/* The right of one block joins its record, and a written block's wait for its
 * home the EDT's queue: the frame of GIVE is that queue's one producer here. */
static void move_right_in(struct arts_move_in_s *in,
                          const struct arts_msg_move_right_s *r,
                          struct arts_edt_s *edt, unsigned int giver) {
  if (in->db_guid != r->db || in->mode != r->mode ||
      (in->to.txid != 0u) != ((r->flags & ARTS_MOVE_BYTES) != 0u) ||
      r->slot >= edt->depc) {
    ARTS_ERROR("rank %u gives block %lu, slot %u, with a right not to be taken",
               giver, (unsigned long)r->db, r->slot);
  }
  in->right = *r;
  in->giver = giver;
  in->edt = edt;
  in->slot = r->slot;
  if (in->mode != DB_MODE_RW) {
    return;
  }
  if (in->db == NULL) {
    in->db = arts_db_first_touch(in->db_guid);
  }
  if (r->trailer_size != 0u) {
    /* The message's memory ends with this frame, the block's bytes can come
     * later. */
    in->trailer = arts_malloc(r->trailer_size);
    memcpy(in->trailer, r + 1, r->trailer_size);
  }
  if (!arts_db_move_gates()) {
    in->cut = arts_edt_queue_open_cut(&edt->q, edt->self_cb, NULL, in->db_guid,
                                      ARTS_CUT_MOVED);
    arts_dep_named(edt, in->slot);
  }
}

/* Reads the message's rights once: where the images begin, and the accounts
 * each EDT owes beside its slots'. */
static const unsigned char *
move_give_scan(const struct arts_msg_edt_steal_give_packet_s *give,
               uint32_t extra[ARTS_MOVE_EDTS_MAX]) {
  const unsigned char *at = (const unsigned char *)(give + 1);
  const unsigned char *end = (const unsigned char *)give + give->header.size;
  for (unsigned int i = 0; i < give->blocks; i++) {
    const struct arts_msg_move_right_s *r =
        (const struct arts_msg_move_right_s *)(const void *)at;
    if (at > end || (size_t)(end - at) < sizeof(*r) ||
        r->trailer_size % sizeof(uint64_t) != 0u ||
        r->trailer_size >
            (r->mode == DB_MODE_RW ? arts_db_move_trailer_max() : 0u) ||
        r->trailer_size > (size_t)(end - at) - sizeof(*r)) {
      ARTS_ERROR("rank %u gives %u blocks in %lu bytes, and right %u or its "
                 "trailer does not fit",
                 give->header.rank, give->blocks,
                 (unsigned long)give->header.size, i);
    }
    if (r->edt >= give->edts) {
      ARTS_ERROR("rank %u gives a block to EDT %u of %u", give->header.rank,
                 r->edt, give->edts);
    }
    extra[r->edt] += r->mode == DB_MODE_RW && arts_db_move_gates() ? 1u : 0u;
    at += sizeof(*r) + r->trailer_size;
  }
  return at;
}

unsigned int
arts_move_given(const struct arts_msg_edt_steal_give_packet_s *give,
                uint32_t asked) {
  const unsigned int giver = give->header.rank;
  const unsigned int n = give->edts;
  struct arts_move_in_s *in = NULL;
  if (n == 0u || n > ARTS_MOVE_EDTS_MAX) {
    ARTS_ERROR("rank %u gives %u EDTs", giver, n);
  }
  if (give->take != 0u) {
    in = move_take.first;
    if ((uint64_t)(uintptr_t)in != give->take || move_take.giver != giver ||
        move_take.blocks != give->blocks) {
      ARTS_ERROR("rank %u gives what it did not offer", giver);
    }
    move_take.first = NULL;
  }

  struct arts_edt_s *edts[ARTS_MOVE_EDTS_MAX];
  uint32_t extra[ARTS_MOVE_EDTS_MAX] = {0};
  const unsigned char *at = move_give_scan(give, extra);
  for (unsigned int e = 0; e < n; e++) {
    uint64_t size;
    memcpy(&size, at, sizeof(size));
    at += sizeof(size);
    edts[e] = arts_edt_arrive(at, (uint32_t)size, extra[e]);
    edts[e]->asked = asked;
    at += size;
    ARTS_MOVE_STEP(INSTALLED, edts[e]->guid, giver);
  }

  /* Every record is whole before the first block goes on: a block's step may
   * end its record, and those that share its bytes, on another thread. */
  struct arts_move_in_s **go = NULL;
  if (give->blocks != 0u) {
    go = (struct arts_move_in_s **)arts_malloc(give->blocks *
                                               sizeof(struct arts_move_in_s *));
  }
  unsigned int goes = 0;
  at = (const unsigned char *)(give + 1);
  for (unsigned int i = 0; i < give->blocks; i++) {
    const struct arts_msg_move_right_s *r =
        (const struct arts_msg_move_right_s *)(const void *)at;
    struct arts_move_in_s *mine =
        give->take != 0u ? in : move_given_unoffered(r);
    in = give->take != 0u ? in->next : NULL;
    move_right_in(mine, r, edts[r->edt], giver);
    if (!mine->shared) {
      go[goes++] = mine;
    }
    at += sizeof(*r) + r->trailer_size;
  }
  for (unsigned int i = 0; i < goes; i++) {
    if (go[i]->landing != NULL) {
      /* No discard: a landing whose bytes never come is the record's, and the
       * end walks the records. */
      arts_net_rdzv_expect(go[i]->to.txid, go[i]->size, move_landed_cb, NULL,
                           go[i]);
    } else {
      move_landed_cb(go[i]);
    }
  }
  arts_free((void *)go);
  for (unsigned int e = 0; e < n; e++) {
    ARTS_MOVE_STEP(STARTED, edts[e]->guid, giver);
    arts_db_acquire_account(edts[e]);
  }
  return n;
}

/* The home's body on this rank's own message. */
static void move_home_body(void *db, void *args) {
  arts_db_move_home((struct arts_db_s *)db,
                    (const struct arts_msg_db_moved_packet_s *)args);
}

void arts_move_tell_home(struct arts_move_in_s *in) {
  struct arts_msg_db_moved_packet_s p = {.db_guid = in->db_guid,
                                         .in = (uint64_t)(uintptr_t)in,
                                         .from = in->giver,
                                         .number = in->right.number};
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_MOVED);
  const unsigned int home = arts_guid_get_rank(in->db_guid);
  if (home != arts_global_rank_id) {
    arts_transport_send_async((int)home, (char *)&p, sizeof(p));
    return;
  }
  arts_db_on_self(
      (struct arts_db_s *)arts_shared_get(in->edt->dep_acq[in->slot].pin),
      "a moved EDT's block", move_home_body, &p);
}

/* The answer ends the record, then takes the unit or the account the EDT owes
 * for it: after either the EDT may be gone. */
static void move_answered(uint64_t token,
                          const struct arts_msg_move_landing_s *credit) {
  struct arts_move_in_s *in = (struct arts_move_in_s *)(uintptr_t)token;
  assert(atomic_load_explicit(&in->live, memory_order_relaxed) != 0u);
  struct arts_edt_s *edt = in->edt;
  struct arts_cut_s *cut = in->cut;
  const arts_guid_t db_guid = in->db_guid;
  arts_db_move_answered(in, credit);
  move_in_end(in);
  ARTS_MOVE_STEP(ANSWERED, db_guid, 0u);
  if (cut == NULL) {
    arts_db_acquire_account(edt);
  } else if (arts_edt_queue_unit(cut)) {
    arts_edt_queue_continue(cut, NULL);
  }
}

void arts_move_answer_arrived(
    const struct arts_msg_db_moved_answer_packet_s *answer) {
  move_answered(answer->in, &answer->credit);
}

void arts_move_answer(unsigned int rank, arts_guid_t db_guid, uint64_t in,
                      const struct arts_msg_move_landing_s *credit) {
  if (rank == arts_global_rank_id) {
    move_answered(in, credit);
    return;
  }
  struct arts_msg_db_moved_answer_packet_s p = {
      .db_guid = db_guid, .in = in, .credit = *credit};
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_MOVED_ANSWER);
  arts_transport_send_async((int)rank, (char *)&p, sizeof(p));
}

unsigned int arts_move_discard(void) {
  unsigned int offered = 0;
  for (unsigned int r = 0; move_out != NULL && r < arts_global_rank_count;
       r++) {
    offered += move_out[r].n;
    arts_free(move_out[r].hold);
  }
  arts_free(move_out);
  move_out = NULL;
  return offered;
}

#ifdef ARTS_DEBUG_TEARDOWN
/* The live records, of an installed EDT or of none. */
static unsigned int move_live(bool installed) {
  unsigned int n = 0;
  for (const struct move_chunk_s *c = move_pool.chunks; c != NULL;
       c = c->next) {
    for (unsigned int i = 0; i < MOVE_CHUNK; i++) {
      n += atomic_load_explicit(&c->in[i].live, memory_order_relaxed) != 0u &&
                   (c->in[i].edt != NULL) == installed
               ? 1u
               : 0u;
    }
  }
  return n;
}

unsigned int arts_move_waits(void) { return move_live(true); }

unsigned int arts_move_forgotten(void) {
  unsigned int n = move_live(false);
  for (const struct arts_move_in_s *in = move_take.first; in != NULL;
       in = in->next) {
    n--;
  }
  return n;
}
#endif

void arts_move_landings_discard(void) {
  struct move_chunk_s *c = move_pool.chunks;
  while (c != NULL) {
    for (unsigned int i = 0; i < MOVE_CHUNK; i++) {
      struct arts_move_in_s *in = &c->in[i];
      if (atomic_load_explicit(&in->live, memory_order_relaxed) != 0u) {
        move_landing_end(in->landing);
        arts_shared_release(&in->db);
        arts_free(in->trailer);
      }
    }
    struct move_chunk_s *next = c->next;
    arts_free(c);
    c = next;
  }
  memset(&move_pool, 0, sizeof(move_pool));
  move_take.first = NULL;
}

/* The arm of the cells whose written blocks stay. */
#ifdef ARTS_VALIDITY_EXCL
static _Noreturn void move_no_arm(const char *what) {
  ARTS_ERROR("%s: a written block goes with no EDT in this cell", what);
}

/* A reader is counted, and its rank must go on counting it. */
bool arts_db_move_look(struct arts_db_cache_s *cache,
                       arts_db_access_mode_t mode) {
  (void)cache;
  (void)mode;
  return false;
}

bool arts_db_move_close(struct arts_db_cache_s *cache) {
  (void)cache;
  return false;
}
void arts_db_move_undo(struct arts_db_cache_s *cache) {
  (void)cache;
  move_no_arm("an undo");
}
uint32_t arts_db_move_trailer_max(void) { return 0; }
bool arts_db_move_needs_bytes(const struct arts_db_s *db,
                              arts_db_access_mode_t mode) {
  (void)db;
  (void)mode;
  return true;
}
struct arts_db_buffer_s *
arts_db_move_land(struct arts_db_s *db, uint64_t size,
                  struct arts_msg_move_landing_s *out) {
  (void)db;
  (void)size;
  (void)out;
  move_no_arm("an offer");
}
uint64_t arts_db_move_give(struct arts_db_s *db, unsigned int taker,
                           struct arts_msg_move_right_s *r, void *trailer) {
  (void)db;
  (void)taker;
  (void)r;
  (void)trailer;
  move_no_arm("a gift");
}
void arts_db_move_install(struct arts_move_in_s *in) {
  (void)in;
  move_no_arm("an install");
}
void arts_db_move_home(struct arts_db_s *db,
                       const struct arts_msg_db_moved_packet_s *p) {
  (void)db;
  (void)p;
  move_no_arm("MSG_DB_MOVED");
}
void arts_db_move_answered(struct arts_move_in_s *in,
                           const struct arts_msg_move_landing_s *credit) {
  (void)in;
  (void)credit;
  move_no_arm("MSG_DB_MOVED_ANSWER");
}
bool arts_db_move_gates(void) { return false; }
#endif /* no arm */
