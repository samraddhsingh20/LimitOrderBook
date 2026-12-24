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
        for (int i = 0; i < 4; ++i) CHECK(ring.try_pop(out) && out == round * 4 + i);
        CHECK(!ring.try_pop(out));
    }
}

void staged_items_are_hidden_until_published() {
    SpscRing<int, 4> ring;
    int out = 0;
    for (int i = 0; i < 4; ++i) CHECK(ring.try_stage(i));
    CHECK(!ring.try_stage(99));  // staged items take up room
    CHECK(ring.unpublished() == 4);
    CHECK(!ring.try_pop(out));
    ring.last_staged() = 7;
    ring.publish();
    CHECK(ring.unpublished() == 0);
    for (const int expected : {0, 1, 2, 7}) CHECK(ring.try_pop(out) && out == expected);
    CHECK(!ring.try_pop(out));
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
        // Groups of 1 to 16. When the ring is full, the consumer must see what is staged.
        for (std::uint64_t i = 0; i < kItems; ++i) {
            while (!ring.try_stage({i, ~i})) {
                ring.publish();
                std::this_thread::yield();
            }
            if (ring.unpublished() > i / 1000 % 16) ring.publish();
        }
        ring.publish();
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
    RUN(staged_items_are_hidden_until_published);
    RUN(two_threads_pass_every_item_in_order);
}
