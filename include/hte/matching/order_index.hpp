#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "hte/core/strong_id.hpp"

namespace hte {

/// Murmur3 fmix64 finalizer: spreads sequential ids across the table.
/// Robust against any id pattern; destroys locality of sequential ids.
struct MixHash {
    [[nodiscard]] static constexpr std::uint64_t operator()(std::uint64_t key) noexcept {
        key ^= key >> 33;
        key *= 0xff51afd7ed558ccdULL;
        key ^= key >> 33;
        key *= 0xc4ceb9fe1a85ec53ULL;
        key ^= key >> 33;
        return key;
    }
};

/// Identity: consecutive ids land in consecutive slots, so recently created
/// (and typically recently accessed) ids share cache lines. Only suitable
/// for ids that are close to sequential; strided patterns (e.g. multiples of
/// the table size) degrade to long probe chains.
struct IdentityHash {
    [[nodiscard]] static constexpr std::uint64_t operator()(std::uint64_t key) noexcept {
        return key;
    }
};

/// Fixed-capacity open-addressing hash map OrderId -> uint32 slot index.
///
/// - Linear probing with backward-shift deletion (no tombstones), so probe
///   lengths do not degrade under add/cancel churn.
/// - Capacity is fixed at construction: table size is the next power of two
///   >= 2 * max_entries (load factor <= 0.5). insert/find/erase never allocate
///   and never rehash.
/// - The invalid OrderId (all bits set) marks empty slots and cannot be stored.
///
/// Not thread-safe.
template <typename Hash = MixHash>
class BasicOrderIndex {
public:
    static constexpr std::uint32_t kNotFound = UINT32_MAX;

    explicit BasicOrderIndex(std::uint32_t max_entries)
        : slots_(
              std::bit_ceil(std::max<std::size_t>(2 * static_cast<std::size_t>(max_entries), 2))),
          mask_(slots_.size() - 1),
          max_entries_(max_entries) {}

    /// Capacity is enforced by the caller (pool size); any valid id fits.
    [[nodiscard]] bool can_insert(OrderId id) const noexcept { return id.is_valid(); }

    [[nodiscard]] std::uint32_t find(OrderId id) const noexcept {
        for (std::size_t i = home(id.value());; i = (i + 1) & mask_) {
            const Slot& slot = slots_[i];
            if (slot.key == id.value()) {
                return slot.value;
            }
            if (slot.key == kEmpty) {
                return kNotFound;
            }
        }
    }

    /// Inserts a new key. Preconditions: id is valid, not present, and
    /// size() < max_entries().
    void insert(OrderId id, std::uint32_t value) noexcept {
        std::size_t i = home(id.value());
        while (slots_[i].key != kEmpty) {
            i = (i + 1) & mask_;
        }
        slots_[i] = Slot{.key = id.value(), .value = value};
        ++size_;
    }

    /// Removes a key; returns false if it was not present.
    bool erase(OrderId id) noexcept {
        std::size_t hole = home(id.value());
        while (slots_[hole].key != id.value()) {
            if (slots_[hole].key == kEmpty) {
                return false;
            }
            hole = (hole + 1) & mask_;
        }
        // Backward-shift: move later entries of the same probe run into the hole.
        for (std::size_t next = (hole + 1) & mask_; slots_[next].key != kEmpty;
             next = (next + 1) & mask_) {
            const std::size_t desired = home(slots_[next].key);
            // Entry at `next` may move to `hole` iff its home is not in (hole, next].
            const bool home_in_range = hole <= next ? (desired > hole && desired <= next)
                                                    : (desired > hole || desired <= next);
            if (!home_in_range) {
                slots_[hole] = slots_[next];
                hole = next;
            }
        }
        slots_[hole] = Slot{};
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::uint32_t max_entries() const noexcept { return max_entries_; }
    [[nodiscard]] std::size_t table_size() const noexcept { return slots_.size(); }

private:
    static constexpr std::uint64_t kEmpty = OrderId::kInvalidValue;

    struct Slot {
        std::uint64_t key{kEmpty};
        std::uint32_t value{kNotFound};
    };

    [[nodiscard]] std::size_t home(std::uint64_t key) const noexcept {
        return static_cast<std::size_t>(Hash{}(key)) & mask_;
    }

    std::vector<Slot> slots_;
    std::size_t mask_;
    std::size_t size_{0};
    std::uint32_t max_entries_;
};

using OrderIndex = BasicOrderIndex<MixHash>;

}  // namespace hte
