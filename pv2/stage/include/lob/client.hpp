#pragma once
#include "lob/protocol.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <span>
#include <system_error>
#include <vector>

namespace lob {

// Minimal blocking client for the tests and benchmarks.
class Client {
public:
    enum class Transport { Tcp, Udp };

    Client(Transport transport, std::uint16_t port)
        : fd_(socket(AF_INET, transport == Transport::Tcp ? SOCK_STREAM : SOCK_DGRAM, 0)) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (fd_ < 0 || connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0)
            throw std::system_error(errno, std::generic_category(), "connect");
        if (transport == Transport::Tcp) {
            const int on = 1;
            (void)setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        }
        const timeval timeout{5, 0};  // a lost reply fails a test instead of hanging it
        (void)setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    }
    ~Client() { close(fd_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Assigns the next sequence number.
    void send(const wire::Request& request) { send(std::span(&request, 1)); }

    // Sends them all with one call. Over UDP they must fit in one datagram.
    void send(std::span<const wire::Request> requests) {
        out_.resize(requests.size() * wire::kMessageSize);
        std::uint8_t* at = out_.data();
        for (wire::Request request : requests) {
            request.seq = ++seq_;
            wire::encode(request, at);
            at += wire::kMessageSize;
        }
        send_bytes(out_.data(), out_.size());
    }

    void send_bytes(const std::uint8_t* data, std::size_t size) {
        while (size > 0) {
            const ssize_t n = ::send(fd_, data, size, 0);
            if (n < 0) throw std::system_error(errno, std::generic_category(), "send");
            data += n;
            size -= static_cast<std::size_t>(n);
        }
    }

    // Waits for the next response. With flags = MSG_DONTWAIT, returns false if none is ready.
    // Also returns false on timeout, or when the server has closed the connection.
    bool receive(wire::Response& response, int flags = 0) {
        while (size_ - at_ < wire::kMessageSize) {
            std::memmove(buffer_.data(), buffer_.data() + at_, size_ - at_);
            size_ -= at_;
            at_ = 0;
            const ssize_t n = recv(fd_, buffer_.data() + size_, buffer_.size() - size_, flags);
            if (n <= 0) return false;
            size_ += static_cast<std::size_t>(n);
        }
        wire::decode(buffer_.data() + at_, response);
        at_ += wire::kMessageSize;
        return true;
    }

    [[nodiscard]] int fd() const noexcept { return fd_; }

private:
    int fd_;
    std::uint32_t seq_ = 0;
    std::vector<std::uint8_t> out_;
    std::array<std::uint8_t, 1 << 16> buffer_;
    std::size_t at_ = 0;
    std::size_t size_ = 0;
};

}  // namespace lob
