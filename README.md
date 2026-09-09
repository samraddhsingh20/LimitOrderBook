# Low-Latency Limit Order Book (LOB)

A high-throughput, deterministically low-latency limit order book matching engine written in modern C++20. Designed to handle extreme market bursts, this engine avoids all dynamic memory allocations and OS context switches during runtime to achieve sub-microsecond processing latencies.

## Architecture Highlights

* **Price-Time Priority Matching Engine:** Orders are matched based on price aggressiveness, followed by queue position.
* **Custom Memory Arenas:** Pre-allocated contiguous memory pools (`std::vector<Order>`) prevent `malloc`/`free` overhead and page faults mid-burst. Sequential packing ensures the hardware prefetcher maximizes L1/L2 cache utilization.
* **Intrusive Doubly-Linked Lists:** Limit orders are stored as doubly-linked list nodes grouped by price level. This allows for O(1) cancellations by looking up the node via a flat hash map and splicing it out without queue traversal.
* **Lock-Free Inter-Thread Communication:** Utilizes a Single-Producer Single-Consumer (SPSC) Ring Buffer built with `std::atomic` to pass orders from the network thread to the matching engine. `alignas(64)` padding is used on atomic indices to prevent False Sharing (Cache Coherence Ping-Pong).
* **Zero-Blocking UDP Gateway:** Implements a POSIX non-blocking UDP socket to ingest raw binary order payloads in real-time without interrupting the matching engine.

## System Requirements
* C++20 compatible compiler (GCC 10+, Clang 11+, Apple Clang, MSVC 19.29+)
* CMake 3.18 or higher
* Linux/macOS (for POSIX network sockets)

## Build Instructions

To build the engine and the benchmarking suites, run the following commands from the root directory:

```bash
mkdir -p build && cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j$(nproc) # Use sysctl -n hw.ncpu on macOS