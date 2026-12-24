# Limit Order Book

A single-instrument exchange core in C++20: a price-time priority matching engine behind a TCP
and UDP gateway. The two run on separate threads joined by lock-free ring buffers.

```
clients ── TCP / UDP ──> gateway thread ── SPSC ring ──> engine thread
        <── reports ───                 <── SPSC ring ──  (order book)
```

## Build, test, run

Needs CMake 3.18+ and a C++20 compiler, on Linux or macOS. There are no other dependencies.

```bash
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/lob_server --port 9000
```

For the sanitizers, add `-DLOB_SANITIZE=thread` or `-DLOB_SANITIZE=address,undefined`.

## Design

| Part | File | Idea |
|---|---|---|
| Order book | `include/lob/order_book.hpp` | Best price first, then oldest first. Limit, market and cancel. |
| Memory arena | `include/lob/arena.hpp` | One allocation at start-up. Orders are 32 bytes and linked by index. |
| Price levels | `include/lob/price_bitmap.hpp` | An array indexed by tick. A 3-level bitmap finds the best price. |
| Order lookup | `include/lob/id_map.hpp` | Flat hash table with linear probing, 8 bytes per entry. |
| Ring buffer | `include/lob/spsc_ring.hpp` | One producer, one consumer, acquire/release, no locks. |
| Wire format | `include/lob/protocol.hpp` | 24-byte little-endian messages. |
| Gateway | `src/server.cpp` | One thread polls every socket and never blocks. |

Processing a command makes no heap allocation. A test counts them.

A new order, a cancel or a single fill takes constant time (expected time, for the hash table).

Under overload, TCP clients are slowed down by backpressure and UDP datagrams are dropped by the
kernel. A TCP client that stops reading its reports is disconnected.

## Measurements

Taken on 24 December 2026 with `tools/measure.sh` on a cloud virtual machine: 4 vCPUs of an
Intel Xeon at 2.1 GHz, KVM, Linux 6.18, GCC 13.3, `-O3 -march=native`. The raw output is in
[`results/`](results/2026-12-24-cloud-vm.txt), and `tools/summarise.py` turns it into the
figures below.

Each figure is the median of 5 runs, then the lowest and highest run in brackets. A virtual
machine is noisy, above all in the tail.

### Matching engine alone (`build/engine_latency`)

One pinned thread, no queue and no network. The book holds 10,000 resting orders and receives
1 million commands. Each is timed with `steady_clock`, whose own cost of about 26 ns is included.

| | p50 | p99 |
|---|---|---|
| New order that rests | 45 ns (42 to 48) | 124 ns (122 to 127) |
| New order that trades | 185 ns (178 to 194) | 467 ns (462 to 540) |
| Cancel | 61 ns (60 to 64) | 169 ns (148 to 220) |

Throughput, timed over the whole burst with no clock inside the loop: 32 million commands per
second (31.6 to 40.6).

### Through the gateway (`build/gateway_latency`)

A client, the gateway and the engine each have a CPU to themselves. The client sends 200,000
commands over loopback into a book of 10,000 resting orders.

**Execution latency** runs from `recv()` returning to just before `send()` is called. It covers
decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack. The
**round trip** is what the client sees, kernel included. Except for "one at a time", it counts
from when each command was due. There is no network card in either.

| Load | Execution p50, µs | Execution p99, µs | Round trip p50, µs |
|---|---|---|---|
| TCP, one at a time | 1.2 (1.0 to 1.6) | 6.7 (6.0 to 9.0) | 9.5 (9.1 to 10.4) |
| UDP, one at a time | 1.2 (0.9 to 1.5) | 4.9 (4.1 to 5.4) | 6.4 (5.6 to 6.5) |
| TCP, 50,000 per second | 1.4 (1.0 to 1.6) | 13.3 (6.4 to 22.5) | 9.8 (9.5 to 10.7) |
| UDP, 50,000 per second | 1.2 (1.2 to 1.6) | 5.2 (4.6 to 10.2) | 5.9 (5.8 to 6.7) |
| TCP, 50 at once every 1 ms | 5.3 (5.0 to 6.6) | 27.1 (13.5 to 44.2) | 120 (116 to 177) |
| UDP, 50 at once every 1 ms | 3.1 (1.2 to 5.5) | 19.9 (7.7 to 32.1) | 66 (61 to 97) |

So execution is under 10 µs at the median under every load tested. At p99 it is under 10 µs
with one order at a time, but not under bursts.

### Cache misses (`tools/cache_misses.sh sim`)

Simulated with Cachegrind: 48 KB L1 data cache, 2 MB L2, 64-byte lines, no prefetcher. **These
are not hardware counter readings**, because the virtual machine does not expose any. Each book
processes the same 1 million commands and emits identical events. Figures are misses per
command, without those of the replay loop.

| Resting orders | Book | L1 misses | L2 misses |
|---|---|---|---|
| 1,000 | Standard containers, `malloc` | 3.94 | 0.00 |
| | Same containers, arena | 3.22 (-18%) | 0.00 |
| | This order book | 1.01 (-74%) | 0.00 |
| 10,000 | Standard containers, `malloc` | 5.60 | 0.06 |
| | Same containers, arena | 5.15 (-8%) | 0.04 |
| | This order book | 2.17 (-61%) | 0.15 |
| 100,000 | Standard containers, `malloc` | 5.86 | 2.95 |
| | Same containers, arena | 5.39 (-8%) | 2.61 (-11%) |
| | This order book | 2.67 (-54%) | 1.46 (-50%) |

Swapping `malloc` for an arena is the smaller part of the gain. Most comes from what the arena
makes possible: 32-byte orders linked by index, a flat id table, and price levels in an array.
At 10,000 orders this book misses L2 slightly more, because its tables are sized up front.

`tools/cache_misses.sh hw` reads real counters on a physical Linux machine, or on a Mac with sudo.

## Limits

- One instrument. Prices are 1 to 65,535 ticks.
- No persistence or recovery, no authentication or encryption, no risk checks.
- UDP reports can be lost and are not sent again.
- Orders stay in the book when their owner disconnects.
- Both threads spin, so the server uses two full cores even when idle.
