// itch_encode.hpp -- ITCH 5.0 message encoders (inverse of the parsers).
//
// Used by the parser round-trip test and to synthesize ITCH streams for the
// replay self-check and the fuzz seed corpus. Each encoder appends one
// length-framed message (2-byte BE prefix + body) to a byte vector, using the
// same store_be primitives the parser reads back with. The encoders are not on
// any production path -- real ITCH comes from NASDAQ -- so they live apart from
// the parser proper.
#pragma once

#include "itch_messages.hpp"
#include "itch_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace lob::itch {

class Encoder {
public:
    explicit Encoder(std::vector<std::byte>& out) : out_(out) {}

    void add(const SystemEvent& m) {
        auto* b = frame('S', 12);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        b[11] = static_cast<std::byte>(m.event_code);
    }
    void add(const StockDirectory& m) {
        auto* b = frame('R', 39);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        std::memcpy(b + 11, m.stock.data(), m.stock.size());
        store_be<std::uint32_t>(b + 19, m.round_lot_size);
        // Remaining directory fields are not modeled; leave them zero.
    }
    void add(const AddOrder& m) {
        auto* b = frame(m.has_mpid ? 'F' : 'A', m.has_mpid ? 40 : 36);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
        b[19] = static_cast<std::byte>(m.side);
        store_be<std::uint32_t>(b + 20, m.shares);
        std::memcpy(b + 24, m.stock.data(), m.stock.size());
        store_be<std::int32_t>(b + 32, m.price);
        if (m.has_mpid) std::memcpy(b + 36, m.mpid.data(), m.mpid.size());
    }
    void add(const OrderExecuted& m) {
        auto* b = frame('E', 31);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
        store_be<std::uint32_t>(b + 19, m.executed_shares);
        store_be<std::uint64_t>(b + 23, m.match_number);
    }
    void add(const OrderExecutedPrice& m) {
        auto* b = frame('C', 36);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
        store_be<std::uint32_t>(b + 19, m.executed_shares);
        store_be<std::uint64_t>(b + 23, m.match_number);
        b[31] = static_cast<std::byte>(m.printable);
        store_be<std::int32_t>(b + 32, m.price);
    }
    void add(const OrderCancel& m) {
        auto* b = frame('X', 23);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
        store_be<std::uint32_t>(b + 19, m.cancelled_shares);
    }
    void add(const OrderDelete& m) {
        auto* b = frame('D', 19);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
    }
    void add(const OrderReplace& m) {
        auto* b = frame('U', 35);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.original_ref);
        store_be<std::uint64_t>(b + 19, m.new_ref);
        store_be<std::uint32_t>(b + 27, m.shares);
        store_be<std::int32_t>(b + 31, m.price);
    }
    void add(const Trade& m) {
        auto* b = frame('P', 44);
        common(b, m.stock_locate, m.tracking_number, m.timestamp_ns);
        store_be<std::uint64_t>(b + 11, m.order_ref);
        b[19] = static_cast<std::byte>(m.side);
        store_be<std::uint32_t>(b + 20, m.shares);
        std::memcpy(b + 24, m.stock.data(), m.stock.size());
        store_be<std::int32_t>(b + 32, m.price);
        store_be<std::uint64_t>(b + 36, m.match_number);
    }

private:
    // Append a 2-byte length prefix + `len` zeroed body bytes; return body ptr.
    std::byte* frame(char type, std::uint16_t len) {
        const std::size_t base = out_.size();
        out_.resize(base + 2 + len);
        store_be<std::uint16_t>(out_.data() + base, len);
        std::byte* body = out_.data() + base + 2;
        body[0] = static_cast<std::byte>(type);
        return body;
    }
    static void common(std::byte* b, std::uint16_t locate, std::uint16_t track, std::uint64_t ts) {
        store_be<std::uint16_t>(b + 1, locate);
        store_be<std::uint16_t>(b + 3, track);
        store_be48(b + 5, ts);
    }
    std::vector<std::byte>& out_;
};

} // namespace lob::itch
