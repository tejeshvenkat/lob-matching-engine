// map_book.hpp -- the textbook book: std::map<price, std::deque<order>>.
//
// Two jobs:
//   1. BASELINE for the latency benchmark (bench_baseline.cpp): this is the
//      structure most people reach for first, so the README's speedup claim is
//      measured against it, like for like, same op stream.
//   2. ORACLE for test_matching_semantics: every rule in matching_engine.hpp
//      is re-implemented here over completely different containers; the test
//      requires hash-identical book state and an identical trade tape after
//      every operation of a randomized stream. Two independent
//      implementations agreeing on a million ops is the strongest correctness
//      evidence this project has.
//
// Deliberately textbook: node-based map (one heap allocation per new price
// level), deque per level (cancel = linear scan within the level),
// unordered_map id index (one heap allocation per order). The point of the
// benchmark is to measure exactly this against the array+bitmap+arena design.
#pragma once

#include "lob/types.hpp"
#include "lob/order_book.hpp"  // RejectReason, BookConfig -- shared vocabulary

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <unordered_map>
#include <vector>

namespace lob::baseline {

class MapBook {
public:
    explicit MapBook(const EngineConfig& cfg = {})
        : base_(cfg.book.base), band_(cfg.book.band),
          max_orders_(cfg.book.max_orders), stp_(cfg.self_trade_prevention) {
        index_.reserve(cfg.book.max_orders);
    }

    ExecResult add_limit(OrderId id, Side s, Price price, Qty qty, TimestampNs ts,
                         std::uint32_t owner = 0) {
        if (qty.v <= 0) return {RejectReason::BadQty, Qty{0}, false};
        if (!in_band(price)) return {RejectReason::OutOfBand, Qty{0}, false};
        if (id == kInvalidOrderId || index_.count(id.v) != 0)
            return {RejectReason::DuplicateId, Qty{0}, false};

        Qty remaining = qty;
        match(s, &price, &remaining, id, owner, ts);
        ExecResult r{RejectReason::None, qty - remaining, false};
        if (remaining.v > 0) {
            if (index_.size() >= max_orders_) { r.reject = RejectReason::NoCapacity; return r; }
            rest(id, s, price, remaining, ts, owner);
            r.rested = true;
        }
        return r;
    }

    ExecResult add_market(OrderId id, Side s, Qty qty, TimestampNs ts,
                          std::uint32_t owner = 0) {
        if (qty.v <= 0) return {RejectReason::BadQty, Qty{0}, false};
        if (id == kInvalidOrderId || index_.count(id.v) != 0)
            return {RejectReason::DuplicateId, Qty{0}, false};
        Qty remaining = qty;
        match(s, nullptr, &remaining, id, owner, ts);
        return {RejectReason::None, qty - remaining, false};
    }

    RejectReason cancel(OrderId id) {
        auto it = index_.find(id.v);
        if (it == index_.end()) return RejectReason::UnknownId;
        erase_at(it->second.side, it->second.price, id);
        index_.erase(it);
        return RejectReason::None;
    }

    RejectReason modify(OrderId id, Price new_price, Qty new_qty, TimestampNs ts) {
        if (new_qty.v <= 0) return RejectReason::BadQty;
        auto it = index_.find(id.v);
        if (it == index_.end()) return RejectReason::UnknownId;
        if (!in_band(new_price)) return RejectReason::OutOfBand;
        const Side s = it->second.side;
        const Price cur_price = it->second.price;
        BookOrder& bo = locate(s, cur_price, id);
        if (new_price == cur_price && new_qty < bo.qty) { bo.qty = new_qty; return RejectReason::None; }
        if (new_price == cur_price && new_qty == bo.qty) return RejectReason::None;
        const std::uint32_t owner = bo.owner;
        erase_at(s, cur_price, id);
        index_.erase(it);
        return add_limit(id, s, new_price, new_qty, ts, owner).reject;
    }

    [[nodiscard]] const Price* best_bid() const {
        return bids_.empty() ? nullptr : &bids_.rbegin()->second.front().price;
    }
    [[nodiscard]] const Price* best_ask() const {
        return asks_.empty() ? nullptr : &asks_.begin()->second.front().price;
    }
    [[nodiscard]] const std::vector<Trade>& tape() const noexcept { return tape_; }
    [[nodiscard]] const std::vector<OrderId>& stp_cancels() const noexcept { return stp_cancels_; }
    void drain_tape() noexcept { tape_.clear(); }
    [[nodiscard]] std::size_t live_orders() const noexcept { return index_.size(); }

    // Identical hashing scheme to OrderBook::state_hash so the oracle test is
    // a single integer comparison per checkpoint.
    [[nodiscard]] std::uint64_t state_hash() const {
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](std::uint64_t x) {
            for (int i = 0; i < 8; ++i) {
                h ^= (x >> (i * 8)) & 0xFF;
                h *= 1099511628211ull;
            }
        };
        mix(static_cast<std::uint64_t>(Side::Bid));
        for (auto it = bids_.rbegin(); it != bids_.rend(); ++it) {
            mix(static_cast<std::uint64_t>(it->first));
            for (const BookOrder& o : it->second) {
                mix(o.id.v);
                mix(static_cast<std::uint64_t>(o.qty.v));
            }
        }
        mix(static_cast<std::uint64_t>(Side::Ask));
        for (const auto& [price, q] : asks_) {
            mix(static_cast<std::uint64_t>(price));
            for (const BookOrder& o : q) {
                mix(o.id.v);
                mix(static_cast<std::uint64_t>(o.qty.v));
            }
        }
        return h;
    }

private:
    struct BookOrder {
        OrderId       id{};
        Price         price{};
        Qty           qty{};
        TimestampNs   ts{};
        std::uint32_t owner{0};
    };
    struct IndexEntry { Side side; Price price; };
    using LevelMap = std::map<std::int64_t, std::deque<BookOrder>>;

    [[nodiscard]] bool in_band(Price p) const noexcept {
        const std::int64_t off = p.v - base_.v;
        return off >= 0 && static_cast<std::uint64_t>(off) < band_;
    }

    void rest(OrderId id, Side s, Price price, Qty qty, TimestampNs ts, std::uint32_t owner) {
        LevelMap& book = s == Side::Bid ? bids_ : asks_;
        book[price.v].push_back(BookOrder{id, price, qty, ts, owner});
        index_.emplace(id.v, IndexEntry{s, price});
    }

    [[nodiscard]] BookOrder& locate(Side s, Price price, OrderId id) {
        LevelMap& book = s == Side::Bid ? bids_ : asks_;
        std::deque<BookOrder>& q = book.at(price.v);
        for (BookOrder& o : q)
            if (o.id == id) return o;
        // Unreachable when the index is consistent; keep the compiler honest.
        return q.front();
    }

    void erase_at(Side s, Price price, OrderId id) {
        LevelMap& book = s == Side::Bid ? bids_ : asks_;
        auto lvl = book.find(price.v);
        std::deque<BookOrder>& q = lvl->second;
        for (auto it = q.begin(); it != q.end(); ++it) {
            if (it->id == id) { q.erase(it); break; }
        }
        if (q.empty()) book.erase(lvl);
    }

    void match(Side aggressor_side, const Price* limit, Qty* remaining,
               OrderId taker_id, std::uint32_t taker_owner, TimestampNs ts) {
        LevelMap& opp = aggressor_side == Side::Bid ? asks_ : bids_;
        while (remaining->v > 0 && !opp.empty()) {
            auto lvl = aggressor_side == Side::Bid ? opp.begin() : std::prev(opp.end());
            const Price lvl_price{lvl->first};
            if (limit != nullptr) {
                const bool crosses = aggressor_side == Side::Bid ? lvl_price <= *limit
                                                                 : lvl_price >= *limit;
                if (!crosses) break;
            }
            BookOrder& maker = lvl->second.front();
            if (stp_ && taker_owner != 0 && maker.owner == taker_owner) {
                stp_cancels_.push_back(maker.id);
                index_.erase(maker.id.v);
                lvl->second.pop_front();
                if (lvl->second.empty()) opp.erase(lvl);
                continue;
            }
            const Qty fill = maker.qty < *remaining ? maker.qty : *remaining;
            tape_.push_back(Trade{maker.id, taker_id, maker.price, fill, ts});
            *remaining -= fill;
            if (fill == maker.qty) {
                index_.erase(maker.id.v);
                lvl->second.pop_front();
                if (lvl->second.empty()) opp.erase(lvl);
            } else {
                maker.qty -= fill;
            }
        }
    }

    LevelMap bids_;
    LevelMap asks_;
    std::unordered_map<std::uint64_t, IndexEntry> index_;
    std::vector<Trade>   tape_;
    std::vector<OrderId> stp_cancels_;
    Price        base_;
    std::uint64_t band_;
    std::size_t  max_orders_;
    bool         stp_;
};

} // namespace lob::baseline
