#pragma once
#include "lob/arena.hpp"
#include "lob/types.hpp"

#include <bit>
#include <cstdint>

namespace lob {

// The memory arena for resting orders. It decides where in memory each order goes.
//
// The orders at one price are packed, oldest first, into blocks of four. A block is exactly
// one 64-byte cache line. The queue at a price is a linked list of blocks (an "unrolled"
// list). So:
//   - cancelling usually touches only the order's own line. In a list of single orders it
//     also touches both neighbours, which are somewhere else in memory
//   - matching reads four orders per line
//
// An order is named by one 32-bit number: its block's index times four, plus its slot.
class OrderArena {
public:
    using Ref = std::uint32_t;
    static constexpr Ref kNone = kNull;

    // The first and last block of a queue.
    struct Queue {
        std::uint32_t head = kNull;
        std::uint32_t tail = kNull;
    };

    // Every block in use holds at least one open order, so max_orders blocks always suffice.
    explicit OrderArena(std::uint32_t max_orders) : blocks_(max_orders) {}

    [[nodiscard]] OrderId id(Ref r) const noexcept { return blocks_[r / kSlots].id[r % kSlots]; }
    [[nodiscard]] Quantity& quantity(Ref r) noexcept { return blocks_[r / kSlots].qty[r % kSlots]; }
    [[nodiscard]] Price price(Ref r) const noexcept { return blocks_[r / kSlots].price; }
    [[nodiscard]] Side side(Ref r) const noexcept { return blocks_[r / kSlots].side; }

    // The oldest order. Precondition: the queue is not empty.
    [[nodiscard]] Ref front(const Queue& queue) const noexcept {
        const Block& block = blocks_[queue.head];
        // Without branches, because which slots are empty is hard for the CPU to predict.
        unsigned open = 0;  // bit k: slot k holds an order. Never 0 for a block in use
        for (unsigned k = 0; k < kSlots; ++k) open |= static_cast<unsigned>(block.qty[k] != 0) << k;
        return queue.head * kSlots + static_cast<std::uint32_t>(std::countr_zero(open));
    }

    Ref push_back(Queue& queue, OrderId id, Quantity qty, Price price, Side side) noexcept {
        if (queue.tail == kNull || blocks_[queue.tail].used == kSlots) {
            const std::uint32_t index = blocks_.allocate();
            blocks_[index] = Block{{}, {}, queue.tail, kNull, static_cast<std::uint16_t>(price), side, 0};
            if (queue.tail == kNull) queue.head = index;
            else blocks_[queue.tail].next = index;
            queue.tail = index;
        }
        Block& block = blocks_[queue.tail];
        const std::uint32_t slot = block.used++;
        block.id[slot] = id;
        block.qty[slot] = qty;
        return queue.tail * kSlots + slot;
    }

    // Constant time. The block goes back to the arena once all its orders are gone.
    void remove(Queue& queue, Ref r) noexcept {
        const std::uint32_t index = r / kSlots;
        Block& block = blocks_[index];
        block.qty[r % kSlots] = 0;
        if ((block.qty[0] | block.qty[1] | block.qty[2] | block.qty[3]) != 0) return;

        if (block.prev == kNull) queue.head = block.next;
        else blocks_[block.prev].next = block.next;
        if (block.next == kNull) queue.tail = block.prev;
        else blocks_[block.next].prev = block.prev;
        blocks_.release(index);
    }

    [[nodiscard]] static bool empty(const Queue& queue) noexcept { return queue.head == kNull; }

private:
    static constexpr std::uint32_t kSlots = 4;

    struct alignas(64) Block {
        OrderId id[kSlots];
        Quantity qty[kSlots];  // 0: cancelled, filled, or not used yet
        std::uint32_t prev;
        std::uint32_t next;
        std::uint16_t price;
        Side side;
        std::uint8_t used;     // slots ever filled. They fill in order, so slot order is age
    };
    static_assert(sizeof(Block) == 64);

    Arena<Block> blocks_;
};

}  // namespace lob
