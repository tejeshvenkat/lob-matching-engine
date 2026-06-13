// test_mpmc.cpp -- the lock-free queues deliver every item exactly once.
//
//   * MPMC: 8 producers push 800k uniquely-tagged items, 8 consumers drain
//     them. Exactly-once is proven directly: a per-item atomic counter must
//     read 1 for every item at the end (a drop leaves a 0, a duplicate leaves
//     a 2). The total consumed count and an additive checksum corroborate it.
//   * SPSC: one producer, one consumer, FIFO order preserved on the values.
//
// Run under ThreadSanitizer in CI (clang-tsan preset): the synchronization is
// pure acquire/release, and TSan verifies there is no data race on the payload.
#include "lob/mpmc_queue.hpp"
#include "lob/spsc_queue.hpp"
#include "test.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

using namespace lob;

TEST(mpmc_exactly_once_800k_items_8x8) {
    constexpr std::uint64_t kProducers = 8;
    constexpr std::uint64_t kConsumers = 8;
    constexpr std::uint64_t kPerProducer = 100'000;
    constexpr std::uint64_t kTotal = kProducers * kPerProducer;  // 800k

    MpmcQueue<std::uint64_t> queue(1024);
    std::vector<std::atomic<int>> seen(kTotal);  // seen[v] must end at exactly 1
    for (auto& s : seen) s.store(0, std::memory_order_relaxed);

    std::atomic<std::uint64_t> consumed{0};
    std::atomic<std::uint64_t> checksum{0};

    std::vector<std::thread> producers;
    for (std::uint64_t p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            const std::uint64_t base = p * kPerProducer;
            for (std::uint64_t i = 0; i < kPerProducer; ++i) {
                const std::uint64_t value = base + i;  // globally unique in [0, kTotal)
                while (!queue.enqueue(value)) { /* spin: consumers are draining */ }
            }
        });
    }

    std::vector<std::thread> consumers;
    for (std::uint64_t c = 0; c < kConsumers; ++c) {
        consumers.emplace_back([&] {
            std::uint64_t local_sum = 0;
            std::uint64_t v;
            for (;;) {
                if (queue.dequeue(v)) {
                    seen[v].fetch_add(1, std::memory_order_relaxed);
                    local_sum += v;
                    consumed.fetch_add(1, std::memory_order_relaxed);
                } else if (consumed.load(std::memory_order_relaxed) >= kTotal) {
                    break;  // everything produced has been consumed
                }
            }
            checksum.fetch_add(local_sum, std::memory_order_relaxed);
        });
    }

    for (auto& t : producers) t.join();
    for (auto& t : consumers) t.join();

    CHECK(consumed.load() == kTotal);
    std::uint64_t expected_sum = 0;
    std::uint64_t missing = 0, duplicated = 0;
    for (std::uint64_t v = 0; v < kTotal; ++v) {
        const int c = seen[v].load(std::memory_order_relaxed);
        if (c == 0) ++missing;
        else if (c > 1) ++duplicated;
        expected_sum += v;
    }
    CHECK(missing == 0);
    CHECK(duplicated == 0);
    CHECK(checksum.load() == expected_sum);
}

TEST(mpmc_reports_full_and_empty) {
    MpmcQueue<int> q(2);  // rounds up to 2
    CHECK(q.enqueue(1));
    CHECK(q.enqueue(2));
    CHECK(!q.enqueue(3));  // full
    int out = 0;
    CHECK(q.dequeue(out)); CHECK(out == 1);
    CHECK(q.dequeue(out)); CHECK(out == 2);
    CHECK(!q.dequeue(out));  // empty
}

TEST(spsc_fifo_preserved_under_concurrency) {
    constexpr std::uint64_t kN = 500'000;
    SpscQueue<std::uint64_t> q(1024);

    std::thread producer([&] {
        for (std::uint64_t i = 0; i < kN; ++i)
            while (!q.enqueue(i)) { /* spin */ }
    });

    std::uint64_t expect = 0;
    bool order_ok = true;
    std::uint64_t got = 0;
    std::uint64_t v;
    while (got < kN) {
        if (q.dequeue(v)) {
            if (v != expect) order_ok = false;  // SPSC must preserve FIFO exactly
            ++expect;
            ++got;
        }
    }
    producer.join();
    CHECK(order_ok);
    CHECK(got == kN);
}

TEST(spsc_reports_full_and_empty) {
    SpscQueue<int> q(4);  // capacity 4, one slot reserved -> holds 3
    int out = 0;
    CHECK(!q.dequeue(out));  // empty
    CHECK(q.enqueue(10));
    CHECK(q.enqueue(20));
    CHECK(q.enqueue(30));
    CHECK(!q.enqueue(40));   // full (gap slot)
    CHECK(q.dequeue(out)); CHECK(out == 10);
    CHECK(q.enqueue(40));    // room again
    CHECK(q.dequeue(out)); CHECK(out == 20);
    CHECK(q.dequeue(out)); CHECK(out == 30);
    CHECK(q.dequeue(out)); CHECK(out == 40);
    CHECK(!q.dequeue(out));
}
