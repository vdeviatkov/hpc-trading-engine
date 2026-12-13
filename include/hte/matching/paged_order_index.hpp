#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "hte/core/strong_id.hpp"

namespace hte {

/// Direct-mapped index for dense, increasing ids (e.g. ITCH order reference
/// numbers): id -> uint32 value through a two-level table.
///
/// - The id's high bits select a page; the low kPageBits select a slot. No
///   hashing and no probing: every lookup is two dependent loads.
/// - Pages are allocated when ids first reach them and recycled once all
///   their ids are erased. Memory is proportional to the *spread* of live
///   ids, not the number of ids ever seen; steady state is allocation-free
///   once enough pages are pooled.
/// - Supports ids below 2^(kPageBits + kDirectoryBits) = 2^32. Larger ids are
///   refused by can_insert().
///
/// `PageBits` trades directory size against pinning: one long-lived id keeps
/// its whole page (2^PageBits slots x 4 bytes) allocated.
///
/// Same interface as BasicOrderIndex. Not thread-safe.
template <unsigned PageBits = 16>
class BasicPagedOrderIndex {
public:
    static constexpr std::uint32_t kNotFound = UINT32_MAX;
    static constexpr unsigned kPageBits = PageBits;
    static constexpr unsigned kDirectoryBits = 32 - PageBits;
    static constexpr std::uint64_t kMaxId = (1ULL << (kPageBits + kDirectoryBits)) - 1;

    /// `max_entries` is accepted for interface compatibility; capacity is
    /// bounded by the id range instead.
    explicit BasicPagedOrderIndex(std::uint32_t /*max_entries*/ = 0)
        : directory_(std::size_t{1} << kDirectoryBits, nullptr) {}

    [[nodiscard]] bool can_insert(OrderId id) const noexcept { return id.value() <= kMaxId; }

    [[nodiscard]] std::uint32_t find(OrderId id) const noexcept {
        const std::uint64_t key = id.value();
        if (key > kMaxId) {
            return kNotFound;
        }
        const Page* page = directory_[key >> kPageBits];
        return page == nullptr ? kNotFound : page->slots[key & kSlotMask];
    }

    /// Preconditions: can_insert(id) and id not present.
    void insert(OrderId id, std::uint32_t value) {
        const std::uint64_t key = id.value();
        Page*& page = directory_[key >> kPageBits];
        if (page == nullptr) {
            page = acquire_page();
        }
        page->slots[key & kSlotMask] = value;
        ++page->live;
        ++size_;
    }

    bool erase(OrderId id) noexcept {
        const std::uint64_t key = id.value();
        if (key > kMaxId) {
            return false;
        }
        Page*& page = directory_[key >> kPageBits];
        if (page == nullptr || page->slots[key & kSlotMask] == kNotFound) {
            return false;
        }
        page->slots[key & kSlotMask] = kNotFound;
        --size_;
        if (--page->live == 0) {
            free_pages_.push_back(page);  // capacity reserved in acquire_page()
            page = nullptr;
        }
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    /// Pages currently allocated (in use + pooled).
    [[nodiscard]] std::size_t allocated_pages() const noexcept { return storage_.size(); }
    [[nodiscard]] static constexpr std::size_t page_bytes() noexcept { return sizeof(Page); }
    /// Peak number of pages allocated at once (memory high-water mark).
    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        return storage_.size() * sizeof(Page) + directory_.size() * sizeof(Page*);
    }

private:
    static constexpr std::uint64_t kSlotMask = (1ULL << kPageBits) - 1;

    struct Page {
        Page() { slots.fill(kNotFound); }
        std::array<std::uint32_t, std::size_t{1} << kPageBits> slots;
        std::uint32_t live = 0;
    };

    Page* acquire_page() {
        if (!free_pages_.empty()) {
            Page* page = free_pages_.back();
            free_pages_.pop_back();
            return page;  // all slots are kNotFound again (erased one by one)
        }
        storage_.push_back(std::make_unique<Page>());
        free_pages_.reserve(storage_.size());  // erase() must not allocate
        return storage_.back().get();
    }

    std::vector<Page*> directory_;
    std::vector<std::unique_ptr<Page>> storage_;
    std::vector<Page*> free_pages_;
    std::size_t size_ = 0;
};

using PagedOrderIndex = BasicPagedOrderIndex<16>;

}  // namespace hte
