#include "check.hpp"
#include "lob/order_book.hpp"
#include "stl_book.hpp"
#include "workload.hpp"

#include <cstdlib>
#include <memory_resource>
#include <new>
#include <random>
#include <vector>

using namespace lob;

// Count every heap allocation in this program, to prove that the engine makes none.
// Sanitizers bring their own operator new, so those builds leave this check out.
#if !defined(LOB_SANITIZED)
static std::size_t g_allocations = 0;
void* operator new(std::size_t size) {
    ++g_allocations;
    if (void* p = std::malloc(size)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace {

Command limit(OrderId id, Side side, Price price, Quantity qty) {
    return {id, 0, price, qty, CommandType::Limit, side};
}
Command market(OrderId id, Side side, Quantity qty) {
    return {id, 0, 0, qty, CommandType::Market, side};
}
Command cancel(OrderId id) { return {id, 0, 0, 0, CommandType::Cancel, Side::Buy}; }

template <typename Book>
std::vector<Event> run(Book& book, const Command& c) {
    std::vector<Event> events;
    book.process(c, [&](const Event& e) { events.push_back(e); });
    return events;
}

bool same(const Event& a, const Event& b) {
    return a.id == b.id && a.price == b.price && a.qty == b.qty && a.remaining == b.remaining &&
           a.type == b.type && a.reason == b.reason;
}

bool is_reject(const std::vector<Event>& events, RejectReason reason) {
    return events.size() == 1 && events[0].type == EventType::Rejected &&
           events[0].reason == reason;
}

void better_price_trades_first() {
    OrderBook book(8);
    run(book, limit(1, Side::Sell, 101, 10));
    run(book, limit(2, Side::Sell, 100, 10));
    const auto e = run(book, limit(3, Side::Buy, 101, 15));
    CHECK(e.size() == 5);
    CHECK(e[1].id == 2 && e[1].price == 100 && e[1].qty == 10 && e[1].remaining == 0);
    CHECK(e[2].id == 3 && e[2].remaining == 5);
    CHECK(e[3].id == 1 && e[3].price == 101 && e[3].qty == 5 && e[3].remaining == 5);
    CHECK(e[4].id == 3 && e[4].remaining == 0);
    CHECK(book.best_ask() == 101 && book.best_bid() == kNull);
}

void earlier_order_trades_first_at_the_same_price() {
    OrderBook book(8);
    for (OrderId id = 1; id <= 3; ++id) run(book, limit(id, Side::Buy, 100, 10));
    run(book, cancel(2));  // from the middle of the queue
    const auto e = run(book, limit(4, Side::Sell, 100, 12));
    CHECK(e[1].id == 1 && e[1].qty == 10);
    CHECK(e[3].id == 3 && e[3].qty == 2);
    CHECK(book.quantity_at(Side::Buy, 100) == 8);
}

void partial_fill_keeps_its_place_in_the_queue() {
    OrderBook book(8);
    run(book, limit(1, Side::Buy, 100, 10));
    run(book, limit(2, Side::Buy, 100, 10));
    run(book, limit(3, Side::Sell, 100, 4));
    const auto e = run(book, limit(4, Side::Sell, 100, 6));
    CHECK(e.size() == 3 && e[1].id == 1 && e[1].remaining == 0);
}

// Six orders span two four-order blocks. Emptying the first block must not disturb the rest,
// and a new order must go to the back, not into the freed slots.
void priority_survives_cancels_across_blocks() {
    OrderBook book(8);
    for (OrderId id = 1; id <= 6; ++id) run(book, limit(id, Side::Buy, 100, 10));
    for (const OrderId id : {2u, 4u, 1u, 3u}) run(book, cancel(id));
    run(book, limit(7, Side::Buy, 100, 10));
    const auto e = run(book, limit(8, Side::Sell, 100, 30));
    CHECK(e.size() == 7 && e[1].id == 5 && e[3].id == 6 && e[5].id == 7);
    CHECK(book.open_orders() == 0 && book.best_bid() == kNull);
}

void remainder_rests_at_its_own_limit() {
    OrderBook book(8);
    run(book, limit(1, Side::Sell, 100, 5));
    run(book, limit(2, Side::Buy, 105, 8));
    CHECK(book.best_bid() == 105 && book.quantity_at(Side::Buy, 105) == 3);
    CHECK(book.best_ask() == kNull);
}

void market_order_never_rests() {
    OrderBook book(8);
    run(book, limit(1, Side::Buy, 1, 5));
    const auto e = run(book, market(2, Side::Sell, 8));
    CHECK(e.back().type == EventType::Cancelled && e.back().qty == 3);
    CHECK(book.open_orders() == 0 && book.best_ask() == kNull);
}

void bad_commands_are_rejected_and_change_nothing() {
    OrderBook book(1);
    run(book, limit(1, Side::Buy, 100, 5));
    CHECK(is_reject(run(book, limit(1, Side::Buy, 101, 5)), RejectReason::DuplicateId));
    CHECK(is_reject(run(book, market(1, Side::Sell, 5)), RejectReason::DuplicateId));
    CHECK(is_reject(run(book, limit(2, Side::Buy, 100, 5)), RejectReason::BookFull));
    CHECK(is_reject(run(book, limit(3, Side::Buy, 100, 0)), RejectReason::BadQuantity));
    CHECK(is_reject(run(book, limit(3, Side::Buy, 0, 5)), RejectReason::BadPrice));
    CHECK(is_reject(run(book, limit(3, Side::Buy, 65'536, 5)), RejectReason::BadPrice));
    CHECK(is_reject(run(book, cancel(9)), RejectReason::UnknownOrder));
    CHECK(book.open_orders() == 1 && book.quantity_at(Side::Buy, 100) == 5);
    run(book, cancel(1));
    CHECK(is_reject(run(book, cancel(1)), RejectReason::UnknownOrder));
    CHECK(book.open_orders() == 0 && book.best_bid() == kNull);
}

// A second implementation, sharing no code with the first, must emit identical events.
void random_commands_match_the_reference_book() {
    for (std::uint32_t seed = 0; seed < 60; ++seed) {
        Rng rng(seed);
        const std::uint32_t capacity = seed % 3 == 0 ? 20 : 5'000;  // small: BookFull is common
        const std::uint32_t range = seed % 2 == 0 ? 8 : 65'540;     // narrow: long queues
        const Price base = range == 8 ? 65'530 : 0;                 // both include bad prices
        OrderBook book(capacity);
        StlBook reference(std::pmr::new_delete_resource(), capacity);
        std::vector<Event> a, b;
        for (int step = 0; step < 20'000; ++step) {
            Command c{};
            const std::uint32_t kind = rng() % 20;
            c.type = kind < 6 ? CommandType::Cancel : kind < 7 ? CommandType::Market : CommandType::Limit;
            c.id = rng() % (capacity * 2);  // reused, so duplicates and unknown ids are common
            c.side = static_cast<Side>(rng() & 1);
            c.price = base + rng() % range;
            c.qty = rng() % 50;
            a.clear();
            b.clear();
            book.process(c, [&](const Event& e) { a.push_back(e); });
            reference.process(c, [&](const Event& e) { b.push_back(e); });
            CHECK(a.size() == b.size());
            for (std::size_t i = 0; i < a.size(); ++i) CHECK(same(a[i], b[i]));
            // The book is never left crossed.
            CHECK(book.best_bid() == kNull || book.best_ask() == kNull ||
                  book.best_bid() < book.best_ask());
        }
    }
}

#if !defined(LOB_SANITIZED)
void processing_never_allocates() {
    const Workload w = make_workload(10'000, 200'000, 7);
    OrderBook book(50'000);
    std::uint64_t events = 0;
    const std::size_t before = g_allocations;
    for (const Command& c : w.fill) book.process(c, [&](const Event&) { ++events; });
    for (const Command& c : w.burst) book.process(c, [&](const Event&) { ++events; });
    CHECK(g_allocations == before);
    CHECK(events > w.burst.size());
}
#endif

}  // namespace

int main() {
    RUN(better_price_trades_first);
    RUN(earlier_order_trades_first_at_the_same_price);
    RUN(partial_fill_keeps_its_place_in_the_queue);
    RUN(priority_survives_cancels_across_blocks);
    RUN(remainder_rests_at_its_own_limit);
    RUN(market_order_never_rests);
    RUN(bad_commands_are_rejected_and_change_nothing);
    RUN(random_commands_match_the_reference_book);
#if !defined(LOB_SANITIZED)
    RUN(processing_never_allocates);
#endif
}
