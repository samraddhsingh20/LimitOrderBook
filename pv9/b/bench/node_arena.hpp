#pragma once
#include <array>
#include <cstddef>
#include <memory>
#include <memory_resource>

namespace lob {

// An arena for the standard containers: small blocks are carved from one big buffer and
// recycled through a LIFO free list per size. Large blocks, which here means only the hash
// table's bucket array, go to the normal heap, exactly as in the malloc variant.
class NodeArena final : public std::pmr::memory_resource {
public:
    explicit NodeArena(std::size_t bytes)
        : buffer_(std::make_unique<std::byte[]>(bytes)), next_(buffer_.get()), end_(next_ + bytes) {}

private:
    struct Free {
        Free* next;
    };
    static constexpr std::size_t kUnit = 8, kLargest = 256;

    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (bytes > kLargest || alignment > kUnit) return heap()->allocate(bytes, alignment);
        Free*& head = free_[units(bytes)];
        if (head != nullptr) {
            void* p = head;
            head = head->next;
            return p;
        }
        const std::size_t size = units(bytes) * kUnit;
        if (static_cast<std::size_t>(end_ - next_) < size) throw std::bad_alloc();
        void* p = next_;
        next_ += size;
        return p;
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override {
        if (bytes > kLargest || alignment > kUnit) return heap()->deallocate(p, bytes, alignment);
        Free*& head = free_[units(bytes)];
        head = new (p) Free{head};
    }
    [[nodiscard]] bool do_is_equal(const memory_resource& other) const noexcept override {
        return this == &other;
    }

    static std::size_t units(std::size_t bytes) { return (bytes + kUnit - 1) / kUnit; }
    static memory_resource* heap() { return std::pmr::new_delete_resource(); }

    std::unique_ptr<std::byte[]> buffer_;
    std::byte* next_;
    std::byte* end_;
    std::array<Free*, kLargest / kUnit + 1> free_{};
};

}  // namespace lob
