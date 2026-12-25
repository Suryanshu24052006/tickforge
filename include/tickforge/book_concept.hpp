#pragma once
// The contract every order book implementation satisfies.
//
// Why a concept and not a virtual base class?
//  * The engine is templated on the book type, so every call is resolved at compile
//    time and can be inlined. A virtual call costs an indirect branch and, worse,
//    blocks inlining of tiny functions like best_bid().
//  * The same typed test suite runs against MapBook (milestone 1), FlatBook
//    (milestone 2) and the naive ReferenceBook, so all three must agree.
//
// Semantics (the specification the tests check):
//  * add_limit: match against the opposite side while the limit crosses, best price
//    first and, within a price, oldest first (price-time priority). Trades print at the
//    maker's price. Any remainder rests at the limit price, at the back of its level.
//  * add_market: match like a limit with an infinitely aggressive price; the remainder
//    is dropped (immediate-or-cancel). Market orders never rest.
//  * cancel: remove the resting order; returns the open quantity it had (0 if unknown).
//  * modify(id, new_price, new_qty), new_qty being the new OPEN quantity:
//      - new_qty == 0                                -> same as cancel
//      - same price and new_qty <= current open qty  -> reduce in place, KEEP priority
//      - otherwise (price change or size increase)   -> cancel + re-add with the same id,
//        LOSES priority, and may trade if the new price crosses.
//    This is how most exchanges treat it: you may not jump the queue by enlarging.
//  * Trades are appended to the caller's vector, in execution order.

#include <concepts>
#include <cstddef>
#include <optional>
#include <vector>

#include "tickforge/types.hpp"

namespace tickforge {

template <typename B>
concept OrderBook = requires(B book, const B cbook, OrderId id, Side side, Price px, Qty qty,
                             std::size_t n, std::vector<Trade>& trades) {
    { book.add_limit(id, side, px, qty, trades) } -> std::same_as<ExecResult>;
    { book.add_market(id, side, qty, trades) } -> std::same_as<ExecResult>;
    { book.cancel(id) } -> std::same_as<Qty>;
    { book.modify(id, px, qty, trades) } -> std::same_as<ExecResult>;

    { cbook.best_bid() } -> std::same_as<std::optional<Price>>;
    { cbook.best_ask() } -> std::same_as<std::optional<Price>>;
    { cbook.depth(side, n) } -> std::same_as<std::vector<LevelView>>;
    { cbook.find(id) } -> std::same_as<std::optional<OrderView>>;
    { cbook.order_count() } -> std::same_as<std::size_t>;
    // Ids at one price, front of the queue first. Used by FIFO tests.
    { cbook.queue_at(side, px) } -> std::same_as<std::vector<OrderId>>;
};

}  // namespace tickforge
