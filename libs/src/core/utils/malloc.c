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
/* Thin wrappers over the active allocator (mimalloc when ARTS_MALLOC_MIMALLOC,
 * else the C library).  Validation is delegated to the allocator wherever it
 * already does it.  Under the C library an overflow (nmemb*size) and a bad
 * alignment (zero / not a power of two) both surface as a NULL return, which
 * the wrappers turn into a fatal error.  Under mimalloc a bad alignment, and
 * an aligned request too large to serve, are an invalid argument, which the
 * allocator error report the registered pool installs turns into an abort
 * before anything returns; only an unaligned request too large and an
 * nmemb*size overflow return NULL, which the wrappers make fatal.  The only
 * ARTS-level guards are the size==0 -> NULL contract and a uniform minimum
 * alignment, so over-alignment behaves identically regardless of which
 * allocator the build selected.
 *
 * No per-allocation bookkeeping header is stored: the allocator already tracks
 * every block's size internally (it must, for free to work).  The
 * memory-footprint counter counts blocks: under mimalloc the bytes of the
 * whole block, rounding, padding and the slack before an aligned pointer
 * included, which the allocation and the free report themselves; under the C
 * library the block's usable bytes, the one size it tells.  Either is a
 * property of the block for as long as it lives, whatever pointer into it the
 * caller holds, so a free subtracts what its allocation added.  Aligned
 * allocations use the allocator's native aligned entry points, which return a
 * directly-freeable pointer — no manual over-allocate-and-offset, no stored
 * base; arts_realloc yields only the base allocator alignment (an over-aligned
 * block must not be grown through realloc; nothing in the tree does). */
#include "arts/utils/malloc.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "arts/defs.h"
#include "arts/system/print.h"

#ifdef ARTS_MALLOC_MIMALLOC
#include <mimalloc.h>
#define ARTS_SYS_USABLE(p) mi_usable_size(p)
#else
#include <malloc.h> /* malloc_usable_size */
#define ARTS_SYS_USABLE(p) malloc_usable_size(p)
#endif

/* Uniform minimum (and base) alignment.  Every power-of-two >= ALIGNMENT is
 * also a multiple of sizeof(void*), which is exactly posix_memalign's extra
 * requirement, so the two allocator backends accept the same alignment set. */
#define ALIGNMENT 16

/* The allocator's calls.  With the memory footprint compiled in, each also
 * reports the size of the block it allocated or freed in *block, which it
 * leaves alone when it returns NULL; without it, *block is not written.
 *
 * An alignment is validated by the allocator: the C library returns NULL for
 * an invalid (zero / non-power-of-two) one, while under mimalloc the allocator
 * error report aborts first.  An overflow of nmemb * size returns NULL. */
#if defined(ARTS_MALLOC_MIMALLOC) && ENABLE_BYTES_MEMORY_FOOTPRINT

static inline void *sys_malloc(size_t size, size_t *block) {
  return mi_umalloc(size, block);
}
static inline void *sys_calloc(size_t nmemb, size_t size, size_t *block) {
  return mi_ucalloc(nmemb, size, block);
}
static inline void *sys_malloc_aligned(size_t size, size_t align,
                                       size_t *block) {
  return mi_umalloc_aligned(size, align, block);
}
static inline void *sys_calloc_aligned(size_t nmemb, size_t size, size_t align,
                                       size_t *block) {
  if (size > SIZE_MAX / nmemb) {
    return NULL;
  }
  return mi_uzalloc_aligned(nmemb * size, align, block);
}
static inline void *sys_realloc(void *ptr, size_t size, size_t *old_block,
                                size_t *block) {
  return mi_urealloc(ptr, size, old_block, block);
}
static inline void sys_free(void *ptr, size_t *block) { mi_ufree(ptr, block); }

#elif defined(ARTS_MALLOC_MIMALLOC)

static inline void *sys_malloc(size_t size, size_t *block) {
  (void)block;
  return mi_malloc(size);
}
static inline void *sys_calloc(size_t nmemb, size_t size, size_t *block) {
  (void)block;
  return mi_calloc(nmemb, size);
}
static inline void *sys_malloc_aligned(size_t size, size_t align,
                                       size_t *block) {
  (void)block;
  return mi_malloc_aligned(size, align);
}
static inline void *sys_calloc_aligned(size_t nmemb, size_t size, size_t align,
                                       size_t *block) {
  (void)block;
  return mi_calloc_aligned(nmemb, size, align);
}
static inline void *sys_realloc(void *ptr, size_t size, size_t *old_block,
                                size_t *block) {
  (void)old_block;
  (void)block;
  return mi_realloc(ptr, size);
}
static inline void sys_free(void *ptr, size_t *block) {
  (void)block;
  mi_free(ptr);
}

#else

static inline void sys_block(void *p, size_t *block) {
#if ENABLE_BYTES_MEMORY_FOOTPRINT
  if (p != NULL) {
    *block = ARTS_SYS_USABLE(p);
  }
#else
  (void)p;
  (void)block;
#endif
}
static inline void *sys_malloc(size_t size, size_t *block) {
  void *p = malloc(size);
  sys_block(p, block);
  return p;
}
static inline void *sys_calloc(size_t nmemb, size_t size, size_t *block) {
  void *p = calloc(nmemb, size);
  sys_block(p, block);
  return p;
}
static inline void *sys_malloc_aligned(size_t size, size_t align,
                                       size_t *block) {
  void *p = NULL;
  if (posix_memalign(&p, align, size) != 0) {
    return NULL;
  }
  sys_block(p, block);
  return p;
}
static inline void *sys_calloc_aligned(size_t nmemb, size_t size, size_t align,
                                       size_t *block) {
  if (size > SIZE_MAX / nmemb) {
    return NULL;
  }
  void *p = sys_malloc_aligned(nmemb * size, align, block);
  if (p != NULL) {
    memset(p, 0, nmemb * size);
  }
  return p;
}
static inline void *sys_realloc(void *ptr, size_t size, size_t *old_block,
                                size_t *block) {
  sys_block(ptr, old_block); /* before the call frees it */
  void *p = realloc(ptr, size);
  sys_block(p, block);
  return p;
}
static inline void sys_free(void *ptr, size_t *block) {
  sys_block(ptr, block);
  free(ptr);
}

#endif

void *arts_malloc(size_t size) {
  if (!size) {
    return NULL;
  }
  size_t block = 0;
  void *p = sys_malloc(size, &block);
  if (!p) {
    ARTS_ERROR("arts_malloc: out of memory (size=%zu)", size);
  }
  INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
  return p;
}

void *arts_malloc_aligned(size_t size, size_t align) {
  if (!size) {
    return NULL;
  }
  if (align < ALIGNMENT) {
    ARTS_ERROR("arts_malloc_aligned: align %zu below minimum %d", align,
               ALIGNMENT);
  }
  size_t block = 0;
  void *p = sys_malloc_aligned(size, align, &block);
  if (!p) {
    ARTS_ERROR("arts_malloc_aligned: bad alignment or out of memory "
               "(size=%zu, align=%zu)",
               size, align);
  }
  INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
  return p;
}

void *arts_calloc(size_t nmemb, size_t size) {
  if (!nmemb || !size) {
    return NULL;
  }
  size_t block = 0;
  void *p = sys_calloc(nmemb, size, &block);
  if (!p) {
    ARTS_ERROR("arts_calloc: out of memory or overflow (nmemb=%zu, size=%zu)",
               nmemb, size);
  }
  INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
  return p;
}

void *arts_calloc_aligned(size_t nmemb, size_t size, size_t align) {
  if (!nmemb || !size) {
    return NULL;
  }
  if (align < ALIGNMENT) {
    ARTS_ERROR("arts_calloc_aligned: align %zu below minimum %d", align,
               ALIGNMENT);
  }
  size_t block = 0;
  void *p = sys_calloc_aligned(nmemb, size, align, &block);
  if (!p) {
    ARTS_ERROR("arts_calloc_aligned: bad alignment, overflow, or out of memory "
               "(nmemb=%zu, size=%zu, align=%zu)",
               nmemb, size, align);
  }
  INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
  return p;
}

void *arts_realloc(void *ptr, size_t size) {
  if (!ptr) {
    return arts_malloc(size);
  }
  if (!size) {
    arts_free(ptr);
    return NULL;
  }
  size_t old_block = 0;
  size_t block = 0;
  void *p = sys_realloc(ptr, size, &old_block, &block);
  if (!p) {
    ARTS_ERROR("arts_realloc: out of memory (size=%zu)", size);
  }
  DECREMENT_BYTES_MEMORY_FOOTPRINT_BY(old_block);
  INCREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
  return p;
}

void arts_free(void *ptr) {
  if (!ptr) {
    return;
  }
  size_t block = 0;
  sys_free(ptr, &block);
  DECREMENT_BYTES_MEMORY_FOOTPRINT_BY(block);
}

size_t arts_malloc_usable_size(void *ptr) {
  return ptr != NULL ? ARTS_SYS_USABLE(ptr) : 0;
}
