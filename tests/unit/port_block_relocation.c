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

/// @file port_block_relocation.c
/// @brief A local run claims a port block nobody holds, and holds it.
///
/// The spawner claims the block every rank will listen on by binding a socket
/// to each of its ports, so an occupied port anywhere in a block moves the
/// whole run to another one, rank i on the block's base + i, the base and the
/// table in step; and a claimed block stays claimed until its sockets close,
/// so a second claim that starts on it, or on a block that overlaps it, lands
/// clear of it.
///
/// Two legs.  In the first the occupied port is declared rather than taken from
/// the host — a declared port refuses every bind, as a foreign process's live
/// listener does — and each rank's port of the seeded block is occupied in
/// turn, alone, so only a claim that binds every rank's share relocates every
/// time.  In the second the test holds a real listener on the last rank's port
/// of a free block, and the claim must move past it through the kernel's own
/// refusal.  Every claim is then checked as a claim: each rank's socket is
/// bound to its port and refuses a connection, as a port nobody listens on
/// does; a second claim started on the block and one started one port into it
/// take other ports; a block given up at a refused port leaves no descriptor
/// open; and the block can be claimed again once its sockets are closed.
///
/// Pure unit: resolves a config and binds ports, but starts no runtime and
/// spawns no ranks.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "arts.h"
#include "arts/system/config.h"
#include "arts/transport/socket.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NODES 3

static int fails = 0;

/* The declared occupied ports: [g_held_base, g_held_base + g_held_count). */
static unsigned int g_held_base;
static unsigned int g_held_count;

/* bind is wrapped at link time (-Wl,--wrap=bind): every call this program's
 * objects make reaches the wrapper, and the C library's own definition stays
 * its __real_ name. */
int __real_bind(int fd, const struct sockaddr *addr, socklen_t len);

/* An IPv4 bind to an occupied port fails as one held by a live listener does;
 * every other bind is the C library's. */
int __wrap_bind(int fd, const struct sockaddr *addr, socklen_t len) {
  if (addr != NULL && addr->sa_family == AF_INET &&
      len >= (socklen_t)sizeof(struct sockaddr_in)) {
    unsigned int port = ntohs(((const struct sockaddr_in *)addr)->sin_port);
    if (port >= g_held_base && port - g_held_base < g_held_count) {
      errno = EADDRINUSE;
      return -1;
    }
  }
  return __real_bind(fd, addr, len);
}

/* Hold a port as a foreign process would: a live listener, which no
 * SO_REUSEADDR on the prober's side can bind past.  -1 with errno set when
 * the port cannot be held. */
static int hold_port(unsigned int port) {
  int fd = socket(PF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof(one));
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons((uint16_t)port);
  if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 1) < 0) {
    int err = errno;
    close(fd);
    errno = err;
    return -1;
  }
  return fd;
}

static void release(int *fds) {
  for (unsigned int k = 0; k < NODES; k++) {
    close(fds[k]);
  }
}

/* The descriptors this process has open. */
static unsigned int open_descriptors(void) {
  unsigned int n = 0;
  DIR *d = opendir("/proc/self/fd");
  if (d == NULL) {
    return 0;
  }
  while (readdir(d) != NULL) {
    n++;
  }
  closedir(d);
  return n;
}

static bool disjoint(unsigned int a, unsigned int b) {
  return a + NODES <= b || b + NODES <= a;
}

/* Whether fd is an IPv4 stream socket bound to `port` that does not listen,
 * so that a connection to the port is refused. */
static bool holds_refusing(int fd, unsigned int port) {
  struct sockaddr_in a;
  socklen_t len = sizeof(a);
  int listening = 1;
  socklen_t optlen = sizeof(listening);
  if (getsockname(fd, (struct sockaddr *)&a, &len) != 0 ||
      a.sin_family != AF_INET || ntohs(a.sin_port) != port ||
      getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &optlen) != 0 ||
      listening != 0) {
    return false;
  }
  int c = socket(AF_INET, SOCK_STREAM, 0);
  if (c < 0) {
    return false;
  }
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons((uint16_t)port);
  bool refused = connect(c, (struct sockaddr *)&a, sizeof(a)) != 0 &&
                 errno == ECONNREFUSED;
  close(c);
  return refused;
}

/* Claim from `start` with port `held` occupied: the claim must leave the
 * block, land on one that does not cover the held port, keep the table in
 * step with the base, stay inside the window and hold what it took. */
static void relocate_past(struct arts_config_s *cfg, unsigned int start,
                          unsigned int held, const char *leg) {
  int fds[NODES];
  const unsigned int before = open_descriptors();
  cfg->port = start;
  if (!arts_transport_claim_local_ports(cfg, fds)) {
    printf("FAIL port_block_relocation (%s): nothing was claimed\n", leg);
    fails++;
    return;
  }
  const unsigned int chosen = cfg->port;
  if (chosen == start) {
    printf("FAIL port_block_relocation (%s): stayed on block %u with port %u "
           "occupied\n",
           leg, start, held);
    fails++;
  }
  if (chosen <= held && held < chosen + NODES) {
    printf("FAIL port_block_relocation (%s): new block %u still covers "
           "occupied port %u\n",
           leg, chosen, held);
    fails++;
  }
  for (unsigned int i = 0; i < NODES; i++) {
    unsigned int want = chosen + i;
    if (cfg->table[i].port != want) {
      printf("FAIL port_block_relocation (%s): rank %u has port %u, want "
             "%u\n",
             leg, i, cfg->table[i].port, want);
      fails++;
      break;
    }
    if (!holds_refusing(fds[i], want)) {
      printf("FAIL port_block_relocation (%s): rank %u's socket does not "
             "hold port %u bound and refusing connections\n",
             leg, i, want);
      fails++;
      break;
    }
  }
  if (chosen < ARTS_PORT_WINDOW_LO || chosen + NODES > ARTS_PORT_WINDOW_HI) {
    printf("FAIL port_block_relocation (%s): block %u..%u outside the window "
           "%u-%u\n",
           leg, chosen, chosen + NODES - 1, ARTS_PORT_WINDOW_LO,
           ARTS_PORT_WINDOW_HI);
    fails++;
  }
  if (open_descriptors() != before + NODES) {
    printf("FAIL port_block_relocation (%s): a block given up left a "
           "descriptor open (%u open, %u before the claim)\n",
           leg, open_descriptors(), before);
    fails++;
  }

  /* The block is held: a claim started on it, and one started one port into
   * it, take ports clear of it. */
  for (unsigned int into = 0; into < 2; into++) {
    int second[NODES];
    cfg->port = chosen + into;
    if (!arts_transport_claim_local_ports(cfg, second)) {
      printf("FAIL port_block_relocation (%s): a second claim took nothing\n",
             leg);
      fails++;
      continue;
    }
    if (!disjoint(cfg->port, chosen)) {
      printf("FAIL port_block_relocation (%s): a second claim started at %u "
             "took block %u inside the held block %u\n",
             leg, chosen + into, cfg->port, chosen);
      fails++;
    }
    release(second);
  }

  /* Released, it is claimable again. */
  release(fds);
  cfg->port = chosen;
  if (!arts_transport_claim_local_ports(cfg, fds)) {
    printf("FAIL port_block_relocation (%s): nothing was claimed after the "
           "release\n",
           leg);
    fails++;
    return;
  }
  if (cfg->port != chosen) {
    printf("FAIL port_block_relocation (%s): the released block %u was not "
           "claimable again (took %u)\n",
           leg, chosen, cfg->port);
    fails++;
  }
  release(fds);
  cfg->port = chosen;
}

int main(void) {
  char cfg_path[256];
  snprintf(cfg_path, sizeof(cfg_path), "port_block_relocation_%ld.cfg",
           (long)getpid());
  FILE *f = fopen(cfg_path, "w");
  if (!f) {
    printf("FAIL port_block_relocation: cannot write cfg\n");
    return 1;
  }
  fputs("[ARTS]\n"
        "launcher=local\n"
        "node_count=3\n"
        "worker_threads=2\n"
        "progress_threads=1\n"
        "route_table_size=14\n",
        f);
  (void)fclose(f);

  setenv("ARTS_CONFIG", cfg_path, 1);
  unsetenv("ports");
  unsetenv(ARTS_RESOLVED_PORT_ENV);

  struct arts_config_s cfg;
  arts_config_load(&cfg);
  (void)remove(cfg_path);

  if (cfg.table_length != NODES || cfg.port == 0) {
    printf("FAIL port_block_relocation: config did not resolve (len=%u "
           "port=%u)\n",
           cfg.table_length, cfg.port);
    return 1;
  }

  const unsigned int seed = cfg.port;

  /* Declared leg: rank r's port of the seeded block is the only one
     occupied. */
  for (unsigned int r = 0; r < NODES; r++) {
    char leg[32];
    snprintf(leg, sizeof leg, "declared, rank %u's port", r);
    cfg.port = seed;
    g_held_base = seed + r;
    g_held_count = 1;
    relocate_past(&cfg, seed, seed + r, leg);
    g_held_count = 0;
  }

  /* Kernel leg: a real listener on the last rank's port of a block a claim
     has just found free and given back. */
  unsigned int base = cfg.port;
  unsigned int port = 0;
  int fd = -1;
  for (int attempt = 0; attempt < 8; attempt++) {
    port = base + NODES - 1;
    fd = hold_port(port);
    if (fd >= 0 || errno != EADDRINUSE) {
      break;
    }
    int found[NODES];
    cfg.port = base + NODES;
    if (!arts_transport_claim_local_ports(&cfg, found)) {
      break;
    }
    release(found);
    base = cfg.port;
  }
  if (fd < 0) {
    printf("FAIL port_block_relocation: cannot hold a listener on the last "
           "rank's port of a free block (last tried %u): %s\n",
           port, strerror(errno));
    fails++;
  } else {
    relocate_past(&cfg, base, port, "kernel listener");
  }
  if (fd >= 0) {
    close(fd);
  }
  arts_config_destroy(&cfg);

  if (fails) {
    printf("FAIL port_block_relocation: %d check(s) failed\n", fails);
    return 1;
  }
  printf("PASS port_block_relocation: claimed clear of a block occupied at "
         "each rank's port, declared and by a live listener, and held what "
         "it claimed\n");
  return 0;
}
