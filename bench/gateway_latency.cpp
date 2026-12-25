// The whole server through real loopback sockets. Two numbers per run, and a third with several
// clients:
//
//   execution   inside the server: from recv() returning to just before send() is called.
//               Includes decoding, both queue hops, matching and encoding. For the answers to a
//               client's own orders.
//   others' fills  the same, for telling a client that somebody else's order traded with its
//               own. The server holds these back until it has other reasons to send.
//   round trip  as the client sees it: adds two sends and two receives through the kernel.
//
// Loopback has no network card, so neither is a wire-to-wire figure.
//
// Usage: gateway_latency [part of a load's name]
#include "lob/client.hpp"
#include "lob/platform.hpp"
#include "lob/server.hpp"
#include "percentiles.hpp"
#include "workload.hpp"

#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace lob;

namespace {

constexpr std::uint32_t kDepth = 10'000;

bool answers_a_command(const wire::Response& r) { return r.type != EventType::Fill; }

struct Load {
    const char* name;
    Client::Transport transport;
    std::size_t batch;           // commands due at the same moment
    std::uint64_t interval_ns;   // time between batches. 0: wait for each reply, then send
    bool one_send = false;       // each client's share of the batch in one send() call, not
                                 // one call per command
    std::size_t clients = 1;
};

struct Connection {
    explicit Connection(const Load& load, std::uint16_t port) : client(load.transport, port) {}
    Client client;
    std::deque<std::uint64_t> due;        // when each unanswered command was due, oldest first
    std::vector<wire::Request> requests;  // to go out together
};

// Sends `batch` commands every `interval_ns`, whether or not earlier replies have arrived.
// The round trip counts from when a command was due, not from when it was sent. Otherwise a
// stall would delay the later sends and hide itself ("coordinated omission").
void run(const Load& load) {
    constexpr std::size_t count = 200'000;
    const Workload w = make_workload(kDepth, count, 42);
    ServerConfig config;
    config.max_orders = kDepth * 4;
    config.gateway_cpu = 1;
    config.engine_cpu = 2;
    config.latency_samples = w.fill.size() * 3 + count * 3;
    Server server(config);
    server.start();
    std::vector<std::unique_ptr<Connection>> connections;
    for (std::size_t i = 0; i < load.clients; ++i)
        connections.push_back(std::make_unique<Connection>(load, server.port()));
    place_thread(3);

    const auto request = [](const Command& c) {
        return wire::Request{c.type, c.side, 0, c.id, c.price, c.qty};
    };
    // An order and its cancel must come from the same client.
    const auto owner = [&](const Command& c) -> Connection& {
        return *connections[c.id % load.clients];
    };
    std::vector<std::uint32_t> round_trip;
    round_trip.reserve(count);
    std::uint64_t last_progress = now_ns();
    // Every command gets one non-fill response, in order, so counting pairs them up.
    const auto receive = [&](Connection& c, bool record) {
        wire::Response r{};
        while (c.client.receive(r, MSG_DONTWAIT)) {
            if (!answers_a_command(r)) continue;
            last_progress = now_ns();
            if (record) round_trip.push_back(static_cast<std::uint32_t>(last_progress - c.due.front()));
            c.due.pop_front();
        }
    };

    for (const Command& command : w.fill) {
        Connection& c = owner(command);
        c.due.push_back(0);
        c.client.send(request(command));
        while (!c.due.empty())
            for (const auto& any : connections) receive(*any, false);
    }
    // The last fills may still be on their way to other clients.
    for (const auto settled = now_ns() + 20'000'000; now_ns() < settled;)
        for (const auto& any : connections) receive(*any, false);

    // The server's latency samples from filling the book, to leave out.
    std::size_t warm_up_own = 0, warm_up_others = 0;
    OrderBook book(config.max_orders);
    for (const Command& command : w.fill)
        book.process(command, [&](const Event& event) {
            ++(event.id % load.clients == command.id % load.clients ? warm_up_own : warm_up_others);
        });

    std::size_t sent = 0;
    const std::uint64_t start = now_ns();
    while (round_trip.size() < count) {
        const std::uint64_t now = now_ns();
        const std::uint64_t due = load.interval_ns == 0 ? now : start + sent / load.batch * load.interval_ns;
        const bool ready = load.interval_ns == 0 ? sent == round_trip.size() : now >= due;
        if (ready && sent < count) {
            for (std::size_t n = load.one_send ? load.batch : 1; n > 0; --n, ++sent) {
                Connection& c = owner(w.burst[sent]);
                c.due.push_back(due);
                c.requests.push_back(request(w.burst[sent]));
            }
            for (const auto& c : connections) {
                if (c->requests.empty()) continue;
                c->client.send(c->requests);
                c->requests.clear();
            }
        }
        for (const auto& c : connections) receive(*c, true);
        if (now > last_progress + 2'000'000'000) {
            std::printf("%s: %zu replies lost\n", load.name, sent - round_trip.size());
            break;
        }
    }
    server.stop();
    const auto print = [&](const char* what, std::vector<std::uint32_t> samples, std::size_t skip) {
        samples.erase(samples.begin(),
                      samples.begin() + static_cast<std::ptrdiff_t>(std::min(skip, samples.size())));
        if (!samples.empty()) print_percentiles((load.name + std::string(what)).c_str(), std::move(samples));
    };
    print(", execution", server.stats().latency_ns, warm_up_own);
    print(", others' fills", server.stats().others_fill_ns, warm_up_others);
    print_percentiles((std::string(load.name) + ", round trip").c_str(), std::move(round_trip));
}

}  // namespace

int main(int argc, char** argv) {
    using enum Client::Transport;
    constexpr Load loads[] = {
        {"TCP one at a time", Tcp, 1, 0},
        {"UDP one at a time", Udp, 1, 0},
        {"TCP steady 50k/s", Tcp, 1, 20'000},
        {"UDP steady 50k/s", Udp, 1, 20'000},
        {"TCP steady 100k/s", Tcp, 1, 10'000},
        {"UDP steady 100k/s", Udp, 1, 10'000},
        {"TCP 50 every 1ms", Tcp, 50, 1'000'000},
        {"UDP 50 every 1ms", Udp, 50, 1'000'000},
        {"TCP 50 in one send, every 1ms", Tcp, 50, 1'000'000, true},
        {"TCP 500 in one send, every 5ms", Tcp, 500, 5'000'000, true},
        {"TCP 10 clients, 50 each, every 5ms", Tcp, 500, 5'000'000, true, 10},
    };
    print_header();
    for (const Load& load : loads)
        if (argc < 2 || std::string(load.name).find(argv[1]) != std::string::npos) run(load);
}
