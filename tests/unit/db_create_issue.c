/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* db_create_issue — every create path of a data block, from EDTs on every
 * rank, names the block at its home, leaves the home's roster as the create's
 * hold dictates, and leaves a block every protocol serves and destroys.
 *
 * A scenario is a creating rank c, a home h in {c, c+1, c+2} (mod the rank
 * count; c+2 only where there are three ranks or more), a mode (the creator's
 * hold, or ARTS_DB_PROP_NO_ACQUIRE) and a size (0, 64, 65536 bytes, and, but
 * where the build keeps payloads in the CXL store, 16 GiB, whose two
 * scenarios per creator and home both take no hold).  Its creator EDT runs on
 * c and creates the block homed on h.  A create homed on another rank names
 * the block from c's supply of h's names of its class, and takes the
 * creator's hold without waiting for anything from h: when it returns, c's
 * descriptor is installed for a create that takes the hold, and none for one
 * that takes no hold (a create homed on c installs h's).  The 16 GiB class
 * gives each other rank a share of at most one name, so a second create of
 * it from c homed on h takes a name of a batch h handed c, or waits for one.
 * With the hold the creator writes pattern P0 and releases.  The creator of a
 * 16 GiB block then makes a DB-free EDT on h that waits until h installed the
 * block and finds no creator on its roster, and a destroyer on c after it;
 * every other creator makes, in order:
 *   - a reader on h holding the block RO, before any other rank touches it:
 *     it checks P0 (with the hold) and reads the home's roster, which must
 *     name an acquiring creator other than h and no NO_ACQUIRE creator;
 *   - a writer on w (RW; with the hold it checks P0 first), which writes P1,
 *     w being another rank than h for a NO_ACQUIRE block, whose first writer
 *     it is;
 *   - readers on c and on h, which read P1;
 *   - a destroyer on c, after both readers.
 * Every destroyer also waits for every creator's completion (a latch the
 * creators' completions count down), so the end, which follows the destroys,
 * follows every operation a creator issued.
 * Every name is a start of the class of its block's length.  All the blocks
 * are alive at once, so the names, which a destroy hands back for the next
 * create, are pairwise distinct.
 * A zero-size block's pointer is NULL on every rank.  Every creator gives its
 * block's name to one collector EDT as the value of a DB_MODE_SCALAR slot, and
 * the names must be pairwise distinct.  After all destroys every rank's route
 * table holds none of the blocks; where the build counts the descriptors a
 * rank ended (ARTS_DEBUG_DB_QUARANTINE) a rank ended exactly one per block it
 * held a descriptor of (the ranks c, h and w; h alone for a 16 GiB block),
 * and where it counts destroy
 * rounds (ARTS_DEBUG_LANDING_BALANCE) a rank started one round per block it
 * homes and has none outstanding; where it also counts the names issued and
 * not handed back (ARTS_DEBUG_DB_NAME_QUARANTINE) that count is, once the
 * rounds ended, the count the rank had before the first create.  Every EDT
 * but main_edt and the one that ends the run is in one group (what a member
 * creates joins it), and a DB-free EDT that waits for the group and for every
 * rank's verdict ends the run, so the end follows the completion of every EDT
 * but main_edt.
 *
 * Every wait is bounded at 20 s and fails the run at its bound.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../test_failure_status.h"
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/db.h"
#include "arts/gas/db_names.h"
#include "arts/gas/guid.h"
#include "arts/gas/route_table.h"
#include "arts/utils/shared.h"
#include "arts/utils/stdatomic_compat.h"

#define WAIT_MS 20000L
#define TAG_P0 0xA5u
#define TAG_P1 0x5Au
/* A class with a share of at most one name per other rank on two ranks and
 * none on four; its blocks take no hold, so no payload is ever allocated. */
#define BIG ((uint64_t)16u << 30)

#if defined(ARTS_USE_CXL)
#define NSIZES 3u
static const uint64_t k_sizes[NSIZES] = {0u, 64u, 65536u};
#else
#define NSIZES 4u
static const uint64_t k_sizes[NSIZES] = {0u, 64u, 65536u, BIG};
#endif

#if defined(ARTS_DEBUG_DB_QUARANTINE)
static _Atomic(uint64_t) g_base_ended;
#endif
#if defined(ARTS_DEBUG_LANDING_BALANCE)
static _Atomic(uint64_t) g_base_started;
#endif
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
static _Atomic(uint64_t) g_base_issued;
#endif

struct scen_s {
  unsigned int c, h, w;
  bool hold;
  uint64_t size;
};

static unsigned int offsets(unsigned int n) { return n >= 3u ? 3u : 2u; }

static unsigned int scen_count(unsigned int n) {
  return n * offsets(n) * 2u * NSIZES;
}

static struct scen_s scen_of(unsigned int s, unsigned int n) {
  struct scen_s sc;
  sc.size = k_sizes[s % NSIZES];
  s /= NSIZES;
  sc.hold = (s % 2u) == 0u && sc.size != BIG;
  s /= 2u;
  unsigned int off = s % offsets(n);
  sc.c = s / offsets(n);
  sc.h = (sc.c + off) % n;
  sc.w = sc.hold ? (sc.c + 1u) % n : (sc.h + 1u) % n;
  return sc;
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void fail(const char *what, unsigned int s) {
  arts_printf("FAIL: db_create_issue scenario %u rank %u: %s\n", s,
              arts_get_current_rank(), what);
  arts_test_fail();
}

/* An EDT in `group` (NULL_GUID: the creator's current group).  Which rank does
 * what is the scenario, and bodies read their rank's directory, route table and
 * counts: the EDT names a worker, which keeps its body on `rank`. */
static arts_guid_t edt_in(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event, arts_guid_t group) {
  arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
  static _Atomic(unsigned int) turn;
  h.rank = rank;
  h.worker = atomic_fetch_add_explicit(&turn, 1u, memory_order_relaxed) %
             (arts_get_first_worker(rank + 1u) - arts_get_first_worker(rank));
  h.completion_event = completion_event;
  h.group = group;
  return arts_edt_create(fn, paramc, paramv, depc, NULL, &h);
}

static arts_guid_t edt_on(arts_edt_t fn, unsigned int rank, uint32_t paramc,
                          const uint64_t *paramv, uint32_t depc,
                          arts_guid_t completion_event) {
  return edt_in(fn, rank, paramc, paramv, depc, completion_event, NULL_GUID);
}

static arts_guid_t latch_on(unsigned int rank, int32_t n) {
  arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(n);
  h.rank = rank;
  return arts_event_create(&h);
}

static uint8_t pat(uint8_t tag, unsigned int s, uint64_t i) {
  return (uint8_t)(tag + s * 13u + i * 7u);
}

static void fill(void *p, uint64_t size, uint8_t tag, unsigned int s) {
  uint8_t *b = (uint8_t *)p;
  for (uint64_t i = 0; i < size; i++) {
    b[i] = pat(tag, s, i);
  }
}

static bool holds(const void *p, uint64_t size, uint8_t tag, unsigned int s) {
  const uint8_t *b = (const uint8_t *)p;
  for (uint64_t i = 0; i < size; i++) {
    if (b[i] != pat(tag, s, i)) {
      return false;
    }
  }
  return true;
}

/* The pointer a dependence of a block of this size carries: NULL for a
 * zero-size block, storage otherwise. */
static bool storage_ok(const arts_edt_dep_t *dep, uint64_t size) {
  return size == 0u ? dep->ptr == NULL : dep->ptr != NULL;
}

static bool on_roster(struct arts_db_s *db, unsigned int rank) {
#if defined(ARTS_VALIDITY_FLUSH)
  const unsigned int bits = 8u * (unsigned int)sizeof(unsigned long);
  if (db->sharers == NULL || rank / bits >= db->sharer_words) {
    return false;
  }
  return (atomic_load_explicit(&db->sharers[rank / bits],
                               memory_order_relaxed) >>
          (rank % bits)) &
         1ul;
#else
  struct arts_rank_bitset_cursor_s cur =
      arts_rank_bitset_cursor(&db->cached_ranks);
  unsigned int r;
  while (arts_rank_bitset_next(&cur, &r)) {
    if (r == rank) {
      return true;
    }
  }
  return false;
#endif
}

/* runs on the home. depv: B (RO). paramv: s */
static void home_reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                        arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int s = (unsigned int)paramv[0];
  unsigned int n = arts_get_total_ranks();
  struct scen_s sc = scen_of(s, n);
  if (!storage_ok(&depv[0], sc.size)) {
    fail("the home's first reader got the wrong storage", s);
  } else if (sc.hold && sc.size > 0u &&
             !holds(depv[0].ptr, sc.size, TAG_P0, s)) {
    fail("the home's first reader did not read the creator's bytes", s);
  }
  if (sc.c == sc.h) {
    return;
  }
  arts_shared_ptr_t h = arts_route_table_lookup_db(depv[0].guid);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  if (db == NULL || !db->home_initialized) {
    fail("the home holds no directory for the block", s);
  } else if (sc.hold && !on_roster(db, sc.c)) {
    fail("an acquiring creator is not on the home's roster", s);
  } else if (!sc.hold && on_roster(db, sc.c)) {
    fail("a NO_ACQUIRE creator is on the home's roster", s);
  }
  arts_shared_release(&h);
}

/* runs on w. depv: B (RW), the reader's completion. paramv: s */
static void writer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int s = (unsigned int)paramv[0];
  struct scen_s sc = scen_of(s, arts_get_total_ranks());
  if (!storage_ok(&depv[0], sc.size)) {
    fail("the writer got the wrong storage", s);
    return;
  }
  if (sc.size == 0u) {
    return;
  }
  if (sc.hold && !holds(depv[0].ptr, sc.size, TAG_P0, s)) {
    fail("the writer did not read the creator's bytes", s);
  }
  fill(depv[0].ptr, sc.size, TAG_P1, s);
}

/* runs on h, DB-free, re-creating itself until h installed a block that
 * takes no hold, which it holds as no creator's.  paramv: s, B, the event the
 * destroyer waits on, the clock at the first poll */
static void big_home_check(uint32_t paramc, const uint64_t *paramv,
                           uint32_t depc, arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int s = (unsigned int)paramv[0];
  struct scen_s sc = scen_of(s, arts_get_total_ranks());
  uint64_t since = paramv[3] != 0u ? paramv[3] : (uint64_t)now_ms();
  arts_shared_ptr_t h = arts_route_table_lookup_db((arts_guid_t)paramv[1]);
  struct arts_db_s *db = (struct arts_db_s *)arts_shared_get(h);
  if (db == NULL) {
    arts_shared_release(&h);
    if (now_ms() - (long)since > WAIT_MS) {
      fail("the home never installed the block", s);
      arts_event_satisfy((arts_guid_t)paramv[2], NULL_GUID);
      return;
    }
    uint64_t pv[4] = {paramv[0], paramv[1], paramv[2], since};
    (void)edt_on(big_home_check, sc.h, 4, pv, 0, NULL_GUID);
    return;
  }
  if (!db->home_initialized) {
    fail("the home holds no directory for the block", s);
  } else if (sc.c != sc.h && on_roster(db, sc.c)) {
    fail("a NO_ACQUIRE creator is on the home's roster", s);
  }
  arts_shared_release(&h);
  arts_event_satisfy((arts_guid_t)paramv[2], NULL_GUID);
}

/* runs on c and on h. depv: B (RO), the writer's completion. paramv: s */
static void reader(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int s = (unsigned int)paramv[0];
  struct scen_s sc = scen_of(s, arts_get_total_ranks());
  if (!storage_ok(&depv[0], sc.size)) {
    fail("a final reader got the wrong storage", s);
  } else if (sc.size > 0u && !holds(depv[0].ptr, sc.size, TAG_P1, s)) {
    fail("a final reader did not read the writer's bytes", s);
  }
}

/* runs on c. depv: the readers' completion (for a 16 GiB block the home's
 * check), the creators' latch. paramv: B */
static void destroyer(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  arts_db_destroy((arts_guid_t)paramv[0]);
}

/* runs on c, its completion counting the creators' latch down. depv: the
 * start. paramv: s, the collector, the destroys' latch, the creators' latch */
static void creator(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                    arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  unsigned int s = (unsigned int)paramv[0];
  arts_guid_t collector = (arts_guid_t)paramv[1];
  arts_guid_t destroyed = (arts_guid_t)paramv[2];
  arts_guid_t created = (arts_guid_t)paramv[3];
  struct scen_s sc = scen_of(s, n);
  if (arts_get_current_rank() != sc.c) {
    fail("the creator EDT runs on the wrong rank", s);
  }
  arts_db_hint_t dh = ARTS_DB_HINT_DEFAULTS;
  dh.rank = sc.h;
  void *p = NULL;
  arts_guid_t g = arts_db_create(
      &p, sc.size, ARTS_DB,
      sc.hold ? ARTS_DB_PROP_NONE : ARTS_DB_PROP_NO_ACQUIRE, &dh);
  if (g == NULL_GUID) {
    fail("the create returned no name", s);
    arts_shutdown();
    return;
  }
  if (arts_guid_get_rank(g) != sc.h) {
    fail("the name's rank field is not the home", s);
  }
  if (arts_db_size_bound(g) < sc.size) {
    fail("the name's size bound does not cover the size", s);
  }
  if (arts_db_start(g) != g ||
      ARTS_GUID_DB_GET_SZHINT(g) != arts_db_szhint_encode(sc.size)) {
    fail("the name is not a start of its length's class", s);
  }
  if (sc.hold && sc.size > 0u) {
    if (p == NULL) {
      fail("the create's hold returned no storage", s);
    } else {
      fill(p, sc.size, TAG_P0, s);
    }
  } else if (p != NULL) {
    fail("a create with no hold or no bytes returned storage", s);
  }
  /* The create waits for nothing from the home: a creator that takes the hold
   * installed its own descriptor before the create left, one that takes none
   * built nothing, and a create homed here installed the home's. */
  arts_shared_ptr_t ih = arts_route_table_lookup_db(g);
  bool installed = arts_shared_get(ih) != NULL;
  arts_shared_release(&ih);
  if (installed != (sc.hold || sc.c == sc.h)) {
    fail(installed ? "a create that took no hold installed a descriptor on "
                     "its rank"
                   : "the create returned with no descriptor installed",
         s);
  }
  if (sc.hold) {
    arts_db_release(g);
  }
  arts_edt_satisfy_slot(collector, s, g, DB_MODE_SCALAR);

  uint64_t pv[1] = {s};
  if (sc.size == BIG) {
    arts_guid_t checked = latch_on(sc.c, 1);
    uint64_t dpv[1] = {(uint64_t)g};
    arts_guid_t d = edt_on(destroyer, sc.c, 1, dpv, 2, destroyed);
    arts_add_dependence(checked, d, 0, DB_MODE_SCALAR);
    arts_add_dependence(created, d, 1, DB_MODE_SCALAR);
    uint64_t bpv[4] = {s, (uint64_t)g, (uint64_t)checked, 0u};
    (void)edt_on(big_home_check, sc.h, 4, bpv, 0, NULL_GUID);
    return;
  }
  arts_guid_t home_done = latch_on(sc.c, 1);
  arts_guid_t write_done = latch_on(sc.c, 1);
  arts_guid_t reads_done = latch_on(sc.c, 2);

  arts_guid_t hr = edt_on(home_reader, sc.h, 1, pv, 1, home_done);
  arts_add_dependence(g, hr, 0, DB_MODE_RO);

  arts_guid_t w = edt_on(writer, sc.w, 1, pv, 2, write_done);
  arts_add_dependence(g, w, 0, DB_MODE_RW);
  arts_add_dependence(home_done, w, 1, DB_MODE_SCALAR);

  arts_guid_t rc = edt_on(reader, sc.c, 1, pv, 2, reads_done);
  arts_add_dependence(g, rc, 0, DB_MODE_RO);
  arts_add_dependence(write_done, rc, 1, DB_MODE_SCALAR);
  arts_guid_t rh = edt_on(reader, sc.h, 1, pv, 2, reads_done);
  arts_add_dependence(g, rh, 0, DB_MODE_RO);
  arts_add_dependence(write_done, rh, 1, DB_MODE_SCALAR);

  uint64_t dpv[1] = {(uint64_t)g};
  arts_guid_t d = edt_on(destroyer, sc.c, 1, dpv, 2, destroyed);
  arts_add_dependence(reads_done, d, 0, DB_MODE_SCALAR);
  arts_add_dependence(created, d, 1, DB_MODE_SCALAR);
}

/* runs on every rank, before any create. paramv: none */
static void baseline(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                     arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
#if defined(ARTS_DEBUG_DB_QUARANTINE)
  atomic_store_explicit(&g_base_ended, arts_db_descriptors_ended(),
                        memory_order_relaxed);
#endif
#if defined(ARTS_DEBUG_LANDING_BALANCE)
  atomic_store_explicit(&g_base_started, arts_db_destroy_rounds_started(),
                        memory_order_relaxed);
#endif
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE) &&                                  \
    defined(ARTS_DEBUG_LANDING_BALANCE)
  atomic_store_explicit(&g_base_issued, arts_db_names_issued(),
                        memory_order_relaxed);
#endif
}

/* runs on every rank once every block was destroyed. paramv: the final latch,
 * the clock at the first poll (0 before it), the blocks' names */
static void settle(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  unsigned int me = arts_get_current_rank();
  unsigned int ns = scen_count(n);
  arts_guid_t final_latch = (arts_guid_t)paramv[0];
  uint64_t since = paramv[1] ? paramv[1] : (uint64_t)now_ms();
  bool pending = false;
  bool done = false;
  for (unsigned int s = 0; s < ns; s++) {
    arts_shared_ptr_t h =
        arts_route_table_lookup_db((arts_guid_t)paramv[2 + s]);
    if (arts_shared_get(h) != NULL) {
      pending = true;
    }
    arts_shared_release(&h);
  }
#if defined(ARTS_DEBUG_DB_QUARANTINE) || defined(ARTS_DEBUG_LANDING_BALANCE)
  uint64_t held = 0u, homed = 0u;
  for (unsigned int s = 0; s < ns; s++) {
    struct scen_s sc = scen_of(s, n);
    held += sc.size == BIG                             ? (me == sc.h ? 1u : 0u)
            : (me == sc.c || me == sc.h || me == sc.w) ? 1u
                                                       : 0u;
    homed += me == sc.h ? 1u : 0u;
  }
#endif
#if defined(ARTS_DEBUG_DB_QUARANTINE)
  uint64_t ended = arts_db_descriptors_ended() -
                   atomic_load_explicit(&g_base_ended, memory_order_relaxed);
  if (ended > held) {
    arts_printf("FAIL: db_create_issue rank %u ended %lu descriptors, "
                "expected %lu\n",
                me, (unsigned long)ended, (unsigned long)held);
    arts_test_fail();
    done = true;
  } else if (ended < held) {
    pending = true;
  }
#endif
#if defined(ARTS_DEBUG_LANDING_BALANCE)
  /* started before outstanding: a zero outstanding read once started reached
   * its expected value is the rounds' end, not a zero from before their
   * start. */
  uint64_t started =
      arts_db_destroy_rounds_started() -
      atomic_load_explicit(&g_base_started, memory_order_relaxed);
  if (started > homed) {
    arts_printf("FAIL: db_create_issue rank %u started %lu destroy rounds, "
                "expected %lu\n",
                me, (unsigned long)started, (unsigned long)homed);
    arts_test_fail();
    done = true;
  } else if (started < homed || arts_db_destroy_rounds_outstanding() != 0) {
    pending = true;
  }
#if defined(ARTS_DEBUG_DB_NAME_QUARANTINE)
  /* The rounds ended, and each handed its name back before it ended. */
  if (!pending && !done) {
    uint64_t issued = arts_db_names_issued();
    uint64_t base = atomic_load_explicit(&g_base_issued, memory_order_relaxed);
    if (issued != base) {
      arts_printf("FAIL: db_create_issue rank %u counts %lu names issued and "
                  "not handed back after every block was destroyed, %lu "
                  "before the first create\n",
                  me, (unsigned long)issued, (unsigned long)base);
      arts_test_fail();
      done = true;
    }
  }
#endif
#endif
  if (!pending) {
    done = true;
  } else if (!done && now_ms() - (long)since > WAIT_MS) {
    arts_printf("FAIL: db_create_issue rank %u: a destroyed block is still "
                "installed, a descriptor not ended or a round open\n",
                me);
    arts_test_fail();
    done = true;
  }
  if (done) {
    arts_event_satisfy(final_latch, NULL_GUID);
    return;
  }
  uint64_t pv[2u + ns];
  memcpy(pv, paramv, sizeof(pv));
  pv[1] = since;
  (void)edt_on(settle, me, 2u + ns, pv, 0, NULL_GUID);
}

/* runs on rank 0. depv: every block's name (values), the destroys' latch.
 * paramv: the final latch */
static void collector(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                      arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  unsigned int n = arts_get_total_ranks();
  unsigned int ns = scen_count(n);
  for (unsigned int i = 0; i < ns; i++) {
    for (unsigned int j = i + 1u; j < ns; j++) {
      if (depv[i].guid == depv[j].guid) {
        arts_printf("FAIL: db_create_issue scenarios %u and %u were given "
                    "the same name\n",
                    i, j);
        arts_test_fail();
      }
    }
  }
  uint64_t pv[2u + ns];
  pv[0] = paramv[0];
  pv[1] = 0u;
  for (unsigned int i = 0; i < ns; i++) {
    pv[2 + i] = (uint64_t)depv[i].guid;
  }
  for (unsigned int r = 0; r < n; r++) {
    (void)edt_on(settle, r, 2u + ns, pv, 0, NULL_GUID);
  }
}

/* runs on rank 0, DB-free, once every rank settled and every EDT of the test
 * completed */
static void finish(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                   arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  if (arts_test_status() == 0) {
    arts_printf("PASS: db_create_issue %u blocks on %u ranks named at their "
                "homes, distinct, served and destroyed\n",
                scen_count(arts_get_total_ranks()), arts_get_total_ranks());
  }
  arts_shutdown();
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int n = arts_get_total_ranks();
  if (n < 2u || arts_get_current_rank() != 0u) {
    arts_printf("FAIL: db_create_issue needs two ranks, main on rank 0\n");
    arts_test_fail();
    arts_shutdown();
    return;
  }
  unsigned int ns = scen_count(n);
  arts_guid_t final_latch = latch_on(0u, (int32_t)n);
  arts_guid_t start = latch_on(0u, (int32_t)n);
  arts_guid_t destroyed = latch_on(0u, (int32_t)ns);
  arts_guid_t created = latch_on(0u, (int32_t)ns);
  /* The test's group: every EDT below and every EDT they create; the end
   * waits for it as well as for the settled ranks. */
  arts_event_hint_t gh = ARTS_EVENT_HINT_LATCH(1);
  arts_guid_t group = arts_event_create(&gh);

  uint64_t fpv[1] = {(uint64_t)final_latch};
  arts_guid_t col = edt_in(collector, 0u, 1, fpv, ns + 1u, NULL_GUID, group);
  arts_add_dependence(destroyed, col, ns, DB_MODE_SCALAR);
  arts_guid_t fin = edt_on(finish, 0u, 0, NULL, 2, NULL_GUID);
  arts_add_dependence(final_latch, fin, 0, DB_MODE_SCALAR);
  arts_add_dependence(group, fin, 1, DB_MODE_SCALAR);

  for (unsigned int r = 0; r < n; r++) {
    (void)edt_in(baseline, r, 0, NULL, 0, start, group);
  }
  for (unsigned int s = 0; s < ns; s++) {
    uint64_t pv[4] = {s, (uint64_t)col, (uint64_t)destroyed, (uint64_t)created};
    arts_guid_t c = edt_in(creator, scen_of(s, n).c, 4, pv, 1, created, group);
    arts_add_dependence(start, c, 0, DB_MODE_SCALAR);
  }
  arts_event_satisfy_slot(group, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
