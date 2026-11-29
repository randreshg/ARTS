/******************************************************************************
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License").           **
******************************************************************************/

/* A cache-only descriptor in front of an unmapped page.  Its span starts at
 * the highest address aligned for the descriptor that lets the span end at or
 * before the page, so at most align - 1 mapped bytes lie between the span and
 * the page.  An access at or past the page faults in every build.  The bytes
 * before it hold a fill that reads as neither zero nor a usable pointer, the
 * free checks that none of them changed, and under AddressSanitizer they are
 * poisoned: a write there fails the run in every build, a read there is
 * reported under AddressSanitizer and elsewhere fails the run only when its
 * value is used as a pointer.  guard_stub_check_outside() fails the run when
 * a field the oracle is for lies inside the span.
 *
 * guard_stub_free releases a guard stub's mapping and frees any other
 * pointer with free().
 */
#ifndef ARTS_TESTS_UNIT_GUARD_STUB_H
#define ARTS_TESTS_UNIT_GUARD_STUB_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#endif

#define GUARD_STUB_MAX 8

#define GUARD_STUB_FILL 0xA5

static struct {
  void *stub;
  void *base;
  size_t len;
  size_t span;
  size_t slack;
} g_guard_stubs[GUARD_STUB_MAX];

/* `span` zeroed bytes at an `align`-aligned address, the bytes up to the
 * unmapped page after them the fill. */
static void *guard_stub_alloc(size_t span, size_t align) {
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  size_t body = (span + page - 1u) / page * page;
  size_t len = body + page;
  void *base = mmap(NULL, len, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) {
    printf("FAIL guard_stub: no memory for a guarded descriptor\n");
    fflush(stdout);
    _exit(1);
  }
  char *guard = (char *)base + body;
  if (mprotect(guard, page, PROT_NONE) != 0) {
    printf("FAIL guard_stub: the guard page cannot be protected\n");
    fflush(stdout);
    _exit(1);
  }
  char *start = (char *)((uintptr_t)(guard - span) & ~(uintptr_t)(align - 1u));
  for (int i = 0; i < GUARD_STUB_MAX; i++) {
    if (g_guard_stubs[i].stub == NULL) {
      g_guard_stubs[i].stub = start;
      g_guard_stubs[i].base = base;
      g_guard_stubs[i].len = len;
      g_guard_stubs[i].span = span;
      g_guard_stubs[i].slack = (size_t)(guard - start) - span;
      memset(start + span, GUARD_STUB_FILL, g_guard_stubs[i].slack);
#if defined(__SANITIZE_ADDRESS__)
      ASAN_POISON_MEMORY_REGION(start + span, g_guard_stubs[i].slack);
#endif
      return start;
    }
  }
  printf("FAIL guard_stub: too many live guarded descriptors\n");
  fflush(stdout);
  _exit(1);
}

static void guard_stub_free(void *p) {
  for (int i = 0; i < GUARD_STUB_MAX; i++) {
    if (g_guard_stubs[i].stub == p && p != NULL) {
      const unsigned char *fill =
          (const unsigned char *)p + g_guard_stubs[i].span;
#if defined(__SANITIZE_ADDRESS__)
      ASAN_UNPOISON_MEMORY_REGION(fill, g_guard_stubs[i].slack);
#endif
      for (size_t b = 0; b < g_guard_stubs[i].slack; b++) {
        if (fill[b] != GUARD_STUB_FILL) {
          printf("FAIL guard_stub: byte %zu past the cache-only span of %zu "
                 "bytes was written\n",
                 b, g_guard_stubs[i].span);
          fflush(stdout);
          _exit(1);
        }
      }
      (void)munmap(g_guard_stubs[i].base, g_guard_stubs[i].len);
      g_guard_stubs[i].stub = NULL;
      return;
    }
  }
  free(p);
}

/* Fails the run unless `offset` lies outside the span. */
static void guard_stub_check_outside(const char *field, size_t offset,
                                     size_t span) {
  if (offset < span) {
    printf("FAIL guard_stub: %s at offset %zu lies inside the cache-only "
           "span [0, %zu): a read of it would be served\n",
           field, offset, span);
    fflush(stdout);
    _exit(1);
  }
}

/* The home's round fields must lie outside the cache-only span. */
#ifdef ARTS_RETIRED_HOME_REGISTRY
#define GUARD_STUB_CHECK_LAYOUT(span)                                          \
  do {                                                                         \
    guard_stub_check_outside(                                                  \
        "destroy_round", offsetof(struct arts_db_s, destroy_round), (span));   \
    guard_stub_check_outside(                                                  \
        "destroy_round.registry",                                              \
        offsetof(struct arts_db_s, destroy_round) +                            \
            offsetof(struct arts_db_destroy_round_s, registry),                \
        (span));                                                               \
  } while (0)
#else
#define GUARD_STUB_CHECK_LAYOUT(span)                                          \
  guard_stub_check_outside("destroy_round",                                    \
                           offsetof(struct arts_db_s, destroy_round), (span))
#endif

#endif
