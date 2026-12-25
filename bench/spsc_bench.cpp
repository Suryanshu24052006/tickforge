// Queue and pipeline throughput benchmark. Prints one JSON object; bench/run_spsc_bench.py
// runs it and writes bench/results/spsc_bench.md.
//
// Part 1, queue layouts: one producer thread pushes N uint64 values, one consumer thread
// pops them, for each of the four SpscQueue variants (padded or not x cached indices or
// not). Reported: messages per second for the whole transfer.
//
// Part 2, pipeline: the same 1,000,000-request stream through
//   inline   : one thread, book only, no queues
//   pipeline : gateway -> SPSC -> engine (FlatBook) -> SPSC -> publisher, three threads
// Reported: requests per second end to end.
//
// Threads are pinned to the CPUs given with --cpus (producer/gateway, consumer/engine,
// publisher). Google Benchmark is not used here because it times a single thread.
//
// Usage: spsc_bench [--items N] [--reps R] [--cpus a,b,c]

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "tickforge/cpu.hpp"
#include "tickforge/pipeline.hpp"
#include "tickforge/spsc_queue.hpp"

namespace tickforge {
namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    std::uint64_t items = 50'000'000;
    int reps = 7;
    int cpu[3] = {-1, -1, -1};
};

double seconds_since(Clock::time_point t0) {
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

template <bool kPad, bool kCache>
double queue_run(const Options& opt) {
    SpscQueue<std::uint64_t, kPad, kCache> q(1U << 12);
    std::uint64_t sum = 0;
    const auto t0 = Clock::now();
    std::thread consumer([&] {
        pin_current_thread(opt.cpu[1]);
        std::uint64_t v = 0;
        for (std::uint64_t i = 0; i < opt.items;) {
            if (q.try_pop(v)) {
                sum += v;
                ++i;
            } else {
                cpu_relax();
            }
        }
    });
    pin_current_thread(opt.cpu[0]);
    for (std::uint64_t i = 0; i < opt.items; ++i) {
        while (!q.try_push(i)) cpu_relax();
    }
    consumer.join();
    const double s = seconds_since(t0);
    if (sum != opt.items * (opt.items - 1) / 2) std::abort();  // every value arrived once
    return static_cast<double>(opt.items) / s;
}

template <bool kPad, bool kCache>
void queue_case(const Options& opt, const char* name, bool last) {
    std::vector<double> rates;
    queue_run<kPad, kCache>(opt);  // warm-up run, not recorded
    for (int r = 0; r < opt.reps; ++r) rates.push_back(queue_run<kPad, kCache>(opt));
    std::printf(
        "    {\"name\": \"%s\", \"padded\": %s, \"cached\": %s, \"median_msgs_per_s\": %.0f, "
        "\"min\": %.0f, \"max\": %.0f}%s\n",
        name, kPad ? "true" : "false", kCache ? "true" : "false", median(rates),
        *std::min_element(rates.begin(), rates.end()),
        *std::max_element(rates.begin(), rates.end()), last ? "" : ",");
}

std::vector<Request> make_stream(int n) {
    std::mt19937_64 rng(42);
    const auto uniform = [&rng](std::int64_t lo, std::int64_t hi) {
        return lo + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(hi - lo + 1));
    };
    std::vector<Request> out;
    out.reserve(static_cast<std::size_t>(n));
    std::vector<OrderId> live;
    OrderId next = 1;
    for (int i = 0; i < n; ++i) {
        Request r;
        const auto k = uniform(0, 99);
        r.side = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
        r.price = 50'000 + uniform(-500, 500);
        r.qty = static_cast<Qty>(uniform(1, 100));
        if (k < 50 || live.empty()) {
            r.kind = RequestKind::Limit;
            r.id = next++;
            live.push_back(r.id);
        } else if (k < 55) {
            r.kind = RequestKind::Market;
            r.id = next++;
        } else {
            r.kind = k < 85 ? RequestKind::Cancel : RequestKind::Modify;
            const auto sz = static_cast<std::int64_t>(live.size());
            r.id = live[static_cast<std::size_t>(
                uniform(std::max<std::int64_t>(0, sz - 1000), sz - 1))];
        }
        out.push_back(r);
    }
    return out;
}

void pipeline_cases(const Options& opt) {
    const std::vector<Request> reqs = make_stream(1'000'000);
    const FlatBookConfig book{.min_price = 1, .max_price = 100'000, .max_orders = 1U << 20};
    PipelineConfig cfg;
    cfg.gateway_cpu = opt.cpu[0];
    cfg.engine_cpu = opt.cpu[1];
    cfg.publisher_cpu = opt.cpu[2];

    std::vector<double> inline_rates;
    std::vector<double> pipe_rates;
    FlatBook warm(book);
    const PipelineSummary want = run_inline(reqs, warm);  // warm-up + reference result
    for (int r = 0; r < opt.reps; ++r) {
        // Fresh books are built (and their pages touched by the constructor) outside timing.
        FlatBook inline_book(book);
        FlatBook pipeline_book(book);
        pin_current_thread(opt.cpu[1]);  // inline runs on the engine's CPU
        auto t0 = Clock::now();
        const PipelineSummary a = run_inline(reqs, inline_book);
        inline_rates.push_back(static_cast<double>(reqs.size()) / seconds_since(t0));

        t0 = Clock::now();
        const PipelineSummary b = run_pipeline(reqs, pipeline_book, cfg);
        pipe_rates.push_back(static_cast<double>(reqs.size()) / seconds_since(t0));
        if (!(a == want) || !(b == want)) std::abort();  // results must be identical
    }
    std::printf(
        "  \"pipeline\": {\"requests\": %zu, \"inline_median_req_per_s\": %.0f, "
        "\"pipeline_median_req_per_s\": %.0f, \"events\": %llu},\n",
        reqs.size(), median(inline_rates), median(pipe_rates),
        static_cast<unsigned long long>(want.acks + want.trades));
}

}  // namespace
}  // namespace tickforge

int main(int argc, char** argv) {
    tickforge::Options opt;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--items") == 0)
            opt.items = std::strtoull(argv[i + 1], nullptr, 10);
        if (std::strcmp(argv[i], "--reps") == 0) opt.reps = std::atoi(argv[i + 1]);
        if (std::strcmp(argv[i], "--cpus") == 0) {
            std::sscanf(argv[i + 1], "%d,%d,%d", &opt.cpu[0], &opt.cpu[1], &opt.cpu[2]);
        }
    }
    std::printf("{\n  \"items\": %llu, \"reps\": %d, \"cpus\": [%d, %d, %d],\n",
                static_cast<unsigned long long>(opt.items), opt.reps, opt.cpu[0], opt.cpu[1],
                opt.cpu[2]);
    tickforge::pipeline_cases(opt);
    std::printf("  \"queues\": [\n");
    tickforge::queue_case<true, true>(opt, "padded + cached indices", false);
    tickforge::queue_case<true, false>(opt, "padded, no cached indices", false);
    tickforge::queue_case<false, true>(opt, "unpadded + cached indices", false);
    tickforge::queue_case<false, false>(opt, "unpadded, no cached indices", true);
    std::printf("  ]\n}\n");
    return 0;
}
