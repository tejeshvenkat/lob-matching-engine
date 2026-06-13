// metrics.hpp -- performance statistics for a market-making backtest.
//
// Inputs are per-minute PnL increments (the change in mark-to-market equity
// over each one-minute bucket) and the inventory sampled at each bucket. From
// those we report total PnL, annualized per-minute Sharpe, max drawdown,
// inventory mean/variance, and fill rate.
//
// Doubles are fine here: this is the analytics layer, downstream of matching,
// and never feeds a price back into the book.
//
// Error bars: a single Sharpe number from one backtest path is nearly
// meaningless, so every Sharpe is reported with a 95% CI from a MOVING-BLOCK
// bootstrap. Per-minute MM PnL is autocorrelated (inventory mean-reverts over
// minutes), so an i.i.d. bootstrap would understate the variance; resampling
// contiguous blocks preserves short-range dependence. Block length defaults to
// ceil(n^{1/3}), the standard optimal rate for block-bootstrap variance
// estimation (Hall, Horowitz & Jing 1995), floored at 2.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace lob::bt {

// US equities regular session: 6.5h * 60 = 390 min/day * 252 days.
inline constexpr double kMinutesPerYear = 390.0 * 252.0;  // 98280

struct CI {
    double lo;
    double hi;
};

[[nodiscard]] inline double mean(const std::vector<double>& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (double v : x) s += v;
    return s / static_cast<double>(x.size());
}

[[nodiscard]] inline double stddev(const std::vector<double>& x, double m) {
    if (x.size() < 2) return 0.0;
    double s = 0.0;
    for (double v : x) s += (v - m) * (v - m);
    return std::sqrt(s / static_cast<double>(x.size() - 1));  // sample stddev
}

// Sharpe of a per-minute return series, annualized by sqrt(minutes/year).
[[nodiscard]] inline double sharpe_annualized(const std::vector<double>& per_min_pnl) {
    const double m = mean(per_min_pnl);
    const double sd = stddev(per_min_pnl, m);
    if (sd == 0.0) return 0.0;
    return (m / sd) * std::sqrt(kMinutesPerYear);
}

// Max peak-to-trough drawdown of the cumulative-PnL (equity) curve, in PnL units.
[[nodiscard]] inline double max_drawdown(const std::vector<double>& per_min_pnl) {
    double equity = 0.0, peak = 0.0, mdd = 0.0;
    for (double r : per_min_pnl) {
        equity += r;
        peak = std::max(peak, equity);
        mdd = std::max(mdd, peak - equity);
    }
    return mdd;
}

[[nodiscard]] inline std::size_t default_block_len(std::size_t n) {
    const std::size_t l = static_cast<std::size_t>(std::ceil(std::cbrt(static_cast<double>(n))));
    return std::max<std::size_t>(2, l);
}

// 95% CI on annualized Sharpe via moving-block bootstrap. Resamples ceil(n/L)
// contiguous blocks of length L (wrapping at the end), recomputes Sharpe on the
// reconstructed series, and returns the 2.5/97.5 percentiles over `resamples`.
[[nodiscard]] inline CI sharpe_ci_bootstrap(const std::vector<double>& per_min_pnl,
                                            std::uint64_t seed = 12345,
                                            int resamples = 2000,
                                            std::size_t block_len = 0) {
    const std::size_t n = per_min_pnl.size();
    if (n < 4) return {0.0, 0.0};
    const std::size_t L = block_len == 0 ? default_block_len(n) : block_len;
    const std::size_t nblocks = (n + L - 1) / L;

    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<std::size_t> start(0, n - 1);
    std::vector<double> sharpes;
    sharpes.reserve(static_cast<std::size_t>(resamples));
    std::vector<double> sample;
    sample.reserve(nblocks * L);

    for (int b = 0; b < resamples; ++b) {
        sample.clear();
        for (std::size_t k = 0; k < nblocks; ++k) {
            const std::size_t s0 = start(rng);
            for (std::size_t j = 0; j < L; ++j)
                sample.push_back(per_min_pnl[(s0 + j) % n]);  // circular block
        }
        sample.resize(n);  // trim to original length
        sharpes.push_back(sharpe_annualized(sample));
    }
    std::sort(sharpes.begin(), sharpes.end());
    auto pct = [&](double p) {
        const double idx = p * static_cast<double>(sharpes.size() - 1);
        const std::size_t lo = static_cast<std::size_t>(idx);
        const std::size_t hi = std::min(lo + 1, sharpes.size() - 1);
        const double frac = idx - static_cast<double>(lo);
        return sharpes[lo] * (1.0 - frac) + sharpes[hi] * frac;
    };
    return {pct(0.025), pct(0.975)};
}

struct Report {
    double total_pnl = 0.0;
    double sharpe = 0.0;
    CI     sharpe_ci{0.0, 0.0};
    double max_drawdown = 0.0;
    double inventory_mean = 0.0;
    double inventory_var = 0.0;
    std::int64_t terminal_inventory = 0;
    double fill_rate = 0.0;        // filled qty / quoted qty
    std::size_t minutes = 0;
    std::size_t block_len = 0;
};

[[nodiscard]] inline Report summarize(const std::vector<double>& per_min_pnl,
                                      const std::vector<double>& inventory,
                                      std::int64_t terminal_inventory,
                                      double quoted_qty, double filled_qty,
                                      std::uint64_t seed = 12345) {
    Report r;
    for (double v : per_min_pnl) r.total_pnl += v;
    r.sharpe = sharpe_annualized(per_min_pnl);
    r.sharpe_ci = sharpe_ci_bootstrap(per_min_pnl, seed);
    r.max_drawdown = max_drawdown(per_min_pnl);
    r.inventory_mean = mean(inventory);
    r.inventory_var = stddev(inventory, r.inventory_mean);
    r.inventory_var *= r.inventory_var;
    r.terminal_inventory = terminal_inventory;
    r.fill_rate = quoted_qty > 0.0 ? filled_qty / quoted_qty : 0.0;
    r.minutes = per_min_pnl.size();
    r.block_len = default_block_len(per_min_pnl.size());
    return r;
}

} // namespace lob::bt
