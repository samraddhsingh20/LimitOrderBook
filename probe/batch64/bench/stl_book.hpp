#pragma once
#include "lob/types.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory_resource>
#include <unordered_map>

namespace lob {

// The usual textbook order book, built from standard containers. It must emit exactly the
// same events as OrderBook. It has two jobs:
//   - the independent implementation that the randomised test compares OrderBook with
//   - the baseline for the cache measurements
//
// It is a fair baseline: correct, constant-time cancel, and all bookkeeping included. Every
// node comes from `memory`, so malloc and an arena can be compared on identical code.
class StlBook {
public:
    StlBook(std::pmr::memory_resource* memory, std::uint32_t max_orders)
        : bids_(memory), asks_(memory), ids_(memory), max_orders_(max_orders) {
        ids_.reserve(max_orders);
    }

    template <typename Sink>
    void process(const Command& c, Sink&& sink) {
        if (c.type == CommandType::Cancel) {
            const auto it = ids_.find(c.id);
            if (it == ids_.end()) return reject(c, RejectReason::UnknownOrder, sink);
            const Resting o = *it->second;
            if (o.side == Side::Buy) erase(bids_, it);
            else erase(asks_, it);
            sink(Event{o.id, c.recv_ns, o.price, o.qty, 0, EventType::Cancelled, RejectReason::None});
            return;
        }
        const bool market = c.type == CommandType::Market;
        if (c.qty == 0) return reject(c, RejectReason::BadQuantity, sink);
        if (!market && (c.price == 0 || c.price > 65535)) return reject(c, RejectReason::BadPrice, sink);
        if (ids_.contains(c.id)) return reject(c, RejectReason::DuplicateId, sink);
        if (!market && ids_.size() == max_orders_) return reject(c, RejectReason::BookFull, sink);
        sink(Event{c.id, c.recv_ns, market ? 0 : c.price, c.qty, c.qty, EventType::Accepted,
                   RejectReason::None});
        Quantity left = c.qty;
        if (c.side == Side::Buy) {
            match(asks_, c, left, sink, [&](Price p) { return market || p <= c.price; });
            if (left > 0 && !market) rest(bids_, c, left);
        } else {
            match(bids_, c, left, sink, [&](Price p) { return market || p >= c.price; });
            if (left > 0 && !market) rest(asks_, c, left);
        }
        if (left > 0 && market)
            sink(Event{c.id, c.recv_ns, 0, left, 0, EventType::Cancelled, RejectReason::None});
    }

private:
    struct Resting {
        OrderId id;
        Quantity qty;
        Price price;
        Side side;
    };
    using Queue = std::pmr::list<Resting>;
    struct Level {
        using allocator_type = std::pmr::polymorphic_allocator<>;
        explicit Level(allocator_type a) : orders(a) {}
        Queue orders;
        std::uint64_t quantity = 0;
    };
    using Ids = std::pmr::unordered_map<OrderId, Queue::iterator>;

    template <typename Levels>
    void erase(Levels& levels, typename Ids::iterator it) {
        const auto level = levels.find(it->second->price);
        level->second.quantity -= it->second->qty;
        level->second.orders.erase(it->second);
        if (level->second.orders.empty()) levels.erase(level);
        ids_.erase(it);
    }

    template <typename Levels, typename Sink, typename Crosses>
    void match(Levels& levels, const Command& c, Quantity& left, Sink& sink, Crosses crosses) {
        while (left > 0 && !levels.empty() && crosses(levels.begin()->first)) {
            const auto best = levels.begin();
            Queue& queue = best->second.orders;
            while (left > 0 && !queue.empty()) {
                Resting& maker = queue.front();
                const Quantity traded = std::min(left, maker.qty);
                left -= traded;
                maker.qty -= traded;
                best->second.quantity -= traded;
                sink(Event{maker.id, c.recv_ns, best->first, traded, maker.qty, EventType::Fill,
                           RejectReason::None});
                sink(Event{c.id, c.recv_ns, best->first, traded, left, EventType::Fill,
                           RejectReason::None});
                if (maker.qty == 0) {
                    ids_.erase(maker.id);
                    queue.pop_front();
                }
            }
            if (queue.empty()) levels.erase(best);
        }
    }

    template <typename Levels>
    void rest(Levels& levels, const Command& c, Quantity left) {
        Level& level = levels[c.price];
        level.orders.push_back({c.id, left, c.price, c.side});
        level.quantity += left;
        ids_.emplace(c.id, std::prev(level.orders.end()));
    }

    template <typename Sink>
    static void reject(const Command& c, RejectReason reason, Sink& sink) {
        sink(Event{c.id, c.recv_ns, c.price, c.qty, 0, EventType::Rejected, reason});
    }

    std::pmr::map<Price, Level, std::greater<>> bids_;
    std::pmr::map<Price, Level, std::less<>> asks_;
    Ids ids_;
    std::uint32_t max_orders_;
};

}  // namespace lob
