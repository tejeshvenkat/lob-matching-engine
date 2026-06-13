// itch_messages.hpp -- NASDAQ TotalView-ITCH 5.0 wire layouts + parsed structs.
//
// Two representations live here:
//   * the WIRE layout, documented as the on-the-wire byte offset/width of every
//     field (see the kWireLen table and the offset comments). ITCH is
//     big-endian and byte-packed: no padding, fields land on unaligned offsets
//     (e.g. an 8-byte order ref at offset 11). We never reinterpret_cast the
//     buffer into a struct -- that would be unaligned-access UB -- instead the
//     parser (itch_parser.hpp) pulls each field with memcpy + std::byteswap.
//   * the PARSED structs below, which are naturally aligned, host-endian, and
//     what the rest of the program consumes.
//
// Timestamps are 6-byte (48-bit) nanoseconds since midnight; prices are 4-byte
// fixed-point with 4 implied decimals (so 1234500 == $123.4500). We keep the
// raw integer price -- the book works in ticks, and $-conversion is display only.
//
// Reference: NASDAQ TotalView-ITCH 5.0 specification, section "Message Formats".
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace lob::itch {

enum class MsgType : char {
    SystemEvent        = 'S',
    StockDirectory     = 'R',
    AddOrder           = 'A',
    AddOrderMPID       = 'F',
    OrderExecuted      = 'E',
    OrderExecutedPrice = 'C',
    OrderCancel        = 'X',
    OrderDelete        = 'D',
    OrderReplace       = 'U',
    Trade              = 'P',
};

// On-wire message length (INCLUDING the 1-byte type, EXCLUDING the 2-byte
// BinaryFILE length prefix that frames each message in the file). 0 = a type
// this build does not model; the parser skips it by its framed length.
[[nodiscard]] inline std::size_t wire_len(char type) noexcept {
    switch (static_cast<MsgType>(type)) {
        case MsgType::SystemEvent:        return 12;
        case MsgType::StockDirectory:     return 39;
        case MsgType::AddOrder:           return 36;
        case MsgType::AddOrderMPID:       return 40;
        case MsgType::OrderExecuted:      return 31;
        case MsgType::OrderExecutedPrice: return 36;
        case MsgType::OrderCancel:        return 23;
        case MsgType::OrderDelete:        return 19;
        case MsgType::OrderReplace:       return 35;
        case MsgType::Trade:              return 44;
    }
    return 0;  // unknown/unmodeled: caller skips by the framed length
}

using Stock = std::array<char, 8>;  // space-padded ASCII ticker

// Build a wire Stock field from a C string (right-padded with spaces, as ITCH).
inline Stock make_stock(const char* s) {
    Stock out{};
    out.fill(' ');
    for (std::size_t i = 0; i < out.size() && s[i] != '\0'; ++i) out[i] = s[i];
    return out;
}

// ---- parsed (host-endian, aligned) message structs --------------------------

struct SystemEvent {        // 'S' off: locate@1 track@3 ts@5 code@11
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;   // 48-bit on wire
    char          event_code;
};

struct StockDirectory {     // 'R' off: ... ts@5 stock@11 ...
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    Stock         stock;
    std::uint32_t round_lot_size;
};

struct AddOrder {           // 'A'/'F' off: ref@11 side@19 shares@20 stock@24 price@32 [mpid@36]
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    char          side;       // 'B' buy / 'S' sell
    std::uint32_t shares;
    Stock         stock;
    std::int32_t  price;      // fixed-point, 4 implied decimals
    bool          has_mpid;   // true for 'F'
    std::array<char, 4> mpid; // attribution, 'F' only
};

struct OrderExecuted {      // 'E' off: ref@11 shares@19 match@23
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
};

struct OrderExecutedPrice { // 'C' off: ref@11 shares@19 match@23 printable@31 price@32
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint64_t match_number;
    char          printable;  // 'Y'/'N': did it print to the consolidated tape
    std::int32_t  price;
};

struct OrderCancel {        // 'X' off: ref@11 shares@19
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    std::uint32_t cancelled_shares;
};

struct OrderDelete {        // 'D' off: ref@11
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
};

struct OrderReplace {       // 'U' off: orig@11 new@19 shares@27 price@31
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t original_ref;
    std::uint64_t new_ref;
    std::uint32_t shares;
    std::int32_t  price;
};

struct Trade {              // 'P' off: ref@11 side@19 shares@20 stock@24 price@32 match@36
    std::uint16_t stock_locate;
    std::uint16_t tracking_number;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    char          side;
    std::uint32_t shares;
    Stock         stock;
    std::int32_t  price;
    std::uint64_t match_number;
};

} // namespace lob::itch
