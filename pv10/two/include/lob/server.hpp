#pragma once
#include "lob/order_book.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace lob {

inline std::atomic<bool> g_record{false};
struct ServerConfig {
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;            // used for both TCP and UDP; 0 picks a free one
    std::uint32_t max_orders = 1'000'000;
    // One gateway thread for each entry. The entry is the CPU to pin it to (Linux only); -1 =
    // don't. TCP clients are dealt out to them in turn. The first one also owns UDP.
    std::vector<int> gateway_cpus{-1};
    int engine_cpu = -1;
    bool yield_when_idle = false;      // give up the CPU when idle, for tests on shared machines
    std::size_t latency_samples = 0;   // how many each gateway thread records; 0 turns this off
};

// Read these after stop().
struct ServerStats {
    std::uint64_t commands = 0;
    std::uint64_t malformed = 0;
    std::uint64_t udp_stale = 0;       // duplicate or late datagrams' messages, dropped
    std::uint64_t udp_gaps = 0;        // sequence numbers that were skipped
    std::uint64_t slow_disconnects = 0;
    // Per response: from the turn's first receive call returning to just before send() is
    // called.
    std::vector<std::uint32_t> latency_ns;
};

// Two threads, joined by two SPSC rings:
//
//   sockets -> [gateway thread] -> inbound ring -> [engine thread: OrderBook]
//   sockets <- [gateway thread] <- outbound ring <-      |
//
// One gateway thread owns every socket, TCP and UDP. That is what makes the
// single-producer, single-consumer rings correct.
//
// The gateway works in turns. It reads each client in order, and answers a client as soon as
// the engine has done that client's orders, while the engine works on the next client's. All the
// answers to one client's burst go out in one send, because a system call takes microseconds.
// Fills that a client gets from other people's orders wait for its own answer, or for the end
// of the turn, rather than cost a system call each.
//
// It cannot deadlock: the engine may wait for space in the outbound ring, but whenever the
// gateway waits for the engine, it is draining that ring.
class Server {
public:
    explicit Server(ServerConfig config);  // binds the sockets; throws std::system_error
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void start();
    // Stops reading, finishes the commands already accepted, then joins both threads.
    void stop();

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] const ServerStats& stats() const noexcept { return stats_; }

private:
    class Gateway;

    void engine_loop();

    ServerConfig config_;
    std::uint16_t port_ = 0;
    int udp_fd_ = -1;
    int listen_fd_ = -1;
    OrderBook book_;  // engine thread only
    std::vector<std::unique_ptr<Gateway>> gateways_;
    std::atomic<std::size_t> accepted_{0};  // decides which gateway takes the next client
    ServerStats stats_;

    std::atomic<bool> stop_{false};
    std::atomic<bool> engine_done_{false};
    std::thread engine_thread_;
};

}  // namespace lob
