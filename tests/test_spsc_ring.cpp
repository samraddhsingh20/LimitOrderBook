#include "check.hpp"
#include "lob/spsc_ring.hpp"

#include <cstdint>
#include <thread>

using namespace lob;

namespace {

void fills_empties_and_wraps() {
    SpscRing<int, 4> ring;
    int out = 0;
    CHECK(!ring.try_pop(out));
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 4; ++i) CHECK(ring.try_push(round * 4 + i));
        CHECK(!ring.try_push(99));
        CHECK(ring.free_space() == 0);
        for (int i = 0; i < 4; ++i) CHECK(ring.try_pop(out) && out == round * 4 + i);
        CHECK(!ring.try_pop(out));
        CHECK(ring.free_space() == 4);
    }
}

// Nothing lost, repeated, reordered or torn. Also run under ThreadSanitizer, which reports
// a race if either release/acquire pair is weakened.
void two_threads_pass_every_item_in_order() {
    struct Item {
        std::uint64_t value, check;
    };
    constexpr std::uint64_t kItems = 2'000'000;
    SpscRing<Item, 1024> ring;
    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kItems; ++i)
            while (!ring.try_push({i, ~i})) std::this_thread::yield();
    });
    Item item{};
    for (std::uint64_t i = 0; i < kItems; ++i) {
        while (!ring.try_pop(item)) std::this_thread::yield();
        CHECK(item.value == i && item.check == ~i);
    }
    producer.join();
    CHECK(!ring.try_pop(item));
}

}  // namespace

int main() {
    RUN(fills_empties_and_wraps);
    RUN(two_threads_pass_every_item_in_order);
}
