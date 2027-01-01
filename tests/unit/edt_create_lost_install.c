/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* edt_create_lost_install — a create whose install loses its slot keeps what
 * it was given.
 *
 * The create body finds the GUID's slot empty, and the slot's value word moves
 * between that look and the install's CAS (the route table's install-window
 * hook makes it move).  The body then enters the engine again with the same
 * EDT.  Each scenario creates one EDT with arts_edt_create, once with every
 * slot given and once with two slots open whose satisfies either wait under
 * the GUID before the create or come after it:
 *   moved   another object was installed and retired inside the window, so the
 *           slot is empty again: the second run of the body installs;
 *   filled  another EDT was installed inside the window and stays: the create
 *           parks behind it and installs when that one is retired.
 * Every scenario runs for a GUID of the creating rank and for one of another,
 * where the create's message, as it was sent, is taken by the home's receiving
 * entry and its body is the one that loses the slot.
 * An EDT given to the other rank meets the first window there: it installs as
 * given, once.  The second is no order of a legal run, since a rank is given an
 * EDT once.
 * The installed EDT is the one that was created; its count of open slots
 * reaches zero once, on its last satisfy or, with none open, in the body that
 * installed it; it is made ready exactly then, once, and its slots hold the
 * words it was given and the words it was satisfied with.
 *
 * No runtime: edt.c, ooo.c, route_table.c, guid.c and shared.c are compiled
 * here; what they call outside themselves is a stub that ends the test when no
 * scenario may reach it. */

#include <stddef.h>
#include <stdint.h>

static void before_install_cas(uint64_t key);
#define ROUTE_TABLE_BEFORE_INSTALL_CAS(key) before_install_cas((uint64_t)(key))

#include "arts/system/shutdown.h"
#include "arts/utils/stdatomic_compat.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gas/guid.c"
#include "utils/shared.c"

#include "ooo.c"

#include "gas/route_table.c"

#include "edt.c"

#include "counter_stubs.h"

unsigned int arts_global_rank_id = 0u;
unsigned int arts_global_rank_count = 2u;
struct arts_runtime_shared_s arts_node_info;
ARTS_THREAD_LOCAL_IE struct arts_runtime_private_s arts_thread_info;
ARTS_THREAD_LOCAL_IE struct arts_edt_s *arts_current_edt;

static const char *g_scenario = "setup";

static _Noreturn void failf(const char *what) {
  printf("FAIL edt_create_lost_install: %s: %s\n", g_scenario, what);
  fflush(stdout);
  _exit(1);
}

_Noreturn void arts_exit(int rc, enum arts_exit_origin origin) {
  (void)rc;
  (void)origin;
  failf("the runtime ended the run");
}

static long g_live;
void *arts_malloc(size_t n) {
  g_live++;
  return malloc(n);
}
void *arts_calloc(size_t n, size_t s) {
  g_live++;
  return calloc(n, s);
}
void *arts_malloc_aligned(size_t n, size_t a) {
  void *p = NULL;
  if (posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n)) {
    failf("out of memory");
  }
  g_live++;
  return p;
}
void *arts_calloc_aligned(size_t n, size_t s, size_t a) {
  void *p = arts_malloc_aligned(n * s, a);
  memset(p, 0, n * s);
  return p;
}
void arts_free(void *p) {
  if (p != NULL) {
    g_live--;
  }
  free(p);
}

/* ---- what no scenario reaches ---- */

#define UNREACHED(decl)                                                        \
  decl { failf("a function no scenario may reach was called"); }

UNREACHED(void arts_handler_event_create(void *i, void *a))
UNREACHED(void arts_handler_event_satisfy_slot(void *i, void *a))
UNREACHED(void arts_handler_event_add_dependence(void *i, void *a))
UNREACHED(void arts_handler_event_try_dependence(void *i, void *a))
UNREACHED(void arts_handler_event_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_packet(void *i, void *a))
UNREACHED(void arts_handler_db_read(void *i, void *a))
UNREACHED(void arts_handler_db_destroy(void *i, void *a))
UNREACHED(void arts_handler_db_move_land(void *i, void *a))
UNREACHED(void arts_db_acquire_refire(void *i, void *a))
UNREACHED(void arts_db_read_gone(const struct arts_msg_header_s *packet))
UNREACHED(bool arts_edt_queue_admits(struct arts_edt_queue_s *q,
                                     enum arts_edt_queue_class_e cls,
                                     arts_guid_t obj))
UNREACHED(void arts_edt_queue_append(struct arts_edt_queue_s *q,
                                     arts_guid_t obj, arts_edt_queue_run_t run,
                                     const void *args, size_t size))
UNREACHED(void arts_edt_queue_free(struct arts_edt_queue_s *q))
UNREACHED(void arts_event_add_dependence_to_edt(arts_guid_t event,
                                                arts_guid_t edt, uint32_t slot,
                                                arts_db_access_mode_t mode))
UNREACHED(void arts_event_add_dependence_on(
    arts_shared_ptr_t h, arts_guid_t source, arts_guid_t destination,
    arts_guid_kind_t kind, uint32_t slot, arts_db_access_mode_t mode))
UNREACHED(arts_shared_ptr_t arts_event_create_held(
    const arts_event_hint_t *hint, arts_guid_t *guid))
UNREACHED(void arts_event_satisfy_slot_on(arts_shared_ptr_t h,
                                          arts_guid_t event_guid,
                                          arts_guid_t data_guid, uint32_t slot))
UNREACHED(void arts_transport_send_async(int rank, char *message,
                                         unsigned int length))

/* Called as an EDT is given up. */
#ifdef ARTS_DEBUG_INJECTION
void arts_net_held_edt_returned(void) {}
#endif
#if ARTS_STEAL_STAMPED
void arts_steal_stamp_arrival(struct arts_edt_s *edt) { (void)edt; }
#endif
/* A given EDT's slots hold values alone. */
uint32_t arts_db_acquire_prepare(struct arts_edt_s *edt, uint32_t extra) {
  edt->rw_cursor = 0;
  atomic_store_explicit(&edt->acquire_remaining, 1u + extra,
                        memory_order_relaxed);
  return extra;
}

/* The one message a scenario sends: the create's. */
static struct arts_msg_object_blob_packet_s g_packet;
static unsigned char g_image[4096];
static uint32_t g_image_size;

void arts_transport_send_payload_async_free(int rank, char *message,
                                            unsigned int length, char *payload,
                                            unsigned int offset, uint64_t size,
                                            void (*free_method)(void *)) {
  if (rank != 1 || length != sizeof(g_packet) || offset != 0u ||
      size > sizeof(g_image) || g_image_size != 0u) {
    failf("a message that is not the create's");
  }
  memcpy(&g_packet, message, sizeof(g_packet));
  memcpy(g_image, payload, size);
  g_image_size = (uint32_t)size;
  free_method(payload);
}

/* ---- what the compiled units call in passing ---- */

#ifdef ARTS_DEBUG_INJECTION
void arts_sched_fuzz_point(void) {}
#endif
void arts_counter_timer_start(arts_counter_t *counter) { (void)counter; }
void arts_counter_timer_end(arts_counter_t *counter) { (void)counter; }

/* ---- the scenarios ---- */

enum window { WIN_NONE, WIN_MOVED, WIN_FILLED };
static enum window g_window;
static unsigned int g_windows; /* windows in which the word was moved */
static struct arts_edt_s *g_occupant;

static struct arts_edt_s *g_ready;
static unsigned int g_readied;

void arts_handle_ready_edt(struct arts_edt_s *edt) {
  if (atomic_load_explicit(&edt->depc_needed, memory_order_relaxed) != 0u) {
    failf("an EDT was made ready with a slot open");
  }
  if (arts_shared_tag(edt->self_cb) != (uint64_t)edt->guid ||
      arts_shared_home(edt->self_cb) == NULL) {
    failf("an EDT was made ready while it is not installed");
  }
  g_ready = edt;
  g_readied++;
}

static void body(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                 arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

/* The slot's word moves once: another EDT of the GUID is installed there. */
static void before_install_cas(uint64_t key) {
  const enum window w = g_window;
  if (w == WIN_NONE) {
    return;
  }
  g_window = WIN_NONE;
  g_windows++;
  struct arts_edt_s *other = (struct arts_edt_s *)arts_calloc_aligned(
      1, sizeof(struct arts_edt_s), ARTS_CACHE_LINE_SIZE);
  other->guid = (arts_guid_t)key;
  arts_route_item_t *slot;
  arts_route_table_reserve_or_lookup((arts_guid_t)key, &slot);
  arts_shared_ptr_t cb =
      arts_route_table_make_handle(other, (arts_guid_t)key, ARTS_GUID_EDT);
  other->self_cb = cb;
  if (w == WIN_MOVED) {
    /* In and out again, with no drain: what waits under the GUID stays. */
    arts_shared_slot_store(&slot->value, cb);
    arts_shared_ptr_t out = arts_shared_slot_exchange(&slot->value, NULL);
    if (out != cb) {
      failf("the window's object did not leave the slot");
    }
    arts_shared_release(&out);
    return;
  }
  arts_shared_ptr_t mine = arts_shared_copy(cb);
  if (!arts_route_table_install_handle_into(slot, cb, (arts_guid_t)key)) {
    failf("the window's own install lost");
  }
  g_occupant = other;
  arts_shared_release(&mine);
}

/* Retires an installed EDT under a count of the caller's own, as every retire
 * asks. */
static bool retire(arts_guid_t g, struct arts_edt_s *edt) {
  arts_shared_ptr_t mine = arts_shared_copy(edt->self_cb);
  const bool was_there = arts_ooo_retire(g, mine);
  arts_shared_release(&mine);
  return was_there;
}

#define DEPC 4u
enum satisfies { SAT_NONE_OPEN, SAT_PARKED, SAT_AFTER };

static void satisfy_open(arts_guid_t g) {
  arts_edt_satisfy_slot(g, 1, (arts_guid_t)6, DB_MODE_SCALAR);
  arts_edt_satisfy_slot(g, 3, (arts_guid_t)10, DB_MODE_SCALAR);
}

/* The EDT made ready is the one created under `g`, its slots hold their words,
 * and it was made ready once. */
static void check_edt(const struct arts_edt_s *edt, arts_guid_t g) {
  if (edt->guid != g || edt->func_ptr != body || edt->depc != DEPC) {
    failf("the EDT made ready is not the one that was created");
  }
  const arts_edt_dep_t *have =
      (const arts_edt_dep_t *)arts_get_depv((void *)edt);
  for (uint32_t i = 0; i < DEPC; i++) {
    if (have[i].guid != (arts_guid_t)(4u + 2u * i) || have[i].ptr != NULL ||
        have[i].mode != DB_MODE_SCALAR) {
      failf("a slot does not hold its word");
    }
  }
}

static void check_ready(arts_guid_t g) {
  if (g_readied != 1u) {
    failf(g_readied == 0u ? "the EDT was never made ready"
                          : "the EDT was made ready twice");
  }
  check_edt(g_ready, g);
}

static void run(const char *name, enum window w, enum satisfies how,
                unsigned int home) {
  g_scenario = name;
  const long live = g_live;
  g_ready = NULL;
  g_readied = 0u;
  g_windows = 0u;
  g_occupant = NULL;
  const arts_guid_t g = arts_guid_reserve(ARTS_GUID_EDT, home);
  arts_global_rank_id = home;
  if (how == SAT_PARKED) {
    satisfy_open(g);
  }
  arts_edt_dep_t dep[DEPC];
  for (uint32_t i = 0; i < DEPC; i++) {
    const bool open = how != SAT_NONE_OPEN && (i & 1u) != 0u;
    dep[i] = (arts_edt_dep_t){.guid = (arts_guid_t)(4u + 2u * i),
                              .mode = open ? DB_MODE_NULL : DB_MODE_SCALAR};
  }
  arts_global_rank_id = 0u;
  g_window = w;
  if (arts_edt_create(
          body, 0, NULL, DEPC, dep,
          &(arts_edt_hint_t){.guid = g, .worker = ARTS_HINT_ANY_WORKER}) != g) {
    failf("the create returned another GUID");
  }
  if (home != 0u) {
    if (g_image_size == 0u || g_windows != 0u) {
      failf("the create did not travel");
    }
    arts_global_rank_id = home;
    arts_edt_create_enter(&g_packet, g_image, g_image_size);
    g_image_size = 0u;
  }
  if (g_windows != 1u) {
    failf("the install did not lose its slot");
  }
  if (w == WIN_FILLED) {
    if (g_readied != 0u) {
      failf("the EDT was made ready behind the slot's occupant");
    }
    if (!retire(g, g_occupant)) {
      failf("the occupant was not retired");
    }
  }
  if (how == SAT_AFTER) {
    if (g_readied != 0u) {
      failf("the EDT was made ready with two slots open");
    }
    satisfy_open(g);
  }
  check_ready(g);
  if (!retire(g, g_ready)) {
    failf("the EDT was not the slot's object");
  }
  if (g_live != live) {
    failf("the scenario left an allocation");
  }
  arts_global_rank_id = 0u;
}

/* An EDT of rank 0, ready there, is given to rank 1, where its first install
 * loses the slot. */
static void run_given(void) {
  g_scenario = "given, moved";
  const long live = g_live;
  g_ready = NULL;
  g_readied = 0u;
  g_windows = 0u;
  arts_edt_dep_t dep[DEPC];
  for (uint32_t i = 0; i < DEPC; i++) {
    dep[i] = (arts_edt_dep_t){.guid = (arts_guid_t)(4u + 2u * i),
                              .mode = DB_MODE_SCALAR};
  }
  /* Created by an EDT, under no GUID of the program's: such an EDT may move. */
  struct arts_edt_s *creator = (struct arts_edt_s *)arts_calloc_aligned(
      1, sizeof(struct arts_edt_s), ARTS_CACHE_LINE_SIZE);
  arts_current_edt = creator;
  const arts_guid_t g = arts_edt_create(
      body, 0, NULL, DEPC, dep,
      &(arts_edt_hint_t){.rank = 0u, .worker = ARTS_HINT_ANY_WORKER});
  arts_current_edt = NULL;
  arts_free(creator);
  check_ready(g);
  /* The reference an EDT is made ready with; the give-up drops it. */
  (void)arts_shared_copy(g_ready->self_cb);
  uint64_t image[512];
  const uint32_t size = (uint32_t)arts_edt_total_size(g_ready);
  if (size > sizeof(image)) {
    failf("the image does not fit");
  }
  arts_edt_image_compose(g_ready, image);
  arts_edt_give_up(g_ready);
  g_readied = 0u;
  if (g_live != live) {
    failf("the giver kept an allocation");
  }

  arts_global_rank_id = 1u;
  g_window = WIN_MOVED;
  struct arts_edt_s *edt = arts_edt_arrive(image, size, 2u);
  if (g_windows != 1u) {
    failf("the install did not lose its slot");
  }
  if (g_readied != 0u) {
    failf("the EDT was made ready, and it was already");
  }
  check_edt(edt, g);
  if (arts_shared_home(edt->self_cb) == NULL) {
    failf("the EDT is not installed");
  }
  if (atomic_load_explicit(&edt->acquire_remaining, memory_order_relaxed) !=
      3u) {
    failf("the EDT does not owe one account and two more");
  }
  if (edt->move != ARTS_EDT_MOVE_GIVEN) {
    failf("the EDT does not say that it was given");
  }
  arts_shared_ptr_t runnable = edt->self_cb;
  if (!retire(g, edt)) {
    failf("the EDT was not the slot's object");
  }
  arts_shared_release(&runnable);
  if (g_live != live) {
    failf("the scenario left an allocation");
  }
  arts_global_rank_id = 0u;
}

int main(void) {
  /* Node init of a rank of one thread, as the runtime runs it. */
  arts_thread_info.thread_id = 0;
  arts_node_info.total_thread_count = 1u;
  arts_node_info.keys = (uint64_t **)calloc(1u, sizeof(uint64_t *));
  arts_guid_node_geometry_init();
  arts_guid_key_generator_init();
  arts_route_table_node_init(1024, 10);
  for (unsigned int home = 0u; home < 2u; home++) {
    run("moved, every slot given", WIN_MOVED, SAT_NONE_OPEN, home);
    run("moved, satisfies after", WIN_MOVED, SAT_AFTER, home);
    run("moved, satisfies parked", WIN_MOVED, SAT_PARKED, home);
    run("filled, every slot given", WIN_FILLED, SAT_NONE_OPEN, home);
    run("filled, satisfies after", WIN_FILLED, SAT_AFTER, home);
  }
  run_given();
  printf("PASS edt_create_lost_install\n");
  return 0;
}
