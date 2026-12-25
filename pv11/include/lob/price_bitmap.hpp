#pragma once
#include "lob/types.hpp"

#include <array>
#include <bit>
#include <cstdint>

namespace lob {

// Which of 65,536 price ticks have resting orders. Three levels of 64-bit words: a set bit
// in one level means that the word below it is not empty. Finding the next occupied tick
// takes at most a few count-zeros instructions, however wide the gap is.
class PriceBitmap {
public:
    static constexpr std::uint32_t kTicks = 1u << 16;

    void set(std::uint32_t tick) noexcept {
        leaf_[tick >> 6] |= bit(tick);
        mid_[tick >> 12] |= bit(tick >> 6);
        top_ |= bit(tick >> 12);
    }

    void clear(std::uint32_t tick) noexcept {
        if ((leaf_[tick >> 6] &= ~bit(tick)) != 0) return;
        if ((mid_[tick >> 12] &= ~bit(tick >> 6)) != 0) return;
        top_ &= ~bit(tick >> 12);
    }

    // Lowest set tick, or kNull.
    [[nodiscard]] std::uint32_t lowest() const noexcept {
        if (top_ == 0) return kNull;
        const std::uint32_t a = low(top_);
        const std::uint32_t b = (a << 6) | low(mid_[a]);
        return (b << 6) | low(leaf_[b]);
    }

    // Highest set tick, or kNull.
    [[nodiscard]] std::uint32_t highest() const noexcept {
        if (top_ == 0) return kNull;
        const std::uint32_t a = high(top_);
        const std::uint32_t b = (a << 6) | high(mid_[a]);
        return (b << 6) | high(leaf_[b]);
    }

private:
    static constexpr std::uint64_t bit(std::uint32_t i) noexcept { return 1ull << (i & 63); }
    static std::uint32_t low(std::uint64_t w) noexcept {
        return static_cast<std::uint32_t>(std::countr_zero(w));
    }
    static std::uint32_t high(std::uint64_t w) noexcept {
        return 63u - static_cast<std::uint32_t>(std::countl_zero(w));
    }

    std::uint64_t top_ = 0;
    std::array<std::uint64_t, 16> mid_{};
    std::array<std::uint64_t, 1024> leaf_{};
};

}  // namespace lob
