/* SPDX-License-Identifier: Apache-2.0
 *
 * Whitebox self-send exercise for the libfabric transport core
 * (transport/net.c).  Brings the fabric up standalone — NO ARTS runtime, no
 * sockets, no worker threads — fakes the minimal runtime globals the module
 * touches, av-inserts this process's own EP address at index 0, and drives the
 * send path straight at the internal core (arts_net_send_core, which skips the
 * production self-target guard) so the message rides the fabric and
 * loops back to our own receive buffers.  A stubbed dispatch symbol captures
 * the delivered bytes.
 *
 * Coverage:
 *   1. small (<= inject_size) header-only send -> fi_inject -> RX -> exact
 *      bytes
 *   2. one > inject_size send -> registered bounce + fi_send -> TX completion
 *      frees the bounce (net_tx_outstanding() returns to 0)
 *   3. 200 rapid sends -> all delivered
 *   4. the ack class (the transmit class with reserved retry-ring slots) is
 *      exactly the answers a worker sleeps for, an EDT's queue waits behind
 *      or a release's registered continuation runs on, over every message
 *      type: a release's acknowledgement or landing, a refill's batch of
 *      names and the home's answer for a moved EDT's block, and neither an
 *      answer nothing waits for nor one that a round counts
 *
 * Standalone: #includes net.c (its statics) and links the real regpool object
 * (registered memory for the bounce path) + libfabric; runtime externs are
 * libc-backed shims.  FI_PROVIDER=tcp is pinned by the test's environment.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "arts/memory/regpool.h"
#include "arts/runtime_state.h"
#include "arts/system/shutdown.h"
#include "arts/system/threads.h"
#include "arts/transport/dispatcher.h"
#include "arts/transport/protocol.h"

/* ---- runtime externs the module (and regpool) reference ------------------ */
unsigned int arts_global_rank_id = 0;
unsigned int arts_global_rank_count = 1; /* self-only fabric */
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
struct arts_runtime_shared_s arts_node_info;
_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)origin;
  exit(rc ? rc : 1);
}
void *arts_malloc(size_t size) { return malloc(size); }
void *arts_calloc(size_t n, size_t size) { return calloc(n, size); }
void *arts_calloc_aligned(size_t n, size_t size, size_t align) {
  void *p = NULL;
  if (posix_memalign(&p, align, n * size) != 0) {
    return NULL;
  }
  memset(p, 0, n * size);
  return p;
}
void arts_free(void *ptr) { free(ptr); }
#ifdef ARTS_DEBUG_INJECTION
void arts_sched_fuzz_point(void) {}
#endif

/* ---- dispatch capture (the stubbed RX sink) ------------------------------ */
static _Atomic(int) g_recv_count;
static _Atomic(unsigned) g_last_len;
static unsigned char g_last[8192];

#ifdef ARTS_DEBUG_INJECTION
bool arts_dispatch_run_let_go(void) { return false; }
#endif
void arts_transport_dispatch_packet(struct arts_msg_header_s *packet) {
  unsigned len = (unsigned)packet->size;
  if (len <= sizeof(g_last)) {
    memcpy(g_last, packet, len);
    atomic_store_explicit(&g_last_len, len, memory_order_release);
  }
  atomic_fetch_add_explicit(&g_recv_count, 1, memory_order_acq_rel);
}

/* Compile the module under test (its statics: g_net, the reap paths, ...). */
#include "../../libs/src/core/transport/net.c"

#include "counter_stubs.h"
#include "net_runtime_stubs.h"

/* ------------------------------------------------------------------------- */

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Spin progress until the cumulative delivered count reaches `want` or 5 s. */
static bool wait_for(int want) {
  uint64_t deadline = now_ns() + 5000000000ULL;
  while (atomic_load_explicit(&g_recv_count, memory_order_acquire) < want) {
    arts_net_progress();
    if (now_ns() > deadline) {
      return false;
    }
  }
  return true;
}

/* What the ack class must say of a type: whether it is an answer a worker
 * sleeps for, an EDT's queue waits behind or a release's registered
 * continuation runs on.  A create's credit answer is none: it gates nothing, so
 * a create never waits for it and no queue parks behind it.  A sharer's answer
 * to an invalidation (MSG_DB_INV_INVALIDATE_ACK) is judged none too, though a
 * queue can wait behind the round it counts toward: the class has the answers
 * that end a wait themselves, not those a round counts.  Every member of the
 * wire enum is judged here by name: a type added to the wire and not here does
 * not compile, whatever the class says of it. */
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
static bool is_waited_for(enum arts_msg_type type) {
  switch (type) {
  case MSG_DB_PUBLISH_ACK:
  case MSG_DB_PUBLISH_CTS:
  case MSG_DB_FLUSH_ACK:
  case MSG_DB_FLUSH_CTS:
  case MSG_DB_NAME_BATCH:
  case MSG_DB_MOVED_ANSWER:
    return true;
  case MSG_SHUTDOWN:
  case MSG_EDT_SATISFY_SLOT:
  case MSG_EVENT_SATISFY_SLOT:
  case MSG_EVENT_ADD_DEPENDENCE:
  case MSG_EDT_CREATE:
  case MSG_EVENT_CREATE:
  case MSG_TIME_SYNC_REQUEST:
  case MSG_TIME_SYNC_RESPONSE:
  case MSG_DB_GRANT_REQUEST:
  case MSG_DB_GRANT_RESPONSE:
  case MSG_DB_PUBLISH:
  case MSG_DB_GRANT_INVALIDATE:
  case MSG_DB_SNAPSHOT_REQUEST:
  case MSG_DB_SNAPSHOT_RESPONSE:
  case MSG_DB_CREATE:
  case MSG_DB_DESTROY:
  case MSG_DB_CACHE_DESTROY:
  case MSG_EVENT_DESTROY:
  case MSG_EDT_DESTROY:
  case MSG_DB_SNAPSHOT_REDIRECT:
  case MSG_DB_GRANT_CONFIRM:
  case MSG_DB_GRANT_CONFIRM_ACK:
  case MSG_DB_EXCL_REQUEST:
  case MSG_DB_EXCL_GRANT:
  case MSG_DB_EXCL_RELEASE:
  case MSG_DB_EXCL_FORWARD:
  case MSG_DB_EXCL_DELIVER:
  case MSG_DB_EXCL_CONFIRM:
  case MSG_DB_EXCL_RORET:
  case MSG_DB_INV_REQUEST:
  case MSG_DB_INV_DELIVER:
  case MSG_DB_INV_INVALIDATE:
  case MSG_DB_INV_INVALIDATE_ACK:
  case MSG_DB_INV_REDIRECT:
  case MSG_DB_CREATE_RETURN:
  case MSG_DB_EXCL_RECALL:
  case MSG_DB_GRANT_RETURN:
  case MSG_DB_FETCH_REQUEST:
  case MSG_DB_FETCH_RESPONSE:
  case MSG_DB_FLUSH_COMMIT:
  case MSG_DB_FLUSH_ANNOUNCE:
  case MSG_DB_CACHE_DESTROY_ACK:
  case MSG_EVENT_TRY_DEPENDENCE:
  case MSG_DB_GONE:
  case MSG_DB_NAME_REFILL:
  case MSG_EDT_STEAL_ASK:
  case MSG_EDT_STEAL_GIVE:
  case MSG_EDT_STEAL_NONE:
  case MSG_DB_ORDER_BACK:
  case MSG_DB_TURN_OVER:
  case MSG_EDT_STEAL_OFFER:
  case MSG_EDT_STEAL_TAKE:
  case MSG_DB_MOVED:
  case MSG_COUNT:
    return false;
  }
  return false;
}
#pragma GCC diagnostic pop

static int check_ack_class(void) {
  int bad = 0;
  unsigned int members = 0;
  for (unsigned int t = 0; t < (unsigned int)MSG_COUNT; t++) {
    const bool want = is_waited_for((enum arts_msg_type)t);
    members += want ? 1u : 0u;
    if (net_is_ack_class(t) != want) {
      fprintf(stderr,
              "FAIL net_selfsend: message type %u is %s the ack class\n", t,
              want ? "missing from" : "in");
      ++bad;
    }
  }
  if (!bad) {
    printf("PASS net_selfsend: the ack class is exactly the %u answers\n",
           members);
  }
  return bad;
}

int main(void) {
  setenv("FI_PROVIDER", "tcp", 1);

  /* One process: loopback, which no interface coming or going changes. */
  arts_net_init(NULL, NULL, NULL, true); /* auto -- FI_PROVIDER above still applies */
  /* Registered pool for the bounce/send path AND the recv landing buffers
   * (needs net_init's domain). */
  if (!arts_regpool_init(arts_net_domain(), arts_net_mr_endpoint(), (size_t)32 * 1024 * 1024, 0)) {
    fprintf(stderr, "FAIL net_selfsend: regpool init failed\n");
    return 1;
  }
  /* RX is armed from the pool, so it must follow regpool_init (mirrors the
   * runtime's node_init ordering). */
  arts_net_rx_arm();

  /* Capture the negotiated facts before teardown frees fi_info. */
  char cap_prov[64];
  snprintf(cap_prov, sizeof(cap_prov), "%s",
           g_net.info->fabric_attr->prov_name);
  size_t cap_inject = g_net.inject_size;
  uint32_t cap_mrmode = g_net.mr_mode;

  /* av-insert our own EP address at index 0 -> fi_addr_t 0 == self. */
  unsigned char addr[ARTS_NET_ADDR_MAX];
  unsigned alen = arts_net_own_address(addr, sizeof(addr));
  arts_net_av_insert_table(addr, alen, 1);

  int failures = check_ack_class();
  int expected = 0;

  /* --- (1) small header-only send: fi_inject path --------------------- */
  struct arts_msg_time_sync_req_packet_s pk;
  memset(&pk, 0, sizeof(pk));
  arts_fill_packet_header(&pk.header, sizeof(pk), MSG_TIME_SYNC_REQUEST);
  pk.worker_send_time = 0xdeadbeefcafef00dULL;

  if (sizeof(pk) > g_net.inject_size) {
    fprintf(stderr,
            "NOTE net_selfsend: tsreq (%zu B) exceeds inject_size (%zu) — "
            "message 1 uses the bounce path\n",
            sizeof(pk), g_net.inject_size);
  }
  arts_net_send_core(0,(char *)&pk, (unsigned)sizeof(pk), NULL, 0, 0, NULL);
  expected += 1;
  if (!wait_for(expected)) {
    fprintf(stderr, "FAIL net_selfsend: message 1 not delivered within 5 s\n");
    return 1;
  }
  if (atomic_load_explicit(&g_last_len, memory_order_acquire) != sizeof(pk) ||
      memcmp(g_last, &pk, sizeof(pk)) != 0) {
    fprintf(stderr, "FAIL net_selfsend: message 1 byte mismatch\n");
    ++failures;
  } else {
    printf("PASS net_selfsend: message 1 (inject) round-tripped %zu bytes\n",
           sizeof(pk));
  }

  /* --- (2) > inject_size send: bounce + fi_send + completion free ----- */
  const unsigned big_len = 4096;
  unsigned char *big = (unsigned char *)malloc(big_len);
  memset(big, 0, big_len);
  struct arts_msg_header_s *bh = (struct arts_msg_header_s *)big;
  arts_fill_packet_header(bh, big_len, MSG_TIME_SYNC_REQUEST);
  for (unsigned i = sizeof(*bh); i < big_len; i++) {
    big[i] = (unsigned char)(i * 31u + 7u);
  }
  arts_net_send_core(0,(char *)big, big_len, NULL, 0, 0, NULL);
  expected += 1;
  if (!wait_for(expected)) {
    fprintf(stderr, "FAIL net_selfsend: message 2 not delivered within 5 s\n");
    return 1;
  }
  if (atomic_load_explicit(&g_last_len, memory_order_acquire) != big_len ||
      memcmp(g_last, big, big_len) != 0) {
    fprintf(stderr, "FAIL net_selfsend: message 2 byte mismatch\n");
    ++failures;
  } else {
    printf("PASS net_selfsend: message 2 (bounce %u B) round-tripped\n",
           big_len);
  }
  free(big);

  /* Let any straggling TX completion reap; the bounce path must return
   * net_tx_outstanding() to zero once completions drain. */
  for (int i = 0; i < 1000; i++) {
    if (net_tx_outstanding() == 0) {
      break;
    }
    arts_net_progress();
  }
  uint64_t outstanding = net_tx_outstanding();
  if (outstanding != 0) {
    fprintf(stderr, "FAIL net_selfsend: %llu TX still outstanding after drain\n",
            (unsigned long long)outstanding);
    ++failures;
  }

  /* --- (3) 200 rapid sends: no loss; a refused post queues ----------- */
  const int burst = 200;
  for (int i = 0; i < burst; i++) {
    struct arts_msg_time_sync_req_packet_s q;
    memset(&q, 0, sizeof(q));
    arts_fill_packet_header(&q.header, sizeof(q), MSG_TIME_SYNC_REQUEST);
    q.worker_send_time = (uint64_t)i;
    arts_net_send_core(0,(char *)&q, (unsigned)sizeof(q), NULL, 0, 0, NULL);
    /* Interleave a little progress so completions/recv keep flowing. */
    if ((i & 15) == 0) {
      arts_net_progress();
    }
  }
  expected += burst;
  if (!wait_for(expected)) {
    fprintf(stderr,
            "FAIL net_selfsend: burst delivered %d of %d within 5 s\n",
            atomic_load_explicit(&g_recv_count, memory_order_acquire), expected);
    ++failures;
  } else {
    printf("PASS net_selfsend: burst of %d messages all delivered\n", burst);
  }

  /* Final drain so no TX is left outstanding before teardown. */
  for (int i = 0; i < 2000; i++) {
    if (net_tx_outstanding() == 0) {
      break;
    }
    arts_net_progress();
  }

  /* The teardown's three phases mirror the runtime: quiesce the fabric (close
   * ep/cq/av), reclaim (return the recv buffers) while the pool is still live,
   * then free the pool, then close the domain/fabric. */
  arts_net_quiesce();
  arts_net_reclaim();
  arts_regpool_cleanup();
  arts_net_teardown();

  if (failures) {
    fprintf(stderr, "FAIL net_selfsend: %d failure(s)\n", failures);
    return 1;
  }
  printf("PASS net_selfsend: provider=%s inject_size=%zu mr_mode=0x%x "
         "multi_recv=yes — all checks OK\n",
         cap_prov, cap_inject, cap_mrmode);
  return 0;
}
