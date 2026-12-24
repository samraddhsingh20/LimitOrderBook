#pragma once
#include "lob/types.hpp"

#include <cstddef>
#include <cstdint>

// Wire format, version 1. Every message is 24 bytes, little-endian.
//
//   offset  request             response
//   0  u8   version (1)         version (1)
//   1  u8   command type        event type
//   2  u8   side                reject reason
//   3  u8   0                   0
//   4  u32  sequence number     quantity left open
//   8  u64  client order id     client order id
//   16 u32  price in ticks      price in ticks
//   20 u32  quantity            quantity
//
// Fields are read and written one byte at a time, so the format does not depend on struct
// padding, alignment or the machine's byte order. Compilers turn this into plain loads.
namespace lob::wire {

inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kMessageSize = 24;
// Whole messages that fit in one Ethernet frame, so IP does not fragment a datagram.
inline constexpr std::size_t kMaxDatagram = 60 * kMessageSize;

// The top 16 bits of an engine order id hold the session, so clients cannot collide with
// each other or cancel each other's orders. Clients choose the low 48 bits.
inline constexpr unsigned kClientIdBits = 48;
inline constexpr std::uint64_t kMaxClientId = (1ull << kClientIdBits) - 1;

struct Request {
    CommandType type;
    Side side;
    std::uint32_t seq;
    std::uint64_t client_id;
    Price price;
    Quantity qty;
};

struct Response {
    EventType type;
    RejectReason reason;
    Quantity remaining;
    std::uint64_t client_id;
    Price price;
    Quantity qty;
};

template <typename T>
void put(std::uint8_t* p, T value) noexcept {
    for (std::size_t i = 0; i < sizeof(T); ++i) p[i] = static_cast<std::uint8_t>(value >> (8 * i));
}

template <typename T>
[[nodiscard]] T get(const std::uint8_t* p) noexcept {
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(p[i]) << (8 * i);
    return value;
}

inline void encode(const Request& r, std::uint8_t* p) noexcept {
    p[0] = kVersion;
    p[1] = static_cast<std::uint8_t>(r.type);
    p[2] = static_cast<std::uint8_t>(r.side);
    p[3] = 0;
    put(p + 4, r.seq);
    put(p + 8, r.client_id);
    put(p + 16, r.price);
    put(p + 20, r.qty);
}

// Fills `r` in every case. Returns false if the message must not reach the engine.
[[nodiscard]] inline bool decode(const std::uint8_t* p, Request& r) noexcept {
    r.type = static_cast<CommandType>(p[1]);
    r.side = static_cast<Side>(p[2]);
    r.seq = get<std::uint32_t>(p + 4);
    r.client_id = get<std::uint64_t>(p + 8);
    r.price = get<std::uint32_t>(p + 16);
    r.qty = get<std::uint32_t>(p + 20);
    return p[0] == kVersion && p[1] <= 2 && p[2] <= 1 && r.client_id <= kMaxClientId;
}

inline void encode(const Response& r, std::uint8_t* p) noexcept {
    p[0] = kVersion;
    p[1] = static_cast<std::uint8_t>(r.type);
    p[2] = static_cast<std::uint8_t>(r.reason);
    p[3] = 0;
    put(p + 4, r.remaining);
    put(p + 8, r.client_id);
    put(p + 16, r.price);
    put(p + 20, r.qty);
}

inline void decode(const std::uint8_t* p, Response& r) noexcept {
    r.type = static_cast<EventType>(p[1]);
    r.reason = static_cast<RejectReason>(p[2]);
    r.remaining = get<std::uint32_t>(p + 4);
    r.client_id = get<std::uint64_t>(p + 8);
    r.price = get<std::uint32_t>(p + 16);
    r.qty = get<std::uint32_t>(p + 20);
}

}  // namespace lob::wire
