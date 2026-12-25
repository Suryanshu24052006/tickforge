# Milestone 2: the fast book (FlatBook)

Same behaviour as `MapBook`: the same `OrderBook` concept, the same typed scenario tests and
the same 500,000-request differential fuzz test. Only the data structures change.

## What changed and why

| Piece | MapBook (M1) | FlatBook (M2) | Why it is faster |
|---|---|---|---|
| Find a price level | `std::map` lookup, O(log L) | `levels[price - min_price]`, O(1) | One subtraction and one load instead of a chain of dependent loads down a red-black tree. |
| Next best level after the best empties | `begin()` of the map | bitmap scan, 64 levels per load + `tzcnt`/`lzcnt` | Empty prices are skipped 64 at a time; the bitmap for 100,000 ticks is 12.5 KB and stays in cache. |
| Queue at a level | `std::list<Order>` (one heap node per order) | intrusive doubly linked list through the order nodes | No separate list node: `prev`/`next` live inside the order, as 32-bit indices. |
| Order storage | heap, scattered | `ObjectPool<Node>`: one array, allocated once | No `malloc`/`free` per order; nodes are contiguous; freed slots are reused LIFO, while still warm in cache. |
| Order-id index | `std::unordered_map` (node per entry, chained) | `OrderIdMap`: open addressing, linear probing, load factor ≤ 0.5 | One flat array, four 16-byte slots per cache line; no allocation; never rehashes. |

### Memory layout

```
Node  (32 bytes, 2 per cache line)        Level (24 bytes)
  OrderId id      8                          uint64 total   8   cached sum of open qty
  Qty     qty     4                          Index  head    4   oldest order: trades first
  Index   prev    4                          Index  tail    4   newest order: appends here
  Index   next    4                          uint32 count   4
  Index   level   4                          (padding)      4
  Side    side    1  (+3 padding)
```

`static_assert(sizeof(Node) == 32)` keeps the layout from drifting silently.

### Why 32-bit indices instead of pointers

Half the size of a pointer, so a node fits in 32 bytes instead of 40+ (two per cache line).
They also stay valid if the pool is moved or placed in shared memory.

### Open addressing details

* Capacity is a power of two at least 2 × `max_orders`, so the load factor stays ≤ 0.5 and
  the probe index is `hash & mask` (no division).
* Hash: the splitmix64 finalizer. Gateways hand out sequential ids; without mixing they
  would land in one contiguous run and every probe would get long.
* Deletion uses **backward shift** (Knuth's Algorithm R): later entries of the probe run
  move back into the hole. Tombstones would pile up as orders are cancelled and slow down
  every lookup.

## Proof, not prose

* **Same behaviour:** FlatBook passes the typed scenario tests and the differential fuzz test
  (500,000 requests, 0 divergences). A planted bug that leaves a stale bitmap bit is caught at
  seed 0.
* **Zero allocation on the hot path:** `tests/test_no_alloc.cpp` replaces global
  `operator new` with a counter and runs 1,000,000 random requests through FlatBook: **0**
  allocations. The same stream on MapBook allocates thousands of times, which shows the counter works.
* **Building blocks** have their own tests: `OrderIdMap` vs `std::unordered_map` over 200,000
  random inserts and erases at high load (long probe runs, wrap-around); `LevelBitmap` vs a
  linear scan, on a size that is not a multiple of 64.

## Results

Produced by `python bench/run_book_bench.py --binary <build>/bench/book_bench`
(full output: [bench/results/book_bench.md](../../bench/results/book_bench.md)).

| Prices | Book | Median ns/request | Requests/s (M) | CV | Speed-up |
|---|---|---:|---:|---:|---:|
| narrow (±10 ticks) | MapBook | 123.7 | 8.1 | 15.8% | 1.00x |
| narrow (±10 ticks) | FlatBook | 72.0 | 13.9 | 6.7% | **1.72x** |
| wide (±500 ticks) | MapBook | 143.2 | 7.0 | 8.5% | 1.00x |
| wide (±500 ticks) | FlatBook | 71.0 | 14.1 | 8.8% | **2.02x** |

Machine: Intel Core i5-13450HX (16 logical CPUs, L2 1.25 MB, L3 20 MB), Windows 11,
GCC 16.2 `-O3`, Google Benchmark 1.9.1. 10 repetitions × 1,000,000 requests, median.

### Reading the numbers honestly

* **These are throughput numbers (mean cost per request), not latency percentiles.** The
  claim that removing `malloc` shrinks the *tail* is not tested yet; milestone 5 adds
  per-request timestamps and p99/p99.9/max.
* **The gain grows with the number of levels** (1.72x → 2.02x). MapBook gets slower as the
  tree deepens (123.7 → 143.2 ns); FlatBook does not care (72.0 → 71.0 ns), because finding a
  level costs the same however many levels exist. This is the expected O(log L) vs O(1) shape.
* **In the narrow case the map is small and hot in cache**, so the gain there mostly comes from
  removing allocation and pointer chasing in the queues and the id index, not from the tree.
  That is a hypothesis: confirming it needs `perf stat` (cache misses, branch misses), which
  this Windows machine cannot run. It is on the list for the WSL2/Linux runs in experiment B.
* **Noise:** the runs were not core-pinned and CPU frequency scaling was on. MapBook's narrow
  case has a coefficient of variation of 15.8%, so treat its exact value as ±15%. The
  speed-up is far larger than the noise.
* **What did not change:** FlatBook's narrow and wide results are equal within noise. A
  bitmap scan over more empty levels costs nothing measurable at this spread.

## Trade-offs (what FlatBook gives up)

* **Fixed price range.** Orders outside `[min_price, max_price]` get `PriceOutOfRange`. Real
  engines size the range per instrument (e.g. the exchange's daily price band) or re-centre it.
* **Memory is O(range + capacity)**, even for a nearly empty book: about 2.4 MB for 100,000
  ticks on each side, plus 32 MB of nodes and 32 MB of id map for 1,048,576 orders.
* **Fixed capacity.** A full pool gives `BookFull`, checked *before* matching so an order is
  never half-processed. Market orders still work because they never rest.
* **Gaps between levels.** After the best level empties, the next one is found in
  O(gap / 64). A two-level bitmap (a summary word per 64 words) would make that O(1) for
  sparse books; it was not needed at these spreads.
