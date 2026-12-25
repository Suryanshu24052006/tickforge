// Proves the "zero heap allocation on the hot path" claim instead of asserting it in prose.
//
// This file replaces the global operator new/delete for the whole test binary, so it is
// built as its own executable (tickforge_no_alloc_tests). A counter is incremented on every
// allocation; the test runs a long random stream of requests and checks that the counter
// did not move. The same stream on MapBook is expected to allocate, as a sanity check that
// the counter actually works.
//
// Not run under AddressSanitizer: ASan supplies its own allocator, which this would fight.

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <random>
#include <vector>

#include "tickforge/flat_book.hpp"
#include "tickforge/map_book.hpp"

namespace {
std::atomic<std::size_t> g_allocations{0};
}  // namespace

void* operator new(std::size_t n) {
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t /*n*/) noexcept {
    std::free(p);
}

namespace tickforge {
namespace {

// Runs n random requests and returns how many heap allocations happened meanwhile.
template <typename Book>
std::size_t allocations_during(Book& book, int n) {
    std::vector<Trade> trades;
    trades.reserve(4096);  // the caller owns the trade buffer; size it once
    std::mt19937_64 rng(1);
    OrderId next_id = 1;
    const auto rand = [&rng](int lo, int hi) {
        return lo + static_cast<int>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };

    const std::size_t before = g_allocations.load();
    for (int i = 0; i < n; ++i) {
        trades.clear();  // keeps capacity
        const int kind = rand(0, 9);
        const Side side = rand(0, 1) == 0 ? Side::Buy : Side::Sell;
        const Price px = 100 + rand(-10, 10);
        const auto qty = static_cast<Qty>(rand(1, 50));
        if (kind < 5) {
            book.add_limit(next_id++, side, px, qty, trades);
        } else if (kind < 6) {
            book.add_market(next_id++, side, qty, trades);
        } else if (kind < 8) {
            book.cancel(next_id - static_cast<OrderId>(rand(1, 50)));
        } else {
            book.modify(next_id - static_cast<OrderId>(rand(1, 50)), px, qty, trades);
        }
    }
    return g_allocations.load() - before;
}

TEST(NoAlloc, FlatBookHotPathNeverAllocates) {
    FlatBook book;  // all allocation happens here, before the measured window
    EXPECT_EQ(allocations_during(book, 1'000'000), 0U);
}

TEST(NoAlloc, MapBookDoesAllocateSoTheCounterWorks) {
    MapBook book;
    EXPECT_GT(allocations_during(book, 10'000), 1'000U);
}

}  // namespace
}  // namespace tickforge
