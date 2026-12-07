// PageRank, from Ligra's apps/PageRank.C. Prints on rank 0:
//   load_s <seconds>
//   round <r> <seconds>   per timed round, after one untimed warm-up
//   iterations <n>
//   iteration <i> <seconds>   per iteration of the last run
//   count <name> <n>          the strategy's network operations in the last
//                             run, summed over ranks
//   top <i> <vertex> <rank>   the 10 highest ranks; ties by lower vertex
//
// Usage: pagerank [-rounds R] [-maxiters N] [-t THREADS] [-k RUNNERS]
//                 <graph.bin>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "access.h"

constexpr uint64_t kTop = 10;

// Ligra's writeAdd
void write_add(shared_array<double> &a, uint64_t i, double b) {
  double old;
  do
    old = read(a, i);
  while (!cas(a, i, old, old + b));
}

// contrib[s] = p_curr[s] / degree[s], computed by s's owner: one read per edge
struct pr_f {
  shared_array<double> &contrib;
  shared_array<double> &p_next;

  bool update(uint32_t s, uint32_t d) {
    p_next.local(d) += read(contrib, s);
    return true;
  }
  bool updateAtomic(uint32_t s, uint32_t d) {
    write_add(p_next, d, read(contrib, s));
    return true;
  }
  bool cond(uint32_t) { return true; }
};

struct pagerank_result {
  std::unique_ptr<shared_array<double>> ranks;
  long iterations;
  std::vector<double> seconds; // per iteration
};

pagerank_result pagerank(const graph &g, shared_array<uint32_t> &degree,
                         long max_iters) {
  const double damping = 0.85, epsilon = 0.0000001;
  const double one_over_n = 1 / static_cast<double>(g.n);
  const double added = (1 - damping) * one_over_n;
  const uint64_t owned = g.last - g.first;

  auto p_curr = std::make_unique<shared_array<double>>(g.where, g.n);
  auto p_next = std::make_unique<shared_array<double>>(g.where, g.n);
  shared_array<double> contrib(g.where, g.n);
  rt::for_range(owned, 4096, [&](size_t i) {
    p_curr->local(g.first + i) = one_over_n;
    p_next->local(g.first + i) = 0;
  });
  vertex_subset frontier = vertex_subset::all(g);

  std::vector<double> seconds;
  auto lap = [&](std::chrono::steady_clock::time_point start) {
    seconds.push_back(
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
            .count());
  };
  long iter = 0;
  while (iter++ < max_iters) {
    auto start = std::chrono::steady_clock::now();
    rt::for_range(owned, 4096, [&](size_t i) {
      uint64_t v = g.first + i;
      uint32_t deg = degree.local(v);
      contrib.local(v) = deg ? p_curr->local(v) / deg : 0;
    });
    strategy::sum(uint64_t{0}); // barrier: contrib is read remotely
    edge_map(g, frontier, pr_f{contrib, *p_next});
    vertex_map(frontier, [&](uint32_t i) {
      p_next->local(i) = damping * p_next->local(i) + added;
    });
    std::vector<double> partial(rt::num_runners(), 0);
    rt::parallel_for((owned + 4095) / 4096, [&](size_t c, size_t r) {
      uint64_t end = std::min(g.last, g.first + (c + 1) * 4096);
      for (uint64_t v = g.first + c * 4096; v < end; v++) {
        p_curr->local(v) = std::fabs(p_curr->local(v) - p_next->local(v));
        partial[r] += p_curr->local(v);
      }
    });
    double l1 = 0;
    for (double p : partial)
      l1 += p;
    if (strategy::sum(l1) < epsilon) {
      lap(start);
      return {std::move(p_next), iter, std::move(seconds)};
    }
    vertex_map(frontier, [&](uint32_t i) { p_curr->local(i) = 0; });
    std::swap(p_curr, p_next);
    lap(start);
  }
  return {std::move(p_curr), max_iters, std::move(seconds)};
}

// rank 0: the kTop highest (rank, vertex), ties by lower vertex. collective
std::vector<std::pair<double, uint32_t>> top(const graph &g,
                                             shared_array<double> &ranks) {
  auto before = [](const std::pair<double, uint32_t> &a,
                   const std::pair<double, uint32_t> &b) {
    return a.first > b.first || (a.first == b.first && a.second < b.second);
  };
  std::vector<std::pair<double, uint32_t>> mine;
  for (uint64_t v = g.first; v < g.last; v++)
    mine.emplace_back(ranks.local(v), static_cast<uint32_t>(v));
  size_t k = std::min<size_t>(kTop, mine.size());
  std::partial_sort(mine.begin(), mine.begin() + k, mine.end(), before);

  int ranks_count = strategy::ranks();
  placement where;
  for (int r = 0; r <= ranks_count; r++)
    where.first_vertex.push_back(r * kTop);
  shared_array<double> values(where, kTop * ranks_count);
  shared_array<uint32_t> vertices(where, kTop * ranks_count);
  for (uint64_t j = 0; j < kTop; j++) {
    values.local(values.first() + j) = j < k ? mine[j].first : -1;
    vertices.local(vertices.first() + j) = j < k ? mine[j].second : UINT32_MAX;
  }
  strategy::sum(uint64_t{0});

  std::vector<std::pair<double, uint32_t>> all;
  if (strategy::rank() == 0) {
    for (uint64_t j = 0; j < kTop * ranks_count; j++) {
      uint32_t v = read(vertices, j);
      if (v != UINT32_MAX)
        all.emplace_back(read(values, j), v);
    }
    std::sort(all.begin(), all.end(), before);
    all.resize(std::min<size_t>(kTop, all.size()));
  }
  return all;
}

namespace {

[[noreturn]] void usage(const char *program) {
  std::fprintf(stderr,
               "usage: %s [-rounds R] [-maxiters N] [-t THREADS] [-k RUNNERS] "
               "<graph.bin>\n",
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
  long max_iters = 100;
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
    else if (arg == "-maxiters")
      max_iters = std::atol(value());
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
  auto degree = std::make_unique<shared_array<uint32_t>>(g.where, g.n);
  rt::for_range(g.last - g.first, 4096, [&](size_t i) {
    degree->local(g.first + i) = static_cast<uint32_t>(g.degree(g.first + i));
  });
  if (root)
    std::printf("load_s %g\n", seconds_since(start));

  strategy::reset_counters();
  pagerank_result result = pagerank(g, *degree, max_iters);
  for (long r = 0; r < rounds; r++) {
    result.ranks.reset();
    strategy::reset_counters();
    start = std::chrono::steady_clock::now();
    result = pagerank(g, *degree, max_iters);
    if (root)
      std::printf("round %ld %g\n", r, seconds_since(start));
  }
  std::vector<std::pair<const char *, uint64_t>> counts;
  for (auto [name, n] : strategy::counters())
    counts.emplace_back(name, strategy::sum(n));

  std::vector<std::pair<double, uint32_t>> best = top(g, *result.ranks);
  if (root) {
    std::printf("iterations %ld\n", result.iterations);
    for (size_t i = 0; i < result.seconds.size(); i++)
      std::printf("iteration %zu %g\n", i, result.seconds[i]);
    for (auto [name, n] : counts)
      std::printf("count %s %llu\n", name,
                  static_cast<unsigned long long>(n));
    for (size_t i = 0; i < best.size(); i++)
      std::printf("top %zu %u %.10g\n", i, best[i].second, best[i].first);
  }
  result.ranks.reset();
  degree.reset();
  strategy::finalize();
}
