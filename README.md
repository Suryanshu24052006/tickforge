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

- **2.0x faster than the `std::map` baseline, with zero heap allocation on the hot path.**
  FlatBook (flat price array, intrusive lists, object pool, open-addressing id map) handles
  a request in a median **71 ns** vs 143 ns for MapBook (1M requests, 1,000 price levels).
  A test replaces global `operator new` with a counter and confirms **0 allocations over
  1,000,000 requests**. [Results and method below](#results).
- **Correctness first.** A differential fuzz test runs **500,000 random orders** against a
  deliberately naive reference book and compares every trade, every price level and every
  queue. It checks invariants independently too: the book is never crossed, no trade goes
  through the taker's limit, and quantity is conserved
  (`submitted = 2·traded + cancelled + dropped + resting`).
- **Tested against itself.** Planted bugs are caught by the fuzz test: a FIFO violation in
  MapBook (seed 0, operation 18) and a stale bitmap bit in FlatBook (seed 0).
- **One contract, many books.** A C++20 `OrderBook` concept defines the behaviour; the same
  typed test suite runs on every implementation, so faster books are proven to behave the same.
- **Zero-cost interface.** Concepts instead of virtual functions: calls resolve at compile
  time and inline.
- **Strict CI.** GCC 14 and Clang 18, with AddressSanitizer + UndefinedBehaviorSanitizer,
  `-Werror` on a wide warning set, clang-format and clang-tidy, on every push.

## Status

| # | Milestone | State |
|---|---|---|
| 1 | Baseline book: `std::map` levels, FIFO queues, order-id index, fuzz test | ✅ [done](docs/milestones/m1-baseline-book.md) |
| 2 | Fast book: flat price array, intrusive lists, object pool, zero allocation on the hot path | ✅ [done](docs/milestones/m2-fast-book.md) |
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

## Architecture

Two books implement the same `OrderBook` concept and pass the same tests.

```mermaid
flowchart LR
    subgraph Flat["FlatBook (milestone 2)"]
        direction TB
        Lv["levels[price - min]: head, tail, total, count"]
        Bm["bitmap: 1 bit per level"]
        Pool["ObjectPool&lt;Node&gt;: 32-byte nodes, prev/next as uint32 indices"]
        Ids["OrderIdMap: open addressing, linear probing"]
        Lv --> Pool
        Ids --> Pool
    end
    subgraph Map["MapBook (milestone 1, baseline)"]
        direction TB
        M["std::map&lt;Price, Level&gt; per side"]
        Q["Level: std::list&lt;Order&gt;"]
        U["std::unordered_map&lt;OrderId, Locator&gt;"]
        M --> Q
        U --> Q
    end
```

| Operation | MapBook | FlatBook |
|---|---|---|
| Best bid / ask | O(1) | O(1) |
| Find a price level | O(log L), pointer chasing | O(1), one subtraction |
| Add (rests) | O(log L) + 1–3 heap allocations | O(1), no allocation |
| Cancel by id | O(log L) | O(1) |
| Next level after best empties | O(1) | O(gap / 64) bitmap scan |
| Memory | proportional to live orders | fixed: price range + capacity |

L = price levels on one side. Design notes:
[milestone 1](docs/milestones/m1-baseline-book.md), [milestone 2](docs/milestones/m2-fast-book.md).

## Results

Throughput, same pre-generated stream of 1,000,000 requests
(50% limit, 5% market, 30% cancel, 15% modify), median of 10 repetitions.
Generated by [`bench/run_book_bench.py`](bench/run_book_bench.py) →
[`bench/results/book_bench.md`](bench/results/book_bench.md).

| Prices | Book | Median ns/request | Requests/s (M) | Speed-up |
|---|---|---:|---:|---:|
| narrow (±10 ticks) | MapBook | 123.7 | 8.1 | 1.00x |
| narrow (±10 ticks) | FlatBook | 72.0 | 13.9 | **1.72x** |
| wide (±500 ticks) | MapBook | 143.2 | 7.0 | 1.00x |
| wide (±500 ticks) | FlatBook | 71.0 | 14.1 | **2.02x** |

Intel Core i5-13450HX, Windows 11, GCC 16.2 `-O3`, Google Benchmark 1.9.1; not core-pinned,
frequency scaling on (coefficient of variation 7–16%).

- MapBook slows down as the tree gets deeper; FlatBook stays flat (72 → 71 ns): O(log L) vs O(1).
- These are **mean costs, not tail latencies.** Per-request percentiles (p99, p99.9, max)
  come in milestone 5, and `perf stat` counter analysis in experiment B on Linux.

## Build and test

Requirements: a C++20 compiler (tested with GCC 14, GCC 16 and Clang 18), CMake 3.25+, Ninja.
GoogleTest and Google Benchmark are fetched automatically.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure

# with AddressSanitizer + UndefinedBehaviorSanitizer (Linux/macOS)
cmake -S . -B build-asan -G Ninja -DTICKFORGE_SANITIZE=address,undefined
cmake --build build-asan && ctest --test-dir build-asan --output-on-failure

# benchmark (use a Release build) and regenerate the results table
cmake -S . -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel
python bench/run_book_bench.py --binary build-rel/bench/book_bench
```

Windows (MinGW GCC 14+, no sanitizers): same commands. Keep the build directory on a short
path (e.g. `-B C:\tfb`), because deep `_deps` paths can exceed the 260-character limit.

## Repository layout

```
include/tickforge/   public headers: core types, OrderBook concept, MapBook, FlatBook,
                     ObjectPool, OrderIdMap, LevelBitmap
src/                 implementations
tests/               scenario tests, reference book, differential fuzz, zero-allocation test
bench/               Google Benchmark harness + script that writes the results table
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
