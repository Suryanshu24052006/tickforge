// SpscQueue and pipeline tests. CI also runs these under ThreadSanitizer, which would
// report a data race if the acquire/release pairs in the queue were too weak (e.g. if the
// tail store were relaxed, the slot write and the consumer's slot read would race).

#include <gtest/gtest.h>

#include <cstdint>
#include <ostream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "tickforge/cpu.hpp"
#include "tickforge/messages.hpp"
#include "tickforge/pipeline.hpp"
#include "tickforge/spsc_queue.hpp"

namespace tickforge {

void PrintTo(const PipelineSummary& s, std::ostream* os) {
    *os << "{requests=" << s.requests << " acks=" << s.acks << " trades=" << s.trades
        << " traded_qty=" << s.traded_qty << " checksum=" << s.checksum << '}';
}

namespace {

// ---- single-threaded behaviour, all four layout variants ---------------------------------

template <typename Q>
class SpscBasic : public ::testing::Test {};

using Variants =
    ::testing::Types<SpscQueue<std::uint64_t, true, true>, SpscQueue<std::uint64_t, true, false>,
                     SpscQueue<std::uint64_t, false, true>, SpscQueue<std::uint64_t, false, false>>;

// Test names like "SpscBasic/padded_cached" instead of ".../0".
struct VariantName {
    template <typename Q>
    static std::string GetName(int i) {
        static const char* const kNames[] = {"padded_cached", "padded_uncached", "unpadded_cached",
                                             "unpadded_uncached"};
        return kNames[i];
    }
};
TYPED_TEST_SUITE(SpscBasic, Variants, VariantName);

TYPED_TEST(SpscBasic, FifoUntilFullThenRejects) {
    TypeParam q(4);
    for (std::uint64_t i = 0; i < 4; ++i) EXPECT_TRUE(q.try_push(i));
    EXPECT_FALSE(q.try_push(99));  // full: exactly `capacity` elements fit
    EXPECT_EQ(q.size_approx(), 4U);
    std::uint64_t v = 0;
    for (std::uint64_t i = 0; i < 4; ++i) {
        ASSERT_TRUE(q.try_pop(v));
        EXPECT_EQ(v, i);
    }
    EXPECT_FALSE(q.try_pop(v));  // empty
}

TYPED_TEST(SpscBasic, WrapsAroundManyTimes) {
    TypeParam q(8);
    std::uint64_t next_push = 0;
    std::uint64_t next_pop = 0;
    std::mt19937 rng(5);
    for (int step = 0; step < 100'000; ++step) {
        if ((rng() & 1U) != 0) {
            if (q.try_push(next_push)) ++next_push;
        } else {
            std::uint64_t v = 0;
            if (q.try_pop(v)) {
                ASSERT_EQ(v, next_pop);
                ++next_pop;
            }
        }
        ASSERT_LE(next_push - next_pop, 8U);
    }
    EXPECT_GT(next_pop, 10'000U);  // the indices went around the 8-slot ring many times
}

TEST(SpscQueue, RejectsCapacityThatIsNotAPowerOfTwo) {
    EXPECT_THROW(SpscQueue<int>(6), std::invalid_argument);
    EXPECT_THROW(SpscQueue<int>(1), std::invalid_argument);
    EXPECT_NO_THROW(SpscQueue<int>(1024));
}

TEST(SpscQueue, PaddedSidesLiveOnDifferentCacheLines) {
    // The padded queue is at least three lines: slots header, producer line, consumer line.
    EXPECT_GE(sizeof(SpscQueue<int, true, true>), 3 * kCacheLine);
    EXPECT_EQ(alignof(SpscQueue<int, true, true>), kCacheLine);
    // The unpadded one packs everything together: the false-sharing case.
    EXPECT_LE(sizeof(SpscQueue<int, false, true>), kCacheLine);
}

// ---- two threads: every value arrives exactly once, in order ------------------------------

template <typename Q>
class SpscThreads : public ::testing::Test {};
TYPED_TEST_SUITE(SpscThreads, Variants, VariantName);

TYPED_TEST(SpscThreads, ProducerConsumerSeeEverythingInOrder) {
    constexpr std::uint64_t kN = 1'000'000;
    TypeParam q(64);  // small ring: forces many full/empty transitions
    std::thread producer([&q] {
        for (std::uint64_t i = 0; i < kN; ++i) {
            while (!q.try_push(i)) cpu_relax();
        }
    });
    std::uint64_t expected = 0;
    std::uint64_t v = 0;
    bool in_order = true;
    while (expected < kN) {
        if (q.try_pop(v)) {
            in_order = in_order && v == expected;
            ++expected;
        } else {
            cpu_relax();
        }
    }
    producer.join();
    EXPECT_TRUE(in_order);
    EXPECT_FALSE(q.try_pop(v));
}

// A message bigger than one word: a torn or stale read would break the invariant b == ~a.
struct Wide {
    std::uint64_t a;
    std::uint64_t b;
    std::uint64_t pad[6];
};

TEST(SpscQueue, MultiWordMessagesAreNeverTorn) {
    constexpr std::uint64_t kN = 300'000;
    SpscQueue<Wide> q(32);
    std::thread producer([&q] {
        for (std::uint64_t i = 0; i < kN; ++i) {
            const Wide w{i, ~i, {i, i, i, i, i, i}};
            while (!q.try_push(w)) cpu_relax();
        }
    });
    Wide w{};
    bool ok = true;
    for (std::uint64_t i = 0; i < kN;) {
        if (!q.try_pop(w)) {
            cpu_relax();
            continue;
        }
        ok = ok && w.a == i && w.b == ~i && w.pad[5] == i;
        ++i;
    }
    producer.join();
    EXPECT_TRUE(ok);
}

// ---- pipeline: three threads must produce exactly what one thread produces ----------------

std::vector<Request> random_requests(int n, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    const auto uniform = [&rng](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };
    std::vector<Request> out;
    OrderId next = 1;
    for (int i = 0; i < n; ++i) {
        Request r;
        const auto k = uniform(0, 99);
        r.side = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
        r.price = 100 + uniform(-10, 10);
        r.qty = static_cast<Qty>(uniform(1, 50));
        if (k < 50) {
            r.kind = RequestKind::Limit;
            r.id = next++;
        } else if (k < 55) {
            r.kind = RequestKind::Market;
            r.id = next++;
        } else {
            r.kind = k < 85 ? RequestKind::Cancel : RequestKind::Modify;
            r.id = next - static_cast<OrderId>(uniform(1, 100));
        }
        out.push_back(r);
    }
    return out;
}

TEST(Pipeline, ThreeThreadsMatchSingleThread) {
    const std::vector<Request> reqs = random_requests(100'000, 11);
    const FlatBookConfig book{.min_price = 1, .max_price = 1000, .max_orders = 1U << 18};
    FlatBook inline_book(book);
    const PipelineSummary want = run_inline(reqs, inline_book);
    // Tiny queues force the stages to block on each other constantly.
    for (const std::size_t cap : {std::size_t{2}, std::size_t{64}, std::size_t{1} << 14}) {
        PipelineConfig cfg;
        cfg.queue_capacity = cap;
        FlatBook pipeline_book(book);
        const PipelineSummary got = run_pipeline(reqs, pipeline_book, cfg);
        EXPECT_EQ(got, want) << "queue capacity " << cap;
    }
    EXPECT_EQ(want.requests, reqs.size());
    EXPECT_EQ(want.acks, reqs.size());  // exactly one ack per request
    EXPECT_GT(want.trades, 0U);
}

}  // namespace
}  // namespace tickforge
