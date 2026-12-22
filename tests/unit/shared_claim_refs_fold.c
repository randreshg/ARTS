/* SPDX-License-Identifier: Apache-2.0
 *
 * shared_claim_refs_fold — shared_claim_refs over shared.c compiled to move a
 * slot's claims into the count every four loads (see shared_claim_refs.c).
 */

#include <stdint.h>
#define SHARED_CLAIMS_FOLD ((uint64_t)4)
#include "utils/shared.c"

#define TEST_NAME "shared_claim_refs_fold"
#include "shared_claim_refs.c"
