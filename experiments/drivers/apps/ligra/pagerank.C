// PageRank from Ligra's apps/PageRank.C, with a driver that reads a symmetric
// graph in Ligra's binary format and prints:
//   load_s <seconds>
//   round <r> <seconds>      one line per timed round, after one untimed warm-up
//   iterations <n>
//   iteration <i> <seconds>  per iteration of the last run
//   top <i> <vertex> <rank>  the 10 highest ranks; ties by lower vertex
//
// Usage: pagerank [-rounds R] [-maxiters N] <prefix>   (reads
// prefix.config/.adj/.idx)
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
#include "math.h"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <vector>

double* ranks = nullptr;
long iterations = 0;
std::vector<double> seconds;

template <class vertex>
struct PR_F {
  double* p_curr, *p_next;
  vertex* V;
  PR_F(double* _p_curr, double* _p_next, vertex* _V) :
    p_curr(_p_curr), p_next(_p_next), V(_V) {}
  inline bool update(uintE s, uintE d){ //update function applies PageRank equation
    p_next[d] += p_curr[s]/V[s].getOutDegree();
    return 1;
  }
  inline bool updateAtomic (uintE s, uintE d) { //atomic Update
    writeAdd(&p_next[d],p_curr[s]/V[s].getOutDegree());
    return 1;
  }
  inline bool cond (intT d) { return cond_true(d); }};

//vertex map function to update its p value according to PageRank equation
struct PR_Vertex_F {
  double damping;
  double addedConstant;
  double* p_curr;
  double* p_next;
  PR_Vertex_F(double* _p_curr, double* _p_next, double _damping, intE n) :
    p_curr(_p_curr), p_next(_p_next),
    damping(_damping), addedConstant((1-_damping)*(1/(double)n)){}
  inline bool operator () (uintE i) {
    p_next[i] = damping*p_next[i] + addedConstant;
    return 1;
  }
};

//resets p
struct PR_Vertex_Reset {
  double* p_curr;
  PR_Vertex_Reset(double* _p_curr) :
    p_curr(_p_curr) {}
  inline bool operator () (uintE i) {
    p_curr[i] = 0.0;
    return 1;
  }
};

template <class vertex>
void Compute(graph<vertex>& GA, commandLine P) {
  long maxIters = P.getOptionLongValue("-maxiters",100);
  const intE n = GA.n;
  const double damping = 0.85, epsilon = 0.0000001;

  double one_over_n = 1/(double)n;
  double* p_curr = newA(double,n);
  {parallel_for(long i=0;i<n;i++) p_curr[i] = one_over_n;}
  double* p_next = newA(double,n);
  {parallel_for(long i=0;i<n;i++) p_next[i] = 0;} //0 if unchanged
  bool* frontier = newA(bool,n);
  {parallel_for(long i=0;i<n;i++) frontier[i] = 1;}

  vertexSubset Frontier(n,n,frontier);

  seconds.clear();
  long iter = 0;
  while(iter++ < maxIters) {
    auto start = std::chrono::steady_clock::now();
    auto lap = [&]() {
      seconds.push_back(std::chrono::duration<double>(
          std::chrono::steady_clock::now() - start).count());
    };
    edgeMap(GA,Frontier,PR_F<vertex>(p_curr,p_next,GA.V),0, no_output);
    vertexMap(Frontier,PR_Vertex_F(p_curr,p_next,damping,n));
    //compute L1-norm between p_curr and p_next
    {parallel_for(long i=0;i<n;i++) {
      p_curr[i] = fabs(p_curr[i]-p_next[i]);
      }}
    double L1_norm = sequence::plusReduce(p_curr,n);
    if(L1_norm < epsilon) { lap(); break; }
    //reset p_curr
    vertexMap(Frontier,PR_Vertex_Reset(p_curr));
    swap(p_curr,p_next);
    lap();
  }
  Frontier.del();
  if (iter > maxIters) { ranks = p_curr; free(p_next); iterations = maxIters; }
  else { ranks = p_next; free(p_curr); iterations = iter; }
}

int main(int argc, char* argv[]) {
  commandLine P(argc, argv, " [-rounds R] [-maxiters N] <prefix>");
  char* iFile = P.getArgument(0);
  long rounds = P.getOptionLongValue("-rounds", 3);

  timer t;
  t.start();
  graph<symmetricVertex> G = readGraphFromBinary<symmetricVertex>(iFile, true);
  std::cout << "load_s " << t.stop() << std::endl;

  Compute(G, P);
  for (long r = 0; r < rounds; r++) {
    free(ranks);
    t.start();
    Compute(G, P);
    std::cout << "round " << r << " " << t.stop() << std::endl;
  }

  std::vector<uintE> order(G.n);
  for (long i = 0; i < G.n; i++) order[i] = i;
  long k = std::min<long>(10, G.n);
  std::partial_sort(order.begin(), order.begin() + k, order.end(),
                    [](uintE a, uintE b) {
                      return ranks[a] > ranks[b] || (ranks[a] == ranks[b] && a < b);
                    });
  std::cout << "iterations " << iterations << std::endl;
  for (size_t i = 0; i < seconds.size(); i++)
    std::cout << "iteration " << i << " " << seconds[i] << std::endl;
  std::cout << std::setprecision(10);
  for (long i = 0; i < k; i++)
    std::cout << "top " << i << " " << order[i] << " " << ranks[order[i]] << std::endl;
  free(ranks);
  G.del();
}
