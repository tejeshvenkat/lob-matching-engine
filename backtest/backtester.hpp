// backtester.hpp -- run a strategy over a market path and score it.
//
// The loop is deliberately small and mechanical: at each step ask the strategy
// for quotes, run them through the queue-position fill model, and book the
// fills into a cash/inventory ledger. Mark-to-market equity is sampled at every
// one-minute boundary to form the per-minute PnL series that metrics.hpp turns
// into a Sharpe-with-CI report.
//
// PnL accounting (integer ticks * shares, kept as double for the equity curve):
//   buy  q @ p : cash -= q*p, inventory += q
//   sell q @ p : cash += q*p, inventory -= q
//   equity_t   = cash + inventory * mid_t
// so equity captures both realized spread and unrealized inventory P&L at the
// prevailing mid.
#pragma once

#include "fill_model.hpp"
#include "market.hpp"
#include "metrics.hpp"
#include "strategy.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>   // std::llabs (libstdc++/libc++ do not pull it via <cmath>)
#include <vector>

namespace lob::bt {

struct BacktestResult {
    Report report;
    std::int64_t terminal_inventory = 0;
    double       total_pnl = 0.0;
    // The objective used by the Sobol sweep (M8): annualized Sharpe penalized by
    // terminal inventory risk, so a strategy cannot buy Sharpe by ending the day
    // on a large directional position.
    double objective = 0.0;
};

// with_ci=false skips the (expensive) bootstrap CI -- used by the parameter
// sweep, which evaluates the objective thousands of times and only needs Sharpe.
inline BacktestResult run_backtest(Strategy& strat, const Market& mkt,
                                   double inventory_penalty = 0.01,
                                   std::uint64_t boot_seed = 12345,
                                   bool with_ci = true) {
    QueuePositionFillModel fills;
    double cash = 0.0;
    std::int64_t inventory = 0;
    double quoted_qty = 0.0, filled_qty = 0.0;

    const std::int64_t spm = mkt.cfg.steps_per_minute;
    std::vector<double> per_min_pnl;
    std::vector<double> inv_series;
    per_min_pnl.reserve(static_cast<std::size_t>(mkt.cfg.minutes));
    inv_series.reserve(static_cast<std::size_t>(mkt.cfg.minutes));
    double last_equity = 0.0;

    const std::int64_t n = mkt.total_steps();
    for (std::int64_t t = 0; t < n; ++t) {
        const Quote q = strat.quote(mkt.states[static_cast<std::size_t>(t)], inventory);
        quoted_qty += static_cast<double>((q.bid ? q.bid_qty.v : 0) + (q.ask ? q.ask_qty.v : 0));

        const StepFills f = fills.apply(q, mkt.steps[static_cast<std::size_t>(t)]);
        if (f.bought.v > 0) {
            cash -= static_cast<double>(f.bought.v) * static_cast<double>(f.bid_px.v);
            inventory += f.bought.v;
            filled_qty += static_cast<double>(f.bought.v);
        }
        if (f.sold.v > 0) {
            cash += static_cast<double>(f.sold.v) * static_cast<double>(f.ask_px.v);
            inventory -= f.sold.v;
            filled_qty += static_cast<double>(f.sold.v);
        }

        // One-minute boundary: snapshot mark-to-market equity and inventory.
        if ((t + 1) % spm == 0) {
            const double equity = cash + static_cast<double>(inventory) * mkt.mid[static_cast<std::size_t>(t)];
            per_min_pnl.push_back(equity - last_equity);
            last_equity = equity;
            inv_series.push_back(static_cast<double>(inventory));
        }
    }

    BacktestResult res;
    if (with_ci) {
        res.report = summarize(per_min_pnl, inv_series, inventory, quoted_qty, filled_qty, boot_seed);
    } else {
        // Lightweight: Sharpe + inventory only, no bootstrap resampling.
        res.report.total_pnl = 0.0;
        for (double v : per_min_pnl) res.report.total_pnl += v;
        res.report.sharpe = sharpe_annualized(per_min_pnl);
        res.report.inventory_mean = mean(inv_series);
        res.report.minutes = per_min_pnl.size();
    }
    res.terminal_inventory = inventory;
    res.total_pnl = res.report.total_pnl;
    res.objective = res.report.sharpe - inventory_penalty * static_cast<double>(std::llabs(inventory));
    return res;
}

} // namespace lob::bt
