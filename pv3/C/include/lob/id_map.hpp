#pragma once
#include "lob/types.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lob {

// OrderId -> where the order is. Open addressing with linear probing, sized once.
//
// std::unordered_map allocates a node per insert and chases a pointer per lookup. Here a
// lookup reads one array, and colliding entries are neighbours in memory.
//
// Two choices keep it small in cache:
//   - An entry is 8 bytes: 32 bits of hash, and where the order is. The full id is not repeated
//     here, because the order itself holds it. `id_of(ref)` reads it to confirm a match.
//   - Clients usually number orders 1, 2, 3... So 8 consecutive ids share one 64-byte
//     cache line. The lines are scattered by a hash, so ids with a regular stride do
//     not pile up in one place.
//
// Erase shifts later entries back instead of leaving tombstones, so probe lengths do not
// grow as orders come and go all day.
//
// Ref is what is stored, and kNone is the value that means "empty". Entries are 8 bytes with
// a 32-bit Ref, as in the server.
template <typename Ref, Ref kNone>
class IdMap {
public:
    // At least a third more slots than entries, so the table is never over 75% full.
    explicit IdMap(std::uint32_t max_entries)
        : mask_(std::bit_ceil(static_cast<std::size_t>(max_entries) * 4 / 3 + 2) - 1),
          lines_(std::make_unique<Line[]>(mask_ / kPerLine + 1)) {}

    void prefetch(OrderId id) const noexcept { __builtin_prefetch(&at(hash_of(id) & mask_)); }
    template <typename IdOf>
    [[nodiscard]] Ref find(OrderId id, IdOf&& id_of) const noexcept {
        const std::uint32_t hash = hash_of(id);
        for (std::size_t i = hash & mask_;; i = (i + 1) & mask_) {
            const Entry& e = at(i);
            if (e.ref == kNone) return kNone;
            if (e.hash == hash && id_of(e.ref) == id) return e.ref;
        }
    }

    // Precondition: id is absent, and fewer than max_entries are stored.
    void insert(OrderId id, Ref ref) noexcept {
        const std::uint32_t hash = hash_of(id);
        std::size_t i = hash & mask_;
        while (at(i).ref != kNone) i = (i + 1) & mask_;
        at(i) = {hash, ref};
    }

    // Precondition: id is stored with this ref. Refs are unique, so they identify it.
    void erase(OrderId id, Ref ref) noexcept {
        std::size_t hole = hash_of(id) & mask_;
        while (at(hole).ref != ref) hole = (hole + 1) & mask_;

        for (std::size_t i = (hole + 1) & mask_; at(i).ref != kNone; i = (i + 1) & mask_) {
            // Entry i may fill the hole only if its home is not after the hole. Otherwise
            // a later find() would start past it. Distances are cyclic.
            const std::size_t distance_from_home = (i - at(i).hash) & mask_;
            const std::size_t distance_from_hole = (i - hole) & mask_;
            if (distance_from_home >= distance_from_hole) {
                at(hole) = at(i);
                hole = i;
            }
        }
        at(hole).ref = kNone;
    }

private:
    struct Entry {
        std::uint32_t hash = 0;
        Ref ref = kNone;
    };
    static constexpr std::size_t kPerLine = 64 / sizeof(Entry);
    struct alignas(64) Line {
        Entry entries[kPerLine];
    };

    Entry& at(std::size_t slot) noexcept { return lines_[slot / kPerLine].entries[slot % kPerLine]; }
    const Entry& at(std::size_t slot) const noexcept {
        return lines_[slot / kPerLine].entries[slot % kPerLine];
    }

    // An id's home slot is hash & mask_. The low 3 bits of the id pick the place in a line.
    [[nodiscard]] static std::uint32_t hash_of(OrderId id) noexcept {
        const std::uint64_t line = (id >> 3) * 0x9E3779B97F4A7C15ull;  // 2^64 / golden ratio
        return (static_cast<std::uint32_t>(line >> 32) << 3) | static_cast<std::uint32_t>(id & 7);
    }

    std::size_t mask_;
    std::unique_ptr<Line[]> lines_;
};

}  // namespace lob
