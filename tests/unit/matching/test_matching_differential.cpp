// Differential test: PooledMatchingEngine must be observationally identical
// to ReferenceMatchingEngine (same report stream, same book state) on a long
// random request stream.
//
// Default: 5 seeds x 200k = 10^6 operations per test run. For acceptance runs
// set HTE_DIFF_OPS_PER_SEED, e.g. HTE_DIFF_OPS_PER_SEED=2000000 for 10^7.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <variant>
#include <vector>

#include "hte/matching/pooled_matching_engine.hpp"
#include "hte/matching/reference_matching_engine.hpp"

#include "matching_test_utils.hpp"
#include "random_order_flow.hpp"

namespace hte {
namespace {

constexpr std::uint64_t kSeeds[] = {7, 11, 13, 1234, 987654321};
constexpr int kFullCheckOps = 5'000;
constexpr int kCheckInterval = 128;

std::int64_t ops_per_seed() {
    if (const char* env = std::getenv("HTE_DIFF_OPS_PER_SEED")) {
        return std::strtoll(env, nullptr, 10);
    }
    return 200'000;
}

void expect_same_state(const ReferenceMatchingEngine& reference, const PooledMatchingEngine& pooled,
                       const test::LeavesLedger& ledger) {
    const auto ref_violation = reference.find_invariant_violation();
    ASSERT_FALSE(ref_violation.has_value()) << *ref_violation;
    const auto pooled_violation = pooled.find_invariant_violation();
    ASSERT_FALSE(pooled_violation.has_value()) << *pooled_violation;

    ASSERT_EQ(pooled.resting_order_count(), reference.resting_order_count());
    ASSERT_EQ(pooled.resting_order_count(), ledger.leaves().size());
    for (const auto& [id, leaves] : ledger.leaves()) {
        const auto info = pooled.find_order(id);
        ASSERT_TRUE(info.has_value()) << "order " << id.value() << " missing";
        const auto ref_info = reference.find_order(id);
        ASSERT_TRUE(ref_info.has_value());
        ASSERT_EQ(info->remaining, leaves);
        ASSERT_EQ(info->price, ref_info->price);
        ASSERT_EQ(info->side, ref_info->side);
        ASSERT_EQ(info->instrument, ref_info->instrument);
    }
    for (const InstrumentId inst : {InstrumentId{0}, InstrumentId{1}}) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            std::array<BookLevel, 64> a{};
            std::array<BookLevel, 64> b{};
            const std::size_t na = reference.depth(inst, side, a);
            const std::size_t nb = pooled.depth(inst, side, b);
            ASSERT_EQ(na, nb);
            for (std::size_t i = 0; i < na; ++i) {
                ASSERT_EQ(a[i], b[i]) << "level " << i;
            }
        }
    }
}

class MatchingDifferential : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(MatchingDifferential, PooledMatchesReference) {
    const std::uint64_t seed = GetParam();
    const std::int64_t ops = ops_per_seed();
    test::RequestGenerator generator{seed};
    ReferenceMatchingEngine reference;
    PooledMatchingEngine pooled{{.max_orders = 1U << 16, .max_levels_per_side = 1U << 10}};
    for (std::uint32_t i = 0; i < 2; ++i) {
        ASSERT_TRUE(reference.add_instrument(test::make_instrument(i)));
        ASSERT_TRUE(pooled.add_instrument(test::make_instrument(i)));
    }

    test::LeavesLedger ledger;
    std::vector<MatchEvent> ref_out;
    std::vector<MatchEvent> pooled_out;
    std::uint64_t trades = 0;

    for (std::int64_t op = 0; op < ops; ++op) {
        ref_out.clear();
        pooled_out.clear();
        const test::Request request = generator.next(reference);
        if (const auto* order = std::get_if<NewOrder>(&request);
            order != nullptr && !reference.find_order(order->id)) {
            ledger.on_request(order->id, order->quantity);
        }
        test::apply_request(reference, request, ref_out);
        test::apply_request(pooled, request, pooled_out);

        ASSERT_EQ(pooled_out, ref_out) << "seed=" << seed << " op=" << op;
        for (const MatchEvent& event : ref_out) {
            const std::string error = ledger.apply(event);
            ASSERT_TRUE(error.empty()) << error << " seed=" << seed << " op=" << op;
            trades += std::holds_alternative<TradeExecuted>(event) ? 1U : 0U;
        }
        if (op < kFullCheckOps || op % kCheckInterval == 0) {
            ASSERT_NO_FATAL_FAILURE(expect_same_state(reference, pooled, ledger))
                << "seed=" << seed << " op=" << op;
        }
    }
    ASSERT_NO_FATAL_FAILURE(expect_same_state(reference, pooled, ledger));
    EXPECT_GT(trades, static_cast<std::uint64_t>(ops / 10));
    RecordProperty("operations", std::to_string(ops));
}

INSTANTIATE_TEST_SUITE_P(Seeds, MatchingDifferential, ::testing::ValuesIn(kSeeds));

}  // namespace
}  // namespace hte
