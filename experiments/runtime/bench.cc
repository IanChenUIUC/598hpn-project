// Usage: bench test1 <rounds>
//        bench test2 <compute_ns> <tasks>
//
// test1 runs one task that repeatedly issues an access completing immediately
// and waits for it. Prints one "key value" pair per line:
//   round_ns          mean time per access round trip
//   suspend_fraction  share of waits that actually suspended
//   migrations        rounds that resumed on a different CPU
//   poller_idle       fraction of poller time with nothing to complete
//   pin_ok            1 if every thread stayed on its assigned CPU
//
// test2 runs many tasks, each computing for compute_ns and then waiting on an
// access that completes after kAccessNs. Prints, in addition to the above:
//   ratio             throughput per core as a fraction of 1/compute
//   overhead_ns       core time per task beyond compute_ns
//   access_min_ns     shortest observed access
//   access_mean_ns    mean observed access
//   interleave_min    across workers, the smallest share of accesses during
//                     which that worker started another task
//   poller_late_ns    mean delay past the deadline before completion
//
// Both tests also print peak_rss_mb.

#include <sys/resource.h>

#include <cstring>
#include <thread>

#include "common.h"

#if defined(BACKEND_FIBER)
#include "backend_fiber.h"
using Backend = FiberBackend;
#elif defined(BACKEND_TBB)
#include "backend_tbb.h"
using Backend = TbbBackend;
#elif defined(BACKEND_SPIN)
#include "backend_thread.h"
using Backend = ThreadBackend<SpinWaiter>;
#elif defined(BACKEND_PTHREAD)
#include "backend_thread.h"
using Backend = ThreadBackend<CondvarWaiter>;
#else
#error "define BACKEND_FIBER, BACKEND_TBB, BACKEND_SPIN or BACKEND_PTHREAD"
#endif

static constexpr int kWorkers = 5;

static void test1(size_t rounds, double cpn) {
  static Poller<Backend::Waiter> poller;
  std::thread poller_thread([] { poller.run(); });

  uint64_t elapsed = 0;
  size_t suspends = 0;
  size_t migrations = 0;
  Backend::parallel_for(1, [&](size_t) {
    Backend::Waiter w;
    int cpu = sched_getcpu();
    uint64_t start = now();
    for (size_t r = 0; r < rounds; r++) {
      poller.enqueue(&w, now());
      w.wait();
      int c = sched_getcpu();
      if (c != cpu) {
        ++migrations;
        cpu = c;
      }
    }
    elapsed = now() - start;
    suspends = w.suspends;
  });

  poller.stop();
  poller_thread.join();

  std::printf("round_ns %.1f\n", elapsed / cpn / rounds);
  std::printf("suspend_fraction %.4f\n", double(suspends) / rounds);
  std::printf("migrations %zu\n", migrations);
  std::printf("poller_idle %.4f\n",
              double(poller.idle_cycles) / poller.total_cycles);
}

static constexpr double kAccessNs = 2500;

// long-lived claiming loops per worker; bounds how many tasks can be suspended
// at once
static constexpr size_t kRunnersPerWorker = 64;

struct alignas(64) CpuStats {
  std::atomic<uint64_t> started{0};
  std::atomic<uint64_t> interleaved{0};
  uint64_t accesses = 0;
  uint64_t access_cycles = 0;
  uint64_t access_min = UINT64_MAX;
  uint64_t suspends = 0;
};

static CpuStats cpu_stats[64];

static void test2(double compute_ns, size_t tasks, double cpn) {
  static Poller<Backend::Waiter> poller;
  std::thread poller_thread([] { poller.run(); });

  uint64_t compute = uint64_t(compute_ns * cpn);
  uint64_t delay = uint64_t(kAccessNs * cpn);

  auto task = [&] {
    Backend::Waiter w;
    int cpu = sched_getcpu();
    cpu_stats[cpu].started.fetch_add(1, std::memory_order_relaxed);

    uint64_t until = now() + compute;
    while (now() < until) {
    }

    uint64_t seen = cpu_stats[cpu].started.load(std::memory_order_relaxed);
    uint64_t t0 = now();
    poller.enqueue(&w, t0 + delay);
    w.wait();
    uint64_t dt = now() - t0;

    if (cpu_stats[cpu].started.load(std::memory_order_relaxed) > seen) {
      cpu_stats[cpu].interleaved.fetch_add(1, std::memory_order_relaxed);
    }
    CpuStats &end = cpu_stats[sched_getcpu()];
    ++end.accesses;
    end.access_cycles += dt;
    if (dt < end.access_min)
      end.access_min = dt;
    end.suspends += w.suspends;
  };

  std::atomic<size_t> next{0};
  uint64_t start = now();
  Backend::parallel_for(kRunnersPerWorker * kWorkers, [&](size_t) {
    while (next.fetch_add(1, std::memory_order_relaxed) < tasks)
      task();
  });
  uint64_t elapsed = now() - start;

  poller.stop();
  poller_thread.join();

  uint64_t accesses = 0, access_cycles = 0, access_min = UINT64_MAX,
           suspends = 0;
  double interleave_min = 1;
  for (int cpu : kWorkerCpus) {
    const CpuStats &s = cpu_stats[cpu];
    accesses += s.accesses;
    access_cycles += s.access_cycles;
    if (s.access_min < access_min)
      access_min = s.access_min;
    suspends += s.suspends;
    uint64_t started = s.started.load();
    double share = started ? double(s.interleaved.load()) / started : 0;
    if (share < interleave_min)
      interleave_min = share;
  }

  double elapsed_ns = elapsed / cpn;
  double per_task_ns = elapsed_ns * kWorkers / tasks;
  std::printf("accesses %zu\n", size_t(accesses));
  std::printf("ratio %.4f\n", compute_ns / per_task_ns);
  std::printf("overhead_ns %.1f\n", per_task_ns - compute_ns);
  std::printf("access_min_ns %.1f\n", access_min / cpn);
  std::printf("access_mean_ns %.1f\n", access_cycles / cpn / accesses);
  std::printf("suspend_fraction %.4f\n", double(suspends) / tasks);
  std::printf("interleave_min %.4f\n", interleave_min);
  std::printf("poller_idle %.4f\n",
              double(poller.idle_cycles) / poller.total_cycles);
  std::printf("poller_late_ns %.1f\n",
              poller.lateness_cycles / cpn / poller.notified);
}

int main(int argc, char **argv) {
  bool is_test1 = argc == 3 && std::strcmp(argv[1], "test1") == 0;
  bool is_test2 = argc == 4 && std::strcmp(argv[1], "test2") == 0;
  if (!is_test1 && !is_test2) {
    std::fprintf(stderr,
                 "usage: %s test1 <rounds> | test2 <compute_ns> <tasks>\n",
                 argv[0]);
    return 2;
  }
  double cpn = cycles_per_ns();
  Backend::init(kWorkers);
  if (is_test1) {
    test1(std::strtoull(argv[2], nullptr, 10), cpn);
  } else {
    test2(std::strtod(argv[2], nullptr), std::strtoull(argv[3], nullptr, 10),
          cpn);
  }
  Backend::finalize();
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  std::printf("peak_rss_mb %.1f\n", usage.ru_maxrss / 1024.0);
  std::printf("pin_ok %d\n", pin_ok.load() ? 1 : 0);
}
