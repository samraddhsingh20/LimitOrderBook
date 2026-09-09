#include "../include/types.hpp"
#include <iostream>
#include <vector>
#include <chrono>
#include <algorithm>
#include <iomanip>
#include <random>
#include <map>
#include <list>

using namespace std::chrono;

// NAIVE BASELINE: Uses std::list which dynamically allocates nodes on the heap.
// This causes severe memory fragmentation and L1/L2 cache misses.
class NaiveOrderBook {
public:
    void process_order(const OrderCommand& cmd) {
        if (cmd.type == OrderType::Cancel) {
            return; // Omitted for brevity in baseline
        } else {
            Quantity remaining_qty = cmd.qty;
            match(cmd.price, remaining_qty, cmd.side);
            if (remaining_qty > 0) {
                if (cmd.side == Side::Buy) {
                    bids_[cmd.price].push_back({cmd.id, cmd.price, remaining_qty, cmd.side, -1, -1});
                } else {
                    asks_[cmd.price].push_back({cmd.id, cmd.price, remaining_qty, cmd.side, -1, -1});
                }
            }
        }
    }

private:
    void match(Price price, Quantity& qty, Side side) {
        if (side == Side::Buy) {
            for (auto it = asks_.begin(); it != asks_.end() && qty > 0; ) {
                if (it->first > price) break;
                auto& queue = it->second;
                for (auto q_it = queue.begin(); q_it != queue.end() && qty > 0; ) {
                    Quantity fill = std::min(qty, q_it->qty);
                    qty -= fill;
                    q_it->qty -= fill;
                    if (q_it->qty == 0) q_it = queue.erase(q_it); // Deallocates node, causing fragmentation
                    else ++q_it;
                }
                if (queue.empty()) it = asks_.erase(it);
                else ++it;
            }
        } else {
            for (auto it = bids_.begin(); it != bids_.end() && qty > 0; ) {
                if (it->first < price) break;
                auto& queue = it->second;
                for (auto q_it = queue.begin(); q_it != queue.end() && qty > 0; ) {
                    Quantity fill = std::min(qty, q_it->qty);
                    qty -= fill;
                    q_it->qty -= fill;
                    if (q_it->qty == 0) q_it = queue.erase(q_it);
                    else ++q_it;
                }
                if (queue.empty()) it = bids_.erase(it);
                else ++it;
            }
        }
    }

    std::map<Price, std::list<Order>, std::greater<Price>> bids_;
    std::map<Price, std::list<Order>, std::less<Price>> asks_;
};

int main() {
    const size_t NUM_ORDERS = 1'000'000;
    NaiveOrderBook book;
    std::vector<OrderCommand> orders;
    orders.reserve(NUM_ORDERS);

    std::mt19937 rng(42);
    std::uniform_int_distribution<Price> price_dist(1000, 1050);
    std::uniform_int_distribution<Quantity> qty_dist(10, 100);
    std::uniform_int_distribution<int> side_dist(0, 1);

    for (size_t i = 1; i <= NUM_ORDERS; ++i) {
        Side side = (side_dist(rng) == 0) ? Side::Buy : Side::Sell;
        orders.push_back({OrderType::Limit, i, price_dist(rng), qty_dist(rng), side});
    }

    for (size_t i = 0; i < NUM_ORDERS; ++i) {
        book.process_order(orders[i]);
    }

    std::cout << "Baseline execution complete.\n";
    return 0;
}