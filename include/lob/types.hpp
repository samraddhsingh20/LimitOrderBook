#pragma once
#include <cstddef>
#include <cstdint>

namespace lob {

using OrderId = std::uint64_t;
using Price = std::uint32_t;     // integer ticks, never floating point
using Quantity = std::uint32_t;

inline constexpr std::uint32_t kNull = 0xFFFFFFFFu;  // "no index"

// Distance that keeps two variables off the same cache line. Apple Silicon uses
// 128-byte lines. x86 uses 64, but its L2 prefetcher pulls lines in pairs.
inline constexpr std::size_t kNoShare = 128;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
// Malformed never comes from a client. The gateway uses it for messages it cannot decode, so
// that their rejects travel the same path, in order, as every other reply.
enum class CommandType : std::uint8_t { Limit = 0, Market = 1, Cancel = 2, Malformed = 3 };

enum class EventType : std::uint8_t { Accepted = 0, Fill = 1, Cancelled = 2, Rejected = 3 };

enum class RejectReason : std::uint8_t {
    None = 0,
    BadQuantity,
    BadPrice,
    DuplicateId,
    UnknownOrder,
    BookFull,
    Malformed,
};

struct Command {
    OrderId id;
    std::uint64_t recv_ns;  // when the gateway received it, for latency accounting
    Price price;            // ignored for Market and Cancel
    Quantity qty;           // ignored for Cancel
    CommandType type;
    Side side;              // ignored for Cancel
};

struct Event {
    OrderId id;             // the order this event is about
    std::uint64_t recv_ns;  // copied from the command that caused the event
    Price price;            // Fill: the resting order's price
    Quantity qty;           // Fill: traded. Cancelled: quantity removed
    Quantity remaining;     // open quantity left on this order
    EventType type;
    RejectReason reason;
    bool last = false;      // the final event of its command. Set by the engine thread
};

}  // namespace lob
