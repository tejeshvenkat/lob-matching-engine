// itch_parser.hpp -- zero-allocation, bounds-checked ITCH 5.0 parser.
//
// "Zero-copy" here means: no buffer is allocated and no whole message is
// copied out; the parser reads each field directly from the caller's input
// span on demand. Reads go through load_be(), which memcpy's sizeof(T) bytes
// from a (possibly unaligned) offset and byte-swaps to host order -- so the
// parser is UBSan-clean on every architecture, unlike reinterpret_cast onto a
// packed struct.
//
// Framing: NASDAQ's BinaryFILE wraps every message in a 2-byte big-endian
// length prefix. run() walks a span of such frames and dispatches each to a
// handler. Every access is bounds-checked against the frame length AND the
// span length; a truncated or malformed frame is reported, never read past.
// This is what makes fuzz_itch safe: arbitrary mutated bytes can only produce
// "unknown" or "incomplete", never an out-of-bounds read.
//
// byteswap note: std::byteswap is C++23; this project is C++20, so we use a
// small portable constexpr bswap (lowered to a single BSWAP/REV by every
// optimizing compiler).
#pragma once

#include "itch_messages.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace lob::itch {

template <class T>
[[nodiscard]] constexpr T bswap(T v) noexcept {
    static_assert(std::is_integral_v<T>);
    if constexpr (sizeof(T) == 1) {
        return v;
    } else {
        using U = std::make_unsigned_t<T>;
        U u = static_cast<U>(v);
        U r = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) { r = static_cast<U>((r << 8) | (u & 0xFF)); u = static_cast<U>(u >> 8); }
        return static_cast<T>(r);
    }
}

template <class T>
[[nodiscard]] T load_be(const std::byte* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof(T));
    if constexpr (std::endian::native == std::endian::little) v = bswap(v);
    return v;
}

// 6-byte (48-bit) big-endian timestamp; read explicitly so it is correct on
// either host endianness.
[[nodiscard]] inline std::uint64_t load_be48(const std::byte* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 6; ++i) v = (v << 8) | std::to_integer<std::uint64_t>(p[i]);
    return v;
}

template <class T>
inline void store_be(std::byte* p, T v) noexcept {
    if constexpr (std::endian::native == std::endian::little) v = bswap(v);
    std::memcpy(p, &v, sizeof(T));
}

inline void store_be48(std::byte* p, std::uint64_t v) noexcept {
    for (int i = 5; i >= 0; --i) { p[i] = static_cast<std::byte>(v & 0xFF); v >>= 8; }
}

inline Stock load_stock(const std::byte* p) noexcept {
    Stock s{};
    std::memcpy(s.data(), p, s.size());
    return s;
}

// ---- per-type parsers: precondition is len >= wire_len(type), enforced by run()

inline SystemEvent parse_system_event(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3),
            load_be48(m + 5), static_cast<char>(m[11])};
}
inline StockDirectory parse_stock_directory(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3),
            load_be48(m + 5), load_stock(m + 11), load_be<std::uint32_t>(m + 19)};
}
inline AddOrder parse_add_order(const std::byte* m, bool mpid) noexcept {
    AddOrder a{};
    a.stock_locate = load_be<std::uint16_t>(m + 1);
    a.tracking_number = load_be<std::uint16_t>(m + 3);
    a.timestamp_ns = load_be48(m + 5);
    a.order_ref = load_be<std::uint64_t>(m + 11);
    a.side = static_cast<char>(m[19]);
    a.shares = load_be<std::uint32_t>(m + 20);
    a.stock = load_stock(m + 24);
    a.price = load_be<std::int32_t>(m + 32);
    a.has_mpid = mpid;
    if (mpid) std::memcpy(a.mpid.data(), m + 36, a.mpid.size());
    return a;
}
inline OrderExecuted parse_order_executed(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11), load_be<std::uint32_t>(m + 19), load_be<std::uint64_t>(m + 23)};
}
inline OrderExecutedPrice parse_order_executed_price(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11), load_be<std::uint32_t>(m + 19), load_be<std::uint64_t>(m + 23),
            static_cast<char>(m[31]), load_be<std::int32_t>(m + 32)};
}
inline OrderCancel parse_order_cancel(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11), load_be<std::uint32_t>(m + 19)};
}
inline OrderDelete parse_order_delete(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11)};
}
inline OrderReplace parse_order_replace(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11), load_be<std::uint64_t>(m + 19),
            load_be<std::uint32_t>(m + 27), load_be<std::int32_t>(m + 31)};
}
inline Trade parse_trade(const std::byte* m) noexcept {
    return {load_be<std::uint16_t>(m + 1), load_be<std::uint16_t>(m + 3), load_be48(m + 5),
            load_be<std::uint64_t>(m + 11), static_cast<char>(m[19]), load_be<std::uint32_t>(m + 20),
            load_stock(m + 24), load_be<std::int32_t>(m + 32), load_be<std::uint64_t>(m + 36)};
}

// Default handler: every callback is a no-op. Derive and override the few you
// need. The fuzz harness uses this base directly (parse, discard).
struct NullHandler {
    void on_system_event(const SystemEvent&) {}
    void on_stock_directory(const StockDirectory&) {}
    void on_add(const AddOrder&) {}
    void on_executed(const OrderExecuted&) {}
    void on_executed_price(const OrderExecutedPrice&) {}
    void on_cancel(const OrderCancel&) {}
    void on_delete(const OrderDelete&) {}
    void on_replace(const OrderReplace&) {}
    void on_trade(const Trade&) {}
    // Unmodeled type, or a frame too short to hold its declared message.
    void on_skipped(char /*type*/, std::size_t /*frame_len*/) {}
};

struct RunStats {
    std::uint64_t messages = 0;   // dispatched to a typed handler
    std::uint64_t skipped = 0;    // unknown type or short frame
    std::size_t   consumed = 0;   // bytes fully processed; tail beyond is incomplete
};

// Parse every complete length-framed message in `data`, dispatching to handler.
// Stops at the first incomplete frame and reports how many bytes were consumed,
// so a chunked reader can carry the tail forward.
template <class Handler>
RunStats run(std::span<const std::byte> data, Handler& h) {
    RunStats st;
    std::size_t off = 0;
    const std::size_t n = data.size();
    while (off + 2 <= n) {
        const std::uint16_t frame = load_be<std::uint16_t>(data.data() + off);
        if (off + 2 + frame > n) break;            // incomplete: need more bytes
        const std::byte* m = data.data() + off + 2;
        const std::size_t flen = frame;
        if (flen < 1) {                            // empty frame: nothing to type
            ++st.skipped;
        } else {
            const char type = static_cast<char>(m[0]);
            const std::size_t need = wire_len(type);
            if (need == 0 || flen < need) {
                h.on_skipped(type, flen);          // unknown type, or truncated within frame
                ++st.skipped;
            } else {
                switch (static_cast<MsgType>(type)) {
                    case MsgType::SystemEvent:        h.on_system_event(parse_system_event(m)); break;
                    case MsgType::StockDirectory:     h.on_stock_directory(parse_stock_directory(m)); break;
                    case MsgType::AddOrder:           h.on_add(parse_add_order(m, false)); break;
                    case MsgType::AddOrderMPID:       h.on_add(parse_add_order(m, true)); break;
                    case MsgType::OrderExecuted:      h.on_executed(parse_order_executed(m)); break;
                    case MsgType::OrderExecutedPrice: h.on_executed_price(parse_order_executed_price(m)); break;
                    case MsgType::OrderCancel:        h.on_cancel(parse_order_cancel(m)); break;
                    case MsgType::OrderDelete:        h.on_delete(parse_order_delete(m)); break;
                    case MsgType::OrderReplace:       h.on_replace(parse_order_replace(m)); break;
                    case MsgType::Trade:              h.on_trade(parse_trade(m)); break;
                }
                ++st.messages;
            }
        }
        off += 2 + frame;
        st.consumed = off;
    }
    return st;
}

} // namespace lob::itch
