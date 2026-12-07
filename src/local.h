#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "runtime.h"

// everything on one rank: read/cas -> CPU atomics
struct local_strategy {
  template <class T> struct array_state {
    std::unique_ptr<T[]> data;
  };

  static void init(int *, char ***, int threads, size_t runners) {
    rt::init(threads, runners);
  }
  static void finalize() { rt::finalize(); }

  template <class A> static typename A::value_type *attach(A &a) {
    a.state().data.reset(new typename A::value_type[a.size()]);
    return a.state().data.get();
  }
  template <class A> static void detach(A &) {}

  // no network operations
  static std::vector<std::pair<const char *, uint64_t>> counters() {
    return {};
  }
  static void reset_counters() {}

  static int rank() { return 0; }
  static int ranks() { return 1; }
  static int first_machine_rank() { return 0; }
  static int machine_ranks() { return 1; }

  static uint64_t sum(uint64_t value) { return value; }
  static double sum(double value) { return value; }

  // ids grouped by owner -> the ids this rank owns
  static std::vector<uint32_t>
  exchange(std::vector<std::vector<uint32_t>> &by_owner) {
    return std::move(by_owner[0]);
  }

  template <class A> static typename A::value_type read(A &a, uint64_t i) {
    using T = typename A::value_type;
    return std::atomic_ref<T>(a.local(i)).load(std::memory_order_relaxed);
  }

  template <class A, class T>
  static bool cas(A &a, uint64_t i, T expected, T desired) {
    return std::atomic_ref<T>(a.local(i))
        .compare_exchange_strong(expected, desired);
  }
};
