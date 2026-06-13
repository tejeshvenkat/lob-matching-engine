// naive_mm.hpp -- the baseline strategy: symmetric fixed-spread quotes.
//
// Quote a bid and an ask a fixed number of ticks either side of the mid, both
// at a fixed size, and stop quoting the side that would push inventory past the
// cap. No inventory skew, no volatility response -- this is the control that
// the inventory-aware Avellaneda-Stoikov strategy must beat (especially on
// inventory variance and tail PnL) to justify its extra parameters.
#pragma once

#include "strategy.hpp"

#include <cmath>
#include <cstdint>

namespace lob::bt {

struct NaiveParams {
    std::int64_t half_spread_ticks = 2;
    std::int64_t quote_size = 5;
    std::int64_t inventory_cap = 100;
};

class NaiveMM : public Strategy {
public:
    explicit NaiveMM(NaiveParams p) : p_(p) {}

    [[nodiscard]] Quote quote(const MarketState& mkt, std::int64_t inv) override {
        const std::int64_t mid = static_cast<std::int64_t>(std::llround(mkt.mid));
        Quote q;
        // Suppress the side that would breach the inventory cap.
        if (inv < p_.inventory_cap) {
            q.bid = true;
            q.bid_px = Price{mid - p_.half_spread_ticks};
            q.bid_qty = Qty{p_.quote_size};
        }
        if (inv > -p_.inventory_cap) {
            q.ask = true;
            q.ask_px = Price{mid + p_.half_spread_ticks};
            q.ask_qty = Qty{p_.quote_size};
        }
        return q;
    }

    [[nodiscard]] const char* name() const override { return "naive_mm"; }

private:
    NaiveParams p_;
};

} // namespace lob::bt
