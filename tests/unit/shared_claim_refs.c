/* SPDX-License-Identifier: Apache-2.0
 *
 * shared_claim_refs — the references a slot's loads hand out (shared.c).
 *
 * A load leaves one claim in the slot and that claim is the reference it
 * returns; whoever takes the control block out of the slot moves the claims
 * into its count.  The deleter of an object must run exactly once, and only
 * when the last reference is given back and no slot holds the block, in each
 * of these:
 *
 *  (A) Order of release and removal: loaded references given back before the
 *      slot is emptied, after it, and across it; a copy of a loaded
 *      reference; a compare-exchange whose expected value is a loaded
 *      reference.
 *  (B) More loaded references held at once than the slot's claims field
 *      holds (the bulk move of claims into the count), given back in both
 *      orders, with the slot emptied in between.
 *  (C) One block in two slots at once: loads from each, the slots emptied
 *      and the references given back in every order.
 *  (D) A block taken out of a slot and stored again while references loaded
 *      from its first stay are still out.
 *  (E) Threads: loaders that hold several references at a time and copy
 *      them, against writers that move two blocks in and out of two slots,
 *      store a block they hold again, and exchange.  Every object made is
 *      deleted once and never touched afterwards.
 *
 * shared_claim_refs_fold is this program over shared.c compiled to move
 * claims into the count every four loads, so that in (E) that move, and its
 * being taken back when a writer got there first, happen all the time.
 */

#include "arts/utils/shared.h"

#include "arts/utils/stdatomic_compat.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TEST_NAME
#define TEST_NAME "shared_claim_refs"
#endif
#define OBJ_MAGIC 0x51075107u
typedef struct obj_s {
  _Atomic(uint32_t) magic;
  _Atomic(int) deletes;
  struct obj_s *next; /* the list every object stays on until the end */
} obj_t;

static _Atomic(uint64_t) g_made, g_deleted;
static _Atomic(obj_t *) g_all;
static int g_fail;

#define CHECK(c, ...)                                                          \
  do {                                                                         \
    if (!(c)) {                                                                \
      (void)fprintf(stderr, "FAIL " TEST_NAME ": " __VA_ARGS__);               \
      (void)fputc('\n', stderr);                                               \
      g_fail = 1;                                                              \
    }                                                                          \
  } while (0)

/* Objects go back to the allocator only at the end of the run, so a touch
 * after the delete is seen as a wrong stamp rather than as whatever reused
 * the memory. */
static obj_t *make_obj(void) {
  obj_t *o = (obj_t *)malloc(sizeof(obj_t));
  atomic_init(&o->magic, OBJ_MAGIC);
  atomic_init(&o->deletes, 0);
  o->next = atomic_load_explicit(&g_all, memory_order_relaxed);
  while (!atomic_compare_exchange_weak_explicit(
      &g_all, &o->next, o, memory_order_release, memory_order_relaxed)) {
  }
  atomic_fetch_add_explicit(&g_made, 1, memory_order_relaxed);
  return o;
}
static void del_obj(void *p) {
  obj_t *o = (obj_t *)p;
  if (atomic_fetch_add_explicit(&o->deletes, 1, memory_order_relaxed) != 0) {
    (void)fprintf(stderr, "FAIL " TEST_NAME ": an object deleted twice\n");
    abort();
  }
  atomic_store_explicit(&o->magic, 0xDEADu, memory_order_relaxed);
  atomic_fetch_add_explicit(&g_deleted, 1, memory_order_relaxed);
}
static int dead(const obj_t *o) {
  return atomic_load_explicit(&((obj_t *)o)->deletes, memory_order_relaxed);
}
static void touch(arts_shared_ptr_t h) {
  obj_t *o = (obj_t *)arts_shared_get(h);
  if (atomic_load_explicit(&o->magic, memory_order_relaxed) != OBJ_MAGIC) {
    (void)fprintf(stderr, "FAIL " TEST_NAME ": a held object was deleted\n");
    abort();
  }
}

static void slot_init(_Atomic(arts_shared_slot_t) *s) {
  atomic_init(s, (arts_shared_slot_t){0});
}

/* ── (A) ─────────────────────────────────────────────────────────────────── */
static void part_a(void) {
  _Atomic(arts_shared_slot_t) s;
  slot_init(&s);

  obj_t *o = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  arts_shared_ptr_t a = arts_shared_slot_load(&s);
  arts_shared_ptr_t b = arts_shared_slot_load(&s);
  CHECK(a != NULL && a == b, "A: two loads differ");
  arts_shared_release(&a); /* before the removal */
  CHECK(!dead(o), "A: deleted while the slot holds it");
  arts_shared_slot_store(&s, NULL);
  CHECK(!dead(o), "A: deleted under a loaded reference");
  touch(b);
  arts_shared_release(&b); /* after the removal */
  CHECK(dead(o) == 1, "A: not deleted at the last release");

  o = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  a = arts_shared_slot_load(&s);
  arts_shared_release(&a);
  a = arts_shared_slot_load(&s);
  arts_shared_release(&a);
  CHECK(!dead(o), "A: deleted by releases alone");
  arts_shared_slot_store(&s, NULL);
  CHECK(dead(o) == 1, "A: not deleted when the slot let go");

  /* a copy of a loaded reference */
  o = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  a = arts_shared_slot_load(&s);
  b = arts_shared_copy(a);
  arts_shared_release(&a);
  arts_shared_ptr_t old = arts_shared_slot_exchange(&s, NULL);
  CHECK(old == b, "A: exchange returned another block");
  arts_shared_release(&old);
  CHECK(!dead(o), "A: deleted under the copy");
  arts_shared_release(&b);
  CHECK(dead(o) == 1, "A: not deleted after the copy");

  /* compare-exchange on a loaded reference */
  o = make_obj();
  obj_t *n = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  a = arts_shared_slot_load(&s);
  b = arts_shared_slot_load(&s);
  arts_shared_ptr_t nw = arts_shared_make(n, del_obj);
  CHECK(arts_shared_slot_compare_exchange(&s, a, nw), "A: CAS failed");
  CHECK(!dead(o), "A: deleted under the CAS's expected reference");
  arts_shared_release(&a);
  CHECK(!dead(o), "A: deleted under the second loaded reference");
  arts_shared_release(&b);
  CHECK(dead(o) == 1, "A: the displaced block was not deleted");
  nw = arts_shared_make(make_obj(), del_obj);
  CHECK(!arts_shared_slot_compare_exchange(&s, NULL, nw),
        "A: CAS against a wrong expected value succeeded");
  arts_shared_release(&nw);
  arts_shared_slot_store(&s, NULL);
  CHECK(dead(n) == 1, "A: the installed block was not deleted");
}

/* ── (B) ─────────────────────────────────────────────────────────────────── */
enum { B_HELD = 200000 }; /* several times the claims field's 65,536 */
static void part_b(int forward, int empty_at) {
  _Atomic(arts_shared_slot_t) s;
  slot_init(&s);
  obj_t *o = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  arts_shared_ptr_t *h =
      (arts_shared_ptr_t *)malloc(B_HELD * sizeof(arts_shared_ptr_t));
  for (int i = 0; i < B_HELD; i++) {
    h[i] = arts_shared_slot_load(&s);
    if (h[i] == NULL) {
      CHECK(0, "B: load %d returned nothing", i);
      free(h);
      return;
    }
  }
#ifndef NDEBUG
  CHECK(arts_shared_debug_refs(h[0]) == B_HELD,
        "B: %lld references seen for %d",
        (long long)arts_shared_debug_refs(h[0]), B_HELD);
#endif
  for (int k = 0; k < B_HELD; k++) {
    int i = forward ? k : B_HELD - 1 - k;
    if (k == empty_at) {
      arts_shared_slot_store(&s, NULL);
    }
    CHECK(!dead(o), "B: deleted with %d references out", B_HELD - k);
    touch(h[i]);
    arts_shared_release(&h[i]);
  }
  if (empty_at >= B_HELD) {
    CHECK(!dead(o), "B: deleted while the slot holds it");
    arts_shared_slot_store(&s, NULL);
  }
  CHECK(dead(o) == 1, "B: not deleted at the end");
  free(h);
}

/* ── (C), (D) ────────────────────────────────────────────────────────────── */
static void part_c(int order) {
  _Atomic(arts_shared_slot_t) s0, s1;
  slot_init(&s0);
  slot_init(&s1);
  obj_t *o = make_obj();
  arts_shared_ptr_t cb = arts_shared_make(o, del_obj);
  arts_shared_slot_store(&s0, arts_shared_copy(cb));
  arts_shared_slot_store(&s1, cb); /* the block sits in both */
  arts_shared_ptr_t a = arts_shared_slot_load(&s0);
  arts_shared_ptr_t b = arts_shared_slot_load(&s1);
  switch (order) {
  case 0: /* references first */
    arts_shared_release(&a);
    arts_shared_release(&b);
    CHECK(!dead(o), "C0: deleted while two slots hold it");
    arts_shared_slot_store(&s0, NULL);
    CHECK(!dead(o), "C0: deleted while a slot holds it");
    arts_shared_slot_store(&s1, NULL);
    break;
  case 1: /* a reference given back between the two removals */
    arts_shared_slot_store(&s1, NULL);
    arts_shared_release(&a);
    CHECK(!dead(o), "C1: deleted while a slot holds it");
    arts_shared_release(&b);
    CHECK(!dead(o), "C1: deleted while a slot holds it");
    arts_shared_slot_store(&s0, NULL);
    break;
  case 2: /* slots first */
    arts_shared_slot_store(&s0, NULL);
    arts_shared_slot_store(&s1, NULL);
    CHECK(!dead(o), "C2: deleted under two loaded references");
    arts_shared_release(&b);
    CHECK(!dead(o), "C2: deleted under a loaded reference");
    arts_shared_release(&a);
    break;
  default: /* one of each, crossed */
    arts_shared_release(&b);
    arts_shared_slot_store(&s0, NULL);
    CHECK(!dead(o), "C3: deleted under a loaded reference and a slot");
    arts_shared_slot_store(&s1, NULL);
    CHECK(!dead(o), "C3: deleted under a loaded reference");
    arts_shared_release(&a);
    break;
  }
  CHECK(dead(o) == 1, "C%d: not deleted at the end", order);
}

static void part_d(void) {
  _Atomic(arts_shared_slot_t) s;
  slot_init(&s);
  obj_t *o = make_obj();
  arts_shared_slot_store(&s, arts_shared_make(o, del_obj));
  arts_shared_ptr_t first = arts_shared_slot_load(&s); /* of the first stay */
  arts_shared_ptr_t out = arts_shared_slot_exchange(&s, NULL);
  arts_shared_slot_store(&s, out); /* the same block again */
  arts_shared_ptr_t second = arts_shared_slot_load(&s);
  CHECK(second == first, "D: the block stored again is another");
  arts_shared_release(&first);
  CHECK(!dead(o), "D: deleted while stored again");
  arts_shared_slot_store(&s, NULL);
  CHECK(!dead(o), "D: deleted under a reference of the second stay");
  arts_shared_release(&second);
  CHECK(dead(o) == 1, "D: not deleted at the end");
}

/* ── (E) ─────────────────────────────────────────────────────────────────── */
enum { E_LOADERS = 6, E_WRITERS = 3, E_ITERS = 60000, E_HOLD = 5 };
static _Atomic(arts_shared_slot_t) g_s[2];
static _Atomic(int) g_stop;

static void *e_loader(void *arg) {
  uint64_t x = (uint64_t)(uintptr_t)arg * 0x9E3779B97F4A7C15ull + 1u;
  arts_shared_ptr_t h[E_HOLD] = {0};
  while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    int k = (int)(x % E_HOLD);
    if (h[k] != NULL) {
      touch(h[k]);
      arts_shared_release(&h[k]);
    }
    h[k] = arts_shared_slot_load(&g_s[(x >> 8) & 1u]);
    if (h[k] != NULL && ((x >> 9) & 3u) == 0) {
      arts_shared_ptr_t c = arts_shared_copy(h[k]);
      touch(c);
      arts_shared_release(&c);
    }
  }
  for (int k = 0; k < E_HOLD; k++) {
    if (h[k] != NULL) {
      touch(h[k]);
      arts_shared_release(&h[k]);
    }
  }
  return NULL;
}

static void *e_writer(void *arg) {
  uint64_t x = (uint64_t)(uintptr_t)arg * 0xD1B54A32D192ED03ull + 7u;
  for (int i = 0; i < E_ITERS; i++) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    _Atomic(arts_shared_slot_t) *s = &g_s[x & 1u], *other = &g_s[(x & 1u) ^ 1u];
    switch ((x >> 4) % 5) {
    case 0: /* a new block in */
      arts_shared_slot_store(s, arts_shared_make(make_obj(), del_obj));
      break;
    case 1: { /* the block of one slot stored into the other as well */
      arts_shared_ptr_t h = arts_shared_slot_load(s);
      arts_shared_slot_store(other, h);
      break;
    }
    case 2: { /* taken out and stored again */
      arts_shared_ptr_t h = arts_shared_slot_exchange(s, NULL);
      if (h != NULL) {
        touch(h);
      }
      arts_shared_slot_store((x >> 9) & 1u ? s : other, h);
      break;
    }
    case 3: { /* replaced only if still there */
      arts_shared_ptr_t h = arts_shared_slot_load(s);
      arts_shared_ptr_t nw = arts_shared_make(make_obj(), del_obj);
      if (!arts_shared_slot_compare_exchange(s, h, nw)) {
        arts_shared_release(&nw);
      }
      if (h != NULL) {
        arts_shared_release(&h);
      }
      break;
    }
    default:
      arts_shared_slot_store(s, NULL);
      break;
    }
  }
  return NULL;
}

static void part_e(void) {
  slot_init(&g_s[0]);
  slot_init(&g_s[1]);
  atomic_store_explicit(&g_stop, 0, memory_order_relaxed);
  pthread_t l[E_LOADERS], w[E_WRITERS];
  for (int i = 0; i < E_LOADERS; i++) {
    pthread_create(&l[i], NULL, e_loader, (void *)(uintptr_t)(i + 1));
  }
  for (int i = 0; i < E_WRITERS; i++) {
    pthread_create(&w[i], NULL, e_writer, (void *)(uintptr_t)(i + 1));
  }
  for (int i = 0; i < E_WRITERS; i++) {
    pthread_join(w[i], NULL);
  }
  atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
  for (int i = 0; i < E_LOADERS; i++) {
    pthread_join(l[i], NULL);
  }
  arts_shared_slot_store(&g_s[0], NULL);
  arts_shared_slot_store(&g_s[1], NULL);
}

int main(void) {
  part_a();
  part_b(1, B_HELD); /* every reference back, then the slot emptied */
  part_b(0, B_HELD);
  part_b(1, 0);          /* the slot emptied first */
  part_b(0, B_HELD / 3); /* emptied with references on both sides of it */
  part_b(1, 70000);
  for (int order = 0; order < 4; order++) {
    part_c(order);
  }
  part_d();
  part_e();
  uint64_t made = atomic_load_explicit(&g_made, memory_order_relaxed);
  uint64_t deleted = atomic_load_explicit(&g_deleted, memory_order_relaxed);
  CHECK(made == deleted, "%" PRIu64 " objects made, %" PRIu64 " deleted", made,
        deleted);
  for (obj_t *o = atomic_load_explicit(&g_all, memory_order_acquire);
       o != NULL;) {
    obj_t *next = o->next;
    free(o);
    o = next;
  }
  if (g_fail) {
    return 1;
  }
  printf("PASS " TEST_NAME " (%" PRIu64 " objects)\n", made);
  return 0;
}

void *arts_calloc_aligned(size_t nmemb, size_t size, size_t align) {
  void *p = NULL;
  if (posix_memalign(&p, align, nmemb * size) != 0) {
    abort();
  }
  memset(p, 0, nmemb * size);
  return p;
}
void arts_free(void *ptr) { free(ptr); }
