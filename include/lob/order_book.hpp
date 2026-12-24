#pragma once
#include "lob/arena.hpp"
#include "lob/id_map.hpp"
#include "lob/price_bitmap.hpp"
#include "lob/types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace lob {

// Single-instrument, single-threaded, price-time priority limit order book.
//
// Valid prices are 1 to 65,535 ticks. Real venues also reject prices outside a band, and
// the bound lets a price level be an array lookup instead of a tree search.
//
// process() never allocates, throws or blocks. It reports what happened through `sink`,
// any callable taking `const Event&`. It is a template parameter so the call can inline.
class OrderBook {
public:
    static constexpr Price kMinPrice = 1;
    static constexpr Price kMaxPrice = PriceBitmap::kTicks - 1;

    explicit OrderBook(std::uint32_t max_orders)
        : orders_(max_orders), ids_(max_orders), books_{HalfBook{}, HalfBook{}} {}

    template <typename Sink>
    void process(const Command& cmd, Sink&& sink) {
        switch (cmd.type) {
            case CommandType::Limit: return on_limit(cmd, sink);
            case CommandType::Market: return on_market(cmd, sink);
            case CommandType::Cancel: return on_cancel(cmd, sink);
        }
        reject(cmd, RejectReason::Malformed, sink);
    }

    // kNull when that side is empty.
    [[nodiscard]] Price best_bid() const noexcept { return half(Side::Buy).occupied.highest(); }
    [[nodiscard]] Price best_ask() const noexcept { return half(Side::Sell).occupied.lowest(); }

    [[nodiscard]] std::uint64_t quantity_at(Side side, Price price) const noexcept {
        return price <= kMaxPrice ? half(side).levels[price].quantity : 0;
    }
    [[nodiscard]] std::uint32_t open_orders() const noexcept { return orders_.in_use(); }

private:
    // 32 bytes, aligned: two orders per 64-byte cache line, and none straddles two lines.
    struct alignas(32) Order {
        OrderId id;
        Quantity qty;
        Price price;
        std::uint32_t prev;
        std::uint32_t next;
        Side side;
    };
    static_assert(sizeof(Order) == 32);

    // FIFO queue of the orders at one price. The head is the oldest and trades first.
    struct Level {
        std::uint32_t head = kNull;
        std::uint32_t tail = kNull;
        std::uint64_t quantity = 0;  // 64-bit: many 32-bit quantities could overflow 32
    };

    struct HalfBook {
        std::unique_ptr<Level[]> levels = std::make_unique<Level[]>(PriceBitmap::kTicks);
        PriceBitmap occupied;
    };

    HalfBook& half(Side s) noexcept { return books_[static_cast<std::size_t>(s)]; }
    const HalfBook& half(Side s) const noexcept { return books_[static_cast<std::size_t>(s)]; }

    [[nodiscard]] std::uint32_t find(OrderId id) const noexcept {
        return ids_.find(id, [this](std::uint32_t index) { return orders_[index].id; });
    }

    template <typename Sink>
    void on_limit(const Command& cmd, Sink& sink) {
        if (cmd.qty == 0) return reject(cmd, RejectReason::BadQuantity, sink);
        if (cmd.price < kMinPrice || cmd.price > kMaxPrice)
            return reject(cmd, RejectReason::BadPrice, sink);
        if (find(cmd.id) != kNull) return reject(cmd, RejectReason::DuplicateId, sink);
        // Checked before matching, so that an order is never half executed then refused.
        // Slightly strict: a crossing order might not have needed a slot.
        if (orders_.full()) return reject(cmd, RejectReason::BookFull, sink);

        sink(Event{cmd.id, cmd.recv_ns, cmd.price, cmd.qty, cmd.qty, EventType::Accepted,
                   RejectReason::None});
        const Quantity left = match(cmd, cmd.price, sink);
        if (left > 0) rest(cmd, left);
    }

    // A market order trades with whatever is there. The remainder is cancelled, never rested.
    template <typename Sink>
    void on_market(const Command& cmd, Sink& sink) {
        if (cmd.qty == 0) return reject(cmd, RejectReason::BadQuantity, sink);
        if (find(cmd.id) != kNull) return reject(cmd, RejectReason::DuplicateId, sink);

        sink(Event{cmd.id, cmd.recv_ns, 0, cmd.qty, cmd.qty, EventType::Accepted,
                   RejectReason::None});
        const Price worst = cmd.side == Side::Buy ? kMaxPrice : kMinPrice;
        const Quantity left = match(cmd, worst, sink);
        if (left > 0)
            sink(Event{cmd.id, cmd.recv_ns, 0, left, 0, EventType::Cancelled, RejectReason::None});
    }

    template <typename Sink>
    void on_cancel(const Command& cmd, Sink& sink) {
        const std::uint32_t index = find(cmd.id);
        if (index == kNull) return reject(cmd, RejectReason::UnknownOrder, sink);
        const Order order = orders_[index];
        remove(index);
        sink(Event{order.id, cmd.recv_ns, order.price, order.qty, 0, EventType::Cancelled,
                   RejectReason::None});
    }

    // Trades cmd against the opposite side while prices cross. Returns the unfilled quantity.
    template <typename Sink>
    Quantity match(const Command& cmd, Price limit, Sink& sink) {
        const bool buying = cmd.side == Side::Buy;
        HalfBook& opposite = half(buying ? Side::Sell : Side::Buy);
        Quantity left = cmd.qty;

        while (left > 0) {
            const Price best = buying ? opposite.occupied.lowest() : opposite.occupied.highest();
            if (best == kNull) break;                      // nothing left to trade with
            if (buying ? best > limit : best < limit) break;  // prices no longer cross

            Level& level = opposite.levels[best];
            const std::uint32_t index = level.head;  // oldest order at the best price
            Order& maker = orders_[index];
            const Quantity traded = std::min(left, maker.qty);
            left -= traded;
            maker.qty -= traded;
            level.quantity -= traded;

            // The resting order set the price, so both sides trade at `best`.
            sink(Event{maker.id, cmd.recv_ns, best, traded, maker.qty, EventType::Fill,
                       RejectReason::None});
            sink(Event{cmd.id, cmd.recv_ns, best, traded, left, EventType::Fill,
                       RejectReason::None});
            if (maker.qty == 0) remove(index);
        }
        return left;
    }

    // Appends to the tail of its price level: last in time priority.
    void rest(const Command& cmd, Quantity qty) noexcept {
        const std::uint32_t index = orders_.allocate();  // cannot fail: full() was checked
        HalfBook& book = half(cmd.side);
        Level& level = book.levels[cmd.price];
        orders_[index] = Order{cmd.id, qty, cmd.price, level.tail, kNull, cmd.side};

        if (level.tail == kNull) {
            level.head = index;
            book.occupied.set(cmd.price);
        } else {
            orders_[level.tail].next = index;
        }
        level.tail = index;
        level.quantity += qty;
        ids_.insert(cmd.id, index);
    }

    // Unlinks an order from anywhere in its queue, in constant time.
    void remove(std::uint32_t index) noexcept {
        const Order order = orders_[index];
        HalfBook& book = half(order.side);
        Level& level = book.levels[order.price];

        if (order.prev == kNull) level.head = order.next;
        else orders_[order.prev].next = order.next;
        if (order.next == kNull) level.tail = order.prev;
        else orders_[order.next].prev = order.prev;

        level.quantity -= order.qty;
        if (level.head == kNull) book.occupied.clear(order.price);
        ids_.erase(order.id, index);
        orders_.release(index);
    }

    template <typename Sink>
    static void reject(const Command& cmd, RejectReason reason, Sink& sink) {
        sink(Event{cmd.id, cmd.recv_ns, cmd.price, cmd.qty, 0, EventType::Rejected, reason});
    }

    Arena<Order> orders_;
    IdMap ids_;
    std::array<HalfBook, 2> books_;
};

}  // namespace lob
