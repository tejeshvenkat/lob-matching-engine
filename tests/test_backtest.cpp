// test_backtest.cpp -- fill model, metrics, and the inventory-control claim.
//
//   * fill model: the queue-position rules in known scenarios (through-fill,
//     at-touch queue consumption, priority reset on reprice, both sides).
//   * metrics: Sharpe annualization, max drawdown, and a bootstrap CI that
//     brackets the point estimate.
//   * strategy: Avellaneda-Stoikov holds tighter inventory than the fixed-spread
//     baseline on the same market path -- the reason the A-S machinery exists.
#include "backtest/avellaneda_stoikov.hpp"
#include "backtest/backtester.hpp"
#include "backtest/fill_model.hpp"
#include "backtest/market.hpp"
#include "backtest/metrics.hpp"
#include "backtest/naive_mm.hpp"
#include "test.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>   // std::llabs
#include <random>    // std::mt19937_64 in the bootstrap-CI test
#include <vector>

using namespace lob::bt;

namespace {
Quote bid_only(lob::Price px, lob::Qty qty) {
    Quote q; q.bid = true; q.bid_px = px; q.bid_qty = qty; return q;
}
Quote ask_only(lob::Price px, lob::Qty qty) {
    Quote q; q.ask = true; q.ask_px = px; q.ask_qty = qty; return q;
}
MarketStep step(std::int64_t bb, std::int64_t ba, std::int64_t depth,
                std::int64_t sell, std::int64_t buy) {
    return {lob::Price{bb}, lob::Price{ba}, lob::Qty{depth}, lob::Qty{sell}, lob::Qty{buy}};
}
} // namespace

TEST(fill_through_when_improving_the_touch) {
    QueuePositionFillModel fm;
    // Quote bid at 100, market best_bid 99 -> we are the best bid; a sell of 7
    // hits us directly (no queue ahead). We fill min(remaining=5, 7) = 5.
    const StepFills f = fm.apply(bid_only(lob::Price{100}, lob::Qty{5}),
                                 step(99, 103, 50, /*sell*/7, /*buy*/0));
    CHECK(f.bought == lob::Qty{5});
    CHECK(f.bid_px == lob::Price{100});
    CHECK(f.sold == lob::Qty{0});
}

TEST(at_touch_consumes_queue_before_filling) {
    QueuePositionFillModel fm;
    const lob::Price px{100};
    // Join the touch (best_bid 100), queue ahead = depth 20.
    StepFills f = fm.apply(bid_only(px, lob::Qty{10}), step(100, 104, 20, /*sell*/15, 0));
    CHECK(f.bought == lob::Qty{0});   // 15 < 20 ahead: nothing reaches us, 5 left in queue
    // Next step, SAME price: queue position preserved (5 ahead). Sell 12 -> 5
    // eats the queue, 7 reaches us, we fill min(remaining 10, 7) = 7.
    f = fm.apply(bid_only(px, lob::Qty{10}), step(100, 104, 20, /*sell*/12, 0));
    CHECK(f.bought == lob::Qty{7});
    CHECK(f.bid_px == px);
}

TEST(reprice_resets_queue_position) {
    QueuePositionFillModel fm;
    // Build up queue progress at 100 (5 left ahead after a 15-share print).
    fm.apply(bid_only(lob::Price{100}, lob::Qty{10}), step(100, 104, 20, 15, 0));
    // Reprice to 101 (still <= best_bid? best_bid now 100, 101 improves) -> we are
    // best, queue resets to 0, so a sell of 4 fills us immediately.
    const StepFills f = fm.apply(bid_only(lob::Price{101}, lob::Qty{10}),
                                 step(100, 104, 20, /*sell*/4, 0));
    CHECK(f.bought == lob::Qty{4});  // would be 0 if stale queue (5) had carried over
}

TEST(ask_side_symmetric) {
    QueuePositionFillModel fm;
    // Ask at 100 improving best_ask 101 -> a buy of 8 lifts us, fill min(6,8)=6.
    const StepFills f = fm.apply(ask_only(lob::Price{100}, lob::Qty{6}),
                                 step(96, 101, 50, 0, /*buy*/8));
    CHECK(f.sold == lob::Qty{6});
    CHECK(f.ask_px == lob::Price{100});
    CHECK(f.bought == lob::Qty{0});
}

TEST(worse_than_touch_does_not_fill) {
    QueuePositionFillModel fm;
    // Bid at 98, market best_bid 100: sells transact at 100, never reach 98.
    const StepFills f = fm.apply(bid_only(lob::Price{98}, lob::Qty{5}),
                                 step(100, 104, 50, /*sell*/100, 0));
    CHECK(f.bought == lob::Qty{0});
}

TEST(metrics_sharpe_and_drawdown_known_values) {
    // Returns alternating +2 / -1 around mean 0.5.
    std::vector<double> r;
    for (int i = 0; i < 100; ++i) r.push_back(i % 2 == 0 ? 2.0 : -1.0);
    const double m = mean(r);
    CHECK(std::abs(m - 0.5) < 1e-9);
    const double sd = stddev(r, m);
    CHECK(sd > 1.0 && sd < 2.0);   // ~1.507
    const double sh = sharpe_annualized(r);
    // sign and rough magnitude: positive mean -> positive Sharpe, annualized.
    CHECK(sh > 0.0);
    CHECK(std::abs(sh - (m / sd) * std::sqrt(kMinutesPerYear)) < 1e-6);

    // Equity curve 0,2,1,3,2,... peak-to-trough never exceeds 3 (a +2 then -1).
    CHECK(max_drawdown(r) >= 1.0);
    CHECK(max_drawdown(r) <= 3.0);

    // Constant returns -> zero stddev -> Sharpe defined as 0 (no risk-free div0).
    std::vector<double> flat(50, 1.0);
    CHECK(sharpe_annualized(flat) == 0.0);
}

TEST(bootstrap_ci_brackets_point_estimate) {
    std::mt19937_64 rng(99);
    std::normal_distribution<double> nd(0.3, 1.0);
    std::vector<double> r(400);
    for (double& v : r) v = nd(rng);
    const double point = sharpe_annualized(r);
    const CI ci = sharpe_ci_bootstrap(r, /*seed*/7, /*resamples*/1000);
    CHECK(ci.lo < ci.hi);
    CHECK(ci.lo <= point);
    CHECK(point <= ci.hi);
    CHECK(ci.lo > 0.0);   // mean 0.3 over 400 pts: CI should clear zero
}

TEST(avellaneda_stoikov_controls_inventory_better_than_naive) {
    MarketConfig cfg;            // default one-session path
    const Market mkt = generate_market(cfg, /*seed*/2026);

    NaiveMM naive(NaiveParams{/*half_spread*/2, /*size*/5, /*cap*/200});
    AvellanedaStoikov as(ASParams{/*gamma*/0.3, /*kappa*/1.5, /*size*/5, /*cap*/200, /*min_hs*/1.0});

    const BacktestResult rn = run_backtest(naive, mkt);
    const BacktestResult ra = run_backtest(as, mkt);

    // The defining property: inventory-aware quoting keeps a tighter book.
    CHECK(ra.report.inventory_var < rn.report.inventory_var);
    CHECK(std::llabs(ra.terminal_inventory) <= std::llabs(rn.terminal_inventory) + 50);
    // Both produce a full session of per-minute observations with finite Sharpe.
    CHECK(rn.report.minutes == static_cast<std::size_t>(cfg.minutes));
    CHECK(ra.report.minutes == static_cast<std::size_t>(cfg.minutes));
    CHECK(std::isfinite(ra.report.sharpe));
    CHECK(ra.report.sharpe_ci.lo <= ra.report.sharpe_ci.hi);
}
