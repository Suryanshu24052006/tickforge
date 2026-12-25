#pragma once
// MapBook: the baseline limit order book, built from standard containers.
//
//   bids_  : std::map<Price, Level, std::greater<>>  -> begin() is the BEST (highest) bid
//   asks_  : std::map<Price, Level, std::less<>>     -> begin() is the BEST (lowest) ask
//   Level  : std::list<Order> in arrival order       -> front() is next to trade (FIFO)
//   index_ : std::unordered_map<OrderId, Locator>    -> O(1) average lookup for cancel/modify
//
// Costs (L = number of price levels on a side, k = orders at a level):
//   best bid/ask  O(1)        (begin() of a red-black tree is cached)
//   add (rests)   O(log L)    map lookup/insert, then list push_back
//   cancel        O(log L)    hash lookup, then map find for the level; list erase is O(1)
//   match         O(fills + levels emptied * log L)
//
// Why it is slow anyway (this is what milestone 2 fixes, and what the perf-stat
// numbers in experiment B should show):
//   * Every map node and every list node is a separate heap allocation -> malloc on the
//     hot path, unpredictable latency, and the nodes end up scattered in memory.
//   * Walking a red-black tree or a linked list is pointer chasing: each step is a
//     dependent load that can miss the cache (~100 ns on a DRAM miss), and the
//     hardware prefetcher cannot guess the next address.
//   * std::unordered_map is node-based too (one allocation per entry, chained buckets).
// It is the right first version: obviously correct, easy to test, and a fair baseline.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "tickforge/types.hpp"

namespace tickforge {

class MapBook {
  public:
    ExecResult add_limit(OrderId id, Side side, Price price, Qty qty, std::vector<Trade>& trades);
    ExecResult add_market(OrderId id, Side side, Qty qty, std::vector<Trade>& trades);
    Qty cancel(OrderId id);
    ExecResult modify(OrderId id, Price new_price, Qty new_qty, std::vector<Trade>& trades);

    [[nodiscard]] std::optional<Price> best_bid() const;
    [[nodiscard]] std::optional<Price> best_ask() const;
    [[nodiscard]] std::vector<LevelView> depth(Side side, std::size_t max_levels) const;
    [[nodiscard]] std::optional<OrderView> find(OrderId id) const;
    [[nodiscard]] std::size_t order_count() const { return index_.size(); }
    [[nodiscard]] std::vector<OrderId> queue_at(Side side, Price price) const;

  private:
    struct Order {
        OrderId id;
        Qty qty;  // open quantity
    };
    struct Level {
        std::list<Order> queue;   // FIFO: front() has time priority
        std::uint64_t total = 0;  // cached sum of queue[i].qty, so depth() is O(levels)
    };
    using BidMap = std::map<Price, Level, std::greater<>>;
    using AskMap = std::map<Price, Level, std::less<>>;
    // Where a resting order lives. std::list iterators stay valid until that element is
    // erased, which is exactly why a list (not a vector) is used for the queue here.
    struct Locator {
        Side side;
        Price price;
        std::list<Order>::iterator it;
    };

    // Calls f(bids_) or f(asks_). The two maps have different types (different
    // comparators), so a generic lambda lets one body of code serve both sides.
    template <typename F>
    decltype(auto) with_side(Side side, F&& f) {
        return side == Side::Buy ? std::forward<F>(f)(bids_) : std::forward<F>(f)(asks_);
    }
    template <typename F>
    decltype(auto) with_side(Side side, F&& f) const {
        return side == Side::Buy ? std::forward<F>(f)(bids_) : std::forward<F>(f)(asks_);
    }

    // Match an incoming order against the side opposite to taker_side.
    // limit == nullopt means a market order (crosses at any price). Returns filled qty.
    Qty match(OrderId taker, Side taker_side, std::optional<Price> limit, Qty qty,
              std::vector<Trade>& trades);
    void rest(OrderId id, Side side, Price price, Qty qty);
    Qty unlink(const Locator& loc);  // remove a resting order; returns its open qty

    BidMap bids_;
    AskMap asks_;
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace tickforge
