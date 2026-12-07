#pragma once

#include <boost/fiber/all.hpp>
#include <mutex>
#include <thread>
#include <vector>

#include "common.h"

struct FiberBackend {
  struct Waiter {
    boost::fibers::mutex m;
    boost::fibers::condition_variable cv;
    bool ready = false;
    size_t suspends = 0;

    void wait() {
      std::unique_lock<boost::fibers::mutex> lk(m);
      if (!ready) {
        ++suspends;
        cv.wait(lk, [&] { return ready; });
      }
      ready = false;
    }
    void notify() {
      std::lock_guard<boost::fibers::mutex> lk(m);
      ready = true;
      cv.notify_one();
    }
  };

  static inline constexpr size_t kStackBytes = 64 * 1024;

  static inline int workers = 0;
  static inline std::vector<std::thread> threads;
  static inline pthread_barrier_t barrier;
  static inline boost::fibers::mutex done_m;
  static inline boost::fibers::condition_variable done_cv;
  static inline bool done = false;

  static void join_scheduler() {
    boost::fibers::use_scheduling_algorithm<boost::fibers::algo::work_stealing>(
        workers, false);
    pthread_barrier_wait(&barrier);
  }

  static void init(int w) {
    workers = w;
    pthread_barrier_init(&barrier, nullptr, w);
    pin_to(kWorkerCpus[0]);
    for (int i = 1; i < w; i++) {
      threads.emplace_back([i] {
        pin_to(kWorkerCpus[i]);
        join_scheduler();
        {
          std::unique_lock<boost::fibers::mutex> lk(done_m);
          done_cv.wait(lk, [] { return done; });
        }
        verify_cpu(kWorkerCpus[i]);
      });
    }
    join_scheduler();
  }

  static void finalize() {
    {
      std::lock_guard<boost::fibers::mutex> lk(done_m);
      done = true;
      done_cv.notify_all();
    }
    for (auto &t : threads)
      t.join();
    verify_cpu(kWorkerCpus[0]);
  }

  template <class Fn> static boost::fibers::fiber spawn(Fn fn) {
    return boost::fibers::fiber(boost::fibers::launch::post, std::allocator_arg,
                                boost::fibers::fixedsize_stack(kStackBytes),
                                std::move(fn));
  }

  template <class F> static void range(size_t s, size_t e, F &f) {
    if (e - s == 1) {
      f(s);
      return;
    }
    size_t m = s + (e - s) / 2;
    auto left = spawn([&, s, m] { range(s, m, f); });
    range(m, e, f);
    left.join();
  }

  template <class F> static void parallel_for(size_t n, F f) {
    if (n == 0)
      return;
    auto root = spawn([&] { range(0, n, f); });
    root.join();
  }
};
