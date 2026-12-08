// PageRank with libgrape-lite's examples/analytical_apps/pagerank (copied to
// pagerank.h to time each iteration), loaded as run_app loads it for
// "pagerank" (undirected, map partitioner, no rebalancing) but with 4 loading
// threads, damping 0.85, printing on worker 0:
//   load_s <seconds>          reading and partitioning
//   round <r> <seconds>       one line per timed round, after one untimed warm-up
//   iteration <i> <seconds>   per iteration of the last run
//   top <i> <vertex> <rank>   the 10 highest ranks; ties by lower vertex
//
// Usage: mpirun -n P pagerank [--rounds R] [--threads T] [--max_round N]
//          <prefix>
// (reads prefix.v and prefix.e)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gflags/gflags.h>
#include <grape/fragment/immutable_edgecut_fragment.h>
#include <grape/fragment/loader.h>
#include <grape/grape.h>

#include "pagerank.h"

DEFINE_int32(rounds, 3, "timed rounds after the warm-up");
DEFINE_int32(threads, 1, "threads per process");
DEFINE_int32(max_round, 10, "iterations");

using FRAG_T =
    grape::ImmutableEdgecutFragment<int64_t, uint32_t, grape::EmptyType,
                                    grape::EmptyType,
                                    grape::LoadStrategy::kOnlyOut>;
using APP_T = grape::PageRank<FRAG_T>;

constexpr int kTop = 10;

static double seconds(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                       start)
      .count();
}

static bool before(const std::pair<double, int64_t>& a,
                   const std::pair<double, int64_t>& b) {
  return a.first > b.first || (a.first == b.first && a.second < b.second);
}

int main(int argc, char* argv[]) {
  grape::gflags::SetUsageMessage(
      "mpirun -n P pagerank [--rounds R] [--threads T] [--max_round N] "
      "<prefix>");
  grape::gflags::ParseCommandLineFlags(&argc, &argv, true);
  if (argc != 2) {
    grape::gflags::ShowUsageWithFlagsRestrict(argv[0], "pagerank.cc");
    return 1;
  }
  std::string prefix = argv[1];

  grape::InitMPIComm();
  {
    grape::CommSpec comm_spec;
    comm_spec.Init(MPI_COMM_WORLD);
    bool coordinator = comm_spec.worker_id() == grape::kCoordinatorRank;

    grape::LoadGraphSpec graph_spec = grape::DefaultLoadGraphSpec();
    graph_spec.set_directed(false);
    graph_spec.set_rebalance(false, 0);
    graph_spec.partitioner_type = grape::parse_partitioner_type_name("map");
    graph_spec.idxer_type = grape::parse_idxer_type_name("hashmap");
    graph_spec.load_concurrency = 4;

    MPI_Barrier(comm_spec.comm());
    auto start = std::chrono::steady_clock::now();
    auto fragment = grape::LoadGraph<FRAG_T>(prefix + ".e", prefix + ".v",
                                             comm_spec, graph_spec);
    MPI_Barrier(comm_spec.comm());
    if (coordinator) {
      std::cout << "load_s " << seconds(start) << std::endl;
    }

    auto app = std::make_shared<APP_T>();
    auto spec = grape::MultiProcessSpec(comm_spec, false);
    spec.thread_num = FLAGS_threads;
    decltype(APP_T::CreateWorker(app, fragment)) worker;

    for (int run = 0; run <= FLAGS_rounds; ++run) {
      if (worker) {
        worker->Finalize();
      }
      worker = APP_T::CreateWorker(app, fragment);
      worker->Init(comm_spec, spec);

      MPI_Barrier(comm_spec.comm());
      start = std::chrono::steady_clock::now();
      worker->Query(0.85, static_cast<int>(FLAGS_max_round));
      MPI_Barrier(comm_spec.comm());
      if (run > 0 && coordinator) {
        std::cout << "round " << run - 1 << " " << seconds(start) << std::endl;
      }
    }

    if (coordinator) {
      for (size_t i = 0; i < app->seconds.size(); i++) {
        std::cout << "iteration " << i << " " << app->seconds[i] << std::endl;
      }
    }

    auto& result = worker->GetContext()->result;
    std::vector<std::pair<double, int64_t>> mine;
    for (auto v : fragment->InnerVertices()) {
      mine.emplace_back(result[v], fragment->GetId(v));
    }
    size_t k = std::min<size_t>(kTop, mine.size());
    std::partial_sort(mine.begin(), mine.begin() + k, mine.end(), before);
    std::vector<double> values(kTop, -1);
    std::vector<int64_t> ids(kTop, -1);
    for (size_t i = 0; i < k; i++) {
      values[i] = mine[i].first;
      ids[i] = mine[i].second;
    }
    int workers = comm_spec.worker_num();
    std::vector<double> all_values(coordinator ? kTop * workers : 0);
    std::vector<int64_t> all_ids(coordinator ? kTop * workers : 0);
    MPI_Gather(values.data(), kTop, MPI_DOUBLE, all_values.data(), kTop,
               MPI_DOUBLE, grape::kCoordinatorRank, comm_spec.comm());
    MPI_Gather(ids.data(), kTop, MPI_INT64_T, all_ids.data(), kTop,
               MPI_INT64_T, grape::kCoordinatorRank, comm_spec.comm());
    if (coordinator) {
      std::vector<std::pair<double, int64_t>> best;
      for (size_t i = 0; i < all_ids.size(); i++) {
        if (all_ids[i] >= 0) {
          best.emplace_back(all_values[i], all_ids[i]);
        }
      }
      std::sort(best.begin(), best.end(), before);
      best.resize(std::min<size_t>(kTop, best.size()));
      std::cout << std::setprecision(10);
      for (size_t i = 0; i < best.size(); i++) {
        std::cout << "top " << i << " " << best[i].second << " "
                  << best[i].first << std::endl;
      }
    }

    worker->Finalize();
  }
  grape::FinalizeMPIComm();
}
