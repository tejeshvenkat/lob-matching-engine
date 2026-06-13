// run_backtest.cpp -- backtest driver.
//
//   run_backtest                 compare naive vs Avellaneda-Stoikov on one path
//   run_backtest --sweep [N]     Sobol-QMC vs pseudo-random parameter sweep (M8)
//
// Every reported Sharpe carries a 95% moving-block-bootstrap CI: no backtest
// number appears without its error bar. The market is synthetic and seeded
// (see market.hpp's honesty note); absolute PnL is not a live-trading claim,
// the strategy-vs-strategy comparison on the same path is.
#include "backtest/avellaneda_stoikov.hpp"
#include "backtest/backtester.hpp"
#include "backtest/market.hpp"
#include "backtest/naive_mm.hpp"
#include "backtest/sobol.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using namespace lob::bt;

namespace {

void print_report(const char* label, const BacktestResult& r) {
    std::printf("%-20s  PnL %12.0f  Sharpe %7.2f  [%6.2f, %6.2f]  maxDD %10.0f  "
                "inv(mean %6.1f var %9.1f term %5lld)  fill %.3f\n",
                label, r.total_pnl, r.report.sharpe, r.report.sharpe_ci.lo, r.report.sharpe_ci.hi,
                r.report.max_drawdown, r.report.inventory_mean, r.report.inventory_var,
                static_cast<long long>(r.terminal_inventory), r.report.fill_rate);
}

// ---- M8: Sobol-QMC vs pseudo-random parameter sweep -------------------------
// 5 parameters mapped from [0,1)^5: gamma, kappa, quote_size, inventory_cap,
// requote_threshold (here: min half-spread). Objective = Sharpe penalized by
// terminal |inventory|. We compare the best objective found by N Sobol points
// against N pseudo-random points, averaged over several market paths to show
// the dispersion of the estimate.
struct Params { double gamma, kappa; std::int64_t size, cap; double min_hs; };

Params map_params(const double u[5]) {
    Params p;
    p.gamma  = 0.01 + u[0] * (1.0 - 0.01);         // risk aversion in [0.01, 1.0]
    p.kappa  = 0.20 + u[1] * (3.0 - 0.20);         // liquidity in [0.2, 3.0]
    p.size   = 1 + static_cast<std::int64_t>(u[2] * 10.0);   // 1..10
    p.cap    = 20 + static_cast<std::int64_t>(u[3] * 480.0); // 20..500
    p.min_hs = 1.0 + u[4] * 4.0;                   // min half-spread 1..5 ticks
    return p;
}

double evaluate(const Params& p, const Market& mkt) {
    AvellanedaStoikov as(ASParams{p.gamma, p.kappa, p.size, p.cap, p.min_hs});
    return run_backtest(as, mkt, /*inv_penalty*/0.01, /*boot_seed*/0, /*with_ci*/false).objective;
}

void stats(const std::vector<double>& v, double& mean, double& sd) {
    mean = 0.0; for (double x : v) mean += x; mean /= static_cast<double>(v.size());
    sd = 0.0; for (double x : v) sd += (x - mean) * (x - mean);
    sd = v.size() > 1 ? std::sqrt(sd / static_cast<double>(v.size() - 1)) : 0.0;
}

void run_sweep(int n_points) {
    // A shorter path keeps the sweep fast; the QMC-vs-PRNG comparison is about
    // how the SAMPLING covers the parameter cube, not the path length.
    MarketConfig fast;
    fast.minutes = 30;
    const Market mkt = generate_market(fast, /*seed*/7000);

    std::printf("Sobol-QMC vs pseudo-random over the 5-D strategy-parameter cube\n");
    std::printf("  params: gamma, kappa, quote_size, inventory_cap, requote(min half-spread)\n");
    std::printf("  objective = annualized Sharpe - 0.01*|terminal inventory|\n\n");

    // ---- (1) the rigorous QMC claim: faster convergence of the MEAN objective.
    // QMC integrates a function of bounded variation with error ~ (log N)^d / N,
    // versus ~ 1/sqrt(N) for Monte Carlo. We estimate the mean objective over
    // the cube and measure RMSE against a high-N reference; averaging over
    // randomizations (scrambles / seeds) makes both estimators unbiased so the
    // comparison is purely about variance.
    constexpr int kRandomizations = 24;
    constexpr int kRefPoints = 8192;

    double ref = 0.0;
    {
        Sobol sob(5, /*scramble*/1);
        double u[5];
        for (int i = 0; i < kRefPoints; ++i) { sob.next(u); ref += evaluate(map_params(u), mkt); }
        ref /= kRefPoints;
    }

    std::printf("  mean-objective integration error vs %d-point reference (%d randomizations):\n",
                kRefPoints, kRandomizations);
    std::printf("    %6s  %14s  %14s  %8s\n", "N", "Sobol RMSE", "PRNG RMSE", "MC/QMC");
    for (int N : {16, 32, 64, 128, 256, 512}) {
        std::vector<double> sob_err, prng_err;
        for (int r = 0; r < kRandomizations; ++r) {
            Sobol sob(5, static_cast<std::uint32_t>(1000 + r));
            double s = 0.0, u[5];
            for (int i = 0; i < N; ++i) { sob.next(u); s += evaluate(map_params(u), mkt); }
            sob_err.push_back((s / N - ref) * (s / N - ref));

            std::mt19937_64 rng(0xBEEF + static_cast<unsigned>(r));
            std::uniform_real_distribution<double> ud(0.0, 1.0);
            double q = 0.0;
            for (int i = 0; i < N; ++i) { for (double& x : u) x = ud(rng); q += evaluate(map_params(u), mkt); }
            prng_err.push_back((q / N - ref) * (q / N - ref));
        }
        double sm, sd, pm, pd;
        stats(sob_err, sm, sd);
        stats(prng_err, pm, pd);
        const double sob_rmse = std::sqrt(sm), prng_rmse = std::sqrt(pm);
        std::printf("    %6d  %14.4f  %14.4f  %7.2fx\n", N, sob_rmse, prng_rmse,
                    sob_rmse > 0 ? prng_rmse / sob_rmse : 0.0);
    }

    // ---- (2) the optimization framing: best objective found at a fixed budget.
    std::printf("\n  best objective found at N=%d (%d randomizations, mean +/- stddev):\n",
                n_points, kRandomizations);
    std::vector<double> sobol_best, prng_best;
    Params best_params{};
    double best_obj = -1e300;
    for (int r = 0; r < kRandomizations; ++r) {
        Sobol sob(5, static_cast<std::uint32_t>(0x5B0 + r));
        double s_best = -1e300, u[5];
        for (int i = 0; i < n_points; ++i) {
            sob.next(u);
            const Params p = map_params(u);
            const double obj = evaluate(p, mkt);
            if (obj > s_best) s_best = obj;
            if (obj > best_obj) { best_obj = obj; best_params = p; }
        }
        sobol_best.push_back(s_best);

        std::mt19937_64 rng(0xA5A5 + static_cast<unsigned>(r));
        std::uniform_real_distribution<double> ud(0.0, 1.0);
        double p_best = -1e300;
        for (int i = 0; i < n_points; ++i) {
            for (double& x : u) x = ud(rng);
            const Params p = map_params(u);
            const double obj = evaluate(p, mkt);
            if (obj > p_best) p_best = obj;
        }
        prng_best.push_back(p_best);
    }
    double sm, ss, pm, ps;
    stats(sobol_best, sm, ss);
    stats(prng_best, pm, ps);
    std::printf("    Sobol (QMC):    %.3f +/- %.3f\n", sm, ss);
    std::printf("    pseudo-random:  %.3f +/- %.3f\n", pm, ps);
    std::printf("\n  best params found: gamma=%.3f kappa=%.3f size=%lld cap=%lld min_hs=%.2f  obj=%.3f\n",
                best_params.gamma, best_params.kappa, static_cast<long long>(best_params.size),
                static_cast<long long>(best_params.cap), best_params.min_hs, best_obj);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--sweep") == 0) {
        const int n = argc >= 3 ? std::atoi(argv[2]) : 64;
        run_sweep(n);
        return 0;
    }

    const Market mkt = generate_market(MarketConfig{}, /*seed*/2026);
    std::printf("synthetic market: %lld min x %lld steps/min, mid RW sigma %.2f ticks, "
                "Poisson flow (see market.hpp honesty note)\n\n",
                static_cast<long long>(mkt.cfg.minutes), static_cast<long long>(mkt.cfg.steps_per_minute),
                mkt.cfg.step_sigma);

    NaiveMM naive(NaiveParams{2, 5, 200});
    AvellanedaStoikov as(ASParams{0.3, 1.5, 5, 200, 1.0});
    print_report("naive_mm", run_backtest(naive, mkt));
    print_report("avellaneda_stoikov", run_backtest(as, mkt));

    std::printf("\n(run with --sweep [N] for the Sobol-QMC vs pseudo-random parameter sweep)\n");
    return 0;
}
