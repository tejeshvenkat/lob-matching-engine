// flat_hash.hpp -- fixed-capacity open-addressing OrderId -> Order* index.
//
// Why not std::unordered_map (which the design sketch suggested): a node-based
// map heap-allocates on EVERY insert, so "zero heap allocation on the hot path
// after warmup" would be false the moment an order is added. This table is a
// single flat array sized once at construction: linear probing on insert/find,
// backward-shift deletion on erase (no tombstones, so probe chains never decay).
// OrderId 0 is invalid by convention (ITCH order refs start at 1), which gives
// us a free empty-slot sentinel.
//
// Capacity is the next power of two >= 2 * max_orders, i.e. load factor is
// capped at 0.5 by construction; bench_book measures and prints the achieved
// load factor so the README number is observed, not assumed.
#pragma once

#include "types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace lob {

class OrderIndex {
public:
    explicit OrderIndex(std::size_t max_orders) {
        std::size_t want = max_orders < 1 ? 2 : 2 * max_orders;
        cap_ = 1;
        while (cap_ < want) cap_ <<= 1;
        mask_ = cap_ - 1;
        slots_ = std::make_unique<Slot[]>(cap_);
    }

    // False iff the key is already present (caller rejects duplicate id).
    bool insert(OrderId id, Order* o) noexcept {
        std::size_t i = bucket(id);
        while (slots_[i].id != kInvalidOrderId) {
            if (slots_[i].id == id) return false;
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{id, o};
        ++size_;
        return true;
    }

    [[nodiscard]] Order* find(OrderId id) const noexcept {
        std::size_t i = bucket(id);
        while (slots_[i].id != kInvalidOrderId) {
            if (slots_[i].id == id) return slots_[i].order;
            i = (i + 1) & mask_;
        }
        return nullptr;
    }

    // Backward-shift deletion: walk the probe chain after the hole and slide
    // back every entry whose home bucket lies on the hole's side, so lookups
    // never need tombstones. False iff the key was absent.
    bool erase(OrderId id) noexcept {
        std::size_t i = bucket(id);
        while (slots_[i].id != id) {
            if (slots_[i].id == kInvalidOrderId) return false;
            i = (i + 1) & mask_;
        }
        std::size_t hole = i;
        std::size_t j = (hole + 1) & mask_;
        while (slots_[j].id != kInvalidOrderId) {
            const std::size_t home = bucket(slots_[j].id);
            // Move j back into the hole unless its home lies strictly inside
            // (hole, j] -- the cyclic-distance test handles wraparound.
            if (((j - home) & mask_) >= ((j - hole) & mask_)) {
                slots_[hole] = slots_[j];
                hole = j;
            }
            j = (j + 1) & mask_;
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return cap_; }
    [[nodiscard]] double load_factor() const noexcept {
        return cap_ == 0 ? 0.0 : static_cast<double>(size_) / static_cast<double>(cap_);
    }

private:
    struct Slot {
        OrderId id{kInvalidOrderId};
        Order*  order{nullptr};
    };

    [[nodiscard]] std::size_t bucket(OrderId id) const noexcept {
        // Fibonacci hashing: ids are often sequential, multiply by the golden
        // ratio's 64-bit fixed-point to spread them across the table.
        return static_cast<std::size_t>((id.v * 0x9E3779B97F4A7C15ull) >> 32) & mask_;
    }

    std::unique_ptr<Slot[]> slots_;
    std::size_t cap_{0};
    std::size_t mask_{0};
    std::size_t size_{0};
};

} // namespace lob
