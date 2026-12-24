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

10,000 resting orders and 1 million commands. Each figure includes about 26 ns of clock overhead.

| | p50 | p99 |
|---|---|---|
| New order that rests | 45 ns | 122 to 127 ns |
| New order that trades | 184 to 187 ns | 462 to 479 ns |
| Cancel | 61 ns | 155 to 204 ns |

Throughput: 32 million commands per second on one thread.

### Through the gateway (`build/gateway_latency`)

**Execution latency** runs from `recv()` returning to just before `send()` is called. It covers
decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack. The
**round trip** is what the client sees over loopback, kernel included. There is no network card
in either.

| Load | Execution p50 | Execution p99 | Round trip p50 |
|---|---|---|---|
| TCP, one at a time | 1.0 to 1.3 µs | 6.2 to 6.6 µs | 8.9 to 9.4 µs |
| UDP, one at a time | 0.9 to 1.3 µs | 3.8 to 4.6 µs | 5.2 to 5.8 µs |
| TCP, 50,000 per second | 1.0 to 1.3 µs | 6.8 to 14.7 µs | 9.6 to 9.8 µs |
| UDP, 50,000 per second | 0.9 to 1.4 µs | 4.4 to 15.2 µs | 5.7 to 6.2 µs |
| TCP, 50 at once every 1 ms | 5.4 to 5.8 µs | 13.7 to 17.6 µs | 103 to 118 µs |
| UDP, 50 at once every 1 ms | 1.9 to 6.3 µs | 16.5 to 201 µs | 58 to 63 µs |

So execution is under 10 µs at the median under every load tested. At p99 it is under 10 µs
with one order at a time, sometimes above it at 50,000 per second, and always above it under
bursts.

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
