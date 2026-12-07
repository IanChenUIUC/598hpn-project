// Usage: ucx_check <width 32|64> <mode atomic|racy> <increments_per_rank>
//
// MPI alongside a process's own UCX context, on 3 ranks: ranks 1, 2 increment a
// counter on rank 0 over UCX; rank 0 only progresses. atomic: CSWAP increments.
// racy: get then put, so updates can be lost.
//
// Rank 1 prints the transports UCX chose, then rank 0 prints the line:
//   width W mode M expected E counter C lost L retries R bad_get B
// Exits nonzero if a get of a known value failed, or if mode atomic lost
// updates.

#include <mpi.h>
#include <ucp/api/ucp.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static constexpr uint64_t kKnown = 0xA5A5A5A5A5A5A5A5ULL;

struct Region {
  uint64_t counter;
  uint64_t known;
};

struct Peer {
  ucp_ep_h ep;
  ucp_rkey_h rkey;
  uint64_t remote_addr;
};

static ucp_worker_h worker;

void check(ucs_status_t status, const char *what) {
  if (status == UCS_OK)
    return;
  std::fprintf(stderr, "%s failed: %s\n", what, ucs_status_string(status));
  MPI_Abort(MPI_COMM_WORLD, 1);
}

void wait_for(ucp_worker_h w, ucs_status_ptr_t request) {
  if (request == nullptr)
    return;
  if (UCS_PTR_IS_ERR(request))
    check(UCS_PTR_STATUS(request), "operation");
  ucs_status_t status;
  do {
    ucp_worker_progress(w);
    status = ucp_request_check_status(request);
  } while (status == UCS_INPROGRESS);
  ucp_request_free(request);
  check(status, "operation");
}

template <class T> T remote_get(const Peer &peer) {
  T value;
  ucp_request_param_t param{};
  wait_for(worker, ucp_get_nbx(peer.ep, &value, sizeof(T), peer.remote_addr,
                               peer.rkey, &param));
  return value;
}

template <class T> void remote_put(const Peer &peer, T value) {
  ucp_request_param_t param{};
  wait_for(worker, ucp_put_nbx(peer.ep, &value, sizeof(T), peer.remote_addr,
                               peer.rkey, &param));
}

// -> the target's value before the operation
template <class T> T remote_cas(const Peer &peer, T expected, T desired) {
  T compare = expected;
  T result = desired;
  ucp_request_param_t param{};
  param.op_attr_mask =
      UCP_OP_ATTR_FIELD_DATATYPE | UCP_OP_ATTR_FIELD_REPLY_BUFFER;
  param.datatype = ucp_dt_make_contig(sizeof(T));
  param.reply_buffer = &result;
  wait_for(worker, ucp_atomic_op_nbx(peer.ep, UCP_ATOMIC_OP_CSWAP, &compare, 1,
                                     peer.remote_addr, peer.rkey, &param));
  return result;
}

void progress_through_barrier() {
  MPI_Request barrier;
  MPI_Ibarrier(MPI_COMM_WORLD, &barrier);
  int done = 0;
  while (!done) {
    ucp_worker_progress(worker);
    MPI_Test(&barrier, &done, MPI_STATUS_IGNORE);
  }
}

template <class T>
int run(bool atomic, uint64_t increments, const Peer &counter,
        const Peer &known, Region *region, int rank, const char *mode) {
  uint64_t bad_get = 0;
  uint64_t retries = 0;
  if (rank != 0) {
    if (remote_get<T>(known) != static_cast<T>(kKnown))
      bad_get = 1;
    if (rank == 1) {
      ucp_ep_print_info(counter.ep, stdout);
      std::fflush(stdout);
    }
  }
  progress_through_barrier();

  if (rank != 0) {
    if (atomic) {
      T current = remote_get<T>(counter);
      for (uint64_t k = 0; k < increments; k++) {
        for (;;) {
          T seen = remote_cas<T>(counter, current, static_cast<T>(current + 1));
          if (seen == current) {
            current = static_cast<T>(current + 1);
            break;
          }
          current = seen;
          ++retries;
        }
      }
    } else {
      for (uint64_t k = 0; k < increments; k++) {
        remote_put<T>(counter, static_cast<T>(remote_get<T>(counter) + 1));
      }
    }
    ucp_request_param_t param{};
    wait_for(worker, ucp_worker_flush_nbx(worker, &param));
  }
  progress_through_barrier();

  uint64_t total_retries = 0;
  uint64_t total_bad_get = 0;
  MPI_Reduce(&retries, &total_retries, 1, MPI_UINT64_T, MPI_SUM, 0,
             MPI_COMM_WORLD);
  MPI_Reduce(&bad_get, &total_bad_get, 1, MPI_UINT64_T, MPI_SUM, 0,
             MPI_COMM_WORLD);

  int failed = 0;
  if (rank == 0) {
    uint64_t value = *reinterpret_cast<volatile T *>(&region->counter);
    uint64_t expected = increments * 2;
    uint64_t lost = expected - value;
    std::printf("width %zu mode %s expected %llu counter %llu lost %llu "
                "retries %llu bad_get %llu\n",
                sizeof(T) * 8, mode, (unsigned long long)expected,
                (unsigned long long)value, (unsigned long long)lost,
                (unsigned long long)total_retries,
                (unsigned long long)total_bad_get);
    std::fflush(stdout);
    failed = (total_bad_get != 0 || (atomic && value != expected)) ? 1 : 0;
  }
  MPI_Bcast(&failed, 1, MPI_INT, 0, MPI_COMM_WORLD);
  return failed;
}

int main(int argc, char **argv) {
  if (argc != 4 || (std::strcmp(argv[2], "atomic") != 0 &&
                    std::strcmp(argv[2], "racy") != 0)) {
    std::fprintf(
        stderr,
        "usage: %s <width 32|64> <mode atomic|racy> <increments_per_rank>\n",
        argv[0]);
    return 2;
  }
  int width = std::atoi(argv[1]);
  bool atomic = std::strcmp(argv[2], "atomic") == 0;
  uint64_t increments = std::strtoull(argv[3], nullptr, 10);
  if (width != 32 && width != 64) {
    std::fprintf(stderr, "width must be 32 or 64\n");
    return 2;
  }

  int provided;
  MPI_Init_thread(&argc, &argv, MPI_THREAD_MULTIPLE, &provided);
  if (provided < MPI_THREAD_MULTIPLE) {
    std::fprintf(stderr, "MPI_THREAD_MULTIPLE not provided: %d\n", provided);
    MPI_Abort(MPI_COMM_WORLD, 1);
  }
  int rank, nranks;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  MPI_Comm_size(MPI_COMM_WORLD, &nranks);
  if (nranks != 3) {
    std::fprintf(stderr, "expected 3 ranks, got %d\n", nranks);
    MPI_Abort(MPI_COMM_WORLD, 1);
  }

  ucp_params_t params{};
  params.field_mask = UCP_PARAM_FIELD_FEATURES;
  params.features = UCP_FEATURE_RMA | UCP_FEATURE_AMO32 | UCP_FEATURE_AMO64;
  ucp_context_h context;
  check(ucp_init(&params, nullptr, &context), "ucp_init");

  ucp_worker_params_t worker_params{};
  worker_params.field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE;
  worker_params.thread_mode = UCS_THREAD_MODE_SINGLE;
  check(ucp_worker_create(context, &worker_params, &worker),
        "ucp_worker_create");

  Region *region = nullptr;
  ucp_mem_h memh = nullptr;
  ucp_address_t *address = nullptr;
  size_t address_size = 0;
  void *packed_rkey = nullptr;
  size_t packed_rkey_size = 0;
  uint64_t base = 0;

  if (rank == 0) {
    region = static_cast<Region *>(std::aligned_alloc(4096, 4096));
    region->counter = 0;
    region->known = kKnown;
    base = reinterpret_cast<uintptr_t>(region);

    ucp_mem_map_params_t map{};
    map.field_mask =
        UCP_MEM_MAP_PARAM_FIELD_ADDRESS | UCP_MEM_MAP_PARAM_FIELD_LENGTH;
    map.address = region;
    map.length = 4096;
    check(ucp_mem_map(context, &map, &memh), "ucp_mem_map");
    check(ucp_rkey_pack(context, memh, &packed_rkey, &packed_rkey_size),
          "ucp_rkey_pack");
    check(ucp_worker_get_address(worker, &address, &address_size),
          "ucp_worker_get_address");
  }

  MPI_Bcast(&base, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD);
  uint64_t sizes[2] = {address_size, packed_rkey_size};
  MPI_Bcast(sizes, 2, MPI_UINT64_T, 0, MPI_COMM_WORLD);
  std::vector<char> address_bytes(sizes[0]);
  std::vector<char> rkey_bytes(sizes[1]);
  if (rank == 0) {
    std::memcpy(address_bytes.data(), address, sizes[0]);
    std::memcpy(rkey_bytes.data(), packed_rkey, sizes[1]);
  }
  MPI_Bcast(address_bytes.data(), static_cast<int>(sizes[0]), MPI_BYTE, 0,
            MPI_COMM_WORLD);
  MPI_Bcast(rkey_bytes.data(), static_cast<int>(sizes[1]), MPI_BYTE, 0,
            MPI_COMM_WORLD);

  Peer counter{nullptr, nullptr, base + offsetof(Region, counter)};
  Peer known{nullptr, nullptr, base + offsetof(Region, known)};
  if (rank != 0) {
    ucp_ep_params_t ep_params{};
    ep_params.field_mask = UCP_EP_PARAM_FIELD_REMOTE_ADDRESS;
    ep_params.address = reinterpret_cast<ucp_address_t *>(address_bytes.data());
    check(ucp_ep_create(worker, &ep_params, &counter.ep), "ucp_ep_create");
    check(ucp_ep_rkey_unpack(counter.ep, rkey_bytes.data(), &counter.rkey),
          "ucp_ep_rkey_unpack");
    known.ep = counter.ep;
    known.rkey = counter.rkey;
  }

  int failed = width == 32 ? run<uint32_t>(atomic, increments, counter, known,
                                           region, rank, argv[2])
                           : run<uint64_t>(atomic, increments, counter, known,
                                           region, rank, argv[2]);

  if (rank != 0) {
    ucp_rkey_destroy(counter.rkey);
    ucp_request_param_t param{};
    wait_for(worker, ucp_ep_close_nbx(counter.ep, &param));
  }
  progress_through_barrier();

  if (rank == 0) {
    ucp_worker_release_address(worker, address);
    ucp_rkey_buffer_release(packed_rkey);
    check(ucp_mem_unmap(context, memh), "ucp_mem_unmap");
    std::free(region);
  }
  ucp_worker_destroy(worker);
  ucp_cleanup(context);
  MPI_Finalize();
  return failed;
}
