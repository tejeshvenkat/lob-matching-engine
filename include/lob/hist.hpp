// hist.hpp -- fixed-size logarithmic-bucket latency histogram.
//
// 16 exact buckets for 0..15ns, then 16 linear sub-buckets per power of two
// (HdrHistogram-style): bucket relative error is bounded by 1/16 ~ 6%, which
// is far below run-to-run noise on a desktop. The bucket array is a fixed
// std::array, so record() is a shift, a mask and an increment -- no allocation,
// no branching beyond the small-value test, safe to call on the hot path.
//
// Percentiles are reported as the MIDPOINT of the bucket holding the rank;
// max is tracked exactly.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace lob {

class LatencyHist {
public:
    void record(std::uint64_t ns) noexcept {
        counts_[index(ns)] += 1;
        ++total_;
        if (ns > max_) max_ = ns;
    }

    [[nodiscard]] std::uint64_t count() const noexcept { return total_; }
    [[nodiscard]] std::uint64_t max() const noexcept { return max_; }

    // p in [0,1]: smallest bucket whose cumulative count covers rank p*total.
    [[nodiscard]] std::uint64_t percentile(double p) const noexcept {
        if (total_ == 0) return 0;
        const std::uint64_t rank = static_cast<std::uint64_t>(p * static_cast<double>(total_ - 1)) + 1;
        std::uint64_t cum = 0;
        for (std::size_t i = 0; i < counts_.size(); ++i) {
            cum += counts_[i];
            if (cum >= rank) return midpoint(i);
        }
        return max_;
    }

    void merge(const LatencyHist& o) noexcept {
        for (std::size_t i = 0; i < counts_.size(); ++i) counts_[i] += o.counts_[i];
        total_ += o.total_;
        if (o.max_ > max_) max_ = o.max_;
    }

private:
    // 16 exact + 60 powers-of-two x 16 sub-buckets covers [0, 2^63] ns.
    static constexpr std::size_t kBuckets = 16 + 60 * 16;

    [[nodiscard]] static std::size_t index(std::uint64_t ns) noexcept {
        if (ns < 16) return static_cast<std::size_t>(ns);
        const int msb = 63 - std::countl_zero(ns);
        const std::uint64_t sub = (ns >> (msb - 4)) & 15u;
        std::size_t idx = 16 + static_cast<std::size_t>(msb - 4) * 16 + static_cast<std::size_t>(sub);
        return idx < kBuckets ? idx : kBuckets - 1;
    }

    [[nodiscard]] static std::uint64_t midpoint(std::size_t idx) noexcept {
        if (idx < 16) return idx;
        const int msb = static_cast<int>((idx - 16) / 16) + 4;
        const std::uint64_t sub = (idx - 16) % 16;
        const std::uint64_t lo = (1ull << msb) + (sub << (msb - 4));
        return lo + (msb > 4 ? (1ull << (msb - 5)) : 0u);  // + half a sub-bucket
    }

    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_{0};
    std::uint64_t max_{0};
};

} // namespace lob
