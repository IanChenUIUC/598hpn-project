// Breadth-first search from Ligra's apps/BFS.C, with a driver that reads a
// symmetric graph in Ligra's binary format and prints:
//   load_s <seconds>
//   round <r> <seconds>      one line per timed round, after one untimed warm-up
//   level <l> <count>        vertices first reached at depth l, from the source
//
// Usage: bfs [-rounds R] [-src V] <prefix>   (reads prefix.config/.adj/.idx)
//
// Copyright (c) 2013 Julian Shun and Guy Blelloch
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights (to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to
// the following conditions:
//
// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
// OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
// NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
// LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
// OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
// WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "parallel.h"
#undef parallel_main
#define parallel_main ligra_main
#include "ligra.h"

#include <vector>

std::vector<long> levels;

struct BFS_F {
  uintE* Parents;
  BFS_F(uintE* _Parents) : Parents(_Parents) {}
  inline bool update (uintE s, uintE d) { //Update
    if(Parents[d] == UINT_E_MAX) { Parents[d] = s; return 1; }
    else return 0;
  }
  inline bool updateAtomic (uintE s, uintE d){ //atomic version of Update
    return (CAS(&Parents[d],UINT_E_MAX,s));
  }
  //cond function checks if vertex has been visited yet
  inline bool cond (uintE d) { return (Parents[d] == UINT_E_MAX); }
};

template <class vertex>
void Compute(graph<vertex>& GA, commandLine P) {
  long start = P.getOptionLongValue("-src",0);
  long n = GA.n;
  //creates Parents array, initialized to all -1, except for start
  uintE* Parents = newA(uintE,n);
  parallel_for(long i=0;i<n;i++) Parents[i] = UINT_E_MAX;
  Parents[start] = start;
  vertexSubset Frontier(n,start); //creates initial frontier
  levels.clear();
  while(!Frontier.isEmpty()){ //loop until frontier is empty
    levels.push_back(Frontier.numNonzeros());
    vertexSubset output = edgeMap(GA, Frontier, BFS_F(Parents));
    Frontier.del();
    Frontier = output; //set new frontier
  }
  Frontier.del();
  free(Parents);
}

int main(int argc, char* argv[]) {
  commandLine P(argc, argv, " [-rounds R] [-src V] <prefix>");
  char* iFile = P.getArgument(0);
  long rounds = P.getOptionLongValue("-rounds", 3);

  timer t;
  t.start();
  graph<symmetricVertex> G = readGraphFromBinary<symmetricVertex>(iFile, true);
  std::cout << "load_s " << t.stop() << std::endl;

  long start = P.getOptionLongValue("-src", 0);
  if (start < 0 || start >= G.n) {
    std::cerr << "source " << start << " out of range" << std::endl;
    return 1;
  }

  Compute(G, P);
  for (long r = 0; r < rounds; r++) {
    t.start();
    Compute(G, P);
    std::cout << "round " << r << " " << t.stop() << std::endl;
  }

  for (size_t l = 0; l < levels.size(); l++) {
    std::cout << "level " << l << " " << levels[l] << std::endl;
  }
  G.del();
}
