// The lock-free ring against the same bounded queue guarded by a mutex.
//
//   throughput   one thread pushes as fast as it can, the other pops
//   round trip   one item goes to the other thread and back, through two queues. This is
//                what an order does between the gateway and the engine
//
// Both queues have the same capacity and items, and both threads spin when they must wait.
#include "lob/platform.hpp"
#include "lob/spsc_ring.hpp"
#include "percentiles.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace lob;

namespace {

constexpr std::size_t kCapacity = 1 << 10;

template <typename T, std::size_t Capacity>
class MutexQueue {
public:
    bool try_push(const T& item) {
        const std::lock_guard lock(mutex_);
        if (tail_ - head_ == Capacity) return false;
        slots_[tail_++ % Capacity] = item;
        return true;
    }
    bool try_pop(T& out) {
        const std::lock_guard lock(mutex_);
        if (head_ == tail_) return false;
        out = slots_[head_++ % Capacity];
        return true;
    }

private:
    std::mutex mutex_;
    std::size_t head_ = 0, tail_ = 0;
    std::array<T, Capacity> slots_{};
};

template <typename Queue>
void push(Queue& queue, const Command& item) {
    while (!queue.try_push(item)) cpu_relax();
}
template <typename Queue>
void pop(Queue& queue, Command& item) {
    while (!queue.try_pop(item)) cpu_relax();
}

template <typename Queue>
double million_per_second() {
    constexpr std::uint64_t kItems = 5'000'000;
    const auto queue = std::make_unique<Queue>();
    std::thread consumer([&] {
        place_thread(2);
        Command item{};
        for (std::uint64_t i = 0; i < kItems; ++i) pop(*queue, item);
    });
    place_thread(1);
    Command item{};
    const auto start = now_ns();
    for (std::uint64_t i = 0; i < kItems; ++i) {
        item.id = i;
        push(*queue, item);
    }
    consumer.join();
    return static_cast<double>(kItems) * 1e3 / static_cast<double>(now_ns() - start);
}

template <typename Queue>
std::vector<std::uint32_t> round_trips() {
    constexpr std::size_t kTrips = 500'000;
    const auto there = std::make_unique<Queue>();
    const auto back = std::make_unique<Queue>();
    std::thread echo([&] {
        place_thread(2);
        Command item{};
        for (std::size_t i = 0; i < kTrips; ++i) {
            pop(*there, item);
            push(*back, item);
        }
    });
    place_thread(1);
    std::vector<std::uint32_t> samples;
    samples.reserve(kTrips);
    Command item{};
    for (std::size_t i = 0; i < kTrips; ++i) {
        const auto start = now_ns();
        push(*there, item);
        pop(*back, item);
        samples.push_back(static_cast<std::uint32_t>(now_ns() - start));
    }
    echo.join();
    return samples;
}

}  // namespace

int main() {
    using Ring = SpscRing<Command, kCapacity>;
    using Locked = MutexQueue<Command, kCapacity>;
    print_header();
    print_percentiles("ring round trip", round_trips<Ring>());
    print_percentiles("mutex round trip", round_trips<Locked>());
    std::printf("queue_throughput ring %.1f mutex %.1f\n", million_per_second<Ring>(),
                million_per_second<Locked>());
}
