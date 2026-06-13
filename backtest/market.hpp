// market.hpp -- synthetic market-data generator for the backtester.
//
// HONESTY NOTE. The headline backtest in this repo runs on a SYNTHETIC market,
// not a real ITCH tape: a Gaussian mid random walk with Poisson aggressor flow
// at the touch. This is stated plainly in the README. It exists so the
// backtester produces reproducible, seedable numbers without shipping a
// multi-gigabyte data file. The fill model, strategies and metrics are exactly
// the same code that would consume an ITCH-derived MarketStep stream
// (itch_book_builder.hpp can emit one); only the source of the steps differs.
// The synthetic model has no regime changes, no fat tails, and symmetric flow,
// so absolute PnL is not a claim about live profitability -- the comparison
// between strategies on the same path is the meaningful result.
#pragma once

#include "fill_model.hpp"
#include "strategy.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <random>
#include <vector>

namespace lob::bt {

struct MarketConfig {
    std::int64_t minutes = 390;          // one US equities session
    std::int64_t steps_per_minute = 60;  // 1 Hz
    double       start_mid = 10000.0;    // ticks
    double       step_sigma = 1.0;       // per-step mid move stddev (ticks)
    std::int64_t market_half_spread = 5; // market touch = mid +/- this (strategies quote inside)
    std::int64_t depth_at_touch = 50;    // displayed size we queue behind at the touch
    double       trade_intensity = 1.5;  // baseline mean aggressor trades per step per side
    std::int64_t trade_lot = 3;          // shares per aggressor trade
    std::int64_t vol_window = 60;        // rolling window for sigma estimate (steps)
    // Adverse selection: aggressor flow leans in the direction the mid is about
    // to move (informed trading). At 0 the market is a free spread to capture
    // (absurd Sharpe); >0 means our fills tend to precede unfavorable moves --
    // the inventory risk that inventory-aware quoting exists to manage.
    double       adverse = 0.6;
};

// A fully materialized market path plus the per-step MarketState the strategy
// sees. Deterministic in `seed`.
struct Market {
    MarketConfig cfg;
    std::vector<MarketStep>  steps;
    std::vector<MarketState> states;
    std::vector<double>      mid;   // mid per step, for mark-to-market

    [[nodiscard]] std::int64_t total_steps() const {
        return cfg.minutes * cfg.steps_per_minute;
    }
};

inline Market generate_market(const MarketConfig& cfg, std::uint64_t seed) {
    Market m;
    m.cfg = cfg;
    const std::int64_t n = cfg.minutes * cfg.steps_per_minute;
    m.steps.reserve(static_cast<std::size_t>(n));
    m.states.reserve(static_cast<std::size_t>(n));
    m.mid.reserve(static_cast<std::size_t>(n));

    std::mt19937_64 rng(seed);
    std::normal_distribution<double> z(0.0, 1.0);
    std::poisson_distribution<int> trades;
    using pparam = std::poisson_distribution<int>::param_type;

    double mid = cfg.start_mid;
    std::deque<double> window;          // recent mid moves for rolling sigma

    for (std::int64_t t = 0; t < n; ++t) {
        // Latent directional signal for this step: it drives BOTH the move the
        // mid is about to make AND the imbalance of aggressor flow, so fills at
        // the current mid precede a correlated move (adverse selection).
        const double e = z(rng);
        const double move = cfg.step_sigma * e;

        // Rolling per-step volatility estimate over recent moves.
        window.push_back(move);
        if (static_cast<std::int64_t>(window.size()) > cfg.vol_window) window.pop_front();
        double wmean = 0.0;
        for (double d : window) wmean += d;
        wmean /= static_cast<double>(window.size());
        double wvar = 0.0;
        for (double d : window) wvar += (d - wmean) * (d - wmean);
        wvar = window.size() > 1 ? wvar / static_cast<double>(window.size() - 1)
                                 : cfg.step_sigma * cfg.step_sigma;
        const double sigma = std::sqrt(wvar);

        const std::int64_t rmid = static_cast<std::int64_t>(std::llround(mid));
        // Flow leans with the impending move: when e>0 (mid about to rise),
        // buyers lift asks more and sellers hit bids less, so a maker who sells
        // here is filled just before the mid moves up against the short.
        const double buy_lambda  = cfg.trade_intensity * std::exp(cfg.adverse * e);
        const double sell_lambda = cfg.trade_intensity * std::exp(-cfg.adverse * e);

        MarketStep s;
        s.best_bid = Price{rmid - cfg.market_half_spread};
        s.best_ask = Price{rmid + cfg.market_half_spread};
        s.depth_at_touch = Qty{cfg.depth_at_touch};
        s.sell_volume = Qty{trades(rng, pparam(sell_lambda)) * cfg.trade_lot};
        s.buy_volume = Qty{trades(rng, pparam(buy_lambda)) * cfg.trade_lot};
        m.steps.push_back(s);

        MarketState st;
        st.step = t;
        st.total_steps = n;
        st.best_bid = s.best_bid;
        st.best_ask = s.best_ask;
        st.mid = static_cast<double>(rmid);
        st.sigma = sigma;
        st.t_remaining = static_cast<double>(n - t) / static_cast<double>(n);
        m.states.push_back(st);
        m.mid.push_back(static_cast<double>(rmid));

        // Apply the move AFTER this step's quotes/fills are framed at mid_t.
        mid += move;
        if (mid < cfg.start_mid * 0.5) mid = cfg.start_mid * 0.5;  // reflect extreme drifts
        if (mid > cfg.start_mid * 1.5) mid = cfg.start_mid * 1.5;
    }
    return m;
}

} // namespace lob::bt
