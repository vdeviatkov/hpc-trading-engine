#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <span>
#include <type_traits>

namespace hte {

/// Padding unit for separating data written by different threads: 128 bytes
/// on AArch64 (Apple Silicon cache lines are 128 bytes), 64 bytes on x86-64.
/// (x86 spatial prefetchers fetch adjacent line pairs, so 128-byte padding on
/// x86 is a possible experiment.) A constant rather than
/// std::hardware_destructive_interference_size, whose value is not stable
/// across compiler flags (GCC warns about using it in headers).
#if defined(__aarch64__)
inline constexpr std::size_t kCacheLineSize = 128;
#else
inline constexpr std::size_t kCacheLineSize = 64;
#endif

/// Bounded, wait-free, single-producer / single-consumer ring buffer.
///
/// Exactly one thread may call the producer functions (try_push) and exactly
/// one (possibly different) thread the consumer functions (try_pop,
/// pop_batch). size_approx() may be called from either.
///
/// Memory ordering:
/// - The producer writes the slot, then publishes it with a *release* store
///   of `tail`. The consumer *acquire*-loads `tail` before reading slots, so
///   it observes the slot contents written before the publication.
/// - Symmetrically, the consumer releases a slot with a *release* store of
///   `head` after reading it; the producer *acquire*-loads `head` before
///   overwriting slots, so a slot is never overwritten while being read.
/// - Each side keeps a private cached copy of the other side's index and
///   only reloads it (an inter-core cache miss) when the ring looks full or
///   empty. Indices increase monotonically and are masked on access; 64-bit
///   counters cannot wrap in practice.
///
/// Layout: producer-owned and consumer-owned fields live on separate cache
/// lines to avoid false sharing; the slot array starts on its own line.
///
/// T must be trivially copyable (events and messages are PODs), which keeps
/// slot reads and writes plain memory copies.
template <typename T, std::size_t Capacity>
    requires(std::is_trivially_copyable_v<T> && std::has_single_bit(Capacity) && Capacity >= 2)
class SpscQueue {
public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    /// Producer: enqueues `value`; returns false if the queue is full.
    bool try_push(const T& value) noexcept {
        const std::size_t tail = producer_.tail.load(std::memory_order_relaxed);
        if (tail - producer_.cached_head == Capacity) {
            producer_.cached_head = consumer_.head.load(std::memory_order_acquire);
            if (tail - producer_.cached_head == Capacity) {
                return false;
            }
        }
        slots_[tail & kMask] = value;
        producer_.tail.store(tail + 1, std::memory_order_release);
        return true;
    }

    /// Consumer: dequeues into `out`; returns false if the queue is empty.
    bool try_pop(T& out) noexcept {
        const std::size_t head = consumer_.head.load(std::memory_order_relaxed);
        if (head == consumer_.cached_tail) {
            consumer_.cached_tail = producer_.tail.load(std::memory_order_acquire);
            if (head == consumer_.cached_tail) {
                return false;
            }
        }
        out = slots_[head & kMask];
        consumer_.head.store(head + 1, std::memory_order_release);
        return true;
    }

    /// Consumer: dequeues up to out.size() items with a single index
    /// publication. Returns the number dequeued.
    std::size_t pop_batch(std::span<T> out) noexcept {
        const std::size_t head = consumer_.head.load(std::memory_order_relaxed);
        if (head == consumer_.cached_tail) {
            consumer_.cached_tail = producer_.tail.load(std::memory_order_acquire);
        }
        const std::size_t available = consumer_.cached_tail - head;
        const std::size_t count = available < out.size() ? available : out.size();
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = slots_[(head + i) & kMask];
        }
        if (count > 0) {
            consumer_.head.store(head + count, std::memory_order_release);
        }
        return count;
    }

    /// Approximate number of queued items (exact if both sides are idle).
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t tail = producer_.tail.load(std::memory_order_acquire);
        const std::size_t head = consumer_.head.load(std::memory_order_acquire);
        return tail - head;
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    struct alignas(kCacheLineSize) ProducerSide {
        std::atomic<std::size_t> tail{0};  // written by producer, read by consumer
        std::size_t cached_head{0};        // producer-private
    };
    struct alignas(kCacheLineSize) ConsumerSide {
        std::atomic<std::size_t> head{0};  // written by consumer, read by producer
        std::size_t cached_tail{0};        // consumer-private
    };

    ProducerSide producer_;
    ConsumerSide consumer_;
    alignas(kCacheLineSize) std::array<T, Capacity> slots_{};

    static_assert(std::atomic<std::size_t>::is_always_lock_free);
};

}  // namespace hte
