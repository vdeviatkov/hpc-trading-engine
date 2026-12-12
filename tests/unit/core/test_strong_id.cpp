#include <gtest/gtest.h>

#include <type_traits>
#include <unordered_set>

#include "hte/core/strong_id.hpp"

namespace hte {
namespace {

static_assert(!std::is_convertible_v<InstrumentId, OrderId>);
static_assert(!std::is_convertible_v<std::uint32_t, InstrumentId>);
static_assert(std::is_trivially_copyable_v<InstrumentId>);
static_assert(sizeof(InstrumentId) == sizeof(std::uint32_t));
static_assert(sizeof(OrderId) == sizeof(std::uint64_t));

TEST(StrongId, DefaultConstructedIsInvalid) {
    constexpr InstrumentId id;
    EXPECT_FALSE(id.is_valid());
    EXPECT_EQ(id, InstrumentId::invalid());
}

TEST(StrongId, ExplicitValueIsValidAndRoundTrips) {
    constexpr InstrumentId id{0};
    EXPECT_TRUE(id.is_valid());
    EXPECT_EQ(id.value(), 0U);
}

TEST(StrongId, OrderingFollowsValue) {
    EXPECT_LT(OrderId{1}, OrderId{2});
    EXPECT_EQ(OrderId{7}, OrderId{7});
    EXPECT_NE(OrderId{7}, OrderId{8});
}

TEST(StrongId, Hashable) {
    std::unordered_set<OrderId> ids{OrderId{1}, OrderId{2}, OrderId{1}};
    EXPECT_EQ(ids.size(), 2U);
    EXPECT_TRUE(ids.contains(OrderId{2}));
}

}  // namespace
}  // namespace hte
