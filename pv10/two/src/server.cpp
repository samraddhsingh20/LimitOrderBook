#include "lob/server.hpp"

#include "lob/platform.hpp"
#include "lob/protocol.hpp"
#include "lob/spsc_ring.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <system_error>
#include <unordered_map>

namespace lob {
namespace {

constexpr std::size_t kMaxSessions = 1u << (64 - wire::kClientIdBits);
constexpr std::size_t kMaxUdpSessions = 1024;       // datagram senders can be forged; bound them
constexpr std::size_t kMaxTcpConnections = 64;
constexpr std::size_t kMaxUnsentBytes = 1 << 20;    // beyond this, a TCP client is too slow
constexpr std::size_t kDatagramsPerTurn = 32;       // so that UDP cannot starve TCP

// The most that one TCP client can have handled in a turn. Its answers go out together, so this
// bounds how long the first order of a burst waits for the last. It also bounds how long one
// client holds up the others. The cost: the end of a long burst comes back later, because each
// turn needs three more system calls.
constexpr std::size_t kCommandsPerTurn = 80;

// Items passed between the threads at a time. Fewer cost more traffic between the cores. With
// more, the other thread starts later.
constexpr std::size_t kPublishEvery = 16;

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;  // a closed peer must not kill us with SIGPIPE
#else
constexpr int kSendFlags = 0;             // macOS: SO_NOSIGPIPE, set per socket
#endif

[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}

void set_nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) fail("fcntl");
}

void set_option(int fd, int level, int name, int value) {
    // Best effort: these tune behaviour, and correctness does not depend on them.
    (void)setsockopt(fd, level, name, &value, sizeof(value));
}

bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

}  // namespace

// One gateway thread and what it owns: its clients, and its own pair of rings to the engine.
class Server::Gateway {
public:
    Gateway(Server& server, std::size_t index) : server_(server), config_(server.config_), index_(index) {
        stats_.latency_ns.reserve(config_.latency_samples);
    }
    ~Gateway();
    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    void run();

    // Small enough for the slots to stay in the cache. If one fills up, its producer waits.
    static constexpr std::size_t kRingSize = 1 << 10;
    SpscRing<Command, kRingSize> inbound_;
    SpscRing<Event, kRingSize> outbound_;
    std::atomic<bool> input_closed_{false};
    ServerStats stats_;
    std::thread thread_;

private:
    struct Session;
    // What one client sent, or one group of UDP datagrams.
    struct Batch {
        Session* client;                // null for UDP
        std::uint64_t received_ns = 0;  // when it arrived
        std::size_t unanswered = 1;     // commands the engine has not answered, plus 1 while
                                        // more are being added
    };

    void turn();
    void idle() const;
    void read_udp();
    void read_tcp(Session& session);
    void finish_batch();
    bool take_replies();
    void accept_tcp();
    void handle(const Session& session, const std::uint8_t* message);
    void queue_response(const Event& event);
    void flush_dirty();
    void flush(Session& session);
    void close_tcp(Session& session);
    Session* new_session(int fd, const sockaddr_in& peer);

    Server& server_;
    const ServerConfig& config_;
    const std::size_t index_;
    std::vector<pollfd> polled_;
    std::vector<Session*> readable_;
    std::vector<std::unique_ptr<Session>> sessions_;            // in the order they came
    std::vector<Session*> tcp_;                                 // those with an open socket
    std::vector<Session*> dirty_;                               // those with bytes to send
    std::unordered_map<std::uint64_t, Session*> udp_sessions_;  // by address and port
    std::vector<Batch> batches_;  // this turn's, in the order the engine gets them
    std::size_t answered_ = 0;    // how many of them are answered completely
};

struct Server::Gateway::Session {
    std::size_t number = 0;  // number % (number of gateways) is the gateway that owns it
    int fd = -1;          // TCP socket. -1 for a UDP session, or once disconnected
    bool is_udp = false;
    sockaddr_in peer{};   // UDP: where replies go
    std::uint32_t last_seq = 0;  // UDP only

    // TCP: bytes received but not yet handled.
    std::array<std::uint8_t, kCommandsPerTurn * wire::kMessageSize> in{};
    std::size_t in_size = 0;

    std::vector<std::uint8_t> out;  // bytes waiting for send()
    std::size_t out_sent = 0;       // how many of them are already sent
    // For latency accounting: responses since the last send, and when the bytes arrived that led
    // to the first of them.
    std::size_t new_responses = 0;
    std::uint64_t received_ns = 0;
    bool dirty = false;
};

Server::Gateway::~Gateway() {
    for (const Session* s : tcp_) close(s->fd);
}

Server::Server(ServerConfig config) : config_(std::move(config)), book_(config_.max_orders) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.port);
    if (inet_pton(AF_INET, config_.bind_address.c_str(), &addr.sin_addr) != 1) {
        errno = EINVAL;
        fail("bind address");
    }
    try {
        listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) fail("tcp socket");
        set_option(listen_fd_, SOL_SOCKET, SO_REUSEADDR, 1);
        if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) fail("tcp bind");
        if (listen(listen_fd_, 64) < 0) fail("listen");
        set_nonblocking(listen_fd_);

        // With port 0 the kernel chose the TCP port. UDP uses the same number.
        socklen_t length = sizeof(addr);
        if (getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &length) < 0)
            fail("getsockname");
        port_ = ntohs(addr.sin_port);

        udp_fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (udp_fd_ < 0) fail("udp socket");
        if (bind(udp_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) fail("udp bind");
        set_nonblocking(udp_fd_);
        set_option(udp_fd_, SOL_SOCKET, SO_RCVBUF, 4 << 20);  // absorbs bursts
    } catch (...) {
        if (listen_fd_ >= 0) close(listen_fd_);
        if (udp_fd_ >= 0) close(udp_fd_);
        throw;
    }
    for (std::size_t i = 0; i < config_.gateway_cpus.size(); ++i)
        gateways_.push_back(std::make_unique<Gateway>(*this, i));
}

Server::~Server() {
    stop();
    close(listen_fd_);
    close(udp_fd_);
}

void Server::start() {
    engine_thread_ = std::thread([this] { engine_loop(); });
    for (const auto& gateway : gateways_)
        gateway->thread_ = std::thread([&g = *gateway] { g.run(); });
}

void Server::stop() {
    if (!engine_thread_.joinable()) return;
    stop_.store(true, std::memory_order_relaxed);
    engine_thread_.join();
    for (const auto& gateway : gateways_) {
        gateway->thread_.join();
        const ServerStats& s = gateway->stats_;
        stats_.commands += s.commands;
        stats_.malformed += s.malformed;
        stats_.udp_stale += s.udp_stale;
        stats_.udp_gaps += s.udp_gaps;
        stats_.slow_disconnects += s.slow_disconnects;
        stats_.latency_ns.insert(stats_.latency_ns.end(), s.latency_ns.begin(), s.latency_ns.end());
    }
}

// ---------------------------------------------------------------- engine thread

// Takes one command from each gateway in turn. The order in which it takes them is the time
// order of price-time priority, for everyone: a book has one queue at each price, and only this
// thread adds to it.
void Server::engine_loop() {
    place_thread(config_.engine_cpu);
    const auto report = [this](const Event& event) {
        auto& ring = gateways_[(event.id >> wire::kClientIdBits) % gateways_.size()]->outbound_;
        while (!ring.try_stage(event)) {
            ring.publish();  // full: the gateway must see these to make room
            cpu_relax();
        }
    };

    Command cmd;
    std::size_t next = 0, empty = 0;
    while (true) {
        Gateway& gateway = *gateways_[next];
        if (++next == gateways_.size()) next = 0;
        if (gateway.inbound_.try_pop(cmd)) {
            empty = 0;
            book_.process(cmd, report);  // always reports at least one event to the sender
            gateway.outbound_.last_staged().last = true;
            if (gateway.outbound_.unpublished() >= kPublishEvery) gateway.outbound_.publish();
            continue;
        }
        // No more work from this gateway for now, so don't keep it waiting.
        if (gateway.outbound_.unpublished() > 0) gateway.outbound_.publish();
        if (++empty < gateways_.size()) continue;
        empty = 0;
        // A gateway collects every reply to its own commands before it sets this.
        if (std::all_of(gateways_.begin(), gateways_.end(), [](const auto& g) {
                return g->input_closed_.load(std::memory_order_acquire);
            }))
            break;
        if (config_.yield_when_idle) std::this_thread::yield();
        else cpu_relax();
    }
    for (const auto& g : gateways_) g->outbound_.publish();
    engine_done_.store(true, std::memory_order_release);
}

// --------------------------------------------------------------- gateway threads

void Server::Gateway::run() {
    place_thread(config_.gateway_cpus[index_]);
    while (!server_.stop_.load(std::memory_order_relaxed)) turn();
    input_closed_.store(true, std::memory_order_release);
    // The other gateways' last orders may still fill our clients' orders.
    while (!server_.engine_done_.load(std::memory_order_acquire))
        if (!take_replies()) idle();
    (void)take_replies();
    flush_dirty();
}

void Server::Gateway::idle() const {
    if (config_.yield_when_idle) std::this_thread::yield();
    else cpu_relax();
}

void Server::Gateway::turn() {
    // One system call asks about every socket. poll() ignores a negative one.
    polled_.assign({{index_ == 0 ? server_.udp_fd_ : -1, POLLIN, 0}, {server_.listen_fd_, POLLIN, 0}});
    for (const Session* s : tcp_) polled_.push_back({s->fd, POLLIN, 0});
    batches_.clear();
    answered_ = 0;
    if (poll(polled_.data(), static_cast<nfds_t>(polled_.size()), 0) <= 0) {
        const bool any = take_replies();  // fills caused by another gateway's orders
        flush_dirty();                    // those, and slow clients that may have room again
        if (!any && config_.yield_when_idle) std::this_thread::yield();
        return;
    }

    // Reading can close a session and change tcp_, so first note which ones to read.
    readable_.clear();
    for (std::size_t i = 0; i < tcp_.size(); ++i)
        if (polled_[i + 2].revents != 0) readable_.push_back(tcp_[i]);
    if (polled_[0].revents != 0) {
        batches_.push_back({nullptr});
        read_udp();
        finish_batch();
    }
    for (Session* s : readable_) {
        batches_.push_back({s});
        read_tcp(*s);
        finish_batch();
    }
    while (answered_ < batches_.size())
        if (!take_replies()) idle();
    flush_dirty();  // UDP replies, and fills caused by other clients' orders
    if (polled_[1].revents != 0) accept_tcp();
}

// Everything in the newest batch has been handled.
void Server::Gateway::finish_batch() {
    inbound_.publish();
    --batches_.back().unanswered;
    (void)take_replies();
}

// Takes the replies that are ready, without waiting, and answers the clients whose batches are
// complete. False if nothing was ready.
bool Server::Gateway::take_replies() {
    bool any = false;
    Event event;
    while (true) {
        if (answered_ < batches_.size() && batches_[answered_].unanswered == 0) {
            if (Session* client = batches_[answered_].client) flush(*client);
            ++answered_;
        } else if (outbound_.try_pop(event)) {
            queue_response(event);
            if (event.last) --batches_[answered_].unanswered;  // the engine answers in order
        } else {
            return any;
        }
        any = true;
    }
}

void Server::Gateway::queue_response(const Event& event) {
    Session& session = *sessions_[(event.id >> wire::kClientIdBits) / server_.gateways_.size()];
    if (!session.is_udp && session.fd < 0) return;  // the client left; its orders remain
    const std::size_t end = session.out.size();
    session.out.resize(end + wire::kMessageSize);
    wire::encode(wire::Response{event.type, event.reason, event.remaining,
                                event.id & wire::kMaxClientId, event.price, event.qty},
                 session.out.data() + end);
    // A fill caused by another gateway's order can come when we have nothing to answer. When
    // that order arrived is not known here.
    if (event.type == EventType::Fill || !g_record.load(std::memory_order_relaxed)) {
    } else if (session.new_responses++ == 0)
        session.received_ns = answered_ < batches_.size() ? batches_[answered_].received_ns : now_ns();
    if (!session.dirty) {
        session.dirty = true;
        dirty_.push_back(&session);
    }
}

void Server::Gateway::flush_dirty() {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < dirty_.size(); ++i) {
        Session& session = *dirty_[i];
        flush(session);
        if (session.out.empty()) session.dirty = false;
        else dirty_[kept++] = &session;  // the socket is full; try again next turn
    }
    dirty_.resize(kept);
}

void Server::Gateway::flush(Session& session) {
    if (config_.latency_samples > 0) {
        const auto latency = static_cast<std::uint32_t>(now_ns() - session.received_ns);
        for (; session.new_responses > 0; --session.new_responses)
            if (stats_.latency_ns.size() < config_.latency_samples)
                stats_.latency_ns.push_back(latency);
    }
    session.new_responses = 0;

    if (session.is_udp) {
        for (std::size_t at = 0; at < session.out.size(); at += wire::kMaxDatagram) {
            const std::size_t size = std::min(wire::kMaxDatagram, session.out.size() - at);
            // UDP promises nothing: if the kernel has no room, this datagram is lost.
            (void)sendto(server_.udp_fd_, session.out.data() + at, size, kSendFlags,
                         reinterpret_cast<const sockaddr*>(&session.peer), sizeof(session.peer));
        }
        session.out.clear();
        return;
    }

    while (session.fd >= 0 && session.out_sent < session.out.size()) {
        const ssize_t n = send(session.fd, session.out.data() + session.out_sent,
                               session.out.size() - session.out_sent, kSendFlags);
        if (n > 0) {
            session.out_sent += static_cast<std::size_t>(n);
        } else if (would_block()) {
            session.out.erase(session.out.begin(),
                              session.out.begin() + static_cast<std::ptrdiff_t>(session.out_sent));
            session.out_sent = 0;
            if (session.out.size() <= kMaxUnsentBytes) return;
            // One client that does not read must not use up memory for everyone.
            ++stats_.slow_disconnects;
            close_tcp(session);
        } else {
            close_tcp(session);
        }
    }
    session.out.clear();
    session.out_sent = 0;
}

void Server::Gateway::read_udp() {
    // One byte more than allowed, so that an oversized datagram shows.
    using Datagram = std::array<std::uint8_t, wire::kMaxDatagram + 1>;
    static_assert(kDatagramsPerTurn * (wire::kMaxDatagram / wire::kMessageSize) <= 1 << 15);
    std::array<Datagram, kDatagramsPerTurn> buffers;
    std::array<sockaddr_in, kDatagramsPerTurn> peers;
    std::array<std::size_t, kDatagramsPerTurn> sizes;
    std::size_t count = 0;

#if defined(__linux__)
    // One system call for the whole batch.
    std::array<iovec, kDatagramsPerTurn> vectors;
    std::array<mmsghdr, kDatagramsPerTurn> headers{};
    for (std::size_t i = 0; i < kDatagramsPerTurn; ++i) {
        vectors[i] = {buffers[i].data(), buffers[i].size()};
        headers[i].msg_hdr.msg_name = &peers[i];
        headers[i].msg_hdr.msg_namelen = sizeof(peers[i]);
        headers[i].msg_hdr.msg_iov = &vectors[i];
        headers[i].msg_hdr.msg_iovlen = 1;
    }
    const int received = recvmmsg(server_.udp_fd_, headers.data(), kDatagramsPerTurn, 0, nullptr);
    for (; received > 0 && count < static_cast<std::size_t>(received); ++count)
        sizes[count] = headers[count].msg_len;
#else
    for (; count < kDatagramsPerTurn; ++count) {
        socklen_t length = sizeof(peers[count]);
        const ssize_t n = recvfrom(server_.udp_fd_, buffers[count].data(), buffers[count].size(), 0,
                                   reinterpret_cast<sockaddr*>(&peers[count]), &length);
        if (n < 0) break;
        sizes[count] = static_cast<std::size_t>(n);
    }
#endif

    batches_.back().received_ns = now_ns();
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t size = sizes[i];
        if (size == 0 || size > wire::kMaxDatagram || size % wire::kMessageSize != 0) {
            ++stats_.malformed;
            continue;
        }

        const sockaddr_in& peer = peers[i];
        const std::uint64_t key = (std::uint64_t{peer.sin_addr.s_addr} << 16) | peer.sin_port;
        Session* session = nullptr;
        if (const auto it = udp_sessions_.find(key); it != udp_sessions_.end()) {
            session = it->second;
        } else if (udp_sessions_.size() < kMaxUdpSessions) {
            session = new_session(-1, peer);
            if (session) udp_sessions_.emplace(key, session);
        }
        if (!session) continue;

        for (std::size_t at = 0; at < size; at += wire::kMessageSize) {
            // The network may repeat or reorder datagrams. Acting only on increasing
            // sequence numbers means that a repeated order is never placed twice.
            const auto seq = wire::get<std::uint32_t>(buffers[i].data() + at + 4);
            if (seq <= session->last_seq) {
                ++stats_.udp_stale;
                continue;
            }
            stats_.udp_gaps += seq - session->last_seq - 1;
            session->last_seq = seq;
            handle(*session, buffers[i].data() + at);
        }
    }
}

// One recv() per turn, so that a busy client cannot starve the others. What it leaves waits
// in the kernel. If that fills up, TCP itself slows the client down: that is backpressure.
void Server::Gateway::read_tcp(Session& s) {
    const ssize_t n = recv(s.fd, s.in.data() + s.in_size, s.in.size() - s.in_size, 0);
    if (n == 0 || (n < 0 && !would_block())) return close_tcp(s);
    if (n < 0) return;

    batches_.back().received_ns = now_ns();
    s.in_size += static_cast<std::size_t>(n);
    // TCP is a byte stream: one recv() may return half a message, or several.
    std::size_t at = 0;
    for (; s.in_size - at >= wire::kMessageSize; at += wire::kMessageSize)
        handle(s, s.in.data() + at);
    std::memmove(s.in.data(), s.in.data() + at, s.in_size - at);
    s.in_size -= at;
}

void Server::Gateway::handle(const Session& session, const std::uint8_t* message) {
    wire::Request request;
    if (wire::decode(message, request)) {
        ++stats_.commands;
    } else {
        ++stats_.malformed;
        request.type = CommandType::Malformed;
    }
    const OrderId id = (static_cast<OrderId>(session.number) << wire::kClientIdBits) |
                       (request.client_id & wire::kMaxClientId);
    // The ring is rarely full: one turn reads at most 32 datagrams and one buffer per client.
    // If it is, the engine is behind, and collecting its replies makes room.
    while (!inbound_.try_stage(
        Command{id, request.price, request.qty, request.type, request.side})) {
        inbound_.publish();
        if (!take_replies()) cpu_relax();
    }
    ++batches_.back().unanswered;
    if (inbound_.unpublished() >= kPublishEvery) inbound_.publish();
}

void Server::Gateway::accept_tcp() {
    // The gateways take turns, so that each has the same number of clients.
    while (server_.accepted_.load(std::memory_order_acquire) % server_.gateways_.size() == index_) {
        sockaddr_in peer{};
        socklen_t length = sizeof(peer);
        const int fd = accept(server_.listen_fd_, reinterpret_cast<sockaddr*>(&peer), &length);
        if (fd < 0) return;
        server_.accepted_.fetch_add(1, std::memory_order_release);
        Session* session = tcp_.size() < kMaxTcpConnections / server_.gateways_.size() ? new_session(fd, peer) : nullptr;
        if (!session) {
            close(fd);
            continue;
        }
        set_nonblocking(fd);
        set_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);  // no Nagle: send small replies at once
#if defined(SO_NOSIGPIPE)
        set_option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
        tcp_.push_back(session);
    }
}

// Session numbers are never reused, so a new client cannot inherit an old one's orders.
Server::Gateway::Session* Server::Gateway::new_session(int fd, const sockaddr_in& peer) {
    const std::size_t number = sessions_.size() * server_.gateways_.size() + index_;
    if (number >= kMaxSessions) return nullptr;
    auto session = std::make_unique<Session>();
    session->number = number;
    session->fd = fd;
    session->is_udp = fd < 0;
    session->peer = peer;
    sessions_.push_back(std::move(session));
    return sessions_.back().get();
}

void Server::Gateway::close_tcp(Session& session) {
    close(session.fd);
    session.fd = -1;
    session.out.clear();
    session.out_sent = 0;
    session.new_responses = 0;
    tcp_.erase(std::find(tcp_.begin(), tcp_.end(), &session));
}

}  // namespace lob
