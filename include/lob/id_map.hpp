#pragma once
#include "lob/types.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lob {

// OrderId -> where the order is. A hash table in one array, sized once.
//
// The table is an array of cache lines, and each line is a bucket. An id belongs in the line
// that its hash picks. If that line is full, it goes in the next one with room. So one rule
// always holds: an entry is outside its own line only if every line in between is full.
// It follows that a line with an empty slot ends every search, and that erasing from such a
// line needs no repair. Nearly every operation touches one cache line.
//
// An entry holds 32 bits of hash, not the whole id, because the order itself holds that.
// `id_of(ref)` reads it to confirm a match.
//
// Clients usually number orders 1, 2, 3... So consecutive ids share a line, and the lines are
// scattered by a hash, so that ids with a regular stride do not pile up in one place.
//
// Ref is what is stored, and kNone is the value that means "empty".
template <typename Ref, Ref kNone>
class IdMap {
public:
    // At least a third more slots than entries, so the table is never over 75% full.
    explicit IdMap(std::uint32_t max_entries)
        : mask_(std::bit_ceil((static_cast<std::size_t>(max_entries) * 4 / 3 + 2) / kPerLine + 1) - 1),
          lines_(std::make_unique<Line[]>(mask_ + 1)) {}

    template <typename IdOf>
    [[nodiscard]] Ref find(OrderId id, IdOf&& id_of) const noexcept {
        const std::uint32_t hash = hash_of(id);
        for (std::size_t i = home(hash);; i = (i + 1) & mask_) {
            const Line& line = lines_[i];
            for (Slots m = slots_with(line.hash, hash); m != 0; m &= m - 1) {
                const Ref ref = line.ref[std::countr_zero(m)];
                if (ref != kNone && id_of(ref) == id) return ref;
            }
            if (slots_with(line.ref, kNone) != 0) return kNone;
        }
    }

    // Precondition: id is absent, and fewer than max_entries are stored.
    void insert(OrderId id, Ref ref) noexcept {
        const std::uint32_t hash = hash_of(id);
        for (std::size_t i = home(hash);; i = (i + 1) & mask_) {
            const Slots empty = slots_with(lines_[i].ref, kNone);
            if (empty == 0) continue;
            const int slot = std::countr_zero(empty);
            lines_[i].hash[slot] = hash;
            lines_[i].ref[slot] = ref;
            return;
        }
    }

    // Precondition: id is stored with this ref. Refs are unique, so they identify it.
    void erase(OrderId id, Ref ref) noexcept {
        std::size_t i = home(hash_of(id));
        Slots found = slots_with(lines_[i].ref, ref);
        while (found == 0) {
            i = (i + 1) & mask_;
            found = slots_with(lines_[i].ref, ref);
        }
        const bool was_full = slots_with(lines_[i].ref, kNone) == 0;
        const int slot = std::countr_zero(found);
        lines_[i].ref[slot] = kNone;
        if (was_full) refill(i, slot);
    }

private:
    static constexpr std::size_t kPerLine = std::bit_floor(64 / (sizeof(std::uint32_t) + sizeof(Ref)));
    struct alignas(64) Line {
        std::uint32_t hash[kPerLine];
        Ref ref[kPerLine];
        constexpr Line() noexcept : hash{} {
            for (Ref& r : ref) r = kNone;
        }
    };
    static_assert(sizeof(Line) == 64);

    // Bit k is set if values[k] == wanted. Without branches, so it compiles to a few vector
    // instructions.
    using Slots = std::uint32_t;
    template <typename T>
    [[nodiscard]] static Slots slots_with(const T (&values)[kPerLine], T wanted) noexcept {
        Slots result = 0;
        for (std::size_t k = 0; k < kPerLine; ++k)
            result |= static_cast<Slots>(values[k] == wanted) << k;
        return result;
    }

    // Line `i` was full and now has a hole, so entries that it turned away may sit further on.
    // Brings one back, which leaves a hole where that one was, and so on.
    void refill(std::size_t i, int hole) noexcept {
        for (std::size_t j = (i + 1) & mask_;; j = (j + 1) & mask_) {
            const Slots empty = slots_with(lines_[j].ref, kNone);
            for (std::size_t k = 0; k < kPerLine; ++k) {
                if ((empty >> k & 1) != 0) continue;
                // It may move to line i only if its home is not after i. Distances are cyclic.
                if (((j - home(lines_[j].hash[k])) & mask_) < ((j - i) & mask_)) continue;
                lines_[i].hash[hole] = lines_[j].hash[k];
                lines_[i].ref[hole] = lines_[j].ref[k];
                lines_[j].ref[k] = kNone;
                hole = static_cast<int>(k);
                i = j;
                break;
            }
            if (empty != 0) return;
        }
    }

    // The low bits tell apart the ids that share a line. The rest picks the line.
    static constexpr unsigned kLowBits = std::countr_zero(kPerLine);
    [[nodiscard]] static std::uint32_t hash_of(OrderId id) noexcept {
        const std::uint64_t line = (id >> kLowBits) * 0x9E3779B97F4A7C15ull;  // 2^64 / golden ratio
        return (static_cast<std::uint32_t>(line >> 32) << kLowBits) |
               static_cast<std::uint32_t>(id & (kPerLine - 1));
    }
    [[nodiscard]] std::size_t home(std::uint32_t hash) const noexcept {
        return (hash >> kLowBits) & mask_;
    }

    std::size_t mask_;
    std::unique_ptr<Line[]> lines_;
};

}  // namespace lob
