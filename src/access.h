#pragma once

// the build's strategy: -DACCESS_LOCAL

#include "edge_map.h"
#include "graph.h"
#include "runtime.h"
#include "shared_array.h"
#include "vertex_subset.h"

#if defined(ACCESS_LOCAL)
#include "local.h"
using strategy = local_strategy;
#else
#error "no access strategy selected"
#endif

template <class T> using shared_array = basic_shared_array<T, strategy>;
using vertex_subset = basic_vertex_subset<strategy>;
