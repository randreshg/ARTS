/* The pool's mappings on the kernel this host runs.
 *
 * For an arena slab and for an oversize mapping: every page is resident once
 * the pool hands a block of it out.  Where the kernel gives huge pages on
 * request alone, it holds the pool's request for them (the flag `hg` of
 * /proc/self/smaps) over none of the mapping or over its first chunks, as far
 * as the nodes had free ones; where it is set otherwise, over none.  How far it
 * stands and what came of it are the host's memory's to say: they are printed
 * and not judged.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "regpool_counted.h"
#include "regpool_numa_sim.h"

#define MIB ((size_t)1 << 20)
#define SLAB_BYTES (32 * MIB)
#define BLOCK MIB
#define DIRECT (40 * MIB)

typedef struct {
  size_t seen;    /* bytes of the range the listed mappings cover */
  size_t asked;   /* and of those that carry the request */
  bool ordered;   /* and they are the range's first */
  size_t huge_kb; /* in huge pages, of every mapping that touches the range */
} smaps_t;

static smaps_t smaps_of(uintptr_t base, size_t len) {
  smaps_t r = {.ordered = true};
  FILE *f = fopen("/proc/self/smaps", "r");
  char line[1024];
  size_t covers = 0;
  while (f != NULL && fgets(line, sizeof line, f) != NULL) {
    unsigned long lo, hi, kb;
    if (sscanf(line, "%lx-%lx %*[rwxps-] ", &lo, &hi) == 2) {
      uintptr_t from = lo > base ? lo : base;
      uintptr_t to = hi < base + len ? hi : base + len;
      covers = from < to ? to - from : 0;
      r.seen += covers;
    } else if (covers != 0 && sscanf(line, "AnonHugePages: %lu", &kb) == 1) {
      r.huge_kb += kb;
    } else if (covers != 0 && strncmp(line, "VmFlags:", 8) == 0 &&
               strstr(line, " hg") != NULL) {
      r.asked += covers;
      r.ordered = r.ordered && r.asked == r.seen;
    }
  }
  if (f != NULL)
    fclose(f);
  return r;
}

/* `may`: the pool asks this kernel. */
static bool check(const char *what, size_t bytes, bool may) {
  void *p = arts_regpool_alloc_aligned(bytes, 64);
  const arts_regpool_mr_t *m = arts_regpool_lookup(p);
  if (p == NULL || m == NULL) {
    printf("FAIL regpool_huge_pages: %s: no block\n", what);
    return false;
  }
  uintptr_t base = (uintptr_t)m->base;
  bool mapped, any, all;
  regpool_sim_probe(base, m->len, &mapped, &any, &all);
  smaps_t s = smaps_of(base, m->len);
  printf("regpool_huge_pages: %s: %zu MiB, asked for under %zu, %zu MiB in "
         "huge pages\n",
         what, m->len / MIB, s.asked / MIB, s.huge_kb / 1024);
  bool ok = true;
  if (!mapped || !all) {
    printf("FAIL regpool_huge_pages: %s: a page is not resident\n", what);
    ok = false;
  }
  if (s.seen != m->len || s.asked % REGPOOL_POPULATE_CHUNK != 0 || !s.ordered ||
      (s.asked != 0 && !may)) {
    printf("FAIL regpool_huge_pages: %s: of %zu bytes the kernel lists %zu "
           "and holds the request over %zu%s, expected %s\n",
           what, m->len, s.seen, s.asked,
           s.ordered ? "" : ", not the first ones",
           may ? "whole chunks from the first on" : "none");
    ok = false;
  }
  arts_regpool_free(p);
  return ok;
}

int main(void) {
  if (!arts_regpool_init(NULL, NULL, SLAB_BYTES, 0)) {
    printf("FAIL regpool_huge_pages: pool init\n");
    return 1;
  }
  bool may = regpool_huge_on_request();
  bool ok = check("slab", BLOCK, may);
  ok = check("oversize", DIRECT, may) && ok;
  arts_regpool_cleanup();
  if (!ok)
    return 1;
  printf("PASS regpool_huge_pages\n");
  return 0;
}
