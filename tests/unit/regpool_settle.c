/* The pages of a mapping placed on one node are brought to that node as the
 * mapping is populated, before it is registered.
 *
 * A mapping placed by preference takes its node's free pages and spills
 * past them, so a node whose memory is file cache keeps little of it.  Each
 * thread that populates part of such a mapping therefore asks the kernel
 * where the pages it just populated are and has the ones on another node
 * moved to the mapping's node, a few chunks at a time — a move is allocated
 * on that node alone, which makes the kernel give its file cache up, and a
 * page the node cannot take stays where it is — and only then counts those
 * chunks done.  So a node is declined only when neither its free pages nor
 * its file cache could hold the mapping, nothing a settle meets fails or
 * unmaps a mapping, and the pages of a mapping that are populated and not
 * yet settled are a few chunks for each thread populating it.  The legs,
 * each in a fresh pool and a process of its own:
 *
 *   moved        a node with few free pages and ample cache gets its slab,
 *                with strays at its head, at its tail, spread over every
 *                batch and across a batch's end: every chunk is asked about
 *                once, by the thread that populated it and after it was
 *                populated, its strays are sent home and asked about again,
 *                all before the one registration;
 *   busy         pages in use the first time a call meets them, the call
 *                ending there or going on: they are sent again and none is
 *                left;
 *   stuck        two pages that never move: the others do, a second call that
 *                changes nothing ends the batch, and the slab's moves go on;
 *   all_stuck    no page of a slab can be moved: a batch ends at its first
 *                call, after two such batches in a row no further call tries,
 *                and a batch that is not short starts the count again;
 *   short        the node runs out while pages are moved to it: the rest is
 *                left where it is;
 *   nothing      a node that gives no page, whether the calls fail for want
 *                of memory or report no error: one moving call for each of
 *                two batches; the slab is registered with its pages where
 *                they are;
 *   trickle      a node that gives a page a call, or a chunk a batch: a
 *                batch that moved fewer pages than it left is short, so the
 *                moves stop after two batches;
 *   no_node      pages the kernel reports on no node: their chunk is populated
 *                again once in a batch, and they are judged by where they
 *                land.  Those of huge pages a moving call split on a node
 *                that gives base pages end at home, sent once more or not,
 *                and the node's file cache stays room; on a node that gives
 *                none they are strays, the moves stop after two batches and
 *                the cache is no room; those on no node still, or at home at
 *                once, stop nothing;
 *   floor        a node that stops giving while a slab is moved to it, saying
 *                so by ENOMEM, by a count of pages not moved, or by no error
 *                and a few pages moved of very many: the moves stop within
 *                the bound, the file cache the node still shows is no room,
 *                so its next slab is declined with that reason, and once it
 *                shows more the excess alone sizes a slab, whose pages are
 *                moved again; a slab the fabric then refuses leaves no such
 *                mark;
 *   interrupted  a moving call that fails with EBUSY, EAGAIN or EINTR is no
 *                refusal: the batch keeps its pages where they are, and the
 *                node's next slab is settled;
 *   no_room      free pages and cache both short, or the cache dirty: the
 *                node is declined as a full node is, nothing of it is asked
 *                about or moved, and its demand is served from the other
 *                node;
 *   refused      the kernel refuses the move, or the question, outright, at
 *                once or in a later batch, or the question after a move: the
 *                slab is kept as populated, the refusal is told once and is
 *                no warning, nothing is asked again and no node's cache is
 *                room any more, which a node's decline warns of;
 *   home         free pages ample and nothing strayed: each chunk is asked
 *                about once and nothing is moved;
 *   direct       an oversize mapping on one node is settled as a slab is,
 *                and not asked about again when it is handed out a second
 *                time; an interleaved one and one the kernel places are not
 *                asked about at all;
 *   helpers      three threads populate one slab: each settles the chunks
 *                it populated, a thread held before its settle keeps the
 *                round open, and the pages away from the node never exceed
 *                a batch a thread; and a thread left with one chunk settles
 *                it, as the other does its last three; and a thread that
 *                joined a round and comes to it after the next slab's opened
 *                populates nothing of either;
 *   two_nodes    a slab that spills whole toward a node whose own slab is
 *                populated at the same time: both end wholly on their
 *                nodes, the second with every page home at first touch;
 *   given_up     a round that a chunk, or the registration, fails: nothing
 *                of it is asked about once it is unmapped or was handed to
 *                the fabric, also when a chunk fails while another thread
 *                is inside a move_pages call for the round, and the smaller
 *                round after it is settled on its own range;
 *   one_node     a machine of one node: no policy, no question, no move; a
 *                sole node numbered above 0 is not asked or moved either;
 *   by_writes    a kernel without the populating advice: the slab is
 *                populated by a write a page and settled the same way.
 *
 * The machine is declared (regpool_numa_sim.h): no policy and no move
 * reaches the kernel, so what the legs assert is what the pool asks of it
 * and when, on any host.  Population calls (madvise with
 * MADV_POPULATE_WRITE), unmaps, registrations (a fabric domain of the test's
 * own) and move_pages calls are logged in one order, and the model is told
 * of each population so that a page takes its place when it is populated.
 * A bounded wait only limits how long the test waits for threads that must
 * arrive; no assertion depends on how fast anything runs.
 *
 * In every leg the bytes the pool counts as moved (BYTES_POOL_MOVED) are those
 * of the pages the model moved, and the bytes it counts as stray
 * (BYTES_POOL_STRAY) those of the pages it found away from their node, or on
 * none, and left so, a mapping given up included; a machine of one node counts
 * neither.
 *
 * Where the pages are is read from the model, and the pool's table and the
 * cache a node did not give from the pool's own state, whose source this
 * program compiles.
 *
 * Whitebox unit test: no ARTS runtime, no ports, no config. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts/utils/stdatomic_compat.h"
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <rdma/fabric.h>
#include <rdma/fi_domain.h>

#define REGPOOL_COUNTED_OWN_CALLOC
#include "regpool_counted.h"
#include "regpool_numa_sim.h"

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif

#define MIB ((size_t)1 << 20)
#define GIB ((size_t)1 << 30)
#define CHUNK (2 * MIB)
/* The chunks a populating thread settles together, as the pool has it. */
#define BATCH_CHUNKS 4u
#define SLAB_BYTES (32 * MIB)
#define NEXT_BYTES (64 * MIB) /* the node's next rung after the base slab */
#define BLOCK MIB
#define MACHINE ((size_t)1 << 40)
#define ROOMY (64 * GIB)
/* Free pages under the pool's headroom: no mapping fits by them. */
#define SHORT_FREE (ARTS_REGPOOL_NODE_HEADROOM / 2)
/* File pages of which half, with SHORT_FREE, clears the headroom by far
 * more than any mapping here. */
#define AMPLE_CACHE (64 * GIB)
/* And of which half, with SHORT_FREE, does not clear it. */
#define SHORT_CACHE (ARTS_REGPOOL_NODE_HEADROOM / 2)
#define DIRECT (20 * MIB) /* above half a slab: a mapping of its own */
#define STRAYS 1000u
#define LEFT 37u
#define THREADS 3
#define MAX_LOG 8192
#define MAX_CHUNKS 512
#define BOUND_MS 30000

static size_t g_page;
#define PAGES(bytes) ((unsigned)((bytes) / g_page))
#define BATCH_PAGES (BATCH_CHUNKS * PAGES(CHUNK))

static int g_failed;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("FAIL regpool_settle: " __VA_ARGS__);                             \
      printf("\n");                                                            \
      g_failed = 1;                                                            \
    }                                                                          \
  } while (0)

/* Fatal: a thread is stuck or a precondition failed; exits without
 * joining. */
#define ABANDON(...)                                                           \
  do {                                                                         \
    printf("FAIL regpool_settle: " __VA_ARGS__);                               \
    printf("\n");                                                              \
    fflush(stdout);                                                            \
    _exit(1);                                                                  \
  } while (0)

/* The participant index of the calling thread, -1 for any other thread. */
static __thread int t_who = -1;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- population calls, unmaps, registrations and move_pages calls, in one
 * order ------------------------------------------------------------------- */
typedef struct {
  uintptr_t addr;
  size_t len;
  int who;      /* the participant */
  unsigned seq; /* position in the common order */
  bool move;    /* a move_pages call that names target nodes */
  unsigned long count;
} call_t;
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static call_t g_pops[MAX_LOG], g_unmaps[MAX_LOG], g_regs[MAX_LOG],
    g_asks[MAX_LOG];
static unsigned g_npops, g_nunmaps, g_nregs, g_nasks, g_seq;
static bool g_log_full;
/* What move_pages calls named of each chunk they touched. */
typedef struct {
  uintptr_t base;
  unsigned asked; /* pages of it named by calls that only ask */
  unsigned sent;  /* and by calls that move */
  int who;        /* the thread of the first call */
  bool mixed;     /* another thread named a page of it too */
} chunk_t;
static chunk_t g_chunks[MAX_CHUNKS];
static unsigned g_nchunks;
/* The kernel has no populating advice: the pool is told so. */
static bool g_no_advice;
/* The population call, counted from 1 as the calls come — those of
 * g_fail_pop_who alone when it names a participant — that fails (0: none),
 * and the registration length whose next registration fails. */
static _Atomic(unsigned) g_fail_pop, g_pop_calls;
static int g_fail_pop_who = -1;
static size_t g_fail_reg_len;
/* A gate every participant's first population call waits at until this many
 * participants are inside one (0: no gate). */
static _Atomic(unsigned) g_gate_want, g_gate_in;
static __thread bool t_gated;
/* The participant whose first move_pages call for node 0's second slab
 * waits (-1: none) — until every chunk of that slab is populated, or with
 * g_held_until_failure until a population call has failed — and what it
 * then saw. */
static int g_held_who = -1;
static bool g_held_until_failure;
static _Atomic(bool) g_held_in, g_held_done, g_held_saw_registration;
/* A population call failed (the injected failure). */
static _Atomic(bool) g_pop_failed;
/* The participant whose first population call for node 0's second slab is
 * held until every chunk of that slab is claimed for population (-1: none):
 * it populates that one chunk and no other. */
static int g_one_chunk_who = -1;
/* Thread 0's first population call of node 0's second slab, and of its third,
 * wait, once in, until each is let go. */
static bool g_pops_held;
static _Atomic(bool) g_pop_in[2], g_pop_go[2];

static void log_call(call_t *log, unsigned *n, call_t c) {
  pthread_mutex_lock(&g_log_lock);
  c.seq = ++g_seq;
  if (*n < MAX_LOG)
    log[(*n)++] = c;
  else
    g_log_full = true;
  pthread_mutex_unlock(&g_log_lock);
}

static void logs_reset(void) {
  pthread_mutex_lock(&g_log_lock);
  g_npops = g_nunmaps = g_nregs = g_nasks = g_seq = 0;
  g_nchunks = 0;
  g_log_full = false;
  pthread_mutex_unlock(&g_log_lock);
  atomic_store_explicit(&g_gate_want, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_gate_in, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_fail_pop, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_pop_calls, 0u, memory_order_relaxed);
  atomic_store_explicit(&g_held_in, false, memory_order_relaxed);
  atomic_store_explicit(&g_held_done, false, memory_order_relaxed);
  atomic_store_explicit(&g_held_saw_registration, false, memory_order_relaxed);
  atomic_store_explicit(&g_pop_failed, false, memory_order_relaxed);
  g_fail_reg_len = 0;
  g_held_who = -1;
  g_held_until_failure = false;
  g_one_chunk_who = -1;
  g_fail_pop_who = -1;
}

int __real_madvise(void *addr, size_t len, int advice);
static const regpool_sim_mbind_t *preference_for(int node, unsigned nth);
static unsigned populated_chunks(uintptr_t base, size_t len);

int __wrap_madvise(void *addr, size_t len, int advice) {
  if (advice != MADV_POPULATE_WRITE)
    return __real_madvise(addr, len, advice);
  if (g_no_advice) {
    errno = EINVAL;
    return -1;
  }
  if (t_who >= 0) {
    /* A call for an address this thread populated since the last unmap is
     * the pool's retry of an interrupted call, or populates a chunk a move
     * emptied; it is not another chunk. */
    bool again = false;
    pthread_mutex_lock(&g_log_lock);
    for (unsigned i = 0; i < g_npops && !again; i++)
      again = (uintptr_t)addr >= g_pops[i].addr &&
              (uintptr_t)addr < g_pops[i].addr + g_pops[i].len &&
              g_pops[i].who == t_who &&
              g_pops[i].seq > (g_nunmaps ? g_unmaps[g_nunmaps - 1].seq : 0);
    pthread_mutex_unlock(&g_log_lock);
    if (!again) {
      unsigned nth = 0;
      if (g_fail_pop_who < 0 || g_fail_pop_who == t_who)
        nth =
            atomic_fetch_add_explicit(&g_pop_calls, 1u, memory_order_relaxed) +
            1;
      if (nth != 0 &&
          nth == atomic_load_explicit(&g_fail_pop, memory_order_relaxed)) {
        /* With a thread to hold inside move_pages, not before it is. */
        uint64_t end = now_ms() + BOUND_MS;
        while (g_held_until_failure &&
               !atomic_load_explicit(&g_held_in, memory_order_relaxed)) {
          if (now_ms() >= end)
            ABANDON("no thread reached its move_pages call before a "
                    "population call was to fail");
          usleep(200);
        }
        atomic_store_explicit(&g_pop_failed, true, memory_order_relaxed);
        errno = ENOMEM;
        return -1;
      }
      log_call(g_pops, &g_npops,
               (call_t){.addr = (uintptr_t)addr, .len = len, .who = t_who});
    }
    unsigned want = atomic_load_explicit(&g_gate_want, memory_order_relaxed);
    if (want != 0 && !t_gated) {
      t_gated = true;
      atomic_fetch_add_explicit(&g_gate_in, 1u, memory_order_relaxed);
      uint64_t end = now_ms() + BOUND_MS;
      while (atomic_load_explicit(&g_gate_in, memory_order_relaxed) < want) {
        if (now_ms() >= end)
          ABANDON("only %u of %u threads reached a population call",
                  atomic_load_explicit(&g_gate_in, memory_order_relaxed), want);
        usleep(200);
      }
    }
    const regpool_sim_mbind_t *slab =
        t_who == g_one_chunk_who ? preference_for(0, 1) : NULL;
    if (slab != NULL && (uintptr_t)addr >= slab->base &&
        (uintptr_t)addr < slab->base + slab->len) {
      uint64_t end = now_ms() + BOUND_MS;
      while (populated_chunks(slab->base, slab->len) < slab->len / CHUNK) {
        if (now_ms() >= end)
          ABANDON("the other thread did not claim the rest of a slab while "
                  "one was held in its first population call");
        usleep(200);
      }
    }
  }
  for (unsigned i = 0; g_pops_held && t_who == 0 && i < 2; i++) {
    const regpool_sim_mbind_t *slab = preference_for(0, i + 1);
    if (slab == NULL || (uintptr_t)addr < slab->base ||
        (uintptr_t)addr >= slab->base + slab->len ||
        atomic_exchange_explicit(&g_pop_in[i], true, memory_order_relaxed))
      continue;
    uint64_t end = now_ms() + BOUND_MS;
    while (!atomic_load_explicit(&g_pop_go[i], memory_order_relaxed)) {
      if (now_ms() >= end)
        ABANDON("a held population call was not let go");
      usleep(200);
    }
  }
  int rc = __real_madvise(addr, len, advice);
  if (rc != 0 && errno == EINVAL) {
    for (size_t off = 0; off < len; off += g_page)
      ((volatile unsigned char *)addr)[off] = 0;
    rc = 0;
  }
  if (rc == 0)
    regpool_sim_touch(addr, len);
  return rc;
}

int __real_munmap(void *addr, size_t len);

int __wrap_munmap(void *addr, size_t len) {
  if (t_who >= 0) {
    log_call(g_unmaps, &g_nunmaps,
             (call_t){.addr = (uintptr_t)addr, .len = len, .who = t_who});
    regpool_sim_forget(addr);
  }
  return __real_munmap(addr, len);
}

/* How many chunks of [base, base + len) a population call has named. */
static unsigned populated_chunks(uintptr_t base, size_t len) {
  unsigned n = 0;
  pthread_mutex_lock(&g_log_lock);
  for (unsigned i = 0; i < g_npops; i++)
    n += g_pops[i].addr >= base && g_pops[i].addr < base + len
             ? (unsigned)(g_pops[i].len / CHUNK)
             : 0u;
  pthread_mutex_unlock(&g_log_lock);
  return n;
}

static unsigned registrations_of(uintptr_t base, size_t len) {
  unsigned n = 0;
  pthread_mutex_lock(&g_log_lock);
  for (unsigned i = 0; i < g_nregs; i++)
    n += g_regs[i].addr == base && g_regs[i].len == len ? 1u : 0u;
  pthread_mutex_unlock(&g_log_lock);
  return n;
}

static void move_enter(bool move, uintptr_t first) {
  (void)move;
  if (t_who != g_held_who)
    return;
  /* The slab's policy was logged before any of its chunks was populated,
   * and no other is set while the slab is. */
  const regpool_sim_mbind_t *p = preference_for(0, 1);
  if (p == NULL || first < p->base || first >= p->base + p->len ||
      atomic_exchange_explicit(&g_held_done, true, memory_order_relaxed))
    return;
  atomic_store_explicit(&g_held_in, true, memory_order_relaxed);
  uint64_t end = now_ms() + BOUND_MS;
  while (g_held_until_failure
             ? !atomic_load_explicit(&g_pop_failed, memory_order_relaxed)
             : populated_chunks(p->base, p->len) < p->len / CHUNK) {
    if (now_ms() >= end)
      ABANDON("the other threads did not get on with a slab while one "
              "thread was held before its settle");
    usleep(200);
  }
  if (registrations_of(p->base, p->len) != 0)
    atomic_store_explicit(&g_held_saw_registration, true, memory_order_relaxed);
}

static void move_hook(const regpool_sim_move_t *m) {
  log_call(g_asks, &g_nasks,
           (call_t){.addr = m->first,
                    .len = (size_t)(m->last - m->first) + g_page,
                    .who = t_who,
                    .move = m->move,
                    .count = m->count});
  pthread_mutex_lock(&g_log_lock);
  for (unsigned long i = 0; i < m->count; i++) {
    uintptr_t base = (uintptr_t)m->pages[i] & ~(uintptr_t)(CHUNK - 1);
    chunk_t *c = NULL;
    for (unsigned k = g_nchunks; k-- > 0 && c == NULL;)
      c = g_chunks[k].base == base ? &g_chunks[k] : NULL;
    if (c == NULL) {
      if (g_nchunks == MAX_CHUNKS) {
        g_log_full = true;
        break;
      }
      c = &g_chunks[g_nchunks++];
      *c = (chunk_t){.base = base, .who = t_who};
    }
    if (m->move)
      c->sent++;
    else
      c->asked++;
    if (c->who != t_who)
      c->mixed = true;
  }
  pthread_mutex_unlock(&g_log_lock);
}

/* ---- a fabric domain that only records what it is asked to register ------ */
static int fake_mr_close(struct fid *fid) {
  free(fid);
  return 0;
}

static struct fi_ops g_fake_fid_ops = {
    .size = sizeof(struct fi_ops),
    .close = fake_mr_close,
};

static int fake_mr_reg(struct fid *fid, const void *buf, size_t len,
                       uint64_t access, uint64_t offset, uint64_t requested_key,
                       uint64_t flags, struct fid_mr **mr, void *context) {
  (void)fid;
  (void)access;
  (void)offset;
  (void)flags;
  (void)context;
  log_call(g_regs, &g_nregs,
           (call_t){.addr = (uintptr_t)buf, .len = len, .who = t_who});
  if (len == g_fail_reg_len) {
    g_fail_reg_len = 0;
    return -FI_ENOMEM;
  }
  struct fid_mr *m = calloc(1, sizeof *m);
  if (m == NULL)
    return -FI_ENOMEM;
  m->fid.fclass = FI_CLASS_MR;
  m->fid.ops = &g_fake_fid_ops;
  m->key = requested_key;
  *mr = m;
  return 0;
}

static struct fi_ops_mr g_fake_mr_ops = {
    .size = sizeof(struct fi_ops_mr),
    .reg = fake_mr_reg,
};

static struct fid_domain g_fake_domain = {.mr = &g_fake_mr_ops};

/* ---- what the logs say of one range, within a span of the common order --- */
typedef struct {
  unsigned chunks;    /* chunks a population call named */
  unsigned unmaps;    /* unmaps of exactly the range */
  unsigned unmap_seq; /* order of the first */
  unsigned regs;      /* registrations asked for exactly the range */
  unsigned reg_seq;   /* order of the first */
  unsigned asks;      /* move_pages calls that only ask */
  unsigned moves;     /* and that move */
  unsigned asked;     /* pages named by the asking calls */
  unsigned sent;      /* pages named by the moving calls */
  unsigned last_ask;  /* order of the last move_pages call (0: none) */
  unsigned by[THREADS];
} range_t;

/* The logs of [base, base + len) for the calls ordered in (after, before);
 * before 0: no upper end. */
static range_t range_in(uintptr_t base, size_t len, unsigned after,
                        unsigned before) {
  range_t r = {0};
  if (before == 0)
    before = UINT32_MAX;
  for (unsigned i = 0; i < g_npops; i++) {
    const call_t *c = &g_pops[i];
    if (c->addr < base || c->addr >= base + len || c->seq <= after ||
        c->seq >= before)
      continue;
    r.chunks += (unsigned)(c->len / CHUNK);
    if (c->who >= 0 && c->who < THREADS)
      r.by[c->who] += (unsigned)(c->len / CHUNK);
  }
  for (unsigned i = 0; i < g_nunmaps; i++) {
    const call_t *c = &g_unmaps[i];
    if (c->addr != base || c->len != len || c->seq <= after || c->seq >= before)
      continue;
    if (r.unmaps++ == 0)
      r.unmap_seq = c->seq;
  }
  for (unsigned i = 0; i < g_nregs; i++) {
    const call_t *c = &g_regs[i];
    if (c->addr != base || c->len != len || c->seq <= after || c->seq >= before)
      continue;
    if (r.regs++ == 0)
      r.reg_seq = c->seq;
  }
  for (unsigned i = 0; i < g_nasks; i++) {
    const call_t *c = &g_asks[i];
    if (c->addr < base || c->addr >= base + len || c->seq <= after ||
        c->seq >= before)
      continue;
    if (c->move) {
      r.moves++;
      r.sent += (unsigned)c->count;
    } else {
      r.asks++;
      r.asked += (unsigned)c->count;
    }
    r.last_ask = c->seq;
  }
  return r;
}

static range_t range_of(uintptr_t base, size_t len) {
  return range_in(base, len, 0, 0);
}

/* The thread whose population call named the chunk at `base`, or -1. */
static int populator_of(uintptr_t base) {
  for (unsigned i = g_npops; i-- > 0;) {
    if (base >= g_pops[i].addr && base < g_pops[i].addr + g_pops[i].len)
      return g_pops[i].who;
  }
  return -1;
}

/* Whether every chunk of [base, base + len) was asked about once, by the
 * thread that populated it and by no other, each of its pages sent home
 * being asked about once more. */
static bool chunks_settled_by_populator(uintptr_t base, size_t len,
                                        bool by_populator) {
  for (uintptr_t a = base; a < base + len; a += CHUNK) {
    const chunk_t *c = NULL;
    for (unsigned k = 0; k < g_nchunks && c == NULL; k++)
      c = g_chunks[k].base == a ? &g_chunks[k] : NULL;
    if (c == NULL || c->mixed || c->asked != PAGES(CHUNK) + c->sent ||
        (by_populator && c->who != populator_of(a)))
      return false;
  }
  return true;
}

/* The nth logged policy that prefers `node` alone, or NULL. */
static const regpool_sim_mbind_t *preference_for(int node, unsigned nth) {
  for (unsigned i = 0; i < regpool_sim_nmbinds; i++) {
    const regpool_sim_mbind_t *r = &regpool_sim_mbinds[i];
    if (r->mode == REGPOOL_SIM_MPOL_PREFERRED && r->mask == 1ul << node &&
        nth-- == 0)
      return r;
  }
  return NULL;
}

static unsigned move_calls(void) {
  return atomic_load_explicit(&regpool_sim_move_calls, memory_order_relaxed);
}

static unsigned reads_of(int node) {
  return atomic_load_explicit(&regpool_sim_reads_of[node],
                              memory_order_relaxed);
}

/* ---- the pool's state ---------------------------------------------------- */
/* The live arena slabs placed on `node` (-1: by the kernel). */
static unsigned arenas_of(int node) {
  unsigned n = 0;
  size_t len = atomic_load_explicit(&g_slab_count, memory_order_relaxed);
  for (size_t i = 0; i < len; i++)
    n += !g_slabs[i].is_direct && g_slabs[i].mr.numa_node == node ? 1u : 0u;
  return n;
}

static size_t table_length(void) {
  return atomic_load_explicit(&g_slab_count, memory_order_relaxed);
}

/* The file cache `node` showed and did not give, in MiB. */
static size_t floor_mb(int node) {
  return atomic_load_explicit(&g_node_reclaim_floor[node],
                              memory_order_relaxed) /
         MIB;
}

/* ---- where the model's pages are ----------------------------------------- */
/* Of the mappings placed on `node` and not unmapped: the pages on it, those
 * elsewhere or on no node; and the pages moving calls brought to it, whatever
 * became of their mapping. */
typedef struct {
  unsigned on, moved, stray;
} settled_t;

static settled_t settled(int node) {
  settled_t s = {0};
  for (unsigned k = 0; k < regpool_sim_nranges; k++) {
    const regpool_sim_range_t *g = &regpool_sim_ranges[k];
    if (g->home != node)
      continue;
    for (size_t i = 0; i < g->pages; i++) {
      if (g->at[i] == 0)
        continue; /* not touched, or unmapped */
      if (regpool_sim_node_at(g, i) == node)
        s.on++;
      else
        s.stray++;
    }
  }
  for (unsigned i = 0; i < regpool_sim_nmoves; i++)
    s.moved +=
        regpool_sim_moves[i].target == node ? regpool_sim_moves[i].moved : 0u;
  return s;
}

/* Whether since `was` exactly `home` pages of `node`'s mappings landed on
 * it, `moved` were moved to it and `stray` are elsewhere. */
static bool settled_by(int node, settled_t was, unsigned home, unsigned moved,
                       unsigned stray) {
  settled_t s = settled(node);
  return s.on - was.on == home + moved && s.moved - was.moved == moved &&
         s.stray - was.stray == stray;
}

static const settled_t g_none;

/* ---- what the pool prints to stderr -------------------------------------- */
static int g_saved_err = -1, g_err_fd = -1;

static void capture_begin(void) {
  fflush(stderr);
  g_saved_err = dup(2);
  g_err_fd = memfd_create("regpool_settle_stderr", 0);
  if (g_saved_err < 0 || g_err_fd < 0 || dup2(g_err_fd, 2) < 0)
    ABANDON("could not capture stderr");
}

static char g_printed[1 << 16];

/* Ends the capture; what was printed goes on to stderr. */
static void capture_end(void) {
  fflush(stderr);
  dup2(g_saved_err, 2);
  close(g_saved_err);
  ssize_t n = pread(g_err_fd, g_printed, sizeof g_printed - 1, 0);
  close(g_err_fd);
  g_printed[n > 0 ? n : 0] = '\0';
  fputs(g_printed, stderr);
}

/* How many times the last capture holds `text`. */
static unsigned printed(const char *text) {
  unsigned hits = 0;
  for (const char *p = g_printed; (p = strstr(p, text)) != NULL;
       p += strlen(text))
    hits++;
  return hits;
}

/* ---- legs ---------------------------------------------------------------- */
/* Few free pages, and a cache the kernel keeps on both of its lists. */
static void cache_heavy(int node) {
  regpool_sim_set_node_free(node, SHORT_FREE);
  regpool_sim_set_node_file(node, AMPLE_CACHE / 4 * 3, AMPLE_CACHE / 4, 0, 0);
}

static void full(int node) {
  regpool_sim_set_node_free(node, SHORT_FREE);
  regpool_sim_set_node_file(node, 0, 0, 0, 0);
}

/* A declared machine of two roomy nodes, the calling thread on node 0. */
static void declare(void) {
  regpool_sim_declare(2, REGPOOL_SIM_FREE);
  regpool_sim_set_machine_available(MACHINE);
  regpool_sim_set_node_free(0, ROOMY);
  regpool_sim_set_node_free(1, ROOMY);
  regpool_sim_set_thread_node(0);
  regpool_sim_move_pages_hook = move_hook;
  regpool_sim_move_pages_enter = move_enter;
  logs_reset();
}

static void init(const char *leg) {
  arts_regpool_set_topology(2, 0, 0, NULL);
  if (!arts_regpool_init(&g_fake_domain, NULL, SLAB_BYTES, 2))
    ABANDON("%s: init failed", leg);
}

/* `stray`: the pages the pool found away from their node, or on none, and left
 * so; `untold`: the pages moved whose place the kernel then refused to say. */
static void finish_counted(const char *leg, size_t stray, size_t untold) {
  size_t moved = 0;
  for (unsigned i = 0; i < regpool_sim_nmoves; i++)
    moved += regpool_sim_moves[i].moved;
  moved += regpool_sim_came_home; /* emptied by a move, and home since */
  moved -= untold;
  CHECK(pool_moved() == moved * g_page && pool_stray() == stray * g_page,
        "%s: %llu bytes counted as moved and %llu as stray, expected those of "
        "the %zu pages the model moved and of %zu",
        leg, (unsigned long long)pool_moved(), (unsigned long long)pool_stray(),
        moved, stray);
  CHECK(regpool_sim_all_policies_ok(),
        "%s: a policy was set with bad arguments, on resident pages, or one "
        "that confines its range",
        leg);
  CHECK(regpool_sim_all_moves_ok(),
        "%s: a move_pages call named a page not resident, of no range with "
        "one node, sent to another node than its range's, or sent though it "
        "was home, or carried bad arguments",
        leg);
  CHECK(!g_log_full, "%s: a call log overflowed", leg);
  arts_regpool_cleanup();
}

static void finish(const char *leg) {
  finish_counted(leg, regpool_sim_off_home + regpool_sim_unbacked, 0);
}

/* Where a block allocated by the calling thread lands; the block is kept. */
static const arts_regpool_mr_t *block(const char *leg) {
  void *p = arts_regpool_alloc_aligned(BLOCK, 64);
  const arts_regpool_mr_t *m = arts_regpool_lookup(p);
  if (p == NULL || m == NULL)
    ABANDON("%s: a block escaped every registered slab", leg);
  memset(p, 0x5a, BLOCK);
  return m;
}

/* A range that was registered whole, once, never unmapped, with every
 * move_pages call that names it before the registration. */
static void check_kept(const char *leg, uintptr_t base, size_t len) {
  range_t r = range_of(base, len);
  CHECK(r.regs == 1 && r.unmaps == 0,
        "%s: the range was registered %u times and unmapped %u times, "
        "expected once and never",
        leg, r.regs, r.unmaps);
  CHECK(r.last_ask < r.reg_seq,
        "%s: a move_pages call named the range after its registration", leg);
}

/* A settle of one whole range every stray of which went home at the first
 * try: each chunk asked about once by one thread, its strays sent home and
 * asked about once more; a moving call for no batch that had no stray. */
static void check_settled(const char *leg, uintptr_t base, size_t len,
                          unsigned strays, bool by_populator) {
  range_t r = range_of(base, len);
  unsigned batches = (PAGES(len) + BATCH_PAGES - 1) / BATCH_PAGES;
  check_kept(leg, base, len);
  CHECK(r.asked == PAGES(len) + r.sent && r.sent == strays,
        "%s: %u pages asked about and %u sent home, expected each of %u "
        "asked about once and %u sent home and asked about again",
        leg, r.asked, r.sent, PAGES(len), strays);
  /* A thread's last batch may be short, so several threads make a few
   * more batches than the range's length gives. */
  CHECK(r.moves <= batches + THREADS && (r.moves != 0) == (strays != 0),
        "%s: %u moving calls for %u batches and %u strays", leg, r.moves,
        batches, strays);
  CHECK(chunks_settled_by_populator(base, len, by_populator),
        "%s: a chunk was not asked about exactly once, by the one thread "
        "that populated it, with each page sent home asked about once more",
        leg);
}

typedef enum { AT_HEAD, AT_TAIL, SPREAD, ACROSS_A_BATCH } shape_t;

/* Declare the strays of the next slab of `bytes`; returns how many. */
static unsigned strays_in(shape_t shape, size_t bytes) {
  switch (shape) {
  case AT_HEAD:
    regpool_sim_stray_pattern(0, 1, STRAYS);
    return STRAYS;
  case AT_TAIL:
    regpool_sim_stray_pattern(PAGES(bytes) - STRAYS, 1, STRAYS);
    return STRAYS;
  case SPREAD:
    regpool_sim_stray_pattern(100, 3, 2500);
    return 2500;
  default:
    regpool_sim_stray_pattern(BATCH_PAGES - 10, 1, 20);
    return 20;
  }
}

static void leg_moved(shape_t shape) {
  static const char *const names[] = {"moved(head)", "moved(tail)",
                                      "moved(spread)", "moved(across a batch)"};
  const char *leg = names[shape];
  declare();
  cache_heavy(0);
  unsigned strays = strays_in(shape, SLAB_BYTES);
  init(leg);

  const regpool_sim_mbind_t *p = preference_for(0, 0);
  CHECK(p != NULL && p->len == SLAB_BYTES && preference_for(0, 1) == NULL,
        "%s: node 0's slab is not one whole preference for node 0", leg);
  if (p != NULL) {
    range_t r = range_of(p->base, p->len);
    CHECK(r.chunks == SLAB_BYTES / CHUNK,
          "%s: %u chunks populated, expected "
          "%zu",
          leg, r.chunks, SLAB_BYTES / CHUNK);
    check_settled(leg, p->base, p->len, strays, true);
    const arts_regpool_mr_t *m = block(leg);
    CHECK((uintptr_t)m->base == p->base && m->len == p->len &&
              m->numa_node == 0 && m->mr != NULL,
          "%s: a block of node 0's thread did not come from the registered "
          "slab on node 0 (node %d)",
          leg, m->numa_node);
  }
  CHECK(settled_by(0, g_none, PAGES(SLAB_BYTES) - strays, strays, 0),
        "%s: %u pages did not land home with %u moved there", leg,
        PAGES(SLAB_BYTES) - strays, strays);
  CHECK(regpool_sim_off_home == 0 && regpool_sim_off_home_max <= BATCH_PAGES,
        "%s: %zu pages are away from their node, and at most %zu were at "
        "once, expected none and a batch",
        leg, regpool_sim_off_home, regpool_sim_off_home_max);
  CHECK(pool_node_fulls() == 0 && arenas_of(0) == 1 && table_length() == 1 &&
            arenas_of(-1) == 0,
        "%s: the table does not hold node 0's one slab and nothing else", leg);
  /* The init's node order and the sizing's reading: the settle reads no
   * node. */
  CHECK(reads_of(0) == 2, "%s: node 0 was read %u times, expected 2", leg,
        reads_of(0));
  finish(leg);
}

typedef enum {
  BUSY_ONCE,     /* pages in use once, each ending the call that meets it */
  BUSY_PAGES,    /* pages in use once, the call going on past them */
  STUCK,         /* two pages that never move */
  SHORT,         /* the node takes all but a few of the last strays */
  NOTHING,       /* the node takes no page */
  TRICKLE,       /* the node takes one page a call */
  NOTHING_QUIET, /* the node takes no page and the calls report no error */
  TRICKLE_QUIET, /* the node takes a chunk a batch, the calls report none */
} obstacle_t;

static void leg_obstacle(obstacle_t what) {
  static const char *const names[] = {"busy",
                                      "busy(pages)",
                                      "stuck",
                                      "short",
                                      "nothing",
                                      "trickle",
                                      "nothing(no error)",
                                      "trickle(no error)"};
  const char *leg = names[what];
  unsigned pages = 0, moved = 0, stray = 0, moves = 0;
  declare();
  cache_heavy(0);
  pages = PAGES(SLAB_BYTES);
  switch (what) {
  case BUSY_ONCE:
    /* Strays in every batch, every 300th in use the first time a call
     * meets it, which ends that call: two in each batch, so three calls
     * a batch. */
    regpool_sim_stray_pattern(100, 3, 2500);
    regpool_sim_busy(0, 0, 0, 300, false, true);
    moved = 2500;
    moves = 12;
    break;
  case BUSY_PAGES:
    /* The same pages, a call going on past them: two calls a batch. */
    regpool_sim_stray_pattern(100, 3, 2500);
    regpool_sim_busy(0, 0, 0, 300, false, false);
    moved = 2500;
    moves = 8;
    break;
  case STUCK:
    /* The first batch's 400th and 800th strays never move: one call moves
     * every other page, and the next changes nothing. */
    regpool_sim_stray_pattern(0, 1, STRAYS);
    regpool_sim_busy(0, 0, 0, 400, true, false);
    moved = STRAYS - 2;
    stray = 2;
    moves = 2;
    break;
  case SHORT:
    /* The node takes all but LEFT of the strays at the slab's tail, and the
     * next call changes nothing. */
    regpool_sim_stray_pattern(pages - STRAYS, 1, STRAYS);
    regpool_sim_set_node_pages(0, SIZE_MAX, pages - LEFT);
    moved = STRAYS - LEFT;
    stray = LEFT;
    moves = 2;
    break;
  case NOTHING:
  case NOTHING_QUIET:
    /* Every first touch lands elsewhere and the node takes no page: a call in
     * each of two batches. */
    regpool_sim_set_node_pages(0, 0, 0);
    if (what == NOTHING_QUIET)
      regpool_sim_full_form(REGPOOL_SIM_FULL_QUIET);
    stray = pages;
    moves = 2;
    break;
  case TRICKLE:
    /* Every first touch lands elsewhere and a call moves one page before
     * it fails for want of memory: the calls of two batches. */
    regpool_sim_set_node_pages(0, 0, SIZE_MAX);
    regpool_sim_move_quota(1, 0);
    moved = 2 * REGPOOL_SETTLE_PASSES;
    stray = pages - moved;
    moves = moved;
    break;
  default:
    /* Every first touch lands elsewhere and the node takes one chunk of
     * each batch, no call reporting an error: a call that moves the chunk
     * and one that moves nothing.  The batch moved fewer pages than it
     * left, and two such batches end the slab's moves. */
    regpool_sim_set_node_pages(0, 0, SIZE_MAX);
    regpool_sim_move_quota(PAGES(CHUNK), 2);
    regpool_sim_full_form(REGPOOL_SIM_FULL_QUIET);
    moved = 2 * PAGES(CHUNK);
    stray = pages - 2 * PAGES(CHUNK);
    moves = 2 * 2;
    break;
  }
  init(leg);

  const regpool_sim_mbind_t *p = preference_for(0, 0);
  CHECK(p != NULL && p->len == SLAB_BYTES,
        "%s: node 0's slab is not a preference for node 0", leg);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  settled_t s = settled(0);
  const arts_regpool_mr_t *m = block(leg);
  CHECK((uintptr_t)m->base == p->base && m->numa_node == 0,
        "%s: a block of node 0's thread did not come from the slab", leg);
  CHECK(pool_node_fulls() == 0 && arenas_of(0) == 1,
        "%s: node 0 was declined or holds no slab", leg);
  CHECK(s.on + s.stray == pages,
        "%s: %u pages of the slab have a place, expected its %u", leg,
        s.on + s.stray, pages);
  CHECK(s.moved == moved && s.stray == stray,
        "%s: %u pages moved and %u left, expected %u and %u", leg, s.moved,
        s.stray, moved, stray);
  CHECK(r.moves == moves && r.asked == pages + r.sent,
        "%s: %u moving calls, expected %u, with every page asked about once "
        "and again after each call that named it",
        leg, r.moves, moves);
  /* Only a mapping whose moves were stopped is remembered against the
   * node's file cache. */
  bool stopped =
      what != BUSY_ONCE && what != BUSY_PAGES && what != STUCK && what != SHORT;
  CHECK((floor_mb(0) != 0) == stopped,
        "%s: %zu MiB of file cache are remembered as not given", leg,
        floor_mb(0));
  finish(leg);
}

/* A slab none of whose pages can be moved, every call giving up at the
 * first page it is sent: a batch ends at that call, and two such batches in a
 * row end the moves. */
static void leg_all_stuck(void) {
  const char *leg = "all_stuck";
  declare();
  init(leg);
  cache_heavy(0);
  regpool_sim_set_node_pages(0, regpool_sim_held[0], SIZE_MAX);
  regpool_sim_busy(1, SIZE_MAX / 2, 0, 0, true, true);
  settled_t was = settled(0);
  CHECK(arts_regpool_grow(0), "%s: node 0's second slab was not mapped", leg);
  const regpool_sim_mbind_t *p = preference_for(0, 1);
  if (p == NULL || p->len != NEXT_BYTES)
    ABANDON("%s: no second slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  /* Two batches, a call each; the other six are asked about and no more. */
  CHECK(r.moves == 2, "%s: %u moving calls, expected 2", leg, r.moves);
  CHECK(r.asks == NEXT_BYTES / CHUNK / BATCH_CHUNKS + r.moves,
        "%s: %u asking calls, expected one a batch and one after each move",
        leg, r.asks);
  CHECK(settled_by(0, was, 0, 0, PAGES(NEXT_BYTES)),
        "%s: a page is not where it landed", leg);
  CHECK(floor_mb(0) != 0,
        "%s: the cache of a node that gave a slab nothing is still its room",
        leg);
  finish(leg);
}

/* A slab with one stray a batch, every second of which never moves: no two
 * batches in a row end short, so every batch tries. */
static void leg_short_reset(void) {
  const char *leg = "all_stuck(some)";
  declare();
  init(leg);
  cache_heavy(0);
  regpool_sim_stray_pattern(0, BATCH_PAGES, 8);
  regpool_sim_busy(0, 0, 0, 2, true, false);
  settled_t was = settled(0);
  CHECK(arts_regpool_grow(0), "%s: node 0's second slab was not mapped", leg);
  const regpool_sim_mbind_t *p = preference_for(0, 1);
  if (p == NULL || p->len != NEXT_BYTES)
    ABANDON("%s: no second slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  CHECK(r.moves == 8 && settled_by(0, was, PAGES(NEXT_BYTES) - 8, 4, 4),
        "%s: %u moving calls, expected one for each of the 8 batches, with 4 "
        "pages moved and 4 left",
        leg, r.moves);
  CHECK(floor_mb(0) == 0,
        "%s: single pages that stayed were taken for the node not giving", leg);
  finish(leg);
}

/* A node that stops giving while a slab's pages are moved to it, in each
 * form a moving call can put that: the moves of the slab stop within the
 * bound, the file cache the node still shows is not room any more, and only
 * what it shows beyond that is. */
static void leg_floor(int form) {
  static const char *const names[] = {"floor(ENOMEM)", "floor(a count)",
                                      "floor(no error)"};
  const char *leg = names[form];
  const size_t cache = AMPLE_CACHE;
  const unsigned pages = PAGES(SLAB_BYTES);
  declare();
  /* A machine on which a slab's floor is the base slab. */
  regpool_sim_set_machine_available(GIB);
  regpool_sim_set_node_free(0, SHORT_FREE);
  regpool_sim_set_node_file(0, cache / 2, cache / 2, 0, 0);
  /* Every first touch lands elsewhere.  The node takes two batches and
   * then nothing; or, in the form that reports no error, ten pages a call
   * from the start. */
  bool quiet = form == REGPOOL_SIM_FULL_QUIET;
  regpool_sim_set_node_pages(0, 0, quiet ? SIZE_MAX : 2 * BATCH_PAGES);
  if (quiet)
    regpool_sim_move_quota(10, 0);
  regpool_sim_full_form(form);
  capture_begin();
  init(leg);
  const regpool_sim_mbind_t *first = preference_for(0, 0);
  if (first == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(first->base, first->len);
  check_kept(leg, first->base, first->len);
  /* The two batches the node took, and a call in each of the two that moved
   * nothing.  Or the four calls of each of the first two batches, every one
   * of which moved a few pages of very many. */
  unsigned moved = quiet ? 2 * 4 * 10 : 2 * BATCH_PAGES;
  unsigned moves = quiet ? 8 : 4;
  CHECK(settled_by(0, g_none, 0, moved, pages - moved) && arenas_of(0) == 1,
        "%s: node 0's slab did not end with %u pages moved and the rest "
        "left",
        leg, moved);
  CHECK(r.moves == moves, "%s: %u moving calls, expected %u", leg, r.moves,
        moves);
  CHECK(floor_mb(0) == cache / 2 / MIB,
        "%s: %zu MiB of file cache are remembered as not given, "
        "expected the %zu MiB it still showed",
        leg, floor_mb(0), cache / 2 / MIB);

  /* The same reading: none of the cache is room, and the node is full. */
  unsigned before = move_calls();
  CHECK(!arts_regpool_grow(0) && pool_node_fulls() == 1 && arenas_of(0) == 1 &&
            move_calls() == before,
        "%s: node 0 was given a slab on the room of a cache it did not give",
        leg);
  capture_end();
  unsigned warned =
      printed("did not release to an earlier mapping is not counted");
  CHECK(warned == 1,
        "%s: the decline was explained %u times by the cache the node did "
        "not release, expected once",
        leg, warned);

  /* More cache than it failed to give: the excess is room, here for the
   * base slab and not for the next rung, and its pages are moved. */
  size_t excess = 2 * (SHORT_FREE + SLAB_BYTES + SLAB_BYTES / 2);
  regpool_sim_set_node_file(0, cache / 2, cache / 2 + excess, 0, 0);
  regpool_sim_set_node_pages(0, SIZE_MAX, SIZE_MAX);
  regpool_sim_move_quota(0, 0);
  regpool_sim_stray_pattern(0, 1, STRAYS);
  settled_t was = settled(0);
  CHECK(arts_regpool_grow(0) && arenas_of(0) == 2,
        "%s: node 0 got no slab on the cache beyond what it did not give", leg);
  const regpool_sim_mbind_t *p = preference_for(0, 1);
  CHECK(p != NULL && p->len == SLAB_BYTES,
        "%s: the slab is %zu MiB, expected the %zu MiB the excess holds", leg,
        p != NULL ? p->len / MIB : 0, SLAB_BYTES / MIB);
  if (p != NULL)
    check_settled(leg, p->base, p->len, STRAYS, true);
  CHECK(settled_by(0, was, pages - STRAYS, STRAYS, 0),
        "%s: the second slab's strays were not moved: the first slab's stop "
        "outlived it",
        leg);
  finish(leg);
}

/* A mapping whose moves were stopped and which the fabric then refuses gives
 * its memory back: the node's file cache stays room. */
static void leg_floor_given_up(void) {
  const char *leg = "floor(given up)";
  declare();
  cache_heavy(0);
  regpool_sim_set_node_pages(0, 0, 0);
  g_fail_reg_len = SLAB_BYTES;
  init(leg);
  const regpool_sim_mbind_t *p = preference_for(0, 0);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  /* Up to its unmap: another node's slab may take the address after it. */
  range_t all = range_of(p->base, p->len);
  range_t r = range_in(p->base, p->len, 0, all.unmap_seq + 1);
  CHECK(r.moves == 2 && r.regs == 1 && r.unmaps == 1 && arenas_of(0) == 0,
        "%s: node 0's slab was not stopped, refused and unmapped", leg);
  CHECK(arenas_of(1) == 1, "%s: node 1 did not serve instead", leg);
  CHECK(floor_mb(0) == 0,
        "%s: %zu MiB of file cache are remembered as not given to a mapping "
        "that is gone",
        leg, floor_mb(0));
  /* What the pool found stays counted when the mapping is given up. */
  finish_counted(leg, PAGES(SLAB_BYTES), 0);
}

static void leg_interrupted(int err) {
  char leg[48];
  snprintf(leg, sizeof leg, "interrupted(%s)", strerror(err));
  declare();
  cache_heavy(0);
  regpool_sim_stray_pattern(0, 1, STRAYS);
  regpool_sim_move_error(err);
  init(leg);
  const regpool_sim_mbind_t *p = preference_for(0, 0);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  CHECK(r.moves == 1 && r.sent == STRAYS,
        "%s: %u moving calls naming %u pages, expected the one that failed, "
        "over %u",
        leg, r.moves, r.sent, STRAYS);
  CHECK(settled_by(0, g_none, PAGES(SLAB_BYTES) - STRAYS, 0, STRAYS) &&
            floor_mb(0) == 0,
        "%s: one batch left as it was stopped the slab's moves", leg);
  /* No refusal was remembered: the node's cache is still room, and its next
   * slab is settled. */
  unsigned before = move_calls();
  CHECK(arts_regpool_grow(0) && arenas_of(0) == 2 && move_calls() > before,
        "%s: node 0's next slab was not mapped and asked about", leg);
  finish(leg);
}

typedef enum {
  SPLIT_GIVES, /* every huge page is split, its parts land elsewhere and move */
  SPLIT_HOME,  /* they land on the node when populated again */
  SPLIT_KEEPS, /* they land elsewhere and the node takes no page */
  NONE_HOME,   /* no node from the first touch, then the node */
  NONE_STAYS,  /* and no node after that either */
} no_node_t;

/* Pages the kernel reports on no node, in every batch. */
static void leg_no_node(no_node_t what) {
  static const char *const names[] = {
      "no_node(split, given)", "no_node(split, home at once)",
      "no_node(split, not given)", "no_node(at touch)", "no_node(for good)"};
  const char *leg = names[what];
  const unsigned pages = PAGES(SLAB_BYTES);
  const unsigned batches = pages / BATCH_PAGES;
  bool split = what <= SPLIT_KEEPS;
  declare();
  cache_heavy(0);
  if (split) {
    regpool_sim_set_node_pages(0, 0, what == SPLIT_KEEPS ? 0 : SIZE_MAX);
    regpool_sim_split(SLAB_BYTES / CHUNK);
  } else {
    regpool_sim_touch_none(pages);
  }
  if (what == SPLIT_HOME || what == NONE_HOME)
    regpool_sim_refill_lands(REGPOOL_SIM_REFILL_HOME);
  else if (what == NONE_STAYS)
    regpool_sim_refill_lands(REGPOOL_SIM_REFILL_NONE);
  capture_begin();
  init(leg);
  const regpool_sim_mbind_t *p = preference_for(0, 0);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  /* A split leaves a chunk its first page.  On the node that keeps its memory
   * two batches make the call that splits and one more; the others are asked
   * about once and are strays from the start. */
  unsigned emptied = pages - SLAB_BYTES / CHUNK;
  unsigned moves = what == SPLIT_GIVES   ? 2 * batches
                   : what == SPLIT_HOME  ? batches
                   : what == SPLIT_KEEPS ? 2 * 2
                                         : 0;
  unsigned refills = what == SPLIT_KEEPS ? 2 * emptied / batches
                     : split             ? emptied
                                         : pages;
  CHECK(r.moves == moves && regpool_sim_refills == refills,
        "%s: %u moving calls and %zu pages populated again, expected %u and "
        "%u",
        leg, r.moves, regpool_sim_refills, moves, refills);
  settled_t s = settled(0);
  unsigned home = what == SPLIT_KEEPS || what == NONE_STAYS ? 0 : pages;
  CHECK(s.on == home && s.stray == pages - home &&
            regpool_sim_unbacked == (what == NONE_STAYS ? pages : 0),
        "%s: %u pages are on the node, %u are not and %zu are on none, "
        "expected %u on it",
        leg, s.on, s.stray, regpool_sim_unbacked, home);
  /* Only the node that kept its memory is held to it. */
  regpool_sim_set_node_pages(0, SIZE_MAX, SIZE_MAX);
  bool grew = arts_regpool_grow(0);
  capture_end();
  bool kept = what == SPLIT_KEEPS;
  CHECK(grew == !kept && (floor_mb(0) != 0) == kept &&
            printed("did not release to an earlier mapping is not counted") ==
                (kept ? 1 : 0),
        "%s: node 0's file cache is %s room for its next slab", leg,
        kept ? "still" : "no");
  finish(leg);
}

static void leg_no_room(bool dirty) {
  const char *leg = dirty ? "no_room(dirty)" : "no_room(short)";
  declare();
  regpool_sim_set_node_free(0, SHORT_FREE);
  if (dirty)
    regpool_sim_set_node_file(0, AMPLE_CACHE / 2, AMPLE_CACHE / 2,
                              AMPLE_CACHE / 2, AMPLE_CACHE / 2);
  else
    regpool_sim_set_node_file(0, SHORT_CACHE / 2, SHORT_CACHE / 2, 0, 0);
  init(leg);
  CHECK(preference_for(0, 0) == NULL, "%s: a slab was placed on node 0", leg);
  CHECK(pool_node_fulls() == 1 && arenas_of(0) == 0 &&
            settled_by(0, g_none, 0, 0, 0),
        "%s: node 0 was not declined once, with nothing placed or settled on "
        "it",
        leg);
  const regpool_sim_mbind_t *p = preference_for(1, 0);
  CHECK(p != NULL && arenas_of(1) == 1 && table_length() == 1 &&
            arenas_of(-1) == 0,
        "%s: the slab was not placed on node 1", leg);
  if (p != NULL)
    check_settled(leg, p->base, p->len, 0, true);
  CHECK(settled_by(1, g_none, PAGES(SLAB_BYTES), 0, 0),
        "%s: node 1's slab is not wholly home", leg);
  const arts_regpool_mr_t *m = block(leg);
  CHECK(m->numa_node == 1, "%s: a block landed on node %d, expected 1", leg,
        m->numa_node);
  finish(leg);
}

typedef enum { MOVES, ASKING_TOO, RECHECK_TOO } refused_t;

/* `err` refuses the moving calls once `after` of them were served, and the
 * asking ones too from the next batch on, or from the question that follows
 * the last served move. */
static void leg_refused(int err, refused_t what, unsigned after) {
  char leg[80];
  snprintf(leg, sizeof leg, "refused(%s%s%s)", strerror(err),
           what == MOVES        ? ""
           : what == ASKING_TOO ? ", asking too"
                                : ", asking after a move too",
           after ? ", in a later batch" : "");
  declare();
  cache_heavy(0);
  /* A stray in every batch. */
  regpool_sim_stray_pattern(100, 3, 2500);
  regpool_sim_refuse_move_pages(err, what != MOVES, after);
  if (what == RECHECK_TOO)
    regpool_sim_refuse_recheck();
  capture_begin();
  init(leg);
  capture_end();
  /* The slab fits and is used: nothing here is for a warning. */
  unsigned told = printed("does not report or move pages");
  CHECK(told == 1 && printed("WARN") == 0,
        "%s: the refusal was told %u times, expected once, with %u warnings, "
        "expected none",
        leg, told, printed("WARN"));

  const regpool_sim_mbind_t *p = preference_for(0, 0);
  CHECK(p != NULL && p->len == SLAB_BYTES,
        "%s: node 0's slab is not a preference for node 0", leg);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  check_kept(leg, p->base, p->len);
  /* The strays of the slab's four batches, as the pattern lays them. */
  static const unsigned in_batch[] = {650, 682, 683, 485};
  unsigned moved = 0;
  for (unsigned b = 0; b < after; b++)
    moved += in_batch[b];
  /* The batches before the refusal were moved, and no page after them:
   * nothing is asked after it. */
  unsigned stray = 2500 - moved;
  unsigned moves = after + (what == MOVES ? 1u : 0u);
  unsigned asks = 2 * after + (what == RECHECK_TOO ? 0u : 1u);
  CHECK(r.moves == moves && r.asks == asks,
        "%s: %u moving and %u asking calls, expected %u and %u: nothing "
        "after the refusal",
        leg, r.moves, r.asks, moves, asks);
  CHECK(settled_by(0, g_none, PAGES(SLAB_BYTES) - 2500, moved, stray),
        "%s: not %u pages were moved and %u left", leg, moved, stray);
  const arts_regpool_mr_t *m = block(leg);
  CHECK((uintptr_t)m->base == p->base && m->numa_node == 0,
        "%s: a block of node 0's thread did not come from the slab", leg);
  CHECK(pool_node_fulls() == 0 && arenas_of(0) == 1,
        "%s: node 0 was declined or holds no slab", leg);

  /* No node's cache is room any more, and nothing is asked. */
  capture_begin();
  unsigned before = move_calls();
  CHECK(!arts_regpool_grow(0) && pool_node_fulls() == 1 && arenas_of(0) == 1 &&
            preference_for(0, 1) == NULL,
        "%s: node 0 was given another slab on the room of a cache nothing "
        "moves pages into",
        leg);
  CHECK(arts_regpool_grow(1) && arenas_of(1) == 1,
        "%s: node 1's slab was not mapped on its free pages", leg);
  cache_heavy(1);
  CHECK(!arts_regpool_grow(1) && arenas_of(1) == 1,
        "%s: node 1 was given a slab on the room of its cache", leg);
  CHECK(move_calls() == before, "%s: the kernel was asked again (%u calls)",
        leg, move_calls() - before);
  capture_end();
  CHECK(printed("none of it counted: the kernel does not move pages") == 2 &&
            printed("WARN") == 2,
        "%s: %u declines were explained by the refusal in %u warnings, "
        "expected 2 of each",
        leg, printed("none of it counted: the kernel does not move pages"),
        printed("WARN"));
  /* The batch that met the refusal at a moving call was asked about. */
  finish_counted(leg, what == MOVES ? in_batch[after] : 0,
                 what == RECHECK_TOO ? in_batch[after - 1] : 0);
}

static void leg_home(void) {
  const char *leg = "home";
  declare();
  regpool_sim_set_node_file(0, AMPLE_CACHE, AMPLE_CACHE, 0, 0);
  init(leg);
  const regpool_sim_mbind_t *p = preference_for(0, 0);
  CHECK(p != NULL && p->len == SLAB_BYTES,
        "%s: node 0's slab is not a preference for node 0", leg);
  if (p != NULL)
    check_settled(leg, p->base, p->len, 0, true);
  CHECK(move_calls() == SLAB_BYTES / CHUNK / BATCH_CHUNKS,
        "%s: %u move_pages calls, expected one a batch (%zu)", leg,
        move_calls(), SLAB_BYTES / CHUNK / BATCH_CHUNKS);
  CHECK(settled_by(0, g_none, PAGES(SLAB_BYTES), 0, 0),
        "%s: the slab is not wholly home, unmoved", leg);
  CHECK(reads_of(0) == 2, "%s: node 0 was read %u times, expected 2", leg,
        reads_of(0));
  finish(leg);
}

typedef enum { ON_ONE_NODE, ON_ONE_NODE_SHORT, INTERLEAVED, UNPLACED } direct_t;

static void leg_direct(direct_t how) {
  const char *leg = how == ON_ONE_NODE         ? "direct(one node)"
                    : how == ON_ONE_NODE_SHORT ? "direct(short)"
                    : how == INTERLEAVED       ? "direct(interleaved)"
                                               : "direct(unplaced)";
  unsigned left = how == ON_ONE_NODE_SHORT ? LEFT : 0;
  declare();
  init(leg);
  if (how == ON_ONE_NODE || how == ON_ONE_NODE_SHORT) {
    /* No node's free pages take the mapping, so no set to interleave over;
     * its strays are its tail. */
    cache_heavy(0);
    full(1);
    regpool_sim_stray_pattern(PAGES(DIRECT) - STRAYS, 1, STRAYS);
    if (left != 0)
      regpool_sim_set_node_pages(0, SIZE_MAX,
                                 PAGES(SLAB_BYTES) + PAGES(DIRECT) - left);
  } else if (how == UNPLACED) {
    full(0);
    full(1);
  }
  settled_t was = settled(0);
  unsigned before = move_calls();

  void *p = arts_regpool_alloc_aligned(DIRECT, 64);
  const arts_regpool_mr_t *m = arts_regpool_lookup(p);
  if (p == NULL || m == NULL)
    ABANDON("%s: the oversize block escaped every registered slab", leg);
  memset(p, 0x5a, DIRECT);
  uintptr_t base = (uintptr_t)m->base;
  const regpool_sim_mbind_t *pol = regpool_sim_mbind_at(m->base);
  CHECK(m->len == DIRECT, "%s: the mapping is not a range of its own", leg);
  check_kept(leg, base, m->len);

  if (how == ON_ONE_NODE || how == ON_ONE_NODE_SHORT) {
    CHECK(pol != NULL && pol->mode == REGPOOL_SIM_MPOL_PREFERRED &&
              pol->mask == 1ul && m->numa_node == 0,
          "%s: the mapping is not a preference for node 0 (node %d)", leg,
          m->numa_node);
    if (left == 0)
      check_settled(leg, base, m->len, STRAYS, true);
    CHECK(settled_by(0, was, PAGES(DIRECT) - STRAYS, STRAYS - left, left),
          "%s: not %u pages landed home, %u were moved and %u left", leg,
          PAGES(DIRECT) - STRAYS, STRAYS - left, left);
    /* Handed out a second time, the registered range is asked nothing. */
    unsigned asked = regpool_sim_moves_in(m->base, m->len);
    unsigned regs = g_nregs;
    arts_regpool_free(p);
    p = arts_regpool_alloc_aligned(DIRECT, 64);
    CHECK(p == (void *)base && regpool_sim_moves_in(p, DIRECT) == asked &&
              g_nregs == regs,
          "%s: the retired mapping was not handed out again as it was, "
          "unasked and unregistered",
          leg);
  } else {
    if (how == INTERLEAVED)
      CHECK(pol != NULL && pol->mode == REGPOOL_SIM_MPOL_INTERLEAVE &&
                pol->mask == 3ul && m->numa_node == -1,
            "%s: the mapping is not interleaved over both nodes", leg);
    else
      CHECK(pol == NULL && m->numa_node == -1,
            "%s: the mapping carries a policy or a node (node %d)", leg,
            m->numa_node);
    CHECK(move_calls() == before && regpool_sim_moves_in(m->base, m->len) == 0,
          "%s: a mapping with no one node was asked about or moved (%u "
          "calls)",
          leg, move_calls() - before);
  }
  arts_regpool_free(p);
  finish(leg);
}

static pthread_barrier_t g_start;
static bool g_grew[2 * THREADS];

/* A thread of node `arg / THREADS` growing that node. */
static void *grower(void *arg) {
  int i = (int)(intptr_t)arg;
  t_who = i % THREADS;
  regpool_sim_set_thread_node(i / THREADS);
  pthread_barrier_wait(&g_start);
  g_grew[i] = arts_regpool_grow(i / THREADS);
  return NULL;
}

static void grow_with(unsigned threads) {
  pthread_t th[2 * THREADS];
  pthread_barrier_init(&g_start, NULL, threads);
  for (unsigned i = 0; i < threads; i++) {
    if (pthread_create(&th[i], NULL, grower, (void *)(intptr_t)i) != 0)
      ABANDON("pthread_create failed");
  }
  for (unsigned i = 0; i < threads; i++)
    pthread_join(th[i], NULL);
  pthread_barrier_destroy(&g_start);
}

typedef enum {
  HELPERS,
  HELPERS_NOTHING,       /* the node takes no page: ENOMEM */
  HELPERS_NOTHING_QUIET, /* the same, the calls reporting no error */
  HELPERS_ONE_CHUNK,
} helpers_t;

static void leg_helpers(helpers_t how) {
  const char *leg = how == HELPERS                 ? "helpers"
                    : how == HELPERS_NOTHING       ? "helpers(nothing)"
                    : how == HELPERS_NOTHING_QUIET ? "helpers(nothing, quiet)"
                                                   : "helpers(one chunk)";
  bool nothing = how == HELPERS_NOTHING || how == HELPERS_NOTHING_QUIET;
  unsigned threads = how == HELPERS_ONE_CHUNK ? 2 : THREADS;
  /* A stray in every chunk when one thread's batch is a single chunk. */
  unsigned strays =
      how == HELPERS_ONE_CHUNK ? (PAGES(NEXT_BYTES) - 100 + 2) / 3 : 5000;
  declare();
  init(leg);
  cache_heavy(0);
  if (nothing)
    regpool_sim_set_node_pages(0, 0, 0);
  else
    regpool_sim_stray_pattern(100, 3, strays);
  if (how == HELPERS_NOTHING_QUIET)
    regpool_sim_full_form(REGPOOL_SIM_FULL_QUIET);
  settled_t was = settled(0);
  /* Every thread is inside its first chunk before any goes on, so each
   * populates one and none arrives after the grow has ended. */
  atomic_store_explicit(&g_gate_want, threads, memory_order_relaxed);
  g_held_who = how == HELPERS ? 1 : -1;
  g_one_chunk_who = how == HELPERS_ONE_CHUNK ? 1 : -1;
  grow_with(threads);

  const regpool_sim_mbind_t *p = preference_for(0, 1);
  CHECK(p != NULL && p->len == NEXT_BYTES,
        "%s: node 0's second slab is not a preference for node 0", leg);
  if (p == NULL)
    ABANDON("%s: no slab to judge", leg);
  range_t r = range_of(p->base, p->len);
  CHECK(r.chunks == NEXT_BYTES / CHUNK, "%s: %u chunks populated, expected %zu",
        leg, r.chunks, NEXT_BYTES / CHUNK);
  for (unsigned i = 0; i < threads; i++) {
    CHECK(r.by[i] >= 1, "%s: thread %u populated no chunk", leg, i);
    CHECK(g_grew[i], "%s: thread %u's grow reported no slab", leg, i);
  }
  /* A batch of one chunk for the held thread, and so one of three for the
   * other. */
  CHECK(how != HELPERS_ONE_CHUNK || r.by[1] == 1,
        "%s: the held thread populated %u chunks, expected one", leg, r.by[1]);
  CHECK(regpool_sim_off_home_max <= THREADS * BATCH_PAGES || nothing,
        "%s: %zu pages were away from node 0 at once, expected at most a "
        "batch a thread (%u)",
        leg, regpool_sim_off_home_max, THREADS * BATCH_PAGES);
  if (!nothing) {
    check_settled(leg, p->base, p->len, strays, true);
    CHECK(settled_by(0, was, PAGES(NEXT_BYTES) - strays, strays, 0),
          "%s: %u pages did not land home with %u moved there", leg,
          PAGES(NEXT_BYTES) - strays, strays);
    CHECK(how != HELPERS ||
              (atomic_load_explicit(&g_held_done, memory_order_relaxed) &&
               !atomic_load_explicit(&g_held_saw_registration,
                                     memory_order_relaxed)),
          "%s: the slab was registered while a thread had chunks of it "
          "populated and not settled",
          leg);
  } else {
    check_kept(leg, p->base, p->len);
    /* Two batches in a row of one call each stop the moves, and each thread
     * may be inside one more. */
    unsigned bound = THREADS + 1;
    CHECK(r.moves >= 1 && r.moves <= bound,
          "%s: %u fruitless moving calls, expected %u at most", leg, r.moves,
          bound);
    CHECK(settled_by(0, was, 0, 0, PAGES(NEXT_BYTES)),
          "%s: a page is not where it landed", leg);
  }
  CHECK(arenas_of(0) == 2, "%s: the threads mapped more than one slab", leg);
  finish(leg);
}

/* A thread that has joined a round and named no chunk of it yet, held in the
 * allocation of its batch until that slab is finished and the node's next one
 * is open, with chunks left to claim. */
static int g_late_who = -1;
static _Atomic(bool) g_late_in, g_late_go;

static void late_wait(_Atomic(bool) *flag, const char *what) {
  uint64_t end = now_ms() + BOUND_MS;
  while (!atomic_load_explicit(flag, memory_order_relaxed)) {
    if (now_ms() >= end)
      ABANDON("%s", what);
    usleep(200);
  }
}

void *arts_calloc(size_t nmemb, size_t size) {
  void *p = mi_calloc(nmemb, size);
  if (t_who == g_late_who && size == sizeof(regpool_settle_batch_t) &&
      !atomic_load_explicit(&g_late_in, memory_order_relaxed)) {
    atomic_store_explicit(&g_late_in, true, memory_order_relaxed);
    late_wait(&g_late_go, "a late thread was not let go");
  }
  return p;
}

static void *late_joiner(void *arg) {
  (void)arg;
  t_who = 1;
  regpool_sim_set_thread_node(0);
  g_grew[1] = arts_regpool_grow(0);
  return NULL;
}

static void *first_grower(void *arg) {
  (void)arg;
  t_who = 0;
  regpool_sim_set_thread_node(0);
  g_grew[0] = arts_regpool_grow(0) && arts_regpool_grow(0);
  return NULL;
}

static void leg_late(void) {
  const char *leg = "helpers(late)";
  declare();
  init(leg);
  g_late_who = 1;
  g_pops_held = true;
  pthread_t grower_thread, late;
  if (pthread_create(&grower_thread, NULL, first_grower, NULL) != 0)
    ABANDON("pthread_create failed");
  late_wait(&g_pop_in[0], "no slab was begun");
  if (pthread_create(&late, NULL, late_joiner, NULL) != 0)
    ABANDON("pthread_create failed");
  late_wait(&g_late_in, "no thread joined the slab's round");
  atomic_store_explicit(&g_pop_go[0], true, memory_order_relaxed);
  late_wait(&g_pop_in[1], "the next slab was not begun");
  atomic_store_explicit(&g_late_go, true, memory_order_relaxed);
  pthread_join(late, NULL);
  atomic_store_explicit(&g_pop_go[1], true, memory_order_relaxed);
  pthread_join(grower_thread, NULL);
  CHECK(g_grew[0] && g_grew[1] && arenas_of(0) == 3,
        "%s: node 0 does not hold the two slabs made", leg);
  for (unsigned i = 1; i < 3; i++) {
    const regpool_sim_mbind_t *p = preference_for(0, i);
    if (p == NULL)
      ABANDON("%s: no slab to judge", leg);
    range_t r = range_of(p->base, p->len);
    CHECK(r.chunks == p->len / CHUNK && r.by[1] == 0,
          "%s: the late thread populated %u chunks of a slab made without it",
          leg, r.by[1]);
    check_settled(leg, p->base, p->len, 0, true);
  }
  finish(leg);
}

static void leg_two_nodes(void) {
  const char *leg = "two_nodes";
  declare();
  init(leg);
  /* Node 0 has no free page left: every first touch of its next slab lands
   * on node 1, whose room is its own slab and one batch a thread of node
   * 0's besides.  This is the regime of a mapping larger than what its
   * neighbour has to spare: settled only once it is whole it would fill
   * the neighbour, whose own mapping, made at that moment, would end off
   * its node for good; the settle's batch keeps it off the neighbour.  A
   * mapping smaller than the headroom the neighbour's sizing leaves fits
   * beside the neighbour's slab either way. */
  cache_heavy(0);
  regpool_sim_set_node_pages(0, regpool_sim_held[0], SIZE_MAX);
  size_t room = PAGES(SLAB_BYTES) + THREADS * BATCH_PAGES;
  regpool_sim_set_node_pages(1, room, room);
  settled_t was0 = settled(0), was1 = settled(1);
  grow_with(2 * THREADS);

  const regpool_sim_mbind_t *a = preference_for(0, 1);
  const regpool_sim_mbind_t *b = preference_for(1, 0);
  CHECK(a != NULL && a->len == NEXT_BYTES && b != NULL && b->len == SLAB_BYTES,
        "%s: the two slabs were not placed, one on each node", leg);
  if (a == NULL || b == NULL)
    ABANDON("%s: no slabs to judge", leg);
  check_settled(leg, a->base, a->len, PAGES(NEXT_BYTES), false);
  check_settled(leg, b->base, b->len, 0, false);
  CHECK(settled_by(0, was0, 0, PAGES(NEXT_BYTES), 0),
        "%s: node 0's slab was not moved home whole", leg);
  CHECK(settled_by(1, was1, PAGES(SLAB_BYTES), 0, 0),
        "%s: a page of node 1's slab found no room at its first touch: node "
        "0's pages held more of node 1 than a batch a thread",
        leg);
  CHECK(regpool_sim_off_home == 0 &&
            regpool_sim_off_home_max <= THREADS * BATCH_PAGES,
        "%s: %zu pages are away from their node and at most %zu were at "
        "once, expected none and a batch a thread (%u)",
        leg, regpool_sim_off_home, regpool_sim_off_home_max,
        THREADS * BATCH_PAGES);
  finish(leg);
}

typedef enum { AT_A_CHUNK, AT_THE_REGISTRATION, WHILE_SETTLING } given_up_t;

/* A second slab of node 0 whose first round is given up: a chunk fails to
 * populate — also while another thread is inside a move_pages call for the
 * round — or the fabric refuses the registration. */
static void leg_given_up(given_up_t how) {
  const char *leg = how == AT_A_CHUNK            ? "given_up(chunk)"
                    : how == AT_THE_REGISTRATION ? "given_up(registration)"
                                                 : "given_up(while settling)";
  bool at_registration = how == AT_THE_REGISTRATION;
  declare();
  init(leg);
  cache_heavy(0);
  /* A machine on which a slab's floor is the base slab, so that a round
   * given up at the next rung is tried again a step down. */
  regpool_sim_set_machine_available(GIB);
  regpool_sim_stray_pattern(0, 5, 100000);
  settled_t was = settled(0);
  unsigned mark = g_seq;
  if (at_registration)
    g_fail_reg_len = NEXT_BYTES;
  else
    /* The sixth chunk a thread populates: a batch of the round is settled
     * by then.  With two threads the failure waits until the other is
     * inside its first move_pages call, where that one stays until the
     * failure has happened. */
    atomic_store_explicit(
        &g_fail_pop,
        atomic_load_explicit(&g_pop_calls, memory_order_relaxed) + 6,
        memory_order_relaxed);
  if (how == WHILE_SETTLING) {
    g_fail_pop_who = 0;
    g_held_who = 1;
    g_held_until_failure = true;
    grow_with(2);
    CHECK(g_grew[0] && g_grew[1], "%s: node 0 got no slab at all", leg);
    CHECK(atomic_load_explicit(&g_held_done, memory_order_relaxed),
          "%s: no thread was inside move_pages when the chunk failed", leg);
  } else {
    CHECK(arts_regpool_grow(0), "%s: node 0 got no slab at all", leg);
  }

  const regpool_sim_mbind_t *first = preference_for(0, 1);
  const regpool_sim_mbind_t *second = preference_for(0, 2);
  CHECK(first != NULL && first->len == NEXT_BYTES && second != NULL &&
            second->len == SLAB_BYTES,
        "%s: the round given up was not followed by one a step down", leg);
  if (first == NULL || second == NULL)
    ABANDON("%s: no rounds to judge", leg);
  range_t all = range_in(first->base, first->len, mark, 0);
  CHECK(all.unmaps == 1, "%s: the round given up was unmapped %u times", leg,
        all.unmaps);
  /* The round given up, up to its unmap; a range at the same address later
   * is another round's. */
  range_t gone = range_in(first->base, first->len, mark, all.unmap_seq);
  CHECK(gone.regs == (at_registration ? 1u : 0u) &&
            (gone.regs == 0 || gone.last_ask < gone.reg_seq),
        "%s: the round given up was asked about after it was handed to the "
        "fabric",
        leg);
  CHECK(at_registration ? gone.asked == PAGES(NEXT_BYTES) + gone.sent
                        : gone.asks >= 1,
        "%s: the round given up was not settled as far as it was populated",
        leg);
  /* Everything after the unmap is the second round's, on its own range. */
  unsigned strangers = 0;
  for (unsigned i = 0; i < g_nasks; i++)
    strangers += g_asks[i].seq > all.unmap_seq &&
                         (g_asks[i].addr < second->base ||
                          g_asks[i].addr >= second->base + second->len)
                     ? 1u
                     : 0u;
  CHECK(strangers == 0,
        "%s: %u move_pages calls after the unmap named a page outside the "
        "round that followed",
        leg, strangers);
  range_t kept = range_in(second->base, second->len, all.unmap_seq, 0);
  CHECK(kept.regs == 1 && kept.unmaps == 0 && kept.last_ask < kept.reg_seq &&
            kept.asked == PAGES(SLAB_BYTES) + kept.sent && kept.sent != 0,
        "%s: the round that followed was not settled whole and then "
        "registered",
        leg);
  settled_t now = settled(0);
  CHECK(now.on - was.on == PAGES(SLAB_BYTES) && now.stray == was.stray,
        "%s: the round that followed did not end wholly on node 0", leg);
  CHECK(arenas_of(0) == 2 && table_length() == 2,
        "%s: the table does not hold node 0's two slabs", leg);
  finish(leg);
}

/* The only node is `only`: the numbers below it name none. */
static void leg_one_node(int only) {
  const char *leg = only == 0 ? "one_node" : "one_node(numbered)";
  unsigned numbers = (unsigned)only + 1;
  regpool_sim_declare(numbers, REGPOOL_SIM_FREE);
  regpool_sim_set_machine_available(MACHINE);
  regpool_sim_set_node_free(only, SHORT_FREE);
  regpool_sim_set_node_file(only, AMPLE_CACHE, AMPLE_CACHE, 0, 0);
  regpool_sim_set_thread_node(only);
  regpool_sim_move_pages_hook = move_hook;
  regpool_sim_move_pages_enter = move_enter;
  logs_reset();
  arts_regpool_set_topology(numbers, UINT64_C(1) << only, 0, NULL);
  if (!arts_regpool_init(&g_fake_domain, NULL, SLAB_BYTES, numbers))
    ABANDON("%s: init failed", leg);
  const arts_regpool_mr_t *m = block(leg);
  CHECK(m->numa_node == only && m->len == SLAB_BYTES && g_nregs == 1,
        "%s: the node's slab was not mapped and registered for it", leg);
  CHECK(g_npops == SLAB_BYTES / CHUNK,
        "%s: %u population calls, expected one a chunk", leg, g_npops);
  void *p = arts_regpool_alloc_aligned(DIRECT, 64);
  CHECK(p != NULL && g_npops == SLAB_BYTES / CHUNK + 1,
        "%s: the oversize mapping was not populated by one call", leg);
  CHECK(move_calls() == 0,
        "%s: a machine of one node was asked about its pages", leg);
  /* A policy is set by the count of node numbers. */
  CHECK(only != 0 || atomic_load_explicit(&regpool_sim_mbind_calls,
                                          memory_order_relaxed) == 0,
        "%s: a machine of one node was asked for a policy", leg);
  CHECK(pool_moved() == 0 && pool_stray() == 0,
        "%s: a page was counted as moved or stray", leg);
  CHECK(!g_log_full, "%s: a call log overflowed", leg);
  arts_regpool_free(p);
  arts_regpool_cleanup();
}

static void leg_by_writes(void) {
  const char *leg = "by_writes";
  declare();
  cache_heavy(0);
  regpool_sim_stray_pattern(PAGES(SLAB_BYTES) - STRAYS, 1, STRAYS);
  g_no_advice = true;
  init(leg);
  const regpool_sim_mbind_t *p = preference_for(0, 0);
  CHECK(p != NULL && p->len == SLAB_BYTES,
        "%s: node 0's slab is not a preference for node 0", leg);
  if (p != NULL) {
    range_t r = range_of(p->base, p->len);
    CHECK(r.chunks == 0,
          "%s: the slab was populated by the advice the kernel lacks", leg);
    check_settled(leg, p->base, p->len, STRAYS, false);
  }
  CHECK(settled_by(0, g_none, PAGES(SLAB_BYTES) - STRAYS, STRAYS, 0),
        "%s: %u pages did not land home with %u moved there", leg,
        PAGES(SLAB_BYTES) - STRAYS, STRAYS);
  finish(leg);
}

/* Every leg, in the order they run. */
#define LEGS(X)                                                                \
  X(leg_moved(AT_HEAD))                                                        \
  X(leg_moved(AT_TAIL))                                                        \
  X(leg_moved(SPREAD))                                                         \
  X(leg_moved(ACROSS_A_BATCH))                                                 \
  X(leg_obstacle(BUSY_ONCE))                                                   \
  X(leg_obstacle(BUSY_PAGES))                                                  \
  X(leg_obstacle(STUCK))                                                       \
  X(leg_obstacle(SHORT))                                                       \
  X(leg_obstacle(NOTHING))                                                     \
  X(leg_obstacle(TRICKLE))                                                     \
  X(leg_obstacle(NOTHING_QUIET))                                               \
  X(leg_obstacle(TRICKLE_QUIET))                                               \
  X(leg_all_stuck())                                                           \
  X(leg_short_reset())                                                         \
  X(leg_floor(REGPOOL_SIM_FULL_ENOMEM))                                        \
  X(leg_floor(REGPOOL_SIM_FULL_COUNT))                                         \
  X(leg_floor(REGPOOL_SIM_FULL_QUIET))                                         \
  X(leg_floor_given_up())                                                      \
  X(leg_interrupted(EBUSY))                                                    \
  X(leg_interrupted(EAGAIN))                                                   \
  X(leg_interrupted(EINTR))                                                    \
  X(leg_no_node(SPLIT_GIVES))                                                  \
  X(leg_no_node(SPLIT_HOME))                                                   \
  X(leg_no_node(SPLIT_KEEPS))                                                  \
  X(leg_no_node(NONE_HOME))                                                    \
  X(leg_no_node(NONE_STAYS))                                                   \
  X(leg_no_room(false))                                                        \
  X(leg_no_room(true))                                                         \
  X(leg_refused(EPERM, MOVES, 0))                                              \
  X(leg_refused(EACCES, MOVES, 0))                                             \
  X(leg_refused(ENOSYS, ASKING_TOO, 0))                                        \
  X(leg_refused(EPERM, MOVES, 2))                                              \
  X(leg_refused(ENOSYS, ASKING_TOO, 2))                                        \
  X(leg_refused(ENOSYS, RECHECK_TOO, 2))                                       \
  X(leg_home())                                                                \
  X(leg_direct(ON_ONE_NODE))                                                   \
  X(leg_direct(ON_ONE_NODE_SHORT))                                             \
  X(leg_direct(INTERLEAVED))                                                   \
  X(leg_direct(UNPLACED))                                                      \
  X(leg_helpers(HELPERS))                                                      \
  X(leg_helpers(HELPERS_NOTHING))                                              \
  X(leg_helpers(HELPERS_NOTHING_QUIET))                                        \
  X(leg_helpers(HELPERS_ONE_CHUNK))                                            \
  X(leg_late())                                                                \
  X(leg_two_nodes())                                                           \
  X(leg_given_up(AT_A_CHUNK))                                                  \
  X(leg_given_up(AT_THE_REGISTRATION))                                         \
  X(leg_given_up(WHILE_SETTLING))                                              \
  X(leg_one_node(0))                                                           \
  X(leg_one_node(1))                                                           \
  X(leg_by_writes())

enum {
#define X(call) +1
  LEG_COUNT = 0 LEGS(X)
#undef X
};

static void run_leg(unsigned i) {
  unsigned n = 0;
#define X(call)                                                                \
  if (i == n++) {                                                              \
    call;                                                                      \
    return;                                                                    \
  }
  LEGS(X)
#undef X
}

/* Each leg in a process of its own: a pool's slabs stay mapped and resident
 * until its process ends, and the pool learns once a process what the
 * kernel lacks. */
int main(void) {
  t_who = 0;
  g_page = (size_t)sysconf(_SC_PAGESIZE);
  bool failed = false;
  for (unsigned i = 0; i < LEG_COUNT; i++) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
      ABANDON("fork failed");
    if (pid == 0) {
      run_leg(i);
      fflush(stdout);
      fflush(stderr);
      _exit(g_failed);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid)
      ABANDON("waitpid failed");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      printf("FAIL regpool_settle: leg %u of %d ended with status %#x\n", i,
             (int)LEG_COUNT, (unsigned)status);
      failed = true;
    }
  }
  if (failed)
    return 1;
  printf("PASS regpool_settle\n");
  return 0;
}
