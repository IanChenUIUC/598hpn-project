// BFS, from Ligra's apps/BFS.C. Prints on rank 0:
//   load_s <seconds>
//   round <r> <seconds>      one line per timed round, after one untimed
//   warm-up level <l> <count>        vertices first reached at depth l, from
//   the source
//
// Usage: bfs [-rounds R] [-src V] [-t THREADS] [-k RUNNERS] <graph.bin>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "access.h"

constexpr uint32_t kNone = UINT32_MAX;

struct bfs_f {
  shared_array<uint32_t> &parents;

  bool cond(uint32_t d) { return read(parents, d) == kNone; }
  bool updateAtomic(uint32_t s, uint32_t d) {
    return cas(parents, d, kNone, s);
  }
  bool update(uint32_t s, uint32_t d) {
    if (parents.local(d) != kNone)
      return false;
    parents.local(d) = s;
    return true;
  }
};

std::vector<uint64_t> bfs(const graph &g, uint32_t source) {
  shared_array<uint32_t> parents(g.where, g.n);
  rt::for_range(g.last - g.first, 4096,
                [&](size_t i) { parents.local(g.first + i) = kNone; });
  if (parents.is_local(source))
    parents.local(source) = source;

  std::vector<uint64_t> levels;
  vertex_subset frontier(g, source);
  while (!frontier.empty()) {
    levels.push_back(frontier.size());
    frontier = edge_map(g, frontier, bfs_f{parents});
  }
  return levels;
}

namespace {

[[noreturn]] void usage(const char *program) {
  std::fprintf(
      stderr,
      "usage: %s [-rounds R] [-src V] [-t THREADS] [-k RUNNERS] <graph.bin>\n",
      program);
  std::exit(2);
}

double seconds_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
      .count();
}

} // namespace

int main(int argc, char **argv) {
  long rounds = 3;
  uint64_t source = 0;
  int threads = 0;
  size_t runners = 1;
  const char *path = nullptr;
  for (int i = 1; i < argc; i++) {
    std::string arg = argv[i];
    auto value = [&]() {
      if (i + 1 >= argc)
        usage(argv[0]);
      return argv[++i];
    };
    if (arg == "-rounds")
      rounds = std::atol(value());
    else if (arg == "-src")
      source = std::strtoull(value(), nullptr, 10);
    else if (arg == "-t")
      threads = std::atoi(value());
    else if (arg == "-k")
      runners = std::strtoull(value(), nullptr, 10);
    else if (arg[0] == '-' || path)
      usage(argv[0]);
    else
      path = argv[i];
  }
  if (!path)
    usage(argv[0]);

  strategy::init(&argc, &argv, threads, runners);
  bool root = strategy::rank() == 0;

  auto start = std::chrono::steady_clock::now();
  graph g = load_graph(path, strategy::rank(), strategy::ranks());
  if (root)
    std::printf("load_s %g\n", seconds_since(start));
  if (source >= g.n) {
    std::fprintf(stderr, "source %llu out of range\n",
                 static_cast<unsigned long long>(source));
    return 1;
  }

  std::vector<uint64_t> levels = bfs(g, static_cast<uint32_t>(source));
  for (long r = 0; r < rounds; r++) {
    start = std::chrono::steady_clock::now();
    levels = bfs(g, static_cast<uint32_t>(source));
    if (root)
      std::printf("round %ld %g\n", r, seconds_since(start));
  }
  if (root) {
    for (size_t l = 0; l < levels.size(); l++) {
      std::printf("level %zu %llu\n", l,
                  static_cast<unsigned long long>(levels[l]));
    }
  }
  strategy::finalize();
}
