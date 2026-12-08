#pragma once

#include <pthread.h>
#include <sched.h>
#include <x86intrin.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

inline constexpr int kWorkerCpus[] = {1, 3, 6, 8, 10};
inline constexpr int kPollerCpu = 0;

inline std::atomic<bool> pin_ok{true};

inline uint64_t now() {
  unsigned aux;
  return __rdtscp(&aux);
}

inline double cycles_per_ns() {
  auto t0 = std::chrono::steady_clock::now();
  uint64_t c0 = now();
  while (std::chrono::steady_clock::now() - t0 <
         std::chrono::milliseconds(100)) {
  }
  uint64_t c1 = now();
  auto t1 = std::chrono::steady_clock::now();
  return double(c1 - c0) /
         std::chrono::duration<double, std::nano>(t1 - t0).count();
}

inline void verify_cpu(int cpu) {
  if (sched_getcpu() != cpu)
    pin_ok.store(false);
}

inline void pin_to(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
    std::perror("pthread_setaffinity_np");
    std::exit(1);
  }
  verify_cpu(cpu);
}

// NIC stand-in: completes each access at its deadline by notifying its Waiter
// from a plain OS thread. producers serialized; the poller is the only consumer
template <class Waiter> class Poller {
public:
  void enqueue(Waiter *w, uint64_t deadline) {
    while (lock_.test_and_set(std::memory_order_acquire))
      _mm_pause();
    size_t t = tail_.load(std::memory_order_relaxed);
    while (t - head_.load(std::memory_order_acquire) == kCapacity)
      _mm_pause();
    items_[t & (kCapacity - 1)] = {w, deadline};
    tail_.store(t + 1, std::memory_order_release);
    lock_.clear(std::memory_order_release);
  }

  void run() {
    pin_to(kPollerCpu);
    uint64_t start = now();
    size_t head = 0;
    while (!stop_.load(std::memory_order_relaxed)) {
      uint64_t t0 = now();
      if (head != tail_.load(std::memory_order_acquire)) {
        Item item = items_[head & (kCapacity - 1)];
        if (item.deadline <= t0) {
          head_.store(++head, std::memory_order_release);
          lateness_cycles += t0 - item.deadline;
          ++notified;
          item.waiter->notify();
          continue;
        }
      }
      idle_cycles += now() - t0;
    }
    total_cycles = now() - start;
    verify_cpu(kPollerCpu);
  }

  void stop() { stop_.store(true, std::memory_order_relaxed); }

  uint64_t total_cycles = 0;
  uint64_t idle_cycles = 0;
  uint64_t lateness_cycles = 0;
  uint64_t notified = 0;

private:
  struct Item {
    Waiter *waiter;
    uint64_t deadline;
  };
  static constexpr size_t kCapacity = size_t{1} << 16;

  Item items_[kCapacity];
  alignas(64) std::atomic<size_t> tail_{0};
  alignas(64) std::atomic<size_t> head_{0};
  alignas(64) std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
  alignas(64) std::atomic<bool> stop_{false};
};
