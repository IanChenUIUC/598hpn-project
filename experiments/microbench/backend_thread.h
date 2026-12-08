#pragma once

#include <immintrin.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "common.h"

// control backends: one OS thread per worker, so a wait blocks the worker and
// tasks never interleave
template <class WaiterT> struct ThreadBackend {
  using Waiter = WaiterT;

  static inline int workers = 0;

  static void init(int w) { workers = w; }
  static void finalize() {}

  template <class F> static void parallel_for(size_t n, F f) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < workers; i++) {
      threads.emplace_back([&, i] {
        pin_to(kWorkerCpus[i]);
        size_t j;
        while ((j = next.fetch_add(1)) < n)
          f(j);
        verify_cpu(kWorkerCpus[i]);
      });
    }
    for (auto &t : threads)
      t.join();
  }
};

struct SpinWaiter {
  std::atomic<bool> ready{false};
  size_t suspends = 0;

  void wait() {
    while (!ready.load(std::memory_order_acquire))
      _mm_pause();
    ready.store(false, std::memory_order_relaxed);
  }
  void notify() { ready.store(true, std::memory_order_release); }
};

struct CondvarWaiter {
  std::mutex m;
  std::condition_variable cv;
  bool ready = false;
  size_t suspends = 0;

  void wait() {
    std::unique_lock<std::mutex> lk(m);
    if (!ready) {
      ++suspends;
      cv.wait(lk, [&] { return ready; });
    }
    ready = false;
  }
  void notify() {
    std::lock_guard<std::mutex> lk(m);
    ready = true;
    cv.notify_one();
  }
};
