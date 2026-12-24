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

Taken in December 2026 on a cloud virtual machine: 4 vCPUs of an Intel Xeon at 2.1 GHz, Linux
6.18, GCC 13.3. Ranges cover three runs. A virtual machine is noisy, above all in the tail.

### Matching engine alone (`build/engine_latency`)

10,000 resting orders and 1 million commands. Each figure includes about 26 to 37 ns of clock
overhead.

| | p50 | p99 |
|---|---|---|
| New order that rests | 46 to 60 ns | 124 to 157 ns |
| New order that trades | 188 to 248 ns | 472 to 806 ns |
| Cancel | 68 to 127 ns | 192 to 343 ns |

Throughput: 21 to 32 million commands per second on one thread.

### Through the gateway (`build/gateway_latency`)

**Execution latency** runs from `recv()` returning to just before `send()` is called. It covers
decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack. The
**round trip** is what the client sees over loopback, kernel included. There is no network card
in either.

| Load | Execution p50 | Execution p99 | Round trip p50 |
|---|---|---|---|
| TCP, one at a time | 1.1 to 1.5 µs | 5.9 to 7.3 µs | 9.1 to 9.5 µs |
| UDP, one at a time | 1.1 to 1.4 µs | 4.2 to 5.0 µs | 5.4 to 6.0 µs |
| TCP, 50,000 per second | 1.2 to 1.6 µs | 8.1 to 29.2 µs | 9.4 to 9.6 µs |
| UDP, 50,000 per second | 1.2 to 1.4 µs | 7.9 to 10.0 µs | 5.8 to 6.3 µs |
| TCP, 50 at once every 1 ms | 4.8 to 5.6 µs | 12.4 to 16.8 µs | 100 to 113 µs |
| UDP, 50 at once every 1 ms | 3.3 to 4.9 µs | 29.7 to 34.8 µs | 57 to 66 µs |

So execution is under 10 µs at the median under every load tested. At p99 it is under 10 µs
only at light load. Under bursts it is not.

### Cache misses (`tools/cache_misses.sh sim`)

Simulated with Cachegrind: 48 KB L1 data cache, 2 MB L2, 64-byte lines, no prefetcher. **These
are not hardware counter readings**, because the virtual machine does not expose any. Each book
processes the same 1 million commands and emits identical events. Figures are misses per
command, without those of the replay loop.

| Resting orders | Book | L1 misses | L2 misses |
|---|---|---|---|
| 1,000 | Standard containers, `malloc` | 3.94 | 0.00 |
| | Same containers, arena | 3.22 (-18%) | 0.00 |
| | This order book | 1.07 (-73%) | 0.00 |
| 10,000 | Standard containers, `malloc` | 5.60 | 0.06 |
| | Same containers, arena | 5.15 (-8%) | 0.04 |
| | This order book | 2.41 (-57%) | 0.15 |
| 100,000 | Standard containers, `malloc` | 5.86 | 2.95 |
| | Same containers, arena | 5.39 (-8%) | 2.61 (-11%) |
| | This order book | 2.89 (-51%) | 1.61 (-45%) |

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
