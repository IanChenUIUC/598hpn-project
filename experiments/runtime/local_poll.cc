// Usage: local_poll <compute_ns> <tasks>
//
// Qthreads throughput, each worker completing its own accesses: one polling
// task per worker wakes its tasks once their deadline passes. Each task
// computes compute_ns, then waits on an access that completes after kAccessNs.
// Prints "key value" lines:
//   ratio             throughput per core as a fraction of 1/compute
//   overhead_ns       core time per task beyond compute_ns
//   access_min_ns     shortest observed access
//   access_mean_ns    mean observed access
//   suspend_fraction  share of waits that blocked
//   interleave_min    across workers, the smallest share of accesses during
//                     which that worker started another task
//   polls_per_wake    polling passes per completed access
//   poller_late_ns    mean delay past the deadline before completion
//   peak_rss_mb       peak resident memory
//   pin_ok            1 if every task and worker ran where assigned

#include <qthread/qloop.h>
#include <qthread/qthread.h>
#include <sys/resource.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>

#include "common.h"

static constexpr int kWorkers = 5;
static constexpr double kAccessNs = 2500;
static constexpr size_t kRunnersPerWorker = 64;
static constexpr size_t kCapacity = 1024;

struct Completion {
  aligned_t *slot;
  uint64_t deadline;
};

// used only by the owning worker's tasks, which run one at a time
struct alignas(64) WorkerQueue {
  Completion items[kCapacity];
  size_t head = 0;
  size_t tail = 0;
  uint64_t polls = 0;
  uint64_t fills = 0;
  uint64_t lateness_cycles = 0;
};

struct alignas(64) CpuStats {
  std::atomic<uint64_t> started{0};
  std::atomic<uint64_t> interleaved{0};
  uint64_t accesses = 0;
  uint64_t access_cycles = 0;
  uint64_t access_min = UINT64_MAX;
  uint64_t suspends = 0;
};

static WorkerQueue queues[kWorkers];
static CpuStats cpu_stats[64];
static std::atomic<size_t> next_task{0};
static std::atomic<bool> stop_polling{false};
static size_t total_tasks;
static uint64_t compute_cycles;
static uint64_t access_cycles;

static void run_task(aligned_t *slot) {
  int cpu = sched_getcpu();
  cpu_stats[cpu].started.fetch_add(1, std::memory_order_relaxed);

  uint64_t until = now() + compute_cycles;
  while (now() < until) {
  }

  uint64_t seen = cpu_stats[cpu].started.load(std::memory_order_relaxed);
  uint64_t t0 = now();
  WorkerQueue &q = queues[qthread_shep()];
  q.items[q.tail++ % kCapacity] = {slot, t0 + access_cycles};

  bool blocked = qthread_feb_status(slot) == 0;
  aligned_t value;
  qthread_readFE(&value, slot);
  uint64_t dt = now() - t0;

  if (cpu_stats[cpu].started.load(std::memory_order_relaxed) > seen) {
    cpu_stats[cpu].interleaved.fetch_add(1, std::memory_order_relaxed);
  }
  CpuStats &end = cpu_stats[sched_getcpu()];
  ++end.accesses;
  end.access_cycles += dt;
  if (dt < end.access_min)
    end.access_min = dt;
  if (blocked)
    ++end.suspends;
}

static void runner(size_t, size_t, void *) {
  aligned_t slot;
  qthread_empty(&slot);
  while (next_task.fetch_add(1, std::memory_order_relaxed) < total_tasks)
    run_task(&slot);
  qthread_fill(&slot);
}

static aligned_t poll_worker(void *arg) {
  int index = static_cast<int>(static_cast<WorkerQueue *>(arg) - queues);
  WorkerQueue &q = queues[index];
  if (qthread_shep() != index)
    pin_ok.store(false);
  verify_cpu(kWorkerCpus[index]);

  while (!stop_polling.load(std::memory_order_relaxed)) {
    uint64_t t = now();
    while (q.head != q.tail) {
      Completion c = q.items[q.head % kCapacity];
      if (c.deadline > t)
        break;
      ++q.head;
      q.lateness_cycles += t - c.deadline;
      ++q.fills;
      qthread_fill(c.slot);
    }
    ++q.polls;
    qthread_yield();
  }

  if (qthread_shep() != index)
    pin_ok.store(false);
  verify_cpu(kWorkerCpus[index]);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s <compute_ns> <tasks>\n", argv[0]);
    return 2;
  }
  double compute_ns = std::strtod(argv[1], nullptr);
  total_tasks = std::strtoull(argv[2], nullptr, 10);

  double cpn = cycles_per_ns();
  compute_cycles = uint64_t(compute_ns * cpn);
  access_cycles = uint64_t(kAccessNs * cpn);

  pin_to(kWorkerCpus[0]);
  setenv("QT_CPUBIND", "1:3:6:8:10", 1);
  if (qthread_initialize() != 0) {
    std::fprintf(stderr, "qthread_initialize failed\n");
    return 1;
  }
  if (qthread_num_shepherds() != kWorkers ||
      qthread_num_workers() != kWorkers) {
    std::fprintf(stderr, "expected %d shepherds and workers, got %d and %d\n",
                 kWorkers, int(qthread_num_shepherds()),
                 int(qthread_num_workers()));
    return 1;
  }

  aligned_t poll_done[kWorkers];
  for (int i = 0; i < kWorkers; i++) {
    qthread_fork_to(poll_worker, &queues[i], &poll_done[i], i);
  }

  uint64_t start = now();
  qt_loop(0, kRunnersPerWorker * kWorkers, runner, nullptr);
  uint64_t elapsed = now() - start;

  stop_polling.store(true, std::memory_order_relaxed);
  aligned_t value;
  for (int i = 0; i < kWorkers; i++)
    qthread_readFF(&value, &poll_done[i]);
  qthread_finalize();

  uint64_t accesses = 0, cycles = 0, minimum = UINT64_MAX, suspends = 0;
  double interleave_min = 1;
  for (int cpu : kWorkerCpus) {
    const CpuStats &s = cpu_stats[cpu];
    accesses += s.accesses;
    cycles += s.access_cycles;
    if (s.access_min < minimum)
      minimum = s.access_min;
    suspends += s.suspends;
    uint64_t started = s.started.load();
    double share = started ? double(s.interleaved.load()) / started : 0;
    if (share < interleave_min)
      interleave_min = share;
  }
  if (accesses != total_tasks)
    pin_ok.store(false);

  uint64_t polls = 0, fills = 0, late = 0;
  for (const WorkerQueue &q : queues) {
    polls += q.polls;
    fills += q.fills;
    late += q.lateness_cycles;
  }

  double per_task_ns = (elapsed / cpn) * kWorkers / total_tasks;
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  std::printf("accesses %zu\n", size_t(accesses));
  std::printf("ratio %.4f\n", compute_ns / per_task_ns);
  std::printf("overhead_ns %.1f\n", per_task_ns - compute_ns);
  std::printf("access_min_ns %.1f\n", minimum / cpn);
  std::printf("access_mean_ns %.1f\n", cycles / cpn / accesses);
  std::printf("suspend_fraction %.4f\n", double(suspends) / total_tasks);
  std::printf("interleave_min %.4f\n", interleave_min);
  std::printf("polls_per_wake %.2f\n", double(polls) / fills);
  std::printf("poller_late_ns %.1f\n", late / cpn / fills);
  std::printf("peak_rss_mb %.1f\n", usage.ru_maxrss / 1024.0);
  std::printf("pin_ok %d\n", pin_ok.load() ? 1 : 0);
}
