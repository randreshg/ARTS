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

/// @file db_alias_dedup_remote.c
/// @brief One EDT naming one block in several slots acquires it once, on the
///        block's home and away from it.
///
/// One EDT acquires each distinct block ONCE: a later slot naming a block an
/// earlier slot of the same EDT already secured is an alias on that single
/// acquisition — one coherence acquire, one release.  On the block's home the
/// rank's own copy is the answer to every way of asking for it, so the rule
/// shows only in the accounting: a second acquisition would wait behind the
/// EDT's own hold, and a release that dropped the one hold twice would let the
/// next writer in early or never.  Off the home it is also visible in the
/// bytes: two copies of one block inside one EDT mean two write-backs, and the
/// copy the EDT never wrote through can be the one that lands last, so the
/// EDT's whole write disappears with no error anywhere.  What every arm owes is
/// that the HOME sees the aliased write, and that the block is grantable to the
/// next writer afterwards.
///
/// Whatever modes the slots ask for, they carry the SAME pointer: the engine
/// classifies an EDT's whole dependence vector before anything fires, so one
/// block is one acquisition on every arm and every other slot naming it is
/// handed that acquisition's payload.  A store through the write slot is
/// therefore readable through the read ones with no ordering in between.
///
/// The one acquisition an EDT gets for a block carries the STRONGEST mode any
/// of its slots asks for, so a write slot owns it whatever its index.  Let a
/// read own it instead and the EDT's stores go out through a read release:
/// nothing is exclusive, and on an arm whose release is what carries the bytes
/// home they are dropped outright.  The EDTs state it: two write slots,
/// read-then-write, read-write-read, two read slots, a mid-body release of a
/// block named in a read slot between two write slots (it releases the owner
/// and retires every alias with it, so the slots hold nothing any more, the
/// epilogue finds nothing left and the hold falls exactly once), the same of a
/// block of size zero, whose every slot has no pointer, and a mid-body release
/// that must release the WRITE acquisition and not the read slot that names the
/// same block.  Every phase but the two reads' is a write turn, so each one
/// also shows the previous phase left the block grantable.
///
/// Two more EDTs, one of few slots and one of many, name each of several
/// blocks in three slots far apart, by three of its words and in the modes
/// RO+RW+RO, RO+RW+RW and RO+RO+RO, one more block once, and hold between them
/// value slots whose values are the blocks' own words.  The blocks' homes
/// alternate, so an EDT has blocks of its own rank's among the others.  Their
/// write slots come in the reverse of the blocks' creation, so where a protocol
/// takes writes in the order of the names, and names ascend as blocks are made,
/// that order is not the slots'.
///
/// The phases are event-ordered rather than left to the runtime, so the test
/// states the same thing under every memory model.

#include "arts.h"
#include "../test_failure_status.h"

#include <stdbool.h>
#include <stdint.h>

#define MAGIC 0xA11A5u
#define MAGIC2 0xA11A6u
#define MAGIC3 0xA11A7u
#define MAGIC4 0xA11A8u
#define MAGIC5 0xA11A9u

/// The aliasing EDT, placed away from the block's home: slot 0 and slot 1 name
/// one block, both RW.
void aliased_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  if (depc < 2) {
    arts_printf("FAIL: db_alias_dedup_remote expected depc>=2 got %u\n", depc);
    arts_test_fail();
    return;
  }
  unsigned int *a = (unsigned int *)depv[0].ptr;
  unsigned int *b = (unsigned int *)depv[1].ptr;
  if (a == NULL || b == NULL) {
    arts_printf("FAIL: db_alias_dedup_remote NULL alias ptr (%p,%p)\n",
                (void *)a, (void *)b);
    arts_test_fail();
    return;
  }
  if (a != b) {
    arts_printf("FAIL: db_alias_dedup_remote alias slots are not the same "
                "payload (%p,%p) on rank %u\n",
                (void *)a, (void *)b, arts_get_current_rank());
    arts_test_fail();
    return;
  }
  a[0] = MAGIC;
  if (b[0] != MAGIC) {
    arts_printf("FAIL: db_alias_dedup_remote alias slots not same DB "
                "(b=0x%x)\n",
                b[0]);
    arts_test_fail();
  }
}

/// A READ slot and a WRITE slot on one block, declared read-first.  The write
/// must own the one acquisition, so the store reaches the home.
void mixed_alias_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  if (depc < 2) {
    arts_printf("FAIL: db_alias_dedup_remote mixed expected depc>=2 got %u\n",
                depc);
    arts_test_fail();
    return;
  }
  unsigned int *ro = (unsigned int *)depv[0].ptr;
  unsigned int *rw = (unsigned int *)depv[1].ptr;
  if (ro == NULL || rw == NULL) {
    arts_printf("FAIL: db_alias_dedup_remote mixed NULL slot ptr (%p,%p)\n",
                (void *)ro, (void *)rw);
    arts_test_fail();
    return;
  }
  if (ro != rw) {
    arts_printf("FAIL: db_alias_dedup_remote mixed slots are not the same "
                "payload (%p,%p) on rank %u\n",
                (void *)ro, (void *)rw, arts_get_current_rank());
    arts_test_fail();
    return;
  }
  rw[0] = MAGIC2;
  /* One acquisition: the store is readable through the read slot with no
   * ordering of any kind in between. */
  if (ro[0] != MAGIC2) {
    arts_printf("FAIL: db_alias_dedup_remote mixed read slot did not see the "
                "write (0x%x)\n",
                ro[0]);
    arts_test_fail();
  }
}

/// Three slots on one block — read, write, read, declared in that order.  The
/// write in the middle owns the acquisition and the two reads alias it.
void triple_alias_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  if (depc < 3) {
    arts_printf("FAIL: db_alias_dedup_remote triple expected depc>=3 got %u\n",
                depc);
    arts_test_fail();
    return;
  }
  unsigned int *ro0 = (unsigned int *)depv[0].ptr;
  unsigned int *rw = (unsigned int *)depv[1].ptr;
  unsigned int *ro2 = (unsigned int *)depv[2].ptr;
  if (ro0 == NULL || rw == NULL || ro2 == NULL) {
    arts_printf("FAIL: db_alias_dedup_remote triple NULL slot ptr "
                "(%p,%p,%p)\n",
                (void *)ro0, (void *)rw, (void *)ro2);
    arts_test_fail();
    return;
  }
  if (ro0 != rw || ro2 != rw) {
    arts_printf("FAIL: db_alias_dedup_remote triple slots are not the same "
                "payload (%p,%p,%p) on rank %u\n",
                (void *)ro0, (void *)rw, (void *)ro2, arts_get_current_rank());
    arts_test_fail();
    return;
  }
  rw[0] = MAGIC3;
  if (ro0[0] != MAGIC3 || ro2[0] != MAGIC3) {
    arts_printf("FAIL: db_alias_dedup_remote triple read slots did not see the "
                "write (0x%x,0x%x)\n",
                ro0[0], ro2[0]);
    arts_test_fail();
  }
}

/// Two read slots on one block: one acquisition, and the bytes the last write
/// turn left.
void read_pair_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  if (depc < 2 || depv[0].ptr == NULL || depv[0].ptr != depv[1].ptr) {
    arts_printf("FAIL: db_alias_dedup_remote two read slots are not one "
                "payload on rank %u\n",
                arts_get_current_rank());
    arts_test_fail();
    return;
  }
  if (((unsigned int *)depv[1].ptr)[0] != MAGIC3) {
    arts_printf("FAIL: db_alias_dedup_remote a read pair saw 0x%x\n",
                ((unsigned int *)depv[1].ptr)[0]);
    arts_test_fail();
  }
}

/// The slots of an EDT that name one block, released once in the middle of the
/// body.
#define RELEASED 3u

/// Releases the block; the slots then hold nothing.
static void release_all_slots(arts_edt_dep_t depv[]) {
  arts_db_release(depv[0].guid);
  for (uint32_t s = 0; s < RELEASED; s++) {
    if (depv[s].guid != NULL_GUID || depv[s].ptr != NULL ||
        depv[s].mode != DB_MODE_NULL) {
      arts_printf("FAIL: db_alias_dedup_remote slot %u of a released block "
                  "holds %lx ptr %p mode %u\n",
                  s, (unsigned long)depv[s].guid, depv[s].ptr,
                  (unsigned int)depv[s].mode);
      arts_test_fail();
    }
  }
}

/// A write, a read and a write slot on one block.
void alias_release_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  if (depc < RELEASED || depv[0].ptr == NULL) {
    arts_printf("FAIL: db_alias_dedup_remote alias release bad deps\n");
    arts_test_fail();
    return;
  }
  ((unsigned int *)depv[0].ptr)[0] = MAGIC5;
  release_all_slots(depv);
}

/// The same slots on a block of size zero: each is satisfied, and none has a
/// pointer.
static void zero_size_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  for (uint32_t s = 0; s < RELEASED; s++) {
    if (depv[s].guid != (arts_guid_t)paramv[0] || depv[s].ptr != NULL) {
      arts_printf("FAIL: db_alias_dedup_remote slot %u of a block of size zero "
                  "holds %lx ptr %p\n",
                  s, (unsigned long)depv[s].guid, depv[s].ptr);
      arts_test_fail();
    }
  }
  release_all_slots(depv);
}

/// Releases the block in the middle of its body and then satisfies an event a
/// reader depends on.  The release names the WRITE acquisition, so by the time
/// the event fires the block's bytes are wherever a reader will look for them;
/// releasing the read slot that names the same block instead would leave the
/// write held until the EDT's epilogue, after the reader was let go.
/// paramv = { the event to satisfy }.
void mid_release_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  if (depc < 2) {
    arts_printf("FAIL: db_alias_dedup_remote midrel expected depc>=2 got %u\n",
                depc);
    arts_test_fail();
    return;
  }
  unsigned int *rw = (unsigned int *)depv[1].ptr;
  arts_guid_t db = depv[1].guid;
  if (rw == NULL) {
    arts_printf("FAIL: db_alias_dedup_remote midrel NULL write slot\n");
    arts_test_fail();
    return;
  }
  rw[0] = MAGIC4;
  arts_db_release(db);
  arts_event_satisfy((arts_guid_t)paramv[0], NULL_GUID);
}

/// Reads the block at its home after an aliasing EDT released it.
/// paramv = { value the home must hold, non-zero to announce the verdict }.
void home_checker_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int want = (unsigned int)paramv[0];
  unsigned int *d = (unsigned int *)depv[0].ptr;
  if (d == NULL || d[0] != want) {
    arts_printf("FAIL: db_alias_dedup_remote home lost the aliased write, "
                "got 0x%x want 0x%x\n",
                d ? d[0] : 0u, want);
    arts_test_fail();
    return;
  }
  if (paramv[1] != 0u && arts_test_status() == 0) {
    /* The one verdict line, and only if nothing this rank ran has failed: a
     * phase that failed earlier has already printed its FAIL, and a run that
     * announced both would read as passing. */
    arts_printf("PASS: db_alias_dedup_remote\n");
  }
}

/* The aliasing phases, run in this order, each followed by a home-side check
 * of its value. */
#define PHASES 5u
static const struct {
  arts_edt_t body;
  unsigned int slots;
  arts_db_access_mode_t modes[3];
  unsigned int want;
} phases[PHASES] = {
    {aliased_edt, 2, {DB_MODE_RW, DB_MODE_RW}, MAGIC},
    /* Read slot first, write slot second: the write must still own the one
     * acquisition. */
    {mixed_alias_edt, 2, {DB_MODE_RO, DB_MODE_RW}, MAGIC2},
    {triple_alias_edt, 3, {DB_MODE_RO, DB_MODE_RW, DB_MODE_RO}, MAGIC3},
    {read_pair_edt, 2, {DB_MODE_RO, DB_MODE_RO}, MAGIC3},
    {alias_release_edt, RELEASED, {DB_MODE_RW, DB_MODE_RO, DB_MODE_RW}, MAGIC5},
};

/* The EDTs of many blocks: n blocks of WORDS words named by three slots each,
 * block n by one, and n values, in 4n + 1 slots. */
#define WORDS 8u
#define MIXES 2u
static const uint32_t mix_blocks[MIXES] = {4u, 40u};
#define MIX_MAX 40u

typedef struct {
  uint32_t block;
  uint32_t word; /* the slot's word names the block's word of this index */
  arts_db_access_mode_t mode;
} mix_slot_t;

/* What slot s of such an EDT names: the blocks forwards; the values; the blocks
 * backwards, the one named once first; the blocks in strides. */
static mix_slot_t mix_slot(uint32_t n, uint32_t s) {
  if (s < n) {
    return (mix_slot_t){s, 3u, DB_MODE_RO};
  }
  if (s < 2u * n) {
    return (mix_slot_t){s - n, 0u, DB_MODE_SCALAR};
  }
  if (s <= 3u * n) {
    const uint32_t b = 3u * n - s;
    return (mix_slot_t){b, 0u,
                        b == n || b % 3u == 2u ? DB_MODE_RO : DB_MODE_RW};
  }
  const uint32_t b = (s - 3u * n - 1u) * 7u % n;
  return (mix_slot_t){b, 5u, b % 3u == 1u ? DB_MODE_RW : DB_MODE_RO};
}
static uint64_t mix_initial(uint32_t block, uint32_t word) {
  return 0x1000u + (uint64_t)block * WORDS + word;
}
static uint64_t mix_written(uint32_t block, uint32_t word) {
  return 0xA11A000000u + (uint64_t)block * WORDS + word;
}

/* paramv: the number of blocks n, then the n + 1 blocks. */
static void mix_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  const uint32_t n = (uint32_t)paramv[0];
  uint64_t *base[MIX_MAX + 1u] = {NULL};
  for (uint32_t s = 0; s < depc; s++) {
    const mix_slot_t w = mix_slot(n, s);
    const arts_guid_t word =
        (arts_guid_t)(paramv[1u + w.block] + w.word * sizeof(uint64_t));
    const bool value = w.mode == DB_MODE_SCALAR;
    uint64_t *at =
        value || depv[s].ptr == NULL ? NULL : (uint64_t *)depv[s].ptr - w.word;
    if (depv[s].guid != word || depv[s].mode != w.mode ||
        (at == NULL) != value || (value && depv[s].ptr != NULL)) {
      arts_printf("FAIL: db_alias_dedup_remote slot %u of %u holds %lx ptr %p "
                  "mode %u, want %lx mode %u\n",
                  s, depc, (unsigned long)depv[s].guid, depv[s].ptr,
                  (unsigned int)depv[s].mode, (unsigned long)word,
                  (unsigned int)w.mode);
      arts_test_fail();
      return;
    }
    if (value) {
      continue;
    }
    if (base[w.block] != NULL && base[w.block] != at) {
      arts_printf("FAIL: db_alias_dedup_remote slot %u of %u: block %u is at "
                  "%p and at %p in one EDT\n",
                  s, depc, w.block, (void *)base[w.block], (void *)at);
      arts_test_fail();
      return;
    }
    base[w.block] = at;
  }
  for (uint32_t s = 0; s < depc; s++) {
    const mix_slot_t w = mix_slot(n, s);
    if (w.mode == DB_MODE_RW) {
      *(uint64_t *)depv[s].ptr = mix_written(w.block, w.word);
    }
  }
  /* Every write through a write slot is readable through the read ones. */
  for (uint32_t s = 0; s < depc; s++) {
    const mix_slot_t w = mix_slot(n, s);
    if (w.mode != DB_MODE_RO) {
      continue;
    }
    const uint64_t *d = (const uint64_t *)depv[s].ptr - w.word;
    const uint64_t want = w.block == n || w.block % 3u == 2u
                              ? mix_initial(w.block, 0u)
                              : mix_written(w.block, 0u);
    if (d[0] != want) {
      arts_printf("FAIL: db_alias_dedup_remote read slot %u of %u: block %u "
                  "holds 0x%llx, want 0x%llx\n",
                  s, depc, w.block, (unsigned long long)d[0],
                  (unsigned long long)want);
      arts_test_fail();
    }
  }
}

/* Reads every block once, after the EDT above.  paramv: as there. */
static void mix_check_edt(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const uint32_t n = (uint32_t)paramv[0];
  for (uint32_t b = 0; b <= n; b++) {
    const uint64_t *d = (const uint64_t *)depv[b].ptr;
    for (uint32_t i = 0; i < WORDS; i++) {
      const bool written =
          b < n && ((i == 0u && b % 3u != 2u) || (i == 5u && b % 3u == 1u));
      const uint64_t want = written ? mix_written(b, i) : mix_initial(b, i);
      if (d == NULL || d[i] != want) {
        arts_printf("FAIL: db_alias_dedup_remote block %u of %u, word %u: "
                    "0x%llx, want 0x%llx\n",
                    b, n, i, (unsigned long long)(d ? d[i] : 0u),
                    (unsigned long long)want);
        arts_test_fail();
        return;
      }
    }
  }
}

/* paramv of a step: the step (2p runs phase p's aliasing EDT, 2p+1 its home
 * check, 2*PHASES + m the EDT of mix_blocks[m] blocks and its check, then two
 * EDTs of one block of size zero), the block, the aliasing EDT's rank. */
enum { P_STEP, P_DB, P_WRITER, P_COUNT };

static void step_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]);

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_shutdown();
}

/* The mid-body release, after every phase: the run ends once both the
 * releasing EDT's group and the reader's have fired. */
static void mid_release(arts_guid_t db, unsigned int writer_rank) {
  /* The reader is wired before the releasing EDT exists, so its dependence
   * on the gate is registered before anything can satisfy it. */
  arts_guid_t gate = arts_event_create(&ARTS_EVENT_HINT_DEFAULTS);
  uint64_t want_v[2] = {(uint64_t)MAGIC4, 1u};
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t e_rd = arts_event_create(&gh);
  arts_guid_t r = arts_edt_create(
      home_checker_edt, 2, want_v, 2, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = e_rd, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, r, 0, DB_MODE_RO);
  arts_add_dependence(gate, r, 1, DB_MODE_SCALAR);

  uint64_t gate_v[1] = {(uint64_t)gate};
  arts_guid_t e_mr = arts_event_create(&gh);
  arts_guid_t mr = arts_edt_create(
      mid_release_edt, 1, gate_v, 2, NULL,
      &(arts_edt_hint_t){
          .rank = writer_rank, .group = e_mr, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, mr, 0, DB_MODE_RO);
  arts_add_dependence(db, mr, 1, DB_MODE_RW);
  arts_guid_t f = arts_edt_create(
      finale, 0, NULL, 2, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(e_mr, f, 0, DB_MODE_SCALAR);
  arts_add_dependence(e_rd, f, 1, DB_MODE_SCALAR);
  arts_event_satisfy_slot(e_rd, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(e_mr, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/* The blocks of one such EDT, the EDT, and the check that waits for it. */
static void mix(uint32_t n, unsigned int writer_rank, arts_guid_t group) {
  uint64_t v[2u + MIX_MAX] = {n};
  const unsigned int nranks = arts_get_total_ranks();
  for (uint32_t b = 0; b <= n; b++) {
    void *p = NULL;
    arts_guid_t g =
        arts_db_create(&p, WORDS * sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE,
                       &(arts_db_hint_t){.rank = b % nranks});
    for (uint32_t i = 0; i < WORDS; i++) {
      ((uint64_t *)p)[i] = mix_initial(b, i);
    }
    arts_db_release(g);
    v[1u + b] = (uint64_t)g;
  }
  arts_event_hint_t dh = ARTS_EVENT_HINT_LATCH(1);
  dh.auto_destroy = true;
  arts_guid_t done = arts_event_create(&dh);
  arts_guid_t r = arts_edt_create(
      mix_check_edt, n + 2u, v, n + 2u, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  for (uint32_t b = 0; b <= n; b++) {
    arts_add_dependence((arts_guid_t)v[1u + b], r, b, DB_MODE_RO);
  }
  arts_add_dependence(done, r, n + 1u, DB_MODE_SCALAR);
  arts_guid_t w =
      arts_edt_create(mix_edt, n + 2u, v, 4u * n + 1u, NULL,
                      &(arts_edt_hint_t){.rank = writer_rank,
                                         .completion_event = done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  for (uint32_t s = 0; s <= 4u * n; s++) {
    const mix_slot_t m = mix_slot(n, s);
    arts_edt_satisfy_slot(
        w, s, (arts_guid_t)(v[1u + m.block] + m.word * sizeof(uint64_t)),
        m.mode);
  }
}

/* Two EDTs, one after the other, that name one block of size zero in slots like
 * alias_release_edt's: the second runs if the first left the block grantable.
 */
static void zero_size(unsigned int writer_rank, arts_guid_t group) {
  void *p = NULL;
  uint64_t g = (uint64_t)arts_db_create(&p, 0u, ARTS_DB, ARTS_DB_PROP_NONE,
                                        &(arts_db_hint_t){.rank = 0});
  arts_db_release((arts_guid_t)g);
  arts_event_hint_t dh = ARTS_EVENT_HINT_LATCH(1);
  dh.auto_destroy = true;
  arts_guid_t done = arts_event_create(&dh);
  arts_guid_t second = arts_edt_create(
      zero_size_edt, 1, &g, RELEASED + 1u, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER});
  arts_guid_t first =
      arts_edt_create(zero_size_edt, 1, &g, RELEASED, NULL,
                      &(arts_edt_hint_t){.rank = writer_rank,
                                         .completion_event = done,
                                         .worker = ARTS_HINT_ANY_WORKER});
  /* `done` is reclaimed at its fire: its dependent is registered before
   * `first` can run. */
  arts_add_dependence(done, second, RELEASED, DB_MODE_SCALAR);
  for (uint32_t s = 0; s < RELEASED; s++) {
    const arts_db_access_mode_t mode = s == 1u ? DB_MODE_RO : DB_MODE_RW;
    arts_add_dependence((arts_guid_t)g, second, s, mode);
    arts_add_dependence((arts_guid_t)g, first, s, mode);
  }
}

/* Each step in a group of its own, the next step gated on it. */
static void step(const uint64_t *paramv) {
  uint64_t s = paramv[P_STEP];
  arts_guid_t db = (arts_guid_t)paramv[P_DB];
  unsigned int writer_rank = (unsigned int)paramv[P_WRITER];
  if (s == 2u * PHASES + MIXES + 1u) {
    mid_release(db, writer_rank);
    return;
  }
  unsigned int p = (unsigned int)(s / 2u);
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t group = arts_event_create(&gh);
  if (s == 2u * PHASES + MIXES) {
    zero_size(writer_rank, group);
  } else if (s >= 2u * PHASES) {
    mix(mix_blocks[s - 2u * PHASES], writer_rank, group);
  } else if (s % 2u == 0u) {
    /* Runs one aliasing EDT on `writer_rank`. */
    arts_guid_t w =
        arts_edt_create(phases[p].body, 0, NULL, phases[p].slots, NULL,
                        &(arts_edt_hint_t){.rank = writer_rank,
                                           .group = group,
                                           .worker = ARTS_HINT_ANY_WORKER});
    for (unsigned int i = 0; i < phases[p].slots; i++) {
      arts_add_dependence(db, w, i, phases[p].modes[i]);
    }
  } else {
    /* Then a home-side check of its value. */
    uint64_t want_v[2] = {(uint64_t)phases[p].want, 0u};
    arts_guid_t r = arts_edt_create(
        home_checker_edt, 2, want_v, 1, NULL,
        &(arts_edt_hint_t){
            .rank = 0, .group = group, .worker = ARTS_HINT_ANY_WORKER});
    arts_add_dependence(db, r, 0, DB_MODE_RO);
  }
  uint64_t next[P_COUNT] = {s + 1u, paramv[P_DB], paramv[P_WRITER]};
  arts_guid_t n = arts_edt_create(
      step_edt, P_COUNT, next, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void step_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  step(paramv);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_printf("=== db_alias_dedup_remote ===\n");

  /* The block is homed on rank 0 and, with peers, the aliasing EDT runs
   * elsewhere, so its acquisitions are the ones that travel.  On one rank it
   * runs on the home. */
  unsigned int nranks = arts_get_total_ranks();
  unsigned int writer_rank = (nranks > 1u) ? 1u : 0u;

  void *ptr = NULL;
  arts_guid_t db =
      arts_db_create(&ptr, sizeof(unsigned int), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  ((unsigned int *)ptr)[0] = 0u;
  arts_db_release(db);

  step((const uint64_t[P_COUNT]){0u, (uint64_t)db, writer_rank});
}

int main(int argc, char **argv) {
  return arts_rt(argc, argv);
}
