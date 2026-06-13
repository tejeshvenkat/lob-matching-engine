// price_level.hpp -- the FIFO queue at one price.
//
// An intrusive doubly-linked list: the Order nodes carry their own hooks, so
//   * insert at tail (new arrival, lowest time priority)  -- O(1), no alloc
//   * remove an arbitrary order (cancel)                  -- O(1) via hooks
//   * pop from head (oldest order matches first)          -- O(1) per fill
// The level also caches its aggregate quantity and order count so depth
// queries never walk the list; test_book_invariants re-derives both from the
// list and checks the caches every sample.
#pragma once

#include "order.hpp"
#include "types.hpp"

#include <cstdint>

namespace lob {

struct PriceLevel {
    Price        price{};
    Qty          total_qty{};
    std::int64_t order_count{0};
    Order*       head{nullptr};  // oldest: first to match
    Order*       tail{nullptr};  // newest: arrivals append here

    [[nodiscard]] bool empty() const noexcept { return head == nullptr; }

    void push_back(Order* o) noexcept {
        o->level = this;
        o->prev = tail;
        o->next = nullptr;
        if (tail != nullptr) tail->next = o; else head = o;
        tail = o;
        total_qty += o->qty;
        ++order_count;
    }

    void erase(Order* o) noexcept {
        if (o->prev != nullptr) o->prev->next = o->next; else head = o->next;
        if (o->next != nullptr) o->next->prev = o->prev; else tail = o->prev;
        total_qty -= o->qty;
        --order_count;
        o->prev = nullptr;
        o->next = nullptr;
        o->level = nullptr;
    }

    // In-place decrement (partial fill, reduce-only modify): queue position
    // is intentionally preserved -- only the caches move.
    void reduce(Order* o, Qty by) noexcept {
        o->qty -= by;
        total_qty -= by;
    }
};

} // namespace lob
