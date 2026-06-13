// matching_engine.hpp -- crossing semantics on top of OrderBook.
//
// The rules, exactly (each has a dedicated test in test_matching_semantics):
//   1. Price-time priority: better price first; strict FIFO within a level.
//   2. A crossing limit executes against resting orders up to its limit, then
//      any remainder rests.
//   3. A market order executes against whatever liquidity exists; the
//      remainder is cancelled -- market orders never rest.
//   4. modify: qty reduction at the same price keeps queue position; a price
//      change or qty increase is cancel + re-add (new arrival, may cross).
//   5. Self-trade prevention (optional): when the aggressor would trade with
//      its own resting order, the RESTING order is cancelled and no trade
//      happens (cancel-oldest policy -- the stale quote is presumed dead; the
//      newer order carries the current intent). Owner 0 means "no owner" and
//      is never treated as a self-match.
//   6. Trade price is ALWAYS the maker's price: the aggressor pays what was
//      displayed, never its own (possibly more generous) limit.
//
// The baseline/map_book.hpp oracle re-implements these rules over std::map;
// test_matching_semantics drives both with random streams and requires
// hash-identical books and byte-identical tapes after every operation.
#pragma once

#include "order_book.hpp"

#include <cstdint>
#include <vector>

namespace lob {

// ExecResult and EngineConfig are shared engine vocabulary -- both the real
// engine and the std::map baseline produce/consume them -- so they live in
// order_book.hpp, included above.

class MatchingEngine {
public:
    explicit MatchingEngine(const EngineConfig& cfg = {})
        : book_(cfg.book), stp_(cfg.self_trade_prevention) {
        tape_.reserve(cfg.tape_reserve);
    }

    ExecResult add_limit(OrderId id, Side s, Price price, Qty qty, TimestampNs ts,
                         std::uint32_t owner = 0) {
        if (qty.v <= 0) return {RejectReason::BadQty, Qty{0}, false};
        if (!book_.side(s).in_band(price)) return {RejectReason::OutOfBand, Qty{0}, false};
        if (id == kInvalidOrderId || book_.find(id) != nullptr)
            return {RejectReason::DuplicateId, Qty{0}, false};

        Qty remaining = qty;
        match(s, &price, &remaining, id, owner, ts);
        ExecResult r{RejectReason::None, qty - remaining, false};
        if (remaining.v > 0) {
            // Rule 2: the unfilled remainder rests at the limit price. Pool
            // exhaustion here is reported, and the remainder is dropped like
            // an IOC -- the fills that already happened are real.
            r.reject = book_.insert(id, s, price, remaining, ts, owner);
            r.rested = r.reject == RejectReason::None;
        }
        return r;
    }

    ExecResult add_market(OrderId id, Side s, Qty qty, TimestampNs ts,
                          std::uint32_t owner = 0) {
        if (qty.v <= 0) return {RejectReason::BadQty, Qty{0}, false};
        if (id == kInvalidOrderId || book_.find(id) != nullptr)
            return {RejectReason::DuplicateId, Qty{0}, false};
        Qty remaining = qty;
        match(s, nullptr, &remaining, id, owner, ts);  // no price bound
        return {RejectReason::None, qty - remaining, false};  // rule 3: rest of it dies
    }

    RejectReason cancel(OrderId id) {
        // A fully-filled order has already left the book and the index, so
        // cancelling it lands here too: UnknownId, book untouched.
        return book_.cancel(id);
    }

    RejectReason modify(OrderId id, Price new_price, Qty new_qty, TimestampNs ts) {
        if (new_qty.v <= 0) return RejectReason::BadQty;
        Order* o = book_.find(id);
        if (o == nullptr) return RejectReason::UnknownId;
        if (!book_.side(o->side).in_band(new_price)) return RejectReason::OutOfBand;
        if (new_price == o->price && new_qty < o->qty) {
            // Rule 4a: pure reduction keeps queue position.
            book_.reduce_resting(o, o->qty - new_qty);
            return RejectReason::None;
        }
        if (new_price == o->price && new_qty == o->qty)
            return RejectReason::None;  // no-op, position kept
        // Rule 4b: price change or qty increase loses priority: cancel +
        // re-add as a brand-new arrival, which may immediately cross.
        const Side s = o->side;
        const std::uint32_t owner = o->owner;
        book_.erase_resting(o);
        return add_limit(id, s, new_price, new_qty, ts, owner).reject;
    }

    [[nodiscard]] OrderBook& book() noexcept { return book_; }
    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }
    [[nodiscard]] const std::vector<Trade>& tape() const noexcept { return tape_; }
    [[nodiscard]] const std::vector<OrderId>& stp_cancels() const noexcept { return stp_cancels_; }

    // Consumer has taken the rows (capacity is kept: no reallocation later).
    void drain_tape() noexcept { tape_.clear(); }

    [[nodiscard]] std::uint64_t tape_hash() const {
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](std::uint64_t x) {
            for (int i = 0; i < 8; ++i) {
                h ^= (x >> (i * 8)) & 0xFF;
                h *= 1099511628211ull;
            }
        };
        for (const Trade& t : tape_) {
            mix(t.maker_id.v);
            mix(t.taker_id.v);
            mix(static_cast<std::uint64_t>(t.price.v));
            mix(static_cast<std::uint64_t>(t.qty.v));
        }
        return h;
    }

private:
    // Shared crossing loop. `limit` null = market order (no price bound).
    void match(Side aggressor_side, const Price* limit, Qty* remaining,
               OrderId taker_id, std::uint32_t taker_owner, TimestampNs ts) {
        BookSide& opp = book_.side(opposite(aggressor_side));
        while (remaining->v > 0) {
            PriceLevel* lvl = opp.best();
            if (lvl == nullptr) break;  // opposite side exhausted: rule-2/3 edge
            if (limit != nullptr) {
                const bool crosses = aggressor_side == Side::Bid ? lvl->price <= *limit
                                                                 : lvl->price >= *limit;
                if (!crosses) break;
            }
            Order* maker = lvl->head;  // strict FIFO: oldest first
            if (stp_ && taker_owner != 0 && maker->owner == taker_owner) {
                // Rule 5: cancel-oldest, no trade, aggressor keeps matching.
                stp_cancels_.push_back(maker->id);
                book_.erase_resting(maker);
                continue;
            }
            const Qty fill = maker->qty < *remaining ? maker->qty : *remaining;
            tape_.push_back(Trade{maker->id, taker_id, maker->price, fill, ts});
            *remaining -= fill;
            if (fill == maker->qty) book_.erase_resting(maker);
            else book_.reduce_resting(maker, fill);
        }
    }

    OrderBook            book_;
    std::vector<Trade>   tape_;
    std::vector<OrderId> stp_cancels_;
    bool                 stp_;
};

} // namespace lob
