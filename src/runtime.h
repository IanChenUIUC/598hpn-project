#pragma once

#include <qthread/qthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

// Qthreads, one worker per shepherd; loops run by a fixed number of runner
// tasks per worker, pulling chunks from a shared counter
namespace rt {

inline size_t num_workers = 0;
inline size_t runners_per_worker = 1;

// threads = 0 -> every CPU in the affinity mask; QT_CPUBIND overrides
inline void init(int threads, size_t runners) {
  if (threads <= 0) {
    cpu_set_t allowed;
    threads = sched_getaffinity(0, sizeof(allowed), &allowed) == 0
                  ? CPU_COUNT(&allowed)
                  : 1;
  }
  if (!std::getenv("QT_CPUBIND")) {
    std::string count = std::to_string(threads);
    setenv("QT_NUM_SHEPHERDS", count.c_str(), 1);
    setenv("QT_NUM_WORKERS_PER_SHEPHERD", "1", 1);
  }
  setenv("QT_STACK_SIZE", "262144", 0);
  if (qthread_initialize() != 0) {
    std::fprintf(stderr, "qthread_initialize failed\n");
    std::exit(1);
  }
  if (qthread_num_workers() != qthread_num_shepherds()) {
    std::fprintf(
        stderr,
        "expected one worker per shepherd, got %d workers on %d shepherds\n",
        int(qthread_num_workers()), int(qthread_num_shepherds()));
    std::exit(1);
  }
  num_workers = qthread_num_shepherds();
  runners_per_worker = std::max<size_t>(runners, 1);
}

inline void finalize() { qthread_finalize(); }

inline size_t num_runners() { return num_workers * runners_per_worker; }

namespace detail {

template <class F> struct loop {
  std::atomic<size_t> next{0};
  size_t chunks = 0;
  F *body = nullptr;
};

template <class F> struct runner {
  loop<F> *work;
  size_t id;
};

template <class F> aligned_t run(void *arg) {
  auto *r = static_cast<runner<F> *>(arg);
  for (;;) {
    size_t chunk = r->work->next.fetch_add(1, std::memory_order_relaxed);
    if (chunk >= r->work->chunks)
      break;
    (*r->work->body)(chunk, r->id);
  }
  return 0;
}

} // namespace detail

// body(chunk, runner) for each chunk in [0, chunks), runner in [0,
// num_runners()); returns once all are done. not reentrant
template <class F> void parallel_for(size_t chunks, F &&body) {
  using B = std::remove_reference_t<F>;
  if (chunks == 0)
    return;
  detail::loop<B> work;
  work.chunks = chunks;
  work.body = &body;
  size_t count = std::min(num_runners(), chunks);
  std::vector<detail::runner<B>> runners(count);
  std::vector<aligned_t> done(count);
  for (size_t r = 0; r < count; r++) {
    runners[r] = {&work, r};
    qthread_fork_to(detail::run<B>, &runners[r], &done[r],
                    static_cast<qthread_shepherd_id_t>(r % num_workers));
  }
  for (aligned_t &d : done) {
    aligned_t value;
    qthread_readFF(&value, &d);
  }
}

// f(i) for i in [0, n), in chunks of grain
template <class F> void for_range(size_t n, size_t grain, F &&f) {
  size_t chunks = (n + grain - 1) / grain;
  parallel_for(chunks, [&](size_t chunk, size_t) {
    size_t end = std::min(n, (chunk + 1) * grain);
    for (size_t i = chunk * grain; i < end; i++)
      f(i);
  });
}

} // namespace rt
