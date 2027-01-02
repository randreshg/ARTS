/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#ifndef ARTS_TRANSPORT_NET_H
#define ARTS_TRANSPORT_NET_H

/* libfabric (OFI) message transport core.
 *
 * The module is brought up only when the run is multinode
 * (arts_global_rank_count > 1); a single-node run stays entirely fabric-free
 * (no fi_getinfo, no domain, no registration).  Bring-up runs alongside — and
 * before — the registered slab pool so the pool's slabs can register against
 * the domain this module creates.
 *
 * Lifecycle (all on the main thread, before any worker or progress thread is
 * spawned):
 *   arts_net_init()              — fi_getinfo, fabric/domain/av/cq/ep (no RX yet)
 *   arts_regpool_init(domain,ep) — (caller) registers slabs against
 *                                  arts_net_domain(); arts_net_mr_endpoint()
 *                                  is non-NULL when the negotiated mr_mode
 *                                  demands endpoint-bound registrations
 *   arts_net_rx_arm()            — landing buffers from the pool, post multi-recv
 *   arts_net_exchange_addresses()— fi_getname blob and run swap over the
 *                                  TCP mesh + av_insert
 *   arts_net_selfcheck()         — providers with a configurable one-sided
 *                                  immediate path prove it live (no-op elsewhere)
 *   ... runtime runs ...
 *   arts_net_close_gate()        — (the shutdown point, any thread) a send
 *                                  that reads the gate closed is dropped
 *   arts_net_post_shutdown()     — (an end that begins on this rank) SHUTDOWN
 *                                  to the peers this rank contacted
 * The process exit closes the rest, unless the tree has the teardown:
 *   arts_net_quiesce()           — discard/reap in-flight TX;
 *                                  under endpoint-bound registration, close the
 *                                  slab MRs FIRST (they hold endpoint refs);
 *                                  close ep/cq/av, or keep all three when
 *                                  inbound writes cannot be shut out
 *   arts_net_reclaim()           — discard unpaired rendezvous expectations,
 *                                  return recv buffers to the pool
 *   arts_regpool_cleanup()       — (caller) closes slab MRs (those still open)
 *   arts_net_teardown()          — closes domain/fabric
 *
 * The RX landing buffers are drawn from the registered pool (hence arming them
 * AFTER regpool_init) rather than a module-private registration: one MR-key
 * namespace, and no duplicate requested_key on a provider that requires
 * FI_MR_LOCAL without FI_MR_PROV_KEY.  The teardown's phases straddle the
 * pool cleanup so no send desc or recv buffer references a slab MR after it
 * closes.
 */

#ifdef __cplusplus
extern "C" {
#endif

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Wire ABI (packet structs, arts_msg_type, arts_fill_packet_header): the
 * control-plane senders that include this header fill these packets. */
#include "arts/transport/protocol.h"

/* ==========================================================================
 * Public control-plane send API.
 *
 * These are the sole names the rest of the runtime calls.  A remote target
 * rides the fabric (arts_net_send_core); a self-addressed or out-of-range
 * target is warned-and-dropped (a same-rank message never goes through these:
 * its sender calls the handler body directly or through the OoO engine).  In
 * a single-node run every target is self/out-of-range, so these only
 * warn-and-drop and the fabric is never touched.
 * ========================================================================== */
void arts_transport_send_async(int rank, char *message, unsigned int length);

/* ARTS_REQUEST_DELAY_MS (an ARTS_DEBUG_INJECTION hook): a coherence read
 * request bound for another rank is handed here instead of to the transport;
 * it is copied, held and then sent by a progress thread.  Returns false (and
 * takes nothing) when the hook is off: the variable unset or empty, or a
 * delay of 0. */
#ifdef ARTS_DEBUG_INJECTION
bool arts_net_send_held_read(int rank, const char *message,
                             unsigned int length);
/* The hook counts the EDTs this rank makes runnable (called before the
 * scheduling push) and the bodies that return (called right after the body,
 * before its releases); both do nothing while the hook is off. */
void arts_net_held_edt_runnable(void);
void arts_net_held_edt_returned(void);
#else
#define arts_net_send_held_read(rank, message, length) false
#define arts_net_held_edt_runnable() ((void)0)
#define arts_net_held_edt_returned() ((void)0)
#endif

/* The sender-side holds (ARTS_DEBUG_INJECTION hooks), one per message type,
 * each turned on by its variable set to 1 (any other non-empty value is
 * refused): every message of the type this rank sends is copied and held,
 * after the send gate's check and before the send is counted, instead of
 * sent, until the rank's hold of the type is opened.
 *   ARTS_CACHE_DESTROY_ACK_HOLD — each CACHE_DESTROY_ACK; a reader of n is
 *       ordered after n holds, each made by a notice's handler after that
 *       handler retired the rank's copy, if it had one.
 *   ARTS_DB_CREATE_HOLD — each MSG_DB_CREATE: the create returns at once,
 *       and the home's arrival runs when the copy leaves.
 *   ARTS_DB_CREATE_RETURN_HOLD — each credit answer of a create, sent after
 *       the arrival's install and drain: a reader of n is ordered after n
 *       arrivals' installs and drains.
 *   ARTS_DB_NAME_BATCH_HOLD — each refill answer, sent after its names were
 *       counted against the asking rank.
 *   ARTS_EDT_STEAL_ASK_HOLD — each ask for ready EDTs.
 *   ARTS_EDT_STEAL_GIFT_HOLD — each gift (GIVE, whole; not its blocks' bytes,
 *       nor the OFFER and TAKE before it): its EDTs have left this rank and
 *       are on no other until the copy leaves.
 * Each hold's two test entries read 0 and do nothing while it is off: the
 * count (`..._held`, monotone, an acquire load ordered after the pushes it
 * counts) and the open (`..._hold_open`), which is one-way: the held
 * messages leave in the order they were held, each through the send gate,
 * every later message of the type leaves at once, and a second open does
 * nothing.  Never called by the thread that owns the rank's end. */
#ifdef ARTS_DEBUG_INJECTION
uint64_t arts_net_destroy_acks_held(void);
void arts_net_destroy_ack_hold_open(void);
uint64_t arts_net_db_creates_held(void);
void arts_net_db_create_hold_open(void);
uint64_t arts_net_db_create_returns_held(void);
void arts_net_db_create_return_hold_open(void);
uint64_t arts_net_db_name_batches_held(void);
void arts_net_db_name_batch_hold_open(void);
uint64_t arts_net_edt_steal_asks_held(void);
void arts_net_edt_steal_ask_hold_open(void);
uint64_t arts_net_edt_steal_gifts_held(void);
void arts_net_edt_steal_gift_hold_open(void);
#endif
void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_method)(void *));

/* Control-plane sizing.  Two multi-recv landing buffers of RECV_BUF_SIZE each
 * catch all two-sided traffic; the provider keeps landing messages into a
 * buffer while its free tail is >= MIN_MULTI_RECV, so the largest fi_send
 * (MSG_MAX) must not exceed that headroom — the three-way invariant
 *     ARTS_NET_MSG_MAX <= ARTS_NET_MIN_MULTI_RECV <= ARTS_NET_RECV_BUF_SIZE
 * guarantees every accepted message lands whole.  This ceiling bounds ONLY
 * control traffic: bulk DB payloads travel one-sided (arts_net_put_payload)
 * at EVERY size, never through this control path, so MSG_MAX never applies
 * to payload. */
#define ARTS_NET_RECV_BUF_SIZE ((size_t)4 * 1024 * 1024)
#define ARTS_NET_MIN_MULTI_RECV (ARTS_NET_RECV_BUF_SIZE / 2)
#define ARTS_NET_MSG_MAX ARTS_NET_MIN_MULTI_RECV

/* Close the send gate, from any thread, at this rank's shutdown point: a send,
 * one-sided write or ring-full spin pass of any thread that reads it closed
 * drops what it would send and runs that send's completion-gated free.
 * Entries a ring holds already may still be posted.  Multinode only. */
void arts_net_close_gate(void);

/* Post SHUTDOWN, the bare header, by one fi_inject to each peer other than
 * this rank that this rank contacted (the provider accepted a post to it) and
 * whose mesh connection does not read as gone; a refused inject skips that
 * peer.  Nothing completes or waits: a peer it misses learns of the end when
 * a connection closes.  Returns the number posted; the caller counts them.
 * It bypasses the send gate, so it may follow arts_net_close_gate; it runs
 * only once the mesh is armed (arts_socket_armed). */
unsigned int arts_net_post_shutdown(void);

/* The thread that owns this rank's end has posted SHUTDOWN, or passed the post
 * as a rank that learned of the end: in a Debug build any send it attempts
 * from here on stops the run.  Nothing in a Release build. */
void arts_net_owner_posted(void);

/* ==========================================================================
 * Rendezvous one-sided data plane.
 *
 * Bulk payloads move by fi_writedata PUT into a pre-registered landing buffer
 * the RECEIVER advertised: the landing side resolves a regpool pointer to a
 * wire advertisement {raddr, rkey} (arts_net_rdzv_local) and allocates a txid
 * (arts_net_rdzv_txid_next); the sending side PUTs with imm == txid
 * (arts_net_put_payload).  A transfer completes at the receiver when BOTH the
 * metadata packet (a normal control fi_send) and the write completion (the
 * txid immediate) have arrived — in either order (no inter-message ordering is
 * assumed): whichever lands first parks in the txid pairing table and the
 * second fires the continuation registered by arts_net_rdzv_expect.  The one
 * transport guarantee relied on is write-with-immediate atomicity: the
 * target-side immediate is delivered only after the write's bytes are fully
 * placed, so "imm seen => landing buffer valid".
 *
 * txid 0 is reserved as the wire sentinel for "no landing advertised / no
 * payload moved" (txid_next never returns it).
 * ========================================================================== */

/* Allocate a rendezvous txid in [1, 2^32-1] from this rank's draw counter.
 * Unique only among this rank's own draws, which is all pairing needs: the
 * rank that advertises a landing draws its txid and is the one that receives
 * the immediate. */
uint64_t arts_net_rdzv_txid_next(void);

/* The raw value of this rank's draw counter, which every
 * arts_net_rdzv_txid_next call advances by one.  It is not a txid; compare two
 * readings to tell whether draws happened in between. */
uint64_t arts_net_rdzv_txid_peek(void);

/* Resolve a registered-pool pointer to its wire landing advertisement.  False
 * when `p` lies in no fabric-registered slab (single-node / regpool without a
 * domain) — the caller must then not attempt a rendezvous.  The
 * address semantics follow the negotiated mr_mode (virtual address under
 * FI_MR_VIRT_ADDR, else offset from the registered base). */
bool arts_net_rdzv_local(const void *p, uint64_t len, uint64_t *raddr,
                         uint64_t *rkey);

/* Register the continuation for txid's payload arrival.  If the write
 * completion already landed, `on_data` fires inline (caller is a dispatch-path
 * progress thread); otherwise it fires when the immediate arrives.  Exactly
 * one expectation per txid.  `len` is the payload's whole length, which the
 * pairing adds to BYTES_REMOTE_RECEIVED: the completion reports only the last
 * piece of a payload the sender's ceiling cut apart.
 *
 * `on_discard` runs with `arg` instead of `on_data` when a teardown, in a tree
 * with one (arts_net_reclaim), finds the expectation still unpaired, so at most
 * one of the two ever runs.  It releases what `arg` owns and reads nothing
 * through a reference `arg` only borrows: the teardown may already have dropped
 * the count that kept such an object.  NULL where `arg` owns nothing. */
void arts_net_rdzv_expect(uint64_t txid, uint64_t len, void (*on_data)(void *),
                          void (*on_discard)(void *), void *arg);

/* One-sided PUT of `len` bytes from the registered buffer `src` into the
 * peer's advertised landing {raddr, rkey}, delivering `txid` as the immediate.
 * `on_local_done(arg)` runs once the provider no longer reads `src` (local
 * completion) — the source buffer must stay valid until then.  Thread-safe;
 * same per-thread FIFO/backpressure discipline as the control sends. */
void arts_net_put_payload(int rank, uint64_t raddr, uint64_t rkey,
                          uint64_t txid, const void *src, uint64_t len,
                          void (*on_local_done)(void *), void *arg);

/* Upper bound on a serialized fabric (fi_getname) address blob. */
#define ARTS_NET_ADDR_MAX 256u

/* What rank 0 tells every rank of the run: its id, and rank 0's
 * arts_get_time_stamp() where it drew that id. */
struct arts_net_run_s {
  uint64_t id;
  uint64_t begin_ns;
};

/* The bootstrap address frame, as it goes on the wire: the sender's rank
 * (which must be the peer of the connection it rides), the fabric address
 * blob's length, what the sender knows of the run (rank 0's is the run's;
 * every other rank sends zeroes, having learned nothing yet), then the blob.
 * The header fields are host-endian on the wire: peers share one ABI and
 * endianness (the launcher never spans heterogeneous nodes), so no byte-order
 * conversion is applied.
 *
 * It lives beside the length rule that accepts it because the two are one
 * contract: the header transfer is exactly offsetof(addr) bytes and the blob
 * that follows is `len` of them, so a field inserted above addr[] changes both
 * sides at once or neither. */
struct arts_net_addr_frame_s {
  uint32_t rank;
  uint32_t len;
  struct arts_net_run_s run;
  uint8_t addr[ARTS_NET_ADDR_MAX];
};
static_assert(offsetof(struct arts_net_addr_frame_s, addr) == 24u,
              "the address frame's blob must start at 24: both ranks compute "
              "the header transfer's size from this offset");

/* Accept a bootstrap address frame iff the embedded rank is in range AND the
 * blob length exactly equals this run's fixed provider address length.  Strict
 * equality (not a <= bound) is deliberate: a homogeneous provider run has ONE
 * address length, so any deviation is a corrupt or misframed peer and must be
 * rejected outright, never truncated.  Kept a pure predicate so the bootstrap
 * reader's length bound is unit-testable in isolation from its socket I/O. */
static inline bool arts_net_addr_frame_ok(uint32_t rank, uint32_t len,
                                          unsigned nranks, unsigned own_len) {
  return rank < nranks && len == own_len;
}

struct fid_domain;
struct fid_ep;

/* Bring up the fabric: fi_getinfo(FI_EP_RDM, FI_MSG|FI_RMA, FI_THREAD_SAFE, or
 * FI_THREAD_COMPLETION under a lock of the transport's own for shm),
 * one fabric/domain/av (FI_AV_TABLE)/cq (FI_CQ_FORMAT_DATA)/ep per rank.
 * Stores the negotiated provider name, mr_mode, and inject size.  RX is armed
 * separately (arts_net_rx_arm) once the registered pool exists.  Every failure
 * is fatal in place with the fi_strerror text, so there is no error return.
 *
 * `provider`: NULL/empty selects auto (fi_getinfo picks amongst every
 * provider the ambient FI_PROVIDER env var, if any, still admits).  A
 * non-empty value pins fi_getinfo's prov_name hint AND overwrites FI_PROVIDER
 * for this process, so an explicit config choice always wins over whatever
 * was ambient in the environment.
 *
 * The shm provider is used only when the config value or, with none,
 * FI_PROVIDER is "shm" and nothing else, by a rank its spawner started on this
 * host (transport/shm.h).
 *
 * `fabric_domain`: NULL/empty selects the provider's first domain.  A
 * non-empty value pins fi_getinfo's domain_attr->name hint — the way to pick
 * one HCA (e.g. "mlx5_0") on a multi-rail host, since RDMA domains are named
 * after the device, not after an IP interface.
 *
 * `net_interface`: NULL leaves the source address unconstrained (the config
 * loader stores an empty value as NULL).  For IP-based providers (tcp,
 * sockets) a name binds the endpoint's source address to the first AF_INET
 * address of the interface with that exact name (or, failing that, that name
 * prefix) — the way to steer an IP provider onto a specific network (e.g.
 * IPoIB) when the host's default route points elsewhere.  The verbs stack
 * takes it the same way: its connections are then resolved over that
 * interface (IPoIB, RoCE) and every rank's address is IPv4.  Without it the
 * verbs stack is pinned to its native address format, the one a fabric node
 * offers whatever its interfaces carry — left unasked the provider leads with
 * a format that follows each node's own interfaces, and an address vector
 * holds exactly one.  Ignored for the remaining providers, whose addressing
 * is not interface-based.  Naming an interface that has no usable address is
 * fatal: silently falling back to the default route would move all data
 * traffic to the wrong network.  `one_host` says every rank of the run lives
 * on this host: an IP provider steered by neither an interface nor a fabric
 * domain then binds the loopback address, the one interface every rank
 * carries. */
void arts_net_init(const char *provider, const char *fabric_domain,
                   const char *net_interface, bool one_host);

/* The domain created by arts_net_init, for arts_regpool_init to register slabs
 * against.  NULL before init / after teardown. */
struct fid_domain *arts_net_domain(void);

/* The endpoint, iff the negotiated mr_mode carries FI_MR_ENDPOINT (else
 * NULL): the pool then binds and enables every slab MR against it.  Pass to
 * arts_regpool_init alongside the domain. */
struct fid_ep *arts_net_mr_endpoint(void);

/* Prove the one-sided write-with-immediate path against this rank's own
 * registered memory, on providers where that path can be configured out at
 * runtime (currently the cxi core); a no-op on every other provider.  Runs
 * one self-addressed rendezvous PUT and fails loudly, naming the gate, if
 * the immediate never arrives or outruns the payload bytes.  Must run after
 * arts_net_exchange_addresses and before any runtime thread spawns. */
void arts_net_selfcheck(void);

/* Allocate the multi-recv landing buffers from the registered pool and post
 * them.  Must run AFTER arts_regpool_init (the buffers, and their local
 * descriptor on FI_MR_LOCAL providers, come from the pool) and before any
 * fabric traffic can arrive — i.e. before worker and progress threads spawn. */
void arts_net_rx_arm(void);

/* Swap every rank's fi_getname address over the formed bootstrap mesh, under
 * the startup deadline, and fi_av_insert the full table in rank order
 * (fi_addr_t == rank).  Each frame carries its sender's `run`; the result
 * is the one rank 0 sent, or `run` itself on rank 0.  A peer whose frame
 * has not arrived whole at the deadline ends this rank with an exchange line,
 * and a peer's end that proves it never armed with a hangup line, both with
 * status 75 (arts_mesh_fail).  Must run after arts_net_init and after the
 * mesh is formed; its connections stay open afterward. */
struct arts_net_run_s arts_net_exchange_addresses(struct arts_net_run_s run);

/* Reap the completion queue (rx dispatch + tx completion frees), repost
 * released multi-recv buffers, and drain the per-thread EAGAIN retry rings.
 * Returns true if it did any work.  Non-blocking: idle pacing is caller
 * policy (the dedicated progress thread busy-polls; a sleeping poll would put
 * a fixed latency floor under every idle-rank message arrival).  Production
 * caller is the progress thread; safe from any thread (e.g. a test's main). */
bool arts_net_progress(void);

/* Teardown phase 1, run once every other runtime thread has stored its stop,
 * the send gate closed at the shutdown point: discard queued-but-unposted
 * retry txns (their completion-gated frees still run, so no caller payload
 * leaks and bounces return to the still-live pool), reap already-posted sends
 * within a bound, close the pool's endpoint-bound registrations where the
 * provider binds them, then close ep/cq/av (cancelling posted recvs).
 * Returns whether inbound writes are shut out: the endpoint closed, and so
 * did every registration bound to it that the pool still names.  When they
 * are, no inbound write lands on this rank afterwards and no send desc
 * references a slab MR; when they are not, the endpoint stays open and keeps
 * its CQ and AV, so none of the three is closed or forgotten, a peer's write
 * may still land anywhere this rank registered, and the caller leaves the
 * pool, the domain and the fabric to the process exit (no pool cleanup, no
 * phase 3).  Under the shared-memory provider the answer is always no, though
 * all three are closed: a sender writes into this rank's memory itself, which
 * no close stops.  The calling thread, the owner of the rank's end, sends
 * nothing: it passed its post before (arts_net_owner_posted). */
bool arts_net_quiesce(void);

/* Teardown phase 2, run after phase 1 and BEFORE arts_regpool_cleanup: run the
 * discard of every rendezvous expectation still unpaired and return the recv
 * landing buffers to the pool, so no recv buffer references a slab MR when the
 * pool cleanup closes it.  When phase 1 could not shut inbound writes out,
 * both are kept instead, and with the pool the caller then keeps, left to the
 * process exit.  Returns how many discards it ran. */
size_t arts_net_reclaim(void);

#ifdef ARTS_DEBUG_INJECTION
/* ARTS_NET_RDZV_CUT calls it once, on the thread of the event that completes
 * the hook's count, to start the shutdown.  Set before any runtime thread
 * exists; NULL, the hook only withholds. */
extern void (*arts_net_rdzv_cut_done)(void);
#endif

/* Teardown phase 3, run AFTER arts_regpool_cleanup: close the domain and
 * fabric.  The registered slab pool's MRs (which back both sends and the recv
 * buffers) are already closed by then, so nothing registered outlives its
 * domain. */
void arts_net_teardown(void);

/* Fabric send core — thread-safe, callable from any thread.  The caller has
 * already screened out self / out-of-range targets (the public wrappers in
 * send.c do that), so `rank` is always a real remote peer here.  A
 * header-only send passes payload==NULL; otherwise `payload+offset` (`size`
 * bytes) is appended, released by `free_method` (may be NULL) once the send
 * completes.  A total wire size exceeding what the RX landing buffer can
 * accept fails loudly (ARTS_ERROR) rather than corrupting. */
void arts_net_send_core(int rank, char *message, unsigned int length,
                        char *payload, unsigned int offset, uint64_t size,
                        void (*free_method)(void *));

/* Bootstrap glue used by bootstrap.c (kept here so the exchange lives in its
 * own translation unit while the fabric state stays private to net.c). */

/* Copy this rank's fi_getname blob into `buf` (capacity `buflen`); returns its
 * byte length, or 0 on failure. */
unsigned arts_net_own_address(void *buf, unsigned buflen);

/* fi_av_insert `count` fixed-size (`addrlen`) addresses laid contiguously in
 * `addrs`, in rank order, storing the resulting fi_addr_t table (fi_addr_t i
 * must equal rank i under FI_AV_TABLE — asserted). */
void arts_net_av_insert_table(const void *addrs, unsigned addrlen,
                              unsigned count);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_TRANSPORT_NET_H */
