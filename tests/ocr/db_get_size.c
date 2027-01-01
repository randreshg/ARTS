/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_db_get_size says the length a block was created with, to an EDT that
 * holds the block, by any of the block's words.
 *
 * Without an argument: for every length below (zero, small ones around a
 * 64-byte granule, the three around a size class's bound, one past 1 MiB) and
 * every home in {rank 0, the last rank}, one after another from rank 0:
 *   - the creator, on rank 0, through its create's hold, before and after
 *     arts_db_publish and arts_db_downgrade_release;
 *   - an EDT on rank 0 and one on the last rank, in DB_MODE_RW and then in
 *     DB_MODE_RO, holding the block by its start and by a word inside it;
 *   - on three ranks or more, an EDT on rank 1, which is neither the creator's
 *     rank nor the home, in DB_MODE_RO and then in DB_MODE_RW;
 *   - an EDT on rank 0 in DB_MODE_RO and one on the last rank in DB_MODE_RW,
 *     whose one slot holds the block by a word inside it;
 *   - a block created with ARTS_DB_PROP_NO_ACQUIRE, a new one each time: its
 *     first holder, in DB_MODE_RO or DB_MODE_RW, on its home and on another
 *     rank.
 * Every stage starts from the completion of the one before it, so the writers
 * of a block are ordered and the end leaves nothing undone.
 *
 * With an argument the program makes one call that ends the run:
 *   no_edt         a block's word, from main(), which runs no EDT;
 *   null           NULL_GUID;
 *   event          an event's GUID;
 *   not_held       a block homed here that the EDT never acquired;
 *   other          a second block, by an EDT that holds a first one it created;
 *   other_slot     a second block, by an EDT whose slot holds a first one;
 *   released       the creator's hold, after arts_db_release;
 *   destroyed      the creator's hold, after arts_db_destroy;
 *   slot_released  a slot's hold, after arts_db_release;
 *   scalar         the block's word given in DB_MODE_SCALAR, which holds
 *                  nothing;
 *   remote         a block homed on rank 0, by an EDT on the last rank that
 *                  does not hold it;
 * and, in a Debug build, whose check of a block's word ends the run:
 *   past_end       the word at the length of a block the EDT created;
 *   beyond         the last word of the class's stride, past the length, of a
 *                  block a slot holds;
 *   zero_past      the word after the start of a block of size zero.
 */
#include "arts.h"

#include "../test_failure_status.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NAME "db_get_size"

#define FAIL(...)                                                              \
  do {                                                                         \
    printf("FAIL: " NAME " " __VA_ARGS__);                                     \
    printf("\n");                                                              \
    arts_test_fail();                                                          \
  } while (0)

/* A class's bound, with the lengths on either side of it. */
#define BOUND ARTS_DB_BOUND_OF_HINT((3u << 5) | 7u)

static const uint64_t g_len[] = {
    0, 1, 63, 64, 65, BOUND - 1u, BOUND, BOUND + 1u, (UINT64_C(1) << 20) + 1u};
#define NLEN (sizeof(g_len) / sizeof(g_len[0]))

/* The uses of a made block, in order: the rank (0 the creator's, 1 the third
 * one, 2 the last), the mode, and whether the one slot holds an inner word. */
static const struct {
  unsigned who;
  arts_db_access_mode_t mode;
  unsigned inner;
} g_use[] = {{0, DB_MODE_RW, 0}, {0, DB_MODE_RO, 0}, {2, DB_MODE_RW, 0},
             {2, DB_MODE_RO, 0}, {1, DB_MODE_RO, 0}, {1, DB_MODE_RW, 0},
             {0, DB_MODE_RO, 1}, {2, DB_MODE_RW, 1}};
#define NUSE (sizeof(g_use) / sizeof(g_use[0]))

/* The steps of a case: MAKE, the uses of the made block, then for each of the
 * four first-holder variants a NO_ACQUIRE block made and used. */
#define STEP_USE 1u
#define STEP_BARE (STEP_USE + NUSE)
#define NSTEP (STEP_BARE + 8u)

/* The block's size is `len` by its start and by words inside it. */
static void size_ok(arts_guid_t start, uint64_t len, const char *who) {
  const uint64_t off[3] = {0, len / 2u, len == 0 ? 0 : len - 1u};
  for (unsigned i = 0; i < 3u; i++) {
    uint64_t got = arts_db_get_size(start + (arts_guid_t)off[i]);
    if (got != len) {
      FAIL("%s: rank %u: the word at byte %llu of a block of %llu bytes says "
           "%llu",
           who, arts_get_current_rank(), (unsigned long long)off[i],
           (unsigned long long)len, (unsigned long long)got);
    }
  }
}

static arts_guid_t make(unsigned home, uint64_t len, uint16_t flags) {
  arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
  h.rank = home;
  void *p = NULL;
  arts_guid_t g = arts_db_create(&p, len, ARTS_DB, flags, &h);
  if (g == NULL_GUID) {
    FAIL("the create of %llu bytes homed on rank %u returned no block",
         (unsigned long long)len, home);
  }
  return g;
}

/* paramv: the home, the length, the create's flags. */
static void maker_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  uint64_t len = paramv[1];
  uint16_t flags = (uint16_t)paramv[2];
  arts_guid_t g = make((unsigned)paramv[0], len, flags);
  if (g == NULL_GUID) {
    return;
  }
  if (flags != ARTS_DB_PROP_NO_ACQUIRE) {
    size_ok(g, len, "creator");
    arts_db_publish(g);
    size_ok(g, len, "creator after publish");
    arts_db_downgrade_release(g);
    size_ok(g, len, "creator after downgrade");
  }
  arts_edt_set_result(g);
}

/* paramv: the block's start, the length.  depv: the block in one mode, by its
 * start and by a word inside it, or by a word inside it alone. */
static void user_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)paramv[0];
  uint64_t len = paramv[1];
  arts_db_access_mode_t mode = depv[0].mode;
  size_ok(g, len, mode == DB_MODE_RW ? "rw holder" : "ro holder");
  if (mode == DB_MODE_RW) {
    arts_db_publish(g);
    size_ok(g, len, "rw holder after publish");
    arts_db_downgrade_release(g);
    size_ok(g, len, "rw holder after downgrade");
  }
}

static void k_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]);

/* Creates `f` on `rank`; its completion event starts the continuation of the
 * case at `step`, handing it `g`, or in its slot the stage's result. */
static arts_guid_t stage(arts_edt_t f, unsigned rank, uint32_t paramc,
                         const uint64_t *paramv, uint32_t depc, uint64_t idx,
                         uint64_t step, arts_guid_t g) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
  eh.auto_destroy = true;
  arts_guid_t e = arts_event_create(&eh);
  uint64_t kp[3] = {idx, step, (uint64_t)g};
  arts_guid_t k = arts_edt_create(
      k_edt, 3, kp, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(e, k, 0, DB_MODE_SCALAR);
  return arts_edt_create(f, paramc, paramv, depc, NULL,
                         &(arts_edt_hint_t){.rank = rank,
                                            .completion_event = e,
                                            .worker = ARTS_HINT_ANY_WORKER});
}

/* `inner`: one slot, which holds the block by a word inside it (the start
 * where the block has no other word). */
static void use(arts_guid_t g, uint64_t len, unsigned rank,
                arts_db_access_mode_t mode, unsigned inner, uint64_t idx,
                uint64_t step) {
  uint64_t pv[2] = {(uint64_t)g, len};
  uint32_t nslot = inner ? 1u : 2u;
  arts_guid_t e = stage(user_edt, rank, 2, pv, nslot, idx, step, g);
  arts_guid_t last = g + (arts_guid_t)(len == 0 ? 0 : len - 1u);
  if (inner) {
    arts_edt_satisfy_slot(e, 0, last, mode);
  } else {
    arts_edt_satisfy_slot(e, 0, g, mode);
    arts_edt_satisfy_slot(e, 1, last, mode);
  }
}

/* Runs step `step` of case `idx` on the block `g`; the case is (length, home).
 */
static void run_step(uint64_t idx, uint64_t step, arts_guid_t g) {
  unsigned ranks = arts_get_total_ranks();
  if (step == NSTEP) {
    idx++;
    step = 0;
  }
  if (idx == 2u * NLEN) {
    if (arts_test_status() == 0) {
      printf("PASS: " NAME "\n");
    }
    arts_shutdown();
    return;
  }
  uint64_t len = g_len[idx / 2u];
  unsigned home = (idx % 2u) == 0 ? 0u : ranks - 1u;
  if (step == 0) {
    uint64_t pv[3] = {home, len, ARTS_DB_PROP_NONE};
    (void)stage(maker_edt, 0, 3, pv, 0, idx, step + 1u, NULL_GUID);
  } else if (step < STEP_BARE) {
    unsigned v = (unsigned)(step - STEP_USE);
    if (g_use[v].who == 1u && ranks < 3u) {
      run_step(idx, step + 1u, g);
      return;
    }
    unsigned rank = g_use[v].who == 0u   ? 0u
                    : g_use[v].who == 1u ? 1u
                                         : ranks - 1u;
    use(g, len, rank, g_use[v].mode, g_use[v].inner, idx, step + 1u);
  } else {
    unsigned v = (unsigned)(step - STEP_BARE) / 2u;
    if (((step - STEP_BARE) % 2u) == 0) {
      /* The block of the step before is done with. */
      arts_db_destroy(g);
      uint64_t pv[3] = {home, len, ARTS_DB_PROP_NO_ACQUIRE};
      (void)stage(maker_edt, 0, 3, pv, 0, idx, step + 1u, NULL_GUID);
    } else {
      unsigned rank = v < 2u ? home : (home + 1u) % ranks;
      use(g, len, rank, (v % 2u) == 0 ? DB_MODE_RO : DB_MODE_RW, 0, idx,
          step + 1u);
    }
  }
}

/* paramv: the case, the step, the block's start, or NULL_GUID where the ended
 * stage made the block and handed it on as its result. */
static void k_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  arts_guid_t g = (arts_guid_t)paramv[2];
  if (g == NULL_GUID) {
    g = depv[0].guid;
  }
  uint64_t idx = paramv[0], step = paramv[1];
  if (step == NSTEP) {
    arts_db_destroy(g);
  }
  run_step(idx, step, g);
}

/* ---- the refused calls ------------------------------------------------- */

static void ask(arts_guid_t g) {
  uint64_t got = arts_db_get_size(g);
  FAIL("a call for a block that is not held returned %llu",
       (unsigned long long)got);
  arts_shutdown();
}

/* paramv: the word to ask for, whether to release the slot first. */
static void refused_slot_edt(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  if (paramv[1] != 0) {
    arts_db_release((arts_guid_t)paramv[0]);
  }
  ask((arts_guid_t)paramv[0]);
}

/* paramv: the word to ask for, which the EDT's one slot does not hold by its
 * block, or names past its length. */
static void refused_held_edt(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  ask((arts_guid_t)paramv[0]);
}

static void refused(const char *how) {
  const uint64_t len = 100;
  if (strcmp(how, "null") == 0) {
    ask(NULL_GUID);
  } else if (strcmp(how, "event") == 0) {
    arts_event_hint_t eh = ARTS_EVENT_HINT_LATCH(1);
    ask(arts_event_create(&eh));
  } else if (strcmp(how, "not_held") == 0) {
    ask(make(0, len, ARTS_DB_PROP_NO_ACQUIRE));
  } else if (strcmp(how, "other") == 0) {
    (void)make(0, len, ARTS_DB_PROP_NONE);
    ask(make(0, len, ARTS_DB_PROP_NO_ACQUIRE));
  } else if (strcmp(how, "other_slot") == 0 || strcmp(how, "beyond") == 0) {
    arts_guid_t held = make(0, len, ARTS_DB_PROP_NO_ACQUIRE);
    uint64_t word = strcmp(how, "beyond") == 0
                        ? (uint64_t)held + arts_db_stride(held) - 1u
                        : (uint64_t)make(0, len, ARTS_DB_PROP_NO_ACQUIRE);
    arts_guid_t e = arts_edt_create(
        refused_held_edt, 1, &word, 1, NULL,
        &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
    arts_edt_satisfy_slot(e, 0, held, DB_MODE_RO);
  } else if (strcmp(how, "past_end") == 0) {
    ask(make(0, len, ARTS_DB_PROP_NONE) + (arts_guid_t)len);
  } else if (strcmp(how, "zero_past") == 0) {
    ask(make(0, 0, ARTS_DB_PROP_NONE) + 1);
  } else if (strcmp(how, "released") == 0) {
    arts_guid_t g = make(0, len, ARTS_DB_PROP_NONE);
    arts_db_release(g);
    ask(g);
  } else if (strcmp(how, "destroyed") == 0) {
    arts_guid_t g = make(0, len, ARTS_DB_PROP_NONE);
    arts_db_destroy(g);
    ask(g);
  } else {
    unsigned rank =
        strcmp(how, "remote") == 0 ? arts_get_total_ranks() - 1u : 0u;
    arts_guid_t g = make(0, len, ARTS_DB_PROP_NO_ACQUIRE);
    uint64_t pv[2] = {(uint64_t)g, strcmp(how, "slot_released") == 0};
    arts_guid_t e = arts_edt_create(
        refused_slot_edt, 2, pv, 1, NULL,
        &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
    if (strcmp(how, "slot_released") == 0) {
      arts_edt_satisfy_slot(e, 0, g, DB_MODE_RO);
    } else if (strcmp(how, "scalar") == 0) {
      arts_edt_satisfy_slot(e, 0, g, DB_MODE_SCALAR);
    } else if (strcmp(how, "remote") == 0) {
      arts_edt_satisfy_slot(e, 0, NULL_GUID, DB_MODE_SCALAR);
    } else {
      FAIL("unknown case %s", how);
      arts_shutdown();
    }
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  char **argv = (char **)(uintptr_t)paramv[1];
  if (paramv[0] > 1) {
    refused(argv[1]);
  } else {
    run_step(0, 0, NULL_GUID);
  }
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "no_edt") == 0) {
    /* Rank 0, class 1, position 64: a block's start by its form. */
    uint64_t got = arts_db_get_size(
        (arts_guid_t)((UINT64_C(1) << ARTS_WORD_RANK_SHIFT) |
                      (UINT64_C(1) << ARTS_WORD_CLASS_SHIFT) | 64u));
    printf("FAIL: " NAME " a call outside any EDT returned %llu\n",
           (unsigned long long)got);
    return 1;
  }
  return arts_rt(argc, argv);
}
