#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include "hte/core/spsc_queue.hpp"
#include "hte/core/thread.hpp"

namespace hte {
namespace {

TEST(SpscQueue, EmptyAndFull) {
    SpscQueue<int, 4> q;
    int value = 0;
    EXPECT_FALSE(q.try_pop(value));
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(q.try_push(i));
    }
    EXPECT_FALSE(q.try_push(99));  // full
    EXPECT_EQ(q.size_approx(), 4U);
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(q.try_pop(value));
        EXPECT_EQ(value, i);
    }
    EXPECT_FALSE(q.try_pop(value));
    EXPECT_EQ(q.size_approx(), 0U);
}

TEST(SpscQueue, WrapsAroundManyTimes) {
    SpscQueue<std::uint64_t, 8> q;
    std::uint64_t next_push = 0;
    std::uint64_t next_pop = 0;
    for (int round = 0; round < 10'000; ++round) {
        const int pushes = round % 7 + 1;
        for (int i = 0; i < pushes && q.try_push(next_push); ++i) {
            ++next_push;
        }
        std::uint64_t value = 0;
        for (int i = 0; i < round % 5 + 1 && q.try_pop(value); ++i) {
            ASSERT_EQ(value, next_pop++);
        }
    }
    std::uint64_t value = 0;
    while (q.try_pop(value)) {
        ASSERT_EQ(value, next_pop++);
    }
    EXPECT_EQ(next_pop, next_push);
}

TEST(SpscQueue, PopBatch) {
    SpscQueue<int, 16> q;
    for (int i = 0; i < 10; ++i) {
        q.try_push(i);
    }
    std::array<int, 4> out{};
    ASSERT_EQ(q.pop_batch(out), 4U);
    EXPECT_EQ(out[0], 0);
    EXPECT_EQ(out[3], 3);
    std::array<int, 16> rest{};
    ASSERT_EQ(q.pop_batch(rest), 6U);
    EXPECT_EQ(rest[5], 9);
    EXPECT_EQ(q.pop_batch(rest), 0U);
}

TEST(SpscQueue, LayoutSeparatesProducerAndConsumer) {
    using Q = SpscQueue<std::uint64_t, 64>;
    EXPECT_EQ(alignof(Q), kCacheLineSize);
    EXPECT_EQ(sizeof(Q), 2 * kCacheLineSize + 64 * sizeof(std::uint64_t));  // 2 index lines + slots
}

/// Two threads, millions of items: every item arrives exactly once, in
/// order, with its payload intact. Run under TSan to check memory ordering.
TEST(SpscQueue, ConcurrentStressPreservesOrderAndPayload) {
    struct Item {
        std::uint64_t sequence;
        std::uint64_t check;  // derived from sequence; detects torn reads
    };
    static constexpr std::uint64_t kItems = 2'000'000;
    auto queue = std::make_unique<SpscQueue<Item, 1024>>();

    std::thread producer([&] {
        set_current_thread_name("spsc-producer");
        for (std::uint64_t i = 0; i < kItems; ++i) {
            const Item item{i, i * 0x9E3779B97F4A7C15ULL};
            while (!queue->try_push(item)) {
                cpu_relax();
            }
        }
    });

    std::uint64_t expected = 0;
    std::uint64_t errors = 0;
    std::array<Item, 64> batch{};
    while (expected < kItems) {
        // Alternate single pops and batch pops to exercise both paths.
        if (expected % 2 == 0) {
            Item item{};
            if (queue->try_pop(item)) {
                errors +=
                    item.sequence != expected || item.check != expected * 0x9E3779B97F4A7C15ULL;
                ++expected;
            } else {
                cpu_relax();
            }
        } else {
            const std::size_t n = queue->pop_batch(batch);
            for (std::size_t i = 0; i < n; ++i) {
                errors += batch[i].sequence != expected ||
                          batch[i].check != expected * 0x9E3779B97F4A7C15ULL;
                ++expected;
            }
            if (n == 0) {
                cpu_relax();
            }
        }
    }
    producer.join();
    EXPECT_EQ(errors, 0U);
    EXPECT_EQ(expected, kItems);
    Item leftover{};
    EXPECT_FALSE(queue->try_pop(leftover));
}

TEST(Thread, PinningReportsPlatformSupport) {
    if (thread_pinning_supported()) {
        std::thread t([] { EXPECT_TRUE(pin_current_thread(0)); });
        t.join();
    } else {
        EXPECT_FALSE(pin_current_thread(0));
    }
    EXPECT_FALSE(pin_current_thread(-1));
}

}  // namespace
}  // namespace hte
