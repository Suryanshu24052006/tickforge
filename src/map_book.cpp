#include "tickforge/map_book.hpp"

#include <algorithm>
#include <iterator>

#include "tickforge/book_concept.hpp"

namespace tickforge {

static_assert(OrderBook<MapBook>);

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

// Does a resting level at level_px trade with an incoming order on taker_side?
// A buyer crosses asks priced at or below its limit; a seller crosses bids at or above.
bool crosses(Side taker_side, std::optional<Price> limit, Price level_px) {
    if (!limit) return true;  // market order
    return taker_side == Side::Buy ? level_px <= *limit : level_px >= *limit;
}

}  // namespace

ExecResult MapBook::add_limit(OrderId id, Side side, Price price, Qty qty,
                              std::vector<Trade>& trades) {
    if (qty == 0) return reject(Status::InvalidQty);
    if (price <= 0) return reject(Status::InvalidPrice);
    if (index_.contains(id)) return reject(Status::DuplicateId);

    const Qty filled = match(id, side, price, qty, trades);
    const Qty remaining = qty - filled;
    if (remaining > 0) rest(id, side, price, remaining);
    return ok(filled, remaining);
}

ExecResult MapBook::add_market(OrderId id, Side side, Qty qty, std::vector<Trade>& trades) {
    if (qty == 0) return reject(Status::InvalidQty);
    if (index_.contains(id)) return reject(Status::DuplicateId);
    // Immediate-or-cancel: whatever does not fill now is dropped, never rested.
    return ok(match(id, side, std::nullopt, qty, trades), 0);
}

Qty MapBook::cancel(OrderId id) {
    const auto it = index_.find(id);
    if (it == index_.end()) return 0;
    const Locator loc = it->second;  // copy before erasing the map entry
    index_.erase(it);
    return unlink(loc);
}

ExecResult MapBook::modify(OrderId id, Price new_price, Qty new_qty, std::vector<Trade>& trades) {
    const auto it = index_.find(id);
    if (it == index_.end()) return reject(Status::UnknownId);
    if (new_qty == 0) {
        cancel(id);
        return ok(0, 0);
    }
    if (new_price <= 0) return reject(Status::InvalidPrice);

    const Locator& loc = it->second;
    if (new_price == loc.price && new_qty <= loc.it->qty) {
        // Reduce in place: the order keeps its place in the queue. Shrinking an order
        // cannot hurt anyone behind it, so exchanges allow it without losing priority.
        const Qty reduction = loc.it->qty - new_qty;
        with_side(loc.side, [&](auto& book) { book.find(loc.price)->second.total -= reduction; });
        loc.it->qty = new_qty;
        return ok(0, new_qty);
    }

    // Price change or size increase: cancel/replace. The order goes to the back of the
    // queue at its new price and may trade immediately if that price crosses.
    const Side side = loc.side;  // read before cancel() invalidates loc
    cancel(id);
    return add_limit(id, side, new_price, new_qty, trades);
}

std::optional<Price> MapBook::best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> MapBook::best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::vector<LevelView> MapBook::depth(Side side, std::size_t max_levels) const {
    return with_side(side, [max_levels](const auto& book) {
        std::vector<LevelView> out;
        out.reserve(std::min(max_levels, book.size()));
        for (const auto& [px, lvl] : book) {
            if (out.size() == max_levels) break;
            out.push_back(LevelView{px, lvl.total, static_cast<std::uint32_t>(lvl.queue.size())});
        }
        return out;
    });
}

std::optional<OrderView> MapBook::find(OrderId id) const {
    const auto it = index_.find(id);
    if (it == index_.end()) return std::nullopt;
    const Locator& loc = it->second;
    return OrderView{loc.side, loc.price, loc.it->qty};
}

std::vector<OrderId> MapBook::queue_at(Side side, Price price) const {
    return with_side(side, [price](const auto& book) {
        std::vector<OrderId> out;
        const auto lvl = book.find(price);
        if (lvl == book.end()) return out;
        for (const Order& o : lvl->second.queue) out.push_back(o.id);
        return out;
    });
}

Qty MapBook::match(OrderId taker, Side taker_side, std::optional<Price> limit, Qty qty,
                   std::vector<Trade>& trades) {
    // An incoming buy trades against asks, an incoming sell against bids.
    return with_side(opposite(taker_side), [&](auto& book) -> Qty {
        Qty filled = 0;
        while (filled < qty && !book.empty()) {
            const auto lvl_it = book.begin();  // best opposite price
            const Price px = lvl_it->first;
            if (!crosses(taker_side, limit, px)) break;

            Level& lvl = lvl_it->second;
            while (filled < qty && !lvl.queue.empty()) {
                Order& maker = lvl.queue.front();  // oldest order at this price
                const Qty fill = std::min(qty - filled, maker.qty);
                trades.push_back(Trade{taker, maker.id, taker_side, px, fill});
                maker.qty -= fill;
                lvl.total -= fill;
                filled += fill;
                if (maker.qty == 0) {
                    index_.erase(maker.id);
                    lvl.queue.pop_front();
                }
            }
            if (lvl.queue.empty()) book.erase(lvl_it);
        }
        return filled;
    });
}

void MapBook::rest(OrderId id, Side side, Price price, Qty qty) {
    with_side(side, [&](auto& book) {
        Level& lvl = book[price];  // creates the level if it does not exist
        lvl.queue.push_back(Order{id, qty});
        lvl.total += qty;
        index_.emplace(id, Locator{side, price, std::prev(lvl.queue.end())});
    });
}

Qty MapBook::unlink(const Locator& loc) {
    return with_side(loc.side, [&](auto& book) -> Qty {
        const auto lvl_it = book.find(loc.price);
        Level& lvl = lvl_it->second;
        const Qty q = loc.it->qty;
        lvl.total -= q;
        lvl.queue.erase(loc.it);
        if (lvl.queue.empty()) book.erase(lvl_it);
        return q;
    });
}

}  // namespace tickforge
