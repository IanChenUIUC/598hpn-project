#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "graph.h"
#include "runtime.h"
#include "shared_array.h"

// vertex set, as each rank's owned members: id list (sparse) or a byte per
// owned vertex (dense). dense is a shared_array, so other ranks test membership
// via read
template <class S> class basic_vertex_subset {
public:
  using bitmap = basic_shared_array<uint8_t, S>;

  static constexpr size_t kGrain = 4096;

  basic_vertex_subset(const graph &g, uint64_t v) : g_(&g) {
    if (v >= g.first && v < g.last)
      ids_.push_back(static_cast<uint32_t>(v));
    count_ = S::sum(ids_.size());
  }

  basic_vertex_subset(const graph &g, std::vector<uint32_t> ids)
      : g_(&g), ids_(std::move(ids)) {
    count_ = S::sum(ids_.size());
  }

  basic_vertex_subset(const graph &g, std::unique_ptr<bitmap> bits,
                      uint64_t owned)
      : g_(&g), dense_(true), bits_(std::move(bits)) {
    count_ = S::sum(owned);
  }

  // every vertex, dense
  static basic_vertex_subset all(const graph &g) {
    auto bits = std::make_unique<bitmap>(g.where, g.n);
    rt::for_range(g.last - g.first, kGrain,
                  [&](size_t i) { bits->local(g.first + i) = 1; });
    return basic_vertex_subset(g, std::move(bits), g.last - g.first);
  }

  // global, same on every rank
  uint64_t size() const { return count_; }
  bool empty() const { return count_ == 0; }

  bool is_dense() const { return dense_; }
  const std::vector<uint32_t> &ids() const { return ids_; }
  bitmap &bits() { return *bits_; }

  // global sum of members' degrees
  uint64_t degree_sum() {
    std::vector<uint64_t> partial(rt::num_runners(), 0);
    if (dense_) {
      rt::parallel_for(chunks(g_->last - g_->first), [&](size_t c, size_t r) {
        for (uint64_t v = g_->first + c * kGrain; v < chunk_end(c); v++) {
          if (bits_->local(v))
            partial[r] += g_->degree(v);
        }
      });
    } else {
      rt::parallel_for(chunks(ids_.size()), [&](size_t c, size_t r) {
        size_t end = std::min(ids_.size(), (c + 1) * kGrain);
        for (size_t i = c * kGrain; i < end; i++)
          partial[r] += g_->degree(ids_[i]);
      });
    }
    uint64_t total = 0;
    for (uint64_t p : partial)
      total += p;
    return S::sum(total);
  }

  void to_dense() {
    if (dense_)
      return;
    bits_ = std::make_unique<bitmap>(g_->where, g_->n);
    rt::for_range(g_->last - g_->first, kGrain,
                  [&](size_t i) { bits_->local(g_->first + i) = 0; });
    rt::for_range(ids_.size(), kGrain,
                  [&](size_t i) { bits_->local(ids_[i]) = 1; });
    ids_.clear();
    ids_.shrink_to_fit();
    dense_ = true;
  }

  void to_sparse() {
    if (!dense_)
      return;
    std::vector<std::vector<uint32_t>> found(rt::num_runners());
    rt::parallel_for(chunks(g_->last - g_->first), [&](size_t c, size_t r) {
      for (uint64_t v = g_->first + c * kGrain; v < chunk_end(c); v++) {
        if (bits_->local(v))
          found[r].push_back(static_cast<uint32_t>(v));
      }
    });
    for (auto &f : found)
      ids_.insert(ids_.end(), f.begin(), f.end());
    bits_.reset();
    dense_ = false;
  }

private:
  template <class T, class F>
  friend void vertex_map(basic_vertex_subset<T> &subset, F f);

  static size_t chunks(size_t n) { return (n + kGrain - 1) / kGrain; }
  uint64_t chunk_end(size_t c) const {
    return std::min(g_->last, g_->first + (c + 1) * kGrain);
  }

  const graph *g_;
  uint64_t count_ = 0;
  bool dense_ = false;
  std::vector<uint32_t> ids_;
  std::unique_ptr<bitmap> bits_;
};

// Ligra's vertexMap: f(v) for each owned member v. collective; ends in a
// barrier, so f's writes are seen by every rank after
template <class S, class F>
void vertex_map(basic_vertex_subset<S> &subset, F f) {
  using V = basic_vertex_subset<S>;
  const graph &g = *subset.g_;
  if (subset.dense_) {
    rt::parallel_for(V::chunks(g.last - g.first), [&](size_t c, size_t) {
      for (uint64_t v = g.first + c * V::kGrain; v < subset.chunk_end(c); v++) {
        if (subset.bits_->local(v))
          f(static_cast<uint32_t>(v));
      }
    });
  } else {
    rt::for_range(subset.ids_.size(), V::kGrain,
                  [&](size_t i) { f(subset.ids_[i]); });
  }
  S::sum(uint64_t{0});
}
