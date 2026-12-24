#pragma once
#include "lob/types.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace lob {

// Fixed-capacity arena of equally sized slots, addressed by 32-bit index.
//
// - One allocation, made at construction. allocate() and release() never call malloc.
// - An index is half the size of a pointer, so more data fits in a cache line.
// - The free list is LIFO: the slot freed last is reused first, and is the one most
//   likely to still be in cache.
// - Slots never handed out come from a bump index, so a fresh book fills memory in order.
//
// T must expose a std::uint32_t member `next`, which holds the free-list link while the
// slot is free. The free list therefore needs no memory of its own.
template <typename T>
class Arena {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    // Value-initialising the array touches every page now, not during trading.
    explicit Arena(std::uint32_t capacity)
        : slots_(std::make_unique<T[]>(capacity)), capacity_(capacity) {}

    // Returns kNull when full. The caller turns that into a reject, not an exception.
    [[nodiscard]] std::uint32_t allocate() noexcept {
        if (free_head_ != kNull) {
            const std::uint32_t index = free_head_;
            free_head_ = slots_[index].next;
            ++in_use_;
            return index;
        }
        if (bump_ == capacity_) return kNull;
        ++in_use_;
        return bump_++;
    }

    void release(std::uint32_t index) noexcept {
        assert(index < bump_ && in_use_ > 0);
        slots_[index].next = free_head_;
        free_head_ = index;
        --in_use_;
    }

    T& operator[](std::uint32_t index) noexcept { return slots_[index]; }
    const T& operator[](std::uint32_t index) const noexcept { return slots_[index]; }

    [[nodiscard]] bool full() const noexcept { return in_use_ == capacity_; }
    [[nodiscard]] std::uint32_t in_use() const noexcept { return in_use_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }

private:
    std::unique_ptr<T[]> slots_;
    std::uint32_t capacity_;
    std::uint32_t bump_ = 0;
    std::uint32_t free_head_ = kNull;
    std::uint32_t in_use_ = 0;
};

}  // namespace lob
