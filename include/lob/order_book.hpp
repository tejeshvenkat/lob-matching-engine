// order_book.hpp -- the full L3 book: two sides + id index + order arena.
//
// This class owns the data structures and the *resting-order* operations
// (insert, cancel, reduce); crossing logic lives in matching_engine.hpp, which
// drives these primitives. Splitting it this way keeps every invariant the
// property tests check -- uncrossed-at-rest, cache consistency, conservation --
// attributable to one small class.
//
// All input validation happens here, at the API boundary: bad quantity,
// out-of-band price, duplicate or unknown id, pool exhaustion. Past this
// boundary the hot path performs no allocation and no checks it has not
// already paid for.
#pragma once

#include "book_side.hpp"
#include "flat_hash.hpp"
#include "order.hpp"

#include <cstddef>
#include <cstdint>

namespace lob {

enum class RejectReason : std::uint8_t {
    None = 0,
    BadQty,        // qty <= 0
    OutOfBand,     // price outside [base, base + band)
    DuplicateId,
    UnknownId,     // cancel/modify of an id not resting in the book
    NoCapacity,    // order pool exhausted
};

struct BookConfig {
    Price       base{0};               // lowest representable price tick
    std::size_t band = std::size_t{1} << 18;  // representable ticks per side
    std::size_t max_orders = std::size_t{1} << 20;
};

// Outcome of an aggressing operation. `filled` is the executed quantity;
// `rested` is true iff an unfilled remainder was placed in the book.
struct ExecResult {
    RejectReason reject{RejectReason::None};
    Qty          filled{0};
    bool         rested{false};
};

// Shared by lob::MatchingEngine and lob::baseline::MapBook so a single config
// drives both in the benchmarks and the oracle test.
struct EngineConfig {
    BookConfig  book{};
    bool        self_trade_prevention = false;
    std::size_t tape_reserve = std::size_t{1} << 20;
};

class OrderBook {
public:
    explicit OrderBook(const BookConfig& cfg = {})
        : pool_(cfg.max_orders),
          index_(cfg.max_orders),
          bids_(Side::Bid, cfg.base, cfg.band),
          asks_(Side::Ask, cfg.base, cfg.band) {}

    // Insert a resting order. The matching engine is responsible for ensuring
    // it does not cross; tests verify the book is never crossed at rest.
    RejectReason insert(OrderId id, Side s, Price price, Qty qty, TimestampNs ts,
                        std::uint32_t owner = 0) {
        if (qty.v <= 0) return RejectReason::BadQty;
        if (!side(s).in_band(price)) return RejectReason::OutOfBand;
        if (id == kInvalidOrderId || index_.find(id) != nullptr) return RejectReason::DuplicateId;
        Order* o = pool_.alloc();
        if (o == nullptr) return RejectReason::NoCapacity;
        o->id = id; o->price = price; o->qty = qty; o->side = s; o->ts = ts; o->owner = owner;
        index_.insert(id, o);
        side(s).insert(o);
        return RejectReason::None;
    }

    RejectReason cancel(OrderId id) {
        Order* o = index_.find(id);
        if (o == nullptr) return RejectReason::UnknownId;
        erase_resting(o);
        return RejectReason::None;
    }

    // Reduce-only modify: queue position preserved. A reduce to zero or below
    // is a cancel in disguise and removes the order.
    RejectReason reduce(OrderId id, Qty by) {
        if (by.v <= 0) return RejectReason::BadQty;
        Order* o = index_.find(id);
        if (o == nullptr) return RejectReason::UnknownId;
        if (by >= o->qty) erase_resting(o);
        else side(o->side).reduce(o, by);
        return RejectReason::None;
    }

    [[nodiscard]] Order* find(OrderId id) noexcept { return index_.find(id); }

    // Engine-facing primitives: the engine already holds the Order*.
    void erase_resting(Order* o) noexcept {
        index_.erase(o->id);
        side(o->side).erase(o);
        pool_.release(o);
    }
    void reduce_resting(Order* o, Qty by) noexcept { side(o->side).reduce(o, by); }

    [[nodiscard]] BookSide& side(Side s) noexcept { return s == Side::Bid ? bids_ : asks_; }
    [[nodiscard]] const BookSide& side(Side s) const noexcept { return s == Side::Bid ? bids_ : asks_; }
    [[nodiscard]] PriceLevel* best_bid() noexcept { return bids_.best(); }
    [[nodiscard]] PriceLevel* best_ask() noexcept { return asks_.best(); }
    [[nodiscard]] const OrderPool& pool() const noexcept { return pool_; }
    [[nodiscard]] const OrderIndex& id_index() const noexcept { return index_; }

    // FNV-1a over the full visible book state, best level outward, FIFO within
    // each level. Two books hash equal iff every order rests at the same place
    // in the same sequence -- the determinism test's flagship comparison.
    [[nodiscard]] std::uint64_t state_hash() const {
        std::uint64_t h = 1469598103934665603ull;
        auto mix = [&h](std::uint64_t x) {
            for (int i = 0; i < 8; ++i) {
                h ^= (x >> (i * 8)) & 0xFF;
                h *= 1099511628211ull;
            }
        };
        for (Side s : {Side::Bid, Side::Ask}) {
            mix(static_cast<std::uint64_t>(s));
            side(s).for_each_level([&](const PriceLevel& lvl) {
                mix(static_cast<std::uint64_t>(lvl.price.v));
                for (const Order* o = lvl.head; o != nullptr; o = o->next) {
                    mix(o->id.v);
                    mix(static_cast<std::uint64_t>(o->qty.v));
                }
            });
        }
        return h;
    }

private:
    OrderPool  pool_;
    OrderIndex index_;
    BookSide   bids_;
    BookSide   asks_;
};

} // namespace lob
