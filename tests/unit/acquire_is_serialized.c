/* SPDX-License-Identifier: Apache-2.0
 *
 * arts_db_acquire_is_serialized, the per-protocol predicate that tells the
 * acquire-all engine which dep modes must be acquired in a global GUID order
 * (so the engine can avoid acquire-cycle deadlock).
 *
 * The function has a different ANSWER per coherence protocol; this single file
 * is compiled once per build config and asserts the answer for whichever
 * protocol macro is defined:
 *   - VAL (ownership grant, single inter-node writer): RW is
 *     serialized, RO is NOT (RO is a snapshot read, no ordering needed).
 *   - INV (write-invalidate): RW is serialized (a write grant waits on other
 *     holders' releases), RO is NOT (a reader waits only on the serve of its
 *     own request, never on another EDT's release).
 *   - EXCL (blocking RW *and* RO locks): BOTH RW and RO are serialized.
 *   - FLUSH (every remote acquire fetches the home's line into a private
 *     copy): NEITHER is serialized — an acquire waits only on its own home's
 *     reply, never on another EDT's release, so there is no acquire cycle to
 *     order away.
 *
 * The defining TU per protocol (val/{home,owner}.c, inv/{home,owner}.c,
 * excl/{purge,retain}.c, flush/flush.c) drags in the broader runtime, so
 * this test links the real symbol out of the per-config static libarts
 * rather than #including a heavyweight TU — it never starts the runtime, it
 * only calls the pure query function.
 *
 * DB_MODE_SCALAR and DB_MODE_NULL never acquire a DB and are never serialized.
 */

#include "arts.h" /* arts_db_access_mode_t, DB_MODE_* */

#include <stdbool.h>
#include <stdio.h>

/* Declared in coherence.h; defined per-protocol in the coherence TUs linked
 * from libarts.  Re-declared here to keep the test header-light. */
bool arts_db_acquire_is_serialized(arts_db_access_mode_t mode);

int main(void) {
  bool rw = arts_db_acquire_is_serialized(DB_MODE_RW);
  bool ro = arts_db_acquire_is_serialized(DB_MODE_RO);
  bool null_mode = arts_db_acquire_is_serialized(DB_MODE_NULL) ||
                   arts_db_acquire_is_serialized(DB_MODE_SCALAR);

  bool exp_rw, exp_ro;
  const char *proto;
#if defined(ARTS_VALIDITY_EXCL)
  proto = "EXCL";
  exp_rw = true;
  exp_ro = true; /* blocking locks: both serialized */
#elif defined(ARTS_VALIDITY_VAL)
  proto = "VAL";
  exp_rw = true;
  exp_ro = false; /* RW serialized, RO snapshot */
#elif defined(ARTS_VALIDITY_INV)
  proto = "INV";
  exp_rw = true;  /* a write grant waits on other holders' releases */
  exp_ro = false; /* readers are never blocked by writers */
#elif defined(ARTS_VALIDITY_FLUSH)
  proto = "FLUSH";
  exp_rw = false; /* no ownership round and no lock: an acquire waits only on */
  exp_ro = false; /* its own home's reply, so no order needs imposing */
#else
#error "no ARTS_VALIDITY_* defined"
#endif

  int rc = 0;
  if (rw != exp_rw) {
    (void)fprintf(stderr, "FAIL acquire_is_serialized[%s]: RW got %d want %d\n",
                  proto, rw, exp_rw);
    rc = 1;
  }
  if (ro != exp_ro) {
    (void)fprintf(stderr, "FAIL acquire_is_serialized[%s]: RO got %d want %d\n",
                  proto, ro, exp_ro);
    rc = 1;
  }
  if (null_mode) {
    (void)fprintf(
        stderr,
        "FAIL acquire_is_serialized[%s]: a value's or no mode serialized\n",
        proto);
    rc = 1;
  }
  if (rc != 0) {
    return 1;
  }
  printf("PASS acquire_is_serialized[%s]: RW=%d RO=%d (NULL=false)\n",
         proto, rw, ro);
  return 0;
}
