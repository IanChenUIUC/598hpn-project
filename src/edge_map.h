#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "graph.h"
#include "runtime.h"
#include "shared_array.h"
#include "vertex_subset.h"

enum class edge_map_mode { automatic, sparse, dense };

// EDGE_MAP_MODE=sparse|dense forces every round's mode (testing); unset|auto
// picks per round
inline edge_map_mode edge_map_mode_from_env() {
  const char *value = std::getenv("EDGE_MAP_MODE");
  if (!value || std::strcmp(value, "auto") == 0)
    return edge_map_mode::automatic;
  if (std::strcmp(value, "sparse") == 0)
    return edge_map_mode::sparse;
  if (std::strcmp(value, "dense") == 0)
    return edge_map_mode::dense;
  std::fprintf(stderr, "EDGE_MAP_MODE must be auto, sparse or dense\n");
  std::exit(2);
}

// EDGE_MAP_GRAIN_VERTICES=N sets grain_vertices
inline size_t grain_vertices_from_env() {
  const char *value = std::getenv("EDGE_MAP_GRAIN_VERTICES");
  if (!value)
    return 1024;
  size_t grain = std::strtoull(value, nullptr, 10);
  if (grain == 0) {
    std::fprintf(stderr, "EDGE_MAP_GRAIN_VERTICES must be a positive integer\n");
    std::exit(2);
  }
  return grain;
}

struct edge_map_options {
  edge_map_mode mode = edge_map_mode_from_env();
  size_t grain_edges = 4096; // edges per chunk in sparse rounds
  // owned vertices per chunk in dense rounds; each chunk is one runner's task
  size_t grain_vertices = grain_vertices_from_env();
};

inline edge_map_options edge_map_config;

// push over owned frontier vertices' out-edges, chunked by edges (splits
// high-degree vertices); vertices won for other ranks go to their owners at
// round end
template <class S, class F>
basic_vertex_subset<S> edge_map_sparse(const graph &g,
                                       basic_vertex_subset<S> &frontier, F &f) {
  frontier.to_sparse();
  const std::vector<uint32_t> &ids = frontier.ids();
  std::vector<uint64_t> start(ids.size() + 1, 0);
  for (size_t i = 0; i < ids.size(); i++)
    start[i + 1] = start[i] + g.degree(ids[i]);
  uint64_t total = start.back();
  size_t grain = edge_map_config.grain_edges;

  std::vector<std::vector<uint32_t>> won(rt::num_runners());
  rt::parallel_for((total + grain - 1) / grain, [&](size_t c, size_t r) {
    uint64_t e = c * grain;
    uint64_t end = std::min(total, e + grain);
    size_t k =
        std::upper_bound(start.begin(), start.end(), e) - start.begin() - 1;
    while (e < end) {
      uint32_t s = ids[k];
      const uint32_t *nghs = g.neighbors(s);
      uint64_t stop = std::min(end, start[k + 1]);
      for (; e < stop; e++) {
        uint32_t d = nghs[e - start[k]];
        if (f.cond(d) && f.updateAtomic(s, d))
          won[r].push_back(d);
      }
      k++;
    }
  });

  std::vector<std::vector<uint32_t>> by_owner(g.where.ranks());
  for (const auto &w : won) {
    for (uint32_t d : w)
      by_owner[g.where.owner(d)].push_back(d);
  }
  return basic_vertex_subset<S>(g, S::exchange(by_owner));
}

// pull: for owned v with cond(v), update(u, v) over in-neighbors u in the
// frontier until !cond(v); u's membership via read on the frontier bitmap
template <class S, class F>
basic_vertex_subset<S> edge_map_dense(const graph &g,
                                      basic_vertex_subset<S> &frontier, F &f) {
  using bitmap = typename basic_vertex_subset<S>::bitmap;
  frontier.to_dense();
  bitmap &in = frontier.bits();
  auto next = std::make_unique<bitmap>(g.where, g.n);
  size_t grain = edge_map_config.grain_vertices;
  uint64_t owned = g.last - g.first;
  bool all = frontier.size() == g.n; // every u is in: no need to read in

  std::vector<uint64_t> added(rt::num_runners(), 0);
  rt::parallel_for((owned + grain - 1) / grain, [&](size_t c, size_t r) {
    uint64_t end = std::min(g.last, g.first + (c + 1) * grain);
    for (uint64_t v = g.first + c * grain; v < end; v++) {
      uint8_t member = 0;
      if (f.cond(v)) {
        const uint32_t *nghs = g.neighbors(v);
        uint64_t deg = g.degree(v);
        for (uint64_t j = 0; j < deg; j++) {
          uint32_t u = nghs[j];
          if ((all || read(in, u)) && f.update(u, static_cast<uint32_t>(v)))
            member = 1;
          if (!f.cond(v))
            break;
        }
      }
      next->local(v) = member;
      added[r] += member;
    }
  });

  uint64_t count = 0;
  for (uint64_t a : added)
    count += a;
  return basic_vertex_subset<S>(g, std::move(next), count);
}

// Ligra's edgeMap. F: cond(d), updateAtomic(s, d) (sparse), update(s, d)
// (dense); d always owned by the caller. dense iff |frontier| + degree sum > m
// / 20
template <class S, class F>
basic_vertex_subset<S> edge_map(const graph &g,
                                basic_vertex_subset<S> &frontier, F f) {
  if (frontier.empty())
    return basic_vertex_subset<S>(g, std::vector<uint32_t>{});
  bool dense;
  switch (edge_map_config.mode) {
  case edge_map_mode::sparse:
    dense = false;
    break;
  case edge_map_mode::dense:
    dense = true;
    break;
  default:
    dense = frontier.size() + frontier.degree_sum() > g.m / 20;
  }
  return dense ? edge_map_dense(g, frontier, f)
               : edge_map_sparse(g, frontier, f);
}
