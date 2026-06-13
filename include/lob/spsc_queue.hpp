// spsc_queue.hpp -- bounded single-producer/single-consumer ring buffer.
//
// When exactly one thread enqueues and one dequeues, the MPMC machinery is
// overkill: no compare-exchange is needed, just one atomic index per side. The
// producer owns head_, the consumer owns tail_; each publishes its index with
// a RELEASE store and reads the other's with an ACQUIRE load. That single
// acquire/release pair is the entire synchronization -- the payload write
// happens-before the head_ release that exposes it, and the consumer's acquire
// load of head_ happens-before it reads the payload.
//
// head_ and tail_ live on separate cache lines so the producer's writes to
// head_ never invalidate the consumer's cached tail_ line and vice versa. One
// slot is always left empty so a full ring is distinguishable from an empty one
// without a separate count.
#pragma once

#include "mpmc_queue.hpp"  // kCacheLine, round_up_pow2

#include <atomic>
#include <cstddef>
#include <memory>

namespace lob {

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324)
#endif
template <class T>
class SpscQueue {
public:
    explicit SpscQueue(std::size_t capacity)
        : capacity_(round_up_pow2(capacity < 2 ? 2 : capacity)),
          mask_(capacity_ - 1),
          buffer_(std::make_unique<T[]>(capacity_)) {}

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Producer side only. False iff full (one slot reserved as the gap).
    bool enqueue(const T& item) noexcept {
        const std::size_t head = head_.v.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1) & mask_;
        if (next == tail_.v.load(std::memory_order_acquire)) return false;  // full
        buffer_[head] = item;
        head_.v.store(next, std::memory_order_release);  // publish payload + slot
        return true;
    }

    // Consumer side only. False iff empty.
    bool dequeue(T& out) noexcept {
        const std::size_t tail = tail_.v.load(std::memory_order_relaxed);
        if (tail == head_.v.load(std::memory_order_acquire)) return false;  // empty
        out = buffer_[tail];
        tail_.v.store((tail + 1) & mask_, std::memory_order_release);
        return true;
    }

private:
    struct alignas(kCacheLine) Index {
        std::atomic<std::size_t> v{0};
    };

    std::size_t capacity_;
    std::size_t mask_;
    std::unique_ptr<T[]> buffer_;
    Index head_;   // owned by the producer
    Index tail_;   // owned by the consumer
};
#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace lob
