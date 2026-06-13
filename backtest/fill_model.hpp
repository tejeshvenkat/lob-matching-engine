// fill_model.hpp -- conservative queue-position fill simulation.
//
// The strategy's quotes are VIRTUAL: they never enter the real book, they are
// simulated against the market's observed trade flow. A virtual resting order
// at price p fills when, per Avellaneda-Stoikov-style queue reasoning:
//   (a) the market trades THROUGH p -- i.e. our quote is the best price on its
//       side and the aggressor hits it directly; or
//   (b) the market trades AT p and the cumulative volume traded at p exceeds
//       the queue that was ahead of us when we joined the level.
// We track that queue ahead from the displayed depth at join time and draw it
// down as volume prints at our price; only the excess fills us.
//
// Queue position is reset whenever the quote PRICE changes (a reprice is a
// cancel + re-add in reality, losing priority) -- this is the same rule the
// real matching engine enforces in modify(). Holding the same price across
// steps preserves the queue progress made so far.
//
// Documented biases (stated plainly in the README):
//   * No market impact: our fills do not move the mid or consume visible depth.
//   * No signal->quote latency: we requote instantly each step.
//   * Optimistic own-priority: late joiners at our price are assumed behind us;
//     we only ever queue behind the depth present at join time.
//   * Aggressor volume is assumed to transact at the prevailing touch, not to
//     sweep multiple levels within a single step.
#pragma once

#include "strategy.hpp"

#include <algorithm>
#include <cstdint>

namespace lob::bt {

// One step of market activity presented to the fill model.
struct MarketStep {
    Price best_bid{0};
    Price best_ask{0};
    Qty   depth_at_touch{0};   // size resting at the touch we queue behind if we join it
    Qty   sell_volume{0};      // aggressor sells hitting the bid side, at best_bid
    Qty   buy_volume{0};       // aggressor buys lifting the ask side, at best_ask
};

struct StepFills {
    Qty   bought{0};   // our bid filled this much (we bought) ...
    Price bid_px{0};   // ... at this price
    Qty   sold{0};     // our ask filled this much (we sold) ...
    Price ask_px{0};   // ... at this price
};

class QueuePositionFillModel {
public:
    StepFills apply(const Quote& q, const MarketStep& step) {
        StepFills f;
        // ---- reconcile working quotes with the new desired quote ----
        reconcile(bid_, q.bid, q.bid_px, q.bid_qty, Side::Bid, step);
        reconcile(ask_, q.ask, q.ask_px, q.ask_qty, Side::Ask, step);

        // ---- bid side: aggressor sells at best_bid draw down our bid ----
        if (bid_.active && bid_.remaining.v > 0 && step.sell_volume.v > 0) {
            const std::int64_t filled = match_side(bid_, step.sell_volume.v,
                                                   bid_.price.v >= step.best_bid.v,
                                                   bid_.price.v == step.best_bid.v);
            if (filled > 0) { f.bought = Qty{filled}; f.bid_px = bid_.price; }
        }
        // ---- ask side: aggressor buys at best_ask draw down our ask ----
        if (ask_.active && ask_.remaining.v > 0 && step.buy_volume.v > 0) {
            const std::int64_t filled = match_side(ask_, step.buy_volume.v,
                                                   ask_.price.v <= step.best_ask.v,
                                                   ask_.price.v == step.best_ask.v);
            if (filled > 0) { f.sold = Qty{filled}; f.ask_px = ask_.price; }
        }
        return f;
    }

private:
    struct Working {
        bool  active = false;
        Price price{0};
        Qty   remaining{0};
        std::int64_t queue_ahead = 0;
    };

    static std::int64_t queue_ahead_for(Side side, Price px, const MarketStep& step) {
        // Improving the touch -> alone at the front (0 ahead). Joining the touch
        // -> behind the displayed depth. Quoting worse than the touch -> the
        // aggressor never reaches us this step anyway, so the exact value is moot.
        if (side == Side::Bid) {
            if (px.v > step.best_bid.v) return 0;
            if (px.v == step.best_bid.v) return step.depth_at_touch.v;
            return step.depth_at_touch.v;
        } else {
            if (px.v < step.best_ask.v) return 0;
            if (px.v == step.best_ask.v) return step.depth_at_touch.v;
            return step.depth_at_touch.v;
        }
    }

    static void reconcile(Working& w, bool want, Price px, Qty qty, Side side,
                          const MarketStep& step) {
        if (!want) { w = Working{}; return; }
        if (!w.active || w.price.v != px.v) {
            // New price (or first quote): re-join the queue, losing prior position.
            w.active = true;
            w.price = px;
            w.remaining = qty;
            w.queue_ahead = queue_ahead_for(side, px, step);
        } else {
            // Same price held: keep queue progress; allow the working size to track
            // the latest desired size (a size increase keeps position here -- a
            // documented optimism in the model).
            w.remaining = qty;
        }
    }

    // Returns the quantity we fill this step; updates queue/remaining in place.
    static std::int64_t match_side(Working& w, std::int64_t volume,
                                   bool reaches_us, bool shared_level) {
        if (!reaches_us) return 0;       // our price is worse than the touch: untouched
        std::int64_t avail = volume;
        if (shared_level) {              // (b) consume the queue ahead first
            const std::int64_t eat = std::min(w.queue_ahead, avail);
            w.queue_ahead -= eat;
            avail -= eat;
        }
        // else: (a) we are strictly the best price -> hit directly, no queue.
        const std::int64_t fill = std::min(w.remaining.v, avail);
        w.remaining.v -= fill;
        return fill;
    }

    Working bid_;
    Working ask_;
};

} // namespace lob::bt
