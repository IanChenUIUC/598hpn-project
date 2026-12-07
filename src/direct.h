#pragma once

#include <mpi.h>
#include <qthread/qthread.h>
#include <ucp/api/ucp.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "machine.h"
#include "runtime.h"

namespace direct_detail {

inline int rank = 0;
inline int ranks = 1;
inline ucp_context_h context = nullptr;
inline ucp_worker_h worker = nullptr;
inline std::vector<ucp_ep_h> endpoints;
inline std::atomic<bool> stopping{false};
inline aligned_t poller_done;
// UCX operations this rank issued since reset_counters
inline uint64_t gets = 0, cswaps = 0;

inline void check(ucs_status_t status, const char *what) {
  if (status == UCS_OK)
    return;
  std::fprintf(stderr, "%s failed: %s\n", what, ucs_status_string(status));
  MPI_Abort(MPI_COMM_WORLD, 1);
}

// waits by progressing the worker; for callers outside tasks
inline void wait_for(ucs_status_ptr_t request) {
  if (request == nullptr)
    return;
  if (UCS_PTR_IS_ERR(request))
    check(UCS_PTR_STATUS(request), "operation");
  ucs_status_t status;
  do {
    ucp_worker_progress(worker);
    status = ucp_request_check_status(request);
  } while (status == UCS_INPROGRESS);
  ucp_request_free(request);
  check(status, "operation");
}

// operation in flight; the issuer blocks until full is filled
struct pending {
  aligned_t full;
  ucs_status_t status;
};

inline void on_complete(void *, ucs_status_t status, void *user) {
  auto *p = static_cast<pending *>(user);
  p->status = status;
  qthread_fill(&p->full);
}

inline ucp_request_param_t task_param(pending &p) {
  ucp_request_param_t param{};
  param.op_attr_mask = UCP_OP_ATTR_FIELD_CALLBACK | UCP_OP_ATTR_FIELD_USER_DATA;
  param.cb.send = on_complete;
  param.user_data = &p;
  return param;
}

// suspends the calling task until request completes
inline void wait_task(ucs_status_ptr_t request, pending &p) {
  if (request == nullptr)
    return;
  if (UCS_PTR_IS_ERR(request))
    check(UCS_PTR_STATUS(request), "operation");
  aligned_t ignored;
  qthread_readFF(&ignored, &p.full);
  ucp_request_free(request);
  check(p.status, "operation");
}

template <class T> T get(int owner, uint64_t address, ucp_rkey_h rkey) {
  gets++;
  T value;
  pending p{};
  qthread_empty(&p.full);
  ucp_request_param_t param = task_param(p);
  wait_task(
      ucp_get_nbx(endpoints[owner], &value, sizeof(T), address, rkey, &param),
      p);
  return value;
}

template <class T>
bool compare_swap(int owner, uint64_t address, ucp_rkey_h rkey, T expected,
                  T desired) {
  cswaps++;
  T compare = expected;
  T result = desired;
  pending p{};
  qthread_empty(&p.full);
  ucp_request_param_t param = task_param(p);
  param.op_attr_mask |=
      UCP_OP_ATTR_FIELD_DATATYPE | UCP_OP_ATTR_FIELD_REPLY_BUFFER;
  param.datatype = ucp_dt_make_contig(sizeof(T));
  param.reply_buffer = &result;
  wait_task(ucp_atomic_op_nbx(endpoints[owner], UCP_ATOMIC_OP_CSWAP, &compare,
                              1, address, rkey, &param),
            p);
  return result == expected;
}

// progresses worker until finalize, so operations complete while runners wait
inline aligned_t poll(void *) {
  while (!stopping.load(std::memory_order_acquire)) {
    ucp_worker_progress(worker);
    qthread_yield();
  }
  return 0;
}

// MPI barrier that keeps progressing UCX: ops the NIC can't do run in software
// on the target's CPU
inline void progress_barrier() {
  MPI_Request barrier;
  MPI_Ibarrier(MPI_COMM_WORLD, &barrier);
  int done = 0;
  while (!done) {
    ucp_worker_progress(worker);
    MPI_Test(&barrier, &done, MPI_STATUS_IGNORE);
  }
}

// every rank's bytes, in rank order
inline std::vector<std::vector<char>> all_gather(const void *bytes,
                                                 size_t size) {
  int n = ranks;
  int mine = static_cast<int>(size);
  std::vector<int> sizes(n), displs(n);
  MPI_Allgather(&mine, 1, MPI_INT, sizes.data(), 1, MPI_INT, MPI_COMM_WORLD);
  int total = 0;
  for (int r = 0; r < n; r++) {
    displs[r] = total;
    total += sizes[r];
  }
  std::vector<char> all(total);
  MPI_Allgatherv(bytes, mine, MPI_BYTE, all.data(), sizes.data(), displs.data(),
                 MPI_BYTE, MPI_COMM_WORLD);
  std::vector<std::vector<char>> out(n);
  for (int r = 0; r < n; r++)
    out[r].assign(all.begin() + displs[r], all.begin() + displs[r] + sizes[r]);
  return out;
}

} // namespace direct_detail

// Direct: one rank per core, each one Qthreads worker running the runners + a
// UCX progress task. Arrays sit in per-machine MPI shared windows, each rank's
// piece registered with UCX. read on the machine -> load; elsewhere -> UCX get.
// cas -> always UCX CSWAP, even on own elements: NIC atomics are atomic only
// w.r.t. each other, not CPU atomics. The issuer waits for completion.
// collectives start with progress_barrier(): emulated ops may need this rank's
// CPU
struct direct_strategy {
  template <class T> struct array_state {
    machine::window w;
    ucp_mem_h memh = nullptr;
    std::vector<uint64_t> address; // rank -> start of its piece
    std::vector<ucp_rkey_h> rkeys; // rank -> its piece's rkey
  };

  // threads in {0, 1}: one worker per rank
  static void init(int *argc, char ***argv, int threads, size_t runners) {
    namespace d = direct_detail;
    int provided;
    MPI_Init_thread(argc, argv, MPI_THREAD_MULTIPLE, &provided);
    if (provided < MPI_THREAD_MULTIPLE) {
      std::fprintf(stderr, "MPI_THREAD_MULTIPLE not provided\n");
      MPI_Abort(MPI_COMM_WORLD, 1);
    }
    if (threads > 1) {
      std::fprintf(
          stderr,
          "direct runs one worker per rank; use more ranks instead of -t\n");
      MPI_Abort(MPI_COMM_WORLD, 2);
    }
    MPI_Comm_rank(MPI_COMM_WORLD, &d::rank);
    MPI_Comm_size(MPI_COMM_WORLD, &d::ranks);
    machine::split(d::rank);
    rt::init(1, runners);

    ucp_params_t params{};
    params.field_mask = UCP_PARAM_FIELD_FEATURES;
    params.features = UCP_FEATURE_RMA | UCP_FEATURE_AMO32 | UCP_FEATURE_AMO64;
    d::check(ucp_init(&params, nullptr, &d::context), "ucp_init");
    ucp_worker_params_t worker_params{};
    worker_params.field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE;
    worker_params.thread_mode = UCS_THREAD_MODE_SINGLE;
    d::check(ucp_worker_create(d::context, &worker_params, &d::worker),
             "ucp_worker_create");

    ucp_address_t *address;
    size_t address_size;
    d::check(ucp_worker_get_address(d::worker, &address, &address_size),
             "ucp_worker_get_address");
    auto addresses = d::all_gather(address, address_size);
    ucp_worker_release_address(d::worker, address);
    d::endpoints.resize(d::ranks);
    for (int r = 0; r < d::ranks; r++) {
      ucp_ep_params_t ep_params{};
      ep_params.field_mask = UCP_EP_PARAM_FIELD_REMOTE_ADDRESS;
      ep_params.address =
          reinterpret_cast<ucp_address_t *>(addresses[r].data());
      d::check(ucp_ep_create(d::worker, &ep_params, &d::endpoints[r]),
               "ucp_ep_create");
    }
    d::progress_barrier();
    qthread_fork_to(d::poll, nullptr, &d::poller_done, 0);
  }

  static void finalize() {
    namespace d = direct_detail;
    d::stopping.store(true, std::memory_order_release);
    aligned_t ignored;
    qthread_readFF(&ignored, &d::poller_done);
    d::progress_barrier();
    for (ucp_ep_h ep : d::endpoints) {
      ucp_request_param_t param{};
      d::wait_for(ucp_ep_close_nbx(ep, &param));
    }
    d::progress_barrier();
    ucp_worker_destroy(d::worker);
    ucp_cleanup(d::context);
    rt::finalize();
    machine::free();
    MPI_Finalize();
  }

  // allocates + registers this rank's piece; returns the machine range's start
  template <class A> static typename A::value_type *attach(A &a) {
    namespace d = direct_detail;
    using T = typename A::value_type;
    auto &s = a.state();
    d::progress_barrier();
    uint64_t count = a.last() - a.first();
    s.w = machine::allocate<T>(count);

    void *packed = nullptr;
    size_t packed_size = 0;
    if (count > 0) {
      ucp_mem_map_params_t map{};
      map.field_mask =
          UCP_MEM_MAP_PARAM_FIELD_ADDRESS | UCP_MEM_MAP_PARAM_FIELD_LENGTH;
      map.address = s.w.own;
      map.length = count * sizeof(T);
      d::check(ucp_mem_map(d::context, &map, &s.memh), "ucp_mem_map");
      d::check(ucp_rkey_pack(d::context, s.memh, &packed, &packed_size),
               "ucp_rkey_pack");
    }
    uint64_t own = reinterpret_cast<uintptr_t>(s.w.own);
    s.address.resize(d::ranks);
    MPI_Allgather(&own, 1, MPI_UINT64_T, s.address.data(), 1, MPI_UINT64_T,
                  MPI_COMM_WORLD);
    auto keys = d::all_gather(packed, packed_size);
    if (packed)
      ucp_rkey_buffer_release(packed);
    s.rkeys.assign(d::ranks, nullptr);
    for (int r = 0; r < d::ranks; r++) {
      if (keys[r].empty())
        continue;
      d::check(ucp_ep_rkey_unpack(d::endpoints[r], keys[r].data(), &s.rkeys[r]),
               "ucp_ep_rkey_unpack");
    }
    return static_cast<T *>(s.w.base);
  }

  template <class A> static void detach(A &a) {
    namespace d = direct_detail;
    auto &s = a.state();
    d::progress_barrier();
    for (ucp_rkey_h rkey : s.rkeys) {
      if (rkey)
        ucp_rkey_destroy(rkey);
    }
    if (s.memh)
      d::check(ucp_mem_unmap(d::context, s.memh), "ucp_mem_unmap");
    machine::release(s.w);
  }

  // network operations this rank issued since reset_counters(): (name, count),
  // the same names on every rank. remote_cas counts every cas, since all go
  // through the card
  static std::vector<std::pair<const char *, uint64_t>> counters() {
    return {{"remote_reads", direct_detail::gets},
            {"remote_cas", direct_detail::cswaps}};
  }
  static void reset_counters() {
    direct_detail::gets = 0;
    direct_detail::cswaps = 0;
  }

  static int rank() { return direct_detail::rank; }
  static int ranks() { return direct_detail::ranks; }
  static int first_machine_rank() { return machine::first_rank; }
  static int machine_ranks() { return machine::ranks; }

  static uint64_t sum(uint64_t value) {
    namespace d = direct_detail;
    uint64_t total;
    machine::sync();
    d::progress_barrier();
    MPI_Allreduce(&value, &total, 1, MPI_UINT64_T, MPI_SUM, MPI_COMM_WORLD);
    machine::sync();
    return total;
  }

  static double sum(double value) {
    namespace d = direct_detail;
    double total;
    machine::sync();
    d::progress_barrier();
    MPI_Allreduce(&value, &total, 1, MPI_DOUBLE, MPI_SUM, MPI_COMM_WORLD);
    machine::sync();
    return total;
  }

  // ids grouped by owner -> the ids this rank owns
  static std::vector<uint32_t>
  exchange(std::vector<std::vector<uint32_t>> &by_owner) {
    namespace d = direct_detail;
    machine::sync();
    d::progress_barrier();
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
    using T = typename A::value_type;
    if (a.on_machine(i))
      return std::atomic_ref<T>(a.local(i)).load(std::memory_order_relaxed);
    int r = a.owner(i);
    auto &s = a.state();
    return direct_detail::get<T>(r, address(a, r, i), s.rkeys[r]);
  }

  template <class A, class T>
  static bool cas(A &a, uint64_t i, T expected, T desired) {
    static_assert(sizeof(T) == 4 || sizeof(T) == 8,
                  "UCX compare-and-swap is 32 or 64 bits");
    int r = a.owner(i);
    auto &s = a.state();
    return direct_detail::compare_swap(r, address(a, r, i), s.rkeys[r],
                                       expected, desired);
  }

private:
  template <class A> static uint64_t address(A &a, int owner, uint64_t i) {
    return a.state().address[owner] +
           (i - a.where().first(owner)) * sizeof(typename A::value_type);
  }
};
