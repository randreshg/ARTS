/* SPDX-License-Identifier: Apache-2.0
 *
 * An EDT that holds many blocks gives them up one by one in its body, in any
 * order, and hands each on at once.
 *
 * A round is one holder EDT.  It holds D blocks, 1, 2, 14 or 56, homed in turn
 * on every rank; every other rank read them before, so that giving one up has
 * copies to retire.  Every fourth is held for reading only.  With `alias` each
 * block is named by two or three slots, by different words, and an alias lies
 * before its owner as often as behind it.  With `created` the holder also
 * creates a block for each one it was given.  It acts on its blocks in slot
 * order, in reverse and shuffled, created ones between the given ones, in one
 * of these ways:
 *   release     release each
 *   pub_rel     publish one, write it again, release it
 *   pubs_rels   publish and write again every block, then release each
 *   down_rel    downgrade every block, then release each
 *   sync_rel    publish one, announce it in the next one held for writing
 *               (arts_db_sync_before_store), write that one, release it while
 *               the announcement may still wait, then the first
 *   twice       release each, and then again the same one and the one before
 *   half        release every second one, half of the others after a publish,
 *               and leave the rest to the EDT's end
 *
 * Behind each release the holder creates the block's reader, on a rank that
 * changes with the block, with the block given: the reader must find the bytes
 * the holder wrote last.  The readers of what the end releases start behind the
 * holder's completion.  Each call must change the slots of the block it names
 * and no other: released slots read NULL_GUID, a null pointer and DB_MODE_NULL,
 * downgraded ones DB_MODE_RO, all others what they were.
 *
 * Every write acquisition of a block is ordered before every other acquisition
 * of it that follows, so the program is valid under CDAG.  The end follows the
 * completion of every EDT that gives a block up.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define NAME "db_release_orders"
#define WORDS 16u
#define SZ (WORDS * sizeof(uint64_t))
#define MAX_D 56u
#define MAX_HELD (2u * MAX_D)
#define MAX_SLOTS (1u + 3u * MAX_D)
#define WORD_OFFSET 8u

enum kind_e {
  RELEASE,
  PUB_REL,
  PUBS_RELS,
  DOWN_REL,
  SYNC_REL,
  TWICE,
  HALF,
  KINDS
};
static const char *const kind_name[KINDS] = {
    "release", "pub_rel", "pubs_rels", "down_rel", "sync_rel", "twice", "half"};
enum order_e { SLOTS, REVERSE, SHUFFLED, ORDERS };
static const char *const order_name[ORDERS] = {"slots", "reverse", "shuffled"};
static const uint32_t counts[] = {1u, 2u, 14u, MAX_D};
#define COUNTS (sizeof(counts) / sizeof(counts[0]))
#define ROUNDS ((uint32_t)(COUNTS * ORDERS * 4u * KINDS))

struct round_s {
  uint32_t n; /* the round's number */
  uint32_t d;
  enum order_e order;
  bool alias;
  bool created;
  enum kind_e kind;
};

static struct round_s round_of(uint32_t n) {
  struct round_s r = {.n = n};
  r.kind = (enum kind_e)(n % KINDS);
  n /= KINDS;
  r.alias = (n & 1u) != 0u;
  r.created = (n & 2u) != 0u;
  n /= 4u;
  r.order = (enum order_e)(n % ORDERS);
  r.d = counts[n / ORDERS];
  return r;
}

static void complain(const struct round_s *r, const char *what, uint32_t at) {
  printf("FAIL: " NAME " round %u (%s, %u blocks, %s%s%s): %s %u\n", r->n,
         kind_name[r->kind], r->d, order_name[r->order],
         r->alias ? ", alias" : "", r->created ? ", created" : "", what, at);
  arts_test_fail();
}

/* The words of item `item` of round `n` after its `gen`-th writing. */
static uint64_t word_of(uint32_t n, uint32_t item, uint32_t gen, uint32_t j) {
  return ((uint64_t)n << 40) | ((uint64_t)item << 24) | ((uint64_t)gen << 16) |
         j;
}

static void fill(uint64_t *p, uint32_t n, uint32_t item, uint32_t gen) {
  for (uint32_t j = 0; j < WORDS; j++) {
    p[j] = word_of(n, item, gen, j);
  }
}

static bool holds(const uint64_t *p, uint32_t n, uint32_t item, uint32_t gen) {
  for (uint32_t j = 0; j < WORDS; j++) {
    if (p == NULL || p[j] != word_of(n, item, gen, j)) {
      return false;
    }
  }
  return true;
}

static bool read_only_block(uint32_t i) { return i % 4u == 3u; }

/* paramv: round, item, the writing expected, whether to destroy the block. */
static void reader_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  struct round_s r = round_of((uint32_t)paramv[0]);
  if (!holds((const uint64_t *)depv[0].ptr, r.n, (uint32_t)paramv[1],
             (uint32_t)paramv[2])) {
    complain(&r, "a reader finds other bytes than were written last in item",
             (uint32_t)paramv[1]);
  }
  if (paramv[3] != 0u) {
    arts_db_destroy(depv[0].guid);
  }
}

/* One block the holder holds. */
struct item_s {
  arts_guid_t word; /* what the calls name it by */
  arts_guid_t start;
  uint64_t *p;
  uint32_t id;  /* the given ones 0 .. D-1, the created ones behind them */
  uint32_t gen; /* its last writing */
  bool created;
  bool writable;
};

/* What the holder's slots must read. */
struct slots_s {
  arts_edt_dep_t *depv;
  arts_edt_dep_t want[MAX_SLOTS];
  uint32_t depc;
};

static void slots_check(const struct round_s *r, const struct slots_s *s) {
  for (uint32_t i = 0; i < s->depc; i++) {
    if (s->depv[i].guid != s->want[i].guid ||
        s->depv[i].ptr != s->want[i].ptr ||
        s->depv[i].mode != s->want[i].mode) {
      complain(r, "a call left the wrong value in slot", i);
      s->depv[i] = s->want[i];
    }
  }
}

static void slots_change(struct slots_s *s, const struct item_s *it,
                         bool released) {
  for (uint32_t i = 1; i < s->depc; i++) {
    if (s->want[i].guid == NULL_GUID ||
        arts_db_start(s->want[i].guid) != it->start) {
      continue;
    }
    if (released) {
      s->want[i] = (arts_edt_dep_t){
          .guid = NULL_GUID, .ptr = NULL, .mode = DB_MODE_NULL};
    } else {
      s->want[i].mode = DB_MODE_RO;
    }
  }
}

struct holder_s {
  struct round_s r;
  struct slots_s slots;
  arts_guid_t read; /* counts the readers */
  arts_guid_t over; /* the holder's completion */
};

static void release_item(struct holder_s *h, const struct item_s *it) {
  arts_db_release(it->word);
  slots_change(&h->slots, it, true);
  slots_check(&h->r, &h->slots);
}

static void write_again(const struct holder_s *h, struct item_s *it) {
  if (it->writable) {
    fill(it->p, h->r.n, it->id, ++it->gen);
  }
}

/* `late`: the block is released by the holder's end. */
static void create_reader(const struct holder_s *h, const struct item_s *it,
                          bool late) {
  const unsigned int ranks = arts_get_total_ranks();
  uint64_t params[4] = {h->r.n, it->id, it->gen, it->created ? 1u : 0u};
  arts_edt_dep_t given[2] = {
      {.guid = it->start, .ptr = NULL, .mode = DB_MODE_RO},
      {.guid = NULL_GUID, .ptr = NULL, .mode = DB_MODE_NULL}};
  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  hint.rank = (arts_get_current_rank() + 1u + it->id) % ranks;
  hint.completion_event = h->read; /* the group is the holder's */
  arts_guid_t e =
      arts_edt_create(reader_edt, 4, params, late ? 2u : 1u, given, &hint);
  if (late) {
    arts_add_dependence(h->over, e, 1, DB_MODE_SCALAR);
  }
}

static void release_and_hand_on(struct holder_s *h, const struct item_s *it) {
  release_item(h, it);
  create_reader(h, it, false);
}

/* A hold kept by a publish or a downgrade says its block's length, by the word
 * the calls name it by and by another. */
static void length_check(const struct holder_s *h, const struct item_s *it) {
  if (arts_db_get_size(it->word) != SZ ||
      arts_db_get_size(it->start + (arts_guid_t)(2u * WORD_OFFSET)) != SZ) {
    complain(&h->r, "the wrong length of item", it->id);
  }
}

static void publish_item(struct holder_s *h, const struct item_s *it) {
  arts_db_publish(it->word);
  length_check(h, it);
  slots_check(&h->r, &h->slots);
}

static void act(struct holder_s *h, struct item_s *const *seq, uint32_t m) {
  switch (h->r.kind) {
  case RELEASE:
    for (uint32_t k = 0; k < m; k++) {
      release_and_hand_on(h, seq[k]);
    }
    return;
  case PUB_REL:
    for (uint32_t k = 0; k < m; k++) {
      publish_item(h, seq[k]);
      write_again(h, seq[k]);
      release_and_hand_on(h, seq[k]);
    }
    return;
  case PUBS_RELS:
    for (uint32_t k = 0; k < m; k++) {
      publish_item(h, seq[k]);
      write_again(h, seq[k]);
    }
    for (uint32_t k = 0; k < m; k++) {
      release_and_hand_on(h, seq[k]);
    }
    return;
  case DOWN_REL:
    for (uint32_t k = 0; k < m; k++) {
      arts_db_downgrade_release(seq[k]->word);
      slots_change(&h->slots, seq[k], false);
      length_check(h, seq[k]);
      slots_check(&h->r, &h->slots);
    }
    for (uint32_t k = 0; k < m; k++) {
      if (!holds(seq[k]->p, h->r.n, seq[k]->id, seq[k]->gen)) {
        complain(&h->r, "the holder reads other bytes in downgraded item",
                 seq[k]->id);
      }
      release_and_hand_on(h, seq[k]);
    }
    return;
  case SYNC_REL:
    for (uint32_t k = 0; k < m; k++) {
      publish_item(h, seq[k]);
      uint32_t next = k + 1u;
      while (next < m && !seq[next]->writable) {
        release_and_hand_on(h, seq[next++]);
      }
      if (next < m) {
        arts_db_sync_before_store(seq[next]->word);
        write_again(h, seq[next]);
        release_and_hand_on(h, seq[next]);
      }
      release_and_hand_on(h, seq[k]);
      k = next;
    }
    return;
  case TWICE:
    for (uint32_t k = 0; k < m; k++) {
      release_item(h, seq[k]);
      arts_db_release(seq[k]->word);
      if (k != 0u) {
        arts_db_release(seq[k - 1u]->word);
      }
      slots_check(&h->r, &h->slots);
    }
    /* A created block's reader destroys it, so no later call names it. */
    for (uint32_t k = 0; k < m; k++) {
      create_reader(h, seq[k], false);
    }
    return;
  case HALF:
    for (uint32_t k = 0; k < m; k++) {
      if (k % 2u == 0u) {
        release_and_hand_on(h, seq[k]);
        continue;
      }
      if (k % 4u == 1u) {
        publish_item(h, seq[k]);
        write_again(h, seq[k]);
      }
      create_reader(h, seq[k], true);
    }
    return;
  default:
    return;
  }
}

/* paramv: round, the readers' latch, the holder's completion.
 * depv[0]: the earlier readers are through. */
static void holder_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  struct holder_s h = {.r = round_of((uint32_t)paramv[0]),
                       .read = (arts_guid_t)paramv[1],
                       .over = (arts_guid_t)paramv[2]};
  const struct round_s *r = &h.r;
  struct item_s item[MAX_HELD];
  struct item_s *seq[MAX_HELD];
  uint32_t m = 0;
  h.slots.depv = depv;
  h.slots.depc = depc;
  for (uint32_t i = 0; i < depc; i++) {
    h.slots.want[i] = depv[i];
  }

  for (uint32_t i = 0; i < r->d; i++) {
    /* With `alias` the round's second D slots name each block's start. */
    const arts_edt_dep_t *own = &depv[1u + i + (r->alias ? r->d : 0u)];
    struct item_s *it = &item[m];
    seq[m++] = it;
    *it = (struct item_s){
        .start = own->guid,
        .word = own->guid + (arts_guid_t)(i % 2u != 0u ? WORD_OFFSET : 0u),
        .p = (uint64_t *)own->ptr,
        .id = i,
        .writable = !read_only_block(i)};
    if (!holds(it->p, r->n, i, 0)) {
      complain(r, "the holder finds other bytes than were set up in item", i);
      arts_shutdown();
      return;
    }
    if (r->created) {
      it = &item[m];
      seq[m++] = it;
      arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
      dh.rank = (arts_get_current_rank() + i) % arts_get_total_ranks();
      void *p = NULL;
      arts_guid_t g = arts_db_create(&p, SZ, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
      *it = (struct item_s){.start = g,
                            .word = g,
                            .p = (uint64_t *)p,
                            .id = r->d + i,
                            .created = true,
                            .writable = true};
    }
  }
  for (uint32_t k = 0; k < m; k++) {
    write_again(&h, seq[k]);
  }

  if (r->order == REVERSE) {
    for (uint32_t a = 0, b = m - 1u; a < b; a++, b--) {
      struct item_s *t = seq[a];
      seq[a] = seq[b];
      seq[b] = t;
    }
  } else if (r->order == SHUFFLED) {
    uint64_t x = 0x9E3779B97F4A7C15u ^ r->n;
    for (uint32_t a = m; a > 1u; a--) {
      x = x * 6364136223846793005u + 1442695040888963407u;
      const uint32_t b = (uint32_t)((x >> 33) % a);
      struct item_s *t = seq[a - 1u];
      seq[a - 1u] = seq[b];
      seq[b] = t;
    }
  }
  act(&h, seq, m);
}

static void early_reader_edt(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  struct round_s r = round_of((uint32_t)paramv[0]);
  for (uint32_t i = 0; i < depc; i++) {
    if (!holds((const uint64_t *)depv[i].ptr, r.n, i, 0)) {
      complain(&r, "an early reader finds other bytes than were set up in item",
               i);
    }
  }
}

/* paramv: the blocks given to the holder. */
static void destroyer_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)depc;
  (void)depv;
  for (uint32_t i = 0; i < paramc; i++) {
    arts_db_destroy((arts_guid_t)paramv[i]);
  }
}

static void finale_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  printf("PASS: " NAME "\n");
  arts_shutdown();
}

static arts_guid_t latch(unsigned int count) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(count);
  return arts_event_create(&h);
}

static void setup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]);

/* The round `n`, or the end, whose EDT waits in `before` slots. */
static arts_guid_t create_round(uint32_t n, uint32_t before) {
  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  hint.rank = 0u;
  if (n == ROUNDS) {
    return arts_edt_create(finale_edt, 0, NULL, before, NULL, &hint);
  }
  hint.completion_event = latch(1);
  uint64_t params[2] = {n, (uint64_t)hint.completion_event};
  return arts_edt_create(setup_edt, 2, params, before, NULL, &hint);
}

/* paramv: round, this EDT's completion.  Runs on rank 0, the home of the
 * events it makes. */
static void setup_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const struct round_s r = round_of((uint32_t)paramv[0]);
  const unsigned int ranks = arts_get_total_ranks();
  const unsigned int home = r.n % ranks; /* the holder's rank */
  arts_guid_t db[MAX_D];
  uint64_t names[MAX_D];
  for (uint32_t i = 0; i < r.d; i++) {
    arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
    dh.rank = i % ranks;
    void *p = NULL;
    db[i] = arts_db_create(&p, SZ, ARTS_DB, ARTS_DB_PROP_NONE, &dh);
    names[i] = (uint64_t)db[i];
    fill((uint64_t *)p, r.n, i, 0);
    arts_db_release(db[i]);
  }

  arts_guid_t group = latch(1);
  arts_guid_t seen = latch(ranks);
  arts_guid_t read = latch(r.created ? 2u * r.d : r.d);
  arts_guid_t over = latch(1);
  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  hint.group = group;

  hint.completion_event = seen;
  arts_edt_dep_t given[MAX_SLOTS];
  for (uint32_t i = 0; i < r.d; i++) {
    given[i] = (arts_edt_dep_t){.guid = db[i], .ptr = NULL, .mode = DB_MODE_RO};
  }
  uint64_t round = r.n;
  for (unsigned int k = 0; k < ranks; k++) {
    if (k != home) {
      hint.rank = k;
      (void)arts_edt_create(early_reader_edt, 1, &round, r.d, given, &hint);
    }
  }
  arts_event_satisfy(seen, NULL_GUID);

  /* Slot 0 waits.  With `alias`, behind it: a read of each block by a later
   * word, the block itself, and for every other block once more a read or a
   * write. */
  uint32_t slots = 0;
  given[slots++] =
      (arts_edt_dep_t){.guid = NULL_GUID, .ptr = NULL, .mode = DB_MODE_NULL};
  for (uint32_t i = 0; r.alias && i < r.d; i++) {
    given[slots++] =
        (arts_edt_dep_t){.guid = db[i] + (arts_guid_t)WORD_OFFSET,
                         .ptr = NULL,
                         .mode = i % 4u == 1u ? DB_MODE_RW : DB_MODE_RO};
  }
  for (uint32_t i = 0; i < r.d; i++) {
    given[slots++] =
        (arts_edt_dep_t){.guid = db[i],
                         .ptr = NULL,
                         .mode = read_only_block(i) ? DB_MODE_RO : DB_MODE_RW};
  }
  for (uint32_t i = 0; r.alias && i < r.d; i += 2u) {
    given[slots++] =
        (arts_edt_dep_t){.guid = db[i] + (arts_guid_t)(2u * WORD_OFFSET),
                         .ptr = NULL,
                         .mode = i % 4u == 0u ? DB_MODE_RW : DB_MODE_RO};
  }
  uint64_t params[3] = {r.n, (uint64_t)read, (uint64_t)over};
  hint.rank = home;
  hint.completion_event = over;
  arts_guid_t holder =
      arts_edt_create(holder_edt, 3, params, slots, given, &hint);
  arts_add_dependence(seen, holder, 0, DB_MODE_SCALAR);

  hint.rank = ranks - 1u;
  hint.completion_event = NULL_GUID;
  arts_guid_t destroyer =
      arts_edt_create(destroyer_edt, r.d, names, 2, NULL, &hint);
  arts_add_dependence(read, destroyer, 0, DB_MODE_SCALAR);
  arts_add_dependence(over, destroyer, 1, DB_MODE_SCALAR);

  arts_guid_t next = create_round(r.n + 1u, 2);
  arts_add_dependence(group, next, 0, DB_MODE_SCALAR);
  arts_add_dependence((arts_guid_t)paramv[1], next, 1, DB_MODE_SCALAR);
  arts_event_satisfy(group, NULL_GUID);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  (void)create_round(0, 0);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
