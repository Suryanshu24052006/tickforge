# TickForge

[![ci](https://github.com/Suryanshu24052006/tickforge/actions/workflows/ci.yml/badge.svg)](https://github.com/Suryanshu24052006/tickforge/actions/workflows/ci.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)
[![License: MIT](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)

**A limit-order-book matching engine in modern C++, built to measure latency honestly.**

TickForge matches buy and sell orders the way an exchange does: price-time priority, limit,
market, cancel and modify orders. The goal is not only a fast engine but a *measured* one:
every speed-up is justified with tail-latency percentiles and hardware counters, including
the attempts that did not help.

## Highlights

- **Correctness first.** A differential fuzz test runs **500,000 random orders** against a
  deliberately naive reference book and compares every trade, every price level and every
  queue. It checks invariants independently too: the book is never crossed, no trade goes
  through the taker's limit, and quantity is conserved
  (`submitted = 2·traded + cancelled + dropped + resting`).
- **Tested against itself.** A planted FIFO bug (new orders joining the front of the queue)
  is caught by the fuzz test at seed 0, operation 18.
- **One contract, many books.** A C++20 `OrderBook` concept defines the behaviour; the same
  typed test suite runs on every implementation, so faster books are proven to behave the same.
- **Zero-cost interface.** Concepts instead of virtual functions: calls resolve at compile
  time and inline.
- **Strict CI.** GCC 14 and Clang 18, with AddressSanitizer + UndefinedBehaviorSanitizer,
  `-Werror` on a wide warning set, clang-format and clang-tidy, on every push.

## Status

| # | Milestone | State |
|---|---|---|
| 1 | Baseline book: `std::map` levels, FIFO queues, order-id index, fuzz test | ✅ done |
| 2 | Fast book: flat price array, intrusive lists, object pool, zero allocation on the hot path | planned |
| 3 | Lock-free SPSC ring buffer (gateway → engine → market data), acquire/release ordering | planned |
| 4 | Fixed-size binary wire protocol and replay of real market data (LOBSTER, FI-2010) | planned |
| 5 | Latency measurement: TSC timestamps, HDR-style percentiles, core pinning, warmup | planned |
| 6 | Market-data output: L2 snapshots and incremental updates | planned |

Planned research write-ups (numbers will come only from scripts in `bench/`, with the
hardware and method stated):

- **Coordinated omission:** closed-loop vs open-loop load under injected stalls, showing how
  a closed-loop benchmark under-reports p99.9 while the mean barely moves.
- **Data-structure ladder:** `std::map` → flat array → object pool → cache-line padding →
  core pinning, with p50/p99/p99.9/max, throughput and `perf stat` for each step.

## How matching works

| Request | Behaviour |
|---|---|
| Limit | Trades against the best opposite price while it crosses, oldest order first at each price. Trades print at the resting order's price. The rest joins the back of its price level. |
| Market | Trades at any price; whatever does not fill is dropped (immediate-or-cancel). |
| Cancel | Removes the resting order and returns its open quantity. |
| Modify | Reducing size at the same price keeps queue priority. A price change or size increase goes to the back of the queue and may trade immediately. |

## Architecture (milestone 1)

```mermaid
flowchart LR
    Req[order request] --> Book
    subgraph Book[MapBook]
        Bids["bids: std::map&lt;Price, Level, greater&gt;"]
        Asks["asks: std::map&lt;Price, Level, less&gt;"]
        Index["index: unordered_map&lt;OrderId, Locator&gt;"]
    end
    Bids --> L1["Level: std::list&lt;Order&gt; (FIFO) + cached total"]
    Asks --> L2["Level: std::list&lt;Order&gt; (FIFO) + cached total"]
    Book --> Trades[trades]
```

| Operation | Cost | Why |
|---|---|---|
| Best bid / ask | O(1) | `begin()` of a sorted map |
| Add (rests) | O(log L) | map lookup by price, list `push_back` |
| Cancel | O(log L) | hash lookup by id, map find, O(1) list erase via stored iterator |
| Match | O(fills) | pop from the front of the best level |

L = price levels on one side. This baseline is correct but allocates on every order and
chases pointers through tree and list nodes; milestone 2 removes both, and the measured
difference will be reported here. Full reasoning:
[docs/milestones/m1-baseline-book.md](docs/milestones/m1-baseline-book.md).

## Build and test

Requirements: a C++20 compiler (tested with GCC 14, GCC 16 and Clang 18), CMake 3.25+, Ninja.
GoogleTest is fetched automatically.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure

# with AddressSanitizer + UndefinedBehaviorSanitizer (Linux/macOS)
cmake -S . -B build-asan -G Ninja -DTICKFORGE_SANITIZE=address,undefined
cmake --build build-asan && ctest --test-dir build-asan --output-on-failure
```

Windows (MinGW GCC 14+, no sanitizers): same commands. Keep the build directory on a short
path (e.g. `-B C:\tfb`), because deep `_deps` paths can exceed the 260-character limit.

## Repository layout

```
include/tickforge/   public headers: core types, OrderBook concept, books
src/                 implementations
tests/               scenario tests, naive reference book, differential fuzz test
docs/milestones/     one design note per milestone
.github/workflows/   CI: GCC + Clang, sanitizers, clang-format, clang-tidy
```

## References

- M. D. Gould, M. A. Porter, S. Williams, M. McDonald, D. J. Fenn, S. D. Howison,
  "Limit order books", *Quantitative Finance* 13(11), 2013.
- R. Cont, S. Stoikov, R. Talreja, "A stochastic model for order book dynamics",
  *Operations Research* 58(3), 2010.
- M. Avellaneda, S. Stoikov, "High-frequency trading in a limit order book",
  *Quantitative Finance* 8(3), 2008.
- L. Lamport, "Specifying concurrent program modules", *ACM TOPLAS* 5(2), 1983.
- M. M. Michael, M. L. Scott, "Simple, fast, and practical non-blocking and blocking
  concurrent queue algorithms", *PODC* 1996.
- M. Thompson, D. Farley, M. Barker, P. Gee, A. Stewart, "Disruptor: high performance
  alternative to bounded queues for exchanging data between concurrent threads", LMAX, 2011.
- J. Dean, L. A. Barroso, "The tail at scale", *Communications of the ACM* 56(2), 2013.

## License

[MIT](LICENSE)
