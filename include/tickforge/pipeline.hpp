#pragma once
// Three-stage pipeline, one thread per stage, connected by two SPSC queues:
//
//   gateway thread --Request--> [SpscQueue] --> engine thread --Event--> [SpscQueue] --> publisher
//   thread (feeds requests)                            (FlatBook matching) (market data out)
//
// Why separate threads? The engine is the serial bottleneck: every request must see the
// book state left by the one before it. Parsing input and publishing output can run in
// parallel with matching, so they are moved off the engine's core. Each queue has exactly
// one producer and one consumer, which is what makes the lock-free SPSC design valid.
//
// run_inline() does the same work on one thread with no queues. The tests check that
// both produce the identical event stream (same checksum); the benchmark measures what the
// hand-off between cores costs.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "tickforge/flat_book.hpp"
#include "tickforge/messages.hpp"

namespace tickforge {

struct PipelineConfig {
    std::size_t queue_capacity = 1U << 16;  // per queue, power of two
    int gateway_cpu = -1;                   // -1: do not pin
    int engine_cpu = -1;
    int publisher_cpu = -1;
};

// What the publisher saw. checksum depends on every field of every event AND their order.
struct PipelineSummary {
    std::uint64_t requests = 0;
    std::uint64_t acks = 0;
    std::uint64_t trades = 0;
    std::uint64_t traded_qty = 0;
    std::uint64_t checksum = 14695981039346656037ULL;  // FNV-1a offset basis

    friend bool operator==(const PipelineSummary&, const PipelineSummary&) = default;
};

// The caller builds the book, so its one-time allocation stays out of any timing and the
// same book type/config is used by both modes. Pass a fresh (empty) book to each call.
PipelineSummary run_inline(const std::vector<Request>& requests, FlatBook& book);
PipelineSummary run_pipeline(const std::vector<Request>& requests, FlatBook& book,
                             const PipelineConfig& cfg);

}  // namespace tickforge
