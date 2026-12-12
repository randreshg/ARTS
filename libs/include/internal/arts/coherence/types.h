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
#ifndef ARTS_COHERENCE_TYPES_H
#define ARTS_COHERENCE_TYPES_H
#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file coherence/types.h
 * @brief DB-coherence layout dispatcher — selects the per-protocol cache/db.
 *
 * Includes the protocol-agnostic layout (types_common.h), then the
 * protocol-specific cache/db (coherence/<proto>/types.h, chosen by
 * the ARTS_VALIDITY_* macro), then the of_cache / total_size / stub_size
 * helpers that need the complete cache + db_s types.  struct arts_db_s embeds
 * the per-rank cache (struct arts_db_cache_s) by value as its FIRST member, so
 * each protocol header defines the whole cache + db_s chain together.
 * arts/coherence/coherence.h keeps the protocol function declarations and
 * includes this header for the layouts.
 *
 * @note This is an internal header.  User code should include @c arts.h.
 */

#include "arts/coherence/types_common.h"

/* Protocol-specific cache/db layout.  VAL carries the ownership-cache shape,
 * with the HOME/OWNER read-source split made inside the header. */
#if defined(ARTS_VALIDITY_EXCL)
#include "arts/coherence/excl/types.h"
#elif defined(ARTS_VALIDITY_INV)
#include "arts/coherence/inv/types.h"
#elif defined(ARTS_VALIDITY_FLUSH)
#include "arts/coherence/flush/types.h"
#elif defined(ARTS_VALIDITY_VAL)
#include "arts/coherence/val/types.h"
#else
#error                                                                         \
    "no validity: define one of ARTS_VALIDITY_VAL, ARTS_VALIDITY_INV, ARTS_VALIDITY_EXCL, ARTS_VALIDITY_FLUSH"
#endif

/* ========================================================================= */
/* Helpers below need the complete cache + db_s types from the protocol header. */

/* Recover the wrapping struct arts_db_s from a coherence cache pointer.  cache
 * is the FIRST member of arts_db_s; container_of degenerates to the cache
 * address but is written as container_of for correctness-by-construction.
 * NULL-safe. */
static inline struct arts_db_s *arts_db_of_cache(struct arts_db_cache_s *c) {
  if (c == NULL) {
    return NULL;
  }
  return ARTS_CONTAINER_OF(c, struct arts_db_s, cache);
}

/* Bytes the descriptor allocation spans.  A coherent DB's payload is its
 * coherence buffer, allocated apart from the descriptor, so the descriptor is
 * the struct alone; every other subtype keeps its payload inline right after
 * the struct.  A DB always carries its own length in the cache (cache.db_size,
 * set for every db_type at create); there is no separate object header storing
 * it. */
static inline uint64_t arts_db_total_size(const struct arts_db_s *db) {
  return sizeof(struct arts_db_s) +
         ((db->db_type == ARTS_DB)
              ? 0
              : atomic_load_explicit(&db->cache.db_size, memory_order_relaxed));
}

/* Record the block's exact size in a cache that has not learned it.  Every
 * caller passes the size the block was created with (its create's length, or
 * a wire copy of a descriptor's), so two learns race only to store the same
 * value, and a reader sees 0 or that size; 0 itself is never stored. */
static inline void arts_db_cache_learn_size(struct arts_db_cache_s *c,
                                            uint64_t db_size) {
  if (db_size != 0 &&
      atomic_load_explicit(&c->db_size, memory_order_relaxed) == 0) {
    atomic_store_explicit(&c->db_size, db_size, memory_order_relaxed);
  }
}

/* Footprint of a non-home / OWNER / creator-remote DB stub: the cache prefix +
 * db_type + home_initialized + self_cb, stopping before the home-directory
 * queues/maps (which only the GUID home rank ever touches).  home_initialized
 * MUST be in bounds: the cache destructor reads it on EVERY free to decide
 * whether to tear down the home directory — on a stub it reads (zeroed) false
 * and skips the teardown.  Allocating this much keeps db_type +
 * home_initialized in bounds while shedding the bulky home directory (MPSC
 * queue + rank->u64 map + cached_ranks bitset).  The home rank allocates the
 * full sizeof(struct arts_db_s) instead.
 * The stub ends at the first home-directory field after home_initialized
 * (protocol-dependent: for VAL, rw_holder where the home revokes and
 * pending_rw where it names no holder; for INV, the read plane's first field,
 * the round under HOME and the held reads under OWNER). */
static inline uint64_t arts_db_cache_stub_size(void) {
#if defined(ARTS_VALIDITY_EXCL)
  return offsetof(struct arts_db_s, lock_state);
#elif defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  return offsetof(struct arts_db_s, bounced);
#elif defined(ARTS_VALIDITY_INV)
  return offsetof(struct arts_db_s, round);
#elif defined(ARTS_VALIDITY_FLUSH)
  return offsetof(struct arts_db_s, sharers);
#elif defined(ARTS_VALIDITY_VAL) && defined(ARTS_RETENTION_PURGE)
  return offsetof(struct arts_db_s, pending_rw);
#elif defined(ARTS_VALIDITY_VAL)
  return offsetof(struct arts_db_s, rw_holder);
#endif
}

/* ========================================================================= */
#ifdef __cplusplus
}
#endif

#endif /* ARTS_COHERENCE_TYPES_H */
