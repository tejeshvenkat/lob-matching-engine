// mpmc_queue.hpp -- bounded lock-free multi-producer/multi-consumer queue.
//
// Ported from my anytime-scheduler project (sched::MpmcRing); this is Dmitry
// Vyukov's bounded MPMC algorithm.
//
// Memory model (the reason this file is interesting)
// --------------------------------------------------
// All cross-thread happens-before is carried by each cell's `sequence` stamp:
//   * a producer publishes its payload with a RELEASE store to sequence;
//   * a consumer reads the payload only after an ACQUIRE load of that same
//     sequence (and symmetrically when a consumer frees the cell for reuse).
// The shared enqueue/dequeue position counters move with RELAXED
// compare-exchange: they need atomicity, not ordering, because the per-cell
// sequence already establishes the ordering. So acquire/release suffices --
// there is no seq_cst anywhere on this path. (Argument spelled out in the
// README's "why acquire/release suffices" section.)
//
// ABA is structurally impossible: `sequence` is a monotonically increasing
// 64-bit generation stamp, so a recycled slot is never mistaken for an earlier
// occupant. Cells are cache-line aligned (no false sharing between neighbours)
// and the two position counters sit on their own lines so producer and consumer
// traffic never collide.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>

namespace lob {

#if defined(__cpp_lib_hardware_interference_size)
// GCC warns (-Winterference-size, in -Wall) that this value can shift between
// compiler versions and so is unsafe across a stable ABI boundary. This project
// is compiled as one unit (header-only, no shared library), so that does not
// apply -- silence it locally rather than disable the warning project-wide.
#  if defined(__GNUC__) && !defined(__clang__)
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Winterference-size"
#  endif
inline constexpr std::size_t kCacheLine = std::hardware_destructive_interference_size;
#  if defined(__GNUC__) && !defined(__clang__)
#    pragma GCC diagnostic pop
#  endif
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

[[nodiscard]] inline std::size_t round_up_pow2(std::size_t x) noexcept {
    std::size_t p = 1;
    while (p < x) p <<= 1;
    return p;
}

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4324)  // intentional cache-line padding of cells/counters
#endif
template <class T>
class MpmcQueue {
public:
    explicit MpmcQueue(std::size_t capacity)
        : capacity_(round_up_pow2(capacity < 2 ? 2 : capacity)),
          mask_(capacity_ - 1),
          buffer_(std::make_unique<Cell[]>(capacity_)) {
        for (std::size_t i = 0; i < capacity_; ++i)
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        enqueue_pos_.v.store(0, std::memory_order_relaxed);
        dequeue_pos_.v.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // False iff the queue is full.
    bool enqueue(const T& item) noexcept {
        Cell* cell;
        std::size_t pos = enqueue_pos_.v.load(std::memory_order_relaxed);
        for (;;) {
            cell = &buffer_[pos & mask_];
            const std::size_t seq = cell->sequence.load(std::memory_order_acquire);
            const std::intptr_t diff =
                static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
            if (diff == 0) {
                if (enqueue_pos_.v.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                    break;
            } else if (diff < 0) {
                return false;  // full
            } else {
                pos = enqueue_pos_.v.load(std::memory_order_relaxed);
            }
        }
        cell->data = item;
        cell->sequence.store(pos + 1, std::memory_order_release);  // publish to consumers
        return true;
    }

    // False iff the queue is empty.
    bool dequeue(T& out) noexcept {
        Cell* cell;
        std::size_t pos = dequeue_pos_.v.load(std::memory_order_relaxed);
        for (;;) {
            cell = &buffer_[pos & mask_];
            const std::size_t seq = cell->sequence.load(std::memory_order_acquire);
            const std::intptr_t diff =
                static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos + 1);
            if (diff == 0) {
                if (dequeue_pos_.v.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                    break;
            } else if (diff < 0) {
                return false;  // empty
            } else {
                pos = dequeue_pos_.v.load(std::memory_order_relaxed);
            }
        }
        out = cell->data;
        cell->sequence.store(pos + mask_ + 1, std::memory_order_release);  // free slot for reuse
        return true;
    }

private:
    struct alignas(kCacheLine) Cell {
        std::atomic<std::size_t> sequence;
        T                        data{};
    };
    struct alignas(kCacheLine) Counter {
        std::atomic<std::size_t> v;
    };

    std::size_t capacity_;
    std::size_t mask_;
    std::unique_ptr<Cell[]> buffer_;
    Counter enqueue_pos_;   // producers contend this line
    Counter dequeue_pos_;   // consumers contend this line
};
#if defined(_MSC_VER)
#  pragma warning(pop)
#endif

} // namespace lob
