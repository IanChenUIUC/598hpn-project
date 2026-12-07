// Parlay scheduler plugin backed by Qthreads. Installed over
// parlay/internal/scheduler_plugins/tbb.h in a copy of parlay and selected with
// -DPARLAY_TBB. Assumes one worker per shepherd, set through QT_CPUBIND.
//
// Loop splitting follows parlay's fork_join_scheduler in scheduler.h.

#ifndef PARLAY_INTERNAL_SCHEDULER_PLUGINS_TBB_H_
#define PARLAY_INTERNAL_SCHEDULER_PLUGINS_TBB_H_

#include <qthread/qthread.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>

namespace parlay {

// IWYU pragma: private, include "../../parallel.h"

namespace internal {

inline void ensure_qthreads() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (qthread_initialize() != 0) {
      std::fprintf(stderr, "qthread_initialize failed\n");
      std::abort();
    }
  });
}

} // namespace internal

inline size_t num_workers() {
  internal::ensure_qthreads();
  return qthread_num_workers();
}

inline size_t worker_id() {
  internal::ensure_qthreads();
  return qthread_shep();
}

template <typename Lf, typename Rf>
inline void par_do(Lf &&left, Rf &&right, bool) {
  static_assert(std::is_invocable_v<Lf &&>);
  static_assert(std::is_invocable_v<Rf &&>);
  internal::ensure_qthreads();
  using R = std::remove_reference_t<Rf>;
  aligned_t done;
  qthread_fork(
      [](void *arg) -> aligned_t {
        (*static_cast<R *>(arg))();
        return 0;
      },
      std::addressof(right), &done);
  std::forward<Lf>(left)();
  aligned_t value;
  qthread_readFF(&value, &done);
}

namespace internal {

template <typename F>
size_t qthreads_get_granularity(size_t start, size_t end, F &f) {
  size_t done = 0;
  size_t sz = 1;
  unsigned long long ticks = 0;
  do {
    sz = (std::min)(sz, end - (start + done));
    auto tstart = std::chrono::steady_clock::now();
    for (size_t i = 0; i < sz; i++)
      f(start + done + i);
    auto tstop = std::chrono::steady_clock::now();
    ticks = static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(tstop - tstart)
            .count());
    done += sz;
    sz *= 2;
  } while (ticks < 1000 && done < (end - start));
  return done;
}

template <typename F>
void qthreads_parfor(size_t start, size_t end, F &f, size_t granularity) {
  if ((end - start) <= granularity) {
    for (size_t i = start; i < end; i++)
      f(i);
  } else {
    size_t n = end - start;
    size_t mid = start + (9 * (n + 1)) / 16;
    par_do([&]() { qthreads_parfor(start, mid, f, granularity); },
           [&]() { qthreads_parfor(mid, end, f, granularity); }, false);
  }
}

} // namespace internal

template <typename F>
inline void parallel_for(size_t start, size_t end, F &&f, long granularity,
                         bool) {
  static_assert(std::is_invocable_v<F &, size_t>);
  if (start + 1 == end) {
    f(start);
  } else if ((end - start) <= static_cast<size_t>(granularity)) {
    for (size_t i = start; i < end; i++)
      f(i);
  } else if (end > start) {
    size_t grain = static_cast<size_t>(granularity);
    if (grain == 0) {
      size_t done = internal::qthreads_get_granularity(start, end, f);
      grain = (std::max)(done, (end - start) / (128 * num_workers()));
      start += done;
    }
    internal::qthreads_parfor(start, end, f, grain);
  }
}

template <typename... Fs> void execute_with_scheduler(Fs...) {
  struct Illegal {};
  static_assert((std::is_same_v<Illegal, Fs> && ...),
                "parlay::execute_with_scheduler is not available with the "
                "Qthreads plugin");
}

} // namespace parlay

#endif // PARLAY_INTERNAL_SCHEDULER_PLUGINS_TBB_H_
