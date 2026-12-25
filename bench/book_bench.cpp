// Throughput benchmark: replay the same pre-generated request stream into each book.
//
// What this measures: mean time per request (ns/op) over 1,000,000 requests, i.e.
// throughput. It does NOT measure tail latency: a mean hides the rare slow request.
// Per-request percentiles (p50/p99/p99.9/max), core pinning and TSC timestamps come in
// milestone 5. Treat these numbers as "how much work per request", not "how fast is the
// slowest request".
//
// Method:
//   * The request stream is generated once, before timing, with a fixed seed, so every
//     book processes exactly the same requests and the generator is not timed.
//   * Each iteration builds a fresh book (not timed) and replays the whole stream (timed).
//   * The trade buffer is reserved once and cleared per request, so the benchmark itself
//     does not allocate on the hot path.
//   * Two price distributions:
//       narrow : mid +/- 10 ticks  (few levels, heavy matching, long queues)
//       wide   : mid +/- 500 ticks (many levels: a deeper std::map tree, more cache misses)
//
// Run with bench/run_book_bench.py, which repeats each case and writes the results table.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include "tickforge/flat_book.hpp"
#include "tickforge/map_book.hpp"

namespace tickforge {
namespace {

enum class Kind : std::uint8_t { Limit, Market, Cancel, Modify };

struct Request {
    Kind kind;
    Side side;
    OrderId id;
    Price price;
    Qty qty;
};

constexpr int kRequests = 1'000'000;
constexpr Price kMid = 50'000;

// Mix: 50% limit, 5% market, 30% cancel, 15% modify. Cancels and modifies mostly target
// recent orders, as in real flow, where most cancels hit orders placed moments ago.
std::vector<Request> make_stream(Price half_width, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    const auto uniform = [&rng](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };
    std::vector<Request> out;
    out.reserve(kRequests);
    std::vector<OrderId> live;
    OrderId next_id = 1;
    for (int i = 0; i < kRequests; ++i) {
        const auto k = uniform(0, 99);
        const Side side = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
        const Price px = kMid + uniform(-half_width, half_width);
        const auto qty = static_cast<Qty>(uniform(1, 100));
        if (k < 50 || live.empty()) {
            live.push_back(next_id);
            out.push_back({Kind::Limit, side, next_id++, px, qty});
        } else if (k < 55) {
            out.push_back({Kind::Market, side, next_id++, 0, qty});
        } else {
            const auto n = static_cast<std::int64_t>(live.size());
            const auto pick =
                static_cast<std::size_t>(uniform(std::max<std::int64_t>(0, n - 1000), n - 1));
            out.push_back({k < 85 ? Kind::Cancel : Kind::Modify, side, live[pick], px, qty});
        }
    }
    return out;
}

const std::vector<Request>& stream(int which) {
    static const std::vector<Request> narrow = make_stream(10, 42);
    static const std::vector<Request> wide = make_stream(500, 42);
    return which == 0 ? narrow : wide;
}

template <typename Book>
Book make_book() {
    if constexpr (std::is_same_v<Book, FlatBook>) {
        return FlatBook(
            FlatBookConfig{.min_price = 1, .max_price = 100'000, .max_orders = 1U << 20});
    } else {
        return Book{};
    }
}

template <typename Book>
void BM_Replay(benchmark::State& state) {
    const std::vector<Request>& reqs = stream(static_cast<int>(state.range(0)));
    std::vector<Trade> trades;
    trades.reserve(1 << 16);
    for (auto _ : state) {
        state.PauseTiming();
        Book book = make_book<Book>();
        state.ResumeTiming();
        for (const Request& r : reqs) {
            trades.clear();
            switch (r.kind) {
                case Kind::Limit:
                    book.add_limit(r.id, r.side, r.price, r.qty, trades);
                    break;
                case Kind::Market:
                    book.add_market(r.id, r.side, r.qty, trades);
                    break;
                case Kind::Cancel:
                    benchmark::DoNotOptimize(book.cancel(r.id));
                    break;
                case Kind::Modify:
                    book.modify(r.id, r.price, r.qty, trades);
                    break;
            }
            benchmark::DoNotOptimize(trades.data());
        }
        benchmark::ClobberMemory();
        state.PauseTiming();  // exclude the book's destructor (MapBook frees every node)
        { const Book discard = std::move(book); }
        state.ResumeTiming();
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(reqs.size()));
}

BENCHMARK(BM_Replay<MapBook>)->ArgName("wide")->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_Replay<FlatBook>)->ArgName("wide")->Arg(0)->Arg(1)->Unit(benchmark::kMillisecond);

}  // namespace
}  // namespace tickforge

BENCHMARK_MAIN();
