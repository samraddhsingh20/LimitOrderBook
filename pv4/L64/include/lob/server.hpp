#pragma once
#include "lob/order_book.hpp"
#include "lob/protocol.hpp"
#include "lob/spsc_ring.hpp"

#include <netinet/in.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lob {

struct ServerConfig {
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;            // used for both TCP and UDP; 0 picks a free one
    std::uint32_t max_orders = 1'000'000;
    int gateway_cpu = -1;              // pin the thread to this CPU (Linux only); -1 = don't
    int engine_cpu = -1;
    bool yield_when_idle = false;      // give up the CPU when idle, for tests on shared machines
    std::size_t latency_samples = 0;   // how many latencies to record; 0 turns this off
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
// The gateway works in turns: read what has arrived, collect every reply to it, then send.
// System calls take microseconds and matching takes tens of nanoseconds, so no reply should
// wait behind a system call. Collecting first also puts a whole burst's replies in one send.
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
    struct Session;

    void gateway_loop();
    void engine_loop();

    void read_udp();
    void read_tcp(Session& session);
    void finish_turn();
    void collect_replies();
    void accept_tcp();
    void note_received();
    void handle(const Session& session, const std::uint8_t* message);
    void queue_response(const Event& event);
    void flush_dirty();
    void flush(Session& session);
    void close_tcp(Session& session);
    Session* new_session(int fd, const sockaddr_in& peer);

    ServerConfig config_;
    std::uint16_t port_ = 0;
    int udp_fd_ = -1;
    int listen_fd_ = -1;

    // Small enough for the slots to stay in the cache. If one fills up, its producer waits.
    static constexpr std::size_t kRingSize = 1 << 10;
    SpscRing<Command, kRingSize> inbound_;
    SpscRing<Event, kRingSize> outbound_;
    OrderBook book_;  // engine thread only

    // Gateway thread only.
    std::vector<std::unique_ptr<Session>> sessions_;            // indexed by session number
    std::vector<Session*> tcp_;                                 // those with an open socket
    std::vector<Session*> dirty_;                               // those with bytes to send
    std::unordered_map<std::uint64_t, Session*> udp_sessions_;  // by address and port
    std::size_t in_flight_ = 0;  // commands whose last event has not come back yet
    std::uint64_t received_ns_ = 0;  // when this turn's first bytes arrived. 0: none yet
    ServerStats stats_;

    std::atomic<bool> stop_{false};
    std::atomic<bool> input_closed_{false};
    std::thread gateway_thread_;
    std::thread engine_thread_;
};

}  // namespace lob
