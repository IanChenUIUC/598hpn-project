#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_scheduler_observer.h>

#include <atomic>
#include <cstdint>

#include "common.h"

struct TbbBackend {
  struct Waiter {
    static constexpr uintptr_t kEmpty = 0;
    static constexpr uintptr_t kNotified = 1;

    // kEmpty, kNotified, or the suspend point of the parked task.
    std::atomic<uintptr_t> state{kEmpty};
    size_t suspends = 0;

    void wait() {
      if (state.load(std::memory_order_acquire) != kNotified) {
        tbb::task::suspend([this](tbb::task::suspend_point tag) {
          ++suspends;
          uintptr_t expected = kEmpty;
          if (!state.compare_exchange_strong(expected,
                                             reinterpret_cast<uintptr_t>(tag),
                                             std::memory_order_acq_rel)) {
            tbb::task::resume(tag);
          }
        });
      }
      state.store(kEmpty, std::memory_order_relaxed);
    }

    void notify() {
      uintptr_t old = state.exchange(kNotified, std::memory_order_acq_rel);
      if (old != kEmpty)
        tbb::task::resume(reinterpret_cast<tbb::task::suspend_point>(old));
    }
  };

  class Pinner : public tbb::task_scheduler_observer {
  public:
    explicit Pinner(tbb::task_arena &arena)
        : tbb::task_scheduler_observer(arena) {
      observe(true);
    }

    void on_scheduler_entry(bool) override {
      assigned_cpu() =
          kWorkerCpus[tbb::this_task_arena::current_thread_index()];
      pin_to(assigned_cpu());
    }

    void on_scheduler_exit(bool) override { verify_cpu(assigned_cpu()); }

  private:
    static int &assigned_cpu() {
      static thread_local int cpu = -1;
      return cpu;
    }
  };

  static inline tbb::task_arena *arena = nullptr;
  static inline Pinner *pinner = nullptr;

  static void init(int w) {
    arena = new tbb::task_arena(w, 1);
    arena->initialize();
    pinner = new Pinner(*arena);
  }

  static void finalize() {
    pinner->observe(false);
    delete pinner;
    delete arena;
  }

  template <class F> static void parallel_for(size_t n, F f) {
    arena->execute([&] {
      tbb::parallel_for(
          tbb::blocked_range<size_t>(0, n, 1),
          [&](const tbb::blocked_range<size_t> &r) {
            for (size_t i = r.begin(); i != r.end(); ++i)
              f(i);
          },
          tbb::simple_partitioner());
    });
  }
};
