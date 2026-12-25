#pragma once
// In-process messages passed between pipeline stages through SpscQueues.
// Fixed size and trivially copyable, so a push is a plain memcpy into the ring.
// (Milestone 4 defines the external binary wire format; these are the internal form.)

#include <cstdint>

#include "tickforge/types.hpp"

namespace tickforge {

enum class RequestKind : std::uint8_t { Limit, Market, Cancel, Modify, Stop };

// gateway -> engine
struct Request {
    RequestKind kind = RequestKind::Stop;
    Side side = Side::Buy;
    OrderId id = 0;
    Price price = 0;
    Qty qty = 0;
};

enum class EventKind : std::uint8_t { Ack, Trade, Stop };

// engine -> market-data publisher. One Ack per request, plus one Trade per fill.
struct Event {
    EventKind kind = EventKind::Stop;
    Status status = Status::Ok;   // Ack
    Side taker_side = Side::Buy;  // Trade
    OrderId id = 0;               // Ack: request id; Trade: taker id
    OrderId maker_id = 0;         // Trade
    Price price = 0;              // Trade
    Qty qty = 0;                  // Ack: filled qty; Trade: traded qty
};

}  // namespace tickforge
