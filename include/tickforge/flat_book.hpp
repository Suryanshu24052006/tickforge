#pragma once
// FlatBook: the fast order book. Same behaviour as MapBook (same OrderBook concept, same
// typed tests, same differential fuzz test), different data structures:
//
//   levels      : one array per side, indexed by (price - min_price). Finding a level is
//                 one subtraction and one load: no tree walk, no comparisons.
//   bitmap      : one bit per level, so "next non-empty level" scans 64 prices per load.
//   orders      : an ObjectPool of 32-byte nodes; each level is an INTRUSIVE doubly linked
//                 list threaded through the nodes by 32-bit indices (prev/next live inside
//                 the order itself, so no separate list node is allocated).
//   id index    : OrderIdMap, open addressing, flat array, no per-entry allocation.
//
// All memory is allocated in the constructor. After that, add/cancel/modify/match do not
// call malloc (checked by tests/test_no_alloc.cpp), provided the caller's trade vector
// has enough capacity.
//
// Trade-offs, stated honestly:
//   * The price range is fixed at construction. Orders outside it are rejected with
//     PriceOutOfRange. Real engines size the range per instrument (e.g. around the daily
//     price band) or re-centre it.
//   * Memory is O(range + max_orders) even when the book is nearly empty.
//   * The number of live orders is capped; a full book rejects with BookFull before matching.
//   * Finding the next level after the best one empties costs O(gap / 64).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "tickforge/id_map.hpp"
#include "tickforge/level_bitmap.hpp"
#include "tickforge/object_pool.hpp"
#include "tickforge/types.hpp"

namespace tickforge {

struct FlatBookConfig {
    Price min_price = 1;
    Price max_price = 100'000;
    std::uint32_t max_orders = 1U << 16;
};

class FlatBook {
  public:
    explicit FlatBook(FlatBookConfig cfg = {});

    ExecResult add_limit(OrderId id, Side side, Price price, Qty qty, std::vector<Trade>& trades);
    ExecResult add_market(OrderId id, Side side, Qty qty, std::vector<Trade>& trades);
    Qty cancel(OrderId id);
    ExecResult modify(OrderId id, Price new_price, Qty new_qty, std::vector<Trade>& trades);

    [[nodiscard]] std::optional<Price> best_bid() const;
    [[nodiscard]] std::optional<Price> best_ask() const;
    [[nodiscard]] std::vector<LevelView> depth(Side side, std::size_t max_levels) const;
    [[nodiscard]] std::optional<OrderView> find(OrderId id) const;
    [[nodiscard]] std::size_t order_count() const { return ids_.size(); }
    [[nodiscard]] std::vector<OrderId> queue_at(Side side, Price price) const;

  private:
    using Index = std::uint32_t;
    static constexpr Index kNil = ObjectPool<int>::kNil;

    // 32 bytes: two orders per 64-byte cache line. Field order puts the 8-byte id first so
    // there is no padding in the middle.
    struct Node {
        OrderId id = 0;
        Qty qty = 0;
        Index prev = kNil;
        Index next = kNil;
        Index level = kNil;  // price index (price - min_price)
        Side side = Side::Buy;
    };
    static_assert(sizeof(Node) == 32);

    // 24 bytes. total/count are cached so depth() and market data never walk the queue.
    struct Level {
        std::uint64_t total = 0;
        Index head = kNil;  // oldest order: trades first
        Index tail = kNil;  // newest order: new arrivals are appended here
        std::uint32_t count = 0;
    };

    struct SideBook {
        std::vector<Level> levels;
        LevelBitmap nonempty;
        Index best = kNil;  // index of the best level, kNil if this side is empty
        explicit SideBook(Index n) : levels(n), nonempty(n) {}
    };

    [[nodiscard]] SideBook& side_book(Side s) { return s == Side::Buy ? bids_ : asks_; }
    [[nodiscard]] const SideBook& side_book(Side s) const { return s == Side::Buy ? bids_ : asks_; }
    [[nodiscard]] Price price_of(Index level) const {
        return min_price_ + static_cast<Price>(level);
    }
    [[nodiscard]] bool in_range(Price p) const { return p >= min_price_ && p <= max_price_; }

    Qty match(OrderId taker, Side taker_side, std::optional<Price> limit, Qty qty,
              std::vector<Trade>& trades);
    void rest(OrderId id, Side side, Index level, Qty qty);
    void unlink(Index node);  // remove from its level list; updates best; does not free
    // After the best level of a side empties, move `best` to the next non-empty level.
    void refresh_best(SideBook& sb, Side side, Index emptied);

    Price min_price_;
    Price max_price_;
    SideBook bids_;
    SideBook asks_;
    ObjectPool<Node> pool_;
    OrderIdMap ids_;
};

}  // namespace tickforge
