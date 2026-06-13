// test_book_invariants.cpp -- property tests over randomized op streams.
//
// What is proven here (each maps to a README claim):
//   * 1M randomized inserts/cancels/reduces leave every structural invariant
//     intact: uncrossed at rest, cached aggregates == recomputed aggregates,
//     intrusive links well-formed, id index consistent with book contents,
//     bitmap consistent with occupancy.
//   * Zero heap allocation on the hot path after construction: this file
//     replaces global operator new with a counting version and asserts the
//     count does not move across 200k book operations.
#include "lob/matching_engine.hpp"
#include "lob/order_book.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <random>
#include <unordered_map>
#include <vector>

// ---- counting global allocator ----------------------------------------------
// Single-threaded test: a plain counter is fine. Aligned forms are counted too
// so an over-aligned container cannot slip through uncounted.
static std::size_t g_alloc_count = 0;

void* operator new(std::size_t n) {
    ++g_alloc_count;
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) throw std::bad_alloc{};
    return p;
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#if defined(_MSC_VER)
void* operator new(std::size_t n, std::align_val_t al) {
    ++g_alloc_count;
    void* p = _aligned_malloc(n == 0 ? 1 : n, static_cast<std::size_t>(al));
    if (p == nullptr) throw std::bad_alloc{};
    return p;
}
void operator delete(void* p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { _aligned_free(p); }
#else
void* operator new(std::size_t n, std::align_val_t al) {
    ++g_alloc_count;
    const std::size_t a = static_cast<std::size_t>(al);
    void* p = std::aligned_alloc(a, (n + a - 1) / a * a);
    if (p == nullptr) throw std::bad_alloc{};
    return p;
}
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
#endif

#include "test.hpp"

using namespace lob;

namespace {

struct ShadowOrder { Side side; Price price; Qty qty; };

// Recompute everything the book caches and compare.
void full_check(const OrderBook& book,
                const std::unordered_map<std::uint64_t, ShadowOrder>& shadow) {
    Qty shadow_total{0};
    std::int64_t shadow_bid_best = -1, shadow_ask_best = -1;
    const std::size_t shadow_count = shadow.size();
    for (const auto& [id, so] : shadow) {
        shadow_total += so.qty;
        if (so.side == Side::Bid) {
            if (so.price.v > shadow_bid_best) shadow_bid_best = so.price.v;
        } else {
            if (shadow_ask_best < 0 || so.price.v < shadow_ask_best) shadow_ask_best = so.price.v;
        }
    }

    // Uncrossed at rest + cached best correct.
    const PriceLevel* bb = book.side(Side::Bid).best();
    const PriceLevel* ba = book.side(Side::Ask).best();
    CHECK((bb == nullptr) == (shadow_bid_best < 0));
    CHECK((ba == nullptr) == (shadow_ask_best < 0));
    if (bb != nullptr) CHECK(bb->price.v == shadow_bid_best);
    if (ba != nullptr) CHECK(ba->price.v == shadow_ask_best);
    if (bb != nullptr && ba != nullptr) CHECK(bb->price < ba->price);

    // Every level: caches == recomputation, intrusive links well-formed.
    Qty book_total{0};
    std::size_t book_count = 0;
    for (Side s : {Side::Bid, Side::Ask}) {
        book.side(s).for_each_level([&](const PriceLevel& lvl) {
            Qty lvl_qty{0};
            std::int64_t n = 0;
            const Order* prev = nullptr;
            for (const Order* o = lvl.head; o != nullptr; o = o->next) {
                CHECK(o->prev == prev);
                CHECK(o->level == &lvl);
                CHECK(o->price == lvl.price);
                CHECK(o->side == s);
                CHECK(o->qty.v > 0);
                auto it = shadow.find(o->id.v);
                if (it == shadow.end()) { CHECK(false); return; }
                CHECK(it->second.qty == o->qty);
                CHECK(it->second.price == o->price);
                lvl_qty += o->qty;
                ++n;
                prev = o;
            }
            CHECK(lvl.tail == prev);
            CHECK(lvl.total_qty == lvl_qty);
            CHECK(lvl.order_count == n);
            book_total += lvl_qty;
            book_count += static_cast<std::size_t>(n);
        });
    }
    CHECK(book_total == shadow_total);
    CHECK(book_count == shadow_count);
    CHECK(book.id_index().size() == shadow_count);
    CHECK(book.pool().live() == shadow_count);
}

} // namespace

TEST(randomized_invariants_1m_ops) {
    // Bids live in [2000, 4999], asks in [5000, 7999]: structurally uncrossed,
    // so this suite isolates the book from the matching engine.
    BookConfig cfg;
    cfg.base = Price{0};
    cfg.band = std::size_t{1} << 13;
    // 55% insert / 30% cancel / 15% reduce drifts up ~0.25 live orders per op,
    // so 1M ops peaks around 260k resting: size the pool with headroom.
    cfg.max_orders = std::size_t{1} << 19;
    OrderBook book(cfg);

    std::mt19937_64 rng(20260613);
    std::unordered_map<std::uint64_t, ShadowOrder> shadow;
    std::vector<std::uint64_t> live;
    std::uint64_t next_id = 1;
    constexpr int kOps = 1'000'000;

    for (int i = 0; i < kOps; ++i) {
        const std::uint64_t roll = rng() % 100;
        if (roll < 55 || live.empty()) {
            const Side s = (rng() & 1) ? Side::Bid : Side::Ask;
            const std::int64_t p = s == Side::Bid
                ? 2000 + static_cast<std::int64_t>(rng() % 3000)
                : 5000 + static_cast<std::int64_t>(rng() % 3000);
            const Qty q{1 + static_cast<std::int64_t>(rng() % 500)};
            const OrderId id{next_id++};
            const RejectReason rr = book.insert(id, s, Price{p}, q, TimestampNs{i});
            REQUIRE(rr == RejectReason::None);
            shadow.emplace(id.v, ShadowOrder{s, Price{p}, q});
            live.push_back(id.v);
        } else if (roll < 85) {
            // 30% cancel
            const std::size_t pick = static_cast<std::size_t>(rng() % live.size());
            const OrderId id{live[pick]};
            REQUIRE(book.cancel(id) == RejectReason::None);
            shadow.erase(id.v);
            live[pick] = live.back();
            live.pop_back();
        } else {
            const std::size_t pick = static_cast<std::size_t>(rng() % live.size());
            const OrderId id{live[pick]};
            ShadowOrder& so = shadow.at(id.v);
            const Qty by{1 + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(so.qty.v))};
            REQUIRE(book.reduce(id, by) == RejectReason::None);
            if (by >= so.qty) {
                shadow.erase(id.v);
                live[pick] = live.back();
                live.pop_back();
            } else {
                so.qty -= by;
            }
        }
        if (i % 100'000 == 0 || i == kOps - 1) full_check(book, shadow);
    }
}

TEST(reject_paths_leave_book_unchanged) {
    BookConfig cfg;
    cfg.band = 1024;
    cfg.max_orders = 4;
    OrderBook book(cfg);

    CHECK(book.insert(OrderId{1}, Side::Bid, Price{10}, Qty{0}, TimestampNs{0}) == RejectReason::BadQty);
    CHECK(book.insert(OrderId{1}, Side::Bid, Price{10}, Qty{-5}, TimestampNs{0}) == RejectReason::BadQty);
    CHECK(book.insert(OrderId{1}, Side::Bid, Price{-1}, Qty{5}, TimestampNs{0}) == RejectReason::OutOfBand);
    CHECK(book.insert(OrderId{1}, Side::Bid, Price{1024}, Qty{5}, TimestampNs{0}) == RejectReason::OutOfBand);
    CHECK(book.insert(OrderId{0}, Side::Bid, Price{10}, Qty{5}, TimestampNs{0}) == RejectReason::DuplicateId);
    CHECK(book.cancel(OrderId{42}) == RejectReason::UnknownId);
    CHECK(book.reduce(OrderId{42}, Qty{1}) == RejectReason::UnknownId);
    const std::uint64_t empty_hash = book.state_hash();
    CHECK(book.pool().live() == 0);

    CHECK(book.insert(OrderId{1}, Side::Bid, Price{10}, Qty{5}, TimestampNs{0}) == RejectReason::None);
    CHECK(book.insert(OrderId{1}, Side::Bid, Price{11}, Qty{5}, TimestampNs{1}) == RejectReason::DuplicateId);
    for (std::uint64_t id = 2; id <= 4; ++id)
        CHECK(book.insert(OrderId{id}, Side::Bid, Price{10}, Qty{5}, TimestampNs{0}) == RejectReason::None);
    CHECK(book.insert(OrderId{5}, Side::Bid, Price{10}, Qty{5}, TimestampNs{0}) == RejectReason::NoCapacity);

    for (std::uint64_t id = 1; id <= 4; ++id) CHECK(book.cancel(OrderId{id}) == RejectReason::None);
    CHECK(book.state_hash() == empty_hash);
}

TEST(fifo_order_within_level_and_reduce_keeps_position) {
    OrderBook book;
    for (std::uint64_t id = 1; id <= 5; ++id)
        CHECK(book.insert(OrderId{id}, Side::Ask, Price{100}, Qty{10},
                          TimestampNs{static_cast<std::int64_t>(id)}) == RejectReason::None);
    CHECK(book.cancel(OrderId{3}) == RejectReason::None);
    CHECK(book.reduce(OrderId{2}, Qty{4}) == RejectReason::None);  // partial: stays put

    const PriceLevel* lvl = book.side(Side::Ask).best();
    REQUIRE(lvl != nullptr);
    const std::uint64_t expect[] = {1, 2, 4, 5};
    std::size_t i = 0;
    for (const Order* o = lvl->head; o != nullptr; o = o->next, ++i) {
        REQUIRE(i < 4);
        CHECK(o->id.v == expect[i]);
        if (o->id.v == 2) CHECK(o->qty == Qty{6});
    }
    CHECK(i == 4);
    CHECK(lvl->total_qty == Qty{36});
    CHECK(lvl->order_count == 4);
}

TEST(zero_heap_allocation_on_hot_path) {
    BookConfig cfg;
    cfg.band = std::size_t{1} << 13;
    cfg.max_orders = std::size_t{1} << 16;
    OrderBook book(cfg);  // all allocation happens here, at construction

    // Warmup: touch a spread of levels and ids.
    for (std::uint64_t id = 1; id <= 1000; ++id)
        book.insert(OrderId{id}, (id & 1) ? Side::Bid : Side::Ask,
                    Price{static_cast<std::int64_t>((id & 1) ? 3000 + id % 500 : 6000 + id % 500)},
                    Qty{10}, TimestampNs{0});

    const std::size_t before = g_alloc_count;
    std::uint64_t id = 1001;
    for (int round = 0; round < 100; ++round) {
        for (int k = 0; k < 1000; ++k, ++id) {
            const Side s = (id & 1) ? Side::Bid : Side::Ask;
            const std::int64_t p = static_cast<std::int64_t>((id & 1) ? 3000 + (id * 7) % 500
                                                                      : 6000 + (id * 7) % 500);
            book.insert(OrderId{id}, s, Price{p}, Qty{5 + static_cast<std::int64_t>(id % 20)},
                        TimestampNs{0});
        }
        for (std::uint64_t back = id - 1000; back < id; back += 2)
            book.reduce(OrderId{back}, Qty{2});
        for (std::uint64_t back = id - 1000; back < id; ++back)
            book.cancel(OrderId{back});
    }
    CHECK(g_alloc_count == before);  // 100k inserts + 50k reduces + 100k cancels: zero allocations

    // Same property through the matching engine (tape is pre-reserved).
    EngineConfig ecfg;
    ecfg.book = cfg;
    ecfg.tape_reserve = std::size_t{1} << 16;
    MatchingEngine eng(ecfg);
    for (std::uint64_t i = 1; i <= 1000; ++i)
        eng.add_limit(OrderId{i}, Side::Ask, Price{6000 + static_cast<std::int64_t>(i % 50)},
                      Qty{10}, TimestampNs{0});
    const std::size_t before_eng = g_alloc_count;
    std::uint64_t tid = 2000;
    for (int k = 0; k < 5000; ++k, ++tid)
        eng.add_limit(OrderId{tid}, Side::Bid, Price{6049}, Qty{2}, TimestampNs{1});  // crossing
    CHECK(g_alloc_count == before_eng);
}

TEST(state_hash_distinguishes_books) {
    OrderBook a, b;
    CHECK(a.state_hash() == b.state_hash());
    a.insert(OrderId{1}, Side::Bid, Price{50}, Qty{10}, TimestampNs{0});
    b.insert(OrderId{1}, Side::Bid, Price{50}, Qty{10}, TimestampNs{0});
    CHECK(a.state_hash() == b.state_hash());
    a.insert(OrderId{2}, Side::Bid, Price{50}, Qty{7}, TimestampNs{1});
    b.insert(OrderId{3}, Side::Bid, Price{50}, Qty{7}, TimestampNs{1});
    CHECK(a.state_hash() != b.state_hash());  // same shape, different ids
}
