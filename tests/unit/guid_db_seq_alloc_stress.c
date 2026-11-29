/* SPDX-License-Identifier: Apache-2.0
 *
 * guid_db_seq_alloc_stress — uniqueness of the DB seq allocator under
 * concurrency: runtime threads, workers and progress threads alike, lease
 * chunks from the rank's one counter at the same time, and the failure modes
 * this pins are two threads leasing overlapping spans, a thread minting past
 * its chunk, and seq 0 being minted.
 *
 * Checks: every minted seq is non-zero and globally unique; the seqs of one
 * chunk belong to one thread and one thread's consecutive mints inside a
 * chunk are consecutive; and, claim by claim, concurrent claimants of the
 * counter receive distinct spans.
 *
 * No runtime: guid.c is #include'd with libc-backed shims; real atomics.
 */

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 4;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  _exit(rc ? rc : 70);
}
void *arts_malloc(size_t s) { return malloc(s); }
void *arts_calloc(size_t n, size_t s) { return calloc(n, s); }
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n * s)) {
    return NULL;
  }
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) { free(p); }

#include "../../libs/src/core/gas/guid.c"

struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;

#define MINTERS 6
#define MINTS_PER_THREAD 80000 /* several chunks per thread */

struct minter_out_s {
  unsigned int thread_id; /* the minter's runtime thread id */
  uint64_t *seqs;
  unsigned count;
};

static void *minter(void *arg) {
  struct minter_out_s *out = (struct minter_out_s *)arg;
  arts_thread_info.thread_id = out->thread_id;
  out->seqs = (uint64_t *)malloc(sizeof(uint64_t) * MINTS_PER_THREAD);
  out->count = 0;
  for (unsigned i = 0; i < MINTS_PER_THREAD; i++) {
    arts_guid_t g = arts_db_guid_mint((uint64_t)i);
    out->seqs[out->count++] = ARTS_GUID_DB_GET_SEQ(ARTS_GUID_GET_KEY(g));
  }
  return NULL;
}

#define CLAIMERS 6
#define CLAIMS_PER_THREAD 200000

struct claimer_out_s {
  uint64_t *bases;
};

static _Atomic(int) g_go;

static void *claimer(void *arg) {
  struct claimer_out_s *out = (struct claimer_out_s *)arg;
  while (atomic_load_explicit(&g_go, memory_order_acquire) == 0) {
  }
  for (unsigned i = 0; i < CLAIMS_PER_THREAD; i++) {
    out->bases[i] = db_seq_claim(1);
  }
  return NULL;
}

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL guid_db_seq_alloc_stress: " __VA_ARGS__);      \
    return 1;                                                                  \
  } while (0)

int main(void) {
  /* Node init as the runtime runs it, with one runtime thread per minter:
   * each minter's chunk cursor is then the registry's to free. */
  arts_global_rank_id = 2;
  arts_global_rank_count = 4;
  arts_node_info.total_thread_count = MINTERS;
  arts_guid_node_geometry_init();

  pthread_t mt[MINTERS];
  static struct minter_out_s mo[MINTERS];
  for (int i = 0; i < MINTERS; i++) {
    mo[i].thread_id = (unsigned int)i;
    pthread_create(&mt[i], NULL, minter, &mo[i]);
  }
  for (int i = 0; i < MINTERS; i++) {
    pthread_join(mt[i], NULL);
  }

  const uint64_t chunk = ARTS_GUID_DB_CHUNK;
  unsigned total = 0;
  for (int i = 0; i < MINTERS; i++) {
    total += mo[i].count;
    for (unsigned k = 0; k < mo[i].count; k++) {
      uint64_t q = mo[i].seqs[k];
      if (q == 0) {
        FAIL("seq 0 minted by thread %d\n", i);
      }
      if (k == 0) {
        continue;
      }
      uint64_t p = mo[i].seqs[k - 1];
      if ((q - 1) / chunk == (p - 1) / chunk) {
        if (q != p + 1) {
          FAIL("thread %d: seq %lu follows %lu inside one chunk\n", i,
               (unsigned long)q, (unsigned long)p);
        }
      } else if ((q - 1) % chunk != 0) {
        FAIL("thread %d: a new chunk starts at seq %lu, not at its base\n", i,
             (unsigned long)q);
      }
    }
  }

  uint64_t *all = (uint64_t *)malloc(sizeof(uint64_t) * total);
  unsigned n = 0;
  for (int i = 0; i < MINTERS; i++) {
    memcpy(all + n, mo[i].seqs, sizeof(uint64_t) * mo[i].count);
    n += mo[i].count;
  }
  qsort(all, total, sizeof(uint64_t), cmp_u64);
  for (unsigned i = 1; i < total; i++) {
    if (all[i] == all[i - 1]) {
      FAIL("duplicate minted seq %lu\n", (unsigned long)all[i]);
    }
  }
  free(all);

  for (int i = 0; i < MINTERS; i++) {
    free(mo[i].seqs);
  }

  /* Claim by claim: single-seq claims in a tight loop from a common start,
   * so any claim that observes the counter before another's update lands
   * returns that claimant's base. */
  static struct claimer_out_s co[CLAIMERS];
  pthread_t ct[CLAIMERS];
  for (int i = 0; i < CLAIMERS; i++) {
    co[i].bases = (uint64_t *)malloc(sizeof(uint64_t) * CLAIMS_PER_THREAD);
    pthread_create(&ct[i], NULL, claimer, &co[i]);
  }
  atomic_store_explicit(&g_go, 1, memory_order_release);
  for (int i = 0; i < CLAIMERS; i++) {
    pthread_join(ct[i], NULL);
  }
  unsigned ctotal = CLAIMERS * CLAIMS_PER_THREAD;
  uint64_t *call = (uint64_t *)malloc(sizeof(uint64_t) * ctotal);
  for (int i = 0; i < CLAIMERS; i++) {
    memcpy(call + (size_t)i * CLAIMS_PER_THREAD, co[i].bases,
           sizeof(uint64_t) * CLAIMS_PER_THREAD);
    free(co[i].bases);
  }
  qsort(call, ctotal, sizeof(uint64_t), cmp_u64);
  for (unsigned i = 1; i < ctotal; i++) {
    if (call[i] == call[i - 1]) {
      FAIL("two claims received base %lu\n", (unsigned long)call[i]);
    }
  }
  free(call);
  arts_guid_generator_cleanup();

  printf("PASS guid_db_seq_alloc_stress: %u mints x %u threads - every seq "
         "unique, none zero, every chunk one thread's\n",
         (unsigned)MINTS_PER_THREAD, (unsigned)MINTERS);
  return 0;
}
