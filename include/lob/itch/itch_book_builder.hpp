// itch_book_builder.hpp -- reconstruct an L3 book from an ITCH 5.0 event stream.
//
// ITCH is a record of what ALREADY happened on the exchange: Add messages are
// displayed resting orders, Executed/Cancel/Delete messages are the outcomes of
// matching that the exchange performed. So replay does NOT run our matching
// engine -- it applies the events directly to an OrderBook keyed by ITCH order
// reference number (used verbatim as our OrderId). This is the standard way to
// rebuild a book from market data.
//
// We filter to one symbol: the Stock Directory (R) messages give us the
// stock_locate for the requested ticker, and thereafter only Add/Trade for that
// locate are admitted. Order-modifying messages (E/C/X/D/U) carry only the
// order ref, not the symbol, so we apply them iff the ref is one we added --
// refs are unique per day across the whole feed, so this cleanly ignores other
// symbols' orders.
//
// Cross-check ledger (verified in tests, printed by the replay tool):
//     added = executed + cancelled + deleted_remaining + resting
// Every share added to the book must leave by exactly one path or still rest.
#pragma once

#include "../order_book.hpp"
#include "itch_messages.hpp"
#include "itch_parser.hpp"

#include <algorithm>
#include <cstdint>

namespace lob::itch {

class BookBuilder : public NullHandler {
public:
    BookBuilder(Stock target, const BookConfig& cfg)
        : target_(target), book_(cfg) {}

    void on_stock_directory(const StockDirectory& m) {
        if (m.stock == target_) { locate_ = m.stock_locate; have_locate_ = true; }
    }

    void on_add(const AddOrder& m) {
        if (!admit(m.stock_locate)) return;
        if (m.order_ref == 0) { ++bad_ref_; return; }
        const Side s = m.side == 'B' ? Side::Bid : Side::Ask;
        const RejectReason r = book_.insert(OrderId{m.order_ref}, s, Price{m.price},
                                            Qty{static_cast<std::int64_t>(m.shares)},
                                            TimestampNs{static_cast<std::int64_t>(m.timestamp_ns)});
        if (r == RejectReason::None) added_ += m.shares;
        else if (r == RejectReason::OutOfBand) ++out_of_band_;
        else ++rejected_;
    }

    void on_executed(const OrderExecuted& m) { execute(m.order_ref, m.executed_shares); }
    void on_executed_price(const OrderExecutedPrice& m) { execute(m.order_ref, m.executed_shares); }

    void on_cancel(const OrderCancel& m) {
        Order* o = book_.find(OrderId{m.order_ref});
        if (o == nullptr) return;  // not our symbol (or already gone)
        const std::int64_t take = std::min<std::int64_t>(m.cancelled_shares, o->qty.v);
        cancelled_ += static_cast<std::uint64_t>(take);
        book_.reduce(OrderId{m.order_ref}, Qty{take});
    }

    void on_delete(const OrderDelete& m) {
        Order* o = book_.find(OrderId{m.order_ref});
        if (o == nullptr) return;
        deleted_remaining_ += static_cast<std::uint64_t>(o->qty.v);
        book_.cancel(OrderId{m.order_ref});
    }

    void on_replace(const OrderReplace& m) {
        Order* o = book_.find(OrderId{m.original_ref});
        if (o == nullptr) return;  // not our symbol
        const Side s = o->side;
        deleted_remaining_ += static_cast<std::uint64_t>(o->qty.v);
        book_.cancel(OrderId{m.original_ref});
        if (m.new_ref == 0) { ++bad_ref_; return; }
        const RejectReason r = book_.insert(OrderId{m.new_ref}, s, Price{m.price},
                                            Qty{static_cast<std::int64_t>(m.shares)},
                                            TimestampNs{static_cast<std::int64_t>(m.timestamp_ns)});
        if (r == RejectReason::None) added_ += m.shares;
        else if (r == RejectReason::OutOfBand) ++out_of_band_;
        else ++rejected_;
    }

    void on_trade(const Trade& m) {
        if (admit(m.stock_locate)) hidden_trade_shares_ += m.shares;  // non-displayed: no book change
    }

    [[nodiscard]] OrderBook& book() noexcept { return book_; }
    [[nodiscard]] bool have_locate() const noexcept { return have_locate_; }
    [[nodiscard]] std::uint16_t locate() const noexcept { return locate_; }

    [[nodiscard]] std::uint64_t added() const noexcept { return added_; }
    [[nodiscard]] std::uint64_t executed() const noexcept { return executed_; }
    [[nodiscard]] std::uint64_t cancelled() const noexcept { return cancelled_; }
    [[nodiscard]] std::uint64_t deleted_remaining() const noexcept { return deleted_remaining_; }
    [[nodiscard]] std::uint64_t hidden_trade_shares() const noexcept { return hidden_trade_shares_; }
    [[nodiscard]] std::uint64_t out_of_band() const noexcept { return out_of_band_; }
    [[nodiscard]] std::uint64_t rejected() const noexcept { return rejected_; }
    [[nodiscard]] std::uint64_t bad_ref() const noexcept { return bad_ref_; }

    [[nodiscard]] std::uint64_t resting_shares() const noexcept {
        return static_cast<std::uint64_t>(book_.side(Side::Bid).total_qty().v +
                                          book_.side(Side::Ask).total_qty().v);
    }

    // The conservation identity. True iff every added share is accounted for.
    [[nodiscard]] bool ledger_balances() const noexcept {
        return added_ == executed_ + cancelled_ + deleted_remaining_ + resting_shares();
    }

private:
    [[nodiscard]] bool admit(std::uint16_t locate) const noexcept {
        return have_locate_ && locate == locate_;
    }

    void execute(std::uint64_t ref, std::uint32_t shares) {
        Order* o = book_.find(OrderId{ref});
        if (o == nullptr) return;  // execution against another symbol's order
        const std::int64_t take = std::min<std::int64_t>(shares, o->qty.v);
        executed_ += static_cast<std::uint64_t>(take);
        book_.reduce(OrderId{ref}, Qty{take});  // removes the order if it hits zero
    }

    Stock         target_;
    OrderBook     book_;
    std::uint16_t locate_ = 0;
    bool          have_locate_ = false;

    std::uint64_t added_ = 0, executed_ = 0, cancelled_ = 0, deleted_remaining_ = 0;
    std::uint64_t hidden_trade_shares_ = 0;
    std::uint64_t out_of_band_ = 0, rejected_ = 0, bad_ref_ = 0;
};

} // namespace lob::itch
