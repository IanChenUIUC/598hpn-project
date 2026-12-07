#pragma once

#include <mpi.h>
#include <qthread/qthread.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>
#include <ygm/comm.hpp>

#include "machine.h"
#include "runtime.h"

namespace delegation_detail {

constexpr uint32_t kMaxArrays = 64;

// access awaiting its reply; the issuer blocks until full is filled
struct pending {
  aligned_t full;
  uint64_t value;
};

// owner-side handlers for one array, indexed by array id
struct array_slot {
  std::atomic<void *> array{nullptr};
  uint64_t (*read)(void *, uint64_t) = nullptr;
  bool (*cas)(void *, uint64_t, uint64_t, uint64_t) = nullptr;
};

inline int rank = 0;
inline int ranks = 1;
inline ygm::comm *comm = nullptr;
inline array_slot slots[kMaxArrays];
inline std::atomic<bool> stopping{false};
inline aligned_t poller_done;
// requests this rank sent since reset_counters
inline uint64_t reads = 0, cases = 0;

template <class T> uint64_t to_bits(T value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(T));
  return bits;
}

template <class T> T from_bits(uint64_t bits) {
  T value;
  std::memcpy(&value, &bits, sizeof(T));
  return value;
}

template <class T> T load(T &x) {
  return std::atomic_ref<T>(x).load(std::memory_order_relaxed);
}

template <class T> bool compare_swap(T &x, T expected, T desired) {
  return std::atomic_ref<T>(x).compare_exchange_strong(expected, desired);
}

template <class A> uint64_t slot_read(void *a, uint64_t i) {
  return to_bits(load(static_cast<A *>(a)->local(i)));
}

template <class A>
bool slot_cas(void *a, uint64_t i, uint64_t expected, uint64_t desired) {
  using T = typename A::value_type;
  return compare_swap(static_cast<A *>(a)->local(i), from_bits<T>(expected),
                      from_bits<T>(desired));
}

inline void complete(uintptr_t reply, uint64_t value) {
  auto *p = reinterpret_cast<pending *>(reply);
  p->value = value;
  qthread_fill(&p->full);
}

inline uint64_t wait(pending &p) {
  aligned_t ignored;
  qthread_readFF(&ignored, &p.full);
  return p.value;
}

template <class T> T remote_read(int dest, uint32_t array, uint64_t index) {
  auto on_owner = [](ygm::comm *c, int source, uint32_t array, uint64_t index,
                     uintptr_t reply) {
    const array_slot &s = slots[array];
    void *a = s.array.load(std::memory_order_acquire);
    T value = from_bits<T>(s.read(a, index));
    auto on_reply = [](T value, uintptr_t reply) {
      complete(reply, to_bits(value));
    };
    c->async(source, on_reply, value, reply);
  };
  reads++;
  pending p{};
  qthread_empty(&p.full);
  comm->async(dest, on_owner, rank, array, index,
              reinterpret_cast<uintptr_t>(&p));
  return from_bits<T>(wait(p));
}

template <class T>
bool remote_cas(int dest, uint32_t array, uint64_t index, T expected,
                T desired) {
  auto on_owner = [](ygm::comm *c, int source, uint32_t array, uint64_t index,
                     T expected, T desired, uintptr_t reply) {
    const array_slot &s = slots[array];
    void *a = s.array.load(std::memory_order_acquire);
    bool won = s.cas(a, index, to_bits(expected), to_bits(desired));
    auto on_reply = [](bool won, uintptr_t reply) { complete(reply, won); };
    c->async(source, on_reply, won, reply);
  };
  cases++;
  pending p{};
  qthread_empty(&p.full);
  comm->async(dest, on_owner, rank, array, index, expected, desired,
              reinterpret_cast<uintptr_t>(&p));
  return wait(p) != 0;
}

// progresses comm until finalize, so messages move while runners wait
inline aligned_t poll(void *) {
  while (!stopping.load(std::memory_order_acquire)) {
    comm->local_progress();
    qthread_yield();
  }
  return 0;
}

} // namespace delegation_detail

// Delegation: one rank per core (YGM's model), each one Qthreads worker running
// the runners + a poll task. Arrays sit in per-machine MPI shared windows.
// read/cas on the machine -> CPU atomics; elsewhere -> YGM message to owner(i),
// which does the access and replies while the issuer waits.
// collectives start with comm->barrier(): a rank blocked in MPI can't answer
// requests
struct delegation_strategy {
  template <class T> struct array_state {
    uint32_t id = 0;
    machine::window w;
  };

  // threads in {0, 1}: one worker per rank
  static void init(int *argc, char ***argv, int threads, size_t runners) {
    namespace d = delegation_detail;
    int provided;
    MPI_Init_thread(argc, argv, MPI_THREAD_MULTIPLE, &provided);
    if (provided < MPI_THREAD_MULTIPLE) {
      std::fprintf(stderr, "MPI_THREAD_MULTIPLE not provided\n");
      MPI_Abort(MPI_COMM_WORLD, 1);
    }
    if (threads > 1) {
      std::fprintf(stderr, "delegation runs one worker per rank; use more "
                           "ranks instead of -t\n");
      MPI_Abort(MPI_COMM_WORLD, 2);
    }
    MPI_Comm_rank(MPI_COMM_WORLD, &d::rank);
    MPI_Comm_size(MPI_COMM_WORLD, &d::ranks);
    machine::split(d::rank);
    rt::init(1, runners);
    d::comm = new ygm::comm(MPI_COMM_WORLD);
    qthread_fork_to(d::poll, nullptr, &d::poller_done, 0);
  }

  static void finalize() {
    namespace d = delegation_detail;
    d::stopping.store(true, std::memory_order_release);
    aligned_t ignored;
    qthread_readFF(&ignored, &d::poller_done);
    delete d::comm;
    rt::finalize();
    machine::free();
    MPI_Finalize();
  }

  // allocates this rank's piece of the machine's window; returns the machine
  // range's start
  template <class A> static typename A::value_type *attach(A &a) {
    namespace d = delegation_detail;
    using T = typename A::value_type;
    d::comm->barrier();
    uint32_t id = 0;
    while (id < d::kMaxArrays &&
           d::slots[id].array.load(std::memory_order_relaxed))
      id++;
    if (id == d::kMaxArrays) {
      std::fprintf(stderr, "more than %u shared arrays\n", d::kMaxArrays);
      MPI_Abort(MPI_COMM_WORLD, 1);
    }
    a.state().w = machine::allocate<T>(a.last() - a.first());
    d::slots[id].read = d::slot_read<A>;
    d::slots[id].cas = d::slot_cas<A>;
    d::slots[id].array.store(&a, std::memory_order_release);
    a.state().id = id;
    d::comm->barrier();
    return static_cast<T *>(a.state().w.base);
  }

  template <class A> static void detach(A &a) {
    namespace d = delegation_detail;
    d::comm->barrier();
    d::slots[a.state().id].array.store(nullptr, std::memory_order_release);
    machine::release(a.state().w);
  }

  // network operations this rank issued since reset_counters(): (name, count),
  // the same names on every rank. messages counts requests and replies, sends
  // the MPI sends YGM made of them
  static std::vector<std::pair<const char *, uint64_t>> counters() {
    namespace d = delegation_detail;
    const auto &stats = d::comm->stats();
    return {{"remote_reads", d::reads},
            {"remote_cas", d::cases},
            {"messages", stats.get_async_count()},
            {"sends", stats.get_isend_count()},
            {"send_bytes", stats.get_isend_bytes()}};
  }
  static void reset_counters() {
    namespace d = delegation_detail;
    d::reads = 0;
    d::cases = 0;
    d::comm->stats_reset();
  }

  static int rank() { return delegation_detail::rank; }
  static int ranks() { return delegation_detail::ranks; }
  static int first_machine_rank() { return machine::first_rank; }
  static int machine_ranks() { return machine::ranks; }

  static uint64_t sum(uint64_t value) {
    namespace d = delegation_detail;
    uint64_t total;
    machine::sync();
    d::comm->barrier();
    MPI_Allreduce(&value, &total, 1, MPI_UINT64_T, MPI_SUM, MPI_COMM_WORLD);
    machine::sync();
    return total;
  }

  static double sum(double value) {
    namespace d = delegation_detail;
    double total;
    machine::sync();
    d::comm->barrier();
    MPI_Allreduce(&value, &total, 1, MPI_DOUBLE, MPI_SUM, MPI_COMM_WORLD);
    machine::sync();
    return total;
  }

  // ids grouped by owner -> the ids this rank owns
  static std::vector<uint32_t>
  exchange(std::vector<std::vector<uint32_t>> &by_owner) {
    namespace d = delegation_detail;
    machine::sync();
    d::comm->barrier();
    int n = ranks();
    std::vector<int> send_counts(n), send_displs(n), recv_counts(n),
        recv_displs(n);
    std::vector<uint32_t> send;
    for (int r = 0; r < n; r++) {
      send_displs[r] = static_cast<int>(send.size());
      send_counts[r] = static_cast<int>(by_owner[r].size());
      send.insert(send.end(), by_owner[r].begin(), by_owner[r].end());
    }
    MPI_Alltoall(send_counts.data(), 1, MPI_INT, recv_counts.data(), 1, MPI_INT,
                 MPI_COMM_WORLD);
    int total = 0;
    for (int r = 0; r < n; r++) {
      recv_displs[r] = total;
      total += recv_counts[r];
    }
    std::vector<uint32_t> recv(total);
    MPI_Alltoallv(send.data(), send_counts.data(), send_displs.data(),
                  MPI_UINT32_T, recv.data(), recv_counts.data(),
                  recv_displs.data(), MPI_UINT32_T, MPI_COMM_WORLD);
    machine::sync();
    return recv;
  }

  template <class A> static typename A::value_type read(A &a, uint64_t i) {
    namespace d = delegation_detail;
    if (a.on_machine(i))
      return d::load(a.local(i));
    return d::remote_read<typename A::value_type>(a.owner(i), a.state().id, i);
  }

  template <class A, class T>
  static bool cas(A &a, uint64_t i, T expected, T desired) {
    namespace d = delegation_detail;
    if (a.on_machine(i))
      return d::compare_swap(a.local(i), expected, desired);
    return d::remote_cas(a.owner(i), a.state().id, i, expected, desired);
  }
};
