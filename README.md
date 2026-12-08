# Fine-grained remote memory access for distributed graph processing

Code for our CS 598 HPN (Fall 2026) project. The report is [`manuscript/ianchen3_FINAL_REPORT.pdf`](manuscript/ianchen3_FINAL_REPORT.pdf).

Here, we investigate distributed shared memory (DSM), an abstraction that presents the memory of several machines as a single shared memory.
Such a DSM can allow shared-memory graph algorithms run in a distributed system, but at the cost of performance (due to latency in remote data accesses).

We compare two ways a DSM can serve these remote accesses:

- **Direct access**: the machine making the access reads or writes the remote memory itself, using one-sided RDMA (remote direct memory access), a network feature that does so without involving the remote CPU.
- **Delegation**: the access is sent as a message to the machine that owns the data, whose CPU performs it and replies.

each a proposed methods in the literature.
We build a minimal system on top of QThreads (threading), MPI (coordination), YGM (delegate), UCX (RMDA) to evaluaet the two approaches on several [applications](src/apps).

The main features of our system include latency hiding (running many lightweight tasks so that synchronous memory accesses do not block computation) and batching (amortizing the cost of individual accesses).
We deliberately do not explore other optimizations, as we are conducting a limited factor analysis of the trade-offs betewen two approaches (direct vs delegate).

## Layout

```
.
|-- experiments
|   |-- drivers
|   `-- microbench
|-- external
|   |-- format-conversion
|   |-- Galois
|   |-- gbbs
|   |-- libgrape-lite
|   |-- ligra
|   |-- parlaylib
|   |-- qthreads
|   `-- ygm
|-- image
|-- manuscript
|-- notes
|-- scripts
`-- src
    `-- apps
```
