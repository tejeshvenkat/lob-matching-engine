// test_determinism.cpp -- the flagship concurrency test.
//
// Claim: feeding one fixed input set through the pipeline with 1, 2, 4, or 8
// producer threads yields a byte-identical book and a byte-identical trade
// tape every time. This is what makes a multi-threaded matching engine
// trustworthy: throughput scales across ingestion threads, but the committed
// result is independent of thread scheduling.
//
// Method: per trial, generate a deterministic message set (seq = 0..N-1),
// run it under each producer count, and require all four (book_hash, tape_hash,
// trade_count) triples to equal the single-producer reference. 100 trials with
// distinct seeds. Run under ThreadSanitizer in CI (clang-tsan preset).
#include "lob/pipeline.hpp"
#include "test.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using namespace lob;

namespace {

// A message stream that genuinely exercises crossing: bids and asks around a
// common mid so adds frequently match, plus cancels of earlier ids and the
// occasional market order. Generated purely from `seed` so the set is fixed.
std::vector<SeqMessage> make_stream(std::uint64_t seed, std::size_t n) {
    std::mt19937_64 rng(seed);
    std::vector<SeqMessage> msgs;
    msgs.reserve(n);
    std::vector<std::uint64_t> live;
    std::uint64_t next_id = 1;

    for (std::uint64_t s = 0; s < n; ++s) {
        SeqMessage m{};
        m.seq = s;
        m.ts = TimestampNs{static_cast<std::int64_t>(s)};
        m.owner = static_cast<std::uint32_t>(rng() % 4) + 1;
        const std::uint64_t roll = rng() % 100;
        if (roll < 65 || live.empty()) {
            m.kind = OpKind::AddLimit;
            m.side = (rng() & 1) ? Side::Bid : Side::Ask;
            m.price = Price{5000 + static_cast<std::int64_t>(rng() % 41) - 20};
            m.qty = Qty{1 + static_cast<std::int64_t>(rng() % 100)};
            m.id = OrderId{next_id++};
            live.push_back(m.id.v);
        } else if (roll < 75) {
            m.kind = OpKind::AddMarket;
            m.side = (rng() & 1) ? Side::Bid : Side::Ask;
            m.qty = Qty{1 + static_cast<std::int64_t>(rng() % 150)};
            m.id = OrderId{next_id++};
        } else {
            m.kind = OpKind::Cancel;
            m.id = OrderId{live[static_cast<std::size_t>(rng() % live.size())]};
        }
        msgs.push_back(m);
    }
    return msgs;
}

EngineConfig stream_cfg() {
    EngineConfig cfg;
    cfg.book.band = std::size_t{1} << 13;
    cfg.book.max_orders = std::size_t{1} << 16;
    cfg.self_trade_prevention = true;  // exercise the STP path under reordering too
    return cfg;
}

} // namespace

TEST(identical_result_across_producer_counts_100_trials) {
    constexpr int kTrials = 100;
    constexpr std::size_t kMsgs = 20'000;
    const unsigned counts[] = {1, 2, 4, 8};

    for (int trial = 0; trial < kTrials; ++trial) {
        const std::vector<SeqMessage> msgs = make_stream(0xD37E5 * static_cast<std::uint64_t>(trial + 1), kMsgs);
        const PipelineResult ref = run_pipeline(msgs, 1, stream_cfg());
        for (unsigned p : counts) {
            const PipelineResult got = run_pipeline(msgs, p, stream_cfg());
            CHECK(got.book_hash == ref.book_hash);
            CHECK(got.tape_hash == ref.tape_hash);
            CHECK(got.trades == ref.trades);
        }
        if (::lobtest::failures > 0) {
            std::printf("    determinism broke at trial %d\n", trial);
            return;
        }
    }
}

TEST(reorder_buffer_commits_in_sequence_not_arrival) {
    // Sanity: the pipeline must equal a plain single-threaded apply in seq order
    // (so the multi-producer agreement above is agreement on the RIGHT answer,
    // not merely a shared bug).
    const std::vector<SeqMessage> msgs = make_stream(0xABCDEF, 5'000);
    MatchingEngine eng(stream_cfg());
    for (const SeqMessage& m : msgs) apply_message(eng, m);  // strict seq order
    const PipelineResult pipe = run_pipeline(msgs, 8, stream_cfg());
    CHECK(pipe.book_hash == eng.book().state_hash());
    CHECK(pipe.tape_hash == eng.tape_hash());
    CHECK(pipe.trades == eng.tape().size());
}
