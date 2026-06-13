// types.hpp -- strong scalar types for the order book.
//
// Why integer ticks and not doubles
// ---------------------------------
// Prices in the book are compared for exact equality (level lookup, crossing
// tests) and used as array indices. Floating point makes both operations
// wrong-by-construction: 0.1 has no binary representation, accumulated
// arithmetic drifts, and two "equal" prices can differ in the last ulp. So a
// Price is an int64_t count of ticks and a Qty an int64_t count of shares;
// every comparison is exact and there is nothing to round, ever. Doubles are
// quarantined to the backtester's analytics (Sharpe, sigma), which never feed
// back into matching.
//
// Why strong typedefs and not aliases
// -----------------------------------
// Price, Qty, OrderId and TimestampNs are all 64-bit integers; with plain
// aliases the compiler will happily let a quantity be passed where a price is
// expected. The Tagged<> wrapper below makes that a type error while staying a
// trivially-copyable register-sized value -- it compiles to exactly the same
// code as a raw int64_t.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace lob {

template <class Rep, class Tag>
struct Tagged {
    Rep v{};

    constexpr Tagged() = default;
    constexpr explicit Tagged(Rep value) noexcept : v(value) {}

    [[nodiscard]] constexpr Rep value() const noexcept { return v; }
    friend constexpr auto operator<=>(Tagged, Tagged) = default;

    // Same-type arithmetic only; mixed-type expressions stay type errors.
    constexpr Tagged& operator+=(Tagged o) noexcept { v += o.v; return *this; }
    constexpr Tagged& operator-=(Tagged o) noexcept { v -= o.v; return *this; }
    friend constexpr Tagged operator+(Tagged a, Tagged b) noexcept { return Tagged{a.v + b.v}; }
    friend constexpr Tagged operator-(Tagged a, Tagged b) noexcept { return Tagged{a.v - b.v}; }
};

using Price       = Tagged<std::int64_t,  struct PriceTag>;       // integer ticks
using Qty         = Tagged<std::int64_t,  struct QtyTag>;         // shares
using OrderId     = Tagged<std::uint64_t, struct OrderIdTag>;
using TimestampNs = Tagged<std::int64_t,  struct TimestampTag>;   // ns since epoch/midnight

enum class Side : std::uint8_t { Bid = 0, Ask = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Bid ? Side::Ask : Side::Bid;
}

inline constexpr OrderId kInvalidOrderId{0};  // ITCH order refs are >= 1

// One executed fill. Trade price is ALWAYS the resting (maker) order's price:
// the aggressor pays the price that was already displayed, never its own limit.
struct Trade {
    OrderId     maker_id;
    OrderId     taker_id;
    Price       price;
    Qty         qty;
    TimestampNs ts;
    friend constexpr bool operator==(const Trade&, const Trade&) = default;
};

} // namespace lob

template <class Rep, class Tag>
struct std::hash<lob::Tagged<Rep, Tag>> {
    std::size_t operator()(lob::Tagged<Rep, Tag> t) const noexcept {
        return std::hash<Rep>{}(t.v);
    }
};
