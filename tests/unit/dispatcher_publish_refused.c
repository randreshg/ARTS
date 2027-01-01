/* SPDX-License-Identifier: Apache-2.0
 *
 * Under the OWNER read source of VAL and INV a release publishes nothing:
 * VAL's ownership moves owner to owner with its bytes, and INV's owner runs
 * its invalidation round itself.  So no rank of such a build sends PUBLISH,
 * PUBLISH_ACK or PUBLISH_CTS, and one that reaches a rank's dispatcher means
 * the two ends disagree about the wire: the dispatcher neither runs a handler
 * for it nor lets the run go on, but reports the message and its sender and
 * ends the run with status 1.
 *
 * Each of the three is driven through the dispatcher's one entry point as a
 * whole packet from another rank, its fields set as a sender of a publishing
 * cell would set them, in a child of its own (the refusal cannot return): the
 * child must end through the runtime's exit, a fatal error of status 1, after
 * the dispatcher's report naming the message and the sender, with no lookup
 * or resolve of the block the packet names and no handler run.  A dispatcher
 * that returns from the message, that runs anything for it, or that ends the
 * run with another report fails.
 *
 * PURE test: the dispatcher compiled in; the route table's lookup, the
 * block's resolve and every handler stubbed.  No arts_rt, no ports, no
 * threads.
 */
#include "transport/dispatcher.c"

#include "move_stubs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(ARTS_VALIDITY_EXCL) || defined(ARTS_VALIDITY_FLUSH) ||             \
    !defined(ARTS_READ_SOURCE_OWNER)
#error "the refusal under test is VAL's and INV's under the OWNER read source"
#endif

unsigned int arts_global_rank_id = 0u;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
#if ARTS_DB_CENSUS
ARTS_THREAD_LOCAL uint8_t arts_db_census_serve;
#endif

static const char *g_scenario = "setup";

static void fail(const char *what) {
  printf("FAIL dispatcher_publish_refused: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

/* The child's status when the run ended as a refusal ends it: a fatal error
 * of status 1 that the runtime raised itself. */
#define REFUSED 42
/* Set in the child that dispatches the message. */
static bool g_dispatching;

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  if (g_dispatching) {
    _exit(rc == 1 && origin == ARTS_EXIT_RUNTIME_ERROR ? REFUSED : 1);
  }
  printf("FAIL dispatcher_publish_refused: %s: the run ended (%d)\n",
         g_scenario, rc);
  fflush(stdout);
  _exit(1);
}

/* ---- everything the dispatcher can call: a refused message reaches none
 * ---- */

#define UNREACHED(sig)                                                         \
  sig {                                                                        \
    printf("FAIL dispatcher_publish_refused: %s: %s reached\n", g_scenario,    \
           __func__);                                                          \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  }
UNREACHED(arts_shared_ptr_t arts_route_table_lookup_db(arts_guid_t guid))
UNREACHED(void *arts_shared_get(arts_shared_ptr_t p))
UNREACHED(void arts_shared_release(arts_shared_ptr_t *p))
UNREACHED(arts_shared_ptr_t arts_db_resolve(arts_guid_t g, const char *what,
                                            ooo_kind_t k, const void *a,
                                            uint32_t s))
UNREACHED(void arts_send_db_gone(unsigned int requester_rank,
                                 arts_guid_t db_guid, uint64_t token,
                                 uint64_t cookie))
UNREACHED(void arts_handler_db_gone(const struct arts_msg_gone_packet_s *p))
UNREACHED(void arts_edt_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e, uint32_t s))
UNREACHED(void arts_event_create_enter(
    const struct arts_msg_object_blob_packet_s *p, const void *e))
UNREACHED(void arts_ooo_dispatch_or_defer_guid(arts_guid_t g, ooo_kind_t k,
                                               const void *a, uint32_t s))
UNREACHED(void arts_handler_time_sync_request(void *p))
UNREACHED(void arts_handler_time_sync_response(void *p))
UNREACHED(void arts_steal_receive(const struct arts_msg_header_s *p))
UNREACHED(
    void arts_handler_db_create(const struct arts_msg_db_create_packet_s *p))
UNREACHED(void arts_handler_db_create_return(
    const struct arts_msg_db_create_return_packet_s *p))
UNREACHED(void arts_handler_db_name_refill(
    const struct arts_msg_name_refill_packet_s *p))
UNREACHED(void arts_handler_db_name_batch(
    const struct arts_msg_name_batch_packet_s *p))
UNREACHED(unsigned int arts_guid_get_rank(arts_guid_t guid))
UNREACHED(bool arts_route_table_live(arts_shared_ptr_t h, arts_guid_t key))
UNREACHED(void arts_handler_db_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_cache_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_cache_destroy_ack(
    const struct arts_db_cache_destroy_args_s *a))
UNREACHED(void arts_handler_db_grant_request(void *i, void *a))
UNREACHED(void arts_handler_db_grant_response(void *p, size_t s))
UNREACHED(void arts_handler_db_grant_confirm(
    const struct arts_msg_grant_confirm_packet_s *p))
UNREACHED(void arts_handler_db_grant_invalidate(void *i, void *a))
#ifdef ARTS_DEBUG_INJECTION
UNREACHED(void *arts_malloc(size_t n))
UNREACHED(void arts_free(void *p))
#endif
UNREACHED(void arts_handler_db_order_back(
    const struct arts_msg_order_back_packet_s *p))
UNREACHED(
    void arts_handler_db_turn_over(const struct arts_msg_turn_over_packet_s *p))
UNREACHED(void arts_handler_db_grant_confirm_ack(
    struct arts_msg_grant_confirm_ack_packet_s *p))
#ifdef ARTS_VALIDITY_VAL
UNREACHED(void arts_handler_db_snapshot_request(void *i, void *a))
UNREACHED(void arts_handler_db_snapshot_redirect(void *i, void *a))
UNREACHED(void arts_handler_db_snapshot_response(
    struct arts_db_snapshot_response_args_s *a))
#else
UNREACHED(void arts_handler_db_inv_request(void *i, void *a))
UNREACHED(void arts_handler_db_inv_redirect(void *i, void *a))
UNREACHED(void arts_handler_db_inv_deliver(void *p, size_t s))
UNREACHED(void arts_handler_db_inv_invalidate(struct arts_db_s *db,
                                              unsigned int round_rank,
                                              uint64_t round_token))
UNREACHED(void arts_handler_db_inv_invalidate_ack(
    const struct arts_msg_inv_invalidate_ack_packet_s *p))
#endif

/* ---- scenarios ---- */

/* The sender: another rank, neither this one nor the home the name gives. */
#define SENDER 2u
#define GUID ((arts_guid_t)0x4507997673883584ull)
#define TOKEN ((uint64_t)0x7e57001100ull)

/* In a child, the dispatch of `packet`, whole: the run must end as a refusal
 * ends it, after exactly the report `line`.  The child's two streams are
 * read here; a verdict of this unit printed there is reported as its own. */
static void refused(const char *name, struct arts_msg_header_s *packet,
                    const char *line) {
  g_scenario = name;
  int fds[2];
  if (pipe(fds) != 0) {
    fail("no pipe for the child's report");
  }
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    (void)dup2(fds[1], STDOUT_FILENO);
    (void)dup2(fds[1], STDERR_FILENO);
    (void)close(fds[0]);
    g_dispatching = true;
    arts_transport_dispatch_packet(packet);
    /* The dispatcher returned: the message was taken in. */
    _exit(0);
  }
  (void)close(fds[1]);
  char out[2048];
  size_t n = 0;
  ssize_t r;
  while (n < sizeof(out) - 1u &&
         (r = read(fds[0], out + n, sizeof(out) - 1u - n)) > 0) {
    n += (size_t)r;
  }
  out[n] = '\0';
  (void)close(fds[0]);
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid) {
    fail("the child was not reaped");
  }
  const char *mine = strstr(out, "FAIL dispatcher_publish_refused: ");
  if (mine != NULL) {
    printf("     the child: %.*s\n", (int)strcspn(mine, "\n"), mine);
    fail("the dispatcher ran something for a message it must refuse");
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    fail("the dispatcher returned from a message this cell never sends");
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != REFUSED) {
    fail("the run did not end as a fatal error of status 1");
  }
  if (strstr(out, line) == NULL) {
    printf("     the child: %s", out);
    fail("the run ended without the dispatcher's report of the message and "
         "its sender");
  }
  printf("ok   %s\n", g_scenario);
}

/* A release's PUBLISH as a publishing cell sends it: control-only, naming the
 * block, its version and the releaser's answer token. */
static void publish_refused(void) {
  struct arts_msg_publish_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH);
  p.header.rank = SENDER;
  p.db_guid = GUID;
  p.version = 1u;
  p.token = TOKEN;
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "this build received publish message type %d from rank %u",
                 (int)MSG_DB_PUBLISH, SENDER);
  refused("a PUBLISH is refused, naming its type and its sender", &p.header,
          line);
}

/* The home's PUBLISH_ACK, an answer by the releaser's token. */
static void publish_ack_refused(void) {
  struct arts_msg_publish_ack_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_ACK);
  p.header.rank = SENDER;
  p.db_guid = GUID;
  p.token = TOKEN;
  p.version = 1u;
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "this build received publish message type %d from rank %u",
                 (int)MSG_DB_PUBLISH_ACK, SENDER);
  refused("a PUBLISH_ACK is refused, naming its type and its sender", &p.header,
          line);
}

/* The home's PUBLISH_CTS, its landing set as a home sets it. */
static void publish_cts_refused(void) {
  struct arts_msg_publish_cts_packet_s p;
  memset(&p, 0, sizeof(p));
  arts_fill_packet_header(&p.header, sizeof(p), MSG_DB_PUBLISH_CTS);
  p.header.rank = SENDER;
  p.db_guid = GUID;
  p.landing.addr = 0x1000u;
  p.landing.key = 1u;
  p.landing.txid = 1u;
  char line[160];
  (void)snprintf(line, sizeof(line),
                 "this build received PUBLISH_CTS from rank %u", SENDER);
  refused("a PUBLISH_CTS is refused, naming its sender", &p.header, line);
}

static const struct {
  const char *name;
  void (*run)(void);
} k_scenarios[] = {
    {"publish_refused", publish_refused},
    {"publish_ack_refused", publish_ack_refused},
    {"publish_cts_refused", publish_cts_refused},
};

/* Every scenario, or only those named. */
int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const size_t n = sizeof(k_scenarios) / sizeof(k_scenarios[0]);
  for (int a = 1; a < argc; a++) {
    size_t i = 0;
    while (i < n && strcmp(argv[a], k_scenarios[i].name) != 0) {
      i++;
    }
    if (i == n) {
      g_scenario = argv[a];
      fail("no such scenario");
    }
  }
  for (size_t i = 0; i < n; i++) {
    bool run = argc < 2;
    for (int a = 1; a < argc; a++) {
      run |= strcmp(argv[a], k_scenarios[i].name) == 0;
    }
    if (run) {
      k_scenarios[i].run();
    }
  }
  printf("PASS dispatcher_publish_refused\n");
  return 0;
}
