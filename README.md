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
| Gateway | `src/server.cpp` | One thread owns every socket. It reads at most 80 orders from a TCP client at a time, and answers them with one send. |

Processing a command makes no heap allocation. A test counts them.

A new order, a cancel or a single fill takes constant time (expected time, for the hash table).

Under overload, TCP clients are slowed down by backpressure and UDP datagrams are dropped by the
kernel. A TCP client that stops reading its reports is disconnected.

## Measurements

Taken on 24 and 25 December 2026 with `tools/measure.sh`, on 24 of GitHub's ARM servers and one
cloud virtual machine. Each machine did five runs, and counts by their median. A range such as
"6.7 to 8.8" is the lowest and the highest of the 24 servers. The raw output of every run is in
[`results/`](results). `tools/ranges.py` turns it into these ranges, and `tools/summarise.py`
shows one machine. Everything is compiled with `-O3 -march=native`.

| Machines | Processor | L2 per core |
|---|---|---|
| 21 **N2** | GitHub's ARM server, Neoverse N2, 4 CPUs, Linux 6.8 or 7.0 | 1 MB |
| 3 **V3** | GitHub's ARM server, Neoverse V3, 4 CPUs, Linux 6.8 | 3 MB |
| 1 **VM** | Cloud virtual machine, Intel Xeon at 2.1 GHz, 4 CPUs, Linux 6.18 | 2 MB |

All of them are shared, virtual machines. GitHub decides which processor a job gets, and names it
only on Linux 7.0. The cache sizes tell the two apart. To repeat it, start the
[Measure workflow](.github/workflows/measure.yml).

### Through the gateway (`build/gateway_latency`)

A client, the gateway and the engine each have a CPU to themselves. The client sends 200,000
commands over loopback into a book of 10,000 resting orders. There is no network card.

**Execution latency** runs from the receive call returning to just before the send call. It
covers decoding, both ring hops, matching and encoding. It leaves out the kernel's network stack,
and any time an order waits in the kernel before it is read.

| Load | ARM p50, µs | ARM p99, µs | VM p50, µs | VM p99, µs |
|---|---|---|---|---|
| TCP or UDP, one order at a time | 0.5 to 0.7 | 1.0 to 1.4 | 1.2 to 1.3 | 3.0 to 3.4 |
| TCP or UDP, 50,000 or 100,000 a second | 0.5 to 0.7 | 1.0 to 1.3 | 1.2 to 1.3 | 6.0 to 6.3 |
| TCP or UDP, 50 separate sends every 1 ms | 0.5 to 0.8 | 1.1 to 1.5 | 1.8 to 3.0 | 12.6 to 12.8 |
| TCP, 50 orders in one send, every 1 ms | 3.3 to 4.8 | 4.4 to 6.6 | 10.7 | 24.6 |
| TCP, 500 orders in one send, every 5 ms | 4.6 to 6.7 | 5.8 to 9.5 | 13.2 | 26.1 |
| TCP, 10 clients sending 50 each at once, every 5 ms | 4.2 to 8.8 | **10 to 21** | 18 | 87 |
| The same, news that another client's order traded with yours | 25 to 35 | **55 to 77** | 58 | 129 |

On every ARM server p99 is under 10 µs in each load but the one with ten
clients. There, one thread answers ten
clients, each with its own system calls. It reads the next client while the engine works on this
one, so an order can wait for another client's answer to be sent. The last row waits on purpose: a
fill caused by another client's order goes out with the client's own next answer, or at the end of
the turn, because a send for each costs everyone more. These two rows have their own runs, in
[`results/ten-clients/`](results/ten-clients). [`results/tried/`](results/tried) has what was
measured for this load and rejected, such as two gateway threads.

These are medians of five runs. In single runs on the ARM servers, p99 went over 10 µs in 5 of 120
runs with 500 orders in one send (the worst 20.5), in 1 of 120 with 50 in one send (10.8), and in
none of the 960 runs of the first three rows. p99.9 is at most 4.2 µs in the first three rows, 5.3
to 16.7 for 50 in one send, and 6.8 to 11.5 for 500.

On the VM p99 is under 10 µs only in the first two rows. It is a noisy machine: with no order book at
all, a bare echo over TCP takes 19 µs at p99.

**The round trip** is what the client sees, with the kernel included. `build/loopback_echo` is the
floor: the same client and message, but the server only sends back what it receives. "Tuned" is
after `tools/tune_loopback.sh`, which removes the machine's firewall rules (`nft flush ruleset`)
and turns off TCP timestamps (`net.ipv4.tcp_timestamps=0`).

| One order at a time over TCP, ARM | p50, µs | p99, µs | Servers with p99 under 10 µs |
|---|---|---|---|
| Bare echo | 6.2 to 7.9 | 6.8 to 10.3 | |
| Order round trip | 6.7 to 8.8 | 7.8 to 11.7 | 12 of 24 |
| Bare echo, tuned | 5.3 to 7.4 | 5.8 to 8.7 | |
| Order round trip, tuned | 5.8 to 8.4 | 6.7 to 10.6 | 22 of 24 |

About nine tenths of the round trip is the kernel. On the VM the order round trip is 9.3 µs at p50
and 21.5 at p99. In bursts the client waits longer: for 500 orders in one send, 45 to 62 µs at p50
and 68 to 96 at p99 on the ARM servers, counted from when the whole burst was due.

### The ring against a mutex (`build/ring_vs_mutex`)

The same items between the same two threads. The other queue is a `std::queue` with a
`std::mutex`, locked once for each operation.

| | Ring | Mutex |
|---|---|---|
| Throughput, ARM, million items a second | 57 to 99 | 1.5 to 5.4 |
| Throughput, VM | 74 | 4.5 |
| There and back, ARM, p50 / p99 in µs | 0.4 to 0.5 / 0.5 to 0.7 | 1.3 to 2.3 / 2.4 to 6.2 |
| There and back, VM | 0.8 / 1.1 | 2.3 / 26.8 |

### Cache misses (`tools/cache_misses.sh hw`)

Read from the ARM processors' own counters. Each book processes the same 1 million commands and
emits identical events. Figures are misses per command, without those of the replay loop.

**The arena's own share.** The same order book, matching code and id table. Only the place where
orders are stored differs: one `malloc` for each order, or this arena.

| Resting orders | L1 misses, middle server | Change in L1, all 24 servers | L2 misses, middle V3 | Change in L2, the 3 V3 servers |
|---|---|---|---|---|
| 1,000 | 1.42 to 0.70 | -50 to -53% | 0.02 to 0.01 | |
| 10,000 | 2.72 to 1.43 | -47 to -48% | 0.04 to 0.01 | |
| 30,000 | 3.13 to 1.62 | -47 to -49% | 1.52 to 0.14 | -90 to -92% |
| 100,000 | 3.68 to 1.81 | -50 to -52% | 7.26 to 2.71 | -60 to -63% |
| 300,000 | 4.26 to 2.12 | -50 to -51% | 9.73 to 4.99 | -47 to -49% |

- Up to 10,000 orders everything fits in L2, so there are almost no L2 misses to save.
- The L2 column counts every line brought into L2, whatever the reason. Counting only the program's
  reads, the arena saves 90 to 92%, 63 to 64% and 54%. The rest are probably hardware prefetches,
  but the counters for prefetches and for writes read 0 on these servers, so this is not confirmed.
- The N2 servers report 0 for every L2 event, so L2 was only measured on the V3.
- A plain arena, with one order in each slot, saves 24 to 48% of L1 misses. The rest comes from
  packing four orders into each cache line.

**Against standard containers** (`std::map`, `std::list`, `std::unordered_map`) this book has 58
to 80% fewer L1 misses. Putting those containers' own nodes in an arena saves only 6 to 26%.

For L2 the standard containers are the tougher comparison, because the version with one `malloc`
for each order brings 35 to 64% more lines into L2 than they do. In reads the two are close. This
book against the standard containers, on the V3 servers:

| Resting orders | Every line brought into L2 | Reads only |
|---|---|---|
| 30,000 | 87 to 89% fewer | 92 to 93% fewer |
| 100,000 | 39 to 43% fewer | 62 to 64% fewer |
| 300,000 | **16 to 17% fewer** | 48 to 49% fewer |

With 300,000 orders, the blocks and the id table's lines in use take about 14 MB, against 3 MB of
L2, so most random cancels miss it in any layout.

`tools/cache_misses.sh sim` repeats this in a simulator, Cachegrind, on any Linux machine. It
gives 47 to 50% fewer L1 misses for the arena's own share.

### Speed (`build/engine_latency`, `build/cache_misses`)

The matching engine alone, one thread, no queue and no network. With 10,000 resting orders it
processes 35 to 44 million commands a second on the ARM servers and 29 million on the VM.

| Resting orders | Standard containers | One `malloc` for each order | Plain arena | This arena |
|---|---|---|---|---|
| 1,000 | 67 to 83 ns | 28 to 32 ns | 22 to 25 ns | 24 to 28 ns |
| 10,000 | 70 to 102 ns | 27 to 43 ns | 21 to 27 ns | 24 to 32 ns |
| 30,000 | 82 to 139 ns | 40 to 67 ns | 29 to 47 ns | 33 to 54 ns |
| 100,000 | 117 to 275 ns | 63 to 129 ns | 48 to 84 ns | 51 to 96 ns |

Time for each command on the ARM servers. **Fewer misses do not mean equally less time.** On the
middle server this arena halves L1 misses but saves only 11 to 25% of the time against one
`malloc` for each order. The plain arena misses more and is still 7 to 13% faster than this one,
because packed blocks need branches that the processor cannot predict. On the VM the difference
between the three is within the noise.

## Limits

- One instrument. Prices are 1 to 65,535 ticks.
- Each open order can hold a whole 64-byte block after many cancels, so memory is reserved for that.
- No persistence or recovery, no authentication or encryption, no risk checks.
- UDP reports can be lost and are not sent again.
- Orders stay in the book when their owner disconnects.
- Both threads spin, so the server uses two full cores even when idle.
