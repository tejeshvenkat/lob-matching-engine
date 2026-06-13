// test_matching_semantics.cpp -- every rule in matching_engine.hpp, plus the
// oracle test: a randomized op stream driven simultaneously through the
// array+bitmap engine and the std::map baseline (two independent
// implementations of the same rules). After EVERY operation the reject codes,
// fill quantities and best quotes must agree; the books must hash identical
// and the trade tapes compare element-equal at the end. FIFO fairness falls
// out: any priority-order divergence shows up as a different maker id in some
// tape row within a few ops.
#include "lob/matching_engine.hpp"
#include "baseline/map_book.hpp"
#include "test.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <unordered_map>
#include <vector>

using namespace lob;

namespace {

MatchingEngine make_engine(bool stp = false) {
    EngineConfig cfg;
    cfg.book.band = std::size_t{1} << 13;
    cfg.book.max_orders = std::size_t{1} << 16;
    cfg.self_trade_prevention = stp;
    return MatchingEngine(cfg);
}

std::vector<std::uint64_t> level_ids(const PriceLevel* lvl) {
    std::vector<std::uint64_t> ids;
    for (const Order* o = lvl == nullptr ? nullptr : lvl->head; o != nullptr; o = o->next)
        ids.push_back(o->id.v);
    return ids;
}

} // namespace

TEST(price_time_priority) {
    MatchingEngine eng = make_engine();
    // Asks: id 1 then id 2 at 101 (FIFO pair), id 3 at 102 (worse price).
    eng.add_limit(OrderId{1}, Side::Ask, Price{101}, Qty{5}, TimestampNs{1});
    eng.add_limit(OrderId{2}, Side::Ask, Price{101}, Qty{5}, TimestampNs{2});
    eng.add_limit(OrderId{3}, Side::Ask, Price{102}, Qty{5}, TimestampNs{3});

    const ExecResult r = eng.add_limit(OrderId{9}, Side::Bid, Price{102}, Qty{12}, TimestampNs{4});
    CHECK(r.filled == Qty{12});
    CHECK(!r.rested);
    REQUIRE(eng.tape().size() == 3);
    // Better price first (101 before 102); FIFO within 101 (id 1 before id 2).
    // Maker price rule: the taker bid 102 but pays 101 on the first two fills.
    CHECK(eng.tape()[0] == (Trade{OrderId{1}, OrderId{9}, Price{101}, Qty{5}, TimestampNs{4}}));
    CHECK(eng.tape()[1] == (Trade{OrderId{2}, OrderId{9}, Price{101}, Qty{5}, TimestampNs{4}}));
    CHECK(eng.tape()[2] == (Trade{OrderId{3}, OrderId{9}, Price{102}, Qty{2}, TimestampNs{4}}));
}

TEST(crossing_limit_rests_remainder) {
    MatchingEngine eng = make_engine();
    eng.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{4}, TimestampNs{1});
    const ExecResult r = eng.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{10}, TimestampNs{2});
    CHECK(r.filled == Qty{4});
    CHECK(r.rested);
    const PriceLevel* bb = eng.book().best_bid();
    REQUIRE(bb != nullptr);
    CHECK(bb->price == Price{100});
    CHECK(bb->total_qty == Qty{6});
    CHECK(eng.book().best_ask() == nullptr);
}

TEST(market_order_remainder_cancelled_never_rests) {
    MatchingEngine eng = make_engine();
    eng.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{3}, TimestampNs{1});
    eng.add_limit(OrderId{2}, Side::Ask, Price{105}, Qty{3}, TimestampNs{2});
    const ExecResult r = eng.add_market(OrderId{9}, Side::Bid, Qty{50}, TimestampNs{3});
    CHECK(r.filled == Qty{6});       // took everything available, across levels
    CHECK(!r.rested);
    CHECK(eng.book().best_bid() == nullptr);  // remainder died, nothing rests
    CHECK(eng.book().best_ask() == nullptr);  // side exhausted
    CHECK(eng.book().find(OrderId{9}) == nullptr);

    // Market into an empty opposite side: nothing happens at all.
    const ExecResult empty = eng.add_market(OrderId{10}, Side::Ask, Qty{5}, TimestampNs{4});
    CHECK(empty.filled == Qty{0});
    CHECK(eng.tape().size() == 2);
}

TEST(modify_reduce_keeps_queue_position) {
    MatchingEngine eng = make_engine();
    for (std::uint64_t id = 1; id <= 3; ++id)
        eng.add_limit(OrderId{id}, Side::Ask, Price{100}, Qty{10}, TimestampNs{static_cast<std::int64_t>(id)});
    CHECK(eng.modify(OrderId{2}, Price{100}, Qty{4}, TimestampNs{4}) == RejectReason::None);
    const std::vector<std::uint64_t> want{1, 2, 3};
    CHECK(level_ids(eng.book().best_ask()) == want);
    // First two fills must be maker 1 then maker 2: position was kept.
    eng.add_limit(OrderId{9}, Side::Bid, Price{100}, Qty{14}, TimestampNs{5});
    REQUIRE(eng.tape().size() == 2);
    CHECK(eng.tape()[0].maker_id == OrderId{1});
    CHECK(eng.tape()[1].maker_id == OrderId{2});
    CHECK(eng.tape()[1].qty == Qty{4});
}

TEST(modify_increase_or_reprice_loses_queue_position) {
    MatchingEngine eng = make_engine();
    for (std::uint64_t id = 1; id <= 3; ++id)
        eng.add_limit(OrderId{id}, Side::Ask, Price{100}, Qty{10}, TimestampNs{static_cast<std::int64_t>(id)});

    // Qty increase: 2 goes to the back of the 100 level.
    CHECK(eng.modify(OrderId{2}, Price{100}, Qty{15}, TimestampNs{4}) == RejectReason::None);
    const std::vector<std::uint64_t> want{1, 3, 2};
    CHECK(level_ids(eng.book().best_ask()) == want);

    // Price change: 1 moves to the 101 level; 100 keeps {3, 2}.
    CHECK(eng.modify(OrderId{1}, Price{101}, Qty{10}, TimestampNs{5}) == RejectReason::None);
    const std::vector<std::uint64_t> at100{3, 2};
    CHECK(level_ids(eng.book().best_ask()) == at100);
    CHECK(eng.book().find(OrderId{1})->price == Price{101});

    // Same price, same qty: a no-op keeps position.
    CHECK(eng.modify(OrderId{3}, Price{100}, Qty{10}, TimestampNs{6}) == RejectReason::None);
    CHECK(level_ids(eng.book().best_ask()) == at100);
}

TEST(modify_price_change_can_cross_immediately) {
    MatchingEngine eng = make_engine();
    eng.add_limit(OrderId{1}, Side::Ask, Price{105}, Qty{5}, TimestampNs{1});
    eng.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{5}, TimestampNs{2});
    // Repricing the bid to 105 makes it an aggressor: it must trade, not rest crossed.
    CHECK(eng.modify(OrderId{2}, Price{105}, Qty{5}, TimestampNs{3}) == RejectReason::None);
    REQUIRE(eng.tape().size() == 1);
    CHECK(eng.tape()[0] == (Trade{OrderId{1}, OrderId{2}, Price{105}, Qty{5}, TimestampNs{3}}));
    CHECK(eng.book().best_bid() == nullptr);
    CHECK(eng.book().best_ask() == nullptr);
}

TEST(cancel_of_filled_order_rejected_book_unchanged) {
    MatchingEngine eng = make_engine();
    eng.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{5}, TimestampNs{1});
    eng.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{5}, TimestampNs{2});  // fills 1 fully
    const std::uint64_t h = eng.book().state_hash();
    CHECK(eng.cancel(OrderId{1}) == RejectReason::UnknownId);
    CHECK(eng.modify(OrderId{1}, Price{99}, Qty{5}, TimestampNs{3}) == RejectReason::UnknownId);
    CHECK(eng.book().state_hash() == h);
}

TEST(zero_and_negative_qty_rejected_at_boundary) {
    MatchingEngine eng = make_engine();
    eng.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{5}, TimestampNs{1});
    const std::uint64_t h = eng.book().state_hash();
    CHECK(eng.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{0}, TimestampNs{2}).reject == RejectReason::BadQty);
    CHECK(eng.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{-3}, TimestampNs{2}).reject == RejectReason::BadQty);
    CHECK(eng.add_market(OrderId{2}, Side::Bid, Qty{0}, TimestampNs{2}).reject == RejectReason::BadQty);
    CHECK(eng.modify(OrderId{1}, Price{100}, Qty{0}, TimestampNs{2}) == RejectReason::BadQty);
    CHECK(eng.modify(OrderId{1}, Price{100}, Qty{-1}, TimestampNs{2}) == RejectReason::BadQty);
    CHECK(eng.book().state_hash() == h);
    CHECK(eng.tape().empty());
}

TEST(crossing_order_exhausts_entire_side) {
    MatchingEngine eng = make_engine();
    for (std::uint64_t id = 1; id <= 10; ++id)
        eng.add_limit(OrderId{id}, Side::Ask, Price{100 + static_cast<std::int64_t>(id)}, Qty{10},
                      TimestampNs{static_cast<std::int64_t>(id)});
    const ExecResult r = eng.add_limit(OrderId{99}, Side::Bid, Price{200}, Qty{150}, TimestampNs{11});
    CHECK(r.filled == Qty{100});
    CHECK(r.rested);  // 50 left over rests at 200
    CHECK(eng.book().best_ask() == nullptr);
    REQUIRE(eng.book().best_bid() != nullptr);
    CHECK(eng.book().best_bid()->price == Price{200});
    CHECK(eng.book().best_bid()->total_qty == Qty{50});
    CHECK(eng.tape().size() == 10);
}

TEST(self_trade_prevention_cancels_resting_oldest) {
    MatchingEngine eng = make_engine(/*stp=*/true);
    eng.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{5}, TimestampNs{1}, /*owner=*/7);
    eng.add_limit(OrderId{2}, Side::Ask, Price{100}, Qty{5}, TimestampNs{2}, /*owner=*/3);
    // Owner 7 aggresses into its own quote: id 1 is cancelled (no trade), then
    // the aggressor trades with owner 3's order behind it.
    const ExecResult r = eng.add_limit(OrderId{9}, Side::Bid, Price{100}, Qty{5}, TimestampNs{3}, /*owner=*/7);
    CHECK(r.filled == Qty{5});
    REQUIRE(eng.tape().size() == 1);
    CHECK(eng.tape()[0] == (Trade{OrderId{2}, OrderId{9}, Price{100}, Qty{5}, TimestampNs{3}}));
    REQUIRE(eng.stp_cancels().size() == 1);
    CHECK(eng.stp_cancels()[0] == OrderId{1});
    CHECK(eng.book().find(OrderId{1}) == nullptr);

    // With STP off (or owner 0) self-trades are allowed.
    MatchingEngine off = make_engine(/*stp=*/false);
    off.add_limit(OrderId{1}, Side::Ask, Price{100}, Qty{5}, TimestampNs{1}, 7);
    off.add_limit(OrderId{2}, Side::Bid, Price{100}, Qty{5}, TimestampNs{2}, 7);
    REQUIRE(off.tape().size() == 1);
    CHECK(off.tape()[0].maker_id == OrderId{1});
    CHECK(off.stp_cancels().empty());
}

TEST(share_conservation_adds_only_stream) {
    MatchingEngine eng = make_engine();
    std::mt19937_64 rng(7);
    std::unordered_map<std::uint64_t, std::int64_t> submitted;
    for (std::uint64_t id = 1; id <= 20'000; ++id) {
        const Side s = (rng() & 1) ? Side::Bid : Side::Ask;
        const std::int64_t q = 1 + static_cast<std::int64_t>(rng() % 100);
        if (rng() % 10 == 0) {
            eng.add_market(OrderId{id}, s, Qty{q}, TimestampNs{static_cast<std::int64_t>(id)});
        } else {
            const std::int64_t p = 5000 + static_cast<std::int64_t>(rng() % 41) - 20;
            eng.add_limit(OrderId{id}, s, Price{p}, Qty{q}, TimestampNs{static_cast<std::int64_t>(id)});
        }
        submitted[id] = q;
    }
    // Per-id ledger: filled (from tape, as maker or taker) + still-resting
    // must equal submitted for resting limits; never exceed it for anything.
    std::unordered_map<std::uint64_t, std::int64_t> filled;
    std::int64_t maker_total = 0, taker_total = 0;
    for (const Trade& t : eng.tape()) {
        CHECK(t.qty.v > 0);
        filled[t.maker_id.v] += t.qty.v;
        filled[t.taker_id.v] += t.qty.v;
        maker_total += t.qty.v;
        taker_total += t.qty.v;
    }
    CHECK(maker_total == taker_total);  // every share bought was sold
    std::int64_t resting_total = 0;
    for (const auto& [id, q] : submitted) {
        const Order* o = eng.book().find(OrderId{id});
        const std::int64_t rest = o == nullptr ? 0 : o->qty.v;
        resting_total += rest;
        CHECK(filled[id] + rest <= q);                    // nothing trades twice
        if (o != nullptr) CHECK(filled[id] + rest == q);  // resting limits conserve exactly
    }
    CHECK(resting_total == eng.book().side(Side::Bid).total_qty().v +
                           eng.book().side(Side::Ask).total_qty().v);
}

// ---- the oracle test ---------------------------------------------------------

namespace {

void oracle_stream(bool stp, std::uint64_t seed, int ops) {
    EngineConfig cfg;
    cfg.book.band = std::size_t{1} << 13;
    cfg.book.max_orders = std::size_t{1} << 16;
    cfg.self_trade_prevention = stp;
    MatchingEngine eng(cfg);
    baseline::MapBook oracle(cfg);

    std::mt19937_64 rng(seed);
    std::vector<std::uint64_t> live;       // ids both books currently rest
    std::unordered_map<std::uint64_t, std::size_t> live_pos;
    std::uint64_t next_id = 1;

    auto add_live = [&](std::uint64_t id) {
        live_pos[id] = live.size();
        live.push_back(id);
    };
    auto remove_live = [&](std::uint64_t id) {
        auto it = live_pos.find(id);
        if (it == live_pos.end()) return;
        const std::size_t pos = it->second;
        live_pos[live.back()] = pos;
        live[pos] = live.back();
        live.pop_back();
        live_pos.erase(id);
    };
    auto sync_after_fills = [&](std::size_t tape_before) {
        for (std::size_t k = tape_before; k < eng.tape().size(); ++k) {
            const Trade& t = eng.tape()[k];
            if (eng.book().find(t.maker_id) == nullptr) remove_live(t.maker_id.v);
        }
    };

    for (int i = 0; i < ops; ++i) {
        const std::uint64_t roll = rng() % 100;
        const TimestampNs ts{i};
        const std::size_t tape_before = eng.tape().size();
        const std::size_t stp_before = eng.stp_cancels().size();

        if (roll < 45 || live.empty()) {
            const Side s = (rng() & 1) ? Side::Bid : Side::Ask;
            const std::int64_t p = 5000 + static_cast<std::int64_t>(rng() % 61) - 30;
            const Qty q{1 + static_cast<std::int64_t>(rng() % 200)};
            const std::uint32_t owner = static_cast<std::uint32_t>(rng() % 4) + 1;
            const OrderId id{next_id++};
            const ExecResult a = eng.add_limit(id, s, Price{p}, q, ts, owner);
            const ExecResult b = oracle.add_limit(id, s, Price{p}, q, ts, owner);
            CHECK(a.reject == b.reject);
            CHECK(a.filled == b.filled);
            CHECK(a.rested == b.rested);
            if (a.rested) add_live(id.v);
        } else if (roll < 55) {
            const Side s = (rng() & 1) ? Side::Bid : Side::Ask;
            const Qty q{1 + static_cast<std::int64_t>(rng() % 300)};
            const std::uint32_t owner = static_cast<std::uint32_t>(rng() % 4) + 1;
            const OrderId id{next_id++};
            const ExecResult a = eng.add_market(id, s, q, ts, owner);
            const ExecResult b = oracle.add_market(id, s, q, ts, owner);
            CHECK(a.reject == b.reject);
            CHECK(a.filled == b.filled);
        } else if (roll < 80) {
            const std::uint64_t id = live[static_cast<std::size_t>(rng() % live.size())];
            const RejectReason a = eng.cancel(OrderId{id});
            const RejectReason b = oracle.cancel(OrderId{id});
            CHECK(a == b);
            if (a == RejectReason::None) remove_live(id);
        } else {
            const std::uint64_t id = live[static_cast<std::size_t>(rng() % live.size())];
            const std::int64_t p = 5000 + static_cast<std::int64_t>(rng() % 61) - 30;
            const Qty q{1 + static_cast<std::int64_t>(rng() % 200)};
            const RejectReason a = eng.modify(OrderId{id}, Price{p}, q, ts);
            const RejectReason b = oracle.modify(OrderId{id}, Price{p}, q, ts);
            CHECK(a == b);
            // The re-add path may have filled completely or been STP-eaten.
            if (eng.book().find(OrderId{id}) == nullptr) remove_live(id);
        }

        // Fills and STP cancels remove OTHER resting orders: reconcile.
        sync_after_fills(tape_before);
        for (std::size_t k = stp_before; k < eng.stp_cancels().size(); ++k)
            remove_live(eng.stp_cancels()[k].v);

        // Cheap agreement checks every op; structural hash every 1000 ops.
        const PriceLevel* bb = eng.book().best_bid();
        const PriceLevel* ba = eng.book().best_ask();
        const Price* obb = oracle.best_bid();
        const Price* oba = oracle.best_ask();
        CHECK((bb == nullptr) == (obb == nullptr));
        CHECK((ba == nullptr) == (oba == nullptr));
        if (bb != nullptr && obb != nullptr) CHECK(bb->price == *obb);
        if (ba != nullptr && oba != nullptr) CHECK(ba->price == *oba);
        CHECK(eng.tape().size() == oracle.tape().size());
        if (i % 1000 == 0) CHECK(eng.book().state_hash() == oracle.state_hash());

        if (::lobtest::failures > 0) {
            std::printf("    divergence at op %d (seed %llu, stp %d)\n",
                        i, static_cast<unsigned long long>(seed), stp ? 1 : 0);
            return;
        }
    }
    CHECK(eng.book().state_hash() == oracle.state_hash());
    CHECK(eng.tape() == oracle.tape());            // element-identical trade history
    CHECK(eng.stp_cancels() == oracle.stp_cancels());
    CHECK(eng.book().pool().live() == oracle.live_orders());
}

} // namespace

TEST(oracle_300k_ops_no_stp) { oracle_stream(false, 0xA11CE, 300'000); }
TEST(oracle_300k_ops_with_stp) { oracle_stream(true, 0xB0B, 300'000); }
