// The whole server through real loopback sockets. Two numbers per run:
//
//   execution   inside the server: from recv() returning to just before send() is called.
//               Includes decoding, both queue hops, matching and encoding.
//   round trip  as the client sees it: adds two sends and two receives through the kernel.
//
// Loopback has no network card, so neither is a wire-to-wire figure.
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

// Sends `batch` commands every `interval_ns`, whether or not earlier replies have arrived.
// The round trip counts from when a command was due, not from when it was sent. Otherwise a
// stall would delay the later sends and hide itself ("coordinated omission").
// interval_ns == 0 means one at a time: wait for the reply, then send the next.
void run(const char* name, Client::Transport transport, std::size_t count, std::size_t batch,
         std::uint64_t interval_ns) {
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
            client.send(request(w.burst[sent++]));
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

int main() {
    using enum Client::Transport;
    print_header();
    run("TCP one at a time", Tcp, 200'000, 1, 0);
    run("UDP one at a time", Udp, 200'000, 1, 0);
    run("TCP steady 50k/s", Tcp, 200'000, 1, 20'000);
    run("UDP steady 50k/s", Udp, 200'000, 1, 20'000);
    run("TCP 50 every 1ms", Tcp, 200'000, 50, 1'000'000);
    run("UDP 50 every 1ms", Udp, 200'000, 50, 1'000'000);
}
