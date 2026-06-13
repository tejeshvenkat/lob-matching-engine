// avellaneda_stoikov.hpp -- inventory-aware optimal market making.
//
// Avellaneda & Stoikov (2008), "High-frequency trading in a limit order book."
// The dealer quotes around a RESERVATION price shifted away from the mid by the
// inventory it is holding, so that as it accumulates a long position it lowers
// both quotes (eager to sell, reluctant to buy), and vice versa -- this is the
// mechanism that controls inventory risk that the naive strategy lacks.
//
//   reservation r = s - q * gamma * sigma^2 * (T - t)
//   optimal half-spread total  delta = gamma * sigma^2 * (T - t)
//                                       + (2 / gamma) * ln(1 + gamma / kappa)
//   bid = r - delta/2,  ask = r + delta/2
//
// where s = mid, q = signed inventory, gamma = risk aversion, sigma^2 = per-step
// mid variance (estimated live and supplied in MarketState), kappa = order-book
// liquidity / arrival decay. gamma and kappa are the parameters the Sobol sweep
// (M8) optimizes. (T - t) is the normalized time remaining in the session.
//
// An inventory cap still applies as a hard backstop on top of the soft skew.
#pragma once

#include "strategy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace lob::bt {

struct ASParams {
    double       gamma = 0.1;        // risk aversion (> 0)
    double       kappa = 1.5;        // book liquidity (> 0)
    std::int64_t quote_size = 5;
    std::int64_t inventory_cap = 100;
    double       min_half_spread = 1.0;  // never quote tighter than this (ticks)
};

class AvellanedaStoikov : public Strategy {
public:
    explicit AvellanedaStoikov(ASParams p) : p_(p) {}

    [[nodiscard]] Quote quote(const MarketState& mkt, std::int64_t inv) override {
        const double sigma2 = mkt.sigma * mkt.sigma;
        const double tau = std::max(0.0, mkt.t_remaining);
        const double gamma = std::max(1e-6, p_.gamma);
        const double kappa = std::max(1e-6, p_.kappa);

        const double reservation = mkt.mid - static_cast<double>(inv) * gamma * sigma2 * tau;
        double delta = gamma * sigma2 * tau + (2.0 / gamma) * std::log1p(gamma / kappa);
        delta = std::max(delta, 2.0 * p_.min_half_spread);  // floor the total spread

        const double bid_px = reservation - delta / 2.0;
        const double ask_px = reservation + delta / 2.0;

        Quote q;
        if (inv < p_.inventory_cap) {
            q.bid = true;
            q.bid_px = Price{static_cast<std::int64_t>(std::floor(bid_px))};
            q.bid_qty = Qty{p_.quote_size};
        }
        if (inv > -p_.inventory_cap) {
            q.ask = true;
            q.ask_px = Price{static_cast<std::int64_t>(std::ceil(ask_px))};
            q.ask_qty = Qty{p_.quote_size};
        }
        return q;
    }

    [[nodiscard]] const char* name() const override { return "avellaneda_stoikov"; }

private:
    ASParams p_;
};

} // namespace lob::bt
