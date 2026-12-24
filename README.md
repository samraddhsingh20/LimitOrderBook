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
| Memory arena | `include/lob/order_arena.hpp`, `arena.hpp` | One allocation at start-up. Four orders share each 64-byte cache line. |
| Price levels | `include/lob/price_bitmap.hpp` | An array indexed by tick. A 3-level bitmap finds the best price. |
| Order lookup | `include/lob/id_map.hpp` | Flat hash table with linear probing, 8 bytes per entry. |
| Ring buffer | `include/lob/spsc_ring.hpp` | One producer, one consumer, acquire/release, no locks. |
| Wire format | `include/lob/protocol.hpp` | 24-byte little-endian messages. |
| Gateway | `src/server.cpp` | One thread owns every socket: read a batch, collect the replies, send once. |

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
machine is noisy, above all in the tail. "Before" is the version before the last optimisation
([raw output](results/2026-12-24-cloud-vm-before.txt)). Its runs alternated with the new ones.

### Matching engine alone (`build/engine_latency`)

One pinned thread, no queue and no network. The book holds 10,000 resting orders and receives
1 million commands. Each is timed with `steady_clock`, whose own cost of 20 to 26 ns is included.

| | p50 | p99 | p99 before |
|---|---|---|---|
| New order that rests | 40 ns (39 to 44) | 93 ns (83 to 103) | 127 ns |
| New order that trades | 135 ns (133 to 151) | 337 ns (325 to 414) | 478 ns |
| Cancel | 48 ns (47 to 55) | 139 ns (107 to 187) | 176 ns |

Throughput, timed over the whole burst with no clock inside the loop: 37 million commands per
second (36 to 38). Before: 32 million.

### Through the gateway (`build/gateway_latency`)

A client, the gateway and the engine each have a CPU to themselves. The client sends 200,000
commands over loopback into a book of 10,000 resting orders.

**Execution latency** runs from the receive call returning to just before the send call. It
covers decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack,
and any time an order waits in the kernel before it is read. The **round trip** is what the
client sees, all of that included. Except for "one at a time", it counts from when each command
was due. There is no network card in either.

| Load | Execution p50, µs | Execution p99, µs | p99 before | Round trip p50, µs |
|---|---|---|---|---|
| TCP, one at a time | 1.2 (1.2 to 1.5) | 5.1 (4.8 to 5.8) | 6.5 | 10.4 (10.1 to 10.6) |
| UDP, one at a time | 1.1 (1.1 to 1.4) | 4.5 (3.9 to 5.2) | 4.5 | 6.4 (6.0 to 6.9) |
| TCP, 50,000 per second | 1.2 (1.2 to 1.4) | 6.8 (4.9 to 11.2) | 7.0 | 10.4 (10.0 to 10.7) |
| UDP, 50,000 per second | 1.3 (1.2 to 1.5) | 5.2 (4.1 to 8.3) | 11.0 | 6.8 (4.7 to 7.0) |
| TCP, 50 at once every 1 ms | 1.7 (1.6 to 1.9) | 12.3 (5.0 to 17.4) | 19.0 | 109 (101 to 128) |
| UDP, 50 at once every 1 ms | 2.5 (0.7 to 3.6) | 8.4 (5.1 to 9.7) | 40.5 | 59 (58 to 60) |

Execution is under 3 µs at the median under every load tested. At p99 it is under 10 µs for all
of them except TCP bursts. The last optimisation did not improve round trips over TCP: the
median went from 98 to 109 µs under bursts and from 9.3 to 10.4 µs one at a time.

### Cache misses (`tools/cache_misses.sh sim`)

Simulated with Cachegrind: 48 KB L1 data cache, 2 MB L2, 64-byte lines, no prefetcher. **These
are not hardware counter readings**, because the virtual machine does not expose any. Each book
processes the same 1 million commands and emits identical events. Figures are misses per
command, without those of the replay loop.

| Resting orders | Book | L1 misses | L2 misses |
|---|---|---|---|
| 1,000 | Standard containers, `malloc` | 3.98 | 0.00 |
| | Same containers, arena | 3.21 (-19%) | 0.00 |
| | This order book | 0.91 (-77%) | 0.00 |
| 10,000 | Standard containers, `malloc` | 5.59 | 0.06 |
| | Same containers, arena | 5.15 (-8%) | 0.04 |
| | This order book | 1.54 (-73%) | 0.05 |
| 100,000 | Standard containers, `malloc` | 5.86 | 2.95 |
| | Same containers, arena | 5.38 (-8%) | 2.61 (-11%) |
| | This order book | 1.93 (-67%) | 0.96 (-67%) |

Swapping `malloc` for an arena is the smaller part of the gain. Most comes from what the arena
makes possible: four orders to a cache line, a flat id table, and price levels in an array. Up to
10,000 orders everything fits in L2, so there are almost no L2 misses to save.

`tools/cache_misses.sh hw` reads real counters on a physical Linux machine, or on a Mac with sudo.

### Speed against standard containers (`build/cache_misses`)

The same three books and commands, in real time rather than simulated. No clock inside the loop.

| Resting orders | Standard containers | Same, with arena | This order book | Speed-up in the same run |
|---|---|---|---|---|
| 1,000 | 103 ns | 81 ns | 36 ns | 2.9x (2.3 to 2.9) |
| 10,000 | 111 ns | 87 ns | 36 ns | 3.2x (3.1 to 3.5) |
| 100,000 | 181 ns | 153 ns | 107 ns | 1.7x (1.5 to 2.4) |

## Limits

- One instrument. Prices are 1 to 65,535 ticks.
- Each open order can hold a whole 64-byte block after many cancels, so memory is reserved for that.
- No persistence or recovery, no authentication or encryption, no risk checks.
- UDP reports can be lost and are not sent again.
- Orders stay in the book when their owner disconnects.
- Both threads spin, so the server uses two full cores even when idle.
