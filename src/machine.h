#pragma once

#include <mpi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

// ranks sharing a machine + the MPI shared windows mapping each other's memory
namespace machine {

inline MPI_Comm comm = MPI_COMM_NULL;
inline int first_rank = 0;
inline int ranks = 1;
inline std::vector<MPI_Win> open_windows;

// groups ranks by real machine, or by ACCESS_RANKS_PER_MACHINE=k consecutive
// ranks (pretend machines, for testing on one); a machine's ranks must be
// consecutive
inline void split(int rank) {
  if (const char *value = std::getenv("ACCESS_RANKS_PER_MACHINE")) {
    long k = std::strtol(value, nullptr, 10);
    if (k <= 0) {
      std::fprintf(stderr,
                   "ACCESS_RANKS_PER_MACHINE must be a positive integer\n");
      MPI_Abort(MPI_COMM_WORLD, 2);
    }
    MPI_Comm_split(MPI_COMM_WORLD, static_cast<int>(rank / k), rank, &comm);
  } else {
    MPI_Comm_split_type(MPI_COMM_WORLD, MPI_COMM_TYPE_SHARED, rank,
                        MPI_INFO_NULL, &comm);
  }
  int machine_rank, lowest, highest;
  MPI_Comm_rank(comm, &machine_rank);
  MPI_Comm_size(comm, &ranks);
  MPI_Allreduce(&rank, &lowest, 1, MPI_INT, MPI_MIN, comm);
  MPI_Allreduce(&rank, &highest, 1, MPI_INT, MPI_MAX, comm);
  first_rank = rank - machine_rank;
  int consecutive = highest - lowest + 1 == ranks, all;
  MPI_Allreduce(&consecutive, &all, 1, MPI_INT, MPI_MIN, MPI_COMM_WORLD);
  if (!all) {
    if (rank == 0)
      std::fprintf(stderr,
                   "ranks on a machine must have consecutive numbers\n");
    MPI_Abort(MPI_COMM_WORLD, 2);
  }
}

inline void free() { MPI_Comm_free(&comm); }

// one array's memory on a machine: ranks' pieces back to back in rank order
// from base
struct window {
  MPI_Win win = MPI_WIN_NULL;
  void *base = nullptr;
  void *own = nullptr;
};

// collective over the machine; allocates this rank's piece of count elements
template <class T> window allocate(uint64_t count) {
  window w;
  MPI_Win_allocate_shared(static_cast<MPI_Aint>(count * sizeof(T)), sizeof(T),
                          MPI_INFO_NULL, comm, &w.own, &w.win);
  MPI_Aint size;
  int unit;
  MPI_Win_shared_query(w.win, MPI_PROC_NULL, &size, &unit, &w.base);
  MPI_Win_lock_all(MPI_MODE_NOCHECK, w.win);
  open_windows.push_back(w.win);
  return w;
}

// collective over the machine
inline void release(window &w) {
  open_windows.erase(
      std::find(open_windows.begin(), open_windows.end(), w.win));
  MPI_Win_unlock_all(w.win);
  MPI_Win_free(&w.win);
}

// MPI_Win_sync every window, around each inter-rank sync, so writes before are
// seen after
inline void sync() {
  for (MPI_Win win : open_windows)
    MPI_Win_sync(win);
}

} // namespace machine
