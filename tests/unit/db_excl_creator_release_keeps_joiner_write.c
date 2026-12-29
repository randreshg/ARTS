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

/// @file db_excl_creator_release_keeps_joiner_write.c
/// @brief EXCL-only: an RW release with nothing to publish is still an
///        ordinary RW release, and a real write that joins a write turn kept
///        open by such a holder survives every release around it.
///
/// Under the EXCL protocol a dependency's RW hold and the creator's implicit
/// hold are the arm's ordinary write hold, released through the same
/// RW-release path, and a write turn this rank holds admits every later
/// acquire on the rank, writer or reader (RW ⊇ RO), until its last holder
/// releases.  A release is real even when its holder wrote nothing: the point
/// pinned here is that such a release behaves like an ordinary RW release and
/// does not disturb a write made in the same turn.
///
/// An acquire runs inside the arts_add_dependence call that makes its EDT
/// ready, so a dependence added by a holder's body is acquired while that
/// holder's hold is live: every join below is decided by program order, with
/// no timing.  Each phase runs in a group of its own, the next phase
/// created by a continuation gated on it:
///   main_edt:    creates the block (its create hold, released in its body
///                before it DECRs phase 1's group) and phase 1, which becomes
///                ready inside main_edt's body and so joins the write turn the
///                create hold keeps open: of the two holds, the first released
///                is a non-final release;
///   phase 1:     an RW dependency holder that writes nothing;
///   phase 2:     an RW holder that writes nothing and, in its body, adds the
///                joiner's RW dependence, so the joiner joins the turn the
///                holder keeps open; the joiner writes a sentinel and, in its
///                body, adds a reader's RO dependence, so the reader is
///                admitted under the joiner's live write turn, and checks the
///                sentinel;
///   phase 3:     a reader, ordered after every release of phase 2 (the turn
///                has ended), checks the sentinel once more.
///
/// If a release with nothing to publish corrupted the lock state, the joiner's
/// update would be lost -> reader mismatch -> arts_abort.  A stuck lock counter
/// instead manifests as a hang caught by the ctest TIMEOUT.
///
/// Meaningful only under EXCL, so built and registered only in an EXCL tree.

#include "arts.h"

#include <stdint.h>
#include <stdio.h>

#define JOINER_VAL 0x707070u

/// writes_nothing: takes the DB as an RW dep on purpose but performs no
/// write.  The point is purely that its epilogue's release does not corrupt
/// the lock for a writer that follows.
void writes_nothing(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  /* Intentionally no DB write, to isolate the release itself. */
}

/// reader: RO; the joiner's update MUST survive the releases around it.
/// paramv[0] names the check ("joined" inside the joiner's turn, "final"
/// after the turn ended).
void reader_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  const char *what = paramv[0] != 0u ? "final" : "joined";
  unsigned int *d = (unsigned int *)depv[0].ptr;
  if (d == NULL || d[0] != JOINER_VAL) {
    (void)fprintf(
        stderr,
        "FAIL: db_excl_creator_release_keeps_joiner_write %s reader: joiner "
        "update lost (got 0x%x want 0x%x)\n",
        what, d ? d[0] : 0u, JOINER_VAL);
    arts_abort(1);
    return;
  }
  if (paramv[0] != 0u) {
    arts_printf("PASS: db_excl_creator_release_keeps_joiner_write\n");
  }
}

/// joiner_writer: a real RW writer admitted under the holder's live turn —
/// publishes JOINER_VAL, then admits a reader under its own live turn.
/// paramv[0] is the DB.
void joiner_writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int *d = (unsigned int *)depv[0].ptr;
  if (d != NULL) {
    d[0] = JOINER_VAL;
  }
  uint64_t joined = 0u;
  arts_guid_t rd = arts_edt_create(
      reader_edt, 1, &joined, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], rd, 0, DB_MODE_RO);
}

/// holder_admits_joiner: an RW holder that writes nothing and admits the
/// joiner under its live turn.  paramv[0] is the DB.
void holder_admits_joiner(uint32_t paramc, const uint64_t *paramv,
                          uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_guid_t jn = arts_edt_create(
      joiner_writer, 1, paramv, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], jn, 0, DB_MODE_RW);
}

/// Creates the next phase on rank 0, gated on the previous phase's group.
/// Every phase's paramv[0] is the DB.
static void then(arts_edt_t next, const uint64_t *param, arts_guid_t group) {
  arts_guid_t n = arts_edt_create(
      next, 1, param, 1, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(group, n, 0, DB_MODE_SCALAR);
}

static void finale(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_shutdown();
}

/// Phase 3: a reader on a fresh turn confirms the joiner's update survived.
static void read_phase(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t e_rd = arts_event_create(&gh);
  uint64_t final_check = 1u;
  arts_guid_t rd = arts_edt_create(
      reader_edt, 1, &final_check, 1, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = e_rd, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], rd, 0, DB_MODE_RO);
  then(finale, paramv, e_rd);
  arts_event_satisfy_slot(e_rd, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

/// Phase 2: the holder, the joiner it admits and the reader the joiner
/// admits all join one group.  Runs once main_edt has released its create
/// hold and phase 1 has completed, so both their releases precede this phase.
static void join_phase(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t e_jn = arts_event_create(&gh);
  arts_guid_t h = arts_edt_create(
      holder_admits_joiner, 1, paramv, 1, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = e_jn, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence((arts_guid_t)paramv[0], h, 0, DB_MODE_RW);
  then(read_phase, paramv, e_jn);
  arts_event_satisfy_slot(e_jn, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_printf("=== db_excl_creator_release_keeps_joiner_write ===\n");

  /* Create the DB on rank 0 (home == self when run single-node; the
   * creator's release is local regardless). */
  void *ptr = NULL;
  arts_guid_t db =
      arts_db_create(&ptr, sizeof(unsigned int), ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  /* Under EXCL *addr is the writable stub buffer; pre-seed a non-sentinel so a
   * lost JOINer write would be detectable. */
  if (ptr != NULL) {
    ((unsigned int *)ptr)[0] = 0u;
  }

  /* Phase 1: an EDT that holds the DB as an RW dep but writes nothing.  Its
   * epilogue's release must not disturb a write that follows it. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  gh.auto_destroy = true;
  arts_guid_t e_cr = arts_event_create(&gh);
  arts_guid_t cr = arts_edt_create(
      writes_nothing, 0, NULL, 1, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .group = e_cr, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(db, cr, 0, DB_MODE_RW);
  uint64_t param = (uint64_t)db;
  then(join_phase, &param, e_cr);
  /* e_cr fires once this EDT has released the create hold and DECRed it, and
   * phase 1 has released its RW hold. */
  arts_db_release(db);
  arts_event_satisfy_slot(e_cr, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
