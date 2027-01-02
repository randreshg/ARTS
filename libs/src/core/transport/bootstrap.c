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
#include "arts/transport/net.h"
#include "arts/transport/socket.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "arts.h" /* arts_get_time_stamp */
#include "arts/system/cluster_clock.h"
#include "arts/system/identity.h" /* arts_global_rank_id / arts_global_rank_count */
#include "arts/system/print.h"
#include "arts/system/rank_threads.h"
#include "arts/system/shutdown.h"
#include "arts/utils/malloc.h"

/* One exchange over the formed mesh, in which every rank sends every other one
 * frame.  A frame has the same length on every rank. */
struct exchange_s {
  size_t bytes;
  /* [rank * bytes]: every rank's frame.  The caller fills in this rank's and
   * the exchange every other. */
  uint8_t *frame;
  /* A peer's first `head` bytes are judged as soon as they are whole, before
   * any byte after them is read; one that is not the peer's ends the rank. */
  size_t head;
  void (*judge)(const uint8_t *frame, unsigned int peer, size_t bytes);
};

/* One peer's side of an exchange: the bytes of its frame read so far and those
 * of this rank's frame written to it. */
struct exchange_peer_s {
  size_t got;
  size_t sent;
  bool active;
};

static uint64_t exchange_now_ns(void) {
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((uint64_t)ts.tv_sec * 1000000000ull) + (uint64_t)ts.tv_nsec;
}

/* Waits until a connection has what its entry asks for or an end to show, or a
 * signal came; false once the deadline has passed. */
static bool exchange_poll(struct pollfd *pfd, unsigned int k,
                          uint64_t deadline) {
  const uint64_t now = exchange_now_ns();
  if (now >= deadline) {
    return false;
  }
  const uint64_t ms = (deadline - now + 999999u) / 1000000u;
  if (poll(pfd, (nfds_t)k, ms > (uint64_t)INT_MAX ? INT_MAX : (int)ms) < 0) {
    if (errno != EINTR) {
      ARTS_ERROR("poll in an exchange over the bootstrap mesh: %s",
                 strerror(errno));
    }
    for (unsigned int i = 0; i < k; i++) {
      pfd[i].revents = 0;
    }
  }
  return true;
}

/* Reads what is left of the peer's frame, never a byte past it: the bytes
 * behind it are the next exchange's.  True when the peer's end showed. */
static bool exchange_read(const struct exchange_s *x, struct exchange_peer_s *e,
                          unsigned int p) {
  uint8_t *in = x->frame + ((size_t)p * x->bytes);
  while (e->got < x->bytes) {
    const size_t want = (e->got < x->head ? x->head : x->bytes) - e->got;
    const ssize_t r = recv(arts_socket_fd[p], in + e->got, want, MSG_DONTWAIT);
    if (r > 0) {
      e->got += (size_t)r;
      if (e->got == x->head) {
        x->judge(in, p, x->bytes);
      }
      continue;
    }
    if (r < 0 && errno == EINTR) {
      continue;
    }
    return !(r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
  }
  return false;
}

/* Writes what is left of this rank's frame to the peer; true when the
 * peer's end showed. */
static bool exchange_write(struct exchange_peer_s *e, unsigned int p,
                           const uint8_t *out, size_t out_bytes) {
  while (e->sent < out_bytes) {
    const ssize_t r = send(arts_socket_fd[p], out + e->sent,
                           out_bytes - e->sent, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (r > 0) {
      e->sent += (size_t)r;
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else {
      return !(r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
    }
  }
  return false;
}

/* Main thread, under the startup deadline.  It returns once every peer's frame
 * is here and this rank's was written to every peer, and waits for the peers in
 * no order; a peer whose frame is not whole at the deadline ends the rank with
 * an exchange line, and a peer's end that proves it never armed with a hangup
 * line (arts_mesh_fail). */
static void exchange_frames(const struct exchange_s *x) {
  const unsigned int n = arts_global_rank_count;
  const unsigned int self = arts_global_rank_id;
  const uint8_t *out = x->frame + ((size_t)self * x->bytes);
  struct exchange_peer_s *peer =
      (struct exchange_peer_s *)arts_calloc(n, sizeof(struct exchange_peer_s));
  struct pollfd *pfd = (struct pollfd *)arts_calloc(n, sizeof(struct pollfd));
  unsigned int *who = (unsigned int *)arts_calloc(n, sizeof(unsigned int));
  bool *flagged = (bool *)arts_calloc(n, sizeof(bool));
  for (unsigned int p = 0; p < n; p++) {
    peer[p].active = p != self;
  }
  const uint64_t deadline = arts_startup_deadline_ns();
  for (;;) {
    if (arts_exit_began()) {
      arts_exit(ARTS_MESH_EXIT_STATUS, ARTS_EXIT_RUNTIME_ERROR);
    }
    unsigned int k = 0;
    for (unsigned int p = 0; p < n; p++) {
      if (!peer[p].active) {
        continue;
      }
      short events = POLLRDHUP;
      if (peer[p].got < x->bytes) {
        events |= POLLIN;
      }
      if (peer[p].sent < x->bytes) {
        events |= POLLOUT;
      }
      pfd[k] = (struct pollfd){.fd = arts_socket_fd[p], .events = events};
      who[k++] = p;
    }
    if (k == 0) {
      break;
    }
    if (!exchange_poll(pfd, k, deadline)) {
      for (unsigned int p = 0; p < n; p++) {
        flagged[p] = peer[p].active && peer[p].got < x->bytes;
      }
      arts_mesh_fail(ARTS_MESH_PHASE_EXCHANGE, flagged);
    }
    bool ended_any = false;
    memset(flagged, 0, n * sizeof(bool));
    for (unsigned int i = 0; i < k; i++) {
      const short re = pfd[i].revents;
      if (re == 0) {
        continue;
      }
      const unsigned int p = who[i];
      struct exchange_peer_s *e = &peer[p];
      const bool end_seen =
          (re & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL)) != 0;
      /* Judged before this round's write: a connection the peer closed still
       * takes the write, so the peer cannot hold a frame this rank finishes
       * only after its end showed. */
      const bool own_unsent = e->sent < x->bytes;
      bool ended = end_seen;
      if (own_unsent) {
        ended |= exchange_write(e, p, out, x->bytes);
      }
      if (e->got < x->bytes) {
        ended |= exchange_read(x, e, p);
      }
      /* A peer cannot arm before it holds this rank's whole frame, and its
       * own frame precedes its end, so an end proves it never armed when it
       * showed while this rank's frame to the peer was unwritten, or while
       * the peer's frame is incomplete after draining; any other end is left
       * to the next exchange, or after the last to the sentinels. */
      const bool whole = e->got == x->bytes && e->sent == x->bytes;
      if ((end_seen && own_unsent) || (ended && !whole)) {
        flagged[p] = true;
        ended_any = true;
      } else if (whole) {
        e->active = false;
      }
    }
    if (ended_any) {
      arts_mesh_fail(ARTS_MESH_PHASE_HANGUP, flagged);
    }
  }
  arts_free(flagged);
  arts_free(who);
  arts_free(pfd);
  arts_free(peer);
}

/* A rank's frame in the exchange of the thread counts, host-endian like the
 * address frame. */
struct threads_frame_s {
  uint32_t rank;
  uint32_t workers;
  uint32_t threads;
};
static_assert(sizeof(struct threads_frame_s) == 12u,
              "a thread-count frame is 12 bytes on the wire");

static void threads_frame_judge(const uint8_t *frame, unsigned int peer,
                                size_t bytes) {
  struct threads_frame_s in;
  assert(bytes == sizeof(in));
  memcpy(&in, frame, bytes);
  if (in.rank != peer) {
    ARTS_ERROR("arts_mesh_exchange_threads: rank %u's connection carries a "
               "frame naming rank %u",
               peer, in.rank);
  }
  if (in.workers == 0u || in.threads < in.workers) {
    ARTS_ERROR("arts_mesh_exchange_threads: rank %u names %u workers among %u "
               "threads",
               peer, in.workers, in.threads);
  }
}

void arts_mesh_exchange_threads(struct arts_rank_threads_s *rank) {
  const unsigned int n = arts_global_rank_count;
  const unsigned int self = arts_global_rank_id;
  struct threads_frame_s *frame =
      (struct threads_frame_s *)arts_calloc(n, sizeof(*frame));
  frame[self].rank = self;
  frame[self].workers = rank[self].workers;
  frame[self].threads = rank[self].threads;
  exchange_frames(&(struct exchange_s){.bytes = sizeof(*frame),
                                       .frame = (uint8_t *)frame,
                                       .head = sizeof(*frame),
                                       .judge = threads_frame_judge});
  for (unsigned int p = 0; p < n; p++) {
    rank[p].workers = frame[p].workers;
    rank[p].threads = frame[p].threads;
  }
  arts_free(frame);
}

#define ADDR_FRAME_HEAD offsetof(struct arts_net_addr_frame_s, addr)

static void addr_frame_judge(const uint8_t *frame, unsigned int peer,
                             size_t bytes) {
  const unsigned int own_len = (unsigned int)(bytes - ADDR_FRAME_HEAD);
  struct arts_net_addr_frame_s in;
  memcpy(&in, frame, ADDR_FRAME_HEAD);
  if (in.rank != peer) {
    ARTS_ERROR("arts_net_exchange: rank %u's connection carries a frame "
               "naming rank %u",
               peer, in.rank);
  }
  if (!arts_net_addr_frame_ok(in.rank, in.len, arts_global_rank_count,
                              own_len)) {
    ARTS_ERROR("arts_net_exchange: bad address frame (rank=%u len=%u; "
               "expected rank<%u len=%u) — a length other than this "
               "rank's means the peer's endpoint carries another "
               "address format",
               in.rank, in.len, arts_global_rank_count, own_len);
  }
}

struct arts_net_run_s arts_net_exchange_addresses(struct arts_net_run_s run) {
  const unsigned int n = arts_global_rank_count;

  /* Own address blob (fixed size within a homogeneous provider run). */
  struct arts_net_addr_frame_s own;
  const unsigned int own_len = arts_net_own_address(own.addr, sizeof(own.addr));
  if (own_len == 0 || own_len > ARTS_NET_ADDR_MAX) {
    ARTS_ERROR("arts_net_exchange: own address length %u out of range",
               own_len);
  }
  own.rank = arts_global_rank_id;
  own.len = own_len;
  own.run = run;

  const size_t bytes = ADDR_FRAME_HEAD + own_len;
  uint8_t *frame = (uint8_t *)arts_calloc(n, bytes);
  memcpy(frame + ((size_t)arts_global_rank_id * bytes), &own, bytes);
  exchange_frames(&(struct exchange_s){.bytes = bytes,
                                       .frame = frame,
                                       .head = ADDR_FRAME_HEAD,
                                       .judge = addr_frame_judge});

  memcpy(&run, frame + offsetof(struct arts_net_addr_frame_s, run),
         sizeof(run));
  /* Insert the whole table in rank order so fi_addr_t == rank. */
  uint8_t *table = (uint8_t *)arts_calloc(n, own_len);
  for (unsigned int p = 0; p < n; p++) {
    memcpy(table + ((size_t)p * own_len),
           frame + ((size_t)p * bytes) + ADDR_FRAME_HEAD, own_len);
  }
  arts_net_av_insert_table(table, own_len, n);
  arts_free(table);
  arts_free(frame);
  ARTS_INFO("arts_net: address exchange complete (%u ranks, %u-byte addrs)", n,
            own_len);
  return run;
}

/* A trip is its number in one byte, and rank 0's clock back: one send each
 * way, since a second would wait until the first is acknowledged. */
#define CLOCK_TRIPS 16u
/* Ranks answered at a time.  A further one's request can come between
 * another's arrival and its reading: an error of one sign, in every trip. */
#define CLOCK_SERVED 8u

/* A rank whose trips rank 0 is answering. */
struct clock_asker_s {
  unsigned int rank;
  unsigned int trips;        /* answered whole */
  uint64_t read;             /* rank 0's clock for the trip in progress */
  struct exchange_peer_s to; /* .sent: that answer's bytes written */
};

/* Takes the rank's next request, or finishes its answer; true when the rank's
 * end showed. */
static bool clock_answer(struct clock_asker_s *a) {
  if (a->to.sent == sizeof(a->read)) {
    uint8_t trip;
    const ssize_t r = recv(arts_socket_fd[a->rank], &trip, 1, MSG_DONTWAIT);
    if (r != 1) {
      return r == 0 ||
             !(errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK);
    }
    a->read = arts_get_time_stamp();
    assert(trip == a->trips && "a rank asks for its trips in order");
    a->to.sent = 0;
  }
  if (exchange_write(&a->to, a->rank, (const uint8_t *)&a->read,
                     sizeof(a->read))) {
    return true;
  }
  a->trips += a->to.sent == sizeof(a->read);
  return false;
}

/* Rank 0's side: answers every other rank's trips, in rank order.  An end is
 * judged only on a rank in service, which lacks an answer and so never
 * armed. */
static void clock_serve(void) {
  const unsigned int n = arts_global_rank_count;
  struct clock_asker_s asker[CLOCK_SERVED];
  struct pollfd pfd[CLOCK_SERVED];
  bool *flagged = (bool *)arts_calloc(n, sizeof(bool));
  const uint64_t deadline = arts_startup_deadline_ns();
  unsigned int next = 1;
  unsigned int k = 0;
  for (;;) {
    if (arts_exit_began()) {
      arts_exit(ARTS_MESH_EXIT_STATUS, ARTS_EXIT_RUNTIME_ERROR);
    }
    while (k < CLOCK_SERVED && next < n) {
      asker[k++] = (struct clock_asker_s){
          .rank = next++, .to = {.sent = sizeof(asker[0].read)}};
    }
    if (k == 0) {
      break;
    }
    for (unsigned int i = 0; i < k; i++) {
      const bool asked = asker[i].to.sent < sizeof(asker[i].read);
      pfd[i] = (struct pollfd){
          .fd = arts_socket_fd[asker[i].rank],
          .events = (short)(POLLRDHUP | (asked ? POLLOUT : POLLIN))};
    }
    if (!exchange_poll(pfd, k, deadline)) {
      for (unsigned int i = 0; i < k; i++) {
        flagged[asker[i].rank] = true;
      }
      arts_mesh_fail(ARTS_MESH_PHASE_EXCHANGE, flagged);
    }
    bool ended_any = false;
    unsigned int left = 0;
    for (unsigned int i = 0; i < k; i++) {
      const short re = pfd[i].revents;
      if ((re & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL)) != 0 ||
          (re != 0 && clock_answer(&asker[i]))) {
        flagged[asker[i].rank] = true;
        ended_any = true;
      }
      if (asker[i].trips < CLOCK_TRIPS) {
        asker[left++] = asker[i];
      }
    }
    k = left;
    if (ended_any) {
      arts_mesh_fail(ARTS_MESH_PHASE_HANGUP, flagged);
    }
  }
  arts_free(flagged);
}

/* Moves the bytes to rank 0 or from it, whole. */
static void clock_move(uint8_t *bytes, size_t count, short events) {
  const uint64_t deadline = arts_startup_deadline_ns();
  const int fd = arts_socket_fd[0];
  size_t done = 0;
  while (done < count) {
    const ssize_t r =
        events == POLLOUT
            ? send(fd, bytes + done, count - done, MSG_NOSIGNAL | MSG_DONTWAIT)
            : recv(fd, bytes + done, count - done, MSG_DONTWAIT);
    if (r > 0) {
      done += (size_t)r;
      continue;
    }
    if (r < 0 && errno == EINTR) {
      continue;
    }
    const bool ended = r == 0 || !(errno == EAGAIN || errno == EWOULDBLOCK);
    if (arts_exit_began()) {
      arts_exit(ARTS_MESH_EXIT_STATUS, ARTS_EXIT_RUNTIME_ERROR);
    }
    struct pollfd pfd = {.fd = fd, .events = events};
    if (ended || !exchange_poll(&pfd, 1, deadline)) {
      bool *flagged = (bool *)arts_calloc(arts_global_rank_count, sizeof(bool));
      flagged[0] = true;
      arts_mesh_fail(ended ? ARTS_MESH_PHASE_HANGUP : ARTS_MESH_PHASE_EXCHANGE,
                     flagged);
    }
  }
}

void arts_mesh_measure_clock(bool one_clock) {
  if (arts_global_rank_id == 0) {
    clock_serve();
    return;
  }
  /* Rank 0 read its clock between `sent` and `taken`, so the middle of the
   * shortest trip errs by at most half of it. */
  uint64_t shortest = UINT64_MAX;
  int64_t ahead = 0;
  for (uint8_t trip = 0; trip < CLOCK_TRIPS; trip++) {
    uint64_t root;
    const uint64_t sent = arts_get_time_stamp();
    clock_move(&trip, sizeof(trip), POLLOUT);
    clock_move((uint8_t *)&root, sizeof(root), POLLIN);
    const uint64_t taken = arts_get_time_stamp();
    if (taken - sent < shortest) {
      shortest = taken - sent;
      ahead = (int64_t)(sent + (shortest / 2) - root);
    }
  }
  const uint64_t half = (shortest + 1) / 2;
  (void)half;
  ARTS_INFO("arts_mesh: this rank's clock is %" PRId64 " ns ahead of rank "
            "0's, give or take %" PRIu64 " ns",
            ahead, half);
  if (one_clock) {
    assert((uint64_t)(ahead < 0 ? -ahead : ahead) <= half &&
           "the ranks of one machine read one clock");
    ahead = 0;
  }
  atomic_store_explicit(&arts_cluster_clock_ahead_ns, ahead,
                        memory_order_relaxed);
}
