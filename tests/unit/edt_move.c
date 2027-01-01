/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_move — an acquired EDT moves to another rank with what it holds
 * (arts/coherence/move.h), whitebox, driven through the hooks of the named
 * thread: rank 0 gives, rank 1 asks once a round and takes, but where said.
 *
 * Usage: edt_move <mode> <ranks>
 *
 * A round: rank 0 makes the blocks, homed on the round's home (rank 0, rank 1,
 * or with four ranks rank 2), each word a pattern.  Once their writes are
 * published, an EDT on rank 0 that keeps the rank's one worker creates the EDTs
 * that go, waits until each is queued with what it acquired, and has rank 1
 * ask. A moved EDT checks what it holds, word by word, and that it holds it as
 * a moved EDT does: a read block in a buffer of the slot's own, with no pin, a
 * written one under the descriptor's pin.  It adds ADDED to each word it
 * writes. A last EDT finds each block as it must be and destroys it, and then
 * every rank compares what its hooks counted with what the round must have
 * done.
 *
 * none          three EDTs that hold nothing: one message, no offer
 * held          an EDT with a block of a kind of hold that stays in this cell,
 *               and one with more slots than a gift takes: both stay, and run
 *               on rank 0 once
 * reads         one EDT, two read blocks of 1 MiB
 * mixed         one gift of an EDT that holds nothing, one that reads two
 *               blocks, one that reads one of the two and, where a written
 *               block goes, two that write one each: the shared block has
 *               one landing where the two EDTs hold one buffer
 * no_bytes      a read slot of a block of size 0: no landing, NULL; then an
 *               EDT with no other block, which goes with no offer
 * refused       the taker has no memory for the second of the landings: it
 *               draws no third, the EDTs stay, and run on rank 0 once; the
 *               next round's gift goes
 * no_memory     the same, and it is the pool that has none: the offer says of
 *               the second block that it is larger than any mapping
 * slots         one block in several slots, by several of its words: one
 *               landing; each slot has its pointer and its count
 * destroys      an EDT destroys, in its body, a block it only reads
 * old_copy      between the acquisition and the give a writer elsewhere
 *               writes the block and an EDT of each of the two ranks
 *               acquires the new bytes: the moved EDT reads the old ones,
 *               and one that goes in the same gift the new ones
 * right_here    a writer on rank 1 holds the block and writes in place while
 *               the moved EDT reads
 * late_bytes    the bytes of one of two blocks, a written one where it goes,
 *               come long after GIVE: the EDT waits for them, and its queue has
 *               the record of the written block already
 * many          64 written blocks, or 24 gifts one after another where no
 *               written block goes: no step stands deeper on the stack than
 *               the first
 * write         a written block, published in the body, and a read one; on
 *               the home the written one is the home's own buffer
 * queue         two written blocks, MOVED of one put aside: the EDT runs,
 *               releases both and satisfies an event a reader waits for,
 *               which stays behind the answer
 * credit        the answer's credit: used by the first write-back; dropped
 *               where a fetch brought one; absent, and the write-back asks
 * destroy_after a destroy ordered after the EDT waits for MOVED's answer, and
 *               reaches rank 1
 * create_late   (ARTS_DB_CREATE_HOLD=1) an offer and a MOVED that reach a
 *               home before the block's create wait there for it
 * bounds        a gift as large as one may be and an EDT too many, which
 *               stays: by EDTs, by blocks, by the blocks' bytes, by one EDT's
 *               slots, by the message
 * gift_held     (ARTS_EDT_STEAL_GIFT_HOLD=1) GIVE stays on its rank until its
 *               hold is opened, and no other message of the gift does
 * both_ways     ranks 0 and 1 give each other an EDT: both offers are out, and
 *               both answered, before either gift leaves
 * two_takers    rank 0 gives ranks 1 and 2 an EDT each, both offers out at once
 * end_offered, end_taken, end_given, end_moved
 *               the run ends with that message not acted on
 * end_landing, end_pin
 *               the offer of end_taken has lost its second record, which has a
 *               landing, or the count on a written block's descriptor
 *
 * The modes from write to create_late, end_moved and end_pin need a cell whose
 * written blocks go, and queue, credit and destroy_after one whose EDTs begin
 * before their homes answer.  create_late writes its messages itself: where a
 * release waits for the home no program can hold a block whose home has not
 * answered.
 */

#include "arts.h"

#include "../test_failure_status.h"
#include "arts/coherence/buffer.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/move.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/edt_context.h"
#include "arts/edt_queue.h"
#include "arts/edt_steal.h"
#include "arts/event.h"
#include "arts/gas/route_table.h"
#include "arts/memory/regpool.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/deque.h"
#include "arts/utils/malloc.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GIVER 0u
#define TAKER 1u
#define WAIT_NS (20000ull * 1000000ull)
#define ADDED 0x100000000ull
#define EDTS (ARTS_MOVE_EDTS_MAX + 1u)
#define SLOTS 64u
#define BLOCKS 64u
#define ROUNDS 32u
#define KIND 7u /* the hint's id of the EDTs that go */
#define WIDE (ARTS_EDT_GIFT_SLOTS_MAX + 1u)
#define NO_MEMORY (UINT64_C(1) << 47) /* bytes no mapping has */

/* Whether the cell lets a written block go. */
#ifndef ARTS_VALIDITY_EXCL
#define WRITTEN_GO true
#else
#define WRITTEN_GO false
#endif
#if defined(ARTS_VALIDITY_VAL) || defined(ARTS_VALIDITY_INV)
#define WORD_COUNTS 1
#else
#define WORD_COUNTS 0
#endif
/* Whether an EDT that writes waits for its block's home before it begins; else
 * a record of its queue does. */
#if !defined(ARTS_VALIDITY_FLUSH) && defined(ARTS_READ_SOURCE_OWNER)
#define GATED true
#else
#define GATED false
#endif
/* Whether it lets a read block go. */
#ifdef ARTS_VALIDITY_EXCL
#define READS_GO false
#else
#define READS_GO true
#endif
/* Whether each acquisition off the home has a copy of its own. */
#ifdef ARTS_VALIDITY_FLUSH
#define OWN_COPIES true
#else
#define OWN_COPIES false
#endif
/* Whether rank 0, as the home, holds a read block in the buffer that a remote
 * write lands in. */
#if defined(ARTS_VALIDITY_FLUSH) || defined(ARTS_READ_SOURCE_HOME)
#define HOME_READS_IN_PLACE true
#else
#define HOME_READS_IN_PLACE false
#endif

static const char *g_mode = "";
static unsigned int g_ranks;
static bool is(const char *mode) { return strcmp(g_mode, mode) == 0; }
/* The modes with more than one giver or taker. */
static bool crosses(void) { return is("both_ways") || is("two_takers"); }

static void fail(const char *what, uint64_t has, uint64_t want) {
  arts_printf("FAIL: edt_move %s: rank %u: %s: %#llx, want %#llx\n", g_mode,
              arts_global_rank_id, what, (unsigned long long)has,
              (unsigned long long)want);
  arts_test_fail();
}

static void expect(const char *what, uint64_t has, uint64_t want) {
  if (has != want) {
    fail(what, has, want);
  }
}

/* Once a wait has failed the later ones give up at once, so that a failure ends
 * the run. */
#define WAIT_FOR(cond, what)                                                   \
  do {                                                                         \
    const uint64_t _begin = arts_get_time_stamp();                             \
    while (!(cond)) {                                                          \
      if (arts_test_status() != 0 ||                                           \
          arts_get_time_stamp() - _begin > WAIT_NS) {                          \
        fail("the wait for " what " ended by its bound", 0u, 1u);              \
        break;                                                                 \
      }                                                                        \
    }                                                                          \
  } while (0)

typedef _Atomic(uint64_t) word_t;
static uint64_t get(word_t *w) {
  return atomic_load_explicit(w, memory_order_acquire);
}
static void put(word_t *w, uint64_t v) {
  atomic_store_explicit(w, v, memory_order_release);
}
static void add(word_t *w) {
  (void)atomic_fetch_add_explicit(w, 1u, memory_order_acq_rel);
}

/* ---- the rounds ---- */

struct slot_s {
  uint8_t block;
  uint8_t mode;
  uint16_t at; /* the word of the block the slot names */
};
struct gone_s {  /* an EDT that goes */
  uint32_t wide; /* not 0: its slots, all without a block */
  unsigned int slots;
  struct slot_s slot[SLOTS];
};
struct round_s {
  unsigned int home;
  unsigned int edts;
  struct gone_s edt[EDTS];
  uint32_t more_words; /* of parameters, in each */
  unsigned int blocks;
  uint32_t words[BLOCKS];
  /* What the round must have done. */
  bool stays;            /* the EDTs run on rank 0 */
  unsigned int go;       /* else those that go, all but in bounds */
  unsigned int offers;   /* OFFER messages */
  unsigned int entries;  /* the blocks in them */
  unsigned int landings; /* those TAKE names */
  unsigned int moved;    /* MOVED messages acted on at the home */
  unsigned int variant;
};
static struct round_s g_rounds[ROUNDS];
static unsigned int g_nrounds;

static struct round_s *round_add(unsigned int home) {
  struct round_s *r = &g_rounds[g_nrounds++];
  memset(r, 0, sizeof(*r));
  r->home = home;
  return r;
}
static void slot_add(struct round_s *r, unsigned int edt, unsigned int block,
                     arts_db_access_mode_t mode, unsigned int at) {
  struct gone_s *e = &r->edt[edt];
  e->slot[e->slots++] = (struct slot_s){
      .block = (uint8_t)block, .mode = (uint8_t)mode, .at = (uint16_t)at};
}
static void sizes(struct round_s *r, unsigned int blocks, uint32_t words) {
  r->blocks = blocks;
  for (unsigned int b = 0; b < blocks; b++) {
    r->words[b] = words;
  }
}
/* A landing for a block of `mode`: a written one needs none on its home, where
 * the home has every block's bytes. */
static unsigned int lands(const struct round_s *r, arts_db_access_mode_t mode) {
  return !GATED && mode == DB_MODE_RW && r->home == TAKER ? 0u : 1u;
}

static void rounds_of_bounds(void) {
  struct round_s *r = round_add(GIVER);
  r->edts = ARTS_MOVE_EDTS_MAX + 1u;
  r->go = ARTS_MOVE_EDTS_MAX;

  r = round_add(GIVER);
  r->go = ARTS_MOVE_BLOCKS_MAX / BLOCKS;
  r->edts = r->go + 1u;
  sizes(r, BLOCKS, 8);
  for (unsigned int e = 0; e < r->edts; e++) {
    for (unsigned int b = 0; b < BLOCKS; b++) {
      slot_add(r, e, b, DB_MODE_RO, 0);
    }
  }
  r->offers = 1;
  r->entries = ARTS_MOVE_BLOCKS_MAX;
  r->landings = BLOCKS;

  r = round_add(GIVER);
  r->go = 2;
  r->edts = 3;
  sizes(r, 1, (uint32_t)(ARTS_MOVE_BYTES_MAX / 2u / sizeof(uint64_t)));
  for (unsigned int e = 0; e < r->edts; e++) {
    slot_add(r, e, 0, DB_MODE_RO, 0);
  }
  r->offers = r->landings = 1;
  r->entries = 2;

  r = round_add(GIVER);
  r->go = 1;
  r->edts = 2;
  r->edt[0].wide = WIDE;
  r->edt[1].wide = WIDE - 1u;

  r = round_add(GIVER);
  r->go = 2;
  r->edts = 3;
  r->more_words = (uint32_t)(ARTS_NET_MSG_MAX / 5u * 2u / sizeof(uint64_t));
}

static void rounds_of(unsigned int home) {
  if (is("bounds")) {
    rounds_of_bounds();
    return;
  }
  struct round_s *r = round_add(home);
  r->edts = 1;
  r->offers = 1;
  if (is("none")) {
    r->edts = 3;
    r->offers = 0;
  } else if (is("held")) {
    r->offers = 0;
    r->stays = true;
    r->edt[0].wide = WIDE;
    if (!WRITTEN_GO) {
      r->edts = 2;
      sizes(r, 1, 64);
      slot_add(r, 1, 0, READS_GO ? DB_MODE_RW : DB_MODE_RO, 0);
    }
  } else if (is("reads")) {
    sizes(r, 2, (1u << 20) / 8u);
    slot_add(r, 0, 0, DB_MODE_RO, 0);
    slot_add(r, 0, 1, DB_MODE_RO, 0);
    r->entries = r->landings = 2;
  } else if (is("mixed")) {
    r->edts = WRITTEN_GO ? 5u : 3u;
    sizes(r, WRITTEN_GO ? 4u : 2u, 600);
    slot_add(r, 1, 0, DB_MODE_RO, 0);
    slot_add(r, 1, 1, DB_MODE_RO, 0);
    slot_add(r, 2, 0, DB_MODE_RO, 7);
    r->entries = 3;
    r->landings = OWN_COPIES && home != GIVER ? 3u : 2u;
    if (WRITTEN_GO) {
      slot_add(r, 3, 2, DB_MODE_RW, 0);
      slot_add(r, 4, 3, DB_MODE_RW, 0);
      r->entries += 2u;
      r->landings += 2u * lands(r, DB_MODE_RW);
      r->moved = 2;
    }
  } else if (is("no_bytes")) {
    sizes(r, 2, 100);
    r->words[0] = 0;
    slot_add(r, 0, 0, DB_MODE_RO, 0);
    slot_add(r, 0, 1, DB_MODE_RO, 0);
    r->entries = 2;
    r->landings = 1;
    r = round_add(home);
    r->edts = 1;
    sizes(r, 1, 0);
    slot_add(r, 0, 0, DB_MODE_RO, 0);
  } else if (crosses()) {
    r->edts = 2;
    sizes(r, WRITTEN_GO ? 3u : 1u, 700);
    for (unsigned int e = 0; e < 2u; e++) {
      slot_add(r, e, 0, DB_MODE_RO, 0);
      if (WRITTEN_GO) {
        slot_add(r, e, 1u + e, DB_MODE_RW, 0);
      }
    }
  } else if (is("refused") || is("no_memory")) {
    for (unsigned int k = 0; k < 2u; k++) {
      sizes(r, WRITTEN_GO ? 4u : 3u, 300);
      for (unsigned int b = 0; b < 3u; b++) {
        slot_add(r, 0, b, DB_MODE_RO, 0);
      }
      r->entries = 3;
      if (WRITTEN_GO) {
        slot_add(r, 0, 3, DB_MODE_RW, 0);
        r->entries = 4;
      }
      if (k == 0u) {
        r->stays = true;
        r = round_add(home);
        r->edts = r->offers = 1;
      } else {
        r->landings = 3u + (WRITTEN_GO ? lands(r, DB_MODE_RW) : 0u);
        r->moved = WRITTEN_GO ? 1u : 0u;
      }
    }
  } else if (is("slots")) {
    sizes(r, WRITTEN_GO ? 2u : 1u, 512);
    slot_add(r, 0, 0, DB_MODE_RO, 0);
    slot_add(r, 0, 0, DB_MODE_RO, 5);
    slot_add(r, 0, 0, DB_MODE_RO, 511);
    r->entries = r->landings = 1;
    if (WRITTEN_GO) {
      slot_add(r, 0, 1, DB_MODE_RO, 3);
      slot_add(r, 0, 1, DB_MODE_RW, 0);
      r->entries++;
      r->landings += lands(r, DB_MODE_RW);
      r->moved = 1;
    }
  } else if (is("many")) {
    if (WRITTEN_GO) {
      sizes(r, BLOCKS, 9);
      for (unsigned int b = 0; b < BLOCKS; b++) {
        slot_add(r, 0, b, DB_MODE_RW, 0);
        r->landings += lands(r, DB_MODE_RW);
      }
      r->entries = r->moved = BLOCKS;
    } else {
      r->edts = 1;
      r->offers = 0;
      while (g_nrounds < 24u) {
        r = round_add(home);
        r->edts = 1;
      }
    }
  } else if (is("write") || is("end_moved")) {
    sizes(r, 2, 4096);
    slot_add(r, 0, 0, DB_MODE_RW, 0);
    slot_add(r, 0, 1, DB_MODE_RO, 0);
    r->entries = 2;
    r->landings = 1u + lands(r, DB_MODE_RW);
    r->moved = 1;
  } else if (is("queue")) {
    sizes(r, 2, 256);
    slot_add(r, 0, 0, DB_MODE_RW, 0);
    slot_add(r, 0, 1, DB_MODE_RW, 0);
    r->entries = r->landings = r->moved = 2;
  } else if (is("credit")) {
    for (unsigned int k = 0; k < 3u; k++) {
      if (k == 1u && !OWN_COPIES) {
        continue; /* a fetch brings no credit */
      }
      if (k != 0u) {
        r = round_add(home);
        r->edts = r->offers = 1;
      }
      r->variant = k;
      sizes(r, 1, 256);
      slot_add(r, 0, 0, DB_MODE_RW, 0);
      r->entries = r->landings = r->moved = 1;
    }
  } else if (is("destroy_after")) {
    sizes(r, 1, 256);
    slot_add(r, 0, 0, DB_MODE_RW, 0);
    r->entries = r->landings = r->moved = 1;
  } else { /* destroys, old_copy, right_here, late_bytes, gift_held, end_* */
    const bool two = is("destroys") || is("late_bytes") || is("end_landing") ||
                     is("end_pin");
    sizes(r, two ? 2u : 1u, 4096);
    /* Two written blocks where each has its bytes and its home's answer. */
    const bool first_written = is("late_bytes") && WRITTEN_GO && !OWN_COPIES &&
                               lands(r, DB_MODE_RW) != 0u;
    slot_add(r, 0, 0, first_written ? DB_MODE_RW : DB_MODE_RO, 0);
    r->entries = r->landings = 1;
    if (two) {
      const bool written = is("end_pin") || (is("late_bytes") && WRITTEN_GO &&
                                             lands(r, DB_MODE_RW) != 0u);
      slot_add(r, 0, 1, written ? DB_MODE_RW : DB_MODE_RO, 0);
      r->entries = r->landings = 2;
      r->moved = (written ? 1u : 0u) + (first_written ? 1u : 0u);
    }
    if (is("old_copy")) {
      r->edts = 2;
      slot_add(r, 1, 0, DB_MODE_RO, 0);
      r->entries = r->landings = 2;
    }
  }
}

/* The round homes of the mode: MOVED is a message only to another rank, and a
 * rank that reads the home's buffer in place holds no copy. */
static bool home_serves(unsigned int home) {
  if (is("end_pin")) {
    return home == TAKER;
  }
  if (home == TAKER) {
    return !is("queue") && !is("credit") && !is("destroy_after") &&
           !is("end_moved");
  }
  return !(home == GIVER && is("old_copy") && HOME_READS_IN_PLACE);
}

static void make_rounds(void) {
  const bool once = is("none") || is("bounds") || is("gift_held") ||
                    crosses() || strncmp(g_mode, "end_", 4) == 0 ||
                    (is("many") && !WRITTEN_GO);
  const unsigned int homes = g_ranks > 2u ? 3u : 2u;
  for (unsigned int h = 0; h < homes; h++) {
    if (home_serves(h) && !(once && g_nrounds != 0u)) {
      rounds_of(h);
    }
  }
  for (unsigned int i = 0; i < g_nrounds; i++) {
    if (!g_rounds[i].stays && g_rounds[i].go == 0u) {
      g_rounds[i].go = g_rounds[i].edts;
    }
  }
}

/* Who gives the round's EDT `edt`, and what a rank gives and takes. */
static unsigned int giver_of(unsigned int edt) {
  return is("both_ways") ? edt : GIVER;
}
static unsigned int gives(unsigned int rank) {
  return is("both_ways") ? (rank < 2u ? 1u : 0u) : rank == GIVER ? 2u : 0u;
}
static unsigned int takes(unsigned int rank) {
  return is("both_ways") ? (rank < 2u ? 1u : 0u)
                         : (rank == 1u || rank == 2u ? 1u : 0u);
}

static uint64_t pattern(unsigned int round, unsigned int block,
                        unsigned int i) {
  return ((uint64_t)(round + 1u) << 48) + ((uint64_t)(block + 1u) << 40) + i;
}

/* Every word of the block whose word `at` `ptr` points to. */
static void expect_words(const char *what, unsigned int round,
                         unsigned int block, unsigned int at, const void *ptr,
                         uint64_t more) {
  const unsigned int words = g_rounds[round].words[block];
  if (words == 0u) {
    expect(what, (uintptr_t)ptr, 0u);
    return;
  }
  if (ptr == NULL) {
    fail(what, 0u, 1u);
    return;
  }
  const uint64_t *w = (const uint64_t *)ptr - at;
  for (unsigned int i = 0; i < words; i++) {
    if (w[i] != pattern(round, block, i) + more) {
      fail(what, w[i], pattern(round, block, i) + more);
      return;
    }
  }
}

static bool writes(const struct round_s *r, unsigned int block) {
  for (unsigned int e = 0; e < r->edts; e++) {
    for (unsigned int s = 0; s < r->edt[e].slots; s++) {
      if (r->edt[e].slot[s].block == block &&
          r->edt[e].slot[s].mode == DB_MODE_RW) {
        return true;
      }
    }
  }
  return false;
}

/* ---- what the hooks of this rank count, from the round's begin ---- */

static word_t g_round;
static word_t g_ask;   /* to ask, once */
static word_t g_nones; /* rank 0's */
static word_t g_give;  /* the EDTs to take for the ask */
static word_t g_step[ARTS_MOVE_STEP_STARTED + 1];
static word_t g_landings;
static word_t g_entries;
static word_t g_refusals;
static word_t g_ran;     /* the moved EDTs that ran here */
static word_t g_started; /* right_here: the moved EDT reads */
static word_t g_wrote;   /* and the writer has written */
static word_t g_aside;   /* the messages put aside */
static word_t g_announces;
static word_t g_commits;
static word_t g_notices;
static word_t g_credit; /* of rank 1's descriptor, before the gift */
static word_t g_let_go; /* the answer may leave */
static word_t g_passes; /* of the named thread, with no ask out */
/* A count of the test's own on the first copy a moved EDT read. */
static arts_shared_ptr_t g_kept;
static uintptr_t g_deepest;
static uintptr_t g_highest;
static struct arts_msg_move_landing_s g_landing; /* late_bytes, on rank 0 */
/* create_late, end_landing, end_pin */
static struct arts_msg_edt_steal_take_packet_s g_took;
static struct arts_msg_move_landing_s g_took_landing;
static struct arts_msg_db_moved_answer_packet_s g_moved_answer;

static void round_begins(unsigned int round) {
  for (unsigned int i = 0; i <= ARTS_MOVE_STEP_STARTED; i++) {
    put(&g_step[i], 0u);
  }
  word_t *const counts[] = {&g_ask,     &g_nones,     &g_give,    &g_landings,
                            &g_entries, &g_refusals,  &g_ran,     &g_started,
                            &g_wrote,   &g_announces, &g_commits, &g_notices,
                            &g_credit,  &g_let_go};
  for (unsigned int i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
    put(counts[i], 0u);
  }
  put(&g_round, round);
}

static const struct round_s *now(void) { return &g_rounds[get(&g_round)]; }

static void moved(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);

static bool ask_hook(unsigned int *victim, unsigned int *want) {
  add(&g_passes);
  if (get(&g_ask) == 0u) {
    return false;
  }
  if (crosses()) {
    /* Again after each NONE, until a gift has come. */
    *victim = is("both_ways") ? 1u - arts_global_rank_id : GIVER;
    *want = 1u;
    return get(&g_step[ARTS_MOVE_STEP_INSTALLED]) == 0u;
  }
  put(&g_ask, 0u);
  *victim = GIVER;
  *want = ARTS_MOVE_EDTS_MAX;
  return true;
}

static void steal_step_hook(unsigned int step, arts_guid_t edt,
                            uint64_t value) {
  (void)edt;
  (void)value;
  if (step == ARTS_STEAL_STEP_NONE_SENT) {
    add(&g_nones);
  }
}

/* The EDTs of the round, which its opener saw queued. */
static unsigned int pick_hook(unsigned int asker, struct arts_edt_s **edts,
                              unsigned int most) {
  const unsigned int has = (unsigned int)get(&g_give);
  unsigned int want = has < most ? has : most;
  if (!crosses()) {
    expect("the asker", asker, TAKER);
  } else if (want > 1u) {
    want = 1u;
  }
  unsigned int n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    struct arts_edt_s *edt;
    while (n < want && (edt = (struct arts_edt_s *)arts_deque_pop_back(
                            arts_node_info.deque[t])) != NULL) {
      if (edt->func_ptr != moved) {
        fail("another EDT was queued", (uintptr_t)edt->func_ptr,
             (uintptr_t)moved);
      }
      edts[n++] = edt;
    }
  }
  expect("the EDTs taken for the ask", n, want);
  put(&g_give, crosses() ? has - n : 0u);
  return n;
}

static bool refuse_hook(arts_guid_t db, uint64_t size) {
  (void)db;
  (void)size;
  if (!now()->stays) {
    return false;
  }
  add(&g_refusals);
  return is("refused") && get(&g_refusals) == 2u;
}

/* How deep on the named thread's stack an EDT is installed, and an answer that
 * this rank gives itself is acted on. */
static void look_at_stack(unsigned int step) {
  if (arts_thread_info.role != ARTS_ROLE_PROGRESS ||
      arts_thread_info.group_pos != 0u ||
      step !=
          (WRITTEN_GO ? ARTS_MOVE_STEP_ANSWERED : ARTS_MOVE_STEP_INSTALLED) ||
      now()->home != (WRITTEN_GO ? TAKER : GIVER)) {
    return;
  }
  const uintptr_t here = (uintptr_t)__builtin_frame_address(0);
  g_deepest = g_deepest == 0u || here < g_deepest ? here : g_deepest;
  g_highest = here > g_highest ? here : g_highest;
  if (g_highest - g_deepest > 4096u) {
    fail("bytes of stack from one step to another", g_highest - g_deepest,
         4096u);
  }
}

static void answered(arts_guid_t db) {
#ifdef ARTS_VALIDITY_FLUSH
  if (is("credit") && now()->variant == 1u) {
    arts_shared_ptr_t h = arts_route_table_lookup_db(db);
    expect("the credit the rank had",
           atomic_load_explicit(
               &((struct arts_db_s *)arts_shared_get(h))->cache.flush_txid,
               memory_order_relaxed),
           get(&g_credit));
    arts_shared_release(&h);
  }
#else
  (void)db;
#endif
}

static void step_hook(unsigned int step, arts_guid_t object, uint64_t value) {
  if (is("many")) {
    look_at_stack(step);
  }
  if (step == ARTS_MOVE_STEP_TAKE_SENT) {
    put(&g_landings, value);
  } else if (step == ARTS_MOVE_STEP_ANSWERED) {
    answered(object);
  }
  add(&g_step[step]);
}

/* late_bytes: the giver sees no landing for the second block, and the taker is
 * told that its bytes come. */
static bool bytes_late(const struct arts_msg_header_s *packet) {
  if (packet->message_type == MSG_EDT_STEAL_TAKE) {
    struct arts_msg_move_landing_s *to =
        (struct arts_msg_move_landing_s
             *)(uintptr_t)((const struct arts_msg_edt_steal_take_packet_s *)
                               packet +
                           1);
    g_landing = to[1];
    to[1].txid = 0;
  } else if (packet->message_type == MSG_EDT_STEAL_GIVE) {
    const struct arts_msg_move_right_s *first =
        (const struct arts_msg_move_right_s
             *)((const struct arts_msg_edt_steal_give_packet_s *)packet + 1);
    struct arts_msg_move_right_s *second =
        (struct arts_msg_move_right_s *)((uintptr_t)(first + 1) +
                                         first->trailer_size);
    second->flags |= ARTS_MOVE_BYTES;
  }
  return false;
}

/* A block of the offer becomes larger than anything this rank can map. */
static void too_large(const struct arts_msg_header_s *packet) {
  struct arts_msg_move_block_s *block =
      (struct arts_msg_move_block_s
           *)(uintptr_t)((const struct arts_msg_edt_steal_offer_packet_s *)
                             packet +
                         1);
  block[1].size = NO_MEMORY;
}

static bool late_create(const struct arts_msg_header_s *packet) {
  if (packet->message_type == MSG_EDT_STEAL_TAKE) {
    g_took = *(const struct arts_msg_edt_steal_take_packet_s *)packet;
    g_took_landing =
        *(const struct arts_msg_move_landing_s
              *)((const struct arts_msg_edt_steal_take_packet_s *)packet + 1);
  } else if (packet->message_type == MSG_DB_MOVED_ANSWER) {
    g_moved_answer = *(const struct arts_msg_db_moved_answer_packet_s *)packet;
  } else {
    return false;
  }
  add(&g_aside);
  return true;
}

/* Which message a run ends with. */
static bool ends_with(unsigned int type) {
  return (is("end_offered") && type == MSG_EDT_STEAL_OFFER) ||
         ((is("end_taken") || is("end_landing") || is("end_pin")) &&
          type == MSG_EDT_STEAL_TAKE) ||
         (is("end_moved") && type == MSG_DB_MOVED);
}

static bool aside_hook(const struct arts_msg_header_s *packet) {
  const unsigned int type = packet->message_type;
  if (is("late_bytes")) {
    return bytes_late(packet);
  }
  if (is("create_late")) {
    return late_create(packet);
  }
  if (crosses()) {
    if (type != MSG_EDT_STEAL_TAKE || get(&g_let_go) != 0u) {
      return false;
    }
    add(&g_aside);
    return true;
  }
  if (type == MSG_EDT_STEAL_OFFER) {
    put(&g_entries,
        ((const struct arts_msg_edt_steal_offer_packet_s *)packet)->blocks);
    if (is("no_memory") && now()->stays) {
      too_large(packet);
    }
  } else if (type == MSG_EDT_STEAL_TAKE) {
    g_took = *(const struct arts_msg_edt_steal_take_packet_s *)packet;
  } else if (type == MSG_DB_FLUSH_ANNOUNCE && packet->rank == TAKER) {
    add(&g_announces);
  } else if (type == MSG_DB_FLUSH_COMMIT && packet->rank == TAKER) {
    add(&g_commits);
  } else if (type == MSG_DB_PUBLISH && packet->rank == TAKER) {
    add(((const struct arts_msg_publish_packet_s *)packet)->rdzv_txid == 0u
            ? &g_announces
            : &g_commits);
  } else if (type == MSG_DB_CACHE_DESTROY) {
    add(&g_notices);
  } else if (type == MSG_DB_MOVED_ANSWER && is("credit") &&
             now()->variant == 2u) {
    struct arts_msg_db_moved_answer_packet_s *a =
        (struct arts_msg_db_moved_answer_packet_s *)(uintptr_t)packet;
    memset(&a->credit, 0, sizeof(a->credit));
  }
  /* The first MOVED of a round of queue or destroy_after. */
  const bool holds = type == MSG_DB_MOVED &&
                     (is("queue") || is("destroy_after")) &&
                     get(&g_let_go) == 0u && get(&g_aside) == 0u;
  if (type == MSG_EDT_STEAL_GIVE && is("end_given")) {
    add(&g_aside); /* and it goes on, to the list, which keeps it */
  } else if (holds || ends_with(type)) {
    add(&g_aside);
    return true;
  }
  return false;
}

/* ---- helpers of the bodies ---- */

static arts_guid_t edt_on(unsigned int rank, arts_edt_t body, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          const arts_edt_dep_t *depv, arts_guid_t completion) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = rank;
  h.completion_event = completion;
  return arts_edt_create(body, paramc, paramv, depc, depv, &h);
}

static arts_guid_t latch(unsigned int count) {
  const arts_event_hint_t h = ARTS_EVENT_HINT_LATCH((int32_t)count);
  return arts_event_create(&h);
}

/* What is left of a latch homed here. */
static int32_t left(arts_guid_t event) {
  arts_shared_ptr_t h = arts_route_table_lookup_event(event);
  const struct arts_event_s *e =
      (const struct arts_event_s *)arts_shared_get(h);
  const uint64_t state =
      atomic_load_explicit(&e->simple.state, memory_order_acquire);
  arts_shared_release(&h);
  return (int32_t)(uint32_t)state;
}

/* Counts the latch down now, whatever the running EDT's queue holds. */
static void tell(arts_guid_t event) {
  arts_event_satisfy_slot_on(NULL, event, NULL_GUID,
                             ARTS_EVENT_LATCH_DECR_SLOT);
}

static uint64_t queued(void) {
  uint64_t n = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    n += arts_deque_length(arts_node_info.deque[t]);
  }
  return n;
}

/* The words every EDT of a round gets. */
enum {
  P_ROUND,
  P_EDT,
  P_RAN,
  P_EVENT,
  P_DONE,
  P_BLOCK,
  P_COUNT = P_BLOCK + BLOCKS
};

static void asks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  put(&g_ask, 1u);
}

/* ---- the EDT that goes ---- */

/* The count of the buffer a payload lies in. */
static arts_shared_ptr_t copy_of(void *ptr) {
#ifndef ARTS_CXL_DIRECT
  return ptr != NULL ? arts_db_buf_from_data(ptr)->cb : NULL;
#else
  (void)ptr;
  return NULL;
#endif
}

/* The buffer this rank's cache has of the block now, or NULL. */
static const void *cached(arts_guid_t db) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(db);
  if (h == NULL) {
    return NULL;
  }
  arts_shared_ptr_t b =
      arts_db_buf_acquire(&((struct arts_db_s *)arts_shared_get(h))->cache);
  const void *data =
      b != NULL ? ((const struct arts_db_buffer_s *)arts_shared_get(b))->data
                : NULL;
  arts_shared_release(&b);
  arts_shared_release(&h);
  return data;
}

/* What a slot of an EDT that came with its blocks holds here. */
static void expect_slot(const struct gone_s *me, uint32_t i,
                        const arts_edt_dep_t *dep) {
  const struct slot_s *s = &me->slot[i];
  const struct arts_dep_acq_s *rec = &arts_current_edt->dep_acq[i];
  expect("a slot's mode", dep->mode, s->mode);
  const uint32_t words = now()->words[s->block];
  const void *base =
      words != 0u ? (const void *)((const uint64_t *)dep->ptr - s->at) : NULL;
  expect("a slot's payload", (uintptr_t)rec->ptr, (uintptr_t)base);
  bool read_only = true;
  for (unsigned int k = 0; k < me->slots; k++) {
    if (me->slot[k].block == s->block && me->slot[k].mode == DB_MODE_RW) {
      read_only = false;
    }
  }
  expect("a read slot holds a copy of its own", rec->own_copy, read_only);
  if (read_only) {
    expect("the length a read slot has", rec->own_length,
           words * sizeof(uint64_t));
    arts_shared_ptr_t own = copy_of(rec->ptr);
    if (own != NULL && rec->ptr == cached(rec->start)) {
      fail("a read slot has the cache's buffer", (uintptr_t)rec->ptr, 0u);
    }
    if (own != NULL && g_kept == NULL) {
      /* Of one EDT that names the block in every slot, each has one count. */
      if (is("slots") && s->block == 0u) {
        expect("the counts on a copy", (uint64_t)arts_shared_debug_refs(own),
               3u);
      }
      g_kept = arts_shared_copy(own);
    }
    return;
  }
  arts_shared_ptr_t h = arts_route_table_lookup_db(rec->start);
  expect("a written slot's pin", (uintptr_t)rec->pin, (uintptr_t)h);
  if (now()->home == arts_global_rank_id) {
    expect("on the home a written slot holds the home's buffer",
           (uintptr_t)cached(rec->start), (uintptr_t)base);
  }
  arts_shared_release(&h);
}

/* The operations this EDT's queue has not retired. */
static uint64_t waiting(void) {
  struct arts_edt_queue_s *q = arts_current_edt->q;
  return q == NULL ? 0u
                   : q->appended - atomic_load_explicit(&q->retired,
                                                        memory_order_acquire);
}

static void moved(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  const unsigned int round = (unsigned int)paramv[P_ROUND];
  const struct round_s *r = &g_rounds[round];
  const struct gone_s *me = &r->edt[paramv[P_EDT]];
  const unsigned int here = arts_global_rank_id;
  const unsigned int from = giver_of((unsigned int)paramv[P_EDT]);
  const bool went = here != from;
  if (r->stays || me->wide > ARTS_EDT_GIFT_SLOTS_MAX) {
    expect("the rank an EDT that stays runs on", here, from);
  } else if (r->go == r->edts && takes(here) == 0u) {
    fail("the rank a moved EDT runs on", here, TAKER);
  }
  expect("its move byte", arts_current_edt->move,
         went ? ARTS_EDT_MOVE_GIVEN : 0u);
  expect("its slots", depc, me->wide != 0u ? me->wide : me->slots);
  /* The bytes it acquired: the later EDT of old_copy the new ones. */
  const uint64_t more = is("old_copy") && paramv[P_EDT] == 1u ? ADDED : 0u;
  for (uint32_t i = 0; i < me->slots; i++) {
    const struct slot_s *s = &me->slot[i];
    if (went) {
      expect_slot(me, i, &depv[i]);
    }
    expect_words("a block it holds", round, s->block, s->at, depv[i].ptr, more);
  }
  if (is("right_here")) {
    put(&g_started, 1u);
    WAIT_FOR(get(&g_wrote) != 0u, "the writer beside it");
    expect_words("the block after a write in place", round, 0, 0, depv[0].ptr,
                 0u);
  }
  for (uint32_t i = 0; i < me->slots; i++) {
    const struct slot_s *s = &me->slot[i];
    for (uint32_t w = 0; s->mode == DB_MODE_RW && w < r->words[s->block]; w++) {
      ((uint64_t *)depv[i].ptr)[w] += ADDED;
    }
  }
  if (is("write")) {
    arts_db_publish((arts_guid_t)paramv[P_BLOCK]);
  }
  if (is("destroys")) {
    arts_db_destroy((arts_guid_t)paramv[P_BLOCK]);
  }
  if (paramv[P_EVENT] != 0u) {
    arts_db_release((arts_guid_t)paramv[P_BLOCK]);
    arts_db_release((arts_guid_t)paramv[P_BLOCK + 1]);
    arts_event_satisfy_slot((arts_guid_t)paramv[P_EVENT], NULL_GUID,
                            ARTS_EVENT_LATCH_DECR_SLOT);
    /* The answer put aside and the satisfy behind it. */
    if (waiting() < 2u) {
      fail("operations that wait for the home", waiting(), 2u);
    }
  }
  add(&g_ran);
  tell((arts_guid_t)paramv[P_RAN]);
}

/* ---- the other EDTs of a round ---- */

static void round_opens(unsigned int round);

static void ends(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int next = (unsigned int)paramv[P_ROUND] + 1u;
  if (next < g_nrounds && arts_test_status() == 0) {
    round_opens(next);
    return;
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_move %s, %u rounds\n", g_mode, g_nrounds);
  }
  arts_shutdown();
}

/* What a round leaves on a rank, whatever it did there. */
static void leaves_nothing(const struct round_s *r, const uint64_t *paramv) {
  for (unsigned int b = 0; b < r->blocks; b++) {
    const arts_guid_t g = (arts_guid_t)paramv[P_BLOCK + b];
    arts_shared_ptr_t h = NULL;
    WAIT_FOR(
        (arts_shared_release(&h), (h = arts_route_table_lookup_db(g)) == NULL),
        "a destroyed block to leave this rank");
    arts_shared_release(&h);
  }
  if (g_kept != NULL) {
    expect("the counts left on a copy",
           (uint64_t)arts_shared_debug_refs(g_kept), 1u);
    arts_shared_release(&g_kept);
  }
  /* Every one that was queued here was taken from its deque, to run or to go.
   */
  uint32_t kind = 0;
  for (unsigned int t = 0; t < arts_node_info.total_thread_count; t++) {
    kind +=
        atomic_load_explicit(&arts_node_info.steal_rows[t].kinds->queued[KIND],
                             memory_order_relaxed);
  }
  expect("EDTs of the kind still counted in this rank's deques", kind, 0u);
}

/* On every rank, after the round's blocks were destroyed. */
static void cross_tally(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const struct round_s *r = &g_rounds[paramv[P_ROUND]];
  const unsigned int me = arts_global_rank_id;
  expect("offers", get(&g_step[ARTS_MOVE_STEP_OFFERED]), gives(me));
  expect("EDTs given", get(&g_step[ARTS_MOVE_STEP_GIVEN]), gives(me));
  expect("EDTs installed", get(&g_step[ARTS_MOVE_STEP_INSTALLED]), takes(me));
  expect("EDTs that ran here", get(&g_ran), takes(me));
  expect("answers of a home", get(&g_step[ARTS_MOVE_STEP_ANSWERED]),
         WRITTEN_GO ? takes(me) : 0u);
  expect("blocks the home heard of", get(&g_step[ARTS_MOVE_STEP_NAMED]),
         WRITTEN_GO && me == r->home ? 2u : 0u);
  leaves_nothing(r, paramv);
}

static void tally(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const struct round_s *r = &g_rounds[paramv[P_ROUND]];
  const unsigned int me = arts_global_rank_id;
  const unsigned int goes = r->go;
  expect("EDTs given", get(&g_step[ARTS_MOVE_STEP_GIVEN]),
         me == GIVER ? goes : 0u);
  expect("offers", get(&g_step[ARTS_MOVE_STEP_OFFERED]),
         me == GIVER ? r->offers : 0u);
  expect("EDTs opened again", get(&g_step[ARTS_MOVE_STEP_UNDONE]),
         me == GIVER && r->stays && r->offers != 0u ? r->edts : 0u);
  expect("asks answered with none", get(&g_nones),
         me == GIVER && r->stays ? 1u : 0u);
  expect("EDTs installed", get(&g_step[ARTS_MOVE_STEP_INSTALLED]),
         me == TAKER ? goes : 0u);
  expect("landings", get(&g_landings), me == TAKER ? r->landings : 0u);
  expect("answers of a home", get(&g_step[ARTS_MOVE_STEP_ANSWERED]),
         me == TAKER ? r->moved : 0u);
  expect("blocks the home heard of", get(&g_step[ARTS_MOVE_STEP_NAMED]),
         me == r->home ? r->moved : 0u);
  if (!is("late_bytes")) {
    expect("blocks offered", get(&g_entries), me == TAKER ? r->entries : 0u);
  }
  if (is("credit") && me == r->home) {
    expect("rank 1's write-backs that asked", get(&g_announces),
           r->variant == 2u ? 1u : 0u);
    expect("rank 1's write-backs", get(&g_commits), 1u);
  }
  expect("EDTs that ran here", get(&g_ran),
         me == TAKER   ? goes
         : me == GIVER ? r->edts - goes
                       : 0u);
  if (is("refused") || is("no_memory")) {
    expect("landings drawn for an offer that is refused", get(&g_refusals),
           me == TAKER && r->stays ? 2u : 0u);
  }
  leaves_nothing(r, paramv);
  if (is("destroy_after") && me == TAKER) {
    expect("notices of the destroy", get(&g_notices), 1u);
  }
}

/* depv: the end of the moved EDTs and of the round's others, then the blocks
 * the round leaves. */
static void closer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  const unsigned int round = (unsigned int)paramv[P_ROUND];
  const struct round_s *r = &g_rounds[round];
  const unsigned int first = is("destroys") ? 1u : 0u;
  for (uint32_t i = 1; i < depc; i++) {
    const unsigned int b = i - 1u + first;
    const bool changed = writes(r, b) || is("old_copy") || is("right_here");
    expect_words("a block after the round", round, b, 0, depv[i].ptr,
                 changed ? ADDED : 0u);
    arts_db_destroy(depv[i].guid);
  }
  const arts_guid_t all = latch(arts_global_rank_count);
  const arts_guid_t last = edt_on(GIVER, ends, 1, paramv, 1, NULL, NULL_GUID);
  arts_add_dependence(all, last, 0, DB_MODE_SCALAR);
  for (unsigned int k = 0; k < arts_global_rank_count; k++) {
    edt_on(k, crosses() ? cross_tally : tally, paramc, paramv, 0, NULL, all);
  }
}

/* old_copy, elsewhere than on rank 0; depv: the block, after the opener's
 * word. */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  uint64_t *w = (uint64_t *)depv[0].ptr;
  if (is("right_here")) {
    tell((arts_guid_t)paramv[P_EVENT]);
    WAIT_FOR(get(&g_started) != 0u, "the moved EDT to read");
  }
  for (unsigned int i = 0; i < g_rounds[paramv[P_ROUND]].words[0]; i++) {
    w[i] += ADDED;
  }
  put(&g_wrote, 1u);
}

/* depv: the block, and what it follows. */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const unsigned int round = (unsigned int)paramv[P_ROUND];
  expect_words("a block another EDT reads", round, 0, 0, depv[0].ptr,
               is("old_copy") ? ADDED : 0u);
#ifdef ARTS_VALIDITY_FLUSH
  if (!is("credit")) {
    return;
  }
  arts_shared_ptr_t h = arts_route_table_lookup_db(depv[0].guid);
  put(&g_credit,
      atomic_load_explicit(
          &((struct arts_db_s *)arts_shared_get(h))->cache.flush_txid,
          memory_order_acquire));
  arts_shared_release(&h);
  if (get(&g_credit) == 0u) {
    fail("the credit a fetch brings", 0u, 1u);
  }
#endif
}

/* queue: what follows the moved EDT's satisfy. */
static void follower(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  expect("the answer left before the satisfy", get(&g_let_go), 1u);
  for (uint32_t i = 1; i < depc; i++) {
    expect_words("a block the satisfy announced", (unsigned int)paramv[P_ROUND],
                 i - 1u, 0, depv[i].ptr, ADDED);
  }
}

static void lets_go(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* The EDT can have run before its MOVED is here. */
  WAIT_FOR(get(&g_aside) == 1u, "MOVED put aside");
  static unsigned int done;
  put(&g_let_go, 1u);
  put(&g_aside, 0u);
  arts_dispatch_let_go(done++);
}

/* late_bytes, on rank 1: the EDT has all it waits for but the bytes. */
static void looks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  WAIT_FOR(get(&g_step[ARTS_MOVE_STEP_STARTED]) == 1u, "the gift's install");
  arts_shared_ptr_t h = arts_route_table_lookup_edt((arts_guid_t)paramv[0]);
  if (h == NULL) {
    fail("the EDT is not on its new rank", 0u, 1u);
    return;
  }
  struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(h);
  /* The late block's slot and, where it gates, its home's answer. */
  const uint32_t owes = GATED && now()->moved != 0u ? 2u : 1u;
  WAIT_FOR(atomic_load_explicit(&edt->acquire_remaining,
                                memory_order_acquire) == owes,
           "all but the late bytes");
  expect("EDTs that ran without their bytes", get(&g_ran), 0u);
  /* The frame that installed the EDT filled its queue, and nothing has since.
   */
  expect("the records in its queue", edt->q != NULL ? edt->q->appended : 0u,
         GATED ? 0u : now()->moved);
  arts_shared_release(&h);
}

/* The round's EDT `e`, ready where it is made once its blocks are. */
static arts_guid_t make_gone(unsigned int round, unsigned int e,
                             const uint64_t *p) {
  const struct round_s *r = &g_rounds[round];
  const struct gone_s *me = &r->edt[e];
  arts_edt_dep_t dep[WIDE];
  for (unsigned int s = 0; s < WIDE; s++) {
    dep[s] = (arts_edt_dep_t){.guid = NULL_GUID, .mode = DB_MODE_SCALAR};
  }
  for (unsigned int s = 0; s < me->slots; s++) {
    const struct slot_s *slot = &me->slot[s];
    dep[s] = (arts_edt_dep_t){
        .guid = (arts_guid_t)(p[P_BLOCK + slot->block] + (8u * slot->at)),
        .mode = (arts_db_access_mode_t)slot->mode};
  }
  const uint32_t paramc = P_COUNT + r->more_words;
  uint64_t *q = (uint64_t *)arts_calloc(paramc, sizeof(uint64_t));
  memcpy(q, p, P_COUNT * sizeof(uint64_t));
  q[P_EDT] = e;
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  h.rank = arts_global_rank_id;
  h.id = KIND;
  h.completion_event = (arts_guid_t)p[P_DONE];
  const arts_guid_t edt = arts_edt_create(
      moved, paramc, q, me->wide != 0u ? me->wide : me->slots, dep, &h);
  arts_free(q);
  return edt;
}

static void before_give(unsigned int round, const uint64_t *p,
                        arts_guid_t others) {
  const struct round_s *r = &g_rounds[round];
  const unsigned int away = arts_global_rank_count > 2u ? 3u : TAKER;
  uint64_t q[P_COUNT];
  memcpy(q, p, sizeof(q));
  const arts_edt_dep_t reads = {.guid = (arts_guid_t)p[P_BLOCK],
                                .mode = DB_MODE_RO};
  const arts_edt_dep_t writes_it = {.guid = (arts_guid_t)p[P_BLOCK],
                                    .mode = DB_MODE_RW};
  if (is("old_copy")) {
    const arts_guid_t wrote = latch(1);
    const arts_guid_t seen = latch(1);
    const arts_edt_dep_t in[2] = {reads, {.mode = DB_MODE_NULL}};
    const arts_guid_t then = edt_on(TAKER, reader, P_COUNT, q, 2, in, seen);
    arts_add_dependence(wrote, then, 1, DB_MODE_SCALAR);
    edt_on(away, writer, P_COUNT, q, 1, &writes_it, wrote);
    WAIT_FOR(left(seen) <= 0, "the new bytes on rank 1");
    /* It names the worker this body keeps, so it is in no deque; it holds the
     * new bytes once it owes no account. */
    arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
    h.rank = GIVER;
    h.worker = 0u;
    h.completion_event = others;
    const arts_guid_t here = arts_edt_create(reader, P_COUNT, q, 1, &reads, &h);
    arts_shared_ptr_t held = arts_route_table_lookup_edt(here);
    struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(held);
    WAIT_FOR(atomic_load_explicit(&edt->acquire_remaining,
                                  memory_order_acquire) == 0u,
             "the new bytes on rank 0");
    arts_shared_release(&held);
    (void)make_gone(round, 1u, p);
    WAIT_FOR(queued() >= r->edts, "the EDT with the new bytes to be queued");
  } else if (is("right_here")) {
    const arts_guid_t holds = latch(1);
    q[P_EVENT] = (uint64_t)holds;
    edt_on(TAKER, writer, P_COUNT, q, 1, &writes_it, others);
    WAIT_FOR(left(holds) <= 0, "the writer on rank 1");
  } else if (is("credit") && r->variant == 1u) {
    const arts_guid_t seen = latch(1);
    edt_on(TAKER, reader, P_COUNT, q, 1, &reads, seen);
    WAIT_FOR(left(seen) <= 0, "the fetch on rank 1");
  }
}

static void late_put(uint64_t edt, unsigned int round) {
  const arts_guid_t looked = latch(1);
  edt_on(TAKER, looks, 1, &edt, 0, NULL, looked);
  WAIT_FOR(left(looked) <= 0, "rank 1 to have looked");
  const uint64_t bytes = g_rounds[round].words[1] * sizeof(uint64_t);
  uint64_t *src =
      (uint64_t *)arts_regpool_alloc_aligned(bytes, ARTS_CACHE_LINE_SIZE);
  for (unsigned int i = 0; i < g_rounds[round].words[1]; i++) {
    src[i] = pattern(round, 1, i);
  }
  arts_net_put_payload(TAKER, g_landing.addr, g_landing.key, g_landing.txid,
                       src, bytes, arts_regpool_free, src);
}

/* gift_held, on rank 1. */
static void not_here(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  expect("landings before the gift", get(&g_step[ARTS_MOVE_STEP_TAKE_SENT]),
         1u);
  expect("EDTs of a gift that is held", get(&g_step[ARTS_MOVE_STEP_INSTALLED]),
         0u);
}

/* end_landing and end_pin, on rank 1; paramv: the offer's first record, which
 * TAKE names.  Nothing touches the records between TAKE and GIVE. */
static void forgets(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  WAIT_FOR(get(&g_step[ARTS_MOVE_STEP_TAKE_SENT]) == 1u, "TAKE to be sent");
  struct arts_move_in_s *first = (struct arts_move_in_s *)(uintptr_t)paramv[0];
  const struct arts_move_in_s *second = first->next;
  expect("a landing of the record forgotten", second->landing != NULL,
         is("end_landing") || lands(now(), DB_MODE_RW) != 0u);
  expect("a pin of the record forgotten", second->db != NULL, is("end_pin"));
  first->next = NULL;
  arts_printf("PASS: edt_move %s\n", g_mode);
  arts_shutdown();
}

static unsigned int g_enders; /* rank 0's: the round's latch, whole */

static void after_give(const uint64_t *p, const struct round_s *r,
                       uint64_t edt) {
  const arts_guid_t ran = (arts_guid_t)p[P_RAN];
  if (is("late_bytes")) {
    late_put(edt, (unsigned int)p[P_ROUND]);
  } else if (is("gift_held")) {
    WAIT_FOR(arts_net_edt_steal_gifts_held() == 1u, "GIVE to be held");
    const arts_guid_t looked = latch(1);
    edt_on(TAKER, not_here, 0, NULL, 0, NULL, looked);
    WAIT_FOR(left(looked) <= 0, "rank 1 to have looked");
    arts_net_edt_steal_gift_hold_open();
  } else if (is("queue") || is("destroy_after")) {
    WAIT_FOR(left(ran) <= 0, "the moved EDT to have run");
    expect("ends of the moved EDT before the answer",
           (uint64_t)left((arts_guid_t)p[P_DONE]), g_enders);
    if (p[P_EVENT] != 0u) {
      expect("satisfies of it before the answer",
             (uint64_t)left((arts_guid_t)p[P_EVENT]), 1u);
    }
    if (r->home == GIVER) {
      lets_go(0, NULL, 0, NULL);
    } else {
      put(&g_let_go, 1u);
      edt_on(r->home, lets_go, 0, NULL, 0, NULL, NULL_GUID);
    }
  } else if (is("end_moved")) {
    if (GATED) {
      WAIT_FOR(get(&g_aside) == 1u, "MOVED put aside");
      expect("ends of an EDT whose home has not answered", (uint64_t)left(ran),
             1u);
    } else {
      WAIT_FOR(left(ran) <= 0, "the moved EDT to have run");
      WAIT_FOR(get(&g_aside) == 1u, "MOVED put aside");
    }
    arts_printf("PASS: edt_move %s\n", g_mode);
    arts_shutdown();
  }
}

/* The run ends with a message not acted on, on the rank that has it. */
static void ends_here(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_global_rank_id == TAKER) {
    put(&g_ask, 1u);
  }
  WAIT_FOR(get(&g_aside) != 0u, "the message the run ends with");
  arts_printf("PASS: edt_move %s\n", g_mode);
  arts_shutdown();
}

/* The round's last body, behind `p[P_DONE]`, and what it reads. */
static void make_closer(const struct round_s *r, const uint64_t *p) {
  const unsigned int first = is("destroys") ? 1u : 0u;
  const uint32_t blocks = r->blocks > first ? r->blocks - first : 0u;
  const arts_guid_t close =
      edt_on(GIVER, closer, P_COUNT, p, 1u + blocks, NULL, NULL_GUID);
  for (uint32_t i = 1; i <= blocks; i++) {
    arts_edt_satisfy_slot(close, i, (arts_guid_t)p[P_BLOCK + first + i - 1u],
                          DB_MODE_RO);
  }
  arts_add_dependence((arts_guid_t)p[P_DONE], close, 0, DB_MODE_SCALAR);
}

/* ---- both_ways, two_takers ---- */

/* The EDT's is the only hold here on the block it writes. */
static bool alone(arts_guid_t db) {
#if WORD_COUNTS
  arts_shared_ptr_t h = arts_route_table_lookup_db(db);
  const unsigned int w = atomic_load_explicit(
      &((struct arts_db_s *)arts_shared_get(h))->cache.writer_count,
      memory_order_acquire);
  arts_shared_release(&h);
  return arts_grant_sole(w);
#else
  (void)db;
  return true;
#endif
}

/* On each giver, whose one worker this body keeps until its EDTs are offered.
 */
static void cross_gives(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int me = arts_global_rank_id;
  for (unsigned int e = 0; e < 2u; e++) {
    if (giver_of(e) == me) {
      (void)make_gone((unsigned int)paramv[P_ROUND], e, paramv);
    }
  }
  WAIT_FOR(queued() >= gives(me), "the EDTs that go to be queued");
  if (WRITTEN_GO && is("both_ways")) {
    WAIT_FOR(alone((arts_guid_t)paramv[P_BLOCK + 1u + me]),
             "the grant that brought the block to let go of it");
  }
  put(&g_give, gives(me));
  put(&g_ask, takes(me));
  WAIT_FOR(get(&g_step[ARTS_MOVE_STEP_OFFERED]) == gives(me),
           "an offer for each taker");
}

/* Every offer is out: on each rank TAKE has come for its own and gone for the
 * other's, and no EDT has moved. */
static void cross_looks(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  const unsigned int me = arts_global_rank_id;
  WAIT_FOR(get(&g_aside) == gives(me), "TAKE for each of this rank's offers");
  WAIT_FOR(get(&g_step[ARTS_MOVE_STEP_TAKE_SENT]) == takes(me),
           "this rank's own TAKE");
  expect("EDTs given while the offers cross",
         get(&g_step[ARTS_MOVE_STEP_GIVEN]), 0u);
  expect("EDTs installed while the offers cross",
         get(&g_step[ARTS_MOVE_STEP_INSTALLED]), 0u);
}

static void cross_goes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  put(&g_let_go, 1u);
  for (unsigned int i = 0; i < gives(arts_global_rank_id); i++) {
    arts_dispatch_let_go(i);
  }
}

static void crosser(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const struct round_s *r = &g_rounds[paramv[P_ROUND]];
  const unsigned int givers = is("both_ways") ? 2u : 1u;
  const unsigned int in = is("both_ways") ? 2u : 3u; /* the ranks in it */
  uint64_t p[P_COUNT];
  memcpy(p, paramv, sizeof(p));
  p[P_DONE] = (uint64_t)latch(r->edts + givers);
  p[P_RAN] = (uint64_t)latch(r->edts);
  make_closer(r, p);
  const arts_guid_t offered = latch(givers);
  const arts_guid_t looked = latch(in);
  for (unsigned int k = 0; k < in; k++) {
    const arts_guid_t looks_at =
        edt_on(k, cross_looks, 0, NULL, 1, NULL, looked);
    arts_add_dependence(offered, looks_at, 0, DB_MODE_SCALAR);
    if (gives(k) != 0u) {
      const arts_guid_t goes =
          edt_on(k, cross_goes, 0, NULL, 1, NULL, (arts_guid_t)p[P_DONE]);
      arts_add_dependence(looked, goes, 0, DB_MODE_SCALAR);
      edt_on(k, cross_gives, P_COUNT, p, 0, NULL, offered);
    } else {
      edt_on(k, asks, 0, NULL, 0, NULL, NULL_GUID);
    }
  }
}

/* On rank 0, which has one worker: this body keeps it. */
static void opener(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  const unsigned int round = (unsigned int)paramv[P_ROUND];
  const struct round_s *r = &g_rounds[round];
  uint64_t p[P_COUNT];
  memcpy(p, paramv, sizeof(p));

  /* This EDT counts there until its last act. */
  g_enders = r->edts + 1u +
             (is("right_here") || is("queue") || is("old_copy") ? 1u : 0u);
  const arts_guid_t done = latch(g_enders);
  p[P_DONE] = (uint64_t)done;
  p[P_RAN] = (uint64_t)latch(r->edts);
  p[P_EVENT] = is("queue") ? (uint64_t)latch(1) : 0u;
  make_closer(r, p);
  if (is("queue")) {
    const arts_guid_t f = edt_on(GIVER, follower, paramc, p, 3, NULL, done);
    arts_edt_satisfy_slot(f, 1, (arts_guid_t)p[P_BLOCK], DB_MODE_RO);
    arts_edt_satisfy_slot(f, 2, (arts_guid_t)p[P_BLOCK + 1], DB_MODE_RO);
    arts_add_dependence((arts_guid_t)p[P_EVENT], f, 0, DB_MODE_SCALAR);
  }

  arts_guid_t last = NULL_GUID;
  const unsigned int at_first = is("old_copy") ? 1u : r->edts;
  for (unsigned int e = 0; e < at_first; e++) {
    last = make_gone(round, e, p);
  }
  WAIT_FOR(queued() >= at_first, "the EDTs that go to be queued");
  before_give(round, p, done);
  put(&g_give, r->edts);
  edt_on(TAKER, is("end_offered") || is("end_given") ? ends_here : asks, 0,
         NULL, 0, NULL, NULL_GUID);
  if (is("end_taken")) {
    ends_here(0, NULL, 0, NULL);
  }
  if (is("end_landing") || is("end_pin")) {
    WAIT_FOR(get(&g_aside) != 0u, "TAKE");
    const uint64_t take = g_took.take;
    edt_on(TAKER, forgets, 1, &take, 0, NULL, NULL_GUID);
    return;
  }
  const unsigned int until = is("end_offered") ? ARTS_MOVE_STEP_OFFERED
                             : r->stays        ? ARTS_MOVE_STEP_UNDONE
                                               : ARTS_MOVE_STEP_GIVEN;
  WAIT_FOR(is("held") || get(&g_step[until]) == (r->stays ? r->edts : r->go),
           "the gift to leave, or not");
  if (r->stays) {
    /* The EDTs come back to a deque, and this worker takes them after this. */
    WAIT_FOR(get(&g_nones) == 1u, "the ask to be answered");
  }
  after_give(p, r, (uint64_t)last);
  tell(done);
}

static void maker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const unsigned int round = (unsigned int)paramv[P_ROUND];
  const struct round_s *r = &g_rounds[round];
  uint64_t p[P_COUNT] = {0};
  p[P_ROUND] = round;
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = r->home;
  for (unsigned int b = 0; b < r->blocks; b++) {
    void *ptr = NULL;
    p[P_BLOCK + b] = (uint64_t)arts_db_create(
        &ptr, r->words[b] * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE, &h);
    for (unsigned int i = 0; i < r->words[b]; i++) {
      ((uint64_t *)ptr)[i] = pattern(round, b, i);
    }
    arts_db_release((arts_guid_t)p[P_BLOCK + b]);
  }
  const arts_guid_t open = edt_on(GIVER, crosses() ? crosser : opener, P_COUNT,
                                  p, 1, NULL, NULL_GUID);
  arts_add_dependence((arts_guid_t)paramv[1], open, 0, DB_MODE_SCALAR);
}

static void begins(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  round_begins((unsigned int)paramv[P_ROUND]);
}

static void round_opens(unsigned int round) {
  const arts_guid_t all = latch(arts_global_rank_count);
  const arts_guid_t made = latch(1);
  const uint64_t p[2] = {round, (uint64_t)made};
  const arts_guid_t m = edt_on(GIVER, maker, 2, p, 1, NULL, made);
  arts_add_dependence(all, m, 0, DB_MODE_SCALAR);
  for (unsigned int k = 0; k < arts_global_rank_count; k++) {
    edt_on(k, begins, 1, p, 0, NULL, all);
  }
}

/* ---- create_late ---- */

/* On a home that has not the block; paramv: the block, the kind parked. */
static void parked(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const ooo_kind_t kind = (ooo_kind_t)paramv[1];
  WAIT_FOR(arts_ooo_debug_parked((arts_guid_t)paramv[0], kind,
                                 kind == OOO_DB_PACKET ? MSG_DB_MOVED
                                                       : MSG_COUNT) == 1u,
           "the message to park under the block's name");
  /* The frame that parked it has ended, and answered nothing. */
  const uint64_t passes = get(&g_passes);
  WAIT_FOR(get(&g_passes) > passes + 2u, "the named thread to go on");
  expect("answers to an offer whose block is not here",
         get(&g_step[ARTS_MOVE_STEP_TAKE_SENT]), 0u);
}

static void main_create_late(void) {
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  const unsigned int away = arts_global_rank_count > 2u ? 2u : TAKER;
  void *none = NULL;
  h.rank = TAKER;
  const arts_guid_t offered =
      arts_db_create(&none, 4096, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &h);
  h.rank = away;
  const arts_guid_t told =
      arts_db_create(&none, 4096, ARTS_DB, ARTS_DB_PROP_NO_ACQUIRE, &h);
  expect("creates held", arts_net_db_creates_held(), 2u);

  struct {
    struct arts_msg_edt_steal_offer_packet_s offer;
    struct arts_msg_move_block_s block;
  } o = {.offer = {.offer = 77u, .edts = 1u, .blocks = 1u},
         .block = {.db = offered,
                   .size = 4096u,
                   .edt = 0u,
                   .mode = (uint32_t)DB_MODE_RW}};
  arts_fill_packet_header(&o.offer.header, sizeof(o), MSG_EDT_STEAL_OFFER);
  arts_transport_send_async(TAKER, (char *)&o, sizeof(o));
  struct arts_msg_db_moved_packet_s m = {
      .db_guid = told, .in = 99u, .from = TAKER, .number = 1u};
  arts_fill_packet_header(&m.header, sizeof(m), MSG_DB_MOVED);
  arts_transport_send_async((int)away, (char *)&m, sizeof(m));

  const arts_guid_t both = latch(2);
  const uint64_t p[2][2] = {{(uint64_t)offered, OOO_DB_MOVE_LAND},
                            {(uint64_t)told, OOO_DB_PACKET}};
  edt_on(TAKER, parked, 2, p[0], 0, NULL, both);
  edt_on(away, parked, 2, p[1], 0, NULL, both);
  WAIT_FOR(left(both) <= 0, "both messages to park");
  expect("answers before the creates", get(&g_aside), 0u);
  arts_net_db_create_hold_open();
  WAIT_FOR(get(&g_aside) == 2u, "both answers");
  expect("TAKE's offer", g_took.offer, 77u);
  expect("TAKE's blocks", g_took.blocks, 1u);
  if (g_took.take == 0u) {
    fail("the offer was refused", 0u, 1u);
  }
  expect("a landing on the block's home", g_took_landing.txid != 0u, GATED);
  expect("the record the home's answer names", g_moved_answer.in, 99u);
  /* Nobody has asked for this block yet, so a home of VAL and INV has no buffer
   * of it. */
  expect("the home's credit", g_moved_answer.credit.txid != 0u, OWN_COPIES);
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_move %s, 0 rounds\n", g_mode);
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (is("create_late")) {
    main_create_late();
  } else {
    round_opens(0);
  }
}

int main(int argc, char **argv) {
  if (argc != 3) {
    return 2;
  }
  g_mode = argv[1];
  g_ranks = (unsigned int)strtoul(argv[2], NULL, 10);
  make_rounds();
  arts_steal_ask_hook = ask_hook;
  arts_steal_step_hook = steal_step_hook;
  arts_steal_forced.keep_gifts = is("end_given");
  arts_move_pick_hook = pick_hook;
  arts_move_refuse_hook = refuse_hook;
  arts_move_step_hook = step_hook;
  arts_dispatch_aside_hook = aside_hook;
  return arts_rt(argc, argv);
}
