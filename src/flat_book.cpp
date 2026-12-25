#include "tickforge/flat_book.hpp"

#include <algorithm>
#include <stdexcept>

#include "tickforge/book_concept.hpp"

namespace tickforge {

static_assert(OrderBook<FlatBook>);

namespace {

ExecResult reject(Status s) {
    ExecResult r;
    r.status = s;
    return r;
}

ExecResult ok(Qty filled, Qty rested) {
    ExecResult r;
    r.filled = filled;
    r.rested = rested;
    return r;
}

std::uint32_t checked_level_count(const FlatBookConfig& c) {
    if (c.min_price < 1 || c.max_price < c.min_price) {
        throw std::invalid_argument("FlatBook: need 1 <= min_price <= max_price");
    }
    const Price n = c.max_price - c.min_price + 1;
    if (n >= static_cast<Price>(LevelBitmap::kNil)) {
        throw std::invalid_argument("FlatBook: price range too large");
    }
    if (c.max_orders == 0 || c.max_orders == ObjectPool<int>::kNil) {
        throw std::invalid_argument("FlatBook: bad max_orders");
    }
    return static_cast<std::uint32_t>(n);
}

}  // namespace

FlatBook::FlatBook(FlatBookConfig cfg)
    : min_price_(cfg.min_price),
      max_price_(cfg.max_price),
      bids_(checked_level_count(cfg)),
      asks_(checked_level_count(cfg)),
      pool_(cfg.max_orders),
      ids_(cfg.max_orders) {}

ExecResult FlatBook::add_limit(OrderId id, Side side, Price price, Qty qty,
                               std::vector<Trade>& trades) {
    if (qty == 0) return reject(Status::InvalidQty);
    if (price <= 0) return reject(Status::InvalidPrice);
    if (!in_range(price)) return reject(Status::PriceOutOfRange);
    if (ids_.find(id) != OrderIdMap::kNil) return reject(Status::DuplicateId);
    // Checked before matching: rejecting after some fills would leave a half-done order.
    if (pool_.full()) return reject(Status::BookFull);

    const Qty filled = match(id, side, price, qty, trades);
    const Qty remaining = qty - filled;
    if (remaining > 0) rest(id, side, static_cast<Index>(price - min_price_), remaining);
    return ok(filled, remaining);
}

ExecResult FlatBook::add_market(OrderId id, Side side, Qty qty, std::vector<Trade>& trades) {
    if (qty == 0) return reject(Status::InvalidQty);
    if (ids_.find(id) != OrderIdMap::kNil) return reject(Status::DuplicateId);
    return ok(match(id, side, std::nullopt, qty, trades), 0);
}

Qty FlatBook::cancel(OrderId id) {
    const Index ni = ids_.find(id);
    if (ni == OrderIdMap::kNil) return 0;
    const Qty q = pool_[ni].qty;
    ids_.erase(id);
    unlink(ni);
    pool_.release(ni);
    return q;
}

ExecResult FlatBook::modify(OrderId id, Price new_price, Qty new_qty, std::vector<Trade>& trades) {
    const Index ni = ids_.find(id);
    if (ni == OrderIdMap::kNil) return reject(Status::UnknownId);
    if (new_qty == 0) {
        cancel(id);
        return ok(0, 0);
    }
    if (new_price <= 0) return reject(Status::InvalidPrice);
    if (!in_range(new_price)) return reject(Status::PriceOutOfRange);

    Node& n = pool_[ni];
    if (price_of(n.level) == new_price && new_qty <= n.qty) {
        // Reduce in place: keeps queue position.
        side_book(n.side).levels[n.level].total -= n.qty - new_qty;
        n.qty = new_qty;
        return ok(0, new_qty);
    }
    const Side side = n.side;
    cancel(id);  // frees a pool slot, so add_limit cannot fail with BookFull
    return add_limit(id, side, new_price, new_qty, trades);
}

std::optional<Price> FlatBook::best_bid() const {
    if (bids_.best == kNil) return std::nullopt;
    return price_of(bids_.best);
}

std::optional<Price> FlatBook::best_ask() const {
    if (asks_.best == kNil) return std::nullopt;
    return price_of(asks_.best);
}

std::vector<LevelView> FlatBook::depth(Side side, std::size_t max_levels) const {
    const SideBook& sb = side_book(side);
    const auto n_levels = static_cast<Index>(sb.levels.size());
    std::vector<LevelView> out;
    for (Index i = sb.best; i != kNil && out.size() < max_levels;) {
        const Level& lvl = sb.levels[i];
        out.push_back(LevelView{price_of(i), lvl.total, lvl.count});
        if (side == Side::Buy) {
            i = i == 0 ? kNil : sb.nonempty.prev_set(i - 1);
        } else {
            i = i + 1 >= n_levels ? kNil : sb.nonempty.next_set(i + 1);
        }
    }
    return out;
}

std::optional<OrderView> FlatBook::find(OrderId id) const {
    const Index ni = ids_.find(id);
    if (ni == OrderIdMap::kNil) return std::nullopt;
    const Node& n = pool_[ni];
    return OrderView{n.side, price_of(n.level), n.qty};
}

std::vector<OrderId> FlatBook::queue_at(Side side, Price price) const {
    std::vector<OrderId> out;
    if (!in_range(price)) return out;
    const Level& lvl = side_book(side).levels[static_cast<Index>(price - min_price_)];
    for (Index i = lvl.head; i != kNil; i = pool_[i].next) out.push_back(pool_[i].id);
    return out;
}

Qty FlatBook::match(OrderId taker, Side taker_side, std::optional<Price> limit, Qty qty,
                    std::vector<Trade>& trades) {
    const Side maker_side = opposite(taker_side);
    SideBook& sb = side_book(maker_side);
    Qty filled = 0;
    while (filled < qty && sb.best != kNil) {
        const Index li = sb.best;
        const Price px = price_of(li);
        if (limit && (taker_side == Side::Buy ? px > *limit : px < *limit)) break;

        Level& lvl = sb.levels[li];
        while (filled < qty && lvl.head != kNil) {
            const Index ni = lvl.head;
            Node& maker = pool_[ni];
            const Qty fill = std::min(qty - filled, maker.qty);
            trades.push_back(Trade{taker, maker.id, taker_side, px, fill});
            maker.qty -= fill;
            lvl.total -= fill;
            filled += fill;
            if (maker.qty == 0) {  // pop the head of the queue
                ids_.erase(maker.id);
                lvl.head = maker.next;
                if (lvl.head != kNil) {
                    pool_[lvl.head].prev = kNil;
                } else {
                    lvl.tail = kNil;
                }
                --lvl.count;
                pool_.release(ni);
            }
        }
        if (lvl.head == kNil) {
            sb.nonempty.clear(li);
            refresh_best(sb, maker_side, li);
        }
    }
    return filled;
}

void FlatBook::rest(OrderId id, Side side, Index level, Qty qty) {
    SideBook& sb = side_book(side);
    Level& lvl = sb.levels[level];
    const Index ni = pool_.acquire();  // cannot fail: add_limit checked pool_.full()
    pool_[ni] = Node{id, qty, lvl.tail, kNil, level, side};
    if (lvl.tail != kNil) {
        pool_[lvl.tail].next = ni;
    } else {
        lvl.head = ni;
    }
    lvl.tail = ni;
    ++lvl.count;
    lvl.total += qty;
    if (lvl.count == 1) {
        sb.nonempty.set(level);
        const bool better =
            sb.best == kNil || (side == Side::Buy ? level > sb.best : level < sb.best);
        if (better) sb.best = level;
    }
    ids_.insert(id, ni);
}

void FlatBook::unlink(Index ni) {
    const Node& n = pool_[ni];
    SideBook& sb = side_book(n.side);
    Level& lvl = sb.levels[n.level];
    // O(1) removal from the middle of the queue: this is why the list is doubly linked.
    if (n.prev != kNil) {
        pool_[n.prev].next = n.next;
    } else {
        lvl.head = n.next;
    }
    if (n.next != kNil) {
        pool_[n.next].prev = n.prev;
    } else {
        lvl.tail = n.prev;
    }
    --lvl.count;
    lvl.total -= n.qty;
    if (lvl.count == 0) {
        sb.nonempty.clear(n.level);
        if (sb.best == n.level) refresh_best(sb, n.side, n.level);
    }
}

void FlatBook::refresh_best(SideBook& sb, Side side, Index emptied) {
    if (side == Side::Buy) {  // bids: next best is the highest non-empty level below
        sb.best = emptied == 0 ? kNil : sb.nonempty.prev_set(emptied - 1);
    } else {  // asks: next best is the lowest non-empty level above
        const auto n_levels = static_cast<Index>(sb.levels.size());
        sb.best = emptied + 1 >= n_levels ? kNil : sb.nonempty.next_set(emptied + 1);
    }
}

}  // namespace tickforge
