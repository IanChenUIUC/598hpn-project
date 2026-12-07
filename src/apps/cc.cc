// Connected components, from Ligra's apps/Components.C. Prints on rank 0:
//   load_s <seconds>
//   round <r> <seconds>   per timed round, after one untimed warm-up
//   components <count>
//
// Usage: cc [-rounds R] [-t THREADS] [-k RUNNERS] <graph.bin>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "access.h"

// Ligra's writeMin
bool write_min(shared_array<uint32_t> &a, uint64_t i, uint32_t b) {
  uint32_t c;
  bool r = false;
  do
    c = read(a, i);
  while (c > b && !(r = cas(a, i, c, b)));
  return r;
}

struct cc_f {
  shared_array<uint32_t> &ids;
  shared_array<uint32_t> &prev_ids;

  bool update(uint32_t s, uint32_t d) {
    uint32_t orig = ids.local(d);
    uint32_t id = read(ids, s);
    if (id < orig) {
      ids.local(d) = id;
      if (orig == prev_ids.local(d))
        return true;
    }
    return false;
  }
  bool updateAtomic(uint32_t s, uint32_t d) {
    uint32_t orig = read(ids, d);
    return write_min(ids, d, read(ids, s)) && orig == read(prev_ids, d);
  }
  bool cond(uint32_t) { return true; }
};

// final ids
std::unique_ptr<shared_array<uint32_t>> cc(const graph &g) {
  auto ids = std::make_unique<shared_array<uint32_t>>(g.where, g.n);
  shared_array<uint32_t> prev_ids(g.where, g.n);
  rt::for_range(g.last - g.first, 4096, [&](size_t i) {
    ids->local(g.first + i) = static_cast<uint32_t>(g.first + i);
  });

  vertex_subset frontier = vertex_subset::all(g);
  while (!frontier.empty()) {
    vertex_map(frontier,
               [&](uint32_t v) { prev_ids.local(v) = ids->local(v); });
    frontier = edge_map(g, frontier, cc_f{*ids, prev_ids});
  }
  return ids;
}

namespace {

[[noreturn]] void usage(const char *program) {
  std::fprintf(stderr,
               "usage: %s [-rounds R] [-t THREADS] [-k RUNNERS] <graph.bin>\n",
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

  auto ids = cc(g);
  for (long r = 0; r < rounds; r++) {
    ids.reset();
    start = std::chrono::steady_clock::now();
    ids = cc(g);
    if (root)
      std::printf("round %ld %g\n", r, seconds_since(start));
  }

  uint64_t count = 0;
  for (uint64_t v = g.first; v < g.last; v++)
    count += ids->local(v) == v;
  count = strategy::sum(count);
  if (root)
    std::printf("components %llu\n", static_cast<unsigned long long>(count));
  ids.reset();
  strategy::finalize();
}
