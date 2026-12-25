#include "lob/server.hpp"

#include "lob/platform.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <system_error>

#include <cstdlib>
namespace lob {
namespace {
const std::size_t LIM = std::getenv("LIM") ? std::strtoul(std::getenv("LIM"), nullptr, 10) : 1000;
const std::size_t CMDS = std::getenv("CMDS") ? std::strtoul(std::getenv("CMDS"), nullptr, 10) : 100000;
const bool IDLE = std::getenv("IDLE") != nullptr;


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

struct Server::Session {
    std::uint16_t number = 0;
    int fd = -1;          // TCP socket. -1 for a UDP session, or once disconnected
    bool is_udp = false;
    sockaddr_in peer{};   // UDP: where replies go
    std::uint32_t last_seq = 0;  // UDP only

    // TCP: bytes received but not yet handled.
    std::array<std::uint8_t, kCommandsPerTurn * wire::kMessageSize> in{};
    std::size_t in_size = 0;

    std::vector<std::uint8_t> out;  // bytes waiting for send()
    std::size_t out_sent = 0;       // how many of them are already sent
    // For latency accounting: when the order arrived that led to each response since the last
    // send. First the client's own orders, which arrived together, then other clients'.
    std::size_t own_answers = 0;
    std::uint64_t received_ns = 0;
    std::vector<std::uint64_t> others_received_ns;
    bool dirty = false;
};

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
    stats_.latency_ns.reserve(config_.latency_samples);
    stats_.others_fill_ns.reserve(config_.latency_samples);
}

Server::~Server() {
    stop();
    for (Session* s : tcp_) close(s->fd);
    close(listen_fd_);
    close(udp_fd_);
}

void Server::start() {
    engine_thread_ = std::thread([this] { engine_loop(); });
    gateway_thread_ = std::thread([this] { gateway_loop(); });
}

void Server::stop() {
    stop_.store(true, std::memory_order_relaxed);
    if (gateway_thread_.joinable()) gateway_thread_.join();
    if (engine_thread_.joinable()) engine_thread_.join();
}

// ---------------------------------------------------------------- engine thread

void Server::engine_loop() {
    place_thread(config_.engine_cpu);
    const auto report = [this](const Event& event) {
        while (!outbound_.try_stage(event)) {
            outbound_.publish();  // full: the gateway must see these to make room
            cpu_relax();
        }
    };

    Command cmd;
    while (true) {
        if (inbound_.try_pop(cmd)) {
            book_.process(cmd, report);  // always reports at least one event
            outbound_.last_staged().last = true;
            if (outbound_.unpublished() >= kPublishEvery) outbound_.publish();
        } else if (outbound_.unpublished() > 0) {
            outbound_.publish();  // no more work for now, so don't keep the gateway waiting
        } else if (input_closed_.load(std::memory_order_acquire)) {
            break;  // the gateway collected every reply before it set this: nothing is left
        } else if (config_.yield_when_idle) {
            std::this_thread::yield();
        } else {
            cpu_relax();
        }
    }
}

// --------------------------------------------------------------- gateway thread

void Server::gateway_loop() {
    place_thread(config_.gateway_cpu);
    std::vector<pollfd> polled;
    std::vector<Session*> readable;
    while (!stop_.load(std::memory_order_relaxed)) {
        // One system call asks about every socket.
        polled.assign({{udp_fd_, POLLIN, 0}, {listen_fd_, POLLIN, 0}});
        for (const Session* s : tcp_) polled.push_back({s->fd, POLLIN, 0});
        if (poll(polled.data(), static_cast<nfds_t>(polled.size()), 0) <= 0) {
            flush_dirty();  // a slow client's socket may have room again
            if (config_.yield_when_idle) std::this_thread::yield();
            continue;
        }

        // Reading can close a session and change tcp_, so first note which ones to read.
        readable.clear();
        batches_.clear();
        answered_ = 0;
        for (std::size_t i = 0; i < tcp_.size(); ++i)
            if (polled[i + 2].revents != 0) readable.push_back(tcp_[i]);
        if (polled[0].revents != 0) {
            batches_.push_back({nullptr});
            read_udp();
            finish_batch();
        }
        for (Session* s : readable) {
            const auto behind = [&] {
                std::size_t n = 0;
                for (std::size_t i = answered_; i < batches_.size(); ++i) n += batches_[i].unanswered;
                return n;
            };
            while (batches_.size() - answered_ > LIM || behind() > CMDS)
                if (!take_replies()) cpu_relax();
            if (s->fd < 0) continue;
            batches_.push_back({s});
            read_tcp(*s);
            finish_batch();
        }
        while (answered_ < batches_.size()) {
            if (take_replies()) continue;
            if (IDLE) {
                for (Session* s : dirty_) {
                    if (s->out.empty()) continue;
                    bool waiting = false;
                    for (std::size_t i = answered_; i < batches_.size(); ++i) waiting |= batches_[i].client == s;
                    if (!waiting) { flush(*s); break; }
                }
            }
            if (config_.yield_when_idle) std::this_thread::yield();
            else cpu_relax();
        }
        flush_dirty();  // UDP replies, and fills caused by other clients' orders
        if (polled[1].revents != 0) accept_tcp();
    }
    input_closed_.store(true, std::memory_order_release);
}

// Everything in the newest batch has been handled.
void Server::finish_batch() {
    inbound_.publish();
    --batches_.back().unanswered;
    (void)take_replies();
}

// Takes the replies that are ready, without waiting, and answers the clients whose batches are
// complete. False if nothing was ready.
bool Server::take_replies() {
    bool any = false;
    while (answered_ < batches_.size()) {
        Batch& batch = batches_[answered_];  // the engine answers in order
        Event event;
        if (batch.unanswered == 0) {
            if (batch.client) flush(*batch.client);
            ++answered_;
        } else if (outbound_.try_pop(event)) {
            queue_response(event);
            if (event.last) --batch.unanswered;
        } else {
            break;
        }
        any = true;
    }
    return any;
}

void Server::queue_response(const Event& event) {
    Session& session = *sessions_[event.id >> wire::kClientIdBits];
    if (!session.is_udp && session.fd < 0) return;  // the client left; its orders remain
    const std::size_t end = session.out.size();
    session.out.resize(end + wire::kMessageSize);
    wire::encode(wire::Response{event.type, event.reason, event.remaining,
                                event.id & wire::kMaxClientId, event.price, event.qty},
                 session.out.data() + end);
    if (config_.latency_samples > 0) {
        const Batch& batch = batches_[answered_];
        // The clients in one group of datagrams count as one.
        if (batch.client == (session.is_udp ? nullptr : &session)) {
            ++session.own_answers;
            session.received_ns = batch.received_ns;
        } else {
            session.others_received_ns.push_back(batch.received_ns);
        }
    }
    if (!session.dirty) {
        session.dirty = true;
        dirty_.push_back(&session);
    }
}

void Server::flush_dirty() {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < dirty_.size(); ++i) {
        Session& session = *dirty_[i];
        flush(session);
        if (session.out.empty()) session.dirty = false;
        else dirty_[kept++] = &session;  // the socket is full; try again next turn
    }
    dirty_.resize(kept);
}

void Server::flush(Session& session) {
    if (config_.latency_samples > 0) {
        const std::uint64_t now = now_ns();
        const auto record = [&](std::vector<std::uint32_t>& to, std::uint64_t received_ns) {
            if (to.size() < config_.latency_samples)
                to.push_back(static_cast<std::uint32_t>(now - received_ns));
        };
        for (; session.own_answers > 0; --session.own_answers)
            record(stats_.latency_ns, session.received_ns);
        for (const std::uint64_t ns : session.others_received_ns) record(stats_.others_fill_ns, ns);
        session.others_received_ns.clear();
    }

    if (session.is_udp) {
        for (std::size_t at = 0; at < session.out.size(); at += wire::kMaxDatagram) {
            const std::size_t size = std::min(wire::kMaxDatagram, session.out.size() - at);
            // UDP promises nothing: if the kernel has no room, this datagram is lost.
            (void)sendto(udp_fd_, session.out.data() + at, size, kSendFlags,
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

void Server::read_udp() {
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
    const int received = recvmmsg(udp_fd_, headers.data(), kDatagramsPerTurn, 0, nullptr);
    for (; received > 0 && count < static_cast<std::size_t>(received); ++count)
        sizes[count] = headers[count].msg_len;
#else
    for (; count < kDatagramsPerTurn; ++count) {
        socklen_t length = sizeof(peers[count]);
        const ssize_t n = recvfrom(udp_fd_, buffers[count].data(), buffers[count].size(), 0,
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
void Server::read_tcp(Session& s) {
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

void Server::handle(const Session& session, const std::uint8_t* message) {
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

void Server::accept_tcp() {
    while (true) {
        sockaddr_in peer{};
        socklen_t length = sizeof(peer);
        const int fd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &length);
        if (fd < 0) return;
        Session* session = tcp_.size() < kMaxTcpConnections ? new_session(fd, peer) : nullptr;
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
Server::Session* Server::new_session(int fd, const sockaddr_in& peer) {
    if (sessions_.size() == kMaxSessions) return nullptr;
    auto session = std::make_unique<Session>();
    session->number = static_cast<std::uint16_t>(sessions_.size());
    session->fd = fd;
    session->is_udp = fd < 0;
    session->peer = peer;
    sessions_.push_back(std::move(session));
    return sessions_.back().get();
}

void Server::close_tcp(Session& session) {
    close(session.fd);
    session.fd = -1;
    session.out.clear();
    session.out_sent = 0;
    session.own_answers = 0;
    session.others_received_ns.clear();
    tcp_.erase(std::find(tcp_.begin(), tcp_.end(), &session));
}

}  // namespace lob
