// test_itch_parser.cpp -- ITCH 5.0 decode correctness and robustness.
//
//   * golden:     a hand-written raw AddOrder byte sequence (explicit hex)
//                 decoded against known field values. This is independent of
//                 our own encoder, so it catches a wrong field offset that an
//                 encode-then-decode round trip would hide.
//   * round-trip: every modeled type encoded then decoded compares equal.
//   * truncation: a stream cut at every byte length never crashes, never reads
//                 out of bounds, and never dispatches a partial message.
//   * unknown:    an unmodeled type is skipped by its frame length and parsing
//                 of surrounding messages continues.
#include "lob/itch/itch_book_builder.hpp"
#include "lob/itch/itch_encode.hpp"
#include "lob/itch/itch_parser.hpp"
#include "test.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <vector>

using namespace lob::itch;

namespace {

// A handler that records the last message of each type and counts dispatches.
struct Recorder : NullHandler {
    int sys = 0, dir = 0, add = 0, exec = 0, execp = 0, can = 0, del = 0, rep = 0, trd = 0, skip = 0;
    SystemEvent last_sys{}; StockDirectory last_dir{}; AddOrder last_add{};
    OrderExecuted last_exec{}; OrderExecutedPrice last_execp{}; OrderCancel last_can{};
    OrderDelete last_del{}; OrderReplace last_rep{}; Trade last_trd{};

    void on_system_event(const SystemEvent& m) { ++sys; last_sys = m; }
    void on_stock_directory(const StockDirectory& m) { ++dir; last_dir = m; }
    void on_add(const AddOrder& m) { ++add; last_add = m; }
    void on_executed(const OrderExecuted& m) { ++exec; last_exec = m; }
    void on_executed_price(const OrderExecutedPrice& m) { ++execp; last_execp = m; }
    void on_cancel(const OrderCancel& m) { ++can; last_can = m; }
    void on_delete(const OrderDelete& m) { ++del; last_del = m; }
    void on_replace(const OrderReplace& m) { ++rep; last_rep = m; }
    void on_trade(const Trade& m) { ++trd; last_trd = m; }
    void on_skipped(char, std::size_t) { ++skip; }
};

std::span<const std::byte> as_span(const std::vector<std::byte>& v) {
    return {v.data(), v.size()};
}

} // namespace

TEST(golden_add_order_raw_bytes) {
    // Frame length 0x0024 = 36, then a hand-assembled AddOrder ('A').
    const unsigned char raw[] = {
        0x00, 0x24,                                     // frame length = 36
        0x41,                                           // 'A'
        0x00, 0x01,                                     // stock_locate = 1
        0x00, 0x02,                                     // tracking_number = 2
        0x00, 0x00, 0x00, 0x00, 0x00, 0xFF,             // timestamp = 255 ns
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, // order_ref
        0x42,                                           // side 'B'
        0x00, 0x00, 0x00, 0x64,                         // shares = 100
        0x41, 0x41, 0x50, 0x4C, 0x20, 0x20, 0x20, 0x20, // "AAPL    "
        0x00, 0x12, 0xD6, 0x44,                         // price = 1234500 ($123.4500)
    };
    std::vector<std::byte> buf(sizeof raw);
    for (std::size_t i = 0; i < sizeof raw; ++i) buf[i] = static_cast<std::byte>(raw[i]);

    Recorder rec;
    const RunStats st = run(as_span(buf), rec);
    CHECK(st.messages == 1);
    CHECK(st.skipped == 0);
    CHECK(st.consumed == buf.size());
    REQUIRE(rec.add == 1);
    CHECK(rec.last_add.stock_locate == 1);
    CHECK(rec.last_add.tracking_number == 2);
    CHECK(rec.last_add.timestamp_ns == 255);
    CHECK(rec.last_add.order_ref == 0x1122334455667788ull);
    CHECK(rec.last_add.side == 'B');
    CHECK(rec.last_add.shares == 100);
    CHECK(rec.last_add.stock == make_stock("AAPL"));
    CHECK(rec.last_add.price == 1234500);
    CHECK(!rec.last_add.has_mpid);
}

TEST(round_trip_all_types) {
    std::vector<std::byte> buf;
    Encoder enc(buf);

    SystemEvent se{1, 2, 100, 'O'};
    StockDirectory sd{3, 4, 200, make_stock("MSFT"), 100};
    AddOrder a{5, 6, 300, 0xABCDEF01, 'S', 250, make_stock("AAPL"), 1500000, false, {}};
    AddOrder af{7, 8, 400, 0xDEADBEEF, 'B', 75, make_stock("NVDA"), 9990000, true, {'M','M','X','Y'}};
    OrderExecuted oe{9, 10, 500, 0xABCDEF01, 50, 0x1111};
    OrderExecutedPrice oc{11, 12, 600, 0xABCDEF01, 25, 0x2222, 'Y', 1499900};
    OrderCancel ox{13, 14, 700, 0xDEADBEEF, 10};
    OrderDelete od{15, 16, 800, 0xDEADBEEF};
    OrderReplace ou{17, 18, 900, 0xABCDEF01, 0xFEEDFACE, 175, 1500100};
    Trade tp{19, 20, 1000, 0x9999, 'B', 500, make_stock("TSLA"), 2500000, 0x3333};

    enc.add(se); enc.add(sd); enc.add(a); enc.add(af); enc.add(oe);
    enc.add(oc); enc.add(ox); enc.add(od); enc.add(ou); enc.add(tp);

    Recorder rec;
    const RunStats st = run(as_span(buf), rec);
    CHECK(st.consumed == buf.size());
    CHECK(st.skipped == 0);
    CHECK(st.messages == 10);

    REQUIRE(rec.sys == 1); CHECK(rec.last_sys.event_code == 'O'); CHECK(rec.last_sys.timestamp_ns == 100);
    REQUIRE(rec.dir == 1); CHECK(rec.last_dir.stock == make_stock("MSFT")); CHECK(rec.last_dir.round_lot_size == 100);
    REQUIRE(rec.add == 2);  // 'A' and 'F' both dispatch to on_add
    CHECK(rec.last_add.has_mpid);
    CHECK(rec.last_add.mpid == (std::array<char,4>{'M','M','X','Y'}));
    CHECK(rec.last_add.price == 9990000);
    REQUIRE(rec.exec == 1); CHECK(rec.last_exec.executed_shares == 50); CHECK(rec.last_exec.match_number == 0x1111);
    REQUIRE(rec.execp == 1); CHECK(rec.last_execp.printable == 'Y'); CHECK(rec.last_execp.price == 1499900);
    REQUIRE(rec.can == 1); CHECK(rec.last_can.cancelled_shares == 10);
    REQUIRE(rec.del == 1); CHECK(rec.last_del.order_ref == 0xDEADBEEF);
    REQUIRE(rec.rep == 1); CHECK(rec.last_rep.new_ref == 0xFEEDFACE); CHECK(rec.last_rep.price == 1500100);
    REQUIRE(rec.trd == 1); CHECK(rec.last_trd.stock == make_stock("TSLA")); CHECK(rec.last_trd.shares == 500);
}

TEST(truncation_at_every_length_is_safe) {
    std::vector<std::byte> buf;
    Encoder enc(buf);
    enc.add(SystemEvent{1, 0, 1, 'O'});
    enc.add(AddOrder{1, 0, 2, 42, 'B', 100, make_stock("AAPL"), 1000, false, {}});
    enc.add(OrderExecuted{1, 0, 3, 42, 100, 7});

    // Every prefix length: no crash, consumed never exceeds the prefix, and the
    // number dispatched matches exactly the complete frames in that prefix.
    for (std::size_t len = 0; len <= buf.size(); ++len) {
        Recorder rec;
        const RunStats st = run({buf.data(), len}, rec);
        CHECK(st.consumed <= len);
        const std::uint64_t dispatched = static_cast<std::uint64_t>(
            rec.sys + rec.add + rec.exec + rec.skip);
        CHECK(dispatched == st.messages + st.skipped);
        // Consumed bytes always end on a frame boundary.
        CHECK(st.consumed == 0 || st.consumed == 14 || st.consumed == 14 + 38
              || st.consumed == 14 + 38 + 33);
    }
}

TEST(unknown_type_skipped_parsing_continues) {
    std::vector<std::byte> buf;
    Encoder enc(buf);
    enc.add(SystemEvent{1, 0, 1, 'O'});
    // Hand-frame an unmodeled type 'Z' with a 5-byte body.
    const std::size_t base = buf.size();
    buf.resize(base + 2 + 5);
    store_be<std::uint16_t>(buf.data() + base, 5);
    buf[base + 2] = static_cast<std::byte>('Z');
    enc.add(OrderDelete{1, 0, 2, 99});

    Recorder rec;
    const RunStats st = run(as_span(buf), rec);
    CHECK(st.consumed == buf.size());
    CHECK(rec.sys == 1);
    CHECK(rec.del == 1);
    CHECK(rec.skip == 1);          // the 'Z' frame
    CHECK(st.messages == 2);
    CHECK(st.skipped == 1);
}

TEST(book_builder_reconstructs_and_ledger_balances) {
    // A self-contained ITCH stream for one symbol, exercising add / partial
    // execute / cancel / delete / replace, then check the rebuilt book and the
    // share-conservation ledger.
    std::vector<std::byte> buf;
    Encoder enc(buf);
    enc.add(StockDirectory{7, 0, 1, make_stock("AAPL"), 100});
    enc.add(StockDirectory{9, 0, 1, make_stock("MSFT"), 100});       // a second symbol, ignored
    enc.add(AddOrder{7, 0, 2, 100, 'B', 500, make_stock("AAPL"), 1500000, false, {}});  // bid 150.00
    enc.add(AddOrder{7, 0, 3, 200, 'S', 300, make_stock("AAPL"), 1510000, false, {}});  // ask 151.00
    enc.add(AddOrder{9, 0, 4, 999, 'B', 999, make_stock("MSFT"), 4000000, false, {}});  // other symbol
    enc.add(OrderExecuted{7, 0, 5, 100, 200, 1});       // bid 100: 200 of 500 executed -> 300 left
    enc.add(OrderCancel{7, 0, 6, 200, 100});            // ask 200: cancel 100 of 300 -> 200 left
    enc.add(AddOrder{7, 0, 7, 300, 'S', 400, make_stock("AAPL"), 1510000, false, {}});  // join ask 151
    enc.add(OrderDelete{7, 0, 8, 300});                 // delete the 400 just added
    enc.add(OrderReplace{7, 0, 9, 100, 101, 250, 1499000});  // bid 100->101, 300 left becomes 250 @ 149.90

    lob::BookConfig cfg;
    cfg.base = lob::Price{1490000};
    cfg.band = std::size_t{1} << 16;
    cfg.max_orders = 1024;
    BookBuilder b(make_stock("AAPL"), cfg);
    const RunStats st = run(as_span(buf), b);
    CHECK(st.consumed == buf.size());
    REQUIRE(b.have_locate());
    CHECK(b.locate() == 7);

    // Bid: ref 101 @ 149.90 (1499000), 250 shares. Ask: ref 200 @ 151.00, 200 shares.
    const lob::PriceLevel* bb = b.book().best_bid();
    const lob::PriceLevel* ba = b.book().best_ask();
    REQUIRE(bb != nullptr); REQUIRE(ba != nullptr);
    CHECK(bb->price == lob::Price{1499000});
    CHECK(bb->total_qty == lob::Qty{250});
    CHECK(ba->price == lob::Price{1510000});
    CHECK(ba->total_qty == lob::Qty{200});
    CHECK(b.book().find(lob::OrderId{100}) == nullptr);   // replaced away
    CHECK(b.book().find(lob::OrderId{300}) == nullptr);   // deleted
    CHECK(b.book().find(lob::OrderId{999}) == nullptr);   // other symbol never admitted

    // Ledger: added = 500 + 300 + 400 + 250(replace-new) = 1450.
    CHECK(b.added() == 1450);
    CHECK(b.executed() == 200);
    CHECK(b.cancelled() == 100);
    CHECK(b.deleted_remaining() == 400 + 300);       // D removed 400, U removed 300 remaining of ref 100
    CHECK(b.resting_shares() == 250 + 200);
    CHECK(b.ledger_balances());
}

TEST(frame_too_short_for_declared_type_is_skipped) {
    // A frame that claims type 'A' (needs 36) but is only 10 bytes: must be
    // skipped without reading past the frame, and the next message still parses.
    std::vector<std::byte> buf;
    const std::size_t base = buf.size();
    buf.resize(base + 2 + 10);
    store_be<std::uint16_t>(buf.data() + base, 10);
    buf[base + 2] = static_cast<std::byte>('A');
    Encoder enc(buf);
    enc.add(OrderDelete{1, 0, 2, 99});

    Recorder rec;
    const RunStats st = run(as_span(buf), rec);
    CHECK(rec.skip == 1);
    CHECK(rec.del == 1);
    CHECK(st.consumed == buf.size());
}
