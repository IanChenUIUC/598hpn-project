#pragma once

#include <cstdint>
#include <vector>

// contiguous vertex ranges, one per rank: rank r owns [first(r), last(r))
struct placement {
  std::vector<uint64_t> first_vertex; // ranks + 1 entries, from 0 to n

  int ranks() const { return static_cast<int>(first_vertex.size()) - 1; }
  uint64_t first(int r) const { return first_vertex[r]; }
  uint64_t last(int r) const { return first_vertex[r + 1]; }

  int owner(uint64_t v) const {
    int r = 0;
    while (v >= first_vertex[r + 1])
      ++r;
    return r;
  }
};
