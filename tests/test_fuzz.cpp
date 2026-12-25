// Randomized differential test: MapBook and FlatBook, each vs the naive ReferenceBook.
//
// Each seed drives a random stream of limit / market / cancel / modify requests into
// both books. After every request we check:
//   1. Same status, same filled/rested, same trades (same makers, prices, quantities,
//      in the same order). Price-time priority is therefore checked on every fill.
//   2. Same best bid/ask and same top-of-book depth.
//   3. Invariants that hold for any correct book, independent of the reference:
//        * the book is never crossed:          best_bid < best_ask
//        * quantity is conserved:
//            submitted == 2*traded + cancelled + dropped + resting
//          (each trade consumes qty from TWO orders, the taker and the maker)
//        * every trade price respects the taker's limit.
// Every 64 requests we also compare the full depth of both sides and one FIFO queue.
//
// Prices are drawn from a narrow band (95..105) on purpose: it makes crossing, multi-level
// sweeps and same-level queues frequent. A uniform 1..1'000'000 price would almost never trade.
//
// Reproduce a failure:  ./tickforge_tests --gtest_filter='Fuzz*'  (the seed is in the message).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <random>
#include <vector>

#include "print.hpp"
#include "reference_book.hpp"
#include "tickforge/flat_book.hpp"
#include "tickforge/map_book.hpp"

namespace tickforge {
namespace {

using test::ReferenceBook;

constexpr int kSeeds = 100;
constexpr int kOpsPerSeed = 5'000;
constexpr Price kMid = 100;
constexpr std::size_t kAllLevels = std::numeric_limits<std::size_t>::max();

struct Ledger {
    std::uint64_t submitted = 0;  // qty that entered the book as new or replacement orders
    std::uint64_t traded = 0;     // sum of trade quantities
    std::uint64_t cancelled = 0;  // qty removed by cancel/modify
    std::uint64_t dropped = 0;    // unfilled remainder of market orders
};

template <typename Book>
std::uint64_t resting_qty(const Book& b) {
    std::uint64_t sum = 0;
    for (Side s : {Side::Buy, Side::Sell}) {
        for (const LevelView& l : b.depth(s, kAllLevels)) sum += l.qty;
    }
    return sum;
}

std::uint64_t sum_qty(const std::vector<Trade>& trades) {
    std::uint64_t sum = 0;
    for (const Trade& t : trades) sum += t.qty;
    return sum;
}

template <typename Book>
class Fuzzer {
  public:
    explicit Fuzzer(std::uint64_t seed) : rng_(seed) {}

    // Returns false (after recording a gtest failure) at the first divergence.
    bool step(int op_index) {
        std::vector<Trade> got;
        std::vector<Trade> want;
        ExecResult got_r;
        ExecResult want_r;
        std::optional<Price> taker_limit;  // nullopt: market or no trades possible
        Side taker_side = Side::Buy;

        const int kind = uniform(0, 99);
        if (kind < 45 || ids_.empty()) {  // new limit order
            const OrderId id = next_id_++;
            taker_side = coin() ? Side::Buy : Side::Sell;
            const Price px = kMid + uniform(-5, 5);
            const Qty q = random_qty();
            taker_limit = px;
            got_r = map_.add_limit(id, taker_side, px, q, got);
            want_r = ref_.add_limit(id, taker_side, px, q, want);
            if (got_r.status == Status::Ok) ledger_.submitted += q;
            ids_.push_back(id);
        } else if (kind < 55) {  // market order
            const OrderId id = next_id_++;
            taker_side = coin() ? Side::Buy : Side::Sell;
            const Qty q = random_qty();
            got_r = map_.add_market(id, taker_side, q, got);
            want_r = ref_.add_market(id, taker_side, q, want);
            if (got_r.status == Status::Ok) {
                ledger_.submitted += q;
                ledger_.dropped += q - got_r.filled;
            }
        } else if (kind < 80) {  // cancel (sometimes of a dead or never-seen id)
            const OrderId id = pick_id();
            const Qty got_q = map_.cancel(id);
            const Qty want_q = ref_.cancel(id);
            EXPECT_EQ(got_q, want_q) << "cancel id=" << id;
            if (got_q != want_q) return false;
            ledger_.cancelled += got_q;
        } else {  // modify
            const OrderId id = pick_id();
            const std::optional<OrderView> before = map_.find(id);
            Price px = kMid + uniform(-5, 5);
            if (before && coin()) px = before->price;             // half the time keep the price
            const Qty q = uniform(0, 9) == 0 ? 0 : random_qty();  // 10%: modify to zero
            if (before) taker_side = before->side;
            taker_limit = px;
            got_r = map_.modify(id, px, q, got);
            want_r = ref_.modify(id, px, q, want);
            if (got_r.status == Status::Ok && before) {
                // Treat every successful modify as "cancel old open qty, submit new qty".
                // That accounts correctly for reduce-in-place and for cancel/replace.
                ledger_.cancelled += before->qty;
                ledger_.submitted += q;
            }
        }

        EXPECT_EQ(got_r, want_r) << "op " << op_index;
        EXPECT_EQ(got, want) << "op " << op_index;
        if (got_r != want_r || got != want) return false;

        ledger_.traded += sum_qty(got);
        for (const Trade& t : got) {
            if (!taker_limit) break;
            const bool ok =
                taker_side == Side::Buy ? t.price <= *taker_limit : t.price >= *taker_limit;
            EXPECT_TRUE(ok) << "trade through limit at op " << op_index;
            if (!ok) return false;
        }
        return check_state(op_index, op_index % 64 == 0);
    }

    [[nodiscard]] std::uint64_t traded() const { return ledger_.traded; }

  private:
    bool check_state(int op, bool full) {
        const auto bb = map_.best_bid();
        const auto ba = map_.best_ask();
        EXPECT_EQ(bb, ref_.best_bid()) << "op " << op;
        EXPECT_EQ(ba, ref_.best_ask()) << "op " << op;
        if (bb && ba) {
            EXPECT_LT(*bb, *ba) << "crossed book at op " << op;
        }
        EXPECT_EQ(map_.order_count(), ref_.order_count()) << "op " << op;

        const std::size_t levels = full ? kAllLevels : 5;
        EXPECT_EQ(map_.depth(Side::Buy, levels), ref_.depth(Side::Buy, levels)) << "op " << op;
        EXPECT_EQ(map_.depth(Side::Sell, levels), ref_.depth(Side::Sell, levels)) << "op " << op;

        if (full) {
            const std::uint64_t resting = resting_qty(map_);
            EXPECT_EQ(ledger_.submitted,
                      2 * ledger_.traded + ledger_.cancelled + ledger_.dropped + resting)
                << "quantity not conserved at op " << op;
            const Side s = coin() ? Side::Buy : Side::Sell;
            const Price px = kMid + uniform(-5, 5);
            EXPECT_EQ(map_.queue_at(s, px), ref_.queue_at(s, px)) << "FIFO queue, op " << op;
        }
        return !::testing::Test::HasFailure();
    }

    int uniform(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng_); }
    bool coin() { return uniform(0, 1) == 1; }
    Qty random_qty() { return static_cast<Qty>(uniform(1, 100)); }

    OrderId pick_id() {
        if (uniform(0, 19) == 0) return next_id_ + 1'000'000;  // 5%: an id that never existed
        // Mostly pick among recent ids, which are far more likely to still be resting;
        // otherwise most cancels/modifies would hit long-dead orders and test little.
        const int n = static_cast<int>(ids_.size());
        const int lo = coin() ? std::max(0, n - 200) : 0;
        return ids_[static_cast<std::size_t>(uniform(lo, n - 1))];
    }

    std::mt19937_64 rng_;
    Book map_;  // the book under test
    ReferenceBook ref_;
    Ledger ledger_;
    std::vector<OrderId> ids_;  // every limit id ever submitted (some are dead by now)
    OrderId next_id_ = 1;
};

template <typename Book>
void run_fuzz(const char* name) {
    std::uint64_t total_trades_qty = 0;
    for (int seed = 0; seed < kSeeds; ++seed) {
        SCOPED_TRACE(::testing::Message() << name << " seed=" << seed);
        Fuzzer<Book> f(static_cast<std::uint64_t>(seed));
        for (int op = 0; op < kOpsPerSeed; ++op) {
            if (!f.step(op)) return;  // stop at the first divergence; the trace has the seed
        }
        total_trades_qty += f.traded();
    }
    // Guard against a fuzzer that silently stopped generating trades.
    EXPECT_GT(total_trades_qty, 0U);
    ::testing::Test::RecordProperty("ops", kSeeds * kOpsPerSeed);
    std::printf("[ fuzz ] %s: %d seeds x %d ops = %d ops, traded qty %llu, 0 divergences\n", name,
                kSeeds, kOpsPerSeed, kSeeds * kOpsPerSeed,
                static_cast<unsigned long long>(total_trades_qty));
}

TEST(Fuzz, MapBookMatchesReferenceBook) {
    run_fuzz<MapBook>("MapBook");
}
TEST(Fuzz, FlatBookMatchesReferenceBook) {
    run_fuzz<FlatBook>("FlatBook");
}

}  // namespace
}  // namespace tickforge
