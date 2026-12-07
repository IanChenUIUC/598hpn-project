// cas atomicity across ranks and machines: each rank owns 2 counters per width
// (32, 64); every rank increments all of them via read + cas loops from many
// runners. Prints on rank 0, per width:
//   width <bits> counters <c> increments <total> lost <l> mismatched <m>
// lost = increments missing from the counters' sum; mismatched = counters off
// their expected count. exit != 0 if either is nonzero
//
// Usage: cas_check [-n INCREMENTS_PER_RANK] [-t THREADS] [-k RUNNERS]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "access.h"

namespace {

constexpr uint64_t kPerRank = 2;

[[noreturn]] void usage(const char *program) {
  std::fprintf(stderr,
               "usage: %s [-n INCREMENTS_PER_RANK] [-t THREADS] [-k RUNNERS]\n",
               program);
  std::exit(2);
}

// increment i of rank r -> counter (i + r) mod counters
uint64_t expected(uint64_t counter, uint64_t counters, uint64_t increments,
                  int ranks) {
  uint64_t count = 0;
  for (int r = 0; r < ranks; r++) {
    uint64_t first = (counter + counters - r % counters) % counters;
    if (first < increments)
      count += (increments - first + counters - 1) / counters;
  }
  return count;
}

template <class T> bool check(const placement &where, uint64_t increments) {
  int rank = strategy::rank();
  int ranks = strategy::ranks();
  uint64_t counters = where.first(ranks);
  shared_array<T> c(where, counters);
  for (uint64_t i = c.first(); i < c.last(); i++)
    c.local(i) = 0;
  strategy::sum(uint64_t{0});

  rt::for_range(increments, 64, [&](size_t i) {
    uint64_t j = (i + rank) % counters;
    T seen = read(c, j);
    while (!cas(c, j, seen, static_cast<T>(seen + 1)))
      seen = read(c, j);
  });
  strategy::sum(uint64_t{0});

  uint64_t total = 0, mismatched = 0;
  for (uint64_t i = c.first(); i < c.last(); i++) {
    total += c.local(i);
    if (c.local(i) != static_cast<T>(expected(i, counters, increments, ranks)))
      mismatched++;
  }
  total = strategy::sum(total);
  mismatched = strategy::sum(mismatched);
  uint64_t all = increments * static_cast<uint64_t>(ranks);
  if (rank == 0) {
    std::printf(
        "width %zu counters %llu increments %llu lost %lld mismatched %llu\n",
        8 * sizeof(T), static_cast<unsigned long long>(counters),
        static_cast<unsigned long long>(all),
        static_cast<long long>(all - total),
        static_cast<unsigned long long>(mismatched));
  }
  return total == all && mismatched == 0;
}

} // namespace

int main(int argc, char **argv) {
  uint64_t increments = 20000;
  int threads = 0;
  size_t runners = 1;
  for (int i = 1; i < argc; i++) {
    std::string arg = argv[i];
    auto value = [&]() {
      if (i + 1 >= argc)
        usage(argv[0]);
      return argv[++i];
    };
    if (arg == "-n")
      increments = std::strtoull(value(), nullptr, 10);
    else if (arg == "-t")
      threads = std::atoi(value());
    else if (arg == "-k")
      runners = std::strtoull(value(), nullptr, 10);
    else
      usage(argv[0]);
  }

  strategy::init(&argc, &argv, threads, runners);
  placement where;
  for (int r = 0; r <= strategy::ranks(); r++)
    where.first_vertex.push_back(r * kPerRank);
  bool ok = check<uint32_t>(where, increments);
  ok = check<uint64_t>(where, increments) && ok;
  strategy::finalize();
  return ok ? 0 : 1;
}
