// Usage: switch_cost context <rounds>
//        switch_cost tbb <rounds>
//        switch_cost qthreads <rounds>
//
// Single-core cost of one suspend and resume, with no helper thread.
//   context  a boost::context fiber and its parent switch back and forth; one
//            round is one switch away and one switch back
//   tbb      two tasks in a one-thread arena each suspend and resume the other;
//            one round is one tbb::task::suspend and one tbb::task::resume
//   qthreads two qthreads on one worker alternate through full/empty bits; one
//            round is one blocking read and the fill that wakes it
//
// Prints round_ns, peak_rss_mb and pin_ok.

#include <sys/resource.h>

#include <boost/context/fiber.hpp>
#include <cstring>
#include <oneapi/tbb/parallel_invoke.h>
#include <oneapi/tbb/task.h>
#include <oneapi/tbb/task_arena.h>
#include <qthread/qthread.h>
#include <string>

#include "common.h"

namespace ctx = boost::context;

static uint64_t run_context(size_t rounds) {
  size_t count = 0;
  ctx::fiber f{[&](ctx::fiber &&sink) {
    while (count < rounds) {
      ++count;
      sink = std::move(sink).resume();
    }
    return std::move(sink);
  }};
  uint64_t start = now();
  while (count < rounds)
    f = std::move(f).resume();
  uint64_t elapsed = now() - start;
  f = std::move(f).resume();
  return elapsed;
}

static uint64_t run_tbb(size_t rounds) {
  tbb::task_arena arena(1, 1);
  tbb::task::suspend_point parked = nullptr;
  size_t steps = 0;
  bool done = false;

  auto body = [&] {
    while (!done) {
      if (steps >= rounds) {
        done = true;
        auto other = parked;
        parked = nullptr;
        if (other)
          tbb::task::resume(other);
        break;
      }
      ++steps;
      tbb::task::suspend([&](tbb::task::suspend_point tag) {
        auto other = parked;
        parked = tag;
        if (other)
          tbb::task::resume(other);
      });
    }
  };

  uint64_t start = now();
  arena.execute([&] { tbb::parallel_invoke(body, body); });
  return now() - start;
}

struct QthreadsPingPong {
  aligned_t first;
  aligned_t second;
  size_t loops;
};

static aligned_t qthreads_first(void *arg) {
  auto *s = static_cast<QthreadsPingPong *>(arg);
  aligned_t value;
  for (size_t i = 0; i < s->loops; i++) {
    qthread_fill(&s->second);
    qthread_readFE(&value, &s->first);
  }
  verify_cpu(kWorkerCpus[0]);
  return 0;
}

static aligned_t qthreads_second(void *arg) {
  auto *s = static_cast<QthreadsPingPong *>(arg);
  aligned_t value;
  for (size_t i = 0; i < s->loops; i++) {
    qthread_readFE(&value, &s->second);
    qthread_fill(&s->first);
  }
  verify_cpu(kWorkerCpus[0]);
  return 0;
}

static uint64_t run_qthreads(size_t rounds) {
  setenv("QT_CPUBIND", std::to_string(kWorkerCpus[0]).c_str(), 1);
  if (qthread_initialize() != 0) {
    std::fprintf(stderr, "qthread_initialize failed\n");
    std::exit(1);
  }
  static QthreadsPingPong state;
  state.loops = rounds / 2;
  qthread_empty(&state.first);
  qthread_empty(&state.second);

  aligned_t done_first, done_second, value;
  uint64_t start = now();
  qthread_fork(qthreads_first, &state, &done_first);
  qthread_fork(qthreads_second, &state, &done_second);
  qthread_readFF(&value, &done_first);
  qthread_readFF(&value, &done_second);
  uint64_t elapsed = now() - start;
  qthread_finalize();
  return elapsed;
}

int main(int argc, char **argv) {
  bool is_context = argc == 3 && std::strcmp(argv[1], "context") == 0;
  bool is_tbb = argc == 3 && std::strcmp(argv[1], "tbb") == 0;
  bool is_qthreads = argc == 3 && std::strcmp(argv[1], "qthreads") == 0;
  if (!is_context && !is_tbb && !is_qthreads) {
    std::fprintf(stderr, "usage: %s context|tbb|qthreads <rounds>\n", argv[0]);
    return 2;
  }
  size_t rounds = std::strtoull(argv[2], nullptr, 10);
  double cpn = cycles_per_ns();
  pin_to(kWorkerCpus[0]);

  uint64_t elapsed = is_context ? run_context(rounds)
                     : is_tbb   ? run_tbb(rounds)
                                : run_qthreads(rounds);
  verify_cpu(kWorkerCpus[0]);

  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  std::printf("round_ns %.1f\n", elapsed / cpn / rounds);
  std::printf("peak_rss_mb %.1f\n", usage.ru_maxrss / 1024.0);
  std::printf("pin_ok %d\n", pin_ok.load() ? 1 : 0);
}
