/* SPDX-License-Identifier: Apache-2.0
 *
 * EXCL protocol, retention RETAIN.
 *
 * The home holds no bytes — only a directory (current owner, phase, waiter
 * queues).  The payload stays with the last read--write holder and moves
 * owner->owner on demand; a release with nothing pending moves nothing at all.
 * Remote requests all go to the home, while an acquire on the rank that already
 * owns the data is served from its own buffer with no home round-trip.
 *
 * What makes that tractable is the protocol's own phase exclusion.  Read--write
 * and read-only phases never overlap, so an ownership migration (read--write
 * phase only) and a reader serve (read-only phase only) can never be in flight
 * together: the migration-versus-in-transit-reader race that a migrating
 * protocol with a concurrent reader plane must solve cannot arise here.  The
 * price is that a remote read waits out the write phase at the home instead of
 * being served from a second copy — which is what phase exclusion means.
 *
 * Compiled only for ARTS_VALIDITY=EXCL + ARTS_RETENTION=RETAIN;
 * the retention variant is a link-time file choice, so this TU contains no
 * retention preprocessor guards.
 */

/* excl/types.h must precede all other coherence headers: it defines
 * arts_db_cache_s, arts_db_s, the CACHE_ and LOCK_ macros, the RETAIN arbiter
 * prototypes, and arts_db_excl_waiter_s for the EXCL build. */
#include "arts/coherence/excl/types.h"

#include "arts/utils/stdatomic_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arts/coherence/buffer.h"
#include "arts/coherence/census.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/directory.h"
#include "arts/coherence/handlers.h"
#include "arts/db.h"
#include "arts/edt.h"
#include "arts/gas/route_table.h"
#include "arts/ooo.h"
#include "arts/runtime_state.h"
#include "arts/runtime_types.h"
#include "arts/system/identity.h"
#include "arts/system/print.h"
#include "arts/system/schedfuzz.h"
#include "arts/system/threads.h"
#include "arts/transport/net.h"
#include "arts/transport/protocol.h"
#include "arts/utils/malloc.h"
/* The pure state-transition arbiters live in arbiters.c, which the unit test
 * (tests/unit/excl_compute_next.c) #includes without the handler bodies. */
#include "arbiters.c"
#include "arts/counter/Preamble.h"

/* ===== RO-serve node (reader rank the owner must serve in the RO phase) =
 * The owner's ro_serve is an arts_lf_stack_t (Treiber); each node carries one
 * reader rank that the home asked the owner to serve via FORWARD(serve).  File-
 * local: only the owner-side FORWARD handler (push) and owner_try_execute /
 * the destructor (drain) touch it. */
struct arts_lock_ro_serve_node_s {
  arts_lf_link_t link; /* FIRST — required by arts_lf_stack_t */
  unsigned int rank;
  /* Relinquish policy the home stamped on this grant.  Per-node, not per-drain:
   * an untagged FORWARD blocked behind a live writer can sit here while a
   * tagged one arrives, so one drain must be able to carry both. */
  uint32_t tag;
  struct arts_rdzv_landing_s rdzv; /* reader's serve landing (its stable buffer) */
  uint64_t token;                  /* the reader's request's answer token */
  /* The home's token, which the reader keeps for the grant's return. */
  uint64_t home_token;
};

/* The bodies of the messages a rank can send itself, on the descriptor the
 * caller resolved or holds (the wire entries resolve the block once and call
 * them; a self-send calls them on the sender's descriptor).  Each borrows
 * `db` under the caller's count.  The FORWARD's body takes its descriptor and
 * its packet as a self-sent body's (item, args). */
static void excl_forward_on(void *item_v, void *args_v);
static void excl_recall_on(struct arts_db_s *db);
/* EXCL_RORET, a read grant's return to the home, on the descriptor the home
 * token names (the wire) or the home's own rank holds (a self-send): the
 * returned grant's unit in r keeps it. */
static void excl_roret_on(struct arts_db_s *db);
/* An EXCL_RORET on the wire, to the home of db_guid, another rank. */
static void excl_roret_send(arts_guid_t db_guid, uint64_t home_token);
/* EXCL_CONFIRM, an answer to the round the home started (the wire and a
 * self-send alike): on the descriptor the home token names. */
static void excl_confirm_answer(uint64_t home_token, arts_guid_t db_guid,
                                unsigned int new_owner);
/* The FORWARD that serves this rank its own read request, an answer (the wire
 * and a self-send alike): on the descriptor the request's token names, the
 * home's token kept for the request's return. */
static void lock_answer_own_read(struct arts_db_s *db, arts_guid_t db_guid,
                                 uint64_t home_token);

#ifdef ARTS_DEBUG_INJECTION
void (*arts_excl_own_read_return_hook)(arts_guid_t db_guid) = NULL;
#endif

/* The teardown's count of the destroy answers deferred to a read request and
 * not yet sent (coherence.c). */
#if defined(ARTS_DEBUG_TEARDOWN) && ARTS_LOG_LEVEL >= 3
#define LOCK_NOTICE_OWED_COUNT(n) arts_db_notice_answers_owed_add(n)
#else
#define LOCK_NOTICE_OWED_COUNT(n) ((void)0)
#endif

/* ===== arts_db_acquire_is_serialized ===================================
 * EXCL: both RW and RO are blocking locks — both are GUID-serialized so the
 * engine acquires them in a global order (deadlock-free lock ordering). */
bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode) {
  return mode == DB_MODE_RW || mode == DB_MODE_RO;
}

/* ===== arts_db_cache_init ==============================================
 * Initialize the per-rank cache for EXCL·RETAIN.
 *
 * Creator hold: arts_db_create defaults to an RW acquire (OCR contract; only
 * ARTS_DB_PROP_NO_ACQUIRE skips it).  The creator is the first data owner, so
 * we seed cache_state with owner-bit=1, rw_st=GRANT, wc=1, rc=0,
 * migrate_target=NO_TARGET.  The matching arts_db_release drives wc back to 0
 * (a sticky release — the creator stays the owner).  Every other cache (the
 * home's HOME_RECV, a first-touch STUB) starts with all fields zero/idle (not
 * owner). */
void arts_db_cache_init(struct arts_db_cache_s *c, arts_guid_t db_guid,
                        uint64_t db_size, arts_db_init_kind_t kind,
                        unsigned int creator_rank) {
  uint64_t seed;
  if (kind == ARTS_DB_INIT_CREATOR_HOME ||
      kind == ARTS_DB_INIT_CREATOR_REMOTE) {
    /* Creator holds RW and is the data owner: owner=1, rw_st=GRANT, wc=1,
     * ro_st=IDLE, rc=0, migrate_target=NO_TARGET (no pending migration). */
    seed = CACHE_MAKE_FULL(1u, CACHE_ST_GRANT, CACHE_ST_IDLE,
                           ARTS_EXCL_NO_TARGET, 1u, 0u);
  } else {
    /* Non-creator cache stub: not owner, all state IDLE, counts 0,
     * migrate_target=NO_TARGET. */
    seed = CACHE_MAKE_FULL(0u, CACHE_ST_IDLE, CACHE_ST_IDLE,
                           ARTS_EXCL_NO_TARGET, 0u, 0u);
  }
  atomic_store_explicit(&c->cache_state, seed, memory_order_relaxed);
  arts_lf_stack_init(&c->ro_pending);
  arts_lf_stack_init(&c->rw_pending);
  arts_lf_stack_init(&c->ro_serve);
  c->migrate_rdzv = ARTS_RDZV_NO_LANDING;
  c->migrate_token = 0u;
  c->migrate_home_token = 0u;
  atomic_store_explicit(&c->ro_home_token, 0u, memory_order_relaxed);
  arts_db_cache_common_init(c, db_guid, db_size, kind, creator_rank);
}

/* ===== arts_db_cache_destructor ========================================
 * Runs at refcount 0 as the SOLE owner of the object; no concurrent actor
 * remains, so it is the single safe drainer of the parked-waiter stacks.
 * No waiter is woken: one still parked is an acquire the destroy contract
 * excludes.  Destroy itself is just the route-slot detach (CAS value→NULL +
 * drop the install ref). */
void arts_db_cache_destructor(struct arts_db_cache_s *cache) {
  if (cache == NULL) {
    return;
  }
  arts_db_cache_common_destroy_pre(cache); /* buffer-NULL FIRST */
  /* Drain + free the parked-waiter stacks (ro_pending, rw_pending) and the
   * RO-phase serve list (ro_serve).  All empty in the normal case — a legit
   * destroy has no outstanding acquirers, and the notice answered every read
   * ro_serve held (arts_excl_notice_serves): a node is left only by an end
   * that cut a serve. */
  for (arts_lf_stack_t *q = &cache->ro_pending;; q = &cache->rw_pending) {
    arts_lf_link_t *node = arts_lf_stack_drain(q);
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      struct arts_db_excl_waiter_s *w =
          ARTS_CONTAINER_OF(node, struct arts_db_excl_waiter_s, link);
      arts_free(w);
      node = nx;
    }
    if (q == &cache->rw_pending) {
      break;
    }
  }
  {
    arts_lf_link_t *node = arts_lf_stack_drain(&cache->ro_serve);
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      struct arts_lock_ro_serve_node_s *rn =
          ARTS_CONTAINER_OF(node, struct arts_lock_ro_serve_node_s, link);
      arts_free(rn);
      node = nx;
    }
  }
  arts_db_cache_common_destroy_post(cache); /* snapshot free → home teardown */
}

/* Retract nothing: on this arm a create that takes no hold rewrites the whole
 * cache word to idle already, so no copy claim survives it. */
void arts_db_create_retract_creator_copy(struct arts_db_s *db) { (void)db; }

/* ===== arts_db_create_install_home_buffer ===============================
 * The data lives with its owner, the creator at create time; the home holds no
 * canonical buffer.  Nothing to install at create — the creator's own cache
 * buffer is installed by the create on the creator's rank. */
void arts_db_create_install_home_buffer(struct arts_db_cache_s *cache,
                                        uint64_t db_size) {
  (void)cache;
  (void)db_size;
}

/* ===== lock_drain_pending ==============================================
 * Serve exactly `expected` waiters from `q` — the parked population the
 * caller's CAS observed (cache_owner_parked_rw / cache_owner_parked_ro of its
 * pre-image).  That CAS is the one that starts serving the axis, so every
 * later arrival serves itself and never pushes: the counted population is the
 * whole stack, and the caller is its sole drainer.  A counted waiter may not
 * have pushed yet: between the CAS that counted it and its push it only
 * allocates and fills its small node (no lock, no wait), and the drain waits
 * for that by re-draining.  Serving = resolve the slot on the installed
 * buffer + cursor advance (which is what fires the next serialized dep) +
 * account (may hand the payload to depv and schedule the EDT when
 * acquire_remaining reaches 0).  It does NOT touch the count, which the
 * waiter's acquire CAS carried. */
static void lock_drain_pending(arts_lf_stack_t *q, uint32_t expected) {
  uint32_t served = 0;
  while (served < expected) {
    if (arts_lf_stack_empty(q)) {
      continue; /* a counted waiter's push is still on its way */
    }
    arts_lf_link_t *node = arts_lf_stack_drain(q);
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      struct arts_db_excl_waiter_s *w =
          ARTS_CONTAINER_OF(node, struct arts_db_excl_waiter_s, link);
      ARTS_DEP_WAITER_CHECK(w->edt, w->edt_guid, w->slot);
      arts_db_resolve_slot_cached(w->edt, w->slot);
      arts_free(w);
      served++;
      node = nx;
    }
  }
  if (served != expected) {
    ARTS_ERROR("lock: a drain served %u waiters where its transition counted "
               "%u",
               served, expected);
  }
}

/* ===== owner_try_execute ===============================================
 * The serve-RO + RW-migration driver.  Called whenever an event may have made
 * this rank ready to ship: a FORWARD installing a pending action, a DELIVER
 * making this rank the owner, or a release 0-edge.
 *
 * The release path decides its own 0-edge inside one CAS; this routine exists
 * for the case where the FORWARD lands when there is no live holder left to
 * release, so nothing else would re-evaluate the pending action.
 *
 * `word` is a value of cache_state the caller read no earlier than its own
 * acq_rel RMW of it (that RMW's result, or a load sequenced after it).  Every
 * caller makes such an RMW first, the FORWARD that pushed onto ro_serve
 * included, so the serve gate below and a push onto ro_serve are same-word
 * paired: of a push's RMW and a gate-opening transition's, the later in
 * cache_state's modification order reads the earlier. */
static void owner_serve_readers(struct arts_db_cache_s *cache);

static void owner_try_execute(struct arts_db_cache_s *cache, uint64_t word) {
  /* (1) A pending migrate_target ships the buffer, in one of two shapes.
   *
   * target != self is a real migration: the bytes leave, so it waits for no live
   * local holder of either kind, clears owner-bit + migrate_target, and DELIVERs
   * to the target, which CONFIRMs the home.
   *
   * target == self means the home granted the write phase to the rank that
   * already holds the data — a resident rank that had relinquished its write
   * permission (serving a reader, §the demote below) and therefore had to ask
   * the home for it back like any other requester.  This arm is an ORDINARY
   * path, not a rare escape: it is also how the first writer of a
   * DB_PROP_NO_ACQUIRE block gets its permission, since those seed as
   * resident-with-no-permission.  Nothing may move; once the readers drain, the
   * parked writers are granted locally and the home is CONFIRMed so it advances
   * the phase.  Here wc is the writer cohort BEING granted, not a blocker, so
   * this shape must NOT wait for wc==0 — that writer's own count can never reach
   * zero on its own, and waiting would deadlock. */
  uint64_t cur = word;
  bool granted_here = false;
  for (;;) {
    uint32_t mt = CACHE_MIGRATE_TARGET(cur);
    if (mt == ARTS_EXCL_NO_TARGET || CACHE_OWNER(cur) == 0u) {
      break; /* no eligible migration */
    }
    if (mt == arts_global_rank_id) {
      /* Self-migration → local RW grant.  Keep owner-bit + counts; set
       * rw_st=GRANT, clear migrate_target in one CAS, then drain rw_pending and
       * CONFIRM home.  (No data ship.)  Does NOT require wc==0, and an owner
       * holds no read grant (a read grant commits only at a rank that is not
       * resident), so none can be overwritten.  The FORWARD answered this
       * rank's own write request, so the CAS closes it. */
      if (CACHE_RW_ST(cur) != CACHE_ST_REQ) {
        ARTS_ERROR("lock: guid %lu got a write turn it has no request out for "
                   "(word=%llx)",
                   (unsigned long)cache->db_guid, (unsigned long long)cur);
      }
      uint64_t next = (cur & ~CACHE_RW_ST_FIELD) |
                      CACHE_RW_ST_AT(CACHE_ST_GRANT) |
                      CACHE_MIGRATE_TARGET_FIELD;
      if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                                memory_order_acq_rel,
                                                memory_order_acquire)) {
        /* Read before the CONFIRM leaves: the next FORWARD(migrate) to this
         * rank, which rewrites it, follows that CONFIRM. */
        uint64_t home_token = cache->migrate_home_token;
        cache->migrate_rdzv = ARTS_RDZV_NO_LANDING;
        cache->migrate_token = 0u;
        cache->migrate_home_token = 0u;
        /* The CAS committed this rank as the resident holder of the write
         * permission, so it is now the rank that owes its local writers the
         * block's bytes.  A create that took no hold left the block's storage
         * to its first user, and these writers are it — materialize before
         * the drain hands them a pointer.  A no-op for every other block:
         * residency arrived with a DELIVER that installed the copy. */
        (void)arts_db_buf_ensure(
            cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
        /* Only rw_pending: a reader never parks while this rank is resident
         * (the read acquire's owner-bit branch serves it immediately), and
         * the readers parked on a read request still out when this rank
         * became resident were served then, by the migration's DELIVER.  A
         * change that removed the read fast path would strand parked readers
         * here.  The write right never left this rank. */
        uint8_t census = arts_db_census_serving(false);
        lock_drain_pending(&cache->rw_pending, cache_owner_parked_rw(cur));
        arts_db_census_served(census);
        arts_send_db_excl_confirm(arts_db_of_cache(cache), home_token);
        granted_here = true;
        break;
      }
      continue; /* CAS lost: cur holds the word it met. */
    }
    /* Real migration to another rank: the buffer LEAVES this rank by one-sided
     * PUT.  Its safety rests on global-lock exclusion — NO local holder may be
     * touching the stable buffer when it ships, because a later migration back
     * to this rank installs IN PLACE and would overwrite the buffer under a
     * still-live holder.  So ship only at the SAME 0-edge REL_RW commits on:
     * wc==0 && rc==0 — no live writer AND no live reader of ANY grant form.
     * Gating on the RW/RO STATE alone is unsound: an RW⊇RO reader is counted in
     * rc while ro_st stays IDLE (it joined under rw_st==GRANT), so a state-only
     * gate would ship out from under it.  No deadlock: whichever flavor
     * releases LAST re-runs owner_try_execute (REL_RW on its wc 0-edge, REL_RO
     * on its rc 0-edge), so a migration parked here ships the instant the final
     * holder releases.
     *
     * The writer half of the gate is a LIVE GRANTED writer, not wc>0: wc also
     * counts a merely PENDING write request, and this rank can hold one
     * (own==1 && rw_st==REQ: a resident rank without the write permission
     * asks the home for it).  A parked writer's EDT has never run, so nothing
     * would ever decrement wc and a wc>0 gate would deadlock here
     * permanently.  The rc half stays unconditional: an owner-local reader is
     * counted ONLY in rc and is invisible to the home, so it is this gate
     * alone that stops ownership leaving under it.
     *
     * The next word CLEARS the write permission (rw_st GRANT -> IDLE: it leaves
     * with the bytes; two ranks must never both hold it) but PRESERVES a parked
     * REQ and, critically, PRESERVES wc.  Zeroing wc would lose the parked
     * writer's count: it would later go live with wc==0, so the next ship gate
     * would pass mid-write and arts_db_release_rw's wc==0 guard would swallow
     * its zero edge. */
    if ((CACHE_RW_ST(cur) == CACHE_ST_GRANT && CACHE_RW_CNT(cur) != 0u) ||
        CACHE_RO_CNT(cur) != 0u) {
      break;
    }
    uint64_t next =
        (cur &
         ~(CACHE_OWNER_BIT |
           ((CACHE_RW_ST(cur) == CACHE_ST_GRANT) ? CACHE_RW_ST_FIELD : 0u))) |
        CACHE_MIGRATE_TARGET_FIELD;
    if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
      /* owner-bit + migrate_target cleared (published) BEFORE the DELIVER
       * ships — a concurrent acquire now sees not-owner and routes via home.
       * The write permission is cleared in the SAME CAS, which is what keeps
       * "rw_st==GRANT implies the owner-bit" true across every transition:
       * leave it behind and the departed rank would still grant local writes
       * on bytes that now live elsewhere. */
      /* The size is descriptor state and travels whether or not bytes do.
       * A block nobody has written has no buffer here, so the migration is
       * data-less and the new owner's own prepared buffer becomes the first
       * image — but that owner must still learn the size, or every reader it
       * later serves would be handed an empty copy. */
      arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
      uint64_t ds = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
      /* Consume the pending migrate target's landing and tokens (single
       * in-flight migration; the FORWARD handler wrote them before
       * publishing the target).  buf_h transfers into the deliver sender
       * (PUT source pin). */
      struct arts_rdzv_landing_s mt_rdzv = cache->migrate_rdzv;
      uint64_t mt_token = cache->migrate_token;
      uint64_t mt_home_token = cache->migrate_home_token;
      cache->migrate_rdzv = ARTS_RDZV_NO_LANDING;
      cache->migrate_token = 0u;
      cache->migrate_home_token = 0u;
      arts_send_db_excl_deliver(mt, cache->db_guid, (uint32_t)DB_MODE_RW,
                                /*tag=*/0u, &mt_rdzv, buf_h, ds, mt_token,
                                mt_home_token);
      break;
    }
    /* CAS lost: cur holds the word it met. */
  }
  owner_serve_readers(cache);
  if (granted_here) {
    /* The self-grant closed this rank's write request: its count goes
     * last. */
    arts_db_axis_drop(arts_db_of_cache(cache), 1u);
  }
}

/* (2) of owner_try_execute: ship an RO copy to each reader the home asked
 * this rank to serve. */
static void owner_serve_readers(struct arts_db_cache_s *cache) {
  /* The gate is a live GRANTED writer, not wc>0: wc also counts a merely
   * PENDING write request, which must not hold readers back.  Readers ARE
   * tolerated (they only read) — that is what separates this from the ship gate
   * of (1).  A reader pushed after this drain is picked up by the pusher's own
   * recheck or by the next release.
   *
   * Serving is also where this rank RELINQUISHES its write permission: handing
   * out a readable copy and keeping the right to write it are incompatible.
   * The demote is committed BEFORE the readers are served, and the gate and
   * the emptiness probe are re-evaluated INSIDE the CAS loop:
   *   - before, not after: a local ACQ_RW joining on rw_st==GRANT between the
   *     drain and the PUT would write into the bytes being shipped.
   *   - inside the loop: a writer that went live since the snapshot must close
   *     the gate on the retry rather than be demoted out from under.
   *   - only GRANT -> IDLE: clearing a parked REQ would make the next local
   *     ACQ_RW open a SECOND request, double-counting the home's w.
   *   - field-wise: only rw_st changes, so ro_granted (losing that token
   *     strands the home's r) and the destroy's owed survive the demote.
   * The emptiness probe is a relaxed load: every caller reaches it after its
   * own acq_rel RMW of cache_state, the FORWARD that pushed included, and
   * that same-word pairing is what orders a push against the probe.
   *
   * The gate pins nothing until this thread holds a batch.  Each node on
   * ro_serve is a reader the home counted in a read phase whose owner is this
   * rank and forwarded here, and nobody served it; while this thread holds
   * the batch drained below, those counts keep the home in that read phase,
   * so it forwards no migration and no self-grant: this rank stays resident
   * and an IDLE rw_st cannot become GRANT again (only a migration in or a
   * self-grant sets it).  A grant that came back before the drain can still
   * admit a local writer until the re-judge.  So the gate is judged again on
   * a word read after the drain, which shows this rank resident: an open gate
   * it shows stays open until the deliveries, and the batch goes back when a
   * live granted writer closes it. */
  for (;;) {
    for (;;) {
      uint64_t cur =
          atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      if (CACHE_OWNER(cur) != 1u ||
          (CACHE_RW_ST(cur) == CACHE_ST_GRANT && CACHE_RW_CNT(cur) != 0u)) {
        return; /* not resident, or a live writer holds the buffer */
      }
      if (arts_lf_stack_empty(&cache->ro_serve)) {
        return; /* nothing to serve — do NOT relinquish */
      }
      if (CACHE_RW_ST(cur) != CACHE_ST_GRANT) {
        break; /* permission already relinquished */
      }
      uint64_t next = cur & ~CACHE_RW_ST_FIELD;
      if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                next, memory_order_acq_rel,
                                                memory_order_acquire)) {
        break;
      }
    }
    /* This is the rank that owes these readers the block's bytes.  A create
     * that took no hold left the block's storage to its first user, and a
     * reader served from here is it: a data-less DELIVER would install
     * nothing at the reader and hand its EDT a NULL pointer for a sized
     * block.  Install-if-absent, so a batch that goes back below has at most
     * filled a hole, never displaced bytes. */
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    arts_lf_link_t *node = arts_lf_stack_drain(&cache->ro_serve);
    if (node == NULL) {
      return;
    }
    arts_sched_fuzz_point(); /* widen the drain<->re-judge window */
    bool open = false;
    for (;;) {
      uint64_t cur =
          atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      assert(CACHE_OWNER(cur) == 1u);
      if (CACHE_RW_ST(cur) == CACHE_ST_GRANT && CACHE_RW_CNT(cur) != 0u) {
        break;
      }
      if (CACHE_RW_ST(cur) != CACHE_ST_GRANT) {
        open = true;
        break;
      }
      uint64_t next = cur & ~CACHE_RW_ST_FIELD;
      if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                next, memory_order_acq_rel,
                                                memory_order_acquire)) {
        open = true;
        break;
      }
    }
    if (open) {
      arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
      struct arts_db_buffer_s *buf =
          (struct arts_db_buffer_s *)arts_shared_get(buf_h);
      uint64_t ds = atomic_load_explicit(&cache->db_size, memory_order_relaxed);
      while (node != NULL) {
        arts_lf_link_t *nx =
            atomic_load_explicit(&node->next, memory_order_relaxed);
        struct arts_lock_ro_serve_node_s *rn =
            ARTS_CONTAINER_OF(node, struct arts_lock_ro_serve_node_s, link);
        /* Each fan-out PUT pins the source with its own strong ref. */
        arts_send_db_excl_deliver(
            rn->rank, cache->db_guid, (uint32_t)DB_MODE_RO, rn->tag, &rn->rdzv,
            (buf != NULL) ? arts_shared_copy(buf_h) : NULL, ds, rn->token,
            rn->home_token);
        arts_free(rn);
        node = nx;
      }
      arts_db_buf_release(&buf_h);
      return;
    }
    /* Closed by a live granted writer: the batch goes back for the last such
     * writer's release, whose zero edge runs owner_try_execute after its own
     * RMW of cache_state and then probes ro_serve (a self-grant or a migration
     * in closes the gate, and neither comes while these readers wait).
     * Same-word pairing with that RMW: of it and the RMW below, the later in
     * cache_state's modification order reads the earlier, so either the
     * release's probe sees the nodes pushed back or the value below shows the
     * gate open and this thread serves them.  acq_rel, and its value used: an
     * idempotent RMW whose result is unused can be compiled to no instruction
     * (x86 below seq_cst). */
    arts_sched_fuzz_point();
    while (node != NULL) {
      arts_lf_link_t *nx =
          atomic_load_explicit(&node->next, memory_order_relaxed);
      arts_lf_stack_push(&cache->ro_serve, node);
      node = nx;
    }
    uint64_t now =
        atomic_fetch_or_explicit(&cache->cache_state, 0u, memory_order_acq_rel);
    if (CACHE_OWNER(now) != 1u ||
        (CACHE_RW_ST(now) == CACHE_ST_GRANT && CACHE_RW_CNT(now) != 0u)) {
      return;
    }
  }
}

/* ===== arts_send_db_excl_request ========================================
 * Send MSG_DB_EXCL_REQUEST to the home rank.  Self-send (home == this rank)
 * runs the request body on the requester's descriptor, which is the home's
 * (arts_db_on_self).  Remote send goes via the transport. */
/* This rank's deliver landing is its stable buffer (the fixed-address
 * backing store), installed IN PLACE by the DELIVER for either mode.  A
 * read answer's PUT lands only while this rank holds no write permission and
 * has no live reader: an owner answers its own read request in place,
 * moving no bytes, so a read request is served from another rank only while
 * this rank is not resident, where no write grant is held and every reader
 * parks on the request; the home serves a read request held through a write
 * phase only once that phase is over, opens no write phase until every read
 * grant has come back, and a grant comes back only after its bytes have
 * landed — so neither a migration nor a local access can reach the buffer
 * while a serve is in flight, and the serve leaves an owner only while that
 * owner's write permission is relinquished.  Every advertisement draws a
 * fresh txid and is served by at most one DELIVER. */

/* Bytes a landing must hold; 0 when no payload can move here. */
static uint64_t lock_stable_size(const struct arts_db_cache_s *cache) {
  return (arts_global_rank_count > 1) ? arts_db_first_fetch_size(cache) : 0u;
}

/* Materialize an n-byte stable buffer if this rank has none.  Run by the
 * requester, so the pool places it on the requesting thread's node.  The
 * bytes are unspecified: the PUT fully overwrites them before any drained
 * waiter reads, and a data-less deliver is one for a block nobody has
 * written.  n may be the GUID bound — an ALLOCATION size only; the DB's size
 * is declared exclusively by the wire (prepare never records it). */
static void lock_stable_place(struct arts_db_cache_s *cache, uint64_t n) {
  if (n != 0u) {
    arts_db_buf_prepare_inplace(cache, n);
  }
}

/* Advertise the stable buffer placed with the same n.  False only when no
 * payload can move here (n == 0); a sized block whose buffer cannot be
 * advertised is fatal, since a landing-less request or FORWARD would be
 * answered without its bytes. */
static bool lock_stable_advertise(struct arts_db_cache_s *cache, uint64_t n,
                                  struct arts_rdzv_landing_s *out) {
  *out = ARTS_RDZV_NO_LANDING;
  if (n == 0u) {
    return false;
  }
  arts_shared_ptr_t h = arts_db_buf_acquire(cache);
  struct arts_db_buffer_s *buf = (struct arts_db_buffer_s *)arts_shared_get(h);
  if (buf == NULL ||
      !arts_net_rdzv_local(buf->data, n, &out->addr, &out->key)) {
    ARTS_ERROR("lock: stable buffer is unplaced or not fabric-registered — "
               "one-sided deliver requires the registered pool");
  }
  out->txid = arts_net_rdzv_txid_next();
  arts_db_buf_release(&h);
  return true;
}

void arts_send_db_excl_request(struct arts_db_cache_s *cache,
                               arts_db_access_mode_t mode) {
  arts_guid_t db_guid = cache->db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  /* One reading for both steps: a concurrent answer may record the block's
   * size between them, and the advertisement must name the buffer this
   * reading placed. */
  uint64_t n = lock_stable_size(cache);
  lock_stable_place(cache, n);
  uint64_t token = arts_db_token(arts_db_of_cache(cache));
  if (home_rank == arts_global_rank_id) {
    /* A home requester advertises no landing: when the owner is another rank
     * the home draws one for the buffer placed above as it forwards (see
     * forward_target_landing), and when the owner is this rank no payload
     * moves at all. */
    struct arts_db_excl_request_args_s args = {
        .requester = arts_global_rank_id,
        .db_guid = db_guid,
        .mode = mode,
        .rdzv = ARTS_RDZV_NO_LANDING,
        .token = token,
    };
    /* The requester's cache is the home's descriptor, which an acquire on the
     * home rank reaches only once installed and live, and on which the request
     * body runs inline.
     * The body can answer the request inline (the write turn this rank grants
     * itself as the owner, the answer it gives its own read request as the
     * owner, or GONE at the mark), dropping the request's count, and run on
     * after it: it runs under a count of its own.  A descriptor no longer
     * live was retired, outside the contract: a write request ends the run,
     * and a read request is answered GONE to this rank's own request, as on
     * the wire. */
    if (mode == DB_MODE_RW) {
      arts_db_on_self(arts_db_of_cache(cache), "MSG_DB_EXCL_REQUEST",
                      arts_handler_db_excl_request, &args);
    } else {
      arts_db_read_on_self(arts_db_of_cache(cache), "MSG_DB_EXCL_REQUEST",
                           arts_handler_db_excl_request, &args, token, 0u);
    }
    return;
  }
  struct arts_rdzv_landing_s rdzv;
  (void)lock_stable_advertise(cache, n, &rdzv);
  struct arts_msg_excl_request_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_REQUEST);
  p.db_guid = db_guid;
  p.mode = (uint32_t)mode;
  p.pad = 0u;
  p.rdzv.addr = rdzv.addr;
  p.rdzv.key = rdzv.key;
  p.rdzv.txid = rdzv.txid;
  p.token = token;
  if (mode != DB_MODE_RO ||
      !arts_net_send_held_read((int)home_rank, (char *)&p, sizeof(p))) {
    arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
  }
}

/* ===== arts_send_db_excl_forward ========================================
 * home → current owner.  Inside the destroy contract the owner's cache is
 * installed (it became owner via DELIVER, or is the creator, which installs
 * before any rank can request the block); a FORWARD that finds none ends the
 * run.  Self-send (owner == home) runs the body on the home's descriptor,
 * which the caller holds (local hit, no wire), or, for a serve of the home
 * rank's own read request, the answer on the descriptor the token names.
 * Every FORWARD carries the target's token and the home's: a migration's for
 * its CONFIRM, a serve's for the read grant's return. */
void arts_send_db_excl_forward(struct arts_db_s *db, unsigned int owner_rank,
                               uint32_t mode, uint32_t target, uint32_t tag,
                               const struct arts_rdzv_landing_s *target_rdzv,
                               uint64_t token, uint64_t home_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  struct arts_msg_excl_forward_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_FORWARD);
  p.db_guid = db_guid;
  p.mode = mode;
  p.target = target;
  p.tag = tag;
  p.pad = 0u;
  if (target_rdzv != NULL) {
    p.rdzv.addr = target_rdzv->addr;
    p.rdzv.key = target_rdzv->key;
    p.rdzv.txid = target_rdzv->txid;
  } else {
    p.rdzv = (struct arts_msg_rdzv_landing_s){0, 0, 0};
  }
  p.token = token;
  p.home_token = home_token;
  if (owner_rank == arts_global_rank_id) {
    if (mode == (uint32_t)DB_MODE_RO && target == arts_global_rank_id) {
      /* A serve of this rank's own read request is an answer, as on the
       * wire: it runs on the descriptor the request's token names under that
       * request's count, which it drops last, and the caller runs under
       * another count. */
      lock_answer_own_read(arts_db_from_token(token, db_guid), db_guid,
                           home_token);
      return;
    }
    /* The body the wire entry runs under its resolution's pin runs here on
     * the home's descriptor, the caller's own, under a count of its own
     * (arts_db_on_self), which stands in for the wire's pin, so the body
     * depends on nothing its caller holds: a migrate to this rank can grant
     * the write turn and CONFIRM it inline, dropping the write request's
     * count. */
    arts_db_on_self(db, "MSG_DB_EXCL_FORWARD", excl_forward_on, &p);
    return;
  }
  arts_transport_send_async((int)owner_rank, (char *)&p, sizeof(p));
}

/* ===== arts_send_db_excl_deliver ========================================
 * owner → target: the answer to the target's request, echoing its token and
 * the home's (a migration's, for the CONFIRM; a read serve's, which the
 * reader keeps for its return).  Versionless — exclusive-lock serialization
 * guarantees no stale write can race.  The payload travels one-sided into the
 * target's forwarded landing.  The target is never this rank: an owner
 * forwarded its own read request answers it in place (lock_answer_own_read),
 * a migration to this rank is owner_try_execute's self-grant, and a release
 * reaching the migration edge holds the write permission, which a pending
 * migration to this rank excludes. */
void arts_send_db_excl_deliver(unsigned int target_rank, arts_guid_t db_guid,
                               uint32_t mode, uint32_t tag,
                               const struct arts_rdzv_landing_s *rdzv,
                               arts_shared_ptr_t src_h, uint64_t data_size,
                               uint64_t token, uint64_t home_token) {
  struct arts_db_buffer_s *src =
      (struct arts_db_buffer_s *)arts_shared_get(src_h);
  struct arts_msg_excl_deliver_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_DELIVER);
  p.header.rank = arts_global_rank_id;
  p.db_guid = db_guid;
  p.mode = mode;
  p.tag = tag;
  /* Always the DB's size; payload presence is rdzv_txid / trailing bytes. */
  p.data_size = data_size;
  p.rdzv_txid = 0;
  p.token = token;
  p.home_token = home_token;
  if (target_rank == arts_global_rank_id) {
    ARTS_ERROR("lock: guid %lu: a deliver addressed to this rank itself",
               (unsigned long)db_guid);
  }
  if (src == NULL || data_size == 0 || rdzv == NULL || rdzv->txid == 0) {
    /* Data-less deliver (a zero-size block / nothing published). */
    if (src != NULL) {
      arts_db_buf_release(&src_h);
    }
    arts_transport_send_async((int)target_rank, (char *)&p, sizeof(p));
    return;
  }
  /* One-sided deliver: PUT straight from the owner buffer into the target's
   * forwarded landing; the strong ref transfers to the PUT's local
   * completion, pinning the source bytes until the fabric drains them. */
  p.data_size = data_size;
  p.rdzv_txid = rdzv->txid;
  arts_net_put_payload((int)target_rank, rdzv->addr, rdzv->key, rdzv->txid,
                       src->data, data_size, arts_db_buf_ref_release_cb,
                       (void *)src_h);
  arts_transport_send_async((int)target_rank, (char *)&p, sizeof(p));
}

/* ===== arts_send_db_excl_confirm ========================================
 * new owner → home: migration complete, an answer naming the home by the
 * token its migration carried.  Self-send (new owner == home) runs the answer
 * inline, on the descriptor the token names, which is this rank's.  Its body
 * never drops the count its caller runs under: it runs its actions under a
 * count of its own, which it drops after them, and its read drain can
 * forward this rank's own read request back to it, whose answer drops that
 * request's count; each caller runs under the count of the write request its
 * own frame just granted (or a count of its own), which it drops after
 * this. */
void arts_send_db_excl_confirm(struct arts_db_s *db, uint64_t home_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  if (home_rank == arts_global_rank_id) {
    excl_confirm_answer(home_token, db_guid, arts_global_rank_id);
    return;
  }
  struct arts_msg_excl_confirm_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_CONFIRM);
  p.db_guid = db_guid;
  p.home_token = home_token;
  arts_transport_send_async((int)home_rank, (char *)&p, sizeof(p));
}

/* ===== arts_send_db_excl_recall =========================================
 * home → a rank holding an unmarked RO grant: "give it back".  Data-less,
 * fire-and-forget, naming the block alone.  There is NO ack: the completion
 * signal is the ordinary RO_RETURN this provokes, and the home's r==0 edge is
 * the continuation that fires the read->write flip.
 *
 * The fan-out MUST include the sending rank itself.  A rank that read and
 * retained, then wants to write, has to go through the home like anyone else
 * (there is no owner write fast path), so its own retained read grant is the
 * only thing standing between it and its own write.  Filtering `rank != self`
 * — the idiom the adjacent destroy fan-out uses — deadlocks it against itself,
 * deterministically. */
void arts_send_db_excl_recall(struct arts_db_s *db, unsigned int target_rank) {
  arts_guid_t db_guid = db->cache.db_guid;
  if (target_rank == arts_global_rank_id) {
    /* The holder's cache is the home's descriptor, which the caller holds:
     * the body runs on it while it is live and on what a lookup finds
     * otherwise; a miss drops, as on the wire, since a recall sent for a
     * stale retainer bit may trail the notice.  No count of its own: the one
     * caller is a request body, which runs under the dispatcher's resolution
     * or its self-send's own count, and no body drops those. */
    arts_shared_ptr_t looked = NULL;
    struct arts_db_s *holder =
        (struct arts_db_s *)arts_route_table_borrow_or_lookup(db->self_cb,
                                                              db_guid, &looked);
    if (holder != NULL) {
      excl_recall_on(holder);
    }
    arts_shared_release(&looked);
    return;
  }
  struct arts_msg_excl_recall_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_RECALL);
  p.db_guid = db_guid;
  arts_transport_send_async((int)target_rank, (char *)&p, sizeof(p));
}

/* ===== arts_handler_db_excl_recall ======================================
 * The wire entry resolves the block once; a miss drops: a recall sent for a
 * stale retainer bit may trail the notice, and nobody waits for it. */
void arts_handler_db_excl_recall(void *item_v) {
  struct arts_msg_excl_recall_packet_s *p =
      (struct arts_msg_excl_recall_packet_s *)item_v;
  arts_shared_ptr_t db_h = arts_route_table_lookup_db(p->db_guid);
  if (db_h == NULL) {
    return;
  }
  excl_recall_on((struct arts_db_s *)arts_shared_get(db_h));
  arts_shared_release(&db_h);
}

/* One CAS; the count test and the transition must read the SAME word, or a
 * reader's acquire (rc++) landing between a separate load and the CAS turns
 * the "readers live" row into the "no readers" row. */
static void excl_recall_on(struct arts_db_s *db) {
  struct arts_db_cache_s *cache = &db->cache;
  uint64_t cur, next;
  bool retire = false;
  bool early = false;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    uint32_t ros = CACHE_RO_ST(cur);
    uint32_t ro_next = ros;
    retire = false;
    early = false;
    if (ros == CACHE_ST_GRANT && CACHE_RO_CNT(cur) == 0u) {
      ro_next = CACHE_ST_IDLE; /* nothing live here — give it back now */
      retire = true;
    } else if (ros == CACHE_ST_GRANT) {
      /* Readers are live.  Mark the grant to return voluntarily at its own zero
       * edge; do NOT retire it here.  Retiring under live readers lets the
       * home's r reach zero and opens a write phase beneath them — the exact
       * claim this protocol makes ("a retained copy is never read across a
       * write") — and in the worst ordering ownership comes back and the
       * install writes the stable buffer in place under them. */
      ro_next = CACHE_ST_GRANT_PURGE;
    } else if (ros == CACHE_ST_REQ) {
      /* The grant has not landed yet.  Remember the recall in bit 63 so the
       * DELIVER that eventually arrives commits GRANT_PURGE: a recall is one
       * hop while its grant is two (home -> owner -> here) and the transport
       * gives no per-peer FIFO, so overtaking is ordinary rather than exotic.
       * REQ must NEVER be retired here — that rank's r is the only pin holding
       * the owner's not-yet-drained serve node in place, and the DELIVER arm
       * (or, where this rank is the owner, its own answer) is what owes the
       * return for it. */
      if (CACHE_GRANTED(cur)) {
        return; /* token already set — idempotent */
      }
      early = true;
      next = cur | CACHE_OWNER_LEASED_MASK;
      continue; /* fall through to the CAS below via the loop condition */
    } else {
      return; /* IDLE / GRANT_PURGE — nothing to do */
    }
    next = (cur & ~CACHE_RO_ST_FIELD) | CACHE_RO_ST_AT(ro_next);
    if (retire) {
      next &= ~CACHE_OWNER_LEASED_MASK; /* the debt goes with the return */
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (early) {
    INCREMENT_NUM_EXCL_RECALL_EARLY_BY(1);
  }
  if (retire && CACHE_GRANTED(cur)) {
    arts_send_db_excl_roret(
        db, atomic_load_explicit(&cache->ro_home_token, memory_order_relaxed));
  }
}

/* ===== arts_send_db_excl_roret ==========================================
 * reader → home: a read grant returned (data-less), naming the home by the
 * token the grant's serve carried, which the home acts on: the grant's unit
 * in r keeps that descriptor, through the home's teardown too.  Self-send
 * (reader == home) runs the home body on the reader's descriptor, which is
 * the home's and which the caller holds, whatever its state, never by
 * name. */
void arts_send_db_excl_roret(struct arts_db_s *db, uint64_t home_token) {
  arts_guid_t db_guid = db->cache.db_guid;
  unsigned int home_rank = arts_guid_get_rank(db_guid);
  if (home_rank == arts_global_rank_id) {
    /* No count of its own: the callers (a recall's body, a read release, the
     * owner's answer to its own read request) run under a lookup's, the
     * releasing EDT's or the read request's count, and the body drops
     * none of those. */
    assert(home_token == arts_db_token(db) &&
           "a home's own return names the descriptor it holds");
    excl_roret_on(db);
    return;
  }
  excl_roret_send(db_guid, home_token);
}

static void excl_roret_send(arts_guid_t db_guid, uint64_t home_token) {
  struct arts_msg_excl_roret_packet_s p;
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_EXCL_RORET);
  p.db_guid = db_guid;
  p.home_token = home_token;
  arts_transport_send_async((int)arts_guid_get_rank(db_guid), (char *)&p,
                            sizeof(p));
}

/* ===== arts_handler_db_acquire =========================================
 * The coherent acquire of one dep — protocol-agnostic signature; the driver's
 * acquire_one_dep calls it.  item is this rank's pre-pinned db_s of the
 * block; args is {edt, db_guid, slot}; mode is read from depv[slot].mode.
 *
 * Single-atom acquire, as under PURGE: ONE CAS carries {count++, decision}
 * (see cache_owner_compute_next in arbiters.c for why the atomicity is
 * load-bearing).  The action decides where this acquire is served:
 *   SELF_SERVE  a write grant, a read grant or the resident copy serves the
 *               dep directly.  It never touches the pend stacks, which keeps
 *               the parked population equal to what a later grant's CAS
 *               reads, and allocates no node.
 *   SEND_*      this acquire opened the request: park the waiter FIRST, then
 *               send — by the time any answer to the request can exist, the
 *               opener's node is already drainable.
 *   PARK        its axis's request is out: park on it.  The transition that
 *               serves it (the request's answer, or for a reader a
 *               migration's DELIVER) counts it in its CAS and waits for a
 *               push that trails it, so it is awaited, never lost. */
void arts_handler_db_acquire(void *item, void *args) {
  struct arts_db_s *db = (struct arts_db_s *)item;
  struct arts_db_acquire_args_s *a = (struct arts_db_acquire_args_s *)args;
  struct arts_edt_s *edt = a->edt;
  unsigned int slot = a->slot;
  struct arts_db_cache_s *cache = &db->cache;
  arts_edt_dep_t *depv = (arts_edt_dep_t *)arts_get_depv(edt);
  arts_db_access_mode_t mode = depv[slot].mode;

  bool write = mode == DB_MODE_RW;
  arts_lf_stack_t *q = write ? &cache->rw_pending : &cache->ro_pending;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = write ? cache_owner_compute_next(cur, CACHE_OP_ACQ_RW, &act)
                 : cache_owner_compute_next(cur, CACHE_OP_ACQ_RO, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu has more %s acquires counted on one rank "
                 "than its cache word can hold (word=%llx)",
                 (unsigned long)cache->db_guid, write ? "write" : "read",
                 (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));

  if (act == CACHE_ACT_SELF_SERVE) {
    /* The permission or the copy was already held here, so the dep is served
     * without asking anyone — the retained grant's whole point.  Where the
     * write grant or the resident copy serves it, this is where a block whose
     * create took no hold gets its storage: on the acquiring thread's node,
     * before the EDT is handed a pointer. */
    (void)arts_db_buf_ensure(
        cache, atomic_load_explicit(&cache->db_size, memory_order_relaxed));
    uint8_t census = arts_db_census_serving(false);
    arts_db_resolve_slot_cached(edt, slot);
    arts_db_census_served(census);
    return;
  }

  /* SEND_* / PARK: park the waiter.  Push BEFORE any send so the node is
   * drainable before an answer to the request can arrive.  This waiter is
   * counted already, so a drainer may be waiting for the push: only the
   * node's small allocation and fill lie before it.  From the push on the
   * node is the drainer's, which may already have served the slot: neither
   * the node nor the slot is touched again here. */
  assert(act == CACHE_ACT_PARK || act == CACHE_ACT_SEND_RW ||
         act == CACHE_ACT_SEND_RO);
  struct arts_db_excl_waiter_s *w =
      (struct arts_db_excl_waiter_s *)arts_malloc(sizeof(*w));
  w->edt = edt;
  ARTS_DEP_WAITER_SET(w, edt);
  w->slot = slot;
  arts_sched_fuzz_point();
  arts_lf_stack_push(q, &w->link);

  /* The node is the drainer's now, yet the slot's pin, borrowed here, still
   * holds `cache` across the request's count and the send below, a self-sent
   * request body that can tear the home down included: every EXCL dependence
   * is serialized, so this runs in the EDT's walk, which owes the EDT an
   * account until it returns, and no resolution of the slot can schedule the
   * EDT (whose release drops the pin) before then.  A non-serialized EXCL
   * dependence would break it. */
  if (act == CACHE_ACT_SEND_RW || act == CACHE_ACT_SEND_RO) {
    arts_db_axis_take(db);
  }
  if (act == CACHE_ACT_SEND_RW) {
    arts_send_db_excl_request(cache, DB_MODE_RW);
  } else if (act == CACHE_ACT_SEND_RO) {
    arts_send_db_excl_request(cache, DB_MODE_RO);
  }
}

/* ===== arts_handler_db_excl_forward ====================================
 * @owner.  item_v is the full wire packet (arts_msg_excl_forward_packet_s *).
 * RW(mode) → install migrate_target (CAS into cache_state); RO(mode) → push
 * the reader rank onto ro_serve.  Then owner_try_execute drives the ship
 * (immediate if wc==0; otherwise the eventual release 0-edge does it).
 *
 * A read FORWARD whose reader is this rank serves it its own read request:
 * an answer, which acts on the descriptor the request's token names.  Any
 * other is a hop: the wire entry resolves the block once and runs
 * excl_forward_on.  A read FORWARD that finds no block reached an owner the
 * block's destroy retired since the home took the request in: the request's
 * count at the home goes back by the FORWARD's home token and the reader is
 * answered GONE, from the FORWARD's own fields.  A migration that finds no
 * block was forwarded for a write request pending at the destroy, outside
 * the contract: it ends the run (arts_db_miss). */
void arts_handler_db_excl_forward(void *item_v) {
  struct arts_msg_excl_forward_packet_s *p =
      (struct arts_msg_excl_forward_packet_s *)item_v;
  bool read = (arts_db_access_mode_t)p->mode == DB_MODE_RO;
  if (read && p->target == arts_global_rank_id) {
    lock_answer_own_read(arts_db_from_token(p->token, p->db_guid), p->db_guid,
                         p->home_token);
    return;
  }
  arts_shared_ptr_t db_h = arts_route_table_lookup_db(p->db_guid);
  if (db_h == NULL) {
    if (!read) {
      arts_db_miss(p->db_guid, "MSG_DB_EXCL_FORWARD");
    }
    excl_roret_send(p->db_guid, p->home_token);
    arts_send_db_gone(p->target, p->db_guid, p->token, 0u);
    return;
  }
  excl_forward_on(arts_shared_get(db_h), p);
  arts_shared_release(&db_h);
}

/* The home forwarded this rank, the owner its lock word names, this rank's
 * own read request: a request held through the write phase that made this
 * rank the owner.  It is answered here.  Its readers are holders under the
 * owner bit already (the migration's DELIVER that made this rank resident
 * served them), so the answer serves no one: nothing is queued on ro_serve,
 * no writer is waited for and the write permission is untouched.  One CAS
 * closes the read axis and decides on owed, reading no tag: with the
 * destroy's answer owed (the notice came after this rank's retire) it sends
 * that answer.  Then the RO_RETURN gives back the home's count of the
 * request, by the home's token the FORWARD carried, which keeps the home in
 * its read phase until it lands, so the bytes cannot leave this rank
 * meanwhile; a RECALL that arrives later finds the read axis idle.  `db` is
 * the descriptor the request's token names, which that request's count
 * keeps; the count goes last. */
static void lock_answer_own_read(struct arts_db_s *db, arts_guid_t db_guid,
                                 uint64_t home_token) {
  struct arts_db_cache_s *cache = &db->cache;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = cache_owner_compute_next(cur, CACHE_OP_OWN_RO, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu: the home forwarded this rank its own read "
                 "request, and this rank is not its owner or has no read "
                 "request out (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
    arts_sched_fuzz_point(); /* widen the decision<->CAS window */
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == CACHE_ACT_RETIRED) {
    LOCK_NOTICE_OWED_COUNT(-1);
    arts_send_db_notice_owed(db, db->notice_home_token);
  }
#ifdef ARTS_DEBUG_INJECTION
  if (arts_excl_own_read_return_hook != NULL) {
    arts_excl_own_read_return_hook(db_guid);
  }
#endif
  arts_send_db_excl_roret(db, home_token);
  arts_db_axis_drop(db, 1u);
}

static void excl_forward_on(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  const struct arts_msg_excl_forward_packet_s *p =
      (const struct arts_msg_excl_forward_packet_s *)args_v;
  struct arts_db_cache_s *cache = &db->cache;

  if ((arts_db_access_mode_t)p->mode == DB_MODE_RW) {
    /* Stash the migrate target's landing and tokens BEFORE the CAS that
     * publishes the target (single in-flight migration per owner — home
     * serializes by CONFIRM — so these plain stores have no concurrent
     * writer; the shipping actor reads them only after observing the
     * published target). */
    cache->migrate_rdzv.addr = p->rdzv.addr;
    cache->migrate_rdzv.key = p->rdzv.key;
    cache->migrate_rdzv.txid = p->rdzv.txid;
    cache->migrate_token = p->token;
    cache->migrate_home_token = p->home_token;
    /* Install the migrate target into the word (single CAS preserving the
     * rest). push-before-decision is not needed here — there is exactly one
     * in-flight migrate target per owner (home serializes FORWARD-migrate by
     * CONFIRM). */
    uint64_t cur, next;
    do {
      cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      next =
          (cur & ~CACHE_MIGRATE_TARGET_FIELD) |
          (((uint64_t)p->target & CACHE_OWNER_MT_MASK) << CACHE_OWNER_MT_SHIFT);
    } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                    next, memory_order_acq_rel,
                                                    memory_order_acquire));
    owner_try_execute(cache, next);
  } else {
    /* A FORWARD of this rank's own read request is answered before it gets
     * here (lock_answer_own_read). */
    assert(p->target != arts_global_rank_id);
    /* Push the reader rank onto ro_serve, THEN owner_try_execute — push-then-
     * recheck, so a reader pushed just after a drain is not stranded. */
    struct arts_lock_ro_serve_node_s *rn =
        (struct arts_lock_ro_serve_node_s *)arts_malloc(sizeof(*rn));
    rn->rank = p->target;
    rn->tag = p->tag;
    rn->rdzv.addr = p->rdzv.addr;
    rn->rdzv.key = p->rdzv.key;
    rn->rdzv.txid = p->rdzv.txid;
    rn->token = p->token;
    rn->home_token = p->home_token;
    arts_lf_stack_push(&cache->ro_serve, &rn->link);
    /* Same-word pairing with every transition that opens the serve gate (the
     * zero-edge releases, the write DELIVER): of this RMW and theirs, the
     * later in cache_state's modification order reads the earlier, so either
     * that transition's probe of ro_serve sees this push or the gate load in
     * owner_try_execute sees the gate open.  acq_rel, and its value used: an
     * idempotent RMW whose result is unused can be compiled to no
     * instruction (x86 below seq_cst). */
    owner_try_execute(cache, atomic_fetch_or_explicit(&cache->cache_state, 0u,
                                                      memory_order_acq_rel));
  }
}

/* ===== arts_handler_db_excl_deliver ====================================
 * An answer @target.  payload is the full contiguous wire buffer (header +
 * db_size data bytes); size is the byte count.
 *
 *   RW → become owner: install the data, set owner-bit + rw_st=GRANT (CAS),
 *        drain rw_pending (the parked RW writers are secured + ready), then
 *        the readers parked on the read request if it is out (holders now
 *        under the owner bit), send CONFIRM to home, then owner_try_execute
 *        (in case a migrate_target / ro_serve was already pending — RW chain
 *        / RW→RO flip).
 *   RO → install the copy, keep the home's token for the grant's return, and
 *        in one CAS decide on owed and the readers parked on the request:
 *        serve them, keep the grant, return it at once, or, owed, close the
 *        request and send the destroy's answer.
 *
 * It acts on the descriptor the token names, which the request's count
 * keeps, and the count goes last.  On a retired one a migration commits
 * nothing and drops that count once any bytes in flight have landed; a read
 * grant commits whatever the tag shows and decides in its CAS.  Data is
 * installed BEFORE the CAS so drained waiters observe it. */
/* Post-arrival tail of the DELIVER handler: the state transition + drains /
 * CONFIRM / return, run once the payload bytes are available.  `data` is the
 * inline same-rank payload; NULL on the one-sided path, whose bytes already
 * sit in the stable buffer.  The CAS closes the delivered axis: its count
 * goes last. */
static void lock_deliver_commit(struct arts_db_s *db, arts_guid_t db_guid,
                                uint32_t tag, arts_db_access_mode_t mode,
                                const void *data, uint64_t data_size,
                                uint64_t home_token);
static void excl_deliver_on(struct arts_db_s *db,
                            const struct arts_msg_excl_deliver_packet_s *p,
                            size_t size);

/* Rendezvous continuation: the deliver payload fully landed, in place in the
 * stable buffer for either mode.  Runs the commit.  The context borrows the
 * request's count: the axis stays open until the commit this callback
 * runs. */
struct lock_deliver_landed_ctx_s {
  struct arts_db_s *db; /* the token's descriptor */
  arts_guid_t db_guid;
  arts_db_access_mode_t mode;
  uint64_t data_size;
  uint64_t home_token;
  /* A one-sided DELIVER splits the packet frame from the commit frame: the
   * handler hands off to the rendezvous continuation and the packet's lifetime
   * ends there, while the CAS that decides GRANT vs GRANT_PURGE runs later in
   * lock_deliver_commit, which never sees the packet.  Every multinode RO serve
   * takes that path, so the tag MUST ride here. */
  uint32_t tag;
  /* The descriptor was retired when the pairing was registered: the
   * request's count is this context's, since no sweep reaches it. */
  bool owned;
};

static void lock_deliver_landed_cb(void *arg) {
  struct lock_deliver_landed_ctx_s *ctx =
      (struct lock_deliver_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->db;
  if (ctx->mode == DB_MODE_RW && arts_db_token_retired(db, ctx->db_guid)) {
    /* A migration retired before or while the pairing was outstanding: the
     * bytes have landed in the stable buffer, nothing is admitted or
     * confirmed, and the count goes only now, after them.  A read grant
     * decides in its commit's CAS. */
    arts_free(ctx);
    arts_db_axis_drop(db, 1u);
    return;
  }
  /* A one-sided payload comes from another rank. */
  uint8_t census = arts_db_census_serving(true);
  lock_deliver_commit(db, ctx->db_guid, ctx->tag, ctx->mode, NULL,
                      ctx->data_size, ctx->home_token);
  arts_db_census_served(census);
  arts_free(ctx);
}

/* The teardown found the bytes never landed, and none can land now (reclaim
 * runs after the endpoint closed); the landing is the stable buffer.  The
 * context drops the request's count only when it owns it. */
static void lock_deliver_landed_discard(void *arg) {
  struct lock_deliver_landed_ctx_s *ctx =
      (struct lock_deliver_landed_ctx_s *)arg;
  struct arts_db_s *db = ctx->owned ? ctx->db : NULL;
  arts_free(ctx);
  if (db != NULL) {
    arts_db_axis_drop(db, 1u);
  }
}

void arts_handler_db_excl_deliver(void *payload, size_t size) {
  struct arts_msg_excl_deliver_packet_s *p =
      (struct arts_msg_excl_deliver_packet_s *)payload;
  excl_deliver_on(arts_db_from_token(p->token, p->db_guid), p, size);
}

/* The DELIVER's body on the target's descriptor.  On a retired one a
 * migration commits nothing: one that ends there is not confirmed, its write
 * request having been pending at the teardown, which the destroy contract
 * excludes.  A read grant commits wherever its CAS decides. */
static void excl_deliver_on(struct arts_db_s *db,
                            const struct arts_msg_excl_deliver_packet_s *p,
                            size_t size) {
  arts_db_access_mode_t mode = (arts_db_access_mode_t)p->mode;
  const void *data = (const char *)p + sizeof(*p);
  uint64_t data_size = (uint64_t)size - (uint64_t)sizeof(*p);
  bool retired = arts_db_token_retired(db, p->db_guid);
  bool commits = mode == DB_MODE_RO || !retired;

  if (commits) {
    /* Hinted first touch: the size may still be unlearned here. */
    arts_db_cache_learn_size(&db->cache, p->data_size);
  }

  if (p->rdzv_txid != 0) {
    /* One-sided deliver: pair this packet with the write completion (either
     * order); the commit runs once both are in.  The bytes land in this
     * descriptor's stable buffer, so even a retired one keeps its count
     * until they have. */
    struct lock_deliver_landed_ctx_s *ctx =
        (struct lock_deliver_landed_ctx_s *)arts_malloc(sizeof(*ctx));
    ctx->db = db;
    ctx->db_guid = p->db_guid;
    ctx->mode = mode;
    ctx->data_size = p->data_size;
    ctx->home_token = p->home_token;
    ctx->tag = p->tag;
    ctx->owned = retired;
    arts_net_rdzv_expect(p->rdzv_txid, p->data_size, lock_deliver_landed_cb,
                         lock_deliver_landed_discard, ctx);
    return;
  }
  if (!commits) {
    arts_db_axis_drop(db, 1u); /* nothing in flight */
    return;
  }

  /* Same-rank / data-less deliver: inline payload (if any), no landing. */
  uint8_t census = arts_db_census_serving_from(p->header.rank);
  lock_deliver_commit(db, p->db_guid, p->tag, mode,
                      (data_size > 0u) ? data : NULL, data_size, p->home_token);
  arts_db_census_served(census);
}

static void lock_deliver_commit(struct arts_db_s *db, arts_guid_t db_guid,
                                uint32_t tag, arts_db_access_mode_t mode,
                                const void *data, uint64_t data_size,
                                uint64_t home_token) {
  struct arts_db_cache_s *cache = &db->cache;

  if (mode == DB_MODE_RW) {
    /* Migration is the ONLY thing that moves buffer data (owner→owner).  A
     * one-sided migration already landed IN PLACE in the stable buffer ("imm
     * seen => buffer valid"; no concurrent holder — migration is
     * CONFIRM-gated, single owner, global-lock excluded); a same-rank inline
     * payload installs here.  Then become owner: owner-bit + rw_st=GRANT in
     * one CAS (migrate_target stays NO_TARGET — a chained migrate is
     * installed later by a fresh FORWARD). */
    if (data != NULL && data_size > 0u) {
      arts_db_buf_write_inplace(cache, data, data_size);
    }
    uint32_t act;
    uint64_t cur, next;
    do {
      cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      next = cache_owner_compute_next(cur, CACHE_OP_GRANT_RW, &act);
      /* A migration answers this rank's write request. */
      if (act == CACHE_ACT_LATE) {
        ARTS_ERROR("lock: guid %lu got a write grant it has no request out "
                   "for (word=%llx)",
                   (unsigned long)db_guid, (unsigned long long)cur);
      }
      arts_sched_fuzz_point(); /* widen the decision<->CAS window */
    } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                    next, memory_order_acq_rel,
                                                    memory_order_acquire));
    lock_drain_pending(&cache->rw_pending, cache_owner_parked_rw(cur));
    /* The readers parked on the read request, if it is out, are holders under
     * the owner bit from the CAS on: they run with the writers, before the
     * CONFIRM leaves, and a migration away waits for them as for the
     * writers.  The request stays out, covered, until its own answer. */
    uint32_t covered = cache_owner_parked_ro(cur);
    if (covered != 0u) {
      INCREMENT_NUM_DB_READ_COVERED_BY(1);
      lock_drain_pending(&cache->ro_pending, covered);
    }
    /* Tell home the migration is complete so it can advance (RW chain / flip).
     */
    arts_send_db_excl_confirm(db, home_token);
    /* A migrate_target / ro_serve may already be pending (home chained the next
     * action); drive it. */
    owner_try_execute(cache, next);
  } else {
    /* RO grant: a borrower receives a read-only copy from the owner, another
     * rank (an owner answers its own read request in place).  The one-sided
     * bytes already sit in the stable buffer, an inline payload installs here.
     * A read grant never meets this rank holding the write grant or ownership:
     * the home counts this grant in its read phase until its RO_RETURN, so no
     * write phase -- no migration to this rank -- can start while it is out.
     * Meeting either is a grant for no request: fatal.  One CAS decides, the
     * descriptor's retire tag unread: owed (the descriptor was retired since)
     * closes the request with nothing admitted, and the frame returns the
     * grant and sends the destroy's answer; readers parked on the request are
     * served under the grant (ro_granted: it owes its return, which a grant
     * marked for return repays at the count's zero edge); with none a grant is
     * kept, or, marked for return or overtaken by a recall, closes the request
     * and goes back at once.  The home's token, which a later RO_RETURN
     * echoes, is kept before the CAS that publishes the grant. */
    bool marked = tag != 0u;
    uint32_t act;
    uint64_t cur, next;
    bool installed = false;
    assert(home_token != 0u && "a read serve carries the home's token");
    atomic_store_explicit(&cache->ro_home_token, home_token,
                          memory_order_relaxed);
    do {
      cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
      next = marked
                 ? cache_owner_compute_next(cur, CACHE_OP_GRANT_RO_MARKED, &act)
                 : cache_owner_compute_next(cur, CACHE_OP_GRANT_RO, &act);
      if (act == CACHE_ACT_LATE) {
        if (CACHE_RW_ST(cur) == CACHE_ST_GRANT || CACHE_OWNER(cur) == 1u) {
          ARTS_ERROR("lock: guid %lu got a read grant while it holds the "
                     "write grant or ownership (word=%llx)",
                     (unsigned long)db_guid, (unsigned long long)cur);
        }
        ARTS_ERROR("lock: guid %lu got a read grant it has no read request "
                   "out for (word=%llx)",
                   (unsigned long)db_guid, (unsigned long long)cur);
      }
      if (!installed) {
        /* Deferred commit (universal invariant): a grant may become observable
         * only AFTER its bytes are installed.  A one-sided serve landed in the
         * stable buffer before this continuation ran; an inline payload is
         * installed here, BEFORE the CAS that publishes ros=GRANT: the moment
         * any acquirer observes GRANT (its acquire-load of cache_state pairing
         * with this CAS's release) it can be granted locally and read the
         * buffer, so publishing first would hand out the not-yet-installed
         * (stale) bytes.  Installing pre-publish is safe: while this rank's RO
         * grant is outstanding the home cannot start an RW phase (its r-count
         * includes this grant), so no ownership DELIVER can race this commit;
         * and with ros still REQ every local RO acquire parks, so no reader
         * touches the buffer until the publish. */
        if (data != NULL && data_size > 0u) {
          arts_db_buf_write_inplace(cache, data, data_size);
        }
        installed = true;
      }
      arts_sched_fuzz_point(); /* widen the decision<->CAS window */
    } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                    next, memory_order_acq_rel,
                                                    memory_order_acquire));
    switch (act) {
    case CACHE_ACT_DRAIN_RO:
      /* Bytes were installed before the publish above; wake the parked
       * readers. */
      lock_drain_pending(&cache->ro_pending, cache_owner_parked_ro(cur));
      break;
    case CACHE_ACT_REL_RO:
      arts_send_db_excl_roret(db, home_token);
      break;
    case CACHE_ACT_RETIRED:
      LOCK_NOTICE_OWED_COUNT(-1);
      arts_send_db_notice_owed(db, db->notice_home_token);
      arts_send_db_excl_roret(db, home_token);
      break;
    default:
      break; /* kept: a later reader of this rank is served by it */
    }
  }

  arts_db_axis_drop(db, 1u);
}

/* ===== arts_db_release_rw / arts_db_release_ro =========================
 * Release — single-word CAS via cache_owner_compute_next, then dispatch the
 * returned action.
 *
 * RW: wc-- (+ 0-edge migration decision) in ONE CAS.  CACHE_ACT_MIGRATE means
 *     the 0-edge cleared owner-bit + migrate_target in the same next-state
 *     (publish-before-send); ship DELIVER(RW) to the target.  No home
 *     publish, no ACK — data is sticky on the owner.  No pending target →
 *     sticky (no-op).
 * RO: rc--; on the 0-edge — if this rank is still the owner,
 *     owner_try_execute (drive any pending RO serve / migration now that
 *     readers are gone); else RORET to home (a remote RO copy holder
 *     returning its grant).
 *
 * A count of 0 means this rank holds nothing to release — skip rather than
 * underflow. */
/* A create's hold is this arm's ordinary write hold, taken when the block was
 * made; the bytes under it are the cache's own, so the release needs no
 * pointer to them. */
void arts_db_release_created(struct arts_db_cache_s *cache) {
  arts_db_release_rw(cache, NULL);
}

/* Nothing to publish: a reader on another rank is admitted only once no rank
 * holds the write turn, so it reads the hold's bytes whenever they were
 * written, and a reader on this rank reads the buffer the writer writes. */
void arts_db_publish_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)cache;
  (void)payload;
}

void arts_db_publish_created(struct arts_db_cache_s *cache) { (void)cache; }

void arts_db_release_rw(struct arts_db_cache_s *cache, void *payload) {
  (void)payload;
  uint32_t act;
  uint64_t cur, next;
  uint32_t target = ARTS_EXCL_NO_TARGET;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (CACHE_RW_CNT(cur) == 0u) {
      return; /* nothing held */
    }
    target = CACHE_MIGRATE_TARGET(cur); /* captured pre-CAS for the ship */
    next = cache_owner_compute_next(cur, CACHE_OP_REL_RW, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (act == CACHE_ACT_MIGRATE) {
    /* owner-bit + migrate_target already cleared (published) inside the CAS;
     * ship the buffer to the target now. */
    arts_shared_ptr_t buf_h = arts_db_buf_acquire(cache);
    struct arts_db_buffer_s *buf =
        (struct arts_db_buffer_s *)arts_shared_get(buf_h);
    uint64_t ds = (buf != NULL) ? atomic_load_explicit(&cache->db_size,
                                                       memory_order_relaxed)
                                : 0u;
    /* Consume the pending migrate target's landing and tokens; buf_h
     * transfers into the deliver sender (PUT source pin). */
    struct arts_rdzv_landing_s mt_rdzv = cache->migrate_rdzv;
    uint64_t mt_token = cache->migrate_token;
    uint64_t mt_home_token = cache->migrate_home_token;
    cache->migrate_rdzv = ARTS_RDZV_NO_LANDING;
    cache->migrate_token = 0u;
    cache->migrate_home_token = 0u;
    arts_send_db_excl_deliver(target, cache->db_guid, (uint32_t)DB_MODE_RW,
                              /*tag=*/0u, &mt_rdzv, buf_h, ds, mt_token,
                              mt_home_token);
  } else if (CACHE_RW_CNT(next) == 0u && CACHE_OWNER(next) == 1u) {
    /* Sticky 0-edge (no pending migration): the writer phase just ended and we
     * remain the owner.  Drive any RO readers the home queued via
     * FORWARD(serve) during the write phase: they sit in ro_serve until the last
     * writer leaves.  No-op on a single node, where ro_serve is always empty. */
    owner_try_execute(cache, next);
  }
}

void arts_db_release_ro(struct arts_db_cache_s *cache) {
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (CACHE_RO_CNT(cur) == 0u) {
      return; /* nothing held */
    }
    next = cache_owner_compute_next(cur, CACHE_OP_REL_RO, &act);
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  /* Whether a RO_RETURN goes out is derived from the COMMITTED transition, not
   * from a re-read of the word: ro_st(cur) in {REQ, GRANT, GRANT_PURGE} and
   * ro_st(next) == IDLE.  That CAS is the exactly-once token, so a concurrent
   * recall cannot make two sites send for one grant.  Keying off ro_granted
   * instead would fire on EVERY retaining zero edge — dropping the home's r,
   * letting a writer in while this rank still holds ro_st == GRANT, and serving
   * stale bytes to its next reader. */
  bool relinquished =
      (CACHE_RO_ST(cur) != CACHE_ST_IDLE) && (CACHE_RO_ST(next) == CACHE_ST_IDLE);
  if (relinquished && CACHE_GRANTED(cur)) {
    arts_send_db_excl_roret(
        arts_db_of_cache(cache),
        atomic_load_explicit(&cache->ro_home_token, memory_order_relaxed));
  }
  /* The engine must be driven on EVERY rc zero edge, whether or not the grant
   * was relinquished: it is the only driver for a deferred lend or migration,
   * and under RETAIN the retaining edge is the common one. */
  if (act == CACHE_ACT_REL_RO) {
    uint64_t now =
        atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    if (CACHE_OWNER(now) == 1u) {
      owner_try_execute(cache, now);
    }
  }
}

/* The caller's write hold is counted in wc under rws == GRANT (a demote needs
 * no live granted writer, so none can have run), so the reader joins the held
 * grant (SELF_SERVE) and ro_st is left alone: from here the migration gate
 * sees rc > 0, so the bytes stay resident until rc falls to zero; the read
 * serve, which admits readers, can demote the write permission as soon as no
 * granted writer is live.  Any other answer means the caller holds no write
 * grant here. */
void arts_db_join_read(struct arts_db_cache_s *cache) {
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = cache_owner_compute_next(cur, CACHE_OP_ACQ_RO, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu has more read acquires counted on one rank "
                 "than its cache word can hold (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
    if (act != CACHE_ACT_SELF_SERVE) {
      ARTS_ERROR("lock: guid %lu: a downgrade found no write grant of its own "
                 "on this rank (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
}

/* ===== the home's marked word ===========================================
 * The counting step that takes the marked word to zero counts retires the
 * home (one call), then consumes the round's retire unit.  The round, begun
 * before the mark, keeps the descriptor across both: its end needs that
 * unit.  The caller touches the descriptor no more unless it holds a count
 * of its own. */
static void lock_retire_at_zero(struct arts_db_s *db) {
  bool live = arts_db_destroy_retire(db);
  assert(live && "the marked home's one retire found it live in its route "
                 "slot, which keeps it until the round's end");
  (void)live;
  arts_db_destroy_finish(db);
}

/* Each read request of the drained list `node` (from ro_waiters, counted in r)
 * is held at the marked home: answered GONE, from the node's own fields, with
 * its counting step on r, the step before the answer.  The step that takes
 * the word to zero counts can only be the last node's, and it retires the
 * home; the caller touches the descriptor no more unless it holds a count of
 * its own. */
static void lock_gone_held(struct arts_db_s *db, arts_lf_link_t *node) {
  arts_guid_t db_guid = db->cache.db_guid;
  while (node != NULL) {
    arts_lf_link_t *nx =
        atomic_load_explicit(&node->next, memory_order_relaxed);
    struct arts_lock_ro_node_s *rn =
        ARTS_CONTAINER_OF(node, struct arts_lock_ro_node_s, link);
    unsigned int rank = rn->rank;
    uint64_t token = rn->token;
    arts_free(rn);
    uint32_t action;
    uint64_t cur, next;
    do {
      cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
      /* A node on ro_waiters is a read request this word counts. */
      assert(LOCK_PHASE(cur) == EXCL_PHASE_MARKED && LOCK_R(cur) != 0u);
      next = lock_owner_compute_next(cur, EXCL_OP_RO_CANCEL, /*new_owner=*/0u,
                                     &action);
    } while (!atomic_compare_exchange_weak_explicit(&db->lock_state, &cur, next,
                                                    memory_order_acq_rel,
                                                    memory_order_acquire));
    arts_send_db_gone(rank, db_guid, token, 0u);
    if (lock_owner_zero_counts(cur, next)) {
      lock_retire_at_zero(db);
    }
    node = nx;
  }
}

/* The destroy marks the home's word, and the counting step that takes the
 * marked word to zero counts retires the home.  No release here owes the
 * home anything it must wait for: the payload legs move owner->owner, a
 * pending migration means a live acquire, which the destroy contract
 * excludes, and a CONFIRM or a RO_RETURN that trails the destroy acts on the
 * marked home its token names, which its unit in w or r keeps installed.
 *
 * The frame, on the descriptor it runs under the count of: the destroy round
 * begins (its count, the frame's unit and the unit of the retire; a begin
 * that finds the round begun, open or ended, is a second destroy and ends
 * the run), then the mark's CAS, which so always marks a word no destroy
 * marked; then the home rank's own cache, under one more unit of the round,
 * which goes back unless the home rank's read request is out (its closer
 * consumes it); then one notice per roster rank but this one, each charged
 * before it leaves; then every read request held on ro_waiters is answered
 * GONE with its counting step; then the counting step of the read grant the
 * home rank's own step cancelled; then, when the mark's CAS found zero
 * counts, the retire; then the frame's unit. */
void arts_db_destroy_arrived(struct arts_db_s *db) {
  arts_guid_t guid = db->cache.db_guid;
  if (!arts_db_destroy_begin(db, 2u)) {
    arts_db_destroy_second(guid);
  }
  arts_sched_fuzz_point();
  uint32_t action;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    assert(LOCK_PHASE(cur) != EXCL_PHASE_MARKED &&
           "only the frame whose round's begin won marks the home's word");
    next = lock_owner_compute_next(cur, EXCL_OP_TEARDOWN, /*new_owner=*/0u,
                                   &action);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  uint32_t own_cancelled = 0u;
  if (!arts_excl_notice_step(db, arts_db_destroy_charge(db), &own_cancelled)) {
    arts_db_destroy_finish(db);
  }
  struct arts_rank_bitset_cursor_s c =
      arts_rank_bitset_cursor(&db->cached_ranks);
  unsigned int rank;
  while (arts_rank_bitset_next(&c, &rank)) {
    if (rank != arts_global_rank_id) {
      uint64_t token = arts_db_destroy_charge(db);
      arts_send_db_cache_destroy(rank, guid, token);
    }
  }
  lock_gone_held(db, arts_lf_stack_drain(&db->ro_waiters));
  if (own_cancelled != 0u) {
    arts_excl_answer_cancelled(db);
  }
  if (LOCK_W(cur) == 0u && LOCK_R(cur) == 0u) {
    lock_retire_at_zero(db);
  }
  arts_db_destroy_finish(db);
}

/* ===== Home-side handlers ==============================================
 * The home directory arbiter + action dispatch.  Each handler runs the single-
 * word lock_state CAS via lock_owner_compute_next, then dispatches the returned
 * FORWARD action to the current owner (LOCK_OWNER() of the freshly-CAS'd word),
 * resolving the migrate target / served reader(s) from the home's queues.
 *
 * They run CONCURRENTLY across progress threads with no mutex; correctness
 * rests entirely on the single-word CAS plus the home's queues.  The
 * protocol tolerates message reorder because the transport guarantees no
 * per-peer FIFO: r counts the read requests taken in whose RO_RETURN has not
 * come back, so it may transiently exceed the rank count, and the write flip
 * is gated on r reaching zero rather than on any arrival order. */

/* The landing a FORWARD names for its target.  A target on another rank
 * advertised its own with its request.  A home target requested without one
 * but placed its stable buffer then, so the advertisement for it is drawn
 * here, and only when the owner is another rank (an owner that is the target
 * moves no payload).  The home's size is fixed from its create on, so this
 * reading is the one the request placed with. */
static struct arts_rdzv_landing_s
forward_target_landing(struct arts_db_s *db, unsigned int owner,
                       unsigned int target,
                       const struct arts_rdzv_landing_s *advertised) {
  struct arts_rdzv_landing_s out = *advertised;
  if (advertised->txid == 0 && target == arts_global_rank_id &&
      owner != arts_global_rank_id) {
    (void)lock_stable_advertise(&db->cache, lock_stable_size(&db->cache), &out);
  }
  return out;
}

/* Dispatch a MIGRATE or SERVE_ALL FORWARD action after the lock_state CAS
 * committed.  `word` is the freshly-CAS'd lock_state, whose LOCK_OWNER() names
 * the rank to FORWARD to.  SERVE_ONE is not handled here: its target is the
 * requesting rank, which the word does not carry. */
static void lock_owner_home_forward(struct arts_db_s *db, uint32_t action,
                                   uint64_t word) {
  unsigned int owner = LOCK_OWNER(word);
  if (action == EXCL_ACTION_FORWARD_MIGRATE) {
    /* peek, not pop: the requester stays queued until its own CONFIRM pops it,
     * which is what makes "queue front == the rank that will CONFIRM" hold. */
    unsigned int target;
    struct arts_rdzv_landing_s target_rdzv;
    uint64_t target_token;
    if (arts_home_grantreq_queue_peek(&db->rw_waiters, &target, &target_rdzv,
                                      NULL, &target_token)) {
      target_rdzv = forward_target_landing(db, owner, target, &target_rdzv);
      arts_send_db_excl_forward(db, owner, (uint32_t)DB_MODE_RW, target,
                                /*tag=*/0u, &target_rdzv, target_token,
                                arts_db_token(db));
    }
  } else if (action == EXCL_ACTION_FORWARD_SERVE_ALL) {
    /* The relinquish policy stamped on this batch comes from a FRESH load taken
     * AFTER the drain below, never from the CAS word this frame committed.  The
     * drain takes the WHOLE stack, so this frame forwards other readers' nodes
     * too, and its own word can already be stale for them:
     *
     *   R1 commits its CAS (w==0) and is preempted before draining.  W commits
     *   w:0->1 and drains the roster, recalling only R1.  R2 sets its roster bit
     *   and pushes.  R1 resumes, drains BOTH and stamps both from its stale word
     *   -> R2 retains untagged and was never recalled, and w cannot fall to zero
     *   until W is served, which needs r==0, which needs R2's return.
     *
     * The error directions are asymmetric and settle it: over-stamping costs a
     * re-fetch, under-stamping hangs.  Moving the drain ahead of the forward, or
     * reverting to the committed word, silently reopens that hang. */
    /* The owner comes from that same fresh load, for the same reason: a frame
     * preempted between its CAS and its drain can resume after the phase it
     * committed has passed, and then drain readers that arrived in the write
     * phase that followed.  Forwarding those to the owner of its own word
     * would serve them from a rank that has migrated away (the serve node
     * strands there and r never falls) or alongside a migration PUT into the
     * same reader's buffer.  Every queued node is a counted reader, so a
     * post-drain load that shows the read phase pins both the phase and the
     * owner until these readers are served; any other phase means the nodes
     * are held readers that the next flip must serve — put them back and look
     * once more, since that flip may have drained between the drain and the
     * push-back.  The push-back and the flip's drain are acq_rel RMWs of the
     * one stack head: if the flip's drain is the later one it takes the nodes;
     * if not, the last push-back reads its drain and synchronizes with it, so
     * the re-load sees the flip's CAS (and the read phase, which the nodes'
     * own counts hold open).
     *
     * FORWARD-serve each reader UNCONDITIONALLY (the fixed single-target
     * packet, same shape as SERVE_ONE).  The reader may be the owner the
     * fresh load names: its request was held through the write phase that
     * made it the owner.  That owner answers its own request in place
     * (lock_answer_own_read).
     *
     * A fresh load that shows the mark (the block's destroy, which keeps
     * every count) answers every node drained GONE with its counting step,
     * as the marking frame's own drain does; the push-back's re-load treats
     * the mark the same way, draining again, since the marking frame's drain
     * may have run between this frame's drain and its push-back. */
    for (;;) {
      arts_sched_fuzz_point();
      arts_lf_link_t *node = arts_lf_stack_drain(&db->ro_waiters);
      if (node == NULL) {
        break;
      }
      uint64_t fresh =
          atomic_load_explicit(&db->lock_state, memory_order_acquire);
      if (LOCK_PHASE(fresh) == EXCL_PHASE_MARKED) {
        lock_gone_held(db, node);
        break;
      }
      if (LOCK_PHASE(fresh) == EXCL_PHASE_RO) {
        unsigned int serve_owner = LOCK_OWNER(fresh);
        uint32_t tag = (LOCK_W(fresh) > 0u) ? 1u : 0u;
        while (node != NULL) {
          arts_lf_link_t *nx =
              atomic_load_explicit(&node->next, memory_order_relaxed);
          struct arts_lock_ro_node_s *rn =
              ARTS_CONTAINER_OF(node, struct arts_lock_ro_node_s, link);
          struct arts_rdzv_landing_s serve_rdzv =
              forward_target_landing(db, serve_owner, rn->rank, &rn->rdzv);
          arts_send_db_excl_forward(db, serve_owner, (uint32_t)DB_MODE_RO,
                                    rn->rank, tag, &serve_rdzv, rn->token,
                                    arts_db_token(db));
          arts_free(rn);
          node = nx;
        }
        break;
      }
      arts_sched_fuzz_point();
      while (node != NULL) {
        arts_lf_link_t *nx =
            atomic_load_explicit(&node->next, memory_order_relaxed);
        arts_lf_stack_push(&db->ro_waiters, node);
        node = nx;
      }
      /* Same-word pairing with the drain of ro_waiters by the flipping frame
       * (this function, after the CAS that opens the read phase) and by the
       * marking frame (after the mark's CAS): either that drain takes these
       * nodes or this load sees the read phase or the mark.  No fence. */
      fresh = atomic_load_explicit(&db->lock_state, memory_order_acquire);
      if (LOCK_PHASE(fresh) != EXCL_PHASE_RO &&
          LOCK_PHASE(fresh) != EXCL_PHASE_MARKED) {
        break; /* still held: the flip that ends this write phase serves them */
      }
    }
  }
}

/* ===== arts_handler_db_excl_request ====================================
 * @home.  item_v is the home db_s, held by the dispatcher's resolution or a
 * self-send's count; args_v is an arts_db_excl_request_args_s.
 *
 * A write request pushes onto its queue BEFORE the CAS, so "queued ⟹ counted"
 * holds and any transition that observes w also finds the node; a read request
 * pushes AFTER its CAS, so "queued ⟹ counted" holds the other way round — a
 * drain never forwards a serve for a reader the word does not yet count (see
 * the RO arm).  A write request that finds the lock idle FORWARDs the owner to
 * migrate to the queue front; a read request is served at once in the read-only
 * or idle phase and otherwise held for the eventual flip.  At the marked word
 * (the block's destroy) a read request is answered GONE, uncounted, and a
 * write request, an acquire issued after the destroy, ends the run. */
void arts_handler_db_excl_request(void *item_v, void *args_v) {
  struct arts_db_s *db = (struct arts_db_s *)item_v;
  struct arts_db_excl_request_args_s *a =
      (struct arts_db_excl_request_args_s *)args_v;
  unsigned int requester = a->requester;
  arts_db_access_mode_t mode = (arts_db_access_mode_t)a->mode;

  if (a->rdzv.txid == 0 && requester != arts_global_rank_id &&
      atomic_load_explicit(&db->cache.db_size, memory_order_relaxed) > 0 &&
      arts_global_rank_count > 1) {
    /* Another rank sizes its landing from the block's name: only a zero-size
     * block's request comes without one. */
    ARTS_ERROR("excl: guid %lu: a request from rank %u advertised no landing "
               "for a block of %llu bytes",
               (unsigned long)db->cache.db_guid, requester,
               (unsigned long long)atomic_load_explicit(&db->cache.db_size,
                                                        memory_order_relaxed));
  }

  arts_rank_bitset_note(&db->cached_ranks,
                        requester); /* destroy fan-out roster */

  uint32_t action;
  uint64_t cur, next;
  if (mode == DB_MODE_RW) {
    /* push-before-CAS: the requester is queued (and thus counted by w) before
     * the transition reads w, so a concurrent CONFIRM/peek sees it. */
    arts_home_grantreq_queue_push(&db->rw_waiters, requester, &a->rdzv,
                                  ARTS_GRANT_VERSION_NONE, a->token);
    arts_sched_fuzz_point();
    do {
      cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
      next = lock_owner_compute_next(cur, EXCL_OP_RW_ACQ, /*new_owner=*/0u,
                                    &action);
    } while (!atomic_compare_exchange_weak_explicit(&db->lock_state, &cur, next,
                                                    memory_order_acq_rel,
                                                    memory_order_acquire));
    if (LOCK_PHASE(cur) == EXCL_PHASE_MARKED) {
      ARTS_ERROR("lock: data block %lu: a write request from rank %u reached "
                 "its home after the block's destroy",
                 (unsigned long)db->cache.db_guid, requester);
    }
    arts_sched_fuzz_point();
    bool lifted = LOCK_W(cur) == 0u;
    if (action != EXCL_ACTION_FORWARD_MIGRATE) {
      INCREMENT_NUM_EXCL_QUEUE_WAIT_BY(1);
    }
    lock_owner_home_forward(db, action, next);
    /* First writer of the round: ask every rank holding an unmarked read grant
     * to give it back.  Placed AFTER the forward so a self-send cannot make the
     * outer frame act on a pre-nesting word.
     *
     * On the w 0->1 edge with r == 0 there is nothing to recall (a retained
     * grant always contributes to r), so the sends are skipped — and that case
     * is exactly `action == MIGRATE`, because phase RW implies w >= 1 and phase
     * IDLE implies r == 0.  The roster word is NOT cleared then: the bit is set
     * before the requester's r++ commits, so a rank can hold a set bit with its
     * r++ still in flight, and erasing it would leave that rank with no future
     * edge able to recall it — its grant would be retained forever and the home
     * would never reach r == 0 again.  The edge is the one this frame's own
     * CAS made. */
    if (lifted && LOCK_R(next) > 0u) {
      struct arts_rank_bitset_s *bs = &db->ro_retainers;
      for (unsigned int i = 0; i < bs->nwords; i++) {
        uint64_t w = atomic_exchange_explicit(&bs->words[i], 0ull,
                                              memory_order_acq_rel);
        while (w != 0ull) {
          unsigned int b = (unsigned int)__builtin_ctzll(w);
          w &= (w - 1ull);
          INCREMENT_NUM_EXCL_RECALL_SENT_BY(1);
          arts_send_db_excl_recall(db, (i * 64u) + b);
        }
      }
    }
  } else {
    /* Serving is ALWAYS a queue drain; there is deliberately no path that
     * serves the requester directly from a snapshot, because such a snapshot
     * can name an owner that has since migrated, stranding both the reader and
     * the home's r. */
    /* Roster the requester BEFORE the lock_state CAS.  That ordering is what
     * makes "served untagged implies eventually recalled" hold: the fetch_or
     * is sequenced before this rank's r++ CAS, and a later writer's w:0->1
     * CAS reads that CAS or a later RMW (every write of lock_state after its
     * init is an acq_rel RMW) and synchronizes with it, so the writer's
     * exchange of the roster, sequenced after its CAS, sees the bit.  The
     * edge is the one word both sides RMW, not the RMWs themselves: an RMW
     * is no fence.  Keep the set a fetch_or: a test-then-store could skip
     * the store on a stale read of a bit a writer has already taken. */
    arts_rank_bitset_set(&db->ro_retainers, requester);
    struct arts_lock_ro_node_s *n =
        (struct arts_lock_ro_node_s *)arts_malloc(sizeof(*n));
    n->rank = requester;
    n->rdzv = a->rdzv;
    n->token = a->token;
    do {
      cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
      next = lock_owner_compute_next(cur, EXCL_OP_RO_ACQ, /*new_owner=*/0u,
                                    &action);
    } while (!atomic_compare_exchange_weak_explicit(&db->lock_state, &cur, next,
                                                    memory_order_acq_rel,
                                                    memory_order_acquire));
    if (LOCK_PHASE(cur) == EXCL_PHASE_MARKED) {
      /* Refused by the marked word: answered GONE, uncounted, and judged at
       * its requester.  Inside the contract the request was covered by its
       * rank's write permission, whose readers released before the destroy.
       * To this rank's own request the answer runs inline
       * (arts_send_db_gone). */
      arts_free(n);
      arts_send_db_gone(requester, db->cache.db_guid, a->token, 0u);
      return;
    }
    if (action != EXCL_ACTION_FORWARD_SERVE_ONE) {
      INCREMENT_NUM_EXCL_QUEUE_WAIT_BY(1);
    }
    /* Queue AFTER the r++ CAS.  Every serve is a drain of the whole stack, so
     * a node queued before its count commits could be forwarded by another
     * frame while r does not yet hold it against the next write phase — and
     * the serve's PUT lands in the reader's stable buffer, which a migration
     * granted in that phase may then be writing.  Queued after the count, a
     * forwarded reader is always one the word pins the read phase on.
     *
     * The converse gap — a flip that observed this r++ and drained before the
     * push — is closed by the re-check below: the push and the flip's drain
     * are acq_rel RMWs of the one stack head, so either the flip's drain
     * reads the push and finds this node, or the push reads the drain and
     * synchronizes with it and the load finds the phase already read-only
     * (the read phase, never idle: this request's own count is unserved), or
     * the mark, which the marking frame's drain of ro_waiters follows the
     * same way. */
    arts_sched_fuzz_point();
    arts_lf_stack_push(&db->ro_waiters, &n->link);
    /* RO/idle phase (SERVE_ONE): drain ro_waiters and FORWARD each reader to
     * the freshly-CAS'd owner — this serves the just-pushed node (plus any
     * reader a concurrent request pushed; XCHG drain partitions are disjoint).
     * RW phase (NONE): the node stays held for the RW→RO flip's SERVE_ALL,
     * unless that flip already ran, or the destroy marked the word since this
     * CAS, whose frame's drain answers the held nodes GONE. */
    if (action == EXCL_ACTION_FORWARD_SERVE_ONE) {
      lock_owner_home_forward(db, EXCL_ACTION_FORWARD_SERVE_ALL, next);
    } else {
      /* Same-word pairing with the drain of ro_waiters by the flipping frame
       * (lock_owner_home_forward, after the CAS that opens the read phase)
       * and by the marking frame (after the mark's CAS): either that drain
       * takes this node or this load sees the read phase or the mark, and the
       * serve-all drain then forwards the node or answers it GONE.  No
       * fence. */
      arts_sched_fuzz_point();
      uint64_t fresh =
          atomic_load_explicit(&db->lock_state, memory_order_acquire);
      if (LOCK_PHASE(fresh) == EXCL_PHASE_RO ||
          LOCK_PHASE(fresh) == EXCL_PHASE_MARKED) {
        lock_owner_home_forward(db, EXCL_ACTION_FORWARD_SERVE_ALL, fresh);
      }
    }
  }
}

/* ===== arts_handler_db_excl_confirm ====================================
 * @home (direct dispatch).  item_v is the full wire packet
 * (arts_msg_excl_confirm_packet_s *); the new owner is packet->header.rank,
 * the sender (a self-send passes arts_global_rank_id and builds no packet).
 * An answer to the migration the home started: it acts on the descriptor
 * the home token names. */
void arts_handler_db_excl_confirm(void *item_v) {
  struct arts_msg_excl_confirm_packet_s *p =
      (struct arts_msg_excl_confirm_packet_s *)item_v;
  excl_confirm_answer(p->home_token, p->db_guid, p->header.rank);
}

/* Pop the RW waiter (the confirming requester), then CAS
 * lock_owner_compute_next(CONFIRM, new_owner) — this sets owner=new_owner +
 * w-- + next phase + action in ONE CAS.  Dispatch: MIGRATE → next RW migrate;
 * SERVE_ALL → RW→RO flip drain.
 *
 * The CONFIRM's unit in w keeps the home installed until its CAS: the
 * counting step that retires a marked home needs w at zero.  Its actions
 * after the CAS run under a count the CONFIRM takes before it (a serve-all
 * drain can meet the mark and answer the held reads GONE, whose last
 * counting step may retire the home while this frame still drains), dropped
 * after them.  On the marked word the CONFIRM takes the counting step (w--)
 * and the pop, and forwards and serves nothing: a read request held there
 * the marking frame's drain answered GONE; the step that takes the marked
 * word to zero counts retires the home. */
static void excl_confirm_answer(uint64_t home_token, arts_guid_t db_guid,
                                unsigned int new_owner) {
  struct arts_db_s *db = arts_db_from_token(home_token, db_guid);
  arts_db_axis_take(db);
  /* pop the confirming requester off the RW queue (it was the migrate
   * target).  front must equal new_owner (the home FORWARDed migrate to the
   * queue front, and CONFIRM comes only from that owner).  The target was
   * pushed before the FORWARD that made it one, and only its own CONFIRM
   * pops it, so the queue is never empty here; an empty one means w is zero,
   * whose decrement below borrows from the fields above it. */
  unsigned int front;
  bool popped =
      arts_home_grantreq_queue_pop(&db->rw_waiters, &front, NULL, NULL, NULL);
  assert(popped && "a CONFIRM found no migrate target queued");
  (void)popped;
  (void)front;

  uint32_t action;
  uint64_t cur, next;
  arts_sched_fuzz_point();
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    /* A CONFIRM ends a migration this home counted in w. */
    assert(LOCK_W(cur) != 0u);
    next = lock_owner_compute_next(cur, EXCL_OP_CONFIRM, new_owner, &action);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  if (LOCK_PHASE(cur) == EXCL_PHASE_MARKED) {
    if (lock_owner_zero_counts(cur, next)) {
      lock_retire_at_zero(db);
    }
  } else {
    lock_owner_home_forward(db, action, next);
  }
  arts_db_axis_drop(db, 1u);
}

/* ===== arts_handler_db_excl_roret ======================================
 * An answer @home (direct dispatch).  item_v is the full wire packet
 * (arts_msg_excl_roret_packet_s *); the returning reader is
 * packet->header.rank (informational — RO accounting is rank-agnostic).  It
 * acts on the descriptor the home token names, with no lookup: the returned
 * grant's unit in r keeps it installed, whether its word is marked or not. */
void arts_handler_db_excl_roret(void *item_v) {
  struct arts_msg_excl_roret_packet_s *p =
      (struct arts_msg_excl_roret_packet_s *)item_v;
  excl_roret_on(arts_db_from_token(p->home_token, p->db_guid));
}

/* CAS lock_owner_compute_next(RO_RET) — r--; on r→0 with RW waiting, flip
 * phase to RW and MIGRATE to the next RW waiter (RO→RW flip).  Dispatch the
 * action.  On the marked word the CAS takes the counting step alone (no
 * action), and the step whose CAS takes the marked word to zero counts
 * retires the home, its last access.  The decision is the committed word's:
 * a return whose CAS lands before the mark takes the live row, and the mark
 * keeps the r it left. */
static void excl_roret_on(struct arts_db_s *db) {
  uint32_t action;
  uint64_t cur, next;
  arts_sched_fuzz_point();
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    /* r counts the read requests taken in whose RO_RETURN has not come back,
     * and a RO_RETURN follows its request's answer, so it never finds r at
     * zero. */
    assert(LOCK_R(cur) != 0u);
    next =
        lock_owner_compute_next(cur, EXCL_OP_RO_RET, /*new_owner=*/0u, &action);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  if (LOCK_PHASE(cur) == EXCL_PHASE_MARKED) {
    if (lock_owner_zero_counts(cur, next)) {
      lock_retire_at_zero(db);
    }
    return;
  }
  lock_owner_home_forward(db, action, next);
}

/* ===== the destroy's notice, GONE, and a cancelled grant's step ==========
 * A read request may still be out when its block's destroy reaches this
 * rank: covered by this rank's write permission, whose readers released
 * before the destroy, it may be held at the home, on its way to the owner, or
 * still to be answered by this rank as the owner.  The notice then defers its
 * answer to the request's closer, and a request that reaches the marked word
 * or no block is answered GONE. */

bool arts_excl_notice_step(struct arts_db_s *db, uint64_t home_token,
                           uint32_t *cancelled) {
  struct arts_db_cache_s *cache = &db->cache;
  db->notice_home_token = home_token;
  arts_sched_fuzz_point(); /* widen the retire<->decision window */
  /* With the read axis idle the step decides on its acquire load and writes
   * nothing.  That load cannot read the axis idle while a request is out:
   * the only step from idle to a request out is a reader's opening CAS
   * (arts_handler_db_acquire), which a notice inside the destroy contract is
   * ordered after, and no closer opens a request.  Nor can it read it idle
   * while this rank holds a read grant: a grant goes back to idle only by a
   * CAS, which the loop below re-reads. */
  uint32_t act;
  uint64_t cur =
      atomic_load_explicit(&cache->cache_state, memory_order_acquire);
  uint64_t next;
  for (;;) {
    next = cache_owner_compute_next(cur, CACHE_OP_NOTICE, &act);
    if (act == CACHE_ACT_LATE) {
      if (CACHE_OWED(cur) != 0u) {
        ARTS_ERROR("lock: guid %lu was told of its destroy twice (word=%llx)",
                   (unsigned long)cache->db_guid, (unsigned long long)cur);
      }
      ARTS_ERROR("lock: guid %lu holds a read grant that owes the home no "
                 "return (word=%llx)",
                 (unsigned long)cache->db_guid, (unsigned long long)cur);
    }
    if (next == cur) {
      break;
    }
    arts_sched_fuzz_point(); /* widen the decision<->CAS window */
    if (atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur, next,
                                              memory_order_acq_rel,
                                              memory_order_acquire)) {
      break;
    }
  }
  *cancelled = (act == CACHE_ACT_CANCELLED) ? 1u : 0u;
  if (act != CACHE_ACT_DEFER) {
    return false;
  }
  LOCK_NOTICE_OWED_COUNT(1);
  INCREMENT_NUM_DB_NOTICE_DEFERRED_BY(1);
  return true;
}

void arts_excl_notice_serves(struct arts_db_s *db) {
  struct arts_db_cache_s *cache = &db->cache;
  arts_lf_link_t *node = arts_lf_stack_drain(&cache->ro_serve);
  while (node != NULL) {
    arts_lf_link_t *nx =
        atomic_load_explicit(&node->next, memory_order_relaxed);
    struct arts_lock_ro_serve_node_s *rn =
        ARTS_CONTAINER_OF(node, struct arts_lock_ro_serve_node_s, link);
    arts_send_db_gone(rn->rank, cache->db_guid, rn->token, 0u);
    arts_send_db_excl_roret(db, rn->home_token);
    arts_free(rn);
    node = nx;
  }
}

/* GONE, an answer: this rank's read request met the marked word at its home,
 * found no block there, or its forward found no block at a retired owner.
 * It reads no tag: one CAS closes the request and decides from its
 * pre-image.  Readers parked on the request (at an owner the count is
 * holders) end the run naming the block, and an answer the destroy owes goes,
 * with the token the notice stored before its CAS, which this CAS reads from.
 * No landing is ended: the request's is this rank's stable buffer.  Runs
 * under the read request's count, which it drops at its end. */
void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p) {
  struct arts_db_s *db = arts_db_from_token(p->token, p->db_guid);
  struct arts_db_cache_s *cache = &db->cache;
  uint32_t act;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&cache->cache_state, memory_order_acquire);
    next = cache_owner_compute_next(cur, CACHE_OP_GONE, &act);
    if (act == CACHE_ACT_LATE) {
      ARTS_ERROR("lock: guid %lu got GONE with no read request out "
                 "(word=%llx)",
                 (unsigned long)p->db_guid, (unsigned long long)cur);
    }
    arts_sched_fuzz_point(); /* widen the decision<->CAS window */
  } while (!atomic_compare_exchange_weak_explicit(&cache->cache_state, &cur,
                                                  next, memory_order_acq_rel,
                                                  memory_order_acquire));
  if (cache_owner_parked_ro(cur) != 0u) {
    arts_db_gone_parked(p->db_guid);
  }
  if (act == CACHE_ACT_RETIRED) {
    LOCK_NOTICE_OWED_COUNT(-1);
    arts_send_db_notice_owed(db, db->notice_home_token);
  }
  arts_db_axis_drop(db, 1u);
}

void arts_excl_answer_cancelled(struct arts_db_s *db) {
  uint32_t action;
  uint64_t cur, next;
  do {
    cur = atomic_load_explicit(&db->lock_state, memory_order_acquire);
    /* The cancelled grant is counted in r until this step. */
    assert(LOCK_R(cur) != 0u);
    if (LOCK_PHASE(cur) != EXCL_PHASE_MARKED) {
      ARTS_ERROR("lock: guid %lu: a destroy answer reports a cancelled read "
                 "grant to a home whose word is not marked (word=%llx)",
                 (unsigned long)db->cache.db_guid, (unsigned long long)cur);
    }
    next = lock_owner_compute_next(cur, EXCL_OP_RO_CANCEL, /*new_owner=*/0u,
                                   &action);
  } while (!atomic_compare_exchange_weak_explicit(
      &db->lock_state, &cur, next, memory_order_acq_rel, memory_order_acquire));
  if (lock_owner_zero_counts(cur, next)) {
    lock_retire_at_zero(db);
  }
}
