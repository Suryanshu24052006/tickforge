// Unit tests for the milestone 2 building blocks and FlatBook-specific behaviour
// (fixed price range, fixed capacity). Shared order-book behaviour is covered by the
// typed scenario tests and the differential fuzz test.

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "print.hpp"
#include "tickforge/flat_book.hpp"
#include "tickforge/id_map.hpp"
#include "tickforge/level_bitmap.hpp"
#include "tickforge/object_pool.hpp"

namespace tickforge {
namespace {

// ---- ObjectPool --------------------------------------------------------------------------

TEST(ObjectPool, HandsOutEverySlotOnceThenReportsFull) {
    ObjectPool<int> pool(4);
    std::set<std::uint32_t> seen;
    for (int i = 0; i < 4; ++i) seen.insert(pool.acquire());
    EXPECT_EQ(seen, (std::set<std::uint32_t>{0, 1, 2, 3}));
    EXPECT_TRUE(pool.full());
    EXPECT_EQ(pool.acquire(), ObjectPool<int>::kNil);
}

TEST(ObjectPool, ReusesMostRecentlyReleasedSlotFirst) {
    ObjectPool<int> pool(4);
    const auto a = pool.acquire();
    const auto b = pool.acquire();
    pool.release(a);
    pool.release(b);
    EXPECT_EQ(pool.acquire(), b);  // LIFO: b is the most likely to still be in cache
    EXPECT_EQ(pool.in_use(), 1U);
}

// ---- OrderIdMap ---------------------------------------------------------------------------

TEST(OrderIdMap, BasicInsertFindErase) {
    OrderIdMap m(8);
    EXPECT_TRUE(m.insert(0, 10));  // id 0 is a valid key
    EXPECT_TRUE(m.insert(42, 11));
    EXPECT_FALSE(m.insert(42, 12));
    EXPECT_EQ(m.find(0), 10U);
    EXPECT_EQ(m.find(42), 11U);
    EXPECT_EQ(m.find(7), OrderIdMap::kNil);
    EXPECT_TRUE(m.erase(42));
    EXPECT_FALSE(m.erase(42));
    EXPECT_EQ(m.find(42), OrderIdMap::kNil);
    EXPECT_EQ(m.size(), 1U);
}

// Differential test against std::unordered_map. The map is kept nearly at its maximum
// load so that probe runs are long and backward-shift deletion is exercised heavily,
// including runs that wrap around the end of the slot array.
TEST(OrderIdMap, MatchesStdUnorderedMapUnderChurn) {
    constexpr std::size_t kMax = 64;
    OrderIdMap m(kMax);
    std::unordered_map<OrderId, std::uint32_t> ref;
    std::mt19937_64 rng(7);
    for (int step = 0; step < 200'000; ++step) {
        const OrderId key = rng() % 512;
        const bool do_insert = ref.size() < kMax && (rng() & 1U) != 0;
        if (do_insert) {
            const auto v = static_cast<std::uint32_t>(rng() % 1000);
            const bool inserted = ref.emplace(key, v).second;
            ASSERT_EQ(m.insert(key, v), inserted) << "step " << step;
        } else {
            ASSERT_EQ(m.erase(key), ref.erase(key) == 1) << "step " << step;
        }
        ASSERT_EQ(m.size(), ref.size());
        if (step % 97 == 0) {
            for (OrderId k = 0; k < 512; ++k) {
                const auto it = ref.find(k);
                ASSERT_EQ(m.find(k), it == ref.end() ? OrderIdMap::kNil : it->second)
                    << "key " << k << " step " << step;
            }
        }
    }
}

// ---- LevelBitmap --------------------------------------------------------------------------

TEST(LevelBitmap, NextAndPrevMatchLinearScan) {
    constexpr std::uint32_t kN = 300;  // not a multiple of 64: tests the last partial word
    LevelBitmap bm(kN);
    std::vector<bool> ref(kN, false);
    std::mt19937 rng(3);
    for (int step = 0; step < 5'000; ++step) {
        const auto i = static_cast<std::uint32_t>(rng() % kN);
        if ((rng() & 1U) != 0) {
            bm.set(i);
            ref[i] = true;
        } else {
            bm.clear(i);
            ref[i] = false;
        }
        const auto from = static_cast<std::uint32_t>(rng() % kN);
        std::uint32_t want_next = LevelBitmap::kNil;
        for (std::uint32_t j = from; j < kN; ++j) {
            if (ref[j]) {
                want_next = j;
                break;
            }
        }
        std::uint32_t want_prev = LevelBitmap::kNil;
        for (std::uint32_t j = from + 1; j-- > 0;) {
            if (ref[j]) {
                want_prev = j;
                break;
            }
        }
        ASSERT_EQ(bm.next_set(from), want_next) << "from " << from;
        ASSERT_EQ(bm.prev_set(from), want_prev) << "from " << from;
        ASSERT_EQ(bm.test(i), ref[i]);
    }
}

// ---- FlatBook-specific behaviour -----------------------------------------------------------

TEST(FlatBook, RejectsPricesOutsideItsRange) {
    FlatBook book(FlatBookConfig{.min_price = 100, .max_price = 200, .max_orders = 16});
    std::vector<Trade> t;
    EXPECT_EQ(book.add_limit(1, Side::Buy, 99, 1, t).status, Status::PriceOutOfRange);
    EXPECT_EQ(book.add_limit(2, Side::Buy, 201, 1, t).status, Status::PriceOutOfRange);
    EXPECT_EQ(book.add_limit(3, Side::Buy, 100, 1, t).status, Status::Ok);  // edges are valid
    EXPECT_EQ(book.add_limit(4, Side::Sell, 200, 1, t).status, Status::Ok);
    EXPECT_EQ(book.modify(3, 250, 1, t).status, Status::PriceOutOfRange);
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.best_ask(), 200);
    EXPECT_TRUE(book.queue_at(Side::Buy, 5).empty());
}

TEST(FlatBook, BestPriceMovesAcrossWholeRangeWhenLevelsEmpty) {
    FlatBook book(FlatBookConfig{.min_price = 1, .max_price = 1000, .max_orders = 16});
    std::vector<Trade> t;
    book.add_limit(1, Side::Sell, 1000, 1, t);
    book.add_limit(2, Side::Sell, 1, 1, t);
    book.add_limit(3, Side::Buy, 1, 1, t);  // crosses at 1, empties the best ask level
    EXPECT_EQ(book.best_ask(), 1000);       // found by a bitmap scan over 999 empty levels
    EXPECT_FALSE(book.best_bid());
    EXPECT_EQ(book.cancel(1), 1U);
    EXPECT_FALSE(book.best_ask());
}

TEST(FlatBook, FullBookRejectsBeforeMatching) {
    FlatBook book(FlatBookConfig{.min_price = 1, .max_price = 100, .max_orders = 2});
    std::vector<Trade> t;
    EXPECT_EQ(book.add_limit(1, Side::Sell, 50, 5, t).status, Status::Ok);
    EXPECT_EQ(book.add_limit(2, Side::Sell, 51, 5, t).status, Status::Ok);
    // Would fully fill, but the pool is full: rejected without trading (documented).
    EXPECT_EQ(book.add_limit(3, Side::Buy, 50, 5, t).status, Status::BookFull);
    EXPECT_TRUE(t.empty());
    // Market orders never rest, so they are still accepted.
    EXPECT_EQ(book.add_market(4, Side::Buy, 5, t).filled, 5U);
    // The filled order's slot was returned to the pool and can be reused.
    EXPECT_EQ(book.add_limit(5, Side::Buy, 10, 1, t).status, Status::Ok);
    // Modify that re-queues frees its own slot first, so it works on a full book.
    EXPECT_EQ(book.modify(5, 11, 3, t).status, Status::Ok);
}

TEST(FlatBook, ConstructorValidatesConfig) {
    EXPECT_THROW(static_cast<void>(
                     FlatBook(FlatBookConfig{.min_price = 0, .max_price = 10, .max_orders = 1})),
                 std::invalid_argument);
    EXPECT_THROW(static_cast<void>(
                     FlatBook(FlatBookConfig{.min_price = 10, .max_price = 5, .max_orders = 1})),
                 std::invalid_argument);
    EXPECT_THROW(static_cast<void>(
                     FlatBook(FlatBookConfig{.min_price = 1, .max_price = 10, .max_orders = 0})),
                 std::invalid_argument);
}

}  // namespace
}  // namespace tickforge
