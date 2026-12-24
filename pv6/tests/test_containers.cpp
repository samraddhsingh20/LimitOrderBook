#include "check.hpp"
#include "lob/arena.hpp"
#include "lob/id_map.hpp"
#include "lob/price_bitmap.hpp"

#include <random>
#include <set>
#include <unordered_map>
#include <vector>

using namespace lob;

namespace {

struct Slot {
    std::uint32_t next;
    int payload;
};

void arena_hands_out_slots_in_order_then_reuses_the_last_freed() {
    Arena<Slot> arena(3);
    CHECK(arena.allocate() == 0);
    CHECK(arena.allocate() == 1);
    arena.release(0);
    arena.release(1);
    CHECK(arena.allocate() == 1);
    CHECK(arena.allocate() == 0);
    CHECK(arena.allocate() == 2);
    CHECK(arena.full());
    CHECK(arena.allocate() == kNull);
    CHECK(arena.in_use() == 3);
}

// Small tables and few distinct ids, so probe runs collide and wrap around the end.
void id_map_matches_unordered_map() {
    for (std::uint32_t seed = 0; seed < 200; ++seed) {
        Rng rng(seed);
        const std::uint32_t capacity = 1 + rng() % 60;
        const std::uint32_t distinct = capacity * 2;
        const unsigned stride = rng() % 2 == 0 ? 0 : 12;  // consecutive ids, or 4096 apart
        IdMap<std::uint32_t, kNull> map(capacity);
        std::vector<OrderId> id_at(5'000);  // plays the part of the arena
        std::unordered_map<OrderId, std::uint32_t> expected;
        const auto id_of = [&](std::uint32_t index) { return id_at[index]; };
        for (std::uint32_t step = 0; step < 5'000; ++step) {
            const OrderId id = (OrderId{rng() % 3} << 48) | (OrderId{rng() % distinct} << stride);
            if (const auto it = expected.find(id); it != expected.end()) {
                map.erase(id, it->second);
                expected.erase(it);
            } else if (expected.size() < capacity) {
                id_at[step] = id;
                map.insert(id, step);
                expected[id] = step;
            }
            if (step % 50 == 0) {
                for (std::uint32_t high = 0; high < 3; ++high)
                    for (std::uint32_t low = 0; low < distinct; ++low) {
                        const OrderId probe = (OrderId{high} << 48) | (OrderId{low} << stride);
                        const auto it = expected.find(probe);
                        CHECK(map.find(probe, id_of) == (it == expected.end() ? kNull : it->second));
                    }
            }
        }
    }
}

void bitmap_matches_set() {
    Rng rng(1);
    for (const std::uint32_t range : {70u, 5'000u, PriceBitmap::kTicks}) {
        PriceBitmap bitmap;
        std::set<std::uint32_t> expected;
        for (int step = 0; step < 100'000; ++step) {
            const std::uint32_t tick = PriceBitmap::kTicks - 1 - rng() % range;
            if (expected.erase(tick)) {
                bitmap.clear(tick);
            } else if (expected.size() < 40) {
                bitmap.set(tick);
                expected.insert(tick);
            } else {
                bitmap.clear(*expected.begin());
                expected.erase(expected.begin());
            }
            CHECK(bitmap.lowest() == (expected.empty() ? kNull : *expected.begin()));
            CHECK(bitmap.highest() == (expected.empty() ? kNull : *expected.rbegin()));
        }
    }
}

}  // namespace

int main() {
    RUN(arena_hands_out_slots_in_order_then_reuses_the_last_freed);
    RUN(id_map_matches_unordered_map);
    RUN(bitmap_matches_set);
}
