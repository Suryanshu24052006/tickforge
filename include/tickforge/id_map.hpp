#pragma once
// OrderIdMap: OrderId -> uint32 slot index, open addressing with linear probing.
//
// Why not std::unordered_map?
//   * unordered_map allocates one node per entry and chains collisions through pointers:
//     a lookup is hash -> bucket -> node -> node..., each a possible cache miss.
//   * Here every slot is 16 bytes in one flat array. A lookup hashes once and then reads
//     consecutive slots; four slots share a 64-byte cache line, and the hardware prefetcher
//     handles sequential reads well.
//   * Capacity is fixed (a power of two, at least 2x the maximum number of live orders), so
//     the map never rehashes on the hot path and the load factor stays <= 0.5, which keeps
//     probe sequences short.
//
// Deletion uses backward-shift (Knuth, TAOCP vol. 3, Algorithm R) instead of tombstones:
// after removing a key, later entries of the same probe run are moved back into the hole.
// Tombstones would make lookups slower over time as cancelled orders pile up.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "tickforge/types.hpp"

namespace tickforge {

class OrderIdMap {
  public:
    using Value = std::uint32_t;
    static constexpr Value kNil = std::numeric_limits<Value>::max();

    explicit OrderIdMap(std::size_t max_entries)
        : slots_(std::bit_ceil(max_entries * 2 < 16 ? std::size_t{16} : max_entries * 2)),
          mask_(slots_.size() - 1) {}

    [[nodiscard]] Value find(OrderId key) const noexcept {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            const Slot& s = slots_[i];
            if (s.value == kNil) return kNil;  // reached an empty slot: not present
            if (s.key == key) return s.value;
        }
    }

    // Returns false if the key is already present. value must not be kNil.
    bool insert(OrderId key, Value value) noexcept {
        std::size_t i = home(key);
        for (; slots_[i].value != kNil; i = (i + 1) & mask_) {
            if (slots_[i].key == key) return false;
        }
        slots_[i] = Slot{key, value};
        ++size_;
        return true;
    }

    bool erase(OrderId key) noexcept {
        std::size_t hole = home(key);
        for (;; hole = (hole + 1) & mask_) {
            if (slots_[hole].value == kNil) return false;
            if (slots_[hole].key == key) break;
        }
        // Backward shift: walk the rest of the run and pull back every entry whose home
        // position is not between the hole and its current position (cyclically).
        for (std::size_t j = (hole + 1) & mask_; slots_[j].value != kNil; j = (j + 1) & mask_) {
            const std::size_t k = home(slots_[j].key);
            const bool k_in_hole_to_j = hole <= j ? (hole < k && k <= j) : (hole < k || k <= j);
            if (!k_in_hole_to_j) {
                slots_[hole] = slots_[j];
                hole = j;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }

  private:
    struct Slot {
        OrderId key = 0;
        Value value = kNil;  // kNil marks an empty slot, so key 0 is still a valid id
    };

    // splitmix64 finalizer: sequential ids (1, 2, 3...) would otherwise fill one
    // contiguous run of slots and turn every probe into a long linear scan.
    [[nodiscard]] std::size_t home(OrderId key) const noexcept {
        std::uint64_t x = key;
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return static_cast<std::size_t>(x) & mask_;
    }

    std::vector<Slot> slots_;
    std::size_t mask_;
    std::size_t size_ = 0;
};

}  // namespace tickforge
