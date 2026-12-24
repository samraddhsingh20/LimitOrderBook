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

    // Every block in use holds at least one open order, so max_orders blocks always suffice.
    explicit OrderBook(std::uint32_t max_orders)
        : blocks_(max_orders), ids_(max_orders), max_orders_(max_orders) {}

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
    // Four consecutive orders of one price level, in exactly one 64-byte cache line.
    //
    // A level is a linked list of blocks: an "unrolled" list. Cancelling usually touches only
    // the order's own block, where a list of single orders would also touch both neighbours.
    // Matching reads four orders per cache line.
    struct alignas(64) Block {
        static constexpr std::uint32_t kSlots = 4;
        OrderId id[kSlots];
        Quantity qty[kSlots];  // 0: cancelled, filled, or not used yet
        std::uint32_t prev;
        std::uint32_t next;
        std::uint16_t price;
        Side side;
        std::uint8_t used;     // slots ever filled. They fill in order, so slot order is age
    };
    static_assert(sizeof(Block) == 64 && kMaxPrice <= 0xFFFF);

    // An order's location is one number: its block's index times four, plus its slot.
    static constexpr std::uint32_t location(std::uint32_t block, std::uint32_t slot) noexcept {
        return block * Block::kSlots + slot;
    }

    // FIFO queue of the orders at one price. The head block holds the oldest.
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
        return ids_.find(id, [this](std::uint32_t at) {
            return blocks_[at / Block::kSlots].id[at % Block::kSlots];
        });
    }

    template <typename Sink>
    void on_limit(const Command& cmd, Sink& sink) {
        if (cmd.qty == 0) return reject(cmd, RejectReason::BadQuantity, sink);
        if (cmd.price < kMinPrice || cmd.price > kMaxPrice)
            return reject(cmd, RejectReason::BadPrice, sink);
        if (find(cmd.id) != kNull) return reject(cmd, RejectReason::DuplicateId, sink);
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
        const std::uint32_t at = find(cmd.id);
        if (at == kNull) return reject(cmd, RejectReason::UnknownOrder, sink);
        const std::uint32_t index = at / Block::kSlots;
        const std::uint32_t slot = at % Block::kSlots;
        const Price price = blocks_[index].price;
        const Quantity open = blocks_[index].qty[slot];
        half(blocks_[index].side).levels[price].quantity -= open;
        remove(index, slot);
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
            const std::uint32_t index = level.head;
            Block& block = blocks_[index];
            std::uint32_t slot = 0;  // the oldest open order at the best price
            while (block.qty[slot] == 0) ++slot;  // ends: a block in use has an open order

            const OrderId maker = block.id[slot];
            const Quantity traded = std::min(left, block.qty[slot]);
            const Quantity maker_left = block.qty[slot] - traded;
            left -= traded;
            level.quantity -= traded;

            // The resting order set the price, so both sides trade at `best`.
            sink(Event{maker, cmd.recv_ns, best, traded, maker_left, EventType::Fill,
                       RejectReason::None});
            sink(Event{cmd.id, cmd.recv_ns, best, traded, left, EventType::Fill,
                       RejectReason::None});
            if (maker_left == 0) remove(index, slot);
            else block.qty[slot] = maker_left;
        }
        return left;
    }

    // Takes the next slot of the level's last block: last in time priority.
    void rest(const Command& cmd, Quantity qty) noexcept {
        HalfBook& book = half(cmd.side);
        Level& level = book.levels[cmd.price];
        if (level.tail == kNull || blocks_[level.tail].used == Block::kSlots) {
            const std::uint32_t index = blocks_.allocate();  // cannot fail: see the constructor
            blocks_[index] = Block{{}, {}, level.tail, kNull, static_cast<std::uint16_t>(cmd.price),
                                   cmd.side, 0};
            if (level.tail == kNull) {
                level.head = index;
                book.occupied.set(cmd.price);
            } else {
                blocks_[level.tail].next = index;
            }
            level.tail = index;
        }
        Block& block = blocks_[level.tail];
        const std::uint32_t slot = block.used++;
        block.id[slot] = cmd.id;
        block.qty[slot] = qty;
        level.quantity += qty;
        ids_.insert(cmd.id, location(level.tail, slot));
        ++open_orders_;
    }

    // Removes an order in constant time. The block goes too once all its orders are gone.
    void remove(std::uint32_t index, std::uint32_t slot) noexcept {
        Block& block = blocks_[index];
        ids_.erase(block.id[slot], location(index, slot));
        --open_orders_;
        block.qty[slot] = 0;
        if ((block.qty[0] | block.qty[1] | block.qty[2] | block.qty[3]) != 0) return;

        HalfBook& book = half(block.side);
        Level& level = book.levels[block.price];
        if (block.prev == kNull) level.head = block.next;
        else blocks_[block.prev].next = block.next;
        if (block.next == kNull) level.tail = block.prev;
        else blocks_[block.next].prev = block.prev;
        if (level.head == kNull) book.occupied.clear(block.price);
        blocks_.release(index);
    }

    template <typename Sink>
    static void reject(const Command& cmd, RejectReason reason, Sink& sink) {
        sink(Event{cmd.id, cmd.recv_ns, cmd.price, cmd.qty, 0, EventType::Rejected, reason});
    }

    Arena<Block> blocks_;
    IdMap ids_;
    std::array<HalfBook, 2> books_;
    std::uint32_t open_orders_ = 0;
    std::uint32_t max_orders_;
};

}  // namespace lob
