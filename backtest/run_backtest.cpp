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

double evaluate(const Params& p, const std::vector<Market>& paths) {
    double sum = 0.0;
    for (const Market& mkt : paths) {
        AvellanedaStoikov as(ASParams{p.gamma, p.kappa, p.size, p.cap, p.min_hs});
        sum += run_backtest(as, mkt).objective;
    }
    return sum / static_cast<double>(paths.size());
}

void run_sweep(int n_points) {
    // A handful of independent market paths so the objective is not overfit to
    // one realization; the sweep optimizes average out-of-one-path objective.
    std::vector<Market> paths;
    for (std::uint64_t s = 0; s < 5; ++s)
        paths.push_back(generate_market(MarketConfig{}, 7000 + s));

    std::printf("Sobol-QMC vs pseudo-random parameter sweep\n");
    std::printf("  %d points x 5 dims x %zu market paths; objective = Sharpe - 0.01*|terminal inv|\n\n",
                n_points, paths.size());

    // Repeat the comparison over several seeds to show estimate dispersion.
    constexpr int kReps = 8;
    std::vector<double> sobol_best, prng_best;
    Params best_params{};
    double best_obj = -1e300;

    for (int rep = 0; rep < kReps; ++rep) {
        // Sobol: scrambled per rep so each rep is an independent QMC estimate.
        Sobol sob(5, static_cast<std::uint32_t>(0x5B0 + rep));
        double s_best = -1e300;
        for (int i = 0; i < n_points; ++i) {
            double u[5];
            sob.next(u);
            const Params p = map_params(u);
            const double obj = evaluate(p, paths);
            if (obj > s_best) s_best = obj;
            if (obj > best_obj) { best_obj = obj; best_params = p; }
        }
        sobol_best.push_back(s_best);

        // Pseudo-random: matched budget, different stream per rep.
        std::mt19937_64 rng(0xA5A5 + static_cast<unsigned>(rep));
        std::uniform_real_distribution<double> ud(0.0, 1.0);
        double p_best = -1e300;
        for (int i = 0; i < n_points; ++i) {
            double u[5];
            for (double& x : u) x = ud(rng);
            const Params p = map_params(u);
            const double obj = evaluate(p, paths);
            if (obj > p_best) p_best = obj;
            if (obj > best_obj) { best_obj = obj; best_params = p; }
        }
        prng_best.push_back(p_best);
    }

    auto stats = [](const std::vector<double>& v, double& mean, double& sd) {
        mean = 0.0; for (double x : v) mean += x; mean /= static_cast<double>(v.size());
        sd = 0.0; for (double x : v) sd += (x - mean) * (x - mean);
        sd = std::sqrt(sd / static_cast<double>(v.size() - 1));
    };
    double sm, ss, pm, ps;
    stats(sobol_best, sm, ss);
    stats(prng_best, pm, ps);

    std::printf("  best-found objective over %d reps (mean +/- stddev across reps):\n", kReps);
    std::printf("    Sobol (QMC):    %.4f +/- %.4f\n", sm, ss);
    std::printf("    pseudo-random:  %.4f +/- %.4f\n", pm, ps);
    std::printf("  -> QMC dispersion / PRNG dispersion = %.2f (lower = more reliable optimum)\n",
                ps > 0 ? ss / ps : 0.0);
    std::printf("\n  overall best params: gamma=%.3f kappa=%.3f size=%lld cap=%lld min_hs=%.2f  obj=%.4f\n",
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
