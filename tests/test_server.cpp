#include "check.hpp"
#include "lob/client.hpp"
#include "lob/server.hpp"
#include "workload.hpp"

#include <array>
#include <chrono>
#include <thread>
#include <vector>

using namespace lob;
using enum Client::Transport;

namespace {

ServerConfig test_config() {
    ServerConfig config;
    config.max_orders = 100'000;
    config.yield_when_idle = true;
    return config;
}

wire::Request limit(std::uint64_t id, Side side, Price price, Quantity qty) {
    return {CommandType::Limit, side, 0, id, price, qty};
}
wire::Request cancel(std::uint64_t id) { return {CommandType::Cancel, Side::Buy, 0, id, 0, 0}; }

wire::Response next(Client& client) {
    wire::Response r{};
    CHECK(client.receive(r));
    return r;
}

void wire_layout_is_fixed() {
    std::array<std::uint8_t, wire::kMessageSize> b;
    wire::encode(wire::Request{CommandType::Cancel, Side::Sell, 0x01020304, 0x0A0B0C0D0E0F, 7, 9},
                 b.data());
    const std::array<std::uint8_t, 24> expected{1,    2,    1, 0, 4, 3, 2, 1, 0x0F, 0x0E, 0x0D, 0x0C,
                                                0x0B, 0x0A, 0, 0, 7, 0, 0, 0, 9,    0,    0,    0};
    CHECK(b == expected);
    wire::Request r{};
    CHECK(wire::decode(b.data(), r));
    CHECK(r.seq == 0x01020304 && r.client_id == 0x0A0B0C0D0E0F && r.price == 7 && r.qty == 9);
    b[2] = 2;  // no such side
    CHECK(!wire::decode(b.data(), r));
}

void a_tcp_order_trades_with_a_udp_order_and_both_are_told() {
    Server server(test_config());
    server.start();
    Client tcp(Tcp, server.port());
    Client udp(Udp, server.port());
    tcp.send(limit(1, Side::Sell, 100, 10));
    CHECK(next(tcp).type == EventType::Accepted);
    udp.send(limit(1, Side::Buy, 105, 4));  // same client id: no clash between sessions
    CHECK(next(udp).type == EventType::Accepted);
    const auto taker = next(udp);
    CHECK(taker.type == EventType::Fill && taker.price == 100 && taker.qty == 4 && taker.remaining == 0);
    const auto maker = next(tcp);
    CHECK(maker.type == EventType::Fill && maker.client_id == 1 && maker.remaining == 6);
}

void clients_cannot_cancel_each_others_orders() {
    Server server(test_config());
    server.start();
    Client a(Tcp, server.port());
    Client b(Tcp, server.port());
    a.send(limit(7, Side::Buy, 100, 10));
    CHECK(next(a).type == EventType::Accepted);
    b.send(cancel(7));
    CHECK(next(b).reason == RejectReason::UnknownOrder);
    a.send(cancel(7));
    CHECK(next(a).type == EventType::Cancelled);
}

// Two clients only buy and two only sell, at one price. So every order trades in full with another
// client's order, often one from the same turn.
void clients_that_burst_together_each_get_all_their_own_reports() {
    ServerConfig config = test_config();
    config.latency_samples = 1 << 20;
    Server server(config);
    server.start();
    constexpr std::uint64_t kRounds = 100, kOrders = 40;
    std::array<Client, 4> clients{Client(Tcp, server.port()), Client(Tcp, server.port()),
                                  Client(Tcp, server.port()), Client(Udp, server.port())};
    std::array<std::uint64_t, 4> accepted{};
    std::array<std::vector<bool>, 4> filled;
    for (auto& f : filled) f.resize(kRounds * kOrders + 1);

    for (std::uint64_t round = 0; round < kRounds; ++round) {
        for (std::size_t c = 0; c < clients.size(); ++c) {
            std::vector<wire::Request> orders;
            for (std::uint64_t i = 1; i <= kOrders; ++i)
                orders.push_back(limit(round * kOrders + i, c % 2 ? Side::Buy : Side::Sell, 100, 1));
            clients[c].send(orders);
        }
        for (std::size_t c = 0; c < clients.size(); ++c)
            for (std::uint64_t i = 0; i < 2 * kOrders; ++i) {
                const auto r = next(clients[c]);
                if (r.type == EventType::Accepted) {
                    CHECK(r.client_id == ++accepted[c]);
                } else {
                    CHECK(r.type == EventType::Fill && r.remaining == 0);
                    CHECK(r.client_id <= accepted[c] && !filled[c][r.client_id]);
                    filled[c][r.client_id] = true;
                }
            }
    }
    server.stop();
    // Each trade has two orders. The one that was resting hears of a fill that another client's
    // order caused. Everything else answers a client's own order.
    constexpr std::size_t kTrades = 2 * kRounds * kOrders;
    CHECK(server.stats().others_fill_ns.size() == kTrades);
    CHECK(server.stats().latency_ns.size() == 3 * kTrades);
    for (const std::uint32_t ns : server.stats().others_fill_ns) CHECK(ns < 1'000'000'000);
    for (const std::uint32_t ns : server.stats().latency_ns) CHECK(ns < 1'000'000'000);
}

void tcp_messages_may_arrive_split_or_joined() {
    Server server(test_config());
    server.start();
    Client client(Tcp, server.port());
    std::array<std::uint8_t, 3 * wire::kMessageSize> bytes;
    for (std::uint64_t i = 0; i < 3; ++i)
        wire::encode(limit(i + 1, Side::Buy, 100, 1), bytes.data() + i * wire::kMessageSize);
    // 5 bytes, then the rest of message 1 with all of 2 and half of 3, then the rest.
    std::size_t from = 0;
    for (const std::size_t to : {5u, 60u, 72u}) {
        client.send_bytes(bytes.data() + from, to - from);
        from = to;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    for (std::uint64_t i = 0; i < 3; ++i) {
        const auto r = next(client);
        CHECK(r.type == EventType::Accepted && r.client_id == i + 1);
    }
}

void repeated_and_malformed_udp_messages_do_no_harm() {
    Server server(test_config());
    server.start();
    Client client(Udp, server.port());
    std::array<std::uint8_t, wire::kMessageSize> bytes;
    wire::Request request = limit(1, Side::Buy, 100, 1);
    request.seq = 3;  // 1 and 2 never arrive
    wire::encode(request, bytes.data());
    client.send_bytes(bytes.data(), bytes.size());
    client.send_bytes(bytes.data(), bytes.size());      // repeated by the network
    client.send_bytes(bytes.data(), bytes.size() - 1);  // wrong size
    wire::encode(cancel(1), bytes.data());
    wire::put(bytes.data() + 4, std::uint32_t{4});
    client.send_bytes(bytes.data(), bytes.size());
    CHECK(next(client).type == EventType::Accepted);
    CHECK(next(client).type == EventType::Cancelled);  // and no DuplicateId between them
    bytes[0] = 9;  // unknown version
    wire::put(bytes.data() + 4, std::uint32_t{5});
    client.send_bytes(bytes.data(), bytes.size());
    CHECK(next(client).reason == RejectReason::Malformed);
    server.stop();
    CHECK(server.stats().udp_stale == 1);
    CHECK(server.stats().udp_gaps == 2);
    CHECK(server.stats().malformed == 2);
}

// The replies over TCP must equal what a book driven directly produces. The server's
// buffers hold far fewer commands than this, so it also exercises backpressure.
void a_burst_over_tcp_gives_the_same_events_as_a_direct_book() {
    const Workload w = make_workload(2'000, 150'000, 3);
    std::vector<Command> commands = w.fill;
    commands.insert(commands.end(), w.burst.begin(), w.burst.end());

    std::vector<Event> expected;
    OrderBook book(test_config().max_orders);
    for (const Command& c : commands) book.process(c, [&](const Event& e) { expected.push_back(e); });

    Server server(test_config());
    server.start();
    Client client(Tcp, server.port());
    std::thread sender([&] {
        for (const Command& c : commands) client.send({c.type, c.side, 0, c.id, c.price, c.qty});
    });
    for (const Event& e : expected) {
        const auto r = next(client);
        CHECK(r.type == e.type && r.reason == e.reason && r.client_id == e.id);
        CHECK(r.price == e.price && r.qty == e.qty && r.remaining == e.remaining);
    }
    sender.join();
    server.stop();
    CHECK(server.stats().commands == commands.size());
}

// The slow client sends nothing after its first order. If it kept sending, its own kernel
// could stall it: a full receive buffer drops the acknowledgements for what it sends.
void a_client_that_never_reads_is_disconnected_and_others_carry_on() {
    Server server(test_config());
    server.start();
    Client slow(Tcp, server.port());
    slow.send(limit(1, Side::Sell, 100, 4'000'000'000));
    CHECK(next(slow).type == EventType::Accepted);

    // Each trade sends the slow client one 24-byte report. 700,000 of them are 16 MB: more
    // than the kernel's buffers and the server's own limit hold together.
    Client busy(Tcp, server.port());
    std::uint64_t id = 0;
    for (int batch = 0; batch < 700; ++batch) {
        for (int i = 0; i < 1'000; ++i) busy.send(limit(++id, Side::Buy, 100, 1));
        for (int i = 0; i < 1'000; ++i) {
            CHECK(next(busy).type == EventType::Accepted);
            CHECK(next(busy).type == EventType::Fill);
        }
    }
    server.stop();
    CHECK(server.stats().slow_disconnects == 1);
}

}  // namespace

int main() {
    RUN(wire_layout_is_fixed);
    RUN(a_tcp_order_trades_with_a_udp_order_and_both_are_told);
    RUN(clients_cannot_cancel_each_others_orders);
    RUN(clients_that_burst_together_each_get_all_their_own_reports);
    RUN(tcp_messages_may_arrive_split_or_joined);
    RUN(repeated_and_malformed_udp_messages_do_no_harm);
    RUN(a_burst_over_tcp_gives_the_same_events_as_a_direct_book);
    RUN(a_client_that_never_reads_is_disconnected_and_others_carry_on);
}
