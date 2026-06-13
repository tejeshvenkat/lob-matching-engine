// order.hpp -- the Order record and the arena it lives in.
//
// An order is a node of exactly one price level's intrusive FIFO list; the
// prev/next hooks live inside the Order so linking it costs zero allocation
// and cancelling it is O(1) pointer surgery via the level back-pointer.
//
// OrderPool is a fixed-capacity arena + free list. The arena is allocated once
// at construction and never grows, because the book holds raw Order* into it:
// growth would mean reallocation, and reallocation would invalidate every
// pointer in the book. Exhaustion is therefore an explicit reject at the API
// boundary (RejectReason::NoCapacity), never a reallocation. After warmup the
// hot path performs zero heap allocation -- test_book_invariants proves it
// with a counting global operator new.
#pragma once

#include "types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace lob {

struct PriceLevel;

struct Order {
    OrderId       id{};
    Price         price{};
    Qty           qty{};        // remaining quantity
    Side          side{Side::Bid};
    std::uint32_t owner{0};     // participant id for self-trade prevention; 0 = none
    TimestampNs   ts{};
    Order*        prev{nullptr};   // intrusive hooks: this order is a list node
    Order*        next{nullptr};
    PriceLevel*   level{nullptr};  // back-pointer for O(1) cancel
};
static_assert(sizeof(Order) == 64, "one order fits exactly one cache line");

class OrderPool {
public:
    explicit OrderPool(std::size_t capacity)
        : arena_(std::make_unique<Order[]>(capacity)), capacity_(capacity) {
        // Thread the free list through the `next` hooks of the unused slots.
        for (std::size_t i = 0; i + 1 < capacity_; ++i)
            arena_[i].next = &arena_[i + 1];
        if (capacity_ > 0) arena_[capacity_ - 1].next = nullptr;
        free_head_ = capacity_ > 0 ? &arena_[0] : nullptr;
    }

    // nullptr iff the pool is exhausted (caller rejects the order).
    [[nodiscard]] Order* alloc() noexcept {
        Order* o = free_head_;
        if (o != nullptr) {
            free_head_ = o->next;
            *o = Order{};  // fresh node, no stale hooks
            ++live_;
        }
        return o;
    }

    void release(Order* o) noexcept {
        o->next = free_head_;
        free_head_ = o;
        --live_;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t live() const noexcept { return live_; }

private:
    std::unique_ptr<Order[]> arena_;
    Order*      free_head_{nullptr};
    std::size_t capacity_;
    std::size_t live_{0};
};

} // namespace lob
