// book_side.hpp -- one side of the book: contiguous price ladder + bitmap.
//
// Layout
// ------
// PriceLevel slots live in one contiguous array indexed by (price - base):
// finding a level is one subtraction, not a tree walk. A hierarchical bitmap
// (64-ary tree of uint64_t words, 3 levels deep for a 2^18-tick band) marks
// which slots are non-empty; the best price is found by descending the tree
// with std::countr_zero / countl_zero -- a fixed 3 loads + 3 bit-scans, which
// is the "O(1)-ish" the README claims. On top of that the side caches the best
// index so the common case (best unchanged) is a single comparison.
//
// The band is a deliberate trade: 2^18 penny ticks = a $2,621 price window per
// instrument for 10 MB of slots per side. Prices outside the band are rejected
// at the API boundary (RejectReason::OutOfBand) -- the replay tool counts them
// rather than silently mispricing.
#pragma once

#include "price_level.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lob {

class HierBitmap {
public:
    explicit HierBitmap(std::size_t nbits) {
        std::size_t n = (nbits + 63) / 64;
        for (;;) {
            levels_.emplace_back(n, 0ull);
            if (n == 1) break;
            n = (n + 63) / 64;
        }
    }

    void set(std::size_t i) noexcept {
        // A parent bit is the OR of its 64 children: setting a child always
        // justifies setting every ancestor.
        for (auto& words : levels_) {
            words[i >> 6] |= (1ull << (i & 63));
            i >>= 6;
        }
    }

    void clear(std::size_t i) noexcept {
        for (auto& words : levels_) {
            std::uint64_t& w = words[i >> 6];
            w &= ~(1ull << (i & 63));
            if (w != 0) return;  // siblings still justify the ancestors
            i >>= 6;
        }
    }

    [[nodiscard]] bool test(std::size_t i) const noexcept {
        return (levels_[0][i >> 6] >> (i & 63)) & 1u;
    }

    // Index of the lowest/highest set bit, -1 if the side is empty.
    [[nodiscard]] std::ptrdiff_t lowest() const noexcept {
        const std::uint64_t root = levels_.back()[0];
        if (root == 0) return -1;
        std::size_t idx = static_cast<std::size_t>(std::countr_zero(root));
        for (std::size_t k = levels_.size() - 1; k-- > 0;)
            idx = (idx << 6) + static_cast<std::size_t>(std::countr_zero(levels_[k][idx]));
        return static_cast<std::ptrdiff_t>(idx);
    }

    [[nodiscard]] std::ptrdiff_t highest() const noexcept {
        const std::uint64_t root = levels_.back()[0];
        if (root == 0) return -1;
        std::size_t idx = static_cast<std::size_t>(63 - std::countl_zero(root));
        for (std::size_t k = levels_.size() - 1; k-- > 0;)
            idx = (idx << 6) + static_cast<std::size_t>(63 - std::countl_zero(levels_[k][idx]));
        return static_cast<std::ptrdiff_t>(idx);
    }

private:
    std::vector<std::vector<std::uint64_t>> levels_;  // [0] = leaves ... back() = root
};

class BookSide {
public:
    BookSide(Side side, Price base, std::size_t band)
        : side_(side), base_(base), band_(band), levels_(band), bitmap_(band) {}

    [[nodiscard]] bool in_band(Price p) const noexcept {
        const std::int64_t off = p.v - base_.v;
        return off >= 0 && static_cast<std::uint64_t>(off) < band_;
    }

    // Precondition: in_band(o->price) -- OrderBook validates at the boundary.
    void insert(Order* o) noexcept {
        const std::size_t idx = index(o->price);
        PriceLevel& lvl = levels_[idx];
        if (lvl.empty()) {
            lvl.price = o->price;
            bitmap_.set(idx);
            const std::ptrdiff_t s = static_cast<std::ptrdiff_t>(idx);
            if (best_ < 0 || (side_ == Side::Bid ? s > best_ : s < best_)) best_ = s;
        }
        lvl.push_back(o);
        ++order_count_;
        total_qty_ += o->qty;
    }

    void erase(Order* o) noexcept {
        PriceLevel* lvl = o->level;
        const std::size_t idx = index(lvl->price);
        --order_count_;
        total_qty_ -= o->qty;
        lvl->erase(o);
        if (lvl->empty()) {
            bitmap_.clear(idx);
            if (static_cast<std::ptrdiff_t>(idx) == best_)
                best_ = side_ == Side::Bid ? bitmap_.highest() : bitmap_.lowest();
        }
    }

    void reduce(Order* o, Qty by) noexcept {
        o->level->reduce(o, by);
        total_qty_ -= by;
    }

    [[nodiscard]] PriceLevel* best() noexcept {
        return best_ < 0 ? nullptr : &levels_[static_cast<std::size_t>(best_)];
    }
    [[nodiscard]] const PriceLevel* best() const noexcept {
        return best_ < 0 ? nullptr : &levels_[static_cast<std::size_t>(best_)];
    }

    [[nodiscard]] const PriceLevel* level_at(Price p) const noexcept {
        if (!in_band(p)) return nullptr;
        const PriceLevel& lvl = levels_[index(p)];
        return lvl.empty() ? nullptr : &lvl;
    }

    [[nodiscard]] Side side() const noexcept { return side_; }
    [[nodiscard]] bool empty() const noexcept { return best_ < 0; }
    [[nodiscard]] std::int64_t order_count() const noexcept { return order_count_; }
    [[nodiscard]] Qty total_qty() const noexcept { return total_qty_; }
    [[nodiscard]] bool bitmap_test(std::size_t i) const noexcept { return bitmap_.test(i); }
    [[nodiscard]] std::size_t band() const noexcept { return band_; }
    [[nodiscard]] Price base() const noexcept { return base_; }

    // Cold-path iteration, best level first (tests, depth snapshots, hashing).
    // A plain bitmap scan: simpler than a hierarchical successor query and not
    // on the matching path.
    template <class F>
    void for_each_level(F&& f) const {
        if (best_ < 0) return;
        if (side_ == Side::Bid) {
            for (std::ptrdiff_t i = best_; i >= 0; --i)
                if (bitmap_.test(static_cast<std::size_t>(i)))
                    f(levels_[static_cast<std::size_t>(i)]);
        } else {
            for (std::size_t i = static_cast<std::size_t>(best_); i < band_; ++i)
                if (bitmap_.test(i))
                    f(levels_[i]);
        }
    }

private:
    [[nodiscard]] std::size_t index(Price p) const noexcept {
        return static_cast<std::size_t>(p.v - base_.v);
    }

    Side         side_;
    Price        base_;
    std::size_t  band_;
    std::vector<PriceLevel> levels_;
    HierBitmap   bitmap_;
    std::ptrdiff_t best_{-1};      // cached index of the best non-empty level
    std::int64_t order_count_{0};
    Qty          total_qty_{};
};

} // namespace lob
