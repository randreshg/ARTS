/* SPDX-License-Identifier: Apache-2.0
 *
 * Pure thread placement and node nearness (no hwloc, no runtime state) — see
 * placement.h for the contracts.  topology.c collects the machine's PUs and
 * its nodes' containment and calls these; tests drive them with synthetic
 * topologies.
 */
#include "arts/system/placement.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "arts/utils/malloc.h"

struct pu_sort_s {
  struct arts_pu_desc_s d;
  unsigned int rank_in_core; /* 0 = first PU of its physical core */
};

/* Physical-core identity: (pkg, core).  core os_index alone is ambiguous —
 * many machines number cores per package, so both sockets carry core 0. */
static int cmp_by_core(const void *a, const void *b) {
  const struct pu_sort_s *pa = (const struct pu_sort_s *)a;
  const struct pu_sort_s *pb = (const struct pu_sort_s *)b;
  if (pa->d.pkg_os_index != pb->d.pkg_os_index) {
    return (pa->d.pkg_os_index < pb->d.pkg_os_index) ? -1 : 1;
  }
  if (pa->d.core_os_index != pb->d.core_os_index) {
    return (pa->d.core_os_index < pb->d.core_os_index) ? -1 : 1;
  }
  if (pa->d.pu_os_index != pb->d.pu_os_index) {
    return (pa->d.pu_os_index < pb->d.pu_os_index) ? -1 : 1;
  }
  return 0;
}

/* Base order: SMT round 0 (one PU per core) before the sibling rounds;
 * NUMA-compact within a round; os_index ascending within a NUMA node. */
static int cmp_base(const void *a, const void *b) {
  const struct pu_sort_s *pa = (const struct pu_sort_s *)a;
  const struct pu_sort_s *pb = (const struct pu_sort_s *)b;
  if (pa->rank_in_core != pb->rank_in_core) {
    return (pa->rank_in_core < pb->rank_in_core) ? -1 : 1;
  }
  if (pa->d.numa_id != pb->d.numa_id) {
    return (pa->d.numa_id < pb->d.numa_id) ? -1 : 1;
  }
  if (pa->d.pu_os_index != pb->d.pu_os_index) {
    return (pa->d.pu_os_index < pb->d.pu_os_index) ? -1 : 1;
  }
  return 0;
}

bool arts_placement_compute(const struct arts_pu_desc_s *pus,
                            unsigned int total, unsigned int offset,
                            unsigned int workers, unsigned int progress,
                            struct arts_placement_s *out) {
  unsigned int nthreads = workers + progress;
  if (nthreads == 0 || offset + nthreads > total) {
    return false;
  }

  struct pu_sort_s *all = arts_malloc(total * sizeof(*all));
  for (unsigned int i = 0; i < total; i++) {
    all[i].d = pus[i];
    all[i].rank_in_core = 0;
  }

  /* SMT rank per physical core. */
  qsort(all, total, sizeof(*all), cmp_by_core);
  unsigned int r = 0;
  for (unsigned int i = 0; i < total; i++) {
    if (i > 0 && (all[i].d.pkg_os_index != all[i - 1].d.pkg_os_index ||
                  all[i].d.core_os_index != all[i - 1].d.core_os_index)) {
      r = 0;
    }
    all[i].rank_in_core = r++;
  }

  qsort(all, total, sizeof(*all), cmp_base);
  const struct pu_sort_s *slice = all + offset;

  /* Workers pack the compact front; progress threads take the tail, which
   * clusters them together on the slice's last locality domain instead of
   * scattering them among the workers. */
  for (unsigned int t = 0; t < nthreads; t++) {
    out[t].pu_os_index = slice[t].d.pu_os_index;
    out[t].core_os_index = slice[t].d.core_os_index;
    out[t].pkg_os_index = slice[t].d.pkg_os_index;
    out[t].numa_id = slice[t].d.numa_id;
    out[t].role = (t < workers) ? ARTS_ROLE_WORKER : ARTS_ROLE_PROGRESS;
    out[t].group_pos = (t < workers) ? t : t - workers;
  }

  arts_free(all);
  return true;
}

static int cmp_u32(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a;
  uint32_t y = *(const uint32_t *)b;
  return (x > y) - (x < y);
}

/* A key is the latency's rank among the table's values above the containment
 * levels, so the table decides and the levels order only equal latencies.  The
 * levels are a uint8_t and fill the low bits exactly; a rank is below the
 * table's cell count, so every key is far below UINT32_MAX, which stays for a
 * node the machine does not have. */
#define NEARNESS_APART_BITS 8u
_Static_assert((UINT32_MAX >> NEARNESS_APART_BITS) >
                   ARTS_MAX_NUMA_NODES * ARTS_MAX_NUMA_NODES,
               "a latency rank does not fit above the containment levels");

void arts_numa_nearness(unsigned int node_count, uint64_t present,
                        const uint8_t *apart, const uint32_t *latency,
                        uint32_t *out) {
  if (node_count == 0 || node_count > ARTS_MAX_NUMA_NODES || out == NULL) {
    return;
  }
  size_t cells = (size_t)node_count * node_count;
  /* A rank keeps every comparison the table makes. */
  uint32_t sorted[ARTS_MAX_NUMA_NODES * ARTS_MAX_NUMA_NODES];
  size_t distinct = 0;
  if (latency != NULL) {
    for (size_t i = 0; i < cells; i++) {
      sorted[i] = latency[i];
    }
    qsort(sorted, cells, sizeof(sorted[0]), cmp_u32);
    for (size_t i = 0; i < cells; i++) {
      if (distinct == 0 || sorted[i] != sorted[distinct - 1]) {
        sorted[distinct++] = sorted[i];
      }
    }
  }
  for (unsigned int from = 0; from < node_count; from++) {
    for (unsigned int to = 0; to < node_count; to++) {
      size_t c = (size_t)from * node_count + to;
      if (from != to && ((present >> to) & 1u) == 0) {
        out[c] = UINT32_MAX;
        continue;
      }
      uint32_t levels = (apart != NULL) ? apart[c] : (from == to ? 0u : 1u);
      uint32_t rank = 0;
      if (latency != NULL) {
        uint32_t v = latency[c];
        size_t lo = 0, hi = distinct;
        while (lo + 1 < hi) {
          size_t mid = lo + (hi - lo) / 2;
          if (sorted[mid] <= v) {
            lo = mid;
          } else {
            hi = mid;
          }
        }
        rank = (uint32_t)lo;
      }
      out[c] = (rank << NEARNESS_APART_BITS) | levels;
    }
  }
}
