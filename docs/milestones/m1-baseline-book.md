# Milestone 1: the baseline book (std::map)

## What it does

| Request | Behaviour |
|---|---|
| `add_limit(id, side, px, qty)` | Matches against the opposite side while `px` crosses, best price first, oldest first within a price. Trades print at the **maker's** price. The remainder rests at `px`, at the back of its level. |
| `add_market(id, side, qty)` | Matches at any price. The remainder is **dropped** (immediate-or-cancel); a market order never rests. |
| `cancel(id)` | Removes the resting order and returns its open quantity (0 if unknown). |
| `modify(id, px, qty)` | `qty == 0` → cancel. Same price and `qty <= open qty` → reduce in place, **keeps** priority. Anything else → cancel/replace, **loses** priority, and may trade if `px` crosses. |

Rejections: zero quantity, non-positive limit price, duplicate id, unknown id on modify.
Not yet handled (on purpose): self-trade prevention, time-in-force other than IOC for
market orders, stop orders, auctions.

## Data structures

```
bids_ : std::map<Price, Level, std::greater<>>   begin() = best bid (highest)
asks_ : std::map<Price, Level, std::less<>>      begin() = best ask (lowest)
Level : std::list<Order> + cached total qty      front() = next to trade
index_: std::unordered_map<OrderId, Locator{side, price, list iterator}>
```

* **Why a sorted map per side?** Matching always needs the best price, and `begin()` of a
  red-black tree is O(1). Inserting a new price is O(log L), L = number of levels.
* **Why a list per level?** Price-time priority means FIFO. A cancel in the middle of the
  queue must be O(1) and must not invalidate the positions of other orders. `std::list`
  iterators stay valid until their own element is erased, so the index can store one.
  A `std::deque` or `std::vector` would invalidate them, or make mid-queue erase O(k).
* **Why a hash map from id to locator?** Cancels and modifies arrive by id. Without the
  index, a cancel would have to search every level.
* **Why cache `total` per level?** L2 market data (milestone 6) publishes the quantity at
  each price; summing the list every time would make depth O(orders) instead of O(levels).
* **Why integer ticks?** Float prices make "same level" depend on rounding.

## Why this is slow (the point of the baseline)

1. **Heap allocation on the hot path.** Every new price level allocates a tree node; every
   order allocates a list node and a hash node. `malloc` is usually fast, but sometimes it
   takes a lock, touches new pages or calls into the kernel, and that shows up in p99.9.
2. **Pointer chasing.** Tree and list nodes are scattered in memory. Each step is a load
   whose address depends on the previous load, so the CPU cannot overlap them and the
   prefetcher cannot predict them. One L3/DRAM miss is roughly 40–100 ns.
3. **Branchy tree walks** (left/right comparisons) are hard to predict.

Milestone 2 replaces all three: a flat array indexed by price tick, intrusive lists inside
pooled order objects, and an open-addressing hash map. Experiment B measures each step.

## How it is tested

* `tests/test_book_scenarios.cpp`: hand-written cases (FIFO, sweeping levels, partial fills,
  every modify rule, rejections), run as a **typed test** against both `MapBook` and
  `ReferenceBook`. Milestone 2 adds `FlatBook` to the type list.
* `tests/test_fuzz.cpp`: a **differential fuzz test**. 100 seeds × 5,000 random requests are
  sent to `MapBook` and to `ReferenceBook`, a deliberately naive book (one vector, linear scan
  for the best maker). After every request: same status, same trades in the same order, same
  best bid/ask and top-5 depth. Independent invariants: never crossed, no trade through the
  taker's limit, and quantity conservation:

  ```
  submitted = 2 × traded + cancelled + dropped + resting
  ```

  (2 × because every trade removes quantity from two orders, the taker and the maker.)

  Prices come from a narrow band (95–105) so that crossing and queueing happen constantly.

## Interface choice: a C++20 concept, not a virtual base class

`include/tickforge/book_concept.hpp` defines `OrderBook`. Code that uses a book is a template,
so calls are resolved at compile time and can be inlined; a virtual call is an indirect branch
and blocks inlining of one-line functions like `best_bid()`. `static_assert(OrderBook<MapBook>)`
checks the contract at compile time.
