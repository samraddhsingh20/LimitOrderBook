// The whole server through real loopback sockets. Two numbers per run:
//
//   execution   inside the server: from recv() returning to just before send() is called.
//               Includes decoding, both queue hops, matching and encoding.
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
    bool one_send = false;       // the batch in one send() call, not one call per command
};

// Sends `batch` commands every `interval_ns`, whether or not earlier replies have arrived.
// The round trip counts from when a command was due, not from when it was sent. Otherwise a
// stall would delay the later sends and hide itself ("coordinated omission").
void run(const Load& load) {
    const auto& [name, transport, batch, interval_ns, one_send] = load;
    constexpr std::size_t count = 200'000;
    const Workload w = make_workload(kDepth, count, 42);
    ServerConfig config;
    config.max_orders = kDepth * 4;
    config.gateway_cpu = 1;
    config.engine_cpu = 2;
    config.latency_samples = w.fill.size() * 3 + count * 3;
    Server server(config);
    server.start();
    Client client(transport, server.port());
    place_thread(3);

    const auto request = [](const Command& c) {
        return wire::Request{c.type, c.side, 0, c.id, c.price, c.qty};
    };
    std::vector<wire::Request> requests(one_send ? batch : 1);
    wire::Response r{};
    std::size_t fill_responses = 0;
    for (const Command& c : w.fill) {
        client.send(request(c));
        do {
            if (!client.receive(r)) return void(std::printf("%s: no reply\n", name));
            ++fill_responses;
        } while (!answers_a_command(r));
    }

    std::vector<std::uint32_t> round_trip;
    round_trip.reserve(count);
    std::size_t sent = 0;
    std::uint64_t start = now_ns();
    std::uint64_t last_progress = start;
    const auto due = [&](std::size_t i) { return start + (i / batch) * interval_ns; };
    while (round_trip.size() < count) {
        std::uint64_t now = now_ns();
        if (interval_ns == 0) {
            if (sent == round_trip.size()) {
                start = now;
                client.send(request(w.burst[sent++]));
            }
        } else if (sent < count && now >= due(sent)) {
            for (wire::Request& next : requests) next = request(w.burst[sent++]);
            client.send(requests);
        }
        // Every command gets one non-fill response, in order, so counting pairs them up.
        while (client.receive(r, MSG_DONTWAIT)) {
            if (!answers_a_command(r)) continue;
            last_progress = now = now_ns();
            round_trip.push_back(static_cast<std::uint32_t>(now - due(round_trip.size())));
        }
        if (now > last_progress + 2'000'000'000) {
            std::printf("%s: %zu replies lost\n", name, sent - round_trip.size());
            break;
        }
    }
    server.stop();
    std::vector<std::uint32_t> execution = server.stats().latency_ns;
    // Leave out the responses from filling the book.
    execution.erase(execution.begin(),
                    execution.begin() + static_cast<std::ptrdiff_t>(
                                            std::min(fill_responses, execution.size())));
    print_percentiles((std::string(name) + ", execution").c_str(), std::move(execution));
    print_percentiles((std::string(name) + ", round trip").c_str(), std::move(round_trip));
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
    };
    print_header();
    for (const Load& load : loads)
        if (argc < 2 || std::string(load.name).find(argv[1]) != std::string::npos) run(load);
}
