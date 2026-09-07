#pragma once
#include "types.hpp"
#include <vector>
#include <stdexcept>

// Contiguous Memory Arena to prevent malloc/free overhead and eliminate cache misses
class OrderMemoryPool {
public:
    explicit OrderMemoryPool(size_t capacity) : capacity_(capacity) {
        arena_.resize(capacity);
        free_indices_.reserve(capacity);
        // Initialize free list backwards so we hand out index 0 first
        for (int32_t i = static_cast<int32_t>(capacity) - 1; i >= 0; --i) {
            free_indices_.push_back(i);
        }
    }

    int32_t allocate() {
        if (free_indices_.empty()) {
            throw std::runtime_error("Memory Pool Exhausted");
        }
        int32_t idx = free_indices_.back();
        free_indices_.pop_back();
        return idx;
    }

    void deallocate(int32_t idx) {
        free_indices_.push_back(idx);
    }

    Order& get(int32_t idx) {
        return arena_[idx];
    }

private:
    size_t capacity_;
    std::vector<Order> arena_;
    std::vector<int32_t> free_indices_;
};