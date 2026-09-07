#pragma once
#include <cstdint>
#include <limits>

using OrderId = uint64_t;
using Price = uint64_t;    // Fixed-point representation (e.g., price * 10000)
using Quantity = uint32_t;

enum class Side : uint8_t {
    Buy = 0,
    Sell = 1
};

enum class OrderType : uint8_t {
    Limit = 0,
    Market = 1,
    Cancel = 2
};

// Packed to fit neatly into cache lines (32 bytes)
struct alignas(32) Order {
    OrderId id;
    Price price;
    Quantity qty;
    Side side;
    
    // Intrusive doubly-linked list pointers for O(1) removal
    int32_t prev_idx = -1;
    int32_t next_idx = -1;
};

struct OrderCommand {
    OrderType type;
    OrderId id;
    Price price;
    Quantity qty;
    Side side;
};