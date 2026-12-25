// The floor under the round trips in gateway_latency: the same client and message size, but
// the server only sends back what it receives. There is no decoding, queue or order book. What
// is left is the kernel's network stack and the time to notice that something has arrived.
#include "lob/client.hpp"
#include "lob/platform.hpp"
#include "percentiles.hpp"

#include <fcntl.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

using namespace lob;

namespace {

constexpr std::size_t kTrips = 200'000;

void run(const char* name, Client::Transport transport) {
    const bool tcp = transport == Client::Transport::Tcp;
    int fd = socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(addr);
    auto* address = reinterpret_cast<sockaddr*>(&addr);
    if (bind(fd, address, length) < 0 || getsockname(fd, address, &length) < 0 ||
        (tcp && listen(fd, 1) < 0))
        return std::perror(name);

    Client client(transport, ntohs(addr.sin_port));
    if (tcp) {
        const int listener = fd;
        fd = accept(listener, nullptr, nullptr);
        close(listener);
        const int on = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    }
    (void)fcntl(fd, F_SETFL, O_NONBLOCK);

    std::thread echo([fd] {
        place_thread(1);
        std::array<std::uint8_t, 4096> buffer;
        for (std::size_t bytes = 0; bytes < kTrips * wire::kMessageSize;) {
            sockaddr_in peer{};
            socklen_t size = sizeof(peer);
            auto* from = reinterpret_cast<sockaddr*>(&peer);
            const ssize_t n = recvfrom(fd, buffer.data(), buffer.size(), 0, from, &size);
            if (n <= 0) continue;
            (void)sendto(fd, buffer.data(), static_cast<std::size_t>(n), 0,
                         peer.sin_family == AF_INET ? from : nullptr,
                         peer.sin_family == AF_INET ? size : 0);
            bytes += static_cast<std::size_t>(n);
        }
    });
    place_thread(3);
    std::vector<std::uint32_t> samples;
    samples.reserve(kTrips);
    wire::Response reply{};
    for (std::size_t i = 0; i < kTrips; ++i) {
        const auto start = now_ns();
        client.send(wire::Request{});
        while (!client.receive(reply, MSG_DONTWAIT)) {}
        samples.push_back(static_cast<std::uint32_t>(now_ns() - start));
    }
    echo.join();
    close(fd);
    print_percentiles(name, std::move(samples));
}

}  // namespace

int main() {
    print_header();
    run("TCP echo, no order book", Client::Transport::Tcp);
    run("UDP echo, no order book", Client::Transport::Udp);
}
