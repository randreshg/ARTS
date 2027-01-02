/* SPDX-License-Identifier: Apache-2.0
 *
 * edt_queue_entries_parked — every entry an EDT issues, asked while the EDT
 * has cuts open.
 *
 * The EDT E opens a cut on each of six blocks (P, K and F, which it holds
 * through dependences, and Y, Y2 and Y4, which it creates) with the queue
 * module's own entries and exposes the records, then issues one operation of
 * every entry in program order and returns: a satisfy of an event and of an
 * EDT's slot, a dependence registration of each form (an event to an EDT and
 * to an event, the polymorphic entry from an event and from a value, the try
 * on a channel), three EDT creates, a publish, a downgrade and a release of P
 * (held in two slots), a destroy of K, a publish and a downgrade of Y, a
 * release of Y2 and a destroy of Y4 (created holds), a destroy of an event
 * that a parked entry names, a destroy of an EDT that a parked entry names and
 * of one that none names (an EDT's destroy waits behind every live entry,
 * since the destroyed EDT's home DECRs its group in its stead), and the end
 * (the releases of F and Y, the EDT's own retire, the completion satisfy, the
 * group DECR).  Each queued block that stays installed has a twin that no cut
 * names and that receives the same operations, which run at the call: C for P,
 * D for F, Y3 for Y and Y5 for Y2.  K and Y4, destroyed behind their cuts, have
 * none to compare: a destroyed block leaves no installed descriptor to sample,
 * so each is judged as a destroy (below), as Y6, the block destroyed at the
 * call, is.  The other operations that run at the call whatever is parked are
 * the obtains (an event, a block, a reserved name, the result) and the destroy
 * of an event that no entry names.  A second EDT, X, started before E's body,
 * closes the records after its checks.
 *
 * What is judged, and by what:
 *   - parked or at the call: by the queue's list, in issue order, exactly the
 *     operations that must wait (each entry's stage and the object it names, a
 *     data operation naming its block's start whichever word it was given),
 *     none retired; an operation that must run at its call is not in it;
 *   - a write release (a downgrade's included): by the cache's writer count,
 *     which it changes in the reference cell: every queued block is as E found
 *     it while the cuts are open, every twin has moved by what the operations
 *     change at the call, and every queued block has moved by the same once
 *     the cuts closed.  The buffer's version stays throughout: a publish
 *     changes nothing on one rank, so here its entry is judged and not its
 *     run, which the shape "publish" judges on two;
 *   - every frame's reference drops, a read hold's release included: by the
 *     debug reference counts of the block's descriptor and of its current
 *     buffer after the close, equal to its twin's, which dropped what the
 *     at-call code drops; only where the runtime library has the counts;
 *   - a destroy: by the block being gone from the route table and, where the
 *     library has the counts, by the references on its descriptor, which the
 *     unit holds one of across the destroy: once the destroy round has ended
 *     (a block no other rank caches ends it within the destroy) that one is
 *     all that is left, so no frame kept a handle;
 *   - events, EDTs, the group and the completion: by object state.  While the
 *     cuts are open E is still installed, no satisfied EDT has had its
 *     dependence counted, no created EDT is installed, the EDT whose destroy
 *     waits is still installed, E's group still counts E, what it created and
 *     that member, the blocks whose destroys wait are still installed, and E's
 *     completion event has not fired.
 * X then takes each record's unit and runs its continuation, the head record
 * last.  The final EDT, which runs once every group has fired, audits that
 * each satisfied EDT ran once with the value its operation carried (the
 * channel's pairs in arrival order among them); the write frames, the
 * reference drops and the destroys as above; that the EDT created and then
 * destroyed never ran and, with the EDT whose destroy no entry names, is gone
 * from the route table; that the completion's consumer read the block E
 * created after the close and found E retired; and ends the run.  A failure is
 * carried out by exit status.  The hold state is the reference cell's (one
 * rank, INV·RETAIN·OWNER): the unit is built for that tree and its twins only.
 *
 * The frames' remote branches are not this unit's: it runs one rank, but for
 * the shape "publish", whose blocks no other rank caches.
 *
 * Shapes, by argument (none: the one above):
 *   publish   on two ranks, where a write half bumps the buffer's version: E
 *             parks two publishes behind a cut on a block it holds through a
 *             dependence and two behind one on a block it created.  The
 *             version stays while the cut is open and has moved by two once E
 *             closed it, the hold kept.
 *   shutdown  E parks a satisfy behind its cut and ends the run: the shutdown
 *             runs at the call, so the run ends with the cut open and the
 *             satisfy still parked, the rank's only live queue entries.
 */

#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/buffer.h"
#include "arts/db.h"
#include "arts/edt_context.h"
#include "arts/edt_queue.h"
#include "arts/gas/route_table.h"
#include "arts/runtime_types.h"
#include "arts/utils/shared.h"

#define BLOCK_BYTES 64u
#define BLOCK_WORDS (BLOCK_BYTES / sizeof(uint64_t))
#define WORD_BYTES 8u
#define MAXWANT 96u

/* The blocks E holds, in dependence-slot order; the last two slots are second
 * holds on P and on C (aliases of the first). */
enum { B_P, B_K, B_F, B_C, B_D, B_PA, B_CA, NSLOTS, NBLOCKS = B_PA };
/* Each of E's dependence slots names a block and the mode it holds it in; E is
 * created with NSLOTS dependences and wired from this table alone, so no slot
 * is left unsatisfied. */
static const struct {
  unsigned int block;
  arts_db_access_mode_t mode;
} k_slot[NSLOTS] = {[B_P] = {B_P, DB_MODE_RW}, [B_K] = {B_K, DB_MODE_RW},
                    [B_F] = {B_F, DB_MODE_RW}, [B_C] = {B_C, DB_MODE_RW},
                    [B_D] = {B_D, DB_MODE_RW}, [B_PA] = {B_P, DB_MODE_RO},
                    [B_CA] = {B_C, DB_MODE_RO}};
/* The blocks E creates: Y has a cut and gets a publish and a downgrade, Y2 a
 * cut and a release, Y4 a cut and a destroy; Y3, Y5 and Y6 are their twins. */
enum { Z_Y, Z_Y2, Z_Y3, Z_Y4, Z_Y5, Z_Y6, NCREATEDBLOCKS };
/* The cuts E opens: the list's first entries, in this order. */
enum { CUT_P, CUT_K, CUT_F, CUT_Y, CUT_Y2, CUT_Y4, NCUTS };
/* The queued blocks that are held or created and not destroyed, each with the
 * twin that receives the same operations at the call. */
enum { PAIR_P, PAIR_F, PAIR_Y, PAIR_Y2, NPAIRS };
enum {
  PR_A,
  PR_B,
  PR_E,
  PR_F1,
  PR_F2,
  PR_T1,
  PR_T2,
  PR_V,
  PR_W,
  PR_CH1,
  PR_CH2,
  PR_TR1,
  PR_TR2,
  NPROBES
};
/* The EDTs E creates: the first and the third run, the second is destroyed
 * behind its create. */
enum { CR_RUNS, CR_DESTROYED, CR_RESERVED, NCREATED };

#define VALUE(i) ((uint64_t)0x10000u + 2u * (uint64_t)(i))
#define V_FIRED VALUE(NPROBES)

/* What an EDT receives through its dependence slot 0, and how often it ran. */
struct probe {
  const char *name;
  arts_guid_t edt;
  uint64_t want;
  _Atomic(unsigned int) runs;
};

/* One entry the list must hold. */
struct want_entry {
  uint8_t stage;
  arts_guid_t obj;
  const char *what;
};

/* A block's hold state: the buffer's version (one rank's write halves leave
 * it) and the cache's writer count (a write release drops it). */
struct hold {
  uint64_t version;
  unsigned int writers;
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  /* The references on the descriptor's control block and on the current
   * buffer's, not counting the slot each sits in: the lookup's and the
   * acquire's own are the same for every block sampled. */
  int64_t descriptor_refs;
  int64_t buffer_refs;
#endif
};

static struct probe g_probe[NPROBES];
static arts_guid_t g_block[NBLOCKS];
static arts_guid_t g_created[NCREATED];
static arts_guid_t g_g1, g_g2, g_ce;
static arts_guid_t g_ev_a, g_ev_b, g_ev_f, g_ev_t1, g_ev_t2, g_ev_w, g_ch;
static arts_guid_t g_dead, g_e_guid, g_y;
/* The blocks E destroys: K and Y4 behind their cuts, Y6 at the call. */
enum { D_K, D_Y4, D_Y6, NDESTROYED };
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
/* The unit's own reference on each one's descriptor, taken before the destroy
 * and dropped by the final EDT. */
static arts_shared_ptr_t g_kept[NDESTROYED];
static const char *const g_destroyed_name[NDESTROYED] = {"K", "Y4", "Y6"};
#endif
static arts_guid_t g_zblock[NCREATEDBLOCKS];
static const char *const g_pair_name[NPAIRS] = {"P", "F", "Y", "Y2"};
/* What the operations on each pair change, on the reference cell's one rank: a
 * write release, a downgrade's included, drops the writer count once; a
 * publish and a release of a read hold change nothing; none bumps the
 * buffer's version. */
static const struct hold g_moves[NPAIRS] = {
    {.version = 0, .writers = (unsigned int)-1},
    {.version = 0, .writers = (unsigned int)-1},
    {.version = 0, .writers = (unsigned int)-1},
    {.version = 0, .writers = (unsigned int)-1}};
/* Written by E before g_issued, as the list below. */
static arts_guid_t g_queued[NPAIRS], g_twin[NPAIRS];
static struct hold g_queued_base[NPAIRS], g_twin_base[NPAIRS];

/* Written by E before it stores g_issued with release, read by X after the
 * matching acquire. */
static struct want_entry g_want[MAXWANT];
static unsigned int g_nwant;

static _Atomic(struct arts_edt_s *) g_e;
static _Atomic(struct arts_cut_s *) g_cut[NCUTS];
static _Atomic(unsigned int) g_issued;
static _Atomic(unsigned int) g_clock;
static _Atomic(unsigned int) g_t_close;
static _Atomic(unsigned int) g_cce_runs;
static _Atomic(unsigned int) g_cce_stamp;
static _Atomic(unsigned int) g_created_runs[NCREATED];

static unsigned int stamp(void) {
  return atomic_fetch_add_explicit(&g_clock, 1u, memory_order_relaxed) + 1u;
}

#define FAILF(fmt, ...)                                                        \
  do {                                                                         \
    arts_printf("FAIL: edt_queue_entries_parked: " fmt "\n", __VA_ARGS__);     \
    arts_test_fail();                                                          \
  } while (0)

static void fail(const char *what) { FAILF("%s", what); }

static void wait_nonzero(_Atomic(unsigned int) *flag) {
  while (atomic_load_explicit(flag, memory_order_acquire) == 0u) {
    sched_yield();
  }
}

static uint64_t written(uint64_t k) {
  return (k * 0x9E3779B97F4A7C15ull) ^ 0xD1B54A32D192ED03ull;
}

static arts_guid_t word_of(arts_guid_t block, unsigned int word) {
  return (arts_guid_t)((uint64_t)block + word * WORD_BYTES);
}

/* The lookups hold a reference for the call only. */
static bool edt_installed(arts_guid_t guid, unsigned int *needed) {
  arts_shared_ptr_t h = arts_route_table_lookup_edt(guid);
  if (h == NULL) {
    return false;
  }
  if (needed != NULL) {
    struct arts_edt_s *edt = (struct arts_edt_s *)arts_shared_get(h);
    *needed = atomic_load_explicit(&edt->depc_needed, memory_order_acquire);
  }
  arts_shared_release(&h);
  return true;
}

/* The latch is the low half of a simple event's state word
 * (runtime_types.h). */
static bool event_installed(arts_guid_t guid, int32_t *latch) {
  arts_shared_ptr_t h = arts_route_table_lookup_event(guid);
  if (h == NULL) {
    return false;
  }
  if (latch != NULL) {
    struct arts_event_s *ev = (struct arts_event_s *)arts_shared_get(h);
    uint64_t w = atomic_load_explicit(&ev->simple.state, memory_order_acquire);
    *latch = (int32_t)(uint32_t)(w & 0xffffffffu);
  }
  arts_shared_release(&h);
  return true;
}

/* The hold state of a block's descriptor, false when none is installed under
 * the name. */
static bool hold_sample(arts_guid_t block, struct hold *out) {
  arts_shared_ptr_t h = arts_route_table_lookup_db(block);
  if (h == NULL) {
    return false;
  }
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  out->writers =
      atomic_load_explicit(&db->cache.writer_count, memory_order_acquire);
  out->version = 0;
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  out->descriptor_refs = arts_shared_debug_refs(h);
  out->buffer_refs = 0;
#endif
  arts_shared_ptr_t bh = arts_db_buf_acquire(&db->cache);
  if (bh != NULL) {
    struct arts_db_buffer_s *b = (struct arts_db_buffer_s *)arts_shared_get(bh);
    out->version = atomic_load_explicit(&b->version, memory_order_acquire);
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
    out->buffer_refs = arts_shared_debug_refs(bh);
#endif
    arts_db_buf_release(&bh);
  }
  arts_shared_release(&h);
  return true;
}

/* The unit's reference on `block`'s descriptor, taken before the block is
 * destroyed. */
static void keep_descriptor(unsigned int which, arts_guid_t block) {
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  g_kept[which] = arts_route_table_lookup_db(block);
  if (g_kept[which] == NULL) {
    FAILF("block %s has no descriptor to keep", g_destroyed_name[which]);
  }
#else
  (void)which;
  (void)block;
#endif
}

static struct hold hold_delta(struct hold now, struct hold base) {
  return (struct hold){.version = now.version - base.version,
                       .writers = now.writers - base.writers};
}

static void probe_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  struct probe *p = &g_probe[paramv[0]];
  if ((uint64_t)depv[0].guid != p->want || depv[0].mode != DB_MODE_SCALAR) {
    FAILF("%s's slot carries %lx, not the value its operation passed (%lx)",
          p->name, (unsigned long)depv[0].guid, (unsigned long)p->want);
  }
  atomic_fetch_add_explicit(&p->runs, 1u, memory_order_relaxed);
}

static void created_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                         arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  atomic_fetch_add_explicit(&g_created_runs[paramv[0]], 1u,
                            memory_order_relaxed);
}

static void never_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  fail("an EDT destroyed before its dependence was satisfied ran");
}

/* The completion event's consumer: E's retire precedes the completion
 * satisfy, and the block E created was released before it. */
static void cce_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  if (depv[0].guid != g_y) {
    fail("the completion event did not carry the result E registered");
  }
  const uint64_t *w = (const uint64_t *)depv[0].ptr;
  if (w == NULL) {
    fail("the completion's consumer acquired Y as NULL");
  }
  for (uint64_t k = 0; w != NULL && k < BLOCK_WORDS; k++) {
    if (w[k] != written(k)) {
      FAILF("the completion's consumer read word %lu of Y as %lx, not as E "
            "wrote it",
            (unsigned long)k, (unsigned long)w[k]);
      break;
    }
  }
  if (edt_installed(g_e_guid, NULL)) {
    fail("the completion's consumer found E still installed");
  }
  atomic_store_explicit(&g_cce_stamp, stamp(), memory_order_relaxed);
  atomic_fetch_add_explicit(&g_cce_runs, 1u, memory_order_release);
}

static void fin_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  for (unsigned int i = 0; i < NPROBES; i++) {
    unsigned int runs =
        atomic_load_explicit(&g_probe[i].runs, memory_order_relaxed);
    if (runs != 1u) {
      FAILF("%s ran %u times, not once", g_probe[i].name, runs);
    }
  }
  static const unsigned int want_runs[NCREATED] = {1u, 0u, 1u};
  static const char *const created_name[NCREATED] = {
      "the EDT created behind the cut",
      "the EDT whose destroy was parked behind its create",
      "the EDT created under a reserved name"};
  for (unsigned int i = 0; i < NCREATED; i++) {
    unsigned int runs =
        atomic_load_explicit(&g_created_runs[i], memory_order_relaxed);
    if (runs != want_runs[i]) {
      FAILF("%s ran %u times, want %u", created_name[i], runs, want_runs[i]);
    }
  }
  if (atomic_load_explicit(&g_cce_runs, memory_order_acquire) != 1u) {
    fail("the completion event's consumer did not run once");
  } else if (atomic_load_explicit(&g_cce_stamp, memory_order_relaxed) <=
             atomic_load_explicit(&g_t_close, memory_order_relaxed)) {
    fail("the completion satisfied before the cuts closed");
  }
  for (unsigned int i = 0; i < NPAIRS; i++) {
    struct hold q, t;
    if (!hold_sample(g_queued[i], &q) || !hold_sample(g_twin[i], &t)) {
      FAILF("block %s or its twin is gone", g_pair_name[i]);
      continue;
    }
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
    if (q.descriptor_refs != t.descriptor_refs ||
        q.buffer_refs != t.buffer_refs) {
      FAILF("block %s holds (descriptor %ld, buffer %ld) references once its "
            "cut closed, its twin (%ld, %ld): a queued frame kept one",
            g_pair_name[i], (long)q.descriptor_refs, (long)q.buffer_refs,
            (long)t.descriptor_refs, (long)t.buffer_refs);
    }
#endif
    struct hold dq = hold_delta(q, g_queued_base[i]);
    if (dq.version != g_moves[i].version || dq.writers != g_moves[i].writers) {
      FAILF("block %s moved by (version %lu, writers %d) once its cut closed, "
            "not by (%lu, %d) as its operations leave a block",
            g_pair_name[i], (unsigned long)dq.version, (int)dq.writers,
            (unsigned long)g_moves[i].version, (int)g_moves[i].writers);
    }
  }
  if (hold_sample(g_block[B_K], &(struct hold){0})) {
    fail("the block K, destroyed behind its cut, is still installed");
  }
  if (hold_sample(g_zblock[Z_Y4], &(struct hold){0})) {
    fail("the created block destroyed behind its cut is still installed");
  }
  if (hold_sample(g_zblock[Z_Y6], &(struct hold){0})) {
    fail("the created block destroyed at the call is still installed");
  }
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
  /* A destroyed block's descriptor is held by no slot, so its count is exact:
   * with the destroy round ended (a block no other rank caches ends it within
   * the destroy) only the unit's own reference is left, whichever frame ran
   * the destroy and whatever handle it kept. */
  for (unsigned int i = 0; i < NDESTROYED; i++) {
    if (g_kept[i] == NULL) {
      continue;
    }
    int64_t refs = arts_shared_debug_refs(g_kept[i]);
    if (refs != 1) {
      FAILF("the descriptor of the destroyed block %s holds %ld references, "
            "not the unit's own: a destroy kept one",
            g_destroyed_name[i], (long)refs);
    }
    arts_shared_release(&g_kept[i]);
  }
#endif
  if (event_installed(g_ev_a, NULL)) {
    fail("the destroy of a satisfied event did not take effect");
  }
  if (edt_installed(g_created[CR_DESTROYED], NULL)) {
    fail("the EDT destroyed behind its create is installed");
  }
  if (edt_installed(g_dead, NULL)) {
    fail("the destroy of an EDT no entry names did not take effect");
  }
  if (edt_installed(g_e_guid, NULL)) {
    fail("E is still installed");
  }
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_queue_entries_parked %u entries parked as classed; "
                "write frames, destroys and object state judged after the "
                "close%s\n",
                g_nwant,
#ifdef ARTS_TEST_RUNTIME_NDEBUG_UNSET
                ", reference drops compared with the twins' and the "
                "destroyed blocks' descriptors left with the unit's own"
#else
                ", reference counts not read"
#endif
    );
  }
  arts_shutdown();
}

static void want(uint8_t stage, arts_guid_t obj, const char *what) {
  if (g_nwant >= MAXWANT) {
    fail("the program issues more operations than the unit lists");
    return;
  }
  g_want[g_nwant++] =
      (struct want_entry){.stage = stage, .obj = obj, .what = what};
}

/* An operation that must wait: issued, then the next entry of the list. */
#define PARKED(obj, what, call)                                                \
  do {                                                                         \
    call;                                                                      \
    want(ARTS_EDT_QUEUE_OP, (obj), what);                                      \
  } while (0)

/* A record on `block`, the one answer its closer will bring charged before it
 * is exposed. */
static void open_cut(struct arts_edt_s *self, unsigned int i,
                     arts_guid_t block) {
  arts_guid_t start = arts_db_start(block);
  struct arts_cut_s *cut = arts_edt_queue_open_cut(
      &self->q, self->self_cb, NULL, start, ARTS_CUT_PUBLISH);
  arts_db_hold_named(start); /* no operation on the hold entered it */
  arts_cut_charge(cut, 1u);
  if (arts_cut_frame_drop(cut)) {
    fail("a record with an answer owed took its counter to zero at the "
         "frame's drop");
  }
  atomic_store_explicit(&g_cut[i], cut, memory_order_relaxed);
  want(ARTS_EDT_QUEUE_CUT, start, "a cut");
}

static void e_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  struct arts_edt_s *self = arts_current_edt;
  atomic_store_explicit(&g_e, self, memory_order_relaxed);

  open_cut(self, CUT_P, g_block[B_P]);
  open_cut(self, CUT_K, g_block[B_K]);
  open_cut(self, CUT_F, g_block[B_F]);

  /* The state E found the held blocks in. */
  g_queued[PAIR_P] = g_block[B_P];
  g_twin[PAIR_P] = g_block[B_C];
  g_queued[PAIR_F] = g_block[B_F];
  g_twin[PAIR_F] = g_block[B_D];
  for (unsigned int i = PAIR_P; i <= PAIR_F; i++) {
    if (!hold_sample(g_queued[i], &g_queued_base[i]) ||
        !hold_sample(g_twin[i], &g_twin_base[i])) {
      fail("a block E holds has no descriptor");
    }
  }

  /* An obtain runs at the call whatever is parked. */
  for (unsigned int z = 0; z < NCREATEDBLOCKS; z++) {
    void *p = NULL;
    g_zblock[z] =
        arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
    if (g_zblock[z] == NULL_GUID || p == NULL) {
      fail("a block create under open cuts returned no block");
      arts_abort(1);
    }
    if (z == Z_Y) {
      for (uint64_t k = 0; k < BLOCK_WORDS; k++) {
        ((uint64_t *)p)[k] = written(k);
      }
    }
  }
  g_y = g_zblock[Z_Y];
  g_queued[PAIR_Y] = g_zblock[Z_Y];
  g_twin[PAIR_Y] = g_zblock[Z_Y3];
  g_queued[PAIR_Y2] = g_zblock[Z_Y2];
  g_twin[PAIR_Y2] = g_zblock[Z_Y5];
  for (unsigned int i = PAIR_Y; i <= PAIR_Y2; i++) {
    if (!hold_sample(g_queued[i], &g_queued_base[i]) ||
        !hold_sample(g_twin[i], &g_twin_base[i])) {
      fail("a block E created has no descriptor");
    }
  }
  open_cut(self, CUT_Y, g_zblock[Z_Y]);
  open_cut(self, CUT_Y2, g_zblock[Z_Y2]);
  open_cut(self, CUT_Y4, g_zblock[Z_Y4]);
  arts_edt_set_result(g_y);
  arts_event_hint_t latch1 = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t fresh = arts_event_create(&latch1);
  if (!event_installed(fresh, NULL)) {
    fail("an event create under open cuts did not install at the call");
  }
  g_created[CR_RESERVED] =
      arts_guid_reserve(ARTS_GUID_EDT, ARTS_HINT_CURRENT_RANK);
  if (g_created[CR_RESERVED] == NULL_GUID) {
    fail("a name reservation under open cuts returned no name");
  }

  PARKED(g_ev_a, "an event satisfy", arts_event_satisfy(g_ev_a, VALUE(PR_A)));
  PARKED(
      g_ev_b, "an event slot satisfy",
      arts_event_satisfy_slot(g_ev_b, VALUE(PR_B), ARTS_EVENT_LATCH_DECR_SLOT));

  /* C is named by no entry: its operations run at the call, behind the parked
   * ones, and any word of the block names it. */
  arts_db_publish(word_of(g_block[B_C], 1u));
  arts_db_downgrade_release(word_of(g_block[B_C], 2u));
  arts_db_release(word_of(g_block[B_C], 3u));
  /* So are the created twins': Y3 is published and downgraded, Y5 released and
   * Y6 destroyed, as Y, Y2 and Y4 are below. */
  arts_db_publish(word_of(g_zblock[Z_Y3], 1u));
  arts_db_downgrade_release(word_of(g_zblock[Z_Y3], 2u));
  arts_db_release(word_of(g_zblock[Z_Y5], 1u));
  keep_descriptor(D_Y6, g_zblock[Z_Y6]);
  arts_db_destroy(word_of(g_zblock[Z_Y6], 1u));

  PARKED(g_probe[PR_E].edt, "an EDT slot satisfy",
         arts_edt_satisfy_slot(g_probe[PR_E].edt, 0u, (arts_guid_t)VALUE(PR_E),
                               DB_MODE_SCALAR));
  PARKED(g_ev_f, "a registration, event to EDT",
         arts_event_add_dependence_to_edt(g_ev_f, g_probe[PR_F1].edt, 0u,
                                          DB_MODE_SCALAR));
  PARKED(g_ev_f, "a registration, event to event",
         arts_event_add_dependence_to_event(g_ev_f, g_ev_t1,
                                            ARTS_EVENT_LATCH_DECR_SLOT));
  PARKED(g_ev_f, "the polymorphic entry, event to EDT",
         arts_add_dependence(g_ev_f, g_probe[PR_F2].edt, 0u, DB_MODE_SCALAR));
  PARKED(g_ev_f, "the polymorphic entry, event to event",
         arts_add_dependence(g_ev_f, g_ev_t2, ARTS_EVENT_LATCH_DECR_SLOT,
                             DB_MODE_NULL));
  PARKED(g_probe[PR_V].edt, "the polymorphic entry, value to EDT",
         arts_add_dependence((arts_guid_t)VALUE(PR_V), g_probe[PR_V].edt, 0u,
                             DB_MODE_SCALAR));
  PARKED(g_ev_w, "the polymorphic entry, value to event",
         arts_add_dependence((arts_guid_t)VALUE(PR_W), g_ev_w,
                             ARTS_EVENT_LATCH_DECR_SLOT, DB_MODE_NULL));

  /* A channel pairs by arrival: the first registration takes the first
   * satisfy, a try the oldest satisfy not taken or nothing. */
  PARKED(g_ch, "a channel satisfy", arts_event_satisfy(g_ch, VALUE(PR_CH1)));
  PARKED(
      g_ch, "a channel slot satisfy",
      arts_event_satisfy_slot(g_ch, VALUE(PR_CH2), ARTS_EVENT_LATCH_DECR_SLOT));
  PARKED(g_ch, "a channel registration",
         arts_event_add_dependence_to_edt(g_ch, g_probe[PR_CH1].edt, 0u,
                                          DB_MODE_SCALAR));
  PARKED(g_ch, "a channel polymorphic registration",
         arts_add_dependence(g_ch, g_probe[PR_CH2].edt, 0u, DB_MODE_SCALAR));
  PARKED(g_ch, "a channel satisfy", arts_event_satisfy(g_ch, VALUE(PR_TR1)));
  PARKED(g_ch, "a try that finds a satisfy",
         arts_event_try_dependence_to_edt(g_ch, g_probe[PR_TR1].edt, 0u,
                                          DB_MODE_SCALAR));
  PARKED(g_ch, "a try that finds none",
         arts_event_try_dependence_to_edt(g_ch, g_probe[PR_TR2].edt, 0u,
                                          DB_MODE_SCALAR));

  /* An EDT create joins its group at the call, which E's group's latch shows,
   * and installs or is sent at its turn. */
  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  uint64_t which = CR_RUNS;
  g_created[CR_RUNS] =
      arts_edt_create(created_body, 1, &which, 0u, NULL, &hint);
  want(ARTS_EDT_QUEUE_OP, g_created[CR_RUNS], "an EDT create");
  g_created[CR_DESTROYED] =
      arts_edt_create(never_body, 0, NULL, 1u, NULL, &hint);
  want(ARTS_EDT_QUEUE_OP, g_created[CR_DESTROYED], "an EDT create");
  which = CR_RESERVED;
  hint.guid = g_created[CR_RESERVED];
  arts_guid_t named = arts_edt_create(created_body, 1, &which, 0u, NULL, &hint);
  if (named != g_created[CR_RESERVED]) {
    fail("a create under a reserved name returned another name");
  }
  want(ARTS_EDT_QUEUE_OP, g_created[CR_RESERVED], "an EDT create, reserved");

  /* P's operations name P's start whichever word they are given, so they wait
   * behind its cut, and P's release is one operation per slot that holds it;
   * K's destroy releases E's hold and then retires K. */
  arts_guid_t p_start = arts_db_start(g_block[B_P]);
  arts_guid_t k_start = arts_db_start(g_block[B_K]);
  PARKED(p_start, "a publish", arts_db_publish(word_of(g_block[B_P], 1u)));
  PARKED(p_start, "a downgrade",
         arts_db_downgrade_release(word_of(g_block[B_P], 2u)));
  arts_db_release(word_of(g_block[B_P], 3u));
  want(ARTS_EDT_QUEUE_OP, p_start, "a release, the owner slot");
  want(ARTS_EDT_QUEUE_OP, p_start, "a release, the alias slot");
  keep_descriptor(D_K, g_block[B_K]);
  arts_db_destroy(word_of(g_block[B_K], 1u));
  want(ARTS_EDT_QUEUE_OP, k_start, "a destroy's implicit release");
  want(ARTS_EDT_QUEUE_OP, k_start, "a destroy");

  /* The created holds: the write halves of Y's, the release of Y2's, and Y4's
   * destroy, whose release keeps the hold's handle for the destroy that
   * follows it. */
  arts_guid_t y_start = arts_db_start(g_zblock[Z_Y]);
  PARKED(y_start, "a publish of a created hold",
         arts_db_publish(word_of(g_zblock[Z_Y], 1u)));
  PARKED(y_start, "a downgrade of a created hold",
         arts_db_downgrade_release(word_of(g_zblock[Z_Y], 2u)));
  PARKED(arts_db_start(g_zblock[Z_Y2]), "a release of a created hold",
         arts_db_release(word_of(g_zblock[Z_Y2], 1u)));
  keep_descriptor(D_Y4, g_zblock[Z_Y4]);
  arts_db_destroy(word_of(g_zblock[Z_Y4], 1u));
  want(ARTS_EDT_QUEUE_OP, arts_db_start(g_zblock[Z_Y4]),
       "a destroy's implicit release of a created hold");
  want(ARTS_EDT_QUEUE_OP, arts_db_start(g_zblock[Z_Y4]),
       "a destroy of a created block");

  /* An event's destroy waits behind the entry that names the event and runs
   * at the call when none does.  An EDT's destroy waits behind every live
   * entry, the destroyed EDT's group included in what its home settles. */
  PARKED(g_ev_a, "the destroy of an event a parked satisfy names",
         arts_event_destroy(g_ev_a));
  arts_event_destroy(fresh);
  if (event_installed(fresh, NULL)) {
    fail("the destroy of an event no entry names did not take effect at the "
         "call");
  }
  PARKED(g_created[CR_DESTROYED], "the destroy of an EDT a parked create names",
         arts_edt_destroy(g_created[CR_DESTROYED]));
  PARKED(g_dead, "the destroy of an EDT no entry names",
         arts_edt_destroy(g_dead));

  /* The end: F is held and named by a cut, Y is E's created hold and named by
   * one, D is held and named by none (its release runs at the call). */
  want(ARTS_EDT_QUEUE_OP, arts_db_start(g_block[B_F]),
       "the end's release of F");
  want(ARTS_EDT_QUEUE_OP, arts_db_start(g_y), "the end's release of Y");
  want(ARTS_EDT_QUEUE_OP, g_e_guid, "the EDT's own retire");
  want(ARTS_EDT_QUEUE_OP, g_ce, "the completion satisfy");
  want(ARTS_EDT_QUEUE_OP, g_g2, "the group's DECR");
  atomic_store_explicit(&g_issued, 1u, memory_order_release);
}

static void check_list(struct arts_edt_queue_s *q) {
  if (atomic_load_explicit(&q->retired, memory_order_acquire) != 0u) {
    fail("an entry retired with every cut open");
  }
  unsigned int i = 0;
  for (struct arts_edt_queue_entry_s *e =
           atomic_load_explicit(&q->first, memory_order_acquire);
       e != NULL; e = atomic_load_explicit(&e->next, memory_order_acquire)) {
    uint8_t stage = atomic_load_explicit(&e->stage, memory_order_acquire);
    if (i >= g_nwant) {
      FAILF("the list holds entry %u (stage %u, object %lx), which no "
            "operation that must wait issued",
            i, (unsigned)stage, (unsigned long)e->obj);
      return;
    }
    if (stage != g_want[i].stage || e->obj != g_want[i].obj) {
      FAILF("entry %u of the list is stage %u on %lx, not %s (stage %u on "
            "%lx)",
            i, (unsigned)stage, (unsigned long)e->obj, g_want[i].what,
            (unsigned)g_want[i].stage, (unsigned long)g_want[i].obj);
      return;
    }
    i++;
  }
  if (i != g_nwant) {
    FAILF("the list ends at entry %u, short of %s: an operation that must "
          "wait ran at its call",
          i, g_want[i].what);
  }
}

/* An EDT whose one dependence has not been counted is installed and still
 * needs it. */
static void expect_waiting(arts_guid_t edt, const char *name) {
  unsigned int needed = 0;
  if (!edt_installed(edt, &needed)) {
    FAILF("%s is no longer installed: its dependence was satisfied at the "
          "call",
          name);
  } else if (needed != 1u) {
    FAILF("%s counted its dependence at the call (%u still needed)", name,
          needed);
  }
}

static void check_open(struct arts_edt_queue_s *q) {
  check_list(q);
  if (!edt_installed(g_e_guid, NULL)) {
    fail("E was retired with its cuts open");
  }
  for (unsigned int i = 0; i < NPROBES; i++) {
    expect_waiting(g_probe[i].edt, g_probe[i].name);
  }
  for (unsigned int i = 0; i < NCREATED; i++) {
    if (edt_installed(g_created[i], NULL)) {
      FAILF("the EDT created as number %u was installed at the create's call",
            i);
    }
  }
  expect_waiting(g_dead, "the EDT whose destroy waits");
  if (!event_installed(g_ev_a, NULL)) {
    fail("the destroy of an event with a parked satisfy took effect at the "
         "call");
  }
  for (unsigned int i = 0; i < NPAIRS; i++) {
    struct hold q, t;
    if (!hold_sample(g_queued[i], &q) || !hold_sample(g_twin[i], &t)) {
      FAILF("block %s or its twin has no descriptor", g_pair_name[i]);
      continue;
    }
    struct hold dq = hold_delta(q, g_queued_base[i]);
    if (dq.version != 0u || dq.writers != 0u) {
      FAILF("block %s changed while its cut is open (version %lu, writers %d)",
            g_pair_name[i], (unsigned long)dq.version, (int)dq.writers);
    }
    struct hold dt = hold_delta(t, g_twin_base[i]);
    if (dt.version != g_moves[i].version || dt.writers != g_moves[i].writers) {
      FAILF("the twin of block %s moved by (version %lu, writers %d) at the "
            "call, not by (%lu, %d)",
            g_pair_name[i], (unsigned long)dt.version, (int)dt.writers,
            (unsigned long)g_moves[i].version, (int)g_moves[i].writers);
    }
  }
  if (!hold_sample(g_block[B_K], &(struct hold){0}) ||
      !hold_sample(g_zblock[Z_Y4], &(struct hold){0})) {
    fail("a block whose destroy waits is gone");
  }
  int32_t latch = 0;
  if (!event_installed(g_g2, &latch)) {
    fail("E's group is gone");
  } else if (latch != 6) {
    FAILF("E's group counts %d, not 6 (its hold, E, the three EDTs E created "
          "and the member whose destroy waits)",
          (int)latch);
  }
  if (!event_installed(g_ce, &latch)) {
    fail("E's completion event is gone");
  } else if (latch != 1) {
    fail("E's completion event fired with its cuts open");
  }
  if (atomic_load_explicit(&g_cce_runs, memory_order_acquire) != 0u) {
    fail("the completion's consumer ran with E's cuts open");
  }
}

static void x_body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  wait_nonzero(&g_issued);
  struct arts_edt_s *e = atomic_load_explicit(&g_e, memory_order_relaxed);
  struct arts_edt_queue_s *q = e->q;
  /* The END claim is the producer's last: the list is complete from it on. */
  while ((atomic_load_explicit(&q->qw, memory_order_acquire) &
          ARTS_EDT_QUEUE_END) == 0u) {
    sched_yield();
  }
  check_open(q);

  struct arts_cut_s *cut[NCUTS];
  for (unsigned int i = 0; i < NCUTS; i++) {
    cut[i] = atomic_load_explicit(&g_cut[i], memory_order_relaxed);
  }
  atomic_store_explicit(&g_t_close, stamp(), memory_order_relaxed);
  /* The head record last: each earlier close leaves the list parked. */
  for (unsigned int i = NCUTS; i-- > 0;) {
    if (arts_edt_queue_unit(cut[i])) {
      arts_edt_queue_continue(cut[i], NULL);
    }
  }
  /* E, its records and its queue belong to the queue from here on. */
  arts_event_satisfy_slot(g_g1, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
  arts_event_satisfy_slot(g_g2, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

static void shutdown_e_body(uint32_t paramc, const uint64_t *paramv,
                            uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  struct arts_edt_s *self = arts_current_edt;
  open_cut(self, CUT_P, depv[0].guid);
  arts_edt_satisfy_slot(g_probe[0].edt, 0u, NULL_GUID, DB_MODE_SCALAR);
  /* The list is the open cut and the parked satisfy behind it, nothing
   * retired; no other EDT of this run opens a cut, so they are the rank's
   * only live entries, and the end that follows runs nothing more of E. */
  struct arts_edt_queue_s *q = self->q;
  struct arts_edt_queue_entry_s *head =
      atomic_load_explicit(&q->first, memory_order_acquire);
  struct arts_edt_queue_entry_s *op =
      atomic_load_explicit(&head->next, memory_order_acquire);
  if (op == NULL) {
    fail("a satisfy issued under an open cut was not parked");
  } else if (atomic_load_explicit(&head->stage, memory_order_acquire) !=
                 ARTS_EDT_QUEUE_CUT ||
             head->obj != arts_db_start(depv[0].guid) ||
             atomic_load_explicit(&op->stage, memory_order_acquire) !=
                 ARTS_EDT_QUEUE_OP ||
             op->obj != g_probe[0].edt ||
             atomic_load_explicit(&op->next, memory_order_acquire) != NULL) {
    fail("the list is not the cut and the satisfy parked behind it");
  }
  if (atomic_load_explicit(&q->retired, memory_order_acquire) != 0u ||
      atomic_load_explicit(&head->u.cut.done, memory_order_acquire) != 0u) {
    fail("an entry retired, or the cut closed, with its answer never given");
  }
#ifdef ARTS_DEBUG_TEARDOWN
  if (arts_edt_queue_entries_live() != 2u) {
    FAILF("the rank counts %lu live queue entries, not the cut and the parked "
          "satisfy",
          (unsigned long)arts_edt_queue_entries_live());
  }
#endif
  expect_waiting(g_probe[0].edt, "the EDT whose satisfy was parked");
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_queue_entries_parked shutdown at the call with one "
                "satisfy parked\n");
  }
  arts_shutdown();
}

/* Two publishes of `block`, held by the running EDT, parked behind a cut on it
 * and run at its close. */
static void publish_parked(struct arts_edt_s *self, unsigned int i,
                           arts_guid_t block, const char *what) {
  struct hold base, now;
  if (!hold_sample(block, &base)) {
    FAILF("%s has no descriptor", what);
    return;
  }
  open_cut(self, i, block);
  struct arts_edt_queue_s *q = self->q;
  uint64_t before = q->appended;
  arts_db_publish(block);
  arts_db_publish(block);
  if (q->appended != before + 2u) {
    FAILF("%s: %lu of two publishes were parked", what,
          (unsigned long)(q->appended - before));
  }
  (void)hold_sample(block, &now);
  if (now.version != base.version || now.writers != base.writers) {
    FAILF("%s changed while its cut is open", what);
  }
  struct arts_cut_s *cut =
      atomic_load_explicit(&g_cut[i], memory_order_relaxed);
  if (arts_edt_queue_unit(cut)) {
    arts_edt_queue_continue(cut, NULL);
  }
  (void)hold_sample(block, &now);
  if (atomic_load_explicit(&q->retired, memory_order_acquire) != q->appended) {
    FAILF("%s: a parked publish is still live after the close", what);
  }
  if (now.version != base.version + 2u || now.writers != base.writers) {
    FAILF("%s moved by (version %lu, writers %d) once its cut closed, not by "
          "(2, 0) as two publishes leave it",
          what, (unsigned long)(now.version - base.version),
          (int)(now.writers - base.writers));
  }
}

static void publish_e_body(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  struct arts_edt_s *self = arts_current_edt;
  publish_parked(self, CUT_P, depv[0].guid, "the block of the dependence");
  void *p = NULL;
  arts_guid_t y = arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                                 &(arts_db_hint_t){.rank = 0});
  publish_parked(self, CUT_Y, y, "the created block");
}

static void publish_fin_body(uint32_t paramc, const uint64_t *paramv,
                             uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: edt_queue_entries_parked publish\n");
  }
  arts_shutdown();
}

static arts_guid_t make_block(void) {
  void *p = NULL;
  arts_guid_t b =
      arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
  arts_db_release(b);
  return b;
}

/* An EDT of one parameter and `depc` dependences, in `group` (NULL_GUID: the
 * creator's, none for the main EDT). */
static arts_guid_t make_edt(arts_edt_t body, uint64_t param, uint32_t depc,
                            arts_guid_t group) {
  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  hint.group = group;
  return arts_edt_create(body, 1, &param, depc, NULL, &hint);
}

static void make_probe(unsigned int i, const char *name, uint64_t want_value) {
  g_probe[i].name = name;
  g_probe[i].want = want_value;
  g_probe[i].edt = make_edt(probe_body, i, 1u, g_g1);
}

static void main_shutdown(void) {
  arts_guid_t block = make_block();
  g_probe[0].name = "the EDT whose satisfy was parked";
  g_probe[0].edt = make_edt(never_body, 0u, 1u, NULL_GUID);
  arts_guid_t e = arts_edt_create(shutdown_e_body, 0, NULL, 1u, NULL, NULL);
  arts_add_dependence(block, e, 0u, DB_MODE_RW);
}

static void main_publish(void) {
  if (arts_get_total_ranks() < 2u) {
    fail("the shape \"publish\" needs two ranks: one rank's publish leaves no "
         "trace");
    arts_shutdown();
    return;
  }
  arts_event_hint_t latch1 = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t done = arts_event_create(&latch1);
  arts_guid_t fin = arts_edt_create(
      publish_fin_body, 0, NULL, 1u, NULL,
      &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(done, fin, 0u, DB_MODE_SCALAR);
  void *p = NULL;
  arts_guid_t block =
      arts_db_create(&p, BLOCK_BYTES, ARTS_DB, ARTS_DB_PROP_NONE,
                     &(arts_db_hint_t){.rank = 0});
  arts_db_release(block);
  arts_guid_t e = arts_edt_create(
      publish_e_body, 0, NULL, 1u, NULL,
      &(arts_edt_hint_t){
          .rank = 0, .completion_event = done, .worker = ARTS_HINT_ANY_WORKER});
  arts_add_dependence(block, e, 0u, DB_MODE_RW);
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  const char *const *argv = (const char *const *)(uintptr_t)paramv[1];
  if (paramv[0] > 1u && strcmp(argv[1], "shutdown") == 0) {
    main_shutdown();
    return;
  }
  if (paramv[0] > 1u && strcmp(argv[1], "publish") == 0) {
    main_publish();
    return;
  }
  for (unsigned int b = 0; b < NBLOCKS; b++) {
    g_block[b] = make_block();
    if (arts_db_start(word_of(g_block[b], 3u)) != g_block[b]) {
      fail("a word inside a block does not name the block's start");
    }
  }

  arts_event_hint_t latch1 = ARTS_EVENT_HINT_LATCH(1);
  g_g1 = arts_event_create(&latch1);
  g_g2 = arts_event_create(&latch1);
  g_ce = arts_event_create(&latch1);
  arts_guid_t fin = arts_edt_create(fin_body, 0, NULL, 2u, NULL, NULL);
  arts_add_dependence(g_g1, fin, 0u, DB_MODE_SCALAR);
  arts_add_dependence(g_g2, fin, 1u, DB_MODE_SCALAR);

  g_ev_a = arts_event_create(&latch1);
  g_ev_b = arts_event_create(&latch1);
  g_ev_f = arts_event_create(&latch1);
  g_ev_t1 = arts_event_create(&latch1);
  g_ev_t2 = arts_event_create(&latch1);
  g_ev_w = arts_event_create(&latch1);
  arts_event_hint_t channel = ARTS_EVENT_HINT_CHANNEL;
  g_ch = arts_event_create(&channel);
  /* A fired event serves a late registration at once from the data it keeps. */
  arts_event_satisfy(g_ev_f, (arts_guid_t)V_FIRED);

  make_probe(PR_A, "the dependent of the satisfied event", VALUE(PR_A));
  make_probe(PR_B, "the dependent of the slot-satisfied event", VALUE(PR_B));
  make_probe(PR_E, "the EDT whose slot was satisfied", VALUE(PR_E));
  make_probe(PR_F1, "the EDT registered on a fired event", V_FIRED);
  make_probe(PR_F2, "the EDT registered polymorphically on a fired event",
             V_FIRED);
  make_probe(PR_T1, "the dependent of an event registered on an event",
             V_FIRED);
  make_probe(PR_T2, "the dependent of an event registered polymorphically",
             V_FIRED);
  make_probe(PR_V, "the EDT satisfied by a value", VALUE(PR_V));
  make_probe(PR_W, "the dependent of an event satisfied by a value",
             VALUE(PR_W));
  make_probe(PR_CH1, "the first registration on the channel", VALUE(PR_CH1));
  make_probe(PR_CH2, "the second registration on the channel", VALUE(PR_CH2));
  make_probe(PR_TR1, "the try that finds the oldest satisfy", VALUE(PR_TR1));
  make_probe(PR_TR2, "the try that finds none", NULL_GUID);
  arts_add_dependence(g_ev_a, g_probe[PR_A].edt, 0u, DB_MODE_SCALAR);
  arts_add_dependence(g_ev_b, g_probe[PR_B].edt, 0u, DB_MODE_SCALAR);
  arts_add_dependence(g_ev_t1, g_probe[PR_T1].edt, 0u, DB_MODE_SCALAR);
  arts_add_dependence(g_ev_t2, g_probe[PR_T2].edt, 0u, DB_MODE_SCALAR);
  arts_add_dependence(g_ev_w, g_probe[PR_W].edt, 0u, DB_MODE_SCALAR);

  g_dead = make_edt(never_body, 0u, 1u, g_g2);
  arts_guid_t cce = make_edt(cce_body, 0u, 1u, g_g1);
  arts_add_dependence(g_ce, cce, 0u, DB_MODE_RO);

  arts_edt_create(x_body, 0, NULL, 0u, NULL, NULL);

  arts_edt_hint_t hint = ARTS_EDT_HINT_DEFAULTS;
  hint.group = g_g2;
  hint.completion_event = g_ce;
  g_e_guid = arts_edt_create(e_body, 0, NULL, NSLOTS, NULL, &hint);
  for (unsigned int i = 0; i < NSLOTS; i++) {
    arts_add_dependence(g_block[k_slot[i].block], g_e_guid, i, k_slot[i].mode);
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
