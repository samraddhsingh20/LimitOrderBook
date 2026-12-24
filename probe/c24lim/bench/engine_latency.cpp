// Matching engine alone: one thread, no queue, no network.
#include "lob/order_book.hpp"
#include "lob/platform.hpp"
#include "percentiles.hpp"
#include "workload.hpp"

#include <cstdio>
#include <vector>

using namespace lob;

int main() {
    constexpr std::uint32_t kDepth = 10'000;
    constexpr std::size_t kBurst = 1'000'000;
    place_thread(1);
    const Workload w = make_workload(kDepth, kBurst, 42);
    std::uint64_t sum = 0;  // printed, so the compiler cannot discard the work
    const auto sink = [&](const Event& e) { sum += e.qty; };

    // Two clock reads with nothing between them: the cost included in every sample below.
    std::vector<std::uint32_t> clock_cost(100'000);
    for (auto& sample : clock_cost) {
        const auto start = now_ns();
        sample = static_cast<std::uint32_t>(now_ns() - start);
    }

    std::vector<std::uint32_t> passive, crossing, cancels;
    for (auto* v : {&passive, &crossing, &cancels}) v->reserve(kBurst);
    {
        OrderBook book(kDepth * 4);
        for (const Command& c : w.fill) book.process(c, sink);
        for (const Command& c : w.burst) {
            const bool crosses = c.side == Side::Buy ? c.price >= book.best_ask()
                                                     : c.price <= book.best_bid();
            const auto start = now_ns();
            book.process(c, sink);
            const auto elapsed = static_cast<std::uint32_t>(now_ns() - start);
            (c.type == CommandType::Cancel ? cancels : crosses ? crossing : passive)
                .push_back(elapsed);
        }
    }
    std::printf("resting orders %u, measured commands %zu\n\n", kDepth, kBurst);
    print_header();
    print_percentiles("clock overhead", clock_cost);
    print_percentiles("new order, rests", passive);
    print_percentiles("new order, trades", crossing);
    print_percentiles("cancel", cancels);

    // Throughput needs no clock inside the loop, so it is the cleaner figure.
    OrderBook book(kDepth * 4);
    for (const Command& c : w.fill) book.process(c, sink);
    const auto start = now_ns();
    for (const Command& c : w.burst) book.process(c, sink);
    const auto elapsed = static_cast<double>(now_ns() - start);
    std::printf("\nthroughput %.1f million commands/s, %.1f ns each  (check %llu)\n",
                static_cast<double>(kBurst) * 1e3 / elapsed, elapsed / static_cast<double>(kBurst),
                static_cast<unsigned long long>(sum));
}
