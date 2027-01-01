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
#ifndef ARTS_MEMORY_REGPOOL_H
#define ARTS_MEMORY_REGPOOL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h> /* FILE — the node-availability parser is stream-pure */

/* Registered slab pool.
 *
 * Payload buffers destined for one-sided RDMA must live in memory that is
 * pinned and pre-registered with the fabric, so the NIC can target it with no
 * per-allocation registration.  The pool carves large slabs, each placed on
 * one NUMA node by preference and populated at creation, pins each behind a
 * memory-registration handle, and hands the slab to an allocator arena; every
 * pointer it returns therefore falls inside exactly one registered slab and
 * can be resolved back to its registration handle and remote key.
 *
 * Confinement is a hard invariant: a pointer that cannot be resolved by
 * arts_regpool_lookup would be an unregistered address the NIC cannot reach,
 * so the pool fails loudly rather than return one.
 *
 * Shape of the memory it holds, which is what a caller sizing a run needs:
 * a node's base slab is carved when a thread on that node first allocates
 * (or another node's demand grows it), the node's next slab is half again
 * the largest one mapped for it, rounded up to the allocator's 32 MiB
 * granule (up to a per-slab ceiling), and every slab is resident from
 * creation — so the pool's resident set is its mapped capacity, not its
 * live payload.  An oversize payload gets a dedicated mapping, which a free
 * retires for reuse: a later request it covers with at most a quarter to
 * spare takes it.  Retired mappings are given back, longest retired first,
 * when memory or a table slot is wanted, and before a new mapping that would
 * take the oversize mappings, live and retired, past the most the live ones
 * have held together plus an eighth of it.  A free gives nothing back.
 *
 * On a machine that gives huge pages on request alone the pool asks for them
 * under every mapping it places, while the mapping's nodes have free ones
 * beyond a batch for each CPU, and populates the rest by base pages, so that
 * the kernel need not compact memory or give up file cache for a huge page.  An
 * interleaved mapping then alternates between its nodes by huge pages.
 *
 * Where a block lands: an arena slab is placed on the node whose threads
 * carved it, so a small payload is served by the memory of the node that
 * allocated it.  An oversize payload is INTERLEAVED across the caller's
 * whole node set instead — one object that every thread sweeps has no one
 * owning node, so spreading it puts every memory controller of the set
 * behind it and makes its placement independent of which thread happened to
 * create it.  Neither is a requirement: a page the target cannot give at
 * once lands on another node.  A mapping placed on one node is settled as
 * it is populated: each thread has the pages it just populated that landed
 * elsewhere moved to the mapping's node, which makes the kernel give up
 * that node's file cache for them, and a page the node cannot take is left
 * valid; all of it before the mapping is registered.  Once the kernel
 * refuses to move pages no node's file cache is room; and where a node did
 * not give a mapping's pages, so that their moves were stopped, the file
 * cache it still showed then was not given, and only what it shows beyond
 * that is room for the rest of the run.  A node with no room for a slab —
 * neither in its free memory nor in that and its file cache together — is
 * full, and its threads are served from memory that exists before any is
 * mapped where the kernel chooses: its own arenas, then other nodes' arenas,
 * nearest first, then a slab placed on the nearest node that can take one
 * (the caller's set before any other), then the memory retired oversize
 * mappings hold, and only when none of these serves does the kernel place a
 * slab.  Room in an arena is per thread and per request class (its free
 * slices are shared, its pages are not), so a thread takes these steps for
 * one class at a time, and one class moved elsewhere moves no other.  An
 * oversize mapping the set's free memory cannot absorb goes to the nearest
 * single node that can take it, where it is settled as a slab is, and failing
 * all of them is placed by the kernel.
 *
 * Nodes are named by OS number, below a bound; the numbers need not be
 * consecutive.  Every node id the pool lists, grows or places on is a node of
 * the machine, one the process may take memory from.  A number that is none,
 * as the node a thread is found on may be, stands for the lowest node of the
 * caller's set.
 *
 * Reach: every arena slab holds one slot of the allocator's process-wide
 * arena table, which never gives a slot back.  Once the table refuses a
 * slab, no arena grows for the rest of the process: an arena-path request
 * is served only from the slabs the pool has, and one none of them can
 * serve is fatal.  An oversize request still gets a mapping of its own,
 * which holds no slot. */

/* Forward declarations of the libfabric object handles keep fabric headers out
 * of every includer of this header.  When the runtime is built without the OFI
 * transport, or the pool is initialized with a NULL domain, these stay opaque
 * and unused: `mr` is NULL and `rkey` is 0. */
struct fid_domain;
struct fid_ep;
struct fid_mr;

/* One registered slab.  A slab backs either an allocator arena (many
 * allocations) or a single oversize direct allocation.  `arts_regpool_lookup`
 * returns a pointer to the record covering a payload pointer; the record
 * exposes the registration handle and remote key that describe the enclosing
 * pinned range. */
typedef struct arts_regpool_mr_s {
  void *base;        /* first byte of the registered range                    */
  size_t len;        /* length of the registered range                        */
  struct fid_mr *mr; /* registration handle; NULL when unregistered           */
  uint64_t rkey;     /* remote key for one-sided RDMA; 0 when unregistered     */
  int numa_node;     /* NUMA node the range is placed on (-1 = unplaced)      */
} arts_regpool_mr_t;

/* Initialize the pool: detect NUMA topology (numa_nodes==0 auto-detects) and
 * carve one base slab for the initializing thread's own node — placing it,
 * registering it against `domain_or_null` and handing it to that node's
 * allocator arena.  Every other node is carved when a thread on it first
 * allocates.  A full node — no room for its slab — is refused with a warning
 * and left without an arena: init carves the nearest node that can take a slab
 * instead, its threads are served from there, and the node joins the pool when
 * a later demand-time grow succeeds.  When no node can, the slab is placed by
 * the kernel.  Only ZERO carved nodes fails the init, which is what proves at
 * init that the pool can map at all.  A NULL domain skips registration
 * (single-node runs / unit tests) while carving arenas identically, so
 * allocation behavior is unchanged.  A non-NULL `ep_or_null` selects the
 * endpoint-bound registration discipline some providers require
 * (FI_MR_ENDPOINT): each slab MR is bound to that endpoint and enabled after
 * registration, and its remote key is read only after the enable — the endpoint
 * must already be enabled, and it must outlive every registered slab (see
 * arts_regpool_unregister).  `slab_bytes` is rounded up to the allocator's
 * minimum arena granularity.  Returns false if already initialized or a slab
 * could not be mapped/registered. */
bool arts_regpool_init(struct fid_domain *domain_or_null,
                       struct fid_ep *ep_or_null, size_t slab_bytes,
                       unsigned int numa_nodes);

/* Hand the pool the machine's NUMA facts, which a caller that has already
 * discovered the topology knows better than the pool can find out by itself.
 * Call BEFORE arts_regpool_init; the values are consumed there.
 *
 *   node_count  one past the highest OS node number the machine has (0 = let
 *               the pool find the nodes, and `nodes` is not read).
 *   nodes       bit n set: the machine has node n and the process may take
 *               memory from it.  0 = every number below node_count.
 *   node_set    the nodes carrying this caller's threads.  An oversize
 *               object is interleaved across the members of this set that
 *               can take a share of it, so it is served by memory
 *               controllers the caller owns; only when the set cannot absorb
 *               it does it go to a single node, nearest first and the
 *               set's own before any other, and then to the kernel's choice.
 *               0 = every node the process may run on (derived from the CPU
 *               affinity mask).
 *   distance    node_count x node_count keys, smaller for the nearer pair,
 *               row-major with the requesting node as the row and the
 *               smallest value on the diagonal; copied here.  Only their
 *               order within a row is read, so the caller composes them
 *               from whatever tells its nodes apart: the runtime gives the
 *               machine's latency table first and its containment among
 *               equal latencies (arts_numa_nearness).  Among nodes on the
 *               same side of node_set the order is by key.  NULL = every
 *               node equidistant, which leaves free memory the only thing
 *               ordering the fallback.  A pair outside node_count (an init
 *               that counts more nodes) is farther than every pair the
 *               table describes.
 *
 * Cleared by arts_regpool_cleanup: a later init with no fresh call sees only
 * what the pool can discover on its own.  Calling it AFTER init is a fatal
 * error: the node set is consumed at init and every mapping since has been
 * placed against it, so changing it would leave the pool's record of its own
 * placement describing memory it does not have. */
void arts_regpool_set_topology(unsigned int node_count, uint64_t nodes,
                               uint64_t node_set, const uint32_t *distance);

/* The order in which nodes are tried for a mapping requested from `from`:
 * `from` itself first, then the nodes inside the caller's node set before any
 * outside it, nearer before farther, and between equals the one with more
 * free memory.  Only nodes of the machine are written.  Writes at most `max`
 * node numbers into `out` and returns how many it wrote.  Exposed so the order
 * itself is testable. */
unsigned int arts_regpool_node_order(int from, int *out, unsigned int max);

/* Release pool bookkeeping and unregister every slab.  Must be called only at
 * teardown with no thread still allocating from or freeing into the pool: a
 * pointer freed after it resolves to no slab, which is fatal. */
void arts_regpool_cleanup(void);

/* Whether the pool can print its shape and keeps the words only that print
 * reads: a Debug build's diagnosis.  A Release build has neither. */
#ifdef NDEBUG
#define ARTS_REGPOOL_REPORTS 0
#else
#define ARTS_REGPOOL_REPORTS 1
#endif

#if ARTS_REGPOOL_REPORTS
/* At the rank's end, on the thread that owns it: when ARTS_REGPOOL_REPORT was
 * set at init, the report (see arts_regpool_report) written whole to stderr
 * from one buffer, or one line saying it was skipped when another thread
 * holds the pool lock; otherwise nothing.  It waits for no lock. */
void arts_regpool_report_at_exit(void);
#endif

/* Close every live slab registration and detach the pool from the fabric
 * (domain and endpoint references cleared): later allocations still succeed
 * but are no longer fabric-registered, and later cleanup skips the closed
 * handles.  Returns whether every registration the table still names closed
 * (a range a live eviction could not close was already forgotten, mapped and
 * registered, until the process exit).  One whose close fails
 * keeps its handle and key, since it may still take a write: it is never
 * closed again, its range is never unmapped, and the process exit reclaims
 * both.  Exists for endpoint-bound registrations, whose MRs hold references
 * the endpoint cannot close under — the transport calls this before closing
 * its endpoint.  No thread may allocate from the pool or read a slab's
 * registration while it runs; frees may run concurrently, since the free path
 * reads neither the registration nor the domain or endpoint. */
bool arts_regpool_unregister(void);

/* Allocate `size` bytes aligned to at least `align` (floored to the payload
 * alignment invariant; above it, an alignment that is not a power of two is a
 * fatal error) from the calling thread's NUMA-local arena, growing the pool
 * on demand.  An oversize request, or one aligned past the 64 KiB an arena
 * honours, takes a dedicated mapping instead (at least 2 MiB, resident like
 * every slab), reusing, when there is one, the shortest retired one that
 * covers it with at most a quarter to spare and an alignment at least as
 * strict.
 * NUMA placement is a preference throughout: a request is never refused for
 * want of memory on one node.  The returned pointer is guaranteed to resolve
 * through arts_regpool_lookup; a pointer that escaped the registered slabs is
 * a fatal error.  Not callable from a thread-exit destructor: between the
 * allocator's own exit hook and the pool's the call may abort the run through
 * the allocator error report, and after the pool's it is refused as a fatal
 * error. */
void *arts_regpool_alloc_aligned(size_t size, size_t align);
/* The same for a caller that can do without: NULL where no slab can be grown
 * for the request, which arts_regpool_alloc_aligned ends the run for. */
void *arts_regpool_try_alloc_aligned(size_t size, size_t align);

/* Return a pointer previously obtained from arts_regpool_alloc_aligned.  The
 * caller must have finished with the memory, transport operations against it
 * included: the pointer stops resolving through arts_regpool_lookup here.
 * An oversize block is freed by the pointer that was returned for it.  A
 * pointer no live slab holds (a foreign one, one freed after cleanup, an
 * oversize block freed before) and an interior pointer of an oversize block
 * are fatal errors; a double free inside an arena is reported only as far as
 * the allocator detects it. */
void arts_regpool_free(void *p);

/* Resolve `p` to the registered slab that contains it, or NULL if `p` lies in
 * no registered slab (an escaped pointer).  Lock-free; safe to call
 * concurrently with allocation.  The record it returns describes the
 * allocation `p` belongs to and is valid for as long as the caller keeps that
 * allocation alive: a pointer the caller does not own may resolve to a slot
 * that is being reused for another mapping. */
const arts_regpool_mr_t *arts_regpool_lookup(const void *p);

/* Map, register, and publish one additional slab placed on `numa_node`,
 * half again the size of the largest one mapped for that node (a number
 * that names no node means the lowest node of the caller's set).  Exposed so
 * callers can pre-grow; the allocation path grows on its own, and only it and
 * init fall back to a slab the kernel places.  Returns true when the pool's
 * table grew since the call began — this call's slab, or any entry a concurrent
 * grow or oversize allocation published — and false otherwise: the node is full
 * (its threads are served from other nodes' memory), the mapping failed, or the
 * allocator's arena table has refused a slab, after which no grow maps
 * again.  A call that waits on a grow of the node that reads it full takes
 * that reading instead of reading the node again, unless retired mappings'
 * memory was given back or the injected exhaustion changed meanwhile; every
 * other call reads. */
bool arts_regpool_grow(int numa_node);

/* What one NUMA node can give a mapping placed on it, read from its meminfo
 * stream.  `free` is the node's free pages: how much of the mapping lands on
 * the node as it is populated, since a preferred fault spills past them
 * rather than reclaiming the node's file cache.  `reclaimable` is what the
 * node gives beyond them when the mapping's other pages are moved to it,
 * since a move reclaims that cache: half of the pages on the node's active
 * and inactive file lists that are neither dirty nor under writeback (a
 * memory file system's pages are on neither list), with any line the
 * stream lacks counted as zero.  `free` is SIZE_MAX, and `reclaimable` 0,
 * when MemFree cannot be read (unknown must not veto placement). */
typedef struct {
  size_t free;
  size_t reclaimable;
} arts_regpool_node_room_t;

/* Pure over the stream — exposed for hermetic testing. */
arts_regpool_node_room_t arts_regpool_parse_node_room(FILE *f);

/* The bytes node `node` has free in blocks of at least `block` bytes (a power
 * of two), from a stream in the form of /proc/buddyinfo with blocks of `page`
 * bytes up: the huge pages of that size it can give without compacting memory
 * or reclaiming any.  Zones named DMA* are not counted.  0 when the stream does
 * not name the node.  Pure over the stream; exposed for hermetic testing. */
size_t arts_regpool_parse_huge_room(FILE *f, int node, size_t page,
                                    size_t block);

/* Held back from a node's figures before a mapping is sized against them.
 * It covers what the figures do not show: concurrent consumers, the lag of
 * the kernel's per-CPU counters behind the figures, and the pages of other
 * nodes' mappings that are populated and not yet settled, which sit on the
 * node until their settle moves them home — at most a batch of chunks,
 * 8 MiB, for each thread populating at that moment, so 128 such threads
 * take half of it and 256 all of it.  Nothing caps the threads that
 * populate at once; past that count what is at risk is the locality of a
 * slab sized near the limit, never an allocation.  Pages a settle left
 * where they landed are not transient and are outside this: they are the
 * node's used memory, which its figures show.  This is what the SIZING
 * leaves free when the node gives the cache that was counted; a mapping
 * whose counted cache the node does not give has its moves take the node's
 * free pages, this margin included, down to the node's watermark before
 * they are stopped — at most the free pages the node had, since nothing
 * else is given — and the cache then remembered as not given keeps the
 * node's next mapping from doing the same.  A node whose free pages,
 * and whose free and reclaimable pages together, cannot take a slab plus
 * this is full: its threads are served from other nodes' memory, and a
 * slab is placed by the kernel only when no node can take one. */
#define ARTS_REGPOOL_NODE_HEADROOM ((size_t)2 * 1024 * 1024 * 1024)

#ifdef ARTS_DEBUG_INJECTION
/* Injected exhaustion, the programmatic form of the
 * ARTS_REGPOOL_FORCE_FULL_NODES environment list: every node whose bit is
 * set in `node_mask` reports zero availability to later placements, so the
 * refusal, fallover and eviction paths are reachable deterministically
 * without starving a machine.  A mask of 0 clears it.  It acts on an
 * initialized pool: init sets the mask from the environment list, and
 * cleanup clears it.  It changes where memory is placed, never whether an
 * allocation is served (placement is a preference, so a request refused by
 * every node falls back to an unplaced mapping).  A node the machine lacks is
 * refused, and so is any non-zero mask where the pool places no memory. */
void arts_regpool_set_forced_full(uint64_t node_mask);
#endif

#if ARTS_REGPOOL_REPORTS
/* Print the pool's shape to `out`: per node its carve state, arena count,
 * mapped MiB (of the arena slabs placed on it), grow count (of the slabs grown
 * for it, wherever they landed), the milliseconds its grows spent mapping, the
 * number and milliseconds of waits (grow attempts that slept on the node's
 * grow in flight, or on the process-wide turn of a kernel-placed grow),
 * sleeps (the times
 * those attempts fell asleep), helpers (grow attempts that populated part of
 * a slab another thread's grow reserved) and help_chunks (the parts they
 * populated), chunks (every part populated for the node's slabs), declines
 * (grows that read the node full and mapped nothing) and decline_reuses
 * (asks that took such a reading, made at the same table length during a
 * cascade the grow ended in, instead of reading the node again); the
 * direct mappings live, retired, where they landed (per node, interleaved,
 * or unplaced) and the free slots; and the totals, with the arena-table
 * slots the pool's slabs hold and the slabs the table refused.  The
 * allocations that left the fast path, and those another node's memory served,
 * are the counters NUM_POOL_CASCADE and NUM_POOL_SPILL, and what the pool has
 * mapped is BYTES_POOL_MAPPED, in every build; what the settles moved home and
 * what they left are BYTES_POOL_MOVED and BYTES_POOL_STRAY.
 * Takes the pool lock, so the lines are consistent with each other.
 * Printed to stderr at the rank's end when ARTS_REGPOOL_REPORT is set in the
 * environment (arts_regpool_report_at_exit), and before the fatal error of an
 * allocation the pool could not satisfy. */
void arts_regpool_report(FILE *out);
#endif

#ifdef __cplusplus
}
#endif
#endif /* ARTS_MEMORY_REGPOOL_H */
