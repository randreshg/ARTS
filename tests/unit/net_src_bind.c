/* SPDX-License-Identifier: Apache-2.0
 *
 * Whitebox check of arts_net_init's interface/domain steering hints
 * (transport/net.c) — standalone fabric, no ARTS runtime.
 *
 * Coverage:
 *   1. net_interface bind ("lo"): the endpoint's fi_getname address must be
 *      that interface's IPv4 address (127.0.0.1), proving the src_addr hint
 *      constrains the provider instead of leaving it on the default route.
 *   2. A bound endpoint still moves bytes: av-insert self + one send through
 *      the production send path must deliver.
 *   3. fabric_domain pin: re-initializing with the domain name the first
 *      bring-up negotiated must succeed (domain_attr->name plumbing).
 *   4. A net_interface that matches no interface is fatal (forked child must
 *      exit nonzero), never a silent fallback to the default route.
 *   5. A one-host run with neither an interface nor a domain binds loopback
 *      (127.0.0.1), the interface every rank of the run carries.
 *
 * Same shim pattern as net_selfsend.c: #includes net.c, fakes the runtime
 * globals, stubs dispatch as the RX sink.  tcp provider throughout — the only
 * IP provider guaranteed present in CI.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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

static _Atomic(int) g_recv_count;

#ifdef ARTS_DEBUG_INJECTION
bool arts_dispatch_run_let_go(void) { return false; }
#endif
void arts_transport_dispatch_packet(struct arts_msg_header_s *packet) {
  (void)packet;
  atomic_fetch_add_explicit(&g_recv_count, 1, memory_order_acq_rel);
}

/* Compile the module under test (its statics). */
#include "../../libs/src/core/transport/net.c"

#include "counter_stubs.h"
#include "net_runtime_stubs.h"

static uint64_t now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

int main(void) {
  int failures = 0;

  /* --- (0) which requests commit the verbs address-format decision: the
   * core named alone or under a utility layer, as a whole list entry. ---- */
  if (!net_provider_names_verbs("verbs") ||
      !net_provider_names_verbs("verbs;ofi_rxm") ||
      !net_provider_names_verbs("tcp,verbs;ofi_rxm") ||
      net_provider_names_verbs(NULL) || net_provider_names_verbs("") ||
      net_provider_names_verbs("tcp") || net_provider_names_verbs("verbsx") ||
      net_provider_names_verbs("^verbs") ||
      net_provider_names_verbs("ofi_rxm;verbs")) {
    fprintf(stderr, "FAIL net_src_bind: verbs provider naming misjudged\n");
    failures++;
  }

  /* --- (4) missing interface is fatal: probe in a forked child first, so a
   * regression to silent-fallback cannot take down the whole test. ------- */
  /* An exit in the child flushes what it inherited. */
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    freopen("/dev/null", "w", stderr); /* silence the expected ERROR line */
    arts_net_init("tcp", NULL, "no-such-interface-000", false);
    _exit(0); /* reaching here means the fatal contract was dropped */
  }
  int status = 0;
  waitpid(pid, &status, 0);
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    fprintf(stderr, "FAIL net_src_bind: bogus interface did not fail\n");
    failures++;
  }

  /* --- (1) bind to loopback and verify the endpoint's own address ------- */
  arts_net_init("tcp", NULL, "lo", false);

  unsigned char addr[ARTS_NET_ADDR_MAX];
  unsigned alen = arts_net_own_address(addr, sizeof(addr));
  if (alen < sizeof(struct sockaddr_in)) {
    fprintf(stderr, "FAIL net_src_bind: fi_getname len %u too short\n", alen);
    return 1;
  }
  struct sockaddr_in sin;
  memcpy(&sin, addr, sizeof(sin));
  char ip[64] = {0};
  inet_ntop(AF_INET, &sin.sin_addr, ip, sizeof(ip));
  if (sin.sin_family != AF_INET || strcmp(ip, "127.0.0.1") != 0) {
    fprintf(stderr,
            "FAIL net_src_bind: bound address %s (family %d), want 127.0.0.1\n",
            ip, (int)sin.sin_family);
    failures++;
  }

  /* Remember the negotiated domain name for check (3). */
  char domain_name[128];
  snprintf(domain_name, sizeof(domain_name), "%s",
           g_net.info->domain_attr->name);

  /* --- (2) the bound endpoint moves bytes ------------------------------- */
  if (!arts_regpool_init(arts_net_domain(), arts_net_mr_endpoint(), (size_t)32 * 1024 * 1024, 0)) {
    fprintf(stderr, "FAIL net_src_bind: regpool init failed\n");
    return 1;
  }
  arts_net_rx_arm();
  arts_net_av_insert_table(addr, alen, 1);

  struct arts_msg_header_s pk;
  arts_fill_packet_header(&pk, sizeof(pk), MSG_TIME_SYNC_REQUEST);
  arts_net_send_core(0, (char *)&pk, (unsigned)sizeof(pk), NULL, 0, 0, NULL);
  uint64_t deadline = now_ns() + 5000000000ULL;
  while (atomic_load_explicit(&g_recv_count, memory_order_acquire) < 1) {
    arts_net_progress();
    if (now_ns() > deadline) {
      fprintf(stderr, "FAIL net_src_bind: bound-EP send not delivered\n");
      failures++;
      break;
    }
  }

  /* --- (3) pin the negotiated domain name in a fresh child -------------- */
  pid = fork();
  if (pid == 0) {
    arts_net_init("tcp", domain_name, NULL, false);
    _exit(arts_net_domain() != NULL ? 0 : 1);
  }
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "FAIL net_src_bind: domain pin '%s' rejected\n",
            domain_name);
    failures++;
  }

  /* --- (5) a one-host run with no steering binds loopback ---------------- */
  pid = fork();
  if (pid == 0) {
    arts_net_init("tcp", NULL, NULL, true);
    unsigned char a5[ARTS_NET_ADDR_MAX];
    unsigned l5 = arts_net_own_address(a5, sizeof(a5));
    struct sockaddr_in s5;
    if (l5 < sizeof(s5)) {
      _exit(1);
    }
    memcpy(&s5, a5, sizeof(s5));
    _exit(s5.sin_family == AF_INET &&
                  s5.sin_addr.s_addr == htonl(INADDR_LOOPBACK)
              ? 0
              : 1);
  }
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "FAIL net_src_bind: a one-host run did not bind "
                    "loopback\n");
    failures++;
  }

  if (failures) {
    return 1;
  }
  printf("PASS net_src_bind: lo-bound EP (127.0.0.1) delivered, domain pin "
         "'%s' ok, bogus iface fatal, one-host bind on loopback\n",
         domain_name);
  return 0;
}
