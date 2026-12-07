#pragma once

#include <cstdint>
#include <type_traits>

#include "placement.h"

// n elements split across ranks by a placement; element i stored once, on
// owner(i). a machine's ranks are consecutive, so its elements are one
// contiguous range of shared memory (local); others only via read/cas,
// implemented by S. construction/destruction is collective: same arrays, same
// order on every rank
template <class T, class S> class basic_shared_array {
  static_assert(std::is_trivially_copyable_v<T>);
  static_assert(sizeof(T) == 1 || sizeof(T) == 4 || sizeof(T) == 8);

public:
  using value_type = T;

  basic_shared_array(const placement &where, uint64_t n)
      : where_(&where), n_(n), first_(where.first(S::rank())),
        last_(where.last(S::rank())),
        machine_first_(where.first(S::first_machine_rank())),
        machine_last_(
            where.last(S::first_machine_rank() + S::machine_ranks() - 1)) {
    base_ = S::attach(*this);
  }

  ~basic_shared_array() { S::detach(*this); }

  basic_shared_array(const basic_shared_array &) = delete;
  basic_shared_array &operator=(const basic_shared_array &) = delete;

  uint64_t size() const { return n_; }
  uint64_t first() const { return first_; }
  uint64_t last() const { return last_; }
  uint64_t machine_first() const { return machine_first_; }
  uint64_t machine_last() const { return machine_last_; }
  const placement &where() const { return *where_; }
  int owner(uint64_t i) const { return where_->owner(i); }
  bool is_local(uint64_t i) const { return i >= first_ && i < last_; }
  bool on_machine(uint64_t i) const {
    return i >= machine_first_ && i < machine_last_;
  }

  // i in [machine_first, machine_last); plain writes only by owner(i)
  T &local(uint64_t i) { return base_[i - machine_first_]; }

  typename S::template array_state<T> &state() { return state_; }

private:
  const placement *where_;
  uint64_t n_;
  uint64_t first_;
  uint64_t last_;
  uint64_t machine_first_;
  uint64_t machine_last_;
  T *base_ = nullptr;
  typename S::template array_state<T> state_;
};

template <class T, class S> T read(basic_shared_array<T, S> &a, uint64_t i) {
  return S::read(a, i);
}

template <class T, class S>
bool cas(basic_shared_array<T, S> &a, uint64_t i,
         std::type_identity_t<T> expected, std::type_identity_t<T> desired) {
  return S::cas(a, i, expected, desired);
}
