#pragma once
#include "types.hpp"
#include "memory_pool.hpp"
#include <map>
#include <unordered_map>
#include <vector>

struct PriceLevel {
    int32_t head_idx = -1;
    int32_t tail_idx = -1;
    Quantity total_qty = 0;
};

class OrderBook {
public:
    explicit OrderBook(size_t max_orders = 1'000'000);

    void process_order(const OrderCommand& cmd);

private:
    void add_limit_order(OrderId id, Price price, Quantity qty, Side side);
    void cancel_order(OrderId id);
    
    // Updated to explicitly take Quantity by reference
    void match(Price price, Quantity& qty, Side side);

    OrderMemoryPool memory_pool_;
    
    // Red-Black trees for Price Levels (std::greater for Bids, std::less for Asks)
    std::map<Price, PriceLevel, std::greater<Price>> bids_;
    std::map<Price, PriceLevel, std::less<Price>> asks_;
    
    // O(1) lookup for cancellation
    std::unordered_map<OrderId, int32_t> order_map_;
};