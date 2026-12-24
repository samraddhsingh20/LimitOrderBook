#pragma once
#include "lob/order_book.hpp"

#include <algorithm>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

namespace lob {

// Synthetic single-instrument order flow, fixed by its seed.
//
// `fill`  builds a book of about `depth` resting orders, with cancels mixed in so that
//         memory is already well used when measurement starts.
// `burst` is the measured part, at a steady depth: about 55% new passive orders, 40% cancels
//         of a random live order, and 5% orders that cross the spread and trade. Most orders
//         sit near the touch (geometric distance from the mid price), and the mid follows a
//         random walk.
struct Workload {
    std::vector<Command> fill;
    std::vector<Command> burst;
};

inline Workload make_workload(std::uint32_t depth, std::size_t burst_size, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::geometric_distribution<int> distance(0.02);  // mean of 49 ticks
    std::uniform_int_distribution<Quantity> quantity(1, 100);
    std::uniform_int_distribution<int> percent(0, 99);

    OrderBook book(depth * 4 + 1024);  // tells us which orders are still live
    std::vector<OrderId> live;
    std::unordered_map<OrderId, std::size_t> where;
    const auto forget = [&](OrderId id) {
        const auto it = where.find(id);
        if (it == where.end()) return;
        live[it->second] = live.back();
        where[live.back()] = it->second;
        live.pop_back();
        where.erase(it);
    };

    Workload w;
    OrderId next_id = 1;
    int mid = 30'000;
    const auto step = [&](std::vector<Command>& out, int cancel_below, int cross_below) {
        Command c{};
        const int roll = percent(rng);
        if (roll < cancel_below && !live.empty()) {
            c.type = CommandType::Cancel;
            c.id = live[rng() % live.size()];
        } else {
            const bool buy = (rng() & 1) != 0;
            const bool cross = roll < cross_below;
            const int away = cross ? -20 : 1 + distance(rng);
            c.type = CommandType::Limit;
            c.id = next_id++;
            c.side = buy ? Side::Buy : Side::Sell;
            c.price = static_cast<Price>(std::clamp(mid + (buy ? -away : away), 1, 65535));
            c.qty = quantity(rng) * (cross ? 3 : 1);
        }
        out.push_back(c);
        Quantity open = 0;
        book.process(c, [&](const Event& e) {
            if (e.id == c.id) open = e.remaining;
            if (e.type != EventType::Accepted && e.remaining == 0) forget(e.id);
        });
        if (c.type == CommandType::Limit && open > 0) {
            where[c.id] = live.size();
            live.push_back(c.id);
        }
        if (percent(rng) == 0) mid = std::clamp(mid + ((rng() & 1) != 0 ? 1 : -1), 10'000, 50'000);
    };
    while (live.size() < depth) step(w.fill, 30, 32);
    for (std::size_t i = 0; i < burst_size; ++i) {
        const int cancels = live.size() < depth ? 30 : 50;  // steers back to the wanted depth
        step(w.burst, cancels, cancels + 5);
    }
    return w;
}

}  // namespace lob
