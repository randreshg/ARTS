/* SPDX-License-Identifier: Apache-2.0
 *
 * guid_from_index_overflow — pins which kinds arts_guid_from_index and
 * arts_guid_index_from take, and the overflow behavior of the flat kinds.
 *
 * A range is a range of EDTs or events: a data-block kind names none, so
 * arts_guid_from_index and arts_guid_index_from refuse it, and this test
 * forks each call and asserts the refusal (status 1, never a GUID).
 *
 * The flat kinds keep the flat 50-bit key above the tag, and a range homed
 * on one rank gives member i as the start word plus i << 2 with NO bound
 * check: a key at 2^50 - 1 plus a carrying idx wraps the key field to 0,
 * keeps the tag and raises the rank field.  That behavior stays pinned here
 * so any future guard on those kinds is a deliberate, reviewed change.  The
 * oracle builds every word from its own field positions, [F | key | tag]
 * with F the home rank plus one in bits 63-52, the key in bits 51-2 and the
 * tag in bits 1-0 (01 an event, 11 an EDT).
 *
 * No runtime: guid.c is #include'd with libc-backed shims.
 */

#include "arts/system/shutdown.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/wait.h>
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

#define FAIL(...)                                                              \
  do {                                                                         \
    (void)fprintf(stderr, "FAIL guid_from_index_overflow: " __VA_ARGS__);      \
    return 1;                                                                  \
  } while (0)

/* Whether the call ends the process with the abort stub's status 1, run in
 * a child so the stub's _exit does not end the test; 1 refused, 0 returned. */
static int refused(int index_from, arts_guid_t range_guid, arts_guid_t other) {
  (void)fflush(stdout);
  (void)fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    int null_fd = open("/dev/null", O_WRONLY);
    if (null_fd >= 0) {
      (void)dup2(null_fd, STDOUT_FILENO);
      (void)dup2(null_fd, STDERR_FILENO);
    }
    if (index_from) {
      (void)arts_guid_index_from(range_guid, other);
    } else {
      (void)arts_guid_from_index(range_guid, 1);
    }
    _exit(0); /* reaching here means the refusal did NOT fire */
  }
  int st = 0;
  if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st)) {
    return -1;
  }
  return WEXITSTATUS(st) == 1 ? 1 : (WEXITSTATUS(st) == 0 ? 0 : -1);
}

static uint64_t word(unsigned int rank, uint64_t key, unsigned int tag) {
  return ((uint64_t)(rank + 1u) << 52) | (key << 2) | (uint64_t)tag;
}

static uint64_t key_of(uint64_t w) {
  return (w >> 2) & (((uint64_t)1 << 50) - 1u);
}

int main(void) {
  /* ---- Sanity: a small idx on an EDT range stays in the key, with the
   * tag. ---- */
  arts_guid_t base = (arts_guid_t)word(2, 1000, 3);
  arts_guid_t g5 = arts_guid_from_index(base, 5);
  if ((uint64_t)g5 != word(2, 1005, 3)) {
    FAIL("small idx word %lx, not %lx\n", (unsigned long)g5,
         (unsigned long)word(2, 1005, 3));
  }
  if (arts_guid_get_rank(g5) != 2 || arts_guid_get_kind(g5) != ARTS_GUID_EDT) {
    FAIL("small idx changed rank or kind\n");
  }
  if (arts_guid_index_from(base, g5) != 5) {
    FAIL("small idx round-trip broke\n");
  }
  arts_guid_t ev = (arts_guid_t)word(2, 1000, 1);
  if ((uint64_t)arts_guid_from_index(ev, 5) != word(2, 1005, 1)) {
    FAIL("an event range's member 5 is not the start word plus 5 << 2\n");
  }

  /* ---- A data-block kind names no range: both entries refuse it, for a
   * rank-homed and a distributed one. ---- */
  const unsigned int homes[] = {2u, 4094u};
  for (size_t i = 0; i < sizeof(homes) / sizeof(homes[0]); i++) {
    arts_guid_t db_range =
        (arts_guid_t)(((uint64_t)(homes[i] + 1u) << 52) | ((uint64_t)1000 << 6));
    if (refused(0, db_range, NULL_GUID) != 1) {
      FAIL("arts_guid_from_index of a data-block range (home %u) was not "
           "refused\n",
           homes[i]);
    }
    if (refused(1, db_range, db_range) != 1) {
      FAIL("arts_guid_index_from of a data-block range (home %u) was not "
           "refused\n",
           homes[i]);
    }
  }

  /* ---- Flat kinds: the carry at 2^50 - 1 + 1 stays pinned, for both tags
   * and from the wider shapes of rank. ---- */
  const unsigned int tags[] = {1u, 3u};
  const unsigned int carry_homes[] = {0u, 2u, 2047u, 4092u};
  for (unsigned ti = 0; ti < 2; ti++) {
    for (unsigned hi = 0; hi < 4; hi++) {
      unsigned int home = carry_homes[hi];
      uint64_t top = ((uint64_t)1 << 50) - 1u;
      arts_guid_t edge = (arts_guid_t)word(home, top, tags[ti]);
      arts_guid_t carried = arts_guid_from_index(edge, 1);
      if ((uint64_t)carried != word(home + 1u, 0, tags[ti])) {
        FAIL("the carry at key 2^50 - 1 gave %lx, not key 0 of home %u with "
             "tag %u (%lx)\n",
             (unsigned long)carried, home + 1u, tags[ti],
             (unsigned long)word(home + 1u, 0, tags[ti]));
      }
      if (key_of((uint64_t)carried) != 0 ||
          arts_guid_get_rank(carried) != home + 1u ||
          ((uint64_t)carried & 3u) != tags[ti]) {
        FAIL("the carried word has key %lu, rank %u, tag %u\n",
             (unsigned long)key_of((uint64_t)carried),
             arts_guid_get_rank(carried), (unsigned)((uint64_t)carried & 3u));
      }
      /* idx is a 32-bit unsigned: it steps in units of the key in 64-bit
       * arithmetic, whatever its top bit. */
      arts_guid_t far = arts_guid_from_index((arts_guid_t)word(home, 0, tags[ti]),
                                             0x80000000u);
      if ((uint64_t)far != word(home, 0x80000000u, tags[ti])) {
        FAIL("idx 2^31 gave %lx\n", (unsigned long)far);
      }
    }
  }
  /* A range at rank field 2,048 (rank 2,047) has bit 63 set: it steps in
   * uint64_t, never signed. */
  {
    arts_guid_t start = (arts_guid_t)word(2047, 0, 3);
    arts_guid_t m = arts_guid_from_index(start, 0xFFFFFFFFu);
    if ((uint64_t)m != word(2047, 0xFFFFFFFFu, 3)) {
      FAIL("idx 2^32 - 1 on a range at rank field 2,048 gave %lx\n",
           (unsigned long)m);
    }
  }

  printf("PASS guid_from_index_overflow: a data-block range is refused by both "
         "entries; the flat-kind carry stays pinned (key 2^50-1 + 1 -> "
         "rank field + 1, key 0, tag kept)\n");
  return 0;
}
