// SPDX-License-Identifier: Apache-2.0
//
// The two calls around a synchronizing atomic from a C++ unit, for which arts.h
// declares them alone: an EDT makes the pair, and so does the program's own
// thread before the runtime starts.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "arts.h"

#ifdef ARTS_DB_SYNC_OUTSTANDING_BITS
#error "a C++ unit sees the two calls' prototypes and nothing behind them"
#endif

static std::atomic<int> g_failed{1};

extern "C" int arts_app_exit_status(void) {
  return g_failed.load(std::memory_order_relaxed);
}

// depv[0]: F, written.
static void storer(uint32_t, const uint64_t *, uint32_t,
                   arts_edt_dep_t depv[]) {
  auto *f = static_cast<std::atomic<uint64_t> *>(depv[0].ptr);
  for (uint64_t i = 0; i < 16u; i++) {
    arts_db_sync_before_store(depv[0].guid);
    uint64_t was = f->fetch_add(1u, std::memory_order_acq_rel);
    arts_db_sync_after_load();
    if (was != i) {
      std::printf("FAIL: db_sync_calls_cxx: the word lost an update\n");
      return;
    }
  }
  g_failed.store(0, std::memory_order_relaxed);
}

static void done(uint32_t, const uint64_t *, uint32_t, arts_edt_dep_t *) {
  if (g_failed.load(std::memory_order_relaxed) == 0) {
    std::printf("PASS: db_sync_calls_cxx\n");
  }
  arts_shutdown();
}

extern "C" void main_edt(uint32_t, const uint64_t *, uint32_t,
                         arts_edt_dep_t *) {
  void *p = nullptr;
  arts_db_hint_t home{};
  arts_guid_t f =
      arts_db_create(&p, sizeof(uint64_t), ARTS_DB, ARTS_DB_PROP_NONE, &home);
  std::memset(p, 0, sizeof(uint64_t));
  arts_db_release(f);
  arts_edt_hint_t h{};
  h.worker = ARTS_HINT_ANY_WORKER;
  arts_event_hint_t once{};
  once.latch = 1;
  arts_guid_t over = arts_event_create(&once);
  arts_guid_t end = arts_edt_create(done, 0, nullptr, 1u, nullptr, &h);
  arts_add_dependence(over, end, 0, DB_MODE_SCALAR);
  h.completion_event = over;
  arts_guid_t s = arts_edt_create(storer, 0, nullptr, 1u, nullptr, &h);
  arts_add_dependence(f, s, 0, DB_MODE_RW);
}

int main(int argc, char **argv) {
  arts_db_sync_before_store(NULL_GUID);
  arts_db_sync_after_load();
  return arts_rt(argc, argv);
}
