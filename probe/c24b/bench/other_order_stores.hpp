#pragma once
// Alternatives to OrderArena for measuring what it contributes. Each gives the same book the
// usual design: one node per order in a doubly linked list per price.
#include "lob/arena.hpp"
#include "lob/types.hpp"

#include <cstdint>
#include <cstdlib>

namespace lob {

// Every order is a separate malloc() and free(), and is linked by pointers. This is the
// "no arena" case.
class HeapOrders {
    struct Node {
        OrderId order_id;
        Node* prev;
        Node* next;
        Quantity qty;
        Price price;
        Side side;
    };

public:
    using Ref = Node*;
    static constexpr Ref kNone = nullptr;

    struct Queue {
        Node* head = nullptr;
        Node* tail = nullptr;
    };

    explicit HeapOrders(std::uint32_t) {}

    [[nodiscard]] OrderId id(Ref n) const noexcept { return n->order_id; }
    [[nodiscard]] Quantity& quantity(Ref n) noexcept { return n->qty; }
    [[nodiscard]] Price price(Ref n) const noexcept { return n->price; }
    [[nodiscard]] Side side(Ref n) const noexcept { return n->side; }
    [[nodiscard]] Ref front(const Queue& q) const noexcept { return q.head; }

    Ref push_back(Queue& q, OrderId id, Quantity qty, Price price, Side side) noexcept {
        Node* n = static_cast<Node*>(std::malloc(sizeof(Node)));
        *n = Node{id, q.tail, nullptr, qty, price, side};
        if (q.tail) q.tail->next = n;
        else q.head = n;
        q.tail = n;
        return n;
    }

    void remove(Queue& q, Ref n) noexcept {
        if (n->prev) n->prev->next = n->next;
        else q.head = n->next;
        if (n->next) n->next->prev = n->prev;
        else q.tail = n->prev;
        std::free(n);
    }

    [[nodiscard]] static bool empty(const Queue& q) noexcept { return q.head == nullptr; }
};

// The same list, with nodes from a plain arena: one order per slot, 32 bytes, linked by index.
class PlainArenaOrders {
    struct alignas(32) Node {
        OrderId order_id;
        Quantity qty;
        Price price;
        std::uint32_t prev;
        std::uint32_t next;
        Side side;
    };
    static_assert(sizeof(Node) == 32);

public:
    using Ref = std::uint32_t;
    static constexpr Ref kNone = kNull;

    struct Queue {
        std::uint32_t head = kNull;
        std::uint32_t tail = kNull;
    };

    explicit PlainArenaOrders(std::uint32_t max_orders) : nodes_(max_orders) {}

    [[nodiscard]] OrderId id(Ref r) const noexcept { return nodes_[r].order_id; }
    [[nodiscard]] Quantity& quantity(Ref r) noexcept { return nodes_[r].qty; }
    [[nodiscard]] Price price(Ref r) const noexcept { return nodes_[r].price; }
    [[nodiscard]] Side side(Ref r) const noexcept { return nodes_[r].side; }
    [[nodiscard]] Ref front(const Queue& q) const noexcept { return q.head; }

    Ref push_back(Queue& q, OrderId id, Quantity qty, Price price, Side side) noexcept {
        const Ref n = nodes_.allocate();
        nodes_[n] = Node{id, qty, price, q.tail, kNull, side};
        if (q.tail != kNull) nodes_[q.tail].next = n;
        else q.head = n;
        q.tail = n;
        return n;
    }

    void remove(Queue& q, Ref r) noexcept {
        const Node n = nodes_[r];
        if (n.prev != kNull) nodes_[n.prev].next = n.next;
        else q.head = n.next;
        if (n.next != kNull) nodes_[n.next].prev = n.prev;
        else q.tail = n.prev;
        nodes_.release(r);
    }

    [[nodiscard]] static bool empty(const Queue& q) noexcept { return q.head == kNull; }

private:
    Arena<Node> nodes_;
};

}  // namespace lob
