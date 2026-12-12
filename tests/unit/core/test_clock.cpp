#include <gtest/gtest.h>

#include <chrono>

#include "hte/core/clock.hpp"

namespace hte {
namespace {

using namespace std::chrono_literals;

TEST(SimulatedClock, StartsAtGivenTime) {
    const SimulatedClock clock{timestamp_from_unix_nanos(1'700'000'000'000'000'000)};
    EXPECT_EQ(to_unix_nanos(clock.now()), 1'700'000'000'000'000'000);
}

TEST(SimulatedClock, DefaultStartsAtEpoch) {
    const SimulatedClock clock;
    EXPECT_EQ(to_unix_nanos(clock.now()), 0);
}

TEST(SimulatedClock, AdvancesForward) {
    SimulatedClock clock{timestamp_from_unix_nanos(1'000)};
    ASSERT_TRUE(clock.advance_by(500ns));
    EXPECT_EQ(to_unix_nanos(clock.now()), 1'500);
    ASSERT_TRUE(clock.advance_to(timestamp_from_unix_nanos(2'000)));
    EXPECT_EQ(to_unix_nanos(clock.now()), 2'000);
    // Advancing to the current time is allowed (several events, same timestamp).
    ASSERT_TRUE(clock.advance_to(timestamp_from_unix_nanos(2'000)));
    ASSERT_TRUE(clock.advance_by(0ns));
    EXPECT_EQ(to_unix_nanos(clock.now()), 2'000);
}

TEST(SimulatedClock, RejectsMovingBackwards) {
    SimulatedClock clock{timestamp_from_unix_nanos(1'000)};
    EXPECT_EQ(clock.advance_to(timestamp_from_unix_nanos(999)).error(), ClockError::NonMonotonic);
    EXPECT_EQ(clock.advance_by(-1ns).error(), ClockError::NonMonotonic);
    EXPECT_EQ(to_unix_nanos(clock.now()), 1'000);  // unchanged on failure
}

TEST(SimulatedClock, UsableThroughInterface) {
    SimulatedClock simulated{timestamp_from_unix_nanos(42)};
    const Clock& clock = simulated;
    EXPECT_EQ(to_unix_nanos(clock.now()), 42);
}

TEST(RealtimeClock, ReturnsPlausibleWallTime) {
    const RealtimeClock clock;
    const Clock& base = clock;
    const auto a = base.now();
    const auto b = base.now();
    // After 2020-01-01 and before 2100-01-01.
    EXPECT_GT(to_unix_nanos(a), 1'577'836'800'000'000'000);
    EXPECT_LT(to_unix_nanos(a), 4'102'444'800'000'000'000);
    // Not guaranteed monotonic, but should not jump by more than a minute here.
    EXPECT_LT(std::chrono::abs(b - a), std::chrono::minutes{1});
}

TEST(MonotonicTime, NonDecreasing) {
    const auto a = monotonic_now();
    const auto b = monotonic_now();
    EXPECT_LE(a, b);
}

}  // namespace
}  // namespace hte
