// strategy.hpp -- the market-making strategy interface.
//
// A strategy observes the market state and its own inventory once per step and
// returns the quotes it wants resting: an optional bid and an optional ask,
// each a (price, size). The backtester (backtester.hpp) takes those quotes,
// runs them through the queue-position fill model, and books the fills.
//
// Prices the strategy emits are integer ticks (Price), like the book. The
// strategy may compute in doubles internally (volatility, reservation price)
// but quotes land on the tick grid -- there is no fractional price anywhere the
// fill model can see.
#pragma once

#include "lob/types.hpp"

#include <cstdint>

namespace lob::bt {

using lob::Price;
using lob::Qty;
using lob::Side;

// Prevailing market touch + derived quantities the strategies need.
struct MarketState {
    std::int64_t step = 0;          // discrete time index
    std::int64_t total_steps = 1;
    Price best_bid{0};
    Price best_ask{0};
    double mid = 0.0;               // (best_bid + best_ask) / 2, in ticks
    double sigma = 0.0;             // rolling stddev of per-step mid moves (ticks)
    double t_remaining = 1.0;       // (T - t) / T in [0, 1], for A-S horizon

    [[nodiscard]] double half_spread() const { return (best_ask.v - best_bid.v) / 2.0; }
};

struct Quote {
    bool  bid = false;
    bool  ask = false;
    Price bid_px{0};
    Price ask_px{0};
    Qty   bid_qty{0};
    Qty   ask_qty{0};
};

class Strategy {
public:
    virtual ~Strategy() = default;
    [[nodiscard]] virtual Quote quote(const MarketState& mkt, std::int64_t inventory) = 0;
    [[nodiscard]] virtual const char* name() const = 0;
};

} // namespace lob::bt
