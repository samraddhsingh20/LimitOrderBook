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
| Ring buffer | `include/lob/spsc_ring.hpp` | One producer, one consumer, acquire/release, no locks. In a burst, up to 16 items are published at once. |
| Wire format | `include/lob/protocol.hpp` | 24-byte little-endian messages. |
| Gateway | `src/server.cpp` | One thread owns every socket: read a batch, collect the replies, send once. A batch has at most 80 orders from each TCP client. |

Processing a command makes no heap allocation. A test counts them.

A new order, a cancel or a single fill takes constant time (expected time, for the hash table).

Under overload, TCP clients are slowed down by backpressure and UDP datagrams are dropped by the
kernel. A TCP client that stops reading its reports is disconnected.

## Measurements

Taken on 24 December 2026 with `tools/measure.sh`, five runs on each machine. Every figure is the
median of the five runs. The raw output, with every run, is in [`results/`](results), and
`tools/summarise.py` turns it into the figures below. Everything is compiled with
`-O3 -march=native`.

| Machine | Processor | L2 per core |
|---|---|---|
| **V3** | GitHub's ARM server, Neoverse V3, 4 CPUs | 3 MB |
| **N2** | GitHub's ARM server, Neoverse N2, 4 CPUs | 1 MB |
| **VM** | Cloud virtual machine, Intel Xeon at 2.1 GHz, 4 CPUs, Linux 6.18 | 2 MB |

GitHub's servers ran Linux 6.8 or 7.0, so there are four of them. A range such as "7.0 to 8.3"
covers all four. On Linux 6.8 the raw output has no processor name, but the cache sizes and
counters tell the two apart. To repeat it on GitHub's servers, start the
[Measure workflow](.github/workflows/measure.yml).

### Through the gateway (`build/gateway_latency`)

A client, the gateway and the engine each have a CPU to themselves. The client sends 200,000
commands over loopback into a book of 10,000 resting orders. There is no network card.

**Execution latency** runs from the receive call returning to just before the send call. It
covers decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack,
and any time an order waits in the kernel before it is read.

| Load | ARM p50, µs | ARM p99, µs | VM p50, µs | VM p99, µs |
|---|---|---|---|---|
| TCP or UDP, one order at a time | 0.5 to 0.6 | 1.0 to 1.2 | 1.3 to 1.4 | 4.1 to 5.2 |
| TCP or UDP, 50,000 or 100,000 a second | 0.5 to 0.6 | 1.0 to 1.2 | 1.4 to 1.5 | 8.8 to 13.4 |
| TCP or UDP, 50 separate sends every 1 ms | 0.6 to 0.7 | 1.2 to 1.3 | 2.0 to 4.7 | 12.4 to 17.6 |
| TCP, 50 orders in one send, every 1 ms | 3.3 to 4.8 | 4.4 to 6.3 | 15.7 | 29.5 |
| TCP, 500 orders in one send, every 5 ms | 4.6 to 6.7 | 5.6 to 8.4 | 18.2 | 29.9 |
| TCP, 10 clients sending 50 each at once, every 5 ms | 27 to 40 | 49 to 69 | 109 | 178 |

On the ARM servers p99 is under 10 µs in every load but the last. There, all the replies wait
until all ten clients have been read, and each client costs its own system calls. In single runs
of the 500-order load, p99 went as high as 14.9 µs.

On the VM p99 is under 10 µs only for one order at a time and in some of the steady loads. It is a noisy machine: with no order book
at all, a bare echo over TCP takes 30 µs at p99.

**The round trip** is what the client sees, with the kernel included. `build/loopback_echo` is the
floor: the same client and message, but the server only sends back what it receives. "Tuned" is
after `tools/tune_loopback.sh`, which removes the machine's firewall rules and turns TCP
timestamps off.

| One order at a time over TCP, µs | V3, 6.8 | V3, 7.0 | N2, 6.8 | N2, 7.0 | VM |
|---|---|---|---|---|---|
| Bare echo, p50 / p99 | 6.3 / 7.2 | 6.4 / 7.0 | 7.0 / 7.6 | 7.5 / 9.7 | 8.6 / 30.2 |
| Order round trip, p50 / p99 | 7.0 / 8.0 | 7.1 / 8.2 | 7.6 / 9.0 | 8.3 / 11.5 | 11.0 / 33.4 |
| Bare echo, tuned | 5.5 / 6.0 | 5.4 / 6.2 | 6.7 / 7.2 | 6.5 / 7.6 | |
| Order round trip, tuned | 6.1 / 6.9 | 6.2 / 7.2 | 7.4 / 8.6 | 7.3 / 9.2 | |

About nine tenths of the round trip is the kernel. In bursts the client waits longer. For 500
orders in one send, the round trip is 45 to 62 µs at p50 and 71 to 96 at p99, counted from when
the whole burst was due.

### The ring against a mutex (`build/ring_vs_mutex`)

The same items between the same two threads. The other queue is a `std::queue` with a
`std::mutex`, locked once for each operation.

| | Ring | Mutex |
|---|---|---|
| Throughput, ARM, million items a second | 73 to 97 | 3.1 to 5.4 |
| Throughput, VM | 86 | 4.3 |
| There and back, ARM, p50 / p99 in µs | 0.4 to 0.5 / 0.5 to 0.7 | 1.6 to 2.1 / 2.9 to 6.1 |
| There and back, VM | 0.9 / 1.2 | 2.5 / 26.7 |

### Cache misses (`tools/cache_misses.sh hw`)

Read from the ARM processors' own counters. Each book processes the same 1 million commands and
emits identical events. Figures are misses per command, without those of the replay loop.

**The arena's own share.** The same order book, matching code and id table. Only the place where
orders are stored differs: one `malloc` for each order, or this arena.

| Resting orders | L1, V3 | L1, N2 | L2, V3 |
|---|---|---|---|
| 1,000 | 1.35 to 0.66 (-51%) | 1.42 to 0.71 (-50%) | 0.00 |
| 10,000 | 2.67 to 1.43 (-46%) | 2.72 to 1.44 (-47%) | 0.03 to 0.01 |
| 30,000 | 3.12 to 1.64 (-47%) | 3.15 to 1.64 (-48%) | 1.54 to 0.13 (-92%) |
| 100,000 | 3.87 to 1.92 (-50%) | 3.73 to 1.85 (-50%) | 7.32 to 2.72 (-63%) |
| 300,000 | 4.53 to 2.29 (-49%) | 4.24 to 2.12 (-50%) | 9.78 to 4.89 (-50%) |

These are the Linux 6.8 servers. The other two agree within 3 percentage points for L1, and
within 6 for L2.

- Up to 10,000 orders everything fits in L2, so there are no L2 misses to save.
- The L2 column counts every line brought into L2, whatever the reason. Counting only the program's
  reads, the arena saves 92%, 63% and 54%. The rest are probably hardware prefetches, but the
  counters for prefetches and for writes read 0 on these servers, so this is not confirmed.
- The N2 servers report 0 for every L2 event, so L2 was only measured on the V3.
- A plain arena, with one order in each slot, saves 24 to 47% of L1 misses. The rest comes from
  packing four orders into each cache line.

**Against standard containers** (`std::map`, `std::list`, `std::unordered_map`) this book has 59
to 80% fewer L1 misses. Putting those containers' own nodes in an arena saves only 7 to 29%.

For L2 the standard containers are the tougher comparison, because the version with one `malloc`
for each order brings 34 to 66% more lines into L2 than they do. In reads the two are close. This
book against the standard containers, on the V3 servers:

| Resting orders | Every line brought into L2 | Reads only |
|---|---|---|
| 30,000 | 87 to 88% fewer | 92 to 93% fewer |
| 100,000 | 42 to 52% fewer | 63 to 69% fewer |
| 300,000 | **17 to 20% fewer** | 48 to 52% fewer |

`tools/cache_misses.sh sim` repeats this in a simulator, Cachegrind, on any Linux machine. It
gives 47 to 50% fewer L1 misses for the arena's own share.

### Speed (`build/engine_latency`, `build/cache_misses`)

The matching engine alone, one thread, no queue and no network. With 10,000 resting orders it
processes 35 to 44 million commands a second on the ARM servers and 26 million on the VM.

| Resting orders | Standard containers | One `malloc` for each order | Plain arena | This arena |
|---|---|---|---|---|
| 1,000 | 67 to 83 ns | 27 to 32 ns | 22 to 25 ns | 24 to 28 ns |
| 10,000 | 70 to 101 ns | 27 to 42 ns | 21 to 27 ns | 24 to 31 ns |
| 100,000 | 118 to 287 ns | 64 to 97 ns | 50 to 76 ns | 52 to 89 ns |

Time for each command on the ARM servers. **Fewer misses do not mean equally less time.** This
arena halves L1 misses but is at most 28% faster than one `malloc` for each order, and no faster
in the worst case. The plain arena misses more and is still 4 to 23% faster than this one,
because packed blocks need branches that the processor cannot predict. On the VM the difference
between the three is within the noise.

## Limits

- One instrument. Prices are 1 to 65,535 ticks.
- Each open order can hold a whole 64-byte block after many cancels, so memory is reserved for that.
- No persistence or recovery, no authentication or encryption, no risk checks.
- UDP reports can be lost and are not sent again.
- Orders stay in the book when their owner disconnects.
- Both threads spin, so the server uses two full cores even when idle.
