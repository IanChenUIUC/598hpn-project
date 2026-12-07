#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "placement.h"

// this rank's slice of a symmetric CSR graph; offsets rebased to 0, edges
// global ids
struct graph {
  uint64_t n = 0;
  uint64_t m = 0;
  placement where;
  uint64_t first = 0;
  uint64_t last = 0;
  std::vector<uint64_t> offsets; // last - first + 1 entries
  std::vector<uint32_t> edges;

  uint64_t degree(uint64_t v) const {
    return offsets[v - first + 1] - offsets[v - first];
  }
  const uint32_t *neighbors(uint64_t v) const {
    return edges.data() + offsets[v - first];
  }
};

namespace detail {

[[noreturn]] inline void fail(const char *path, const char *what) {
  std::fprintf(stderr, "%s: %s\n", path, what);
  std::exit(1);
}

inline void read_exact(int fd, void *out, size_t bytes, off_t offset,
                       const char *path) {
  auto *p = static_cast<char *>(out);
  while (bytes > 0) {
    ssize_t got = pread(fd, p, bytes, offset);
    if (got <= 0)
      fail(path, "short read");
    p += got;
    bytes -= static_cast<size_t>(got);
    offset += got;
  }
}

} // namespace detail

// rank's slice of a GBBS binary graph: int64 n, m, 0 | (n + 1) int64 offsets |
// m uint32 neighbors. ~m / ranks edges per rank
inline graph load_graph(const char *path, int rank, int ranks) {
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    detail::fail(path, "cannot open");

  int64_t header[3];
  detail::read_exact(fd, header, sizeof(header), 0, path);
  graph g;
  g.n = static_cast<uint64_t>(header[0]);
  g.m = static_cast<uint64_t>(header[1]);
  if (header[0] < 0 || header[1] < 0 || header[2] != 0)
    detail::fail(path, "bad header");
  if (g.n > UINT32_MAX)
    detail::fail(path, "more vertices than 32-bit ids allow");

  const off_t offsets_at = sizeof(header);
  const off_t edges_at = offsets_at + static_cast<off_t>(8 * (g.n + 1));
  off_t expected = edges_at + static_cast<off_t>(4 * g.m);
  if (lseek(fd, 0, SEEK_END) != expected)
    detail::fail(path, "size does not match header");

  auto offset_of = [&](uint64_t v) {
    uint64_t value;
    detail::read_exact(fd, &value, sizeof(value),
                       offsets_at + static_cast<off_t>(8 * v), path);
    return value;
  };

  g.where.first_vertex.assign(ranks + 1, 0);
  g.where.first_vertex[ranks] = g.n;
  for (int k = 1; k < ranks; k++) {
    uint64_t target = g.m * k / ranks;
    uint64_t lo = g.where.first_vertex[k - 1], hi = g.n;
    while (lo < hi) {
      uint64_t mid = lo + (hi - lo) / 2;
      if (offset_of(mid) < target)
        lo = mid + 1;
      else
        hi = mid;
    }
    g.where.first_vertex[k] = lo;
  }

  g.first = g.where.first(rank);
  g.last = g.where.last(rank);
  g.offsets.resize(g.last - g.first + 1);
  detail::read_exact(fd, g.offsets.data(), 8 * g.offsets.size(),
                     offsets_at + static_cast<off_t>(8 * g.first), path);
  uint64_t base = g.offsets.front();
  for (uint64_t &o : g.offsets)
    o -= base;

  g.edges.resize(g.offsets.back());
  detail::read_exact(fd, g.edges.data(), 4 * g.edges.size(),
                     edges_at + static_cast<off_t>(4 * base), path);
  close(fd);
  return g;
}
