/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
******************************************************************************/

/* edt_create_depv — an EDT whose slots are given to its creation
 * (arts_edt_create's depv) sees the depv that the same EDT sees when it is
 * created with no slot given and each is satisfied afterwards.
 *
 * Every shape is built twice from one description, with the same checker body:
 * the slots the description gives are satisfied
 *   AFTER    the creation, by arts_edt_satisfy_slot;
 *   CREATED  by the creation.
 * The body holds each slot to what the description says it receives (the
 * word, the mode, a pointer exactly where a block was acquired, the bytes at
 * the address the word names) and returns a digest of its depv through its
 * completion event; a comparer takes the digests of a shape and requires them
 * equal.  Each form names blocks of its own with equal contents, so the
 * digest leaves a block's name out and takes its bytes in, and no two EDTs
 * hold one block for writing.
 *
 * A given entry is read by its mode alone, so the shapes give blocks by words
 * at odd offsets, and values that have the form of an event's and of an EDT's
 * GUID.  A slot the creation does not give is filled after it, in both forms
 * alike: by a satisfy, by an added dependence on a block, or by an event that
 * fires before its registration or after it.
 *
 * Each shape is homed on the creating rank, on the last rank and with no
 * placement preference, and its blocks on the creating rank and on the last.
 * Every checker and comparer is a member of one group; the finale runs when
 * the group has drained.
 *
 * Misuse, each on its own run, which must end with the runtime's error:
 *   twice   a slot its creation gave is satisfied again.  The second
 *           satisfaction counts, as any does, so the EDT's last satisfy finds
 *           nothing owed; which slot had two is not known to the runtime;
 *   mode N  an entry whose mode is N, none of the four, for an EDT of the
 *           last rank: the creating rank ends the run.
 *
 * And one program the count lets pass:
 *   again   of three slots one is given; it is satisfied again, in another
 *           mode, and one of the two others is satisfied.  The EDT was owed
 *           two satisfies and has had them, so it runs: the slot given holds
 *           the later word and mode, and the third slot holds nothing.  From
 *           then on the program owes the EDT nothing: a satisfy of the third
 *           slot would be one too many. */

#include "arts.h"

#include "../test_failure_status.h"

#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_SLOTS 64u
#define PV_FIXED 3u
#define PV_SLOT 4u
#define ZEROED 10u /* the shape whose array is all zeros */
#define BLOCK_BYTES 256u
#define INNER 18u /* an even word inside a block, at no 8-byte boundary */
#define ODD 37u   /* an odd one */

enum { AFTER, CREATED, FORMS };

typedef enum {
  GIVEN,         /* by the creation, in the form CREATED */
  LATER_SATISFY, /* the others after it, in both forms */
  LATER_DEPENDENCE,
  LATER_FIRED,           /* an event fired before the registration */
  LATER_PENDING,         /* and one fired after it */
  LATER_CHANNEL,         /* a channel that holds the word already */
  LATER_CHANNEL_PENDING, /* and one satisfied after the registration */
} fill_t;

typedef struct {
  arts_guid_t word; /* what the slot receives */
  arts_db_access_mode_t mode;
  fill_t fill;
  uint64_t bytes; /* the eight bytes at the word, where it names a block */
} want_t;

static bool names_block(const want_t *w) {
  return (w->mode == DB_MODE_RO || w->mode == DB_MODE_RW) &&
         w->word != NULL_GUID;
}

static uint64_t mix(uint64_t h, uint64_t v) {
  return (h ^ v) * 0x100000001b3ull;
}

/* paramv: [shape, form, n, then (word, mode, bytes, block) a slot] */
static void checker(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  unsigned int shape = (unsigned int)paramv[0];
  unsigned int form = (unsigned int)paramv[1];
  uint64_t h = 0xcbf29ce484222325ull;
  if (depc != (uint32_t)paramv[2] || paramc != PV_FIXED + PV_SLOT * depc) {
    arts_printf("FAIL: edt_create_depv: shape %u form %u runs with %u slot(s) "
                "and %u parameter(s), created with %lu slot(s)\n",
                shape, form, depc, paramc, (unsigned long)paramv[2]);
    arts_test_fail();
    return;
  }
  for (uint32_t i = 0; i < depc; i++) {
    const uint64_t *p = paramv + PV_FIXED + (size_t)PV_SLOT * i;
    bool block = p[3] != 0u;
    bool ok = (uint64_t)depv[i].guid == p[0] &&
              (uint64_t)depv[i].mode == p[1] && (depv[i].ptr != NULL) == block;
    uint64_t bytes = 0;
    if (ok && block) {
      memcpy(&bytes, depv[i].ptr, sizeof(bytes));
      ok = bytes == p[2];
    }
    if (!ok) {
      arts_printf("FAIL: edt_create_depv: shape %u form %u slot %u holds %lx "
                  "mode %u ptr %p bytes %lx, want %lx mode %lu %s bytes %lx\n",
                  shape, form, i, (unsigned long)depv[i].guid,
                  (unsigned int)depv[i].mode, depv[i].ptr, (unsigned long)bytes,
                  (unsigned long)p[0], (unsigned long)p[1],
                  block ? "with a pointer" : "with no pointer",
                  (unsigned long)p[2]);
      arts_test_fail();
    }
    h = mix(h, (uint64_t)depv[i].mode);
    h = mix(h, depv[i].ptr != NULL ? 1u : 0u);
    h = mix(h, block ? bytes : (uint64_t)depv[i].guid);
  }
  /* A write hold is one: its bytes may be written. */
  for (uint32_t i = 0; i < depc; i++) {
    if (depv[i].mode == DB_MODE_RW && depv[i].ptr != NULL) {
      memset(depv[i].ptr, 0, sizeof(uint64_t));
    }
  }
  arts_edt_set_result((arts_guid_t)h);
}

/* paramv: [shape]; depv: the digest of each form */
static void comparer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  for (uint32_t form = 1; form < depc; form++) {
    if (depv[form].guid != depv[0].guid) {
      arts_printf("FAIL: edt_create_depv: shape %u: form %u saw digest %lx, "
                  "form 0 %lx\n",
                  (unsigned int)paramv[0], form, (unsigned long)depv[form].guid,
                  (unsigned long)depv[0].guid);
      arts_test_fail();
    }
  }
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_create_depv\n");
  }
  arts_shutdown();
}

/* A block homed on `home` whose byte k is seed + k. */
static arts_guid_t make_block(unsigned int home, uint8_t seed) {
  void *addr = NULL;
  arts_guid_t g = arts_db_create(&addr, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                                 &(arts_db_hint_t){.rank = home});
  for (uint32_t k = 0; k < BLOCK_BYTES; k++) {
    ((uint8_t *)addr)[k] = (uint8_t)(seed + k);
  }
  arts_db_release(g);
  return g;
}

/* A slot that receives the word at `offset` of a block make_block made. */
static want_t block_slot(arts_guid_t block, uint8_t seed, uint32_t offset,
                         arts_db_access_mode_t mode, fill_t fill) {
  uint8_t b[sizeof(uint64_t)];
  for (uint32_t k = 0; k < sizeof(b); k++) {
    b[k] = (uint8_t)(seed + offset + k);
  }
  want_t w = {.word = block + (arts_guid_t)offset, .mode = mode, .fill = fill};
  memcpy(&w.bytes, b, sizeof(b));
  return w;
}

static want_t value_slot(uint64_t value, arts_db_access_mode_t mode,
                         fill_t fill) {
  return (want_t){.word = (arts_guid_t)value, .mode = mode, .fill = fill};
}

static arts_guid_t make_event(void) {
  arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
  eh.nb_deps = 1;
  return arts_event_create(&eh);
}

static void build(arts_guid_t group, arts_guid_t cmp, unsigned int shape,
                  unsigned int form, unsigned int rank, uint32_t n,
                  const want_t *w, bool array) {
  uint64_t pv[PV_FIXED + PV_SLOT * MAX_SLOTS];
  arts_edt_dep_t dep[MAX_SLOTS];
  pv[0] = shape;
  pv[1] = form;
  pv[2] = n;
  memset(dep, 0, sizeof(dep));
  for (uint32_t i = 0; i < n; i++) {
    uint64_t *p = pv + PV_FIXED + (size_t)PV_SLOT * i;
    p[0] = (uint64_t)w[i].word;
    p[1] = (uint64_t)w[i].mode;
    p[2] = w[i].bytes;
    p[3] = names_block(&w[i]) ? 1u : 0u;
    /* What the creation ignores is set to what would show if it did not,
     * but for the shape whose array stays zero. */
    if (w[i].fill == GIVEN) {
      dep[i] = (arts_edt_dep_t){
          .guid = w[i].word, .ptr = (void *)(uintptr_t)1, .mode = w[i].mode};
    } else if (shape % 100u != ZEROED) {
      dep[i] = (arts_edt_dep_t){.guid = (arts_guid_t)43,
                                .ptr = (void *)(uintptr_t)1,
                                .mode = DB_MODE_NULL};
    }
  }
  arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
  eh.auto_destroy = true;
  arts_guid_t done = arts_event_create(&eh);
  arts_add_dependence(done, cmp, form, DB_MODE_SCALAR);
  const arts_edt_hint_t hint = {.rank = rank,
                                .group = group,
                                .completion_event = done,
                                .worker = ARTS_HINT_ANY_WORKER};
  arts_guid_t edt =
      arts_edt_create(checker, PV_FIXED + PV_SLOT * n, pv, n,
                      form == CREATED && array ? dep : NULL, &hint);
  for (uint32_t i = 0; i < n; i++) {
    const fill_t f = w[i].fill;
    if (f == GIVEN) {
      if (form == AFTER) {
        arts_edt_satisfy_slot(edt, i, w[i].word, w[i].mode);
      }
    } else if (f == LATER_SATISFY) {
      arts_edt_satisfy_slot(edt, i, w[i].word, w[i].mode);
    } else if (f == LATER_DEPENDENCE) {
      arts_add_dependence(w[i].word, edt, i, w[i].mode);
    } else {
      arts_guid_t e = f == LATER_CHANNEL || f == LATER_CHANNEL_PENDING
                          ? arts_event_create(&ARTS_EVENT_HINT_CHANNEL)
                          : make_event();
      const bool first = f == LATER_FIRED || f == LATER_CHANNEL;
      if (first) {
        arts_event_satisfy(e, w[i].word);
      }
      arts_event_add_dependence_to_edt(e, edt, i, w[i].mode);
      if (!first) {
        arts_event_satisfy(e, w[i].word);
      }
    }
  }
}

#define DRAWN 14u /* the shapes described one by one */
#define SHAPES (DRAWN + 30u + 4u)

/* Every pattern of given and not given of 1 to 4 slots (30), then 33 slots of
 * which only the first, or only the last, is given, or is not. */
static uint32_t pattern(unsigned int s, unsigned int home, want_t *w) {
  static const fill_t k_later[3] = {LATER_SATISFY, LATER_PENDING, LATER_FIRED};
  uint64_t given;
  uint32_t n = 1;
  if (s < 30u) {
    for (; s >= 1u << n; n++) {
      s -= 1u << n;
    }
    given = s;
  } else {
    n = 33;
    s -= 30u;
    given = 1ull << (s % 2u == 0u ? 0u : n - 1u);
    given = s < 2u ? given : ~given;
  }
  for (uint32_t i = 0; i < n; i++) {
    const uint8_t seed = (uint8_t)(110u + i);
    const fill_t fill = (given >> i) & 1u ? GIVEN : k_later[(s + i) % 3u];
    switch (i % 8u) {
    case 0:
      w[i] = block_slot(make_block(home, seed), seed, ODD, DB_MODE_RO, fill);
      break;
    case 1:
      w[i] = value_slot(2u * (uint64_t)i + 1u, DB_MODE_SCALAR, fill);
      break;
    case 2:
      w[i] = block_slot(make_block(home, seed), seed, 0, DB_MODE_RW, fill);
      break;
    default:
      w[i] = value_slot(i == 3u ? 0u : i, DB_MODE_SCALAR, fill);
      break;
    }
  }
  return n;
}

/* An event's and an EDT's GUID, the same in every form. */
static arts_guid_t g_name[2];

/* Shape `s`, with blocks of the calling form's own, homed on `home`. */
static uint32_t describe(unsigned int s, unsigned int home, want_t *w,
                         bool *array) {
  *array = true;
  if (s >= DRAWN) {
    return pattern(s - DRAWN, home, w);
  }
  switch (s) {
  case 0: /* no slot, an array */
    return 0;
  case 1: /* no slot, no array */
    *array = false;
    return 0;
  case 2: /* every slot given, a word of each kind */
    w[0] = value_slot(0, DB_MODE_SCALAR, GIVEN);
    w[1] = value_slot(42, DB_MODE_SCALAR, GIVEN);
    w[2] = block_slot(make_block(home, 21), 21, 0, DB_MODE_RO, GIVEN);
    w[3] = block_slot(make_block(home, 22), 22, 0, DB_MODE_RW, GIVEN);
    return 4;
  case 3: /* NULL_GUID in every mode */
    w[0] = value_slot(0, DB_MODE_RO, GIVEN);
    w[1] = value_slot(0, DB_MODE_RW, GIVEN);
    w[2] = value_slot(0, DB_MODE_SCALAR, GIVEN);
    return 3;
  case 4: /* words inside a block, read and written: even, then odd */
    w[0] = block_slot(make_block(home, 41), 41, INNER, DB_MODE_RO, GIVEN);
    w[1] = block_slot(make_block(home, 42), 42, INNER, DB_MODE_RW, GIVEN);
    w[2] = block_slot(make_block(home, 43), 43, 1, DB_MODE_RO, GIVEN);
    w[3] = block_slot(make_block(home, 44), 44, 1, DB_MODE_RW, GIVEN);
    w[4] = block_slot(make_block(home, 45), 45, ODD, DB_MODE_RO, GIVEN);
    w[5] = block_slot(make_block(home, 46), 46, ODD, DB_MODE_RW, GIVEN);
    return 6;
  case 5: { /* one block in several slots, by several of its words */
    arts_guid_t b = make_block(home, 51);
    arts_guid_t c = make_block(home, 52);
    w[0] = block_slot(b, 51, 0, DB_MODE_RW, GIVEN);
    w[1] = block_slot(b, 51, ODD, DB_MODE_RO, GIVEN);
    w[2] = block_slot(c, 52, 1, DB_MODE_RO, GIVEN);
    w[3] = block_slot(c, 52, 0, DB_MODE_RO, GIVEN);
    return 4;
  }
  case 6: { /* values with the form of another object's word */
    static const uint64_t k_word[4] = {43, 0x000F0E0D0C0B0A09ull, UINT64_MAX,
                                       UINT64_MAX - 1u};
    for (uint32_t i = 0; i < 4u; i++) {
      w[i] = value_slot(k_word[i], DB_MODE_SCALAR, GIVEN);
    }
    w[4] = value_slot((uint64_t)g_name[0], DB_MODE_SCALAR, GIVEN);
    w[5] = value_slot((uint64_t)g_name[1], DB_MODE_SCALAR, GIVEN);
    return 6;
  }
  case 7: /* given slots beside slots filled later in each way */
    w[0] = block_slot(make_block(home, 61), 61, ODD, DB_MODE_RO, GIVEN);
    w[1] = value_slot(7, DB_MODE_SCALAR, LATER_SATISFY);
    w[2] = value_slot(9, DB_MODE_SCALAR, LATER_PENDING);
    w[3] =
        block_slot(make_block(home, 62), 62, 0, DB_MODE_RW, LATER_DEPENDENCE);
    w[4] = value_slot(0, DB_MODE_SCALAR, GIVEN);
    w[5] = block_slot(make_block(home, 63), 63, ODD, DB_MODE_RO, LATER_SATISFY);
    return 6;
  case 8: /* events on slots not given, in every mode, fired before and after */
    w[0] = value_slot(11, DB_MODE_SCALAR, LATER_FIRED);
    w[1] = value_slot(0, DB_MODE_SCALAR, LATER_PENDING);
    w[2] = block_slot(make_block(home, 71), 71, 0, DB_MODE_RO, LATER_FIRED);
    w[3] = block_slot(make_block(home, 72), 72, 0, DB_MODE_RO, LATER_PENDING);
    w[4] = block_slot(make_block(home, 73), 73, 0, DB_MODE_RW, LATER_FIRED);
    w[5] = block_slot(make_block(home, 74), 74, ODD, DB_MODE_RW, LATER_PENDING);
    w[6] = value_slot(13, DB_MODE_SCALAR, LATER_CHANNEL);
    w[7] = block_slot(make_block(home, 75), 75, 0, DB_MODE_RO,
                      LATER_CHANNEL_PENDING);
    w[8] = value_slot(14, DB_MODE_SCALAR, GIVEN);
    return 9;
  case 9:      /* no slot given, by an array */
  case ZEROED: /* the same, by an array of zeros */
    w[0] = value_slot(5, DB_MODE_SCALAR, LATER_SATISFY);
    w[1] =
        block_slot(make_block(home, 81), 81, 0, DB_MODE_RO, LATER_DEPENDENCE);
    return 2;
  case 11: /* no array */
    *array = false;
    w[0] = value_slot(6, DB_MODE_SCALAR, LATER_SATISFY);
    return 1;
  case 12: /* every other slot given */
    for (uint32_t i = 0; i < 40u; i++) {
      w[i] = value_slot(2u * (uint64_t)i + 1u, DB_MODE_SCALAR,
                        i % 2u == 0u ? GIVEN : LATER_SATISFY);
    }
    return 40;
  default: { /* the most slots, and the largest image */
    arts_guid_t b = make_block(home, 101);
    for (uint32_t i = 0; i < MAX_SLOTS; i++) {
      w[i] = i % 3u == 0u ? block_slot(b, 101, i, DB_MODE_RO, GIVEN)
                          : value_slot(i, DB_MODE_SCALAR, GIVEN);
    }
    return MAX_SLOTS;
  }
  }
}

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static _Atomic(int) g_done;

/* Holds the EDT live until the run ends, so a satisfy too many finds it. */
static void stays_live(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  uint64_t deadline = now_ns() + 20ull * 1000000000ull;
  while (!atomic_load_explicit(&g_done, memory_order_acquire) &&
         now_ns() < deadline) {
    sched_yield();
  }
}

/* A misuse let through reaches the shutdown and ends with status 0. */
static void misuse(const char *mode, arts_db_access_mode_t number,
                   unsigned int rank) {
  const arts_edt_hint_t hint = {.rank = rank, .worker = ARTS_HINT_ANY_WORKER};
  arts_edt_dep_t dep[2] = {{.guid = NULL_GUID, .mode = DB_MODE_SCALAR}};
  if (strcmp(mode, "twice") == 0) {
    arts_guid_t e = arts_edt_create(stays_live, 0, NULL, 2, dep, &hint);
    arts_edt_satisfy_slot(e, 0, NULL_GUID, DB_MODE_SCALAR);
    arts_edt_satisfy_slot(e, 1, NULL_GUID, DB_MODE_SCALAR);
  } else {
    dep[1] = (arts_edt_dep_t){.guid = (arts_guid_t)42, .mode = number};
    (void)arts_edt_create(stays_live, 0, NULL, 2, dep, &hint);
    arts_printf("FAIL: edt_create_depv: a mode of %u was taken\n",
                (unsigned int)number);
    arts_shutdown();
    return;
  }
  if (arts_get_total_ranks() == 1u) {
    atomic_store_explicit(&g_done, 1, memory_order_release);
    arts_shutdown();
  }
}

/* paramv: the block's word */
static void again(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  if (depc != 3u || (uint64_t)depv[0].guid != paramv[0] ||
      depv[0].mode != DB_MODE_RO || depv[0].ptr == NULL ||
      *(const uint8_t *)depv[0].ptr != (uint8_t)(9u + ODD) ||
      depv[1].guid != (arts_guid_t)8 || depv[1].mode != DB_MODE_SCALAR ||
      depv[2].guid != NULL_GUID || depv[2].ptr != NULL ||
      depv[2].mode != DB_MODE_NULL) {
    arts_printf("FAIL: edt_create_depv again: slot 0 holds %lx mode %u, slot 2 "
                "%lx mode %u\n",
                (unsigned long)depv[0].guid, (unsigned int)depv[0].mode,
                (unsigned long)depv[2].guid, (unsigned int)depv[2].mode);
    arts_test_fail();
  } else {
    arts_printf("PASS: edt_create_depv again\n");
  }
  arts_shutdown();
}

static void run_again(unsigned int rank) {
  const uint64_t word =
      (uint64_t)make_block(arts_get_current_rank(), 9) + (uint64_t)ODD;
  const arts_edt_dep_t dep[3] = {
      {.guid = (arts_guid_t)4, .mode = DB_MODE_SCALAR}};
  arts_guid_t e = arts_edt_create(
      again, 1, &word, 3, dep,
      &(arts_edt_hint_t){.rank = rank, .worker = ARTS_HINT_ANY_WORKER});
  arts_edt_satisfy_slot(e, 0, (arts_guid_t)word, DB_MODE_RO);
  arts_edt_satisfy_slot(e, 1, (arts_guid_t)8, DB_MODE_SCALAR);
}

static void run_shapes(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t group = (arts_guid_t)paramv[0];
  unsigned int self = arts_get_current_rank();
  unsigned int last = arts_get_total_ranks() - 1u;
  const unsigned int homes[3] = {self, last, ARTS_HINT_ANY_RANK};
  g_name[0] = arts_guid_reserve(ARTS_GUID_EVENT, last);
  g_name[1] = arts_guid_reserve(ARTS_GUID_EDT, last);
  for (unsigned int c = 0; c < 6u; c++) {
    for (unsigned int s = 0; s < SHAPES; s++) {
      uint64_t id = (uint64_t)(c * 100u + s);
      arts_guid_t cmp = arts_edt_create(
          comparer, 1, &id, FORMS, NULL,
          &(arts_edt_hint_t){
              .rank = self, .group = group, .worker = ARTS_HINT_ANY_WORKER});
      for (unsigned int form = 0; form < FORMS; form++) {
        want_t w[MAX_SLOTS];
        bool array;
        uint32_t n = describe(s, c < 3u ? self : last, w, &array);
        build(group, cmp, (unsigned int)id, form, homes[c % 3u], n, w, array);
      }
    }
  }
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int self = arts_get_current_rank();
  int argc = (int)paramv[0];
  char **argv = (char **)(uintptr_t)paramv[1];
  if (argc > 1) {
    const unsigned int last = arts_get_total_ranks() - 1u;
    if (strcmp(argv[1], "again") == 0) {
      run_again(last);
    } else {
      misuse(argv[1],
             (arts_db_access_mode_t)(argc > 2 ? strtoul(argv[2], NULL, 10) : 0),
             last);
    }
    return;
  }

  /* The shapes are built by an EDT of its own, whose completion releases the
   * group's opening count: its releases may leave its later operations queued
   * behind its body. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  arts_guid_t f = arts_edt_create(
      finale, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){.rank = self, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_add_dependence_to_edt(group, f, 0, DB_MODE_SCALAR);
  uint64_t g = (uint64_t)group;
  /* run_shapes names this rank's group in its hints, which only an EDT of this
   * rank may: a named worker keeps it here. */
  arts_edt_create(
      run_shapes, 1, &g, 0, NULL,
      &(arts_edt_hint_t){.rank = self, .completion_event = group, .worker = 0});
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
