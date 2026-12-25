#pragma once
// ObjectPool: fixed-capacity storage for T, handed out as 32-bit indices.
//
// All memory is allocated once, in the constructor. acquire()/release() then only
// push and pop on a free-list stack whose capacity was reserved up front, so they never
// call malloc. That gives three things on the hot path:
//   1. No allocator latency spikes (malloc can take a lock, fault in pages, or call mmap).
//   2. Objects live in one contiguous array, so they share cache lines and TLB pages
//      instead of being scattered across the heap.
//   3. Recently freed slots are reused first (LIFO), and those are likely still in cache.
//
// Why indices instead of pointers? A uint32_t is half the size of a pointer, so a node with
// prev/next links is smaller (more nodes per cache line), and indices stay valid if the
// storage is ever moved or memory-mapped.

#include <cstdint>
#include <limits>
#include <vector>

namespace tickforge {

template <typename T>
class ObjectPool {
  public:
    using Index = std::uint32_t;
    static constexpr Index kNil = std::numeric_limits<Index>::max();

    explicit ObjectPool(Index capacity) : slots_(capacity), free_(capacity) {
        // Fill the free list so that slot 0 is handed out first.
        for (Index i = 0; i < capacity; ++i) free_[i] = capacity - 1 - i;
    }

    // Returns kNil when the pool is exhausted; the caller decides how to reject.
    [[nodiscard]] Index acquire() noexcept {
        if (free_.empty()) return kNil;
        const Index i = free_.back();
        free_.pop_back();
        return i;
    }

    void release(Index i) noexcept { free_.push_back(i); }  // never exceeds reserved capacity

    [[nodiscard]] T& operator[](Index i) noexcept { return slots_[i]; }
    [[nodiscard]] const T& operator[](Index i) const noexcept { return slots_[i]; }

    [[nodiscard]] Index capacity() const noexcept { return static_cast<Index>(slots_.size()); }
    [[nodiscard]] Index in_use() const noexcept {
        return capacity() - static_cast<Index>(free_.size());
    }
    [[nodiscard]] bool full() const noexcept { return free_.empty(); }

  private:
    std::vector<T> slots_;
    std::vector<Index> free_;  // stack of free slot indices; capacity fixed at construction
};

}  // namespace tickforge
