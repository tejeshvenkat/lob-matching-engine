// pipeline.hpp -- N producers -> MPMC queue -> one matching thread.
//
// Single-writer principle: exactly one thread ever touches the OrderBook, so
// the book itself needs no lock -- there is no concurrent access to guard. This
// mirrors how real matching engines are built: ingestion/parsing fans out
// across cores, but a single sequencer thread owns the book and commits in a
// total order. The only shared mutable state is the lock-free MPMC queue.
//
// Determinism despite concurrency: every message carries a sequence number
// assigned before it is handed to a producer. Producers race to enqueue in
// arbitrary order, but the matching thread COMMITS strictly in sequence order
// via a reorder buffer (it buffers an out-of-order arrival until every lower
// sequence has been applied). So the order the book sees is always 0,1,2,...N-1
// regardless of how many producers ran or how their pushes interleaved -- which
// is exactly what test_determinism checks by comparing book/tape hashes across
// 1/2/4/8 producers.
#pragma once

#include "matching_engine.hpp"
#include "mpmc_queue.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace lob {

enum class OpKind : std::uint8_t { AddLimit, AddMarket, Cancel };

// Trivially copyable so it rides the MPMC queue by value with no indirection.
struct SeqMessage {
    std::uint64_t seq;
    OpKind        kind;
    Side          side;
    std::uint32_t owner;
    OrderId       id;
    Price         price;
    Qty           qty;
    TimestampNs   ts;
};

struct PipelineResult {
    std::uint64_t book_hash;
    std::uint64_t tape_hash;
    std::size_t   trades;
};

inline void apply_message(MatchingEngine& eng, const SeqMessage& m) {
    switch (m.kind) {
        case OpKind::AddLimit:  eng.add_limit(m.id, m.side, m.price, m.qty, m.ts, m.owner); break;
        case OpKind::AddMarket: eng.add_market(m.id, m.side, m.qty, m.ts, m.owner); break;
        case OpKind::Cancel:    eng.cancel(m.id); break;
    }
}

// Run `msgs` (whose .seq fields are a permutation-free 0..N-1) through the
// pipeline with `producers` producer threads and one matching thread, and
// return hashes of the resulting book and trade tape.
inline PipelineResult run_pipeline(const std::vector<SeqMessage>& msgs,
                                   unsigned producers, const EngineConfig& cfg) {
    const std::size_t n = msgs.size();
    MpmcQueue<SeqMessage> queue(4096);
    MatchingEngine eng(cfg);

    // Matching thread: pop in any order, commit in sequence order.
    std::thread matcher([&] {
        std::vector<SeqMessage> slots(n);
        std::vector<std::uint8_t> present(n, 0);
        std::uint64_t next = 0;
        std::size_t applied = 0;
        SeqMessage m{};
        while (applied < n) {
            if (queue.dequeue(m)) {
                slots[m.seq] = m;
                present[m.seq] = 1;
                while (next < n && present[next] != 0) {
                    apply_message(eng, slots[next]);
                    ++next;
                    ++applied;
                }
            }
        }
    });

    // Producers: each owns a contiguous block of the input and races to enqueue.
    std::vector<std::thread> prod;
    prod.reserve(producers);
    const std::size_t chunk = (n + producers - 1) / producers;
    for (unsigned p = 0; p < producers; ++p) {
        const std::size_t lo = std::min(n, static_cast<std::size_t>(p) * chunk);
        const std::size_t hi = std::min(n, lo + chunk);
        prod.emplace_back([&, lo, hi] {
            for (std::size_t i = lo; i < hi; ++i)
                while (!queue.enqueue(msgs[i])) { /* spin: matcher is draining */ }
        });
    }
    for (auto& t : prod) t.join();
    matcher.join();

    return {eng.book().state_hash(), eng.tape_hash(), eng.tape().size()};
}

} // namespace lob
