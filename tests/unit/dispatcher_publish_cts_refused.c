/* SPDX-License-Identifier: Apache-2.0
 *
 * dispatcher_publish_cts_refused — a store-backed build refuses PUBLISH_CTS.
 *
 * Under the CXL store a release purges the block's bytes to the store and
 * sends a release that carries none, so no rank of such a build announces a
 * payload and none sends PUBLISH_CTS.  A PUBLISH_CTS reaching its dispatcher
 * means the two ends disagree about the wire: the dispatcher neither runs a
 * handler for it nor lets the run go on to end as a success, but reports the
 * sender and ends the process with status 1.  The test calls the dispatcher's
 * one entry point with a whole PUBLISH_CTS packet, its landing and token set
 * as a home would set them, and is registered with that status and the report
 * as its pass condition; a dispatcher that returns reaches the FAIL line
 * below and the run then ends with status 0, which the registered status
 * refuses.
 *
 * Single node: no wire and no peer; the call is local.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arts.h"

/* White-box: the dispatcher, the packet and arts_fill_packet_header. */
#include "arts/transport/dispatcher.h"
#include "arts/transport/protocol.h"

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;

  arts_printf("=== dispatcher_publish_cts_refused ===\n");

  struct arts_msg_publish_cts_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, (uint64_t)sizeof(p), MSG_DB_PUBLISH_CTS);
  p.landing.addr = 0x1000u;
  p.landing.key = 1u;
  p.landing.txid = 1u;
  p.token = (uint64_t)(uintptr_t)&p;

  /* The refusal ends the process; it never returns here. */
  arts_transport_dispatch_packet(&p.header);

  arts_printf("FAIL: dispatcher_publish_cts_refused: the dispatcher returned "
              "from a PUBLISH_CTS\n");
  arts_shutdown();
}

int main(int argc, char **argv) {
  /* Status 0 whenever the run returns: the expected exit is the dispatcher's
     own refusal with status 1, never a return from here. */
  (void)arts_rt(argc, argv);
  return 0;
}
