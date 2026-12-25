#pragma once
// LevelBitmap: one bit per price level, set when the level has resting orders.
//
// When the best level empties, the book must find the next non-empty level. Scanning the
// level array one entry at a time costs one load per empty price. The bitmap checks 64
// prices per load and finds the first set bit with a single instruction (tzcnt/lzcnt via
// std::countr_zero / std::countl_zero). For a 100,000-tick range the bitmap is 12.5 KB,
// small enough to stay in L1/L2 cache.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace tickforge {

class LevelBitmap {
  public:
    using Index = std::uint32_t;
    static constexpr Index kNil = std::numeric_limits<Index>::max();

    explicit LevelBitmap(Index levels) : words_((static_cast<std::size_t>(levels) + 63) / 64) {}

    void set(Index i) noexcept { words_[i >> 6] |= bit(i); }
    void clear(Index i) noexcept { words_[i >> 6] &= ~bit(i); }
    [[nodiscard]] bool test(Index i) const noexcept { return (words_[i >> 6] & bit(i)) != 0; }

    // Lowest set index >= from, or kNil.
    [[nodiscard]] Index next_set(Index from) const noexcept {
        std::size_t w = from >> 6;
        if (w >= words_.size()) return kNil;
        std::uint64_t word = words_[w] & (~std::uint64_t{0} << (from & 63U));
        for (;;) {
            if (word != 0)
                return static_cast<Index>(w * 64 +
                                          static_cast<std::size_t>(std::countr_zero(word)));
            if (++w == words_.size()) return kNil;
            word = words_[w];
        }
    }

    // Highest set index <= from, or kNil.
    [[nodiscard]] Index prev_set(Index from) const noexcept {
        std::size_t w = from >> 6;
        if (w >= words_.size()) {
            w = words_.size() - 1;
            from = static_cast<Index>(w * 64 + 63);
        }
        std::uint64_t word = words_[w] & (~std::uint64_t{0} >> (63U - (from & 63U)));
        for (;;) {
            if (word != 0) {
                return static_cast<Index>(w * 64 + 63 -
                                          static_cast<std::size_t>(std::countl_zero(word)));
            }
            if (w == 0) return kNil;
            word = words_[--w];
        }
    }

  private:
    [[nodiscard]] static std::uint64_t bit(Index i) noexcept {
        return std::uint64_t{1} << (i & 63U);
    }

    std::vector<std::uint64_t> words_;
};

}  // namespace tickforge
