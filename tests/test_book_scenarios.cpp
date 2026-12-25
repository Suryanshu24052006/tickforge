// Hand-written scenarios, run against EVERY book implementation via a typed test.
// FlatBook (milestone 2) passes the same suite unchanged.

#include <gtest/gtest.h>

#include <string>
#include <type_traits>
#include <vector>

#include "print.hpp"
#include "reference_book.hpp"
#include "tickforge/flat_book.hpp"
#include "tickforge/map_book.hpp"

namespace tickforge {
namespace {

using test::ReferenceBook;

template <typename Book>
class BookScenario : public ::testing::Test {
  protected:
    Book book;
    std::vector<Trade> trades;

    ExecResult limit(OrderId id, Side s, Price px, Qty q) {
        return book.add_limit(id, s, px, q, trades);
    }
    ExecResult market(OrderId id, Side s, Qty q) { return book.add_market(id, s, q, trades); }
    ExecResult modify(OrderId id, Price px, Qty q) { return book.modify(id, px, q, trades); }
};

using BookTypes = ::testing::Types<MapBook, FlatBook, ReferenceBook>;

// Readable test names: "BookScenario/MapBook.FifoWithinPriceLevel" instead of ".../0.".
struct BookName {
    template <typename T>
    static std::string GetName(int /*index*/) {
        if constexpr (std::is_same_v<T, MapBook>) return "MapBook";
        if constexpr (std::is_same_v<T, FlatBook>) return "FlatBook";
        return "ReferenceBook";
    }
};
TYPED_TEST_SUITE(BookScenario, BookTypes, BookName);

constexpr Side B = Side::Buy;
constexpr Side S = Side::Sell;

ExecResult res(Qty filled, Qty rested) {
    ExecResult r;
    r.filled = filled;
    r.rested = rested;
    return r;
}

ExecResult rejected(Status s) {
    ExecResult r;
    r.status = s;
    return r;
}

TYPED_TEST(BookScenario, EmptyBook) {
    EXPECT_FALSE(this->book.best_bid());
    EXPECT_FALSE(this->book.best_ask());
    EXPECT_TRUE(this->book.depth(B, 10).empty());
    EXPECT_EQ(this->book.order_count(), 0U);
}

TYPED_TEST(BookScenario, NonCrossingOrdersRest) {
    EXPECT_EQ(this->limit(1, B, 99, 10), res(0, 10));
    EXPECT_EQ(this->limit(2, S, 101, 7), res(0, 7));
    EXPECT_EQ(this->book.best_bid(), 99);
    EXPECT_EQ(this->book.best_ask(), 101);
    EXPECT_TRUE(this->trades.empty());
    EXPECT_EQ(this->book.find(1), (OrderView{B, 99, 10}));
}

TYPED_TEST(BookScenario, TradesAtMakerPrice) {
    this->limit(1, S, 100, 10);
    EXPECT_EQ(this->limit(2, B, 105, 10), res(10, 0));  // willing to pay 105, pays 100
    ASSERT_EQ(this->trades.size(), 1U);
    EXPECT_EQ(this->trades[0], (Trade{2, 1, B, 100, 10}));
    EXPECT_EQ(this->book.order_count(), 0U);
}

TYPED_TEST(BookScenario, PartialFillRestsRemainder) {
    this->limit(1, S, 100, 5);
    EXPECT_EQ(this->limit(2, B, 100, 8), res(5, 3));
    EXPECT_FALSE(this->book.best_ask());
    EXPECT_EQ(this->book.best_bid(), 100);
    EXPECT_EQ(this->book.find(2), (OrderView{B, 100, 3}));
}

TYPED_TEST(BookScenario, FifoWithinPriceLevel) {
    this->limit(1, S, 100, 5);
    this->limit(2, S, 100, 5);
    this->limit(3, S, 100, 5);
    EXPECT_EQ(this->book.queue_at(S, 100), (std::vector<OrderId>{1, 2, 3}));
    this->limit(4, B, 100, 12);
    const std::vector<Trade> want{{4, 1, B, 100, 5}, {4, 2, B, 100, 5}, {4, 3, B, 100, 2}};
    EXPECT_EQ(this->trades, want);
    EXPECT_EQ(this->book.queue_at(S, 100), (std::vector<OrderId>{3}));
    EXPECT_EQ(this->book.find(3), (OrderView{S, 100, 3}));
}

TYPED_TEST(BookScenario, WalksLevelsBestPriceFirst) {
    this->limit(1, S, 102, 1);
    this->limit(2, S, 100, 1);
    this->limit(3, S, 101, 1);
    EXPECT_EQ(this->market(9, B, 10), res(3, 0));
    const std::vector<Trade> want{{9, 2, B, 100, 1}, {9, 3, B, 101, 1}, {9, 1, B, 102, 1}};
    EXPECT_EQ(this->trades, want);
}

TYPED_TEST(BookScenario, SellSideMirrors) {
    this->limit(1, B, 99, 2);
    this->limit(2, B, 100, 2);
    EXPECT_EQ(this->limit(3, S, 99, 3), res(3, 0));
    const std::vector<Trade> want{{3, 2, S, 100, 2}, {3, 1, S, 99, 1}};
    EXPECT_EQ(this->trades, want);
    EXPECT_EQ(this->book.find(1), (OrderView{B, 99, 1}));
}

TYPED_TEST(BookScenario, LimitNeverTradesThroughItsPrice) {
    this->limit(1, S, 100, 5);
    this->limit(2, S, 105, 5);
    EXPECT_EQ(this->limit(3, B, 102, 20), res(5, 15));
    EXPECT_EQ(this->book.best_bid(), 102);
    EXPECT_EQ(this->book.best_ask(), 105);
}

TYPED_TEST(BookScenario, MarketOrderNeverRests) {
    EXPECT_EQ(this->market(1, B, 10), res(0, 0));
    this->limit(2, S, 100, 4);
    EXPECT_EQ(this->market(3, B, 10), res(4, 0));
    EXPECT_EQ(this->book.order_count(), 0U);
    EXPECT_FALSE(this->book.find(3));
}

TYPED_TEST(BookScenario, CancelRemovesOrderAndEmptyLevel) {
    this->limit(1, B, 100, 10);
    this->limit(2, B, 99, 10);
    EXPECT_EQ(this->book.cancel(1), 10U);
    EXPECT_EQ(this->book.best_bid(), 99);
    EXPECT_EQ(this->book.cancel(1), 0U);   // already gone
    EXPECT_EQ(this->book.cancel(42), 0U);  // never existed
    EXPECT_EQ(this->book.depth(B, 10), (std::vector<LevelView>{{99, 10, 1}}));
}

TYPED_TEST(BookScenario, RejectsInvalidRequests) {
    EXPECT_EQ(this->limit(1, B, 100, 0), rejected(Status::InvalidQty));
    EXPECT_EQ(this->limit(1, B, 0, 5), rejected(Status::InvalidPrice));
    EXPECT_EQ(this->limit(1, B, -3, 5), rejected(Status::InvalidPrice));
    this->limit(1, B, 100, 5);
    EXPECT_EQ(this->limit(1, S, 200, 5), rejected(Status::DuplicateId));
    EXPECT_EQ(this->market(1, S, 5), rejected(Status::DuplicateId));
    EXPECT_EQ(this->market(2, S, 0), rejected(Status::InvalidQty));
    EXPECT_EQ(this->modify(7, 100, 5), rejected(Status::UnknownId));
    EXPECT_EQ(this->modify(1, 0, 5), rejected(Status::InvalidPrice));
    EXPECT_EQ(this->book.order_count(), 1U);
    EXPECT_TRUE(this->trades.empty());
}

TYPED_TEST(BookScenario, ModifyReduceKeepsPriority) {
    this->limit(1, B, 100, 10);
    this->limit(2, B, 100, 10);
    EXPECT_EQ(this->modify(1, 100, 4), res(0, 4));
    EXPECT_EQ(this->book.queue_at(B, 100), (std::vector<OrderId>{1, 2}));
    EXPECT_EQ(this->book.depth(B, 1), (std::vector<LevelView>{{100, 14, 2}}));
    this->limit(3, S, 100, 6);
    const std::vector<Trade> want{{3, 1, S, 100, 4}, {3, 2, S, 100, 2}};
    EXPECT_EQ(this->trades, want);
}

TYPED_TEST(BookScenario, ModifyIncreaseLosesPriority) {
    this->limit(1, B, 100, 10);
    this->limit(2, B, 100, 10);
    EXPECT_EQ(this->modify(1, 100, 15), res(0, 15));
    EXPECT_EQ(this->book.queue_at(B, 100), (std::vector<OrderId>{2, 1}));
}

TYPED_TEST(BookScenario, ModifyPriceCanCrossAndTrade) {
    this->limit(9, S, 101, 5);
    this->limit(1, B, 100, 10);
    EXPECT_EQ(this->modify(1, 101, 10), res(5, 5));
    EXPECT_EQ(this->trades, (std::vector<Trade>{{1, 9, B, 101, 5}}));
    EXPECT_EQ(this->book.find(1), (OrderView{B, 101, 5}));
}

TYPED_TEST(BookScenario, ModifyToZeroCancels) {
    this->limit(1, S, 100, 10);
    EXPECT_EQ(this->modify(1, 100, 0), res(0, 0));
    EXPECT_EQ(this->book.order_count(), 0U);
    EXPECT_FALSE(this->book.best_ask());
}

}  // namespace
}  // namespace tickforge
