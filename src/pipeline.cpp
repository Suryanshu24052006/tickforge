#include "tickforge/pipeline.hpp"

#include <thread>

#include "tickforge/cpu.hpp"
#include "tickforge/spsc_queue.hpp"

namespace tickforge {
namespace {

void mix(std::uint64_t& h, std::uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ULL;  // FNV-1a prime
}

// Market-data side: here it only counts and checksums; milestone 6 turns events into
// L2 snapshots and incremental updates.
void publish(PipelineSummary& s, const Event& e) noexcept {
    if (e.kind == EventKind::Ack) {
        ++s.acks;
    } else {
        ++s.trades;
        s.traded_qty += e.qty;
    }
    mix(s.checksum, static_cast<std::uint64_t>(e.kind));
    mix(s.checksum, static_cast<std::uint64_t>(e.status));
    mix(s.checksum, static_cast<std::uint64_t>(e.taker_side));
    mix(s.checksum, e.id);
    mix(s.checksum, e.maker_id);
    mix(s.checksum, static_cast<std::uint64_t>(e.price));
    mix(s.checksum, e.qty);
}

// Applies one request to the book and emits its events: one Trade per fill, then the Ack.
template <typename Emit>
void process(FlatBook& book, const Request& r, std::vector<Trade>& trades, Emit&& emit) {
    trades.clear();
    Event ack;
    ack.kind = EventKind::Ack;
    ack.id = r.id;
    switch (r.kind) {
        case RequestKind::Limit: {
            const ExecResult x = book.add_limit(r.id, r.side, r.price, r.qty, trades);
            ack.status = x.status;
            ack.qty = x.filled;
            break;
        }
        case RequestKind::Market: {
            const ExecResult x = book.add_market(r.id, r.side, r.qty, trades);
            ack.status = x.status;
            ack.qty = x.filled;
            break;
        }
        case RequestKind::Cancel: {
            ack.qty = book.cancel(r.id);
            ack.status = ack.qty > 0 ? Status::Ok : Status::UnknownId;
            break;
        }
        case RequestKind::Modify: {
            const ExecResult x = book.modify(r.id, r.price, r.qty, trades);
            ack.status = x.status;
            ack.qty = x.filled;
            break;
        }
        case RequestKind::Stop:
            return;
    }
    for (const Trade& t : trades) {
        Event e;
        e.kind = EventKind::Trade;
        e.taker_side = t.taker_side;
        e.id = t.taker_id;
        e.maker_id = t.maker_id;
        e.price = t.price;
        e.qty = t.qty;
        emit(e);
    }
    emit(ack);
}

template <typename Q, typename T>
void push_spin(Q& q, const T& v) noexcept {
    while (!q.try_push(v)) cpu_relax();  // queue full: the next stage is behind
}

template <typename Q, typename T>
void pop_spin(Q& q, T& out) noexcept {
    while (!q.try_pop(out)) cpu_relax();  // queue empty: wait for the previous stage
}

}  // namespace

PipelineSummary run_inline(const std::vector<Request>& requests, FlatBook& book) {
    std::vector<Trade> trades;
    trades.reserve(1U << 12);
    PipelineSummary s;
    for (const Request& r : requests) {
        ++s.requests;
        process(book, r, trades, [&s](const Event& e) { publish(s, e); });
    }
    return s;
}

PipelineSummary run_pipeline(const std::vector<Request>& requests, FlatBook& book,
                             const PipelineConfig& cfg) {
    SpscQueue<Request> to_engine(cfg.queue_capacity);
    SpscQueue<Event> to_publisher(cfg.queue_capacity);
    PipelineSummary summary;

    std::thread publisher([&] {
        pin_current_thread(cfg.publisher_cpu);
        Event e;
        for (;;) {
            pop_spin(to_publisher, e);
            if (e.kind == EventKind::Stop) break;
            publish(summary, e);
        }
    });

    std::thread engine([&] {
        pin_current_thread(cfg.engine_cpu);
        std::vector<Trade> trades;
        trades.reserve(1U << 12);
        Request r;
        std::uint64_t n = 0;
        for (;;) {
            pop_spin(to_engine, r);
            if (r.kind == RequestKind::Stop) break;
            ++n;
            process(book, r, trades, [&](const Event& e) { push_spin(to_publisher, e); });
        }
        Event stop;  // kind defaults to Stop
        push_spin(to_publisher, stop);
        summary.requests = n;  // written before Stop is pushed, read after join: no race
    });

    // The calling thread is the gateway.
    pin_current_thread(cfg.gateway_cpu);
    for (const Request& r : requests) push_spin(to_engine, r);
    push_spin(to_engine, Request{});  // kind defaults to Stop

    engine.join();
    publisher.join();
    return summary;
}

}  // namespace tickforge
