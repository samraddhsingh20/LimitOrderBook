#pragma once
#include "lob/types.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>

namespace lob {

// Bounded queue for exactly one producer thread and one consumer thread.
//
// Wait-free: each call finishes in a fixed number of steps, with no locks, no
// compare-and-swap and no retry loop.
//
// The counters only increase, and the slot is `counter & (Capacity - 1)`. So full is
// tail - head == Capacity, empty is tail == head, and no slot is wasted telling them apart.
template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0, "power of two");
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<std::size_t>::is_always_lock_free);

public:
    SpscRing() : slots_(std::make_unique<std::array<T, Capacity>>()) {}

    // Producer thread only. False when full.
    [[nodiscard]] bool try_push(const T& item) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);  // only we write it
        if (tail - cached_head_ == Capacity) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ == Capacity) return false;
        }
        (*slots_)[tail & (Capacity - 1)] = item;
        // Release: a consumer that sees the new tail also sees the item written above.
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only. False when empty.
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);  // only we write it
        if (head == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) return false;
        }
        out = (*slots_)[head & (Capacity - 1)];
        // Release: a producer that sees the new head knows that we have finished reading.
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Producer thread only. How many pushes are certain to succeed right now.
    [[nodiscard]] std::size_t free_space() noexcept {
        cached_head_ = head_.load(std::memory_order_acquire);
        return Capacity - (tail_.load(std::memory_order_relaxed) - cached_head_);
    }

private:
    std::unique_ptr<std::array<T, Capacity>> slots_;

    // Each side keeps its own counter beside its private copy of the other side's counter.
    // It reads the shared one only when the copy says full or empty, so in steady flow the
    // two cores rarely pass a cache line back and forth.
    alignas(kNoShare) std::atomic<std::size_t> tail_{0};  // written by the producer
    std::size_t cached_head_ = 0;
    alignas(kNoShare) std::atomic<std::size_t> head_{0};  // written by the consumer
    std::size_t cached_tail_ = 0;
};

}  // namespace lob
