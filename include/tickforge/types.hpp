#pragma once
// Core vocabulary types shared by every book implementation.
//
// Design notes (interview material):
//  * Prices are integers in ticks, never floating point. 100.05 with a 0.01 tick is 10005.
//    Floating-point prices make equality (needed to find a level) unreliable and
//    make "same price" depend on rounding. Exchanges publish integer tick prices.
//  * Fixed-width integers so a struct has the same layout and size on every compiler;
//    that matters for the binary wire protocol in milestone 4.
//  * Qty is 32-bit: real order sizes fit easily, and a smaller Order struct means
//    more orders per 64-byte cache line in the fast book (milestone 2).

#include <compare>
#include <cstdint>

namespace tickforge {

using Price = std::int64_t;     // in ticks
using Qty = std::uint32_t;      // in lots / shares
using OrderId = std::uint64_t;  // assigned by the gateway, unique per session

enum class Side : std::uint8_t { Buy, Sell };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

enum class Status : std::uint8_t {
    Ok,
    DuplicateId,   // an order with this id is already resting
    InvalidQty,    // quantity of zero
    InvalidPrice,  // non-positive limit price
    UnknownId,     // cancel/modify of an id that is not resting
    // Only books with fixed capacity (FlatBook) return these two:
    PriceOutOfRange,  // limit price outside the book's configured tick range
    BookFull,         // order pool exhausted; checked BEFORE matching, so nothing traded
};

// One execution. The trade happens at the resting (maker) order's price: the maker
// was there first and published that price; the taker crossed the spread to get it.
struct Trade {
    OrderId taker_id;
    OrderId maker_id;
    Side taker_side;
    Price price;
    Qty qty;

    friend bool operator==(const Trade&, const Trade&) = default;
};

// Result of submitting an aggressive-capable request (new limit, market, modify).
//   filled : quantity of the incoming order executed immediately
//   rested : quantity now resting on the book under this id
// For a market order, (qty - filled) is the unfilled remainder, which is dropped
// (market orders here are immediate-or-cancel: they never rest).
struct ExecResult {
    Status status = Status::Ok;
    Qty filled = 0;
    Qty rested = 0;

    friend bool operator==(const ExecResult&, const ExecResult&) = default;
};

// Aggregated view of one price level (L2 data): what market data publishes.
struct LevelView {
    Price price;
    std::uint64_t qty;    // sum of open quantity at this price
    std::uint32_t count;  // number of orders at this price

    friend bool operator==(const LevelView&, const LevelView&) = default;
};

// View of one resting order (L3 data).
struct OrderView {
    Side side;
    Price price;
    Qty qty;  // open (unfilled) quantity

    friend bool operator==(const OrderView&, const OrderView&) = default;
};

}  // namespace tickforge
