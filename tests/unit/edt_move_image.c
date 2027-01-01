/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_move_image — an EDT that holds no block leaves its rank as an image and
 * runs on another (arts/edt.h, arts/coherence/move.h), whitebox.
 *
 * A round moves one EDT from rank 0, whose one worker is kept by the body that
 * makes it, to the last rank: on two ranks the named thread gives it for rank
 * 1's ask, on one rank the body itself composes the image, gives the EDT up and
 * installs the image.  The EDT has two parameters, a value of 64 set bits, a
 * read slot that names no block, a completion event, a result and a group.
 *   own       it was created on rank 0, with its group;
 *   stand-in  (two ranks) it was created on rank 1 for rank 0, so that its
 * group on rank 0 is a stand-in, to which the one of rank 1 is chained.
 * Checked: every byte of the image, for the EDT and for one made up with every
 * address set; the EDT's rank, words and move byte where it runs; that rank 0
 * holds nothing of it and has not counted its group down; that a child it
 * created there is a member of its group.
 * The program keeps its own count on the group's latch until the closer, which
 * waits for the completions of the EDT and of the child, has read it: a fired
 * latch takes any further count without a trace.  It reads that one count once
 * the two have ended, so each counted down once.  The completion event is a
 * channel and no latch, which keeps every satisfaction: one came, with the
 * result, and no other waits.  A second count that arrives after the closer has
 * looked is not seen.  The closer takes the last count back, and the group's
 * successor finds the child's block written once.
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/coherence/coherence.h" /* arts_db_acquire_account */
#include "arts/coherence/move.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/edt_steal.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/transport/net.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"
#include "arts/utils/shared.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MS 1000000ull
#define WAIT_NS (10000ull * MS)
#define WORDS 512u
#define STAYS_NS (5ull * MS)
#define SENTINEL 0xc3c3c3c3c3c3c3c3ull
#define ALL_BITS ((arts_guid_t)UINT64_MAX)
#define NO_LATCH INT64_MIN

enum block { CHILDS = 1, RESULT };

static void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: edt_move_image: rank %u: %s: %#llx, want %#llx\n",
              arts_get_current_rank(), what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}

static void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}

static uint64_t pattern(enum block b, unsigned int i) {
  return ((uint64_t)b << 32) + i;
}

/* Each word is the block's pattern plus `more`; a NULL block is reported. */
static void expect_block(const char *what, const void *ptr, enum block b,
                         uint64_t more) {
  const uint64_t *w = (const uint64_t *)ptr;
  if (w == NULL) {
    fail(what, 0u, 1u);
    return;
  }
  for (unsigned int i = 0; i < WORDS; i++) {
    if (w[i] != pattern(b, i) + more) {
      fail(what, w[i], pattern(b, i) + more);
      return;
    }
  }
}

static arts_guid_t make_block(enum block b) {
  void *ptr = NULL;
  const arts_db_hint_t here = ARTS_DB_HINT_DEFAULTS;
  const arts_guid_t g = arts_db_create(&ptr, WORDS * sizeof(uint64_t), ARTS_DB,
                                       ARTS_DB_PROP_NONE, &here);
  for (unsigned int i = 0; i < WORDS; i++) {
    ((uint64_t *)ptr)[i] = pattern(b, i);
  }
  arts_db_release(g);
  return g;
}

/* The count of a latch homed here, NO_LATCH where none is installed. */
static int64_t latch_count(arts_guid_t event) {
  arts_shared_ptr_t h = arts_route_table_lookup_event(event);
  if (h == NULL) {
    return NO_LATCH;
  }
  struct arts_event_s *e = (struct arts_event_s *)arts_shared_get(h);
  const uint64_t state =
      atomic_load_explicit(&e->simple.state, memory_order_acquire);
  arts_shared_release(&h);
  return (int32_t)(uint32_t)state;
}

static arts_edt_hint_t at_rank(unsigned int rank) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  return h;
}

/* The latch comes to `want`. */
static void expect_latch(const char *what, arts_guid_t event, int64_t want) {
  const uint64_t begin = arts_get_time_stamp();
  while (latch_count(event) != want) {
    if (arts_get_time_stamp() - begin > WAIT_NS) {
      fail(what, (uint64_t)latch_count(event), (uint64_t)want);
      return;
    }
  }
}

static void pass_time(uint64_t ns) {
  const uint64_t begin = arts_get_time_stamp();
  while (arts_get_time_stamp() - begin < ns) {
  }
}

/* ---- where the EDT runs ---- */

/* paramv: the group of the EDT that created it; depv: the block it writes */
static void child(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const arts_guid_t group = arts_current_edt->group;
  expect("the child's group", (uint64_t)group, paramv[0]);
  /* Its creator ended and counted itself down once, and this EDT still counts:
   * a stand-in that fired too early would look the same at the group's home. */
  const int64_t count = arts_get_total_ranks() == 1u ? 2 : 1;
  expect_latch("the group's latch, the creator ended", group, count);
  pass_time(STAYS_NS);
  expect("that latch a little later", (uint64_t)latch_count(group),
         (uint64_t)count);
  uint64_t *w = (uint64_t *)depv[0].ptr;
  for (unsigned int i = 0; i < WORDS; i++) {
    w[i]++;
  }
}

/* paramv: the child's completion event, its block; depv: a value, no block */
static void moved(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  const struct arts_edt_s *self = arts_current_edt;
  const unsigned int here = arts_get_current_rank();
  expect("the EDT's rank", here, arts_get_total_ranks() - 1u);
  expect("the home of its GUID", arts_guid_get_rank(self->guid), 0u);
  expect("the rank of its group", arts_guid_get_rank(self->group), here);
  expect("its move byte", self->move, ARTS_EDT_MOVE_GIVEN);
  expect("paramc", paramc, 2u);
  expect("depc", depc, 2u);
  /* The EDT alone, and on one rank, where no stand-in is made, the program. */
  expect("its group's latch", (uint64_t)latch_count(self->group),
         arts_get_total_ranks() == 1u ? 2u : 1u);

  expect("the value", (uint64_t)depv[0].guid, UINT64_MAX);
  expect("mode of the value", depv[0].mode, DB_MODE_SCALAR);
  expect("pointer of the value", (uintptr_t)depv[0].ptr, 0u);
  expect("the slot with no block", (uint64_t)depv[1].guid, NULL_GUID);
  expect("mode of the slot with no block", depv[1].mode, DB_MODE_RO);
  expect("pointer of the slot with no block", (uintptr_t)depv[1].ptr, 0u);

  arts_edt_set_result(make_block(RESULT));
  const arts_edt_dep_t in = {.guid = (arts_guid_t)paramv[1],
                             .mode = DB_MODE_RW};
  const uint64_t p[1] = {(uint64_t)self->group};
  arts_edt_hint_t h = at_rank(here);
  h.completion_event = (arts_guid_t)paramv[0];
  (void)arts_edt_create(child, 1, p, 1, &in, &h);
}

/* ---- on the rank that created the EDT ---- */

/* The channel at rest kept no satisfaction.  The acquire of
 * its count orders the waiting side, which only a server writes. */
static void expect_channel_empty(arts_guid_t channel) {
  arts_shared_ptr_t h = arts_route_table_lookup_event(channel);
  if (h == NULL) {
    fail("the completion event is gone", 0u, 1u);
    return;
  }
  struct arts_event_s *e = (struct arts_event_s *)arts_shared_get(h);
  /* The thread whose delivery readied the caller may still be serving. */
  const uint64_t begin = arts_get_time_stamp();
  while (atomic_load_explicit(&e->channel.state, memory_order_acquire) != 0u) {
    if (arts_get_time_stamp() - begin > WAIT_NS) {
      fail("the completion event is never at rest", 1u, 0u);
      arts_shared_release(&h);
      return;
    }
  }
  expect("a second completion", (uintptr_t)e->channel.waiting_head, 0u);
  arts_shared_release(&h);
}

/* paramv: the group's latch, the completion event, the child's; depv: the
 * result, the child's completion */
static void closer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const arts_guid_t group = (arts_guid_t)paramv[0];
  const arts_guid_t done = (arts_guid_t)paramv[1];
  expect_block("the result", depv[0].ptr, RESULT, 0u);
  /* Each counts its group down after its completion. */
  expect_latch("the group's latch, both ended", group, 1);
  pass_time(STAYS_NS);
  expect("the group's latch, a little later", (uint64_t)latch_count(group), 1u);
  expect_channel_empty(done);
  arts_event_destroy(done);
  arts_event_destroy((arts_guid_t)paramv[2]);
  if (depv[0].guid != NULL_GUID) {
    arts_db_destroy(depv[0].guid);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* paramv: the group's latch; depv: that, the child's block */
static void successor(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  expect_block("the block its child wrote once", depv[1].ptr, CHILDS, 1u);
  arts_event_destroy((arts_guid_t)paramv[0]);
  arts_db_destroy(depv[1].guid);
}

/* The EDT for rank 0 with its child's block, its group and completion event on
 * the calling EDT's rank.  The group's opening count stays the program's, for
 * the closer.
 */
static void create_moved(void) {
  const arts_guid_t block = make_block(CHILDS);
  const arts_event_hint_t one = ARTS_EVENT_HINT_LATCH(1);
  const arts_event_hint_t channel = ARTS_EVENT_HINT_CHANNEL;
  const arts_guid_t group = arts_event_create(&one);
  const arts_guid_t done = arts_event_create(&channel);
  const arts_guid_t child_done = arts_event_create(&one);
  const uint64_t p[3] = {(uint64_t)group, (uint64_t)done, (uint64_t)child_done};
  arts_edt_hint_t h = at_rank(arts_get_current_rank());

  const arts_edt_dep_t after[2] = {{.mode = DB_MODE_NULL},
                                   {.guid = block, .mode = DB_MODE_RO}};
  const arts_guid_t last = arts_edt_create(successor, 1, p, 2, after, &h);
  arts_add_dependence(group, last, 0, DB_MODE_SCALAR);
  const arts_guid_t close = arts_edt_create(closer, 3, p, 2, NULL, &h);
  arts_add_dependence(done, close, 0, DB_MODE_RO);
  arts_add_dependence(child_done, close, 1, DB_MODE_SCALAR);

  const uint64_t q[2] = {(uint64_t)child_done, (uint64_t)block};
  const arts_edt_dep_t in[2] = {{.guid = ALL_BITS, .mode = DB_MODE_SCALAR},
                                {.guid = NULL_GUID, .mode = DB_MODE_RO}};
  h = at_rank(0u);
  h.group = group;
  h.completion_event = done;
  (void)arts_edt_create(moved, 2, q, 2, in, &h);
}

static void maker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  create_moved();
}

/* ---- the image ---- */

/* The image is the EDT's bytes but for the addresses, which are NULL, and the
 * move byte.  The EDT is as it was.  The caller frees the image. */
static uint64_t *compose_checked(const char *what, struct arts_edt_s *edt) {
  const size_t size = (size_t)arts_edt_total_size(edt);
  const size_t words = size / sizeof(uint64_t);
  struct arts_edt_s *want =
      (struct arts_edt_s *)arts_malloc_aligned(size, ARTS_CACHE_LINE_SIZE);
  memcpy((void *)want, (const void *)edt, size);
  uint64_t *image = (uint64_t *)arts_malloc(size + sizeof(uint64_t));
  memset(image, 0xff, size);
  image[words] = SENTINEL;

  arts_edt_image_compose(edt, image);

  expect("bytes past the image", image[words], SENTINEL);
  if (memcmp((const void *)want, (const void *)edt, size) != 0) {
    fail("composing wrote the EDT", 1u, 0u);
  }
  want->self_cb = NULL;
  want->group_ref = NULL;
  want->q = NULL;
  want->dep_acq = NULL;
  want->rw_sorted = NULL;
  atomic_store_explicit(&want->worker_link.next, NULL, memory_order_relaxed);
  want->move = ARTS_EDT_MOVE_GIVEN;
  arts_edt_dep_t *dep = (arts_edt_dep_t *)arts_get_depv(want);
  for (uint32_t i = 0; i < want->depc; i++) {
    dep[i].ptr = NULL;
  }
  const unsigned char *w = (const unsigned char *)want;
  const unsigned char *has = (const unsigned char *)image;
  for (size_t i = 0; i < size; i++) {
    if (has[i] != w[i]) {
      arts_printf("FAIL: edt_move_image: %s: byte %zu of its image is %#x, "
                  "want %#x\n",
                  what, i, has[i], w[i]);
      arts_test_fail();
      break;
    }
  }
  arts_free(want);
  return image;
}

/* An EDT no address of which is NULL. */
static void every_address(void) {
  const size_t size = sizeof(struct arts_edt_s) + (2u * sizeof(uint64_t)) +
                      (3u * sizeof(arts_edt_dep_t));
  struct arts_edt_s *edt =
      (struct arts_edt_s *)arts_malloc_aligned(size, ARTS_CACHE_LINE_SIZE);
  memset((void *)edt, 0xa5, size);
  edt->edt_type = ARTS_EDT_CPU;
  edt->worker = 0u;
  edt->paramc = 2u;
  edt->depc = 3u;
  edt->move = ARTS_EDT_MOVE_FROM_AWAY;
  atomic_store_explicit(&edt->depc_needed, 0u, memory_order_relaxed);
  arts_free(compose_checked("an EDT of nothing but addresses", edt));
  arts_free(edt);
}

/* ---- rank 0's one worker ---- */

/* The EDT, from whichever deque of the rank it was queued on; nothing else is
 * queued here while this body runs. */
static struct arts_edt_s *take_moved(void) {
  const uint64_t begin = arts_get_time_stamp();
  while (arts_get_time_stamp() - begin < WAIT_NS) {
    for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
      struct arts_edt_s *edt =
          (struct arts_edt_s *)arts_deque_pop_back(arts_node_info.deque[t]);
      if (edt != NULL) {
        if (edt->func_ptr != moved) {
          fail("another EDT was queued", (uintptr_t)edt->func_ptr,
               (uintptr_t)moved);
          (void)arts_deque_push_front(arts_thread_info.my_deque, edt, 0);
          return NULL;
        }
        return edt;
      }
    }
  }
  fail("the EDT was never queued", 0u, 1u);
  return NULL;
}

/* What the EDT's rank keeps of it, before it goes and after. */
static struct {
  arts_guid_t guid;
  arts_guid_t group;
  int64_t count;
  arts_shared_ptr_t kept;
} g_left;

/* The thread that took the EDT from its deque; returns its image, which the
 * caller frees. */
static uint64_t *goes(struct arts_edt_s *edt) {
  g_left.guid = edt->guid;
  g_left.group = edt->group;
  expect("the rank of the group here", arts_guid_get_rank(edt->group), 0u);
  expect("an EDT that may go", arts_move_may_go(edt, ARTS_NET_MSG_MAX), 1u);
  expect_latch("the group's latch before", edt->group, g_left.count);
  edt->move |= ARTS_EDT_MOVE_FROM_AWAY;
  g_left.kept = arts_shared_copy(edt->self_cb);
  return compose_checked("the EDT", edt);
}

static void gone(void) {
  arts_shared_ptr_t h = arts_route_table_lookup(g_left.guid);
  if (arts_get_total_ranks() == 2u) {
    expect("the table still holds the EDT", (uintptr_t)h, 0u);
  }
  expect("the group's latch after", (uint64_t)latch_count(g_left.group),
         (uint64_t)g_left.count);
  arts_shared_release(&h);
#ifndef NDEBUG
  /* The frame that installed the EDT may still hold its own reference. */
  const uint64_t begin = arts_get_time_stamp();
  while (arts_shared_debug_refs(g_left.kept) != 1) {
    if (arts_get_time_stamp() - begin > WAIT_NS) {
      fail("references left on the EDT",
           (uint64_t)arts_shared_debug_refs(g_left.kept), 1u);
      break;
    }
  }
#endif
  arts_shared_release(&g_left.kept);
}

/* Rank 0: the EDT may be taken for the ask; it left.  Rank 1: to ask. */
static _Atomic(uint64_t) g_give;
static _Atomic(uint64_t) g_given;
static _Atomic(uint64_t) g_ask;

static bool ask_hook(unsigned int *victim, unsigned int *want) {
  *victim = 0u;
  *want = 1u;
  return atomic_exchange_explicit(&g_ask, 0u, memory_order_acquire) != 0u;
}

static unsigned int pick_hook(unsigned int asker, struct arts_edt_s **edts,
                              unsigned int most) {
  (void)asker;
  (void)most;
  if (atomic_exchange_explicit(&g_give, 0u, memory_order_acquire) == 0u) {
    return 0u;
  }
  edts[0] = take_moved();
  if (edts[0] == NULL) {
    return 0u;
  }
  arts_free(goes(edts[0]));
  return 1u;
}

static void step_hook(unsigned int step, arts_guid_t object, uint64_t value) {
  (void)object;
  (void)value;
  if (step == ARTS_MOVE_STEP_GIVEN) {
    atomic_store_explicit(&g_given, 1u, memory_order_release);
  } else if (step == ARTS_MOVE_STEP_OFFERED) {
    fail("an offer for an EDT that holds no block", 1u, 0u);
  }
}

static void asker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  atomic_store_explicit(&g_ask, 1u, memory_order_release);
}

/* On one rank: out and in again. */
static void goes_and_comes(void) {
  struct arts_edt_s *edt = take_moved();
  if (edt == NULL) {
    return;
  }
  const uint32_t size = (uint32_t)arts_edt_total_size(edt);
  uint64_t *image = goes(edt);
  arts_edt_give_up(edt);
  struct arts_edt_s *here = arts_edt_arrive(image, size, 1u);
  arts_free(image);
  gone();
  expect("the accounts it owes",
         atomic_load_explicit(&here->acquire_remaining, memory_order_relaxed),
         2u);
  arts_db_acquire_account(here);
  arts_db_acquire_account(here);
}

/* paramv: whether another rank creates the EDT */
static void taker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const arts_edt_hint_t there = at_rank(arts_get_total_ranks() - 1u);
  /* The EDT, and in its own group the program's count; a stand-in has the EDT
   * alone. */
  g_left.count = paramv[0] != 0u ? 1 : 2;
  if (paramv[0] != 0u) {
    (void)arts_edt_create(maker, 0, NULL, 0, NULL, &there);
  } else {
    every_address();
    create_moved();
  }
  if (arts_get_total_ranks() == 1u) {
    goes_and_comes();
    return;
  }
  /* It is queued before the ask finds it. */
  const uint64_t begin = arts_get_time_stamp();
  uint64_t queued = 0;
  while (queued == 0u && arts_get_time_stamp() - begin < WAIT_NS) {
    for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
      queued += arts_deque_length(arts_node_info.deque[t]);
    }
  }
  atomic_store_explicit(&g_given, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_give, 1u, memory_order_release);
  (void)arts_edt_create(asker, 0, NULL, 0, NULL, &there);
  while (atomic_load_explicit(&g_given, memory_order_acquire) == 0u) {
    if (arts_get_time_stamp() - begin > WAIT_NS || arts_test_status() != 0) {
      fail("the EDT did not leave", 0u, 1u);
      arts_shutdown();
      return;
    }
  }
  gone();
}

/* ---- the rounds ---- */

static void ended(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);

/* The end waits for the round's group, and so for the completion of every EDT
 * of it but the one that moves and its child, which the successor, a member,
 * waits for. */
static void begin_round(uint64_t round, uint64_t rounds) {
  const arts_event_hint_t one = ARTS_EVENT_HINT_LATCH(1);
  const arts_guid_t group = arts_event_create(&one);
  arts_edt_hint_t h = at_rank(0);
  const uint64_t p[3] = {round, rounds, (uint64_t)group};
  const arts_guid_t last = arts_edt_create(ended, 3, p, 1, NULL, &h);
  arts_add_dependence(group, last, 0, DB_MODE_SCALAR);
  h.group = group;
  (void)arts_edt_create(taker, 1, &round, 0, NULL, &h);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* paramv: the round that ended, how many there are, the round's latch */
static void ended(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_destroy((arts_guid_t)paramv[2]);
  if (arts_test_status() == 0 && paramv[0] + 1u < paramv[1]) {
    begin_round(paramv[0] + 1u, paramv[1]);
    return;
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_move_image, %llu round(s)\n",
                (unsigned long long)paramv[1]);
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  (void)paramv;
  const unsigned int ranks = arts_get_total_ranks();
  if (ranks > 2 || arts_node_info.worker_thread_count != 1u) {
    fail("usage: one or two ranks, and one worker on rank 0", ranks, 2u);
    arts_shutdown();
    return;
  }
  begin_round(0u, ranks);
}

int main(int argc, char **argv) {
  arts_steal_ask_hook = ask_hook;
  arts_move_pick_hook = pick_hook;
  arts_move_step_hook = step_hook;
  return arts_rt(argc, argv);
}
