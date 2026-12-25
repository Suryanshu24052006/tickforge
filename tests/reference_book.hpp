#pragma once
// ReferenceBook: a deliberately naive order book used as a test oracle.
//
// It keeps every resting order in one flat vector and, for each fill, scans the whole
// vector for the best counter-order (best price, then lowest arrival sequence number).
// O(n) per fill, but simple enough to check by reading. It shares no code with MapBook,
// so a bug would have to be made twice, in two different ways, to go unnoticed.
// It is in tests/ on purpose: it is not part of the library.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "tickforge/book_concept.hpp"
#include "tickforge/types.hpp"

namespace tickforge::test {

class ReferenceBook {
  public:
    ExecResult add_limit(OrderId id, Side side, Price price, Qty qty, std::vector<Trade>& trades) {
        if (qty == 0) return result(Status::InvalidQty, 0, 0);
        if (price <= 0) return result(Status::InvalidPrice, 0, 0);
        if (locate(id)) return result(Status::DuplicateId, 0, 0);
        const Qty filled = match(id, side, price, qty, trades);
        if (filled < qty) orders_.push_back(Resting{id, side, price, qty - filled, next_seq_++});
        return result(Status::Ok, filled, qty - filled);
    }

    ExecResult add_market(OrderId id, Side side, Qty qty, std::vector<Trade>& trades) {
        if (qty == 0) return result(Status::InvalidQty, 0, 0);
        if (locate(id)) return result(Status::DuplicateId, 0, 0);
        return result(Status::Ok, match(id, side, std::nullopt, qty, trades), 0);
    }

    Qty cancel(OrderId id) {
        const auto i = locate(id);
        if (!i) return 0;
        const Qty q = orders_[*i].qty;
        orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*i));
        return q;
    }

    ExecResult modify(OrderId id, Price new_price, Qty new_qty, std::vector<Trade>& trades) {
        const auto i = locate(id);
        if (!i) return result(Status::UnknownId, 0, 0);
        if (new_qty == 0) {
            cancel(id);
            return result(Status::Ok, 0, 0);
        }
        if (new_price <= 0) return result(Status::InvalidPrice, 0, 0);
        Resting& o = orders_[*i];
        if (new_price == o.price && new_qty <= o.qty) {
            o.qty = new_qty;  // seq unchanged: keeps priority
            return result(Status::Ok, 0, new_qty);
        }
        const Side side = o.side;
        cancel(id);
        return add_limit(id, side, new_price, new_qty, trades);  // new seq: loses priority
    }

    [[nodiscard]] std::optional<Price> best_bid() const { return best(Side::Buy); }
    [[nodiscard]] std::optional<Price> best_ask() const { return best(Side::Sell); }

    [[nodiscard]] std::vector<LevelView> depth(Side side, std::size_t max_levels) const {
        std::map<Price, LevelView> levels;
        for (const Resting& o : orders_) {
            if (o.side != side) continue;
            LevelView& lv = levels.try_emplace(o.price, LevelView{o.price, 0, 0}).first->second;
            lv.qty += o.qty;
            lv.count += 1;
        }
        std::vector<LevelView> out;
        for (const auto& [px, lv] : levels) out.push_back(lv);
        if (side == Side::Buy) std::reverse(out.begin(), out.end());  // best (highest) first
        if (out.size() > max_levels) out.resize(max_levels);
        return out;
    }

    [[nodiscard]] std::optional<OrderView> find(OrderId id) const {
        const auto i = locate(id);
        if (!i) return std::nullopt;
        const Resting& o = orders_[*i];
        return OrderView{o.side, o.price, o.qty};
    }

    [[nodiscard]] std::size_t order_count() const { return orders_.size(); }

    [[nodiscard]] std::vector<OrderId> queue_at(Side side, Price price) const {
        std::vector<const Resting*> at;
        for (const Resting& o : orders_) {
            if (o.side == side && o.price == price) at.push_back(&o);
        }
        std::sort(at.begin(), at.end(),
                  [](const Resting* a, const Resting* b) { return a->seq < b->seq; });
        std::vector<OrderId> out;
        for (const Resting* o : at) out.push_back(o->id);
        return out;
    }

  private:
    struct Resting {
        OrderId id;
        Side side;
        Price price;
        Qty qty;
        std::uint64_t seq;  // arrival order; lower = earlier = higher time priority
    };

    static ExecResult result(Status s, Qty filled, Qty rested) {
        ExecResult r;
        r.status = s;
        r.filled = filled;
        r.rested = rested;
        return r;
    }

    [[nodiscard]] std::optional<std::size_t> locate(OrderId id) const {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].id == id) return i;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<Price> best(Side side) const {
        std::optional<Price> b;
        for (const Resting& o : orders_) {
            if (o.side != side) continue;
            if (!b || (side == Side::Buy ? o.price > *b : o.price < *b)) b = o.price;
        }
        return b;
    }

    // Index of the resting order that should trade next against a taker on taker_side,
    // or nullopt if nothing crosses.
    [[nodiscard]] std::optional<std::size_t> next_maker(Side taker_side,
                                                        std::optional<Price> limit) const {
        std::optional<std::size_t> best_i;
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            const Resting& o = orders_[i];
            if (o.side == taker_side) continue;
            if (limit && (taker_side == Side::Buy ? o.price > *limit : o.price < *limit)) continue;
            if (!best_i) {
                best_i = i;
                continue;
            }
            const Resting& b = orders_[*best_i];
            const bool better_price =
                taker_side == Side::Buy ? o.price < b.price : o.price > b.price;
            if (better_price || (o.price == b.price && o.seq < b.seq)) best_i = i;
        }
        return best_i;
    }

    Qty match(OrderId taker, Side taker_side, std::optional<Price> limit, Qty qty,
              std::vector<Trade>& trades) {
        Qty filled = 0;
        while (filled < qty) {
            const auto i = next_maker(taker_side, limit);
            if (!i) break;
            Resting& m = orders_[*i];
            const Qty fill = std::min(qty - filled, m.qty);
            trades.push_back(Trade{taker, m.id, taker_side, m.price, fill});
            filled += fill;
            m.qty -= fill;
            if (m.qty == 0) orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*i));
        }
        return filled;
    }

    std::vector<Resting> orders_;
    std::uint64_t next_seq_ = 0;
};

static_assert(OrderBook<ReferenceBook>);

}  // namespace tickforge::test
