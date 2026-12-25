// Cache misses during a burst, for books that do identical work.
//
// The same order book, with only the memory of its orders swapped. This isolates the arena:
//
//   book              as in the server: OrderArena, four orders to a cache line
//   book-plain-arena  one order per arena slot, in a linked list
//   book-malloc       one malloc() per order, in the same linked list
//
// A book made of standard containers, for comparison:
//
//   stl-malloc        nodes from the heap
//   stl-arena         the same code, nodes from an arena
//
// Usage: cache_misses BOOK [resting orders] [burst commands]
//
// Under Cachegrind only the burst is counted, not building the book. BOOK can also be `none`:
// just the replay loop, so that its misses can be subtracted. Outside Cachegrind the program
// reads the CPU's own counters where the machine allows it. See tools/cache_misses.sh.
#include "hw_counters.hpp"
#include "lob/order_book.hpp"
#include "lob/platform.hpp"
#include "node_arena.hpp"
#include "other_order_stores.hpp"
#include "stl_book.hpp"
#include "workload.hpp"

#if __has_include(<valgrind/cachegrind.h>)
#include <valgrind/cachegrind.h>
#endif
#if !defined(CACHEGRIND_START_INSTRUMENTATION)
#define CACHEGRIND_START_INSTRUMENTATION
#define CACHEGRIND_STOP_INSTRUMENTATION
#endif

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace lob;

namespace {

struct NoBook {
    template <typename Sink>
    void process(const Command& c, Sink&& sink) {
        sink(Event{c.id, c.price, c.qty, 0, EventType::Accepted, RejectReason::None});
    }
};

template <typename Book>
void measure(Book& book, const Workload& w) {
    std::uint64_t sum = 0;  // equal for all the books, which shows that the work was equal
    const auto sink = [&](const Event& e) { sum = sum * 31 + e.id + e.qty + e.remaining; };
    for (const Command& c : w.fill) book.process(c, sink);

    HwCounters counters;
    counters.start();
    const auto start = now_ns();
    CACHEGRIND_START_INSTRUMENTATION;
    for (const Command& c : w.burst) book.process(c, sink);
    CACHEGRIND_STOP_INSTRUMENTATION;
    const auto elapsed = static_cast<double>(now_ns() - start);
    counters.stop();
    const auto n = static_cast<double>(w.burst.size());
    std::printf("ns_per_command %.1f checksum %llx", elapsed / n,
                static_cast<unsigned long long>(sum));
    counters.print(n);
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string variant = argc > 1 ? argv[1] : "";
    const auto depth = static_cast<std::uint32_t>(argc > 2 ? std::stoul(argv[2]) : 10'000);
    const std::size_t burst = argc > 3 ? std::stoul(argv[3]) : 1'000'000;
    const std::uint32_t capacity = static_cast<std::uint32_t>(std::uint64_t{depth} * std::stoul(std::getenv("CAPX")) / 100);
    place_thread(1);
    const Workload w = make_workload(depth, burst, 42);

    if (variant == "stl-malloc") {
        StlBook book(std::pmr::new_delete_resource(), capacity);
        measure(book, w);
    } else if (variant == "stl-arena") {
        NodeArena arena(std::size_t{capacity} * 256 + (1 << 20));
        StlBook book(&arena, capacity);
        measure(book, w);
    } else if (variant == "book") {
        OrderBook book(capacity);
        measure(book, w);
    } else if (variant == "book-malloc") {
        BasicOrderBook<HeapOrders> book(capacity);
        measure(book, w);
    } else if (variant == "book-plain-arena") {
        BasicOrderBook<PlainArenaOrders> book(capacity);
        measure(book, w);
    } else if (variant == "none") {
        NoBook book;
        measure(book, w);
    } else {
        std::fprintf(stderr, "usage: cache_misses book|book-plain-arena|book-malloc|stl-malloc|stl-arena|none"
                             " [resting] [burst]\n");
        return 2;
    }
}
