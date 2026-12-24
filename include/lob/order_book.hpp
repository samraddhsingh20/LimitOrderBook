#pragma once
#include "lob/id_map.hpp"
#include "lob/order_arena.hpp"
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
//
// `Orders` decides where orders live in memory and how those at one price are queued. The
// server uses OrderArena. The benchmarks swap in others, with nothing else changed, to
// measure what the arena contributes.
template <typename Orders>
class BasicOrderBook {
public:
    static constexpr Price kMinPrice = 1;
    static constexpr Price kMaxPrice = PriceBitmap::kTicks - 1;

    explicit BasicOrderBook(std::uint32_t max_orders)
        : orders_(max_orders), ids_(max_orders), max_orders_(max_orders) {}

    template <typename Sink>
    void process(const Command& cmd, Sink&& sink) {
        switch (cmd.type) {
            case CommandType::Limit: return on_limit(cmd, sink);
            case CommandType::Market: return on_market(cmd, sink);
            case CommandType::Cancel: return on_cancel(cmd, sink);
            case CommandType::Malformed: return reject(cmd, RejectReason::Malformed, sink);
        }
    }

    // kNull when that side is empty.
    [[nodiscard]] Price best_bid() const noexcept { return half(Side::Buy).occupied.highest(); }
    [[nodiscard]] Price best_ask() const noexcept { return half(Side::Sell).occupied.lowest(); }

    [[nodiscard]] std::uint64_t quantity_at(Side side, Price price) const noexcept {
        return price <= kMaxPrice ? half(side).levels[price].quantity : 0;
    }
    [[nodiscard]] std::uint32_t open_orders() const noexcept { return open_orders_; }

private:
    using Ref = typename Orders::Ref;

    // FIFO queue of the orders at one price.
    struct Level {
        typename Orders::Queue queue;
        std::uint64_t quantity = 0;  // 64-bit: many 32-bit quantities could overflow 32
    };

    struct HalfBook {
        std::unique_ptr<Level[]> levels = std::make_unique<Level[]>(PriceBitmap::kTicks);
        PriceBitmap occupied;
    };

    HalfBook& half(Side s) noexcept { return books_[static_cast<std::size_t>(s)]; }
    const HalfBook& half(Side s) const noexcept { return books_[static_cast<std::size_t>(s)]; }

    [[nodiscard]] Ref find(OrderId id) const noexcept {
        return ids_.find(id, [this](Ref r) { return orders_.id(r); });
    }

    template <typename Sink>
    void on_limit(const Command& cmd, Sink& sink) {
        if (cmd.qty == 0) return reject(cmd, RejectReason::BadQuantity, sink);
        if (cmd.price < kMinPrice || cmd.price > kMaxPrice)
            return reject(cmd, RejectReason::BadPrice, sink);
        if (find(cmd.id) != Orders::kNone) return reject(cmd, RejectReason::DuplicateId, sink);
        // Checked before matching, so that an order is never half executed then refused.
        // Slightly strict: a crossing order might not have needed a slot.
        if (open_orders_ == max_orders_) return reject(cmd, RejectReason::BookFull, sink);

        sink(Event{cmd.id, cmd.recv_ns, cmd.price, cmd.qty, cmd.qty, EventType::Accepted,
                   RejectReason::None});
        const Quantity left = match(cmd, cmd.price, sink);
        if (left > 0) rest(cmd, left);
    }

    // A market order trades with whatever is there. The remainder is cancelled, never rested.
    template <typename Sink>
    void on_market(const Command& cmd, Sink& sink) {
        if (cmd.qty == 0) return reject(cmd, RejectReason::BadQuantity, sink);
        if (find(cmd.id) != Orders::kNone) return reject(cmd, RejectReason::DuplicateId, sink);

        sink(Event{cmd.id, cmd.recv_ns, 0, cmd.qty, cmd.qty, EventType::Accepted,
                   RejectReason::None});
        const Price worst = cmd.side == Side::Buy ? kMaxPrice : kMinPrice;
        const Quantity left = match(cmd, worst, sink);
        if (left > 0)
            sink(Event{cmd.id, cmd.recv_ns, 0, left, 0, EventType::Cancelled, RejectReason::None});
    }

    template <typename Sink>
    void on_cancel(const Command& cmd, Sink& sink) {
        const Ref order = find(cmd.id);
        if (order == Orders::kNone) return reject(cmd, RejectReason::UnknownOrder, sink);
        const Price price = orders_.price(order);
        const Quantity open = orders_.quantity(order);
        remove(half(orders_.side(order)), price, order, open);
        sink(Event{cmd.id, cmd.recv_ns, price, open, 0, EventType::Cancelled, RejectReason::None});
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
            const Ref order = orders_.front(level.queue);  // the oldest at the best price
            const OrderId maker = orders_.id(order);
            Quantity& maker_open = orders_.quantity(order);
            const Quantity traded = std::min(left, maker_open);
            const Quantity maker_left = maker_open - traded;
            left -= traded;

            // The resting order set the price, so both sides trade at `best`.
            sink(Event{maker, cmd.recv_ns, best, traded, maker_left, EventType::Fill,
                       RejectReason::None});
            sink(Event{cmd.id, cmd.recv_ns, best, traded, left, EventType::Fill,
                       RejectReason::None});
            if (maker_left == 0) {
                remove(opposite, best, order, traded);
            } else {
                maker_open = maker_left;
                level.quantity -= traded;
            }
        }
        return left;
    }

    // Joins the back of the queue at its price: last in time priority.
    void rest(const Command& cmd, Quantity qty) noexcept {
        HalfBook& book = half(cmd.side);
        Level& level = book.levels[cmd.price];
        if (orders_.empty(level.queue)) book.occupied.set(cmd.price);
        const Ref order = orders_.push_back(level.queue, cmd.id, qty, cmd.price, cmd.side);
        level.quantity += qty;
        ids_.insert(cmd.id, order);
        ++open_orders_;
    }

    // Removes an order from anywhere in its queue, in constant time.
    void remove(HalfBook& book, Price price, Ref order, Quantity open) noexcept {
        Level& level = book.levels[price];
        ids_.erase(orders_.id(order), order);
        orders_.remove(level.queue, order);
        level.quantity -= open;
        if (orders_.empty(level.queue)) book.occupied.clear(price);
        --open_orders_;
    }

    template <typename Sink>
    static void reject(const Command& cmd, RejectReason reason, Sink& sink) {
        sink(Event{cmd.id, cmd.recv_ns, cmd.price, cmd.qty, 0, EventType::Rejected, reason});
    }

    Orders orders_;
    IdMap<Ref, Orders::kNone> ids_;
    std::array<HalfBook, 2> books_;
    std::uint32_t open_orders_ = 0;
    std::uint32_t max_orders_;
};

using OrderBook = BasicOrderBook<OrderArena>;

}  // namespace lob
