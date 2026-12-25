#pragma once
// SpscQueue: bounded, lock-free, single-producer / single-consumer ring buffer.
//
// Exactly one thread calls try_push and exactly one (other) thread calls try_pop. With that
// restriction no compare-and-swap is needed: each index has a single writer, so a plain
// atomic store publishes it. (Lamport, "Specifying concurrent program modules", 1983,
// showed this two-index ring buffer is correct for one producer and one consumer.)
//
// ---- Memory ordering: why acquire/release, and why not seq_cst -------------------------
//
//   producer (try_push)                       consumer (try_pop)
//   1. write slot[t]                          3. h = head (own index, relaxed)
//   2. tail.store(t+1, release)  ----------->  4. tail.load(acquire) sees t+1
//                                              5. read slot[h]
//                                              6. head.store(h+1, release)
//   7. head.load(acquire) sees h+1  <---------
//   8. may now overwrite slot[h]
//
// * Release on (2) + acquire on (4): the slot write in (1) happens-before the slot read in
//   (5), so the consumer never sees a half-written message.
// * Release on (6) + acquire on (7): the consumer's read in (5) happens-before the
//   producer's overwrite in (8), so a slot is never reused while still being read.
// * Each thread loads its OWN index relaxed: it is the only writer, so it always sees its
//   own latest value.
// * seq_cst adds a single total order over ALL seq_cst operations on ALL variables. That is
//   only needed when correctness depends on how operations on DIFFERENT variables
//   interleave as seen by several threads (e.g. Dekker/Peterson: "I set my flag, then
//   read yours"). Here every hand-off is one writer -> one reader through one variable, so
//   pairwise happens-before is enough. On x86, a seq_cst store compiles to XCHG (or
//   MOV + MFENCE), which drains the store buffer and costs tens of cycles; a release store
//   is a plain MOV. On ARM, release/acquire map to STLR/LDAR, cheaper than full DMB fences.
//
// ---- Layout: false sharing and cached indices -------------------------------------------
//
// * kPad: the producer's line (tail + its cached copy of head) and the consumer's line
//   (head + its cached copy of tail) are placed on separate cache lines. Without padding
//   they share one 64-byte line, and every push invalidates the consumer's copy of that
//   line and vice versa, even though the threads write different variables
//   (false sharing). The ring of slots is a separate allocation.
// * kCacheIndices: the producer keeps a private copy of head and reloads the shared head
//   only when the ring looks full; the consumer keeps a private copy of tail and reloads
//   it only when the ring looks empty. Most operations then touch only the thread's own
//   cache line, so the line holding the other side's index is not bounced between cores
//   on every message. (Same idea as rigtorp's SPSCQueue and the LMAX Disruptor.)
//
// Both switches exist so the benchmark can measure each one (bench/spsc_bench.cpp).
// Production code uses the default: SpscQueue<T> = padded + cached.
//
// Indices are 64-bit and only ever increase; slot = index & mask. At 10^9 messages/s a
// 64-bit counter wraps after ~584 years, so wrap-around is not handled.

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace tickforge {

// 64 bytes on x86-64 and most ARM cores. (std::hardware_destructive_interference_size
// exists, but GCC warns that its value may change between compiler versions, which would
// silently change struct layouts. Note that Intel's adjacent-line prefetcher fetches lines
// in pairs, which is why some libraries pad to 128 bytes.)
inline constexpr std::size_t kCacheLine = 64;

template <typename T, bool kPad = true, bool kCacheIndices = true>
class SpscQueue {
    static_assert(std::is_trivially_copyable_v<T>,
                  "messages are fixed-size plain data, copied in and out of the ring");
    static constexpr std::size_t kAlign = kPad ? kCacheLine : alignof(std::uint64_t);

  public:
    // capacity must be a power of two, so `index & mask` replaces a division.
    explicit SpscQueue(std::size_t capacity) : slots_(capacity), mask_(capacity - 1) {
        if (capacity < 2 || !std::has_single_bit(capacity)) {
            throw std::invalid_argument("SpscQueue capacity must be a power of two >= 2");
        }
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer thread only. Returns false if the ring is full (nothing is written).
    bool try_push(const T& value) noexcept {
        const std::uint64_t t = prod_.tail.load(std::memory_order_relaxed);
        if (t - head_for_producer() == slots_.size()) {
            if (t - reload_head() == slots_.size()) return false;
        }
        slots_[t & mask_] = value;
        prod_.tail.store(t + 1, std::memory_order_release);  // publish the slot
        return true;
    }

    // Consumer thread only. Returns false if the ring is empty (out is untouched).
    bool try_pop(T& out) noexcept {
        const std::uint64_t h = cons_.head.load(std::memory_order_relaxed);
        if (h == tail_for_consumer()) {
            if (h == reload_tail()) return false;
        }
        out = slots_[h & mask_];
        cons_.head.store(h + 1, std::memory_order_release);  // hand the slot back
        return true;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }

    // Approximate when called while the other thread is running.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::uint64_t h = cons_.head.load(std::memory_order_acquire);
        const std::uint64_t t = prod_.tail.load(std::memory_order_acquire);
        return static_cast<std::size_t>(t - h);
    }

  private:
    // In the uncached variant these simply read the shared index every time.
    std::uint64_t head_for_producer() noexcept {
        if constexpr (kCacheIndices) {
            return prod_.head_cache;
        } else {
            return cons_.head.load(std::memory_order_acquire);
        }
    }
    std::uint64_t reload_head() noexcept {
        const std::uint64_t h = cons_.head.load(std::memory_order_acquire);
        if constexpr (kCacheIndices) prod_.head_cache = h;
        return h;
    }
    std::uint64_t tail_for_consumer() noexcept {
        if constexpr (kCacheIndices) {
            return cons_.tail_cache;
        } else {
            return prod_.tail.load(std::memory_order_acquire);
        }
    }
    std::uint64_t reload_tail() noexcept {
        const std::uint64_t t = prod_.tail.load(std::memory_order_acquire);
        if constexpr (kCacheIndices) cons_.tail_cache = t;
        return t;
    }

    // Written by the producer; read by the consumer (tail only).
    struct alignas(kAlign) ProducerSide {
        std::atomic<std::uint64_t> tail{0};
        std::uint64_t head_cache = 0;  // producer-private
    };
    // Written by the consumer; read by the producer (head only).
    struct alignas(kAlign) ConsumerSide {
        std::atomic<std::uint64_t> head{0};
        std::uint64_t tail_cache = 0;  // consumer-private
    };

    // The vector header (pointer, size) is read-only after construction, so it can share a
    // line with anything; the padding below keeps the hot indices off its line.
    std::vector<T> slots_;
    std::size_t mask_;
    ProducerSide prod_;
    ConsumerSide cons_;
};

}  // namespace tickforge
