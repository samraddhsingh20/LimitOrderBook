#pragma once
#include "lob/types.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lob {

// OrderId -> arena index. Open addressing with linear probing, sized once.
//
// std::unordered_map allocates a node per insert and chases a pointer per lookup. Here a
// lookup reads one array, and colliding entries are neighbours in memory.
//
// Two choices keep it small in cache:
//   - An entry is 8 bytes: 32 bits of hash and the index. The full id is not repeated here,
//     because the order itself holds it. `id_of(index)` reads it to confirm a match.
//   - Clients usually number orders 1, 2, 3... So each run of 8 consecutive ids shares one
//     64-byte group. The groups are scattered by a hash, so ids with a regular stride do
//     not pile up in one place.
//
// Erase shifts later entries back instead of leaving tombstones, so probe lengths do not
// grow as orders come and go all day.
class IdMap {
public:
    // At least twice as many slots as entries, so the load factor never exceeds 0.5.
    explicit IdMap(std::uint32_t max_entries)
        : mask_(std::bit_ceil(static_cast<std::size_t>(max_entries) * 2 + 2) - 1),
          entries_(std::make_unique<Entry[]>(mask_ + 1)) {}

    template <typename IdOf>
    [[nodiscard]] std::uint32_t find(OrderId id, IdOf&& id_of) const noexcept {
        const std::uint32_t hash = hash_of(id);
        for (std::size_t i = hash & mask_;; i = (i + 1) & mask_) {
            const Entry& e = entries_[i];
            if (e.index == kNull) return kNull;
            if (e.hash == hash && id_of(e.index) == id) return e.index;
        }
    }

    // Precondition: id is absent, and fewer than max_entries are stored.
    void insert(OrderId id, std::uint32_t index) noexcept {
        const std::uint32_t hash = hash_of(id);
        std::size_t i = hash & mask_;
        while (entries_[i].index != kNull) i = (i + 1) & mask_;
        entries_[i] = {hash, index};
    }

    // Precondition: id is stored with this index. Indexes are unique, so they identify it.
    void erase(OrderId id, std::uint32_t index) noexcept {
        std::size_t hole = hash_of(id) & mask_;
        while (entries_[hole].index != index) hole = (hole + 1) & mask_;

        for (std::size_t i = (hole + 1) & mask_; entries_[i].index != kNull; i = (i + 1) & mask_) {
            // Entry i may fill the hole only if its home is not after the hole. Otherwise
            // a later find() would start past it. Distances are cyclic.
            const std::size_t distance_from_home = (i - entries_[i].hash) & mask_;
            const std::size_t distance_from_hole = (i - hole) & mask_;
            if (distance_from_home >= distance_from_hole) {
                entries_[hole] = entries_[i];
                hole = i;
            }
        }
        entries_[hole].index = kNull;
    }

private:
    struct Entry {
        std::uint32_t hash = 0;
        std::uint32_t index = kNull;
    };

    // An id's home slot is hash & mask_. The low 3 bits of the id pick the place in a group.
    [[nodiscard]] static std::uint32_t hash_of(OrderId id) noexcept {
        const std::uint64_t group = (id >> 3) * 0x9E3779B97F4A7C15ull;  // 2^64 / golden ratio
        return (static_cast<std::uint32_t>(group >> 32) << 3) | static_cast<std::uint32_t>(id & 7);
    }

    std::size_t mask_;
    std::unique_ptr<Entry[]> entries_;
};

}  // namespace lob
