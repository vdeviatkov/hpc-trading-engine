// Randomized differential test: the reference engine and the naive oracle
// must emit identical report streams for the same random request stream.
// Also checks structural invariants and per-order quantity conservation.
//
// Total: kSeeds * kOpsPerSeed = 10^6 operations (fixed seeds, reproducible
// across platforms).

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "hte/matching/reference_matching_engine.hpp"

#include "matching_test_utils.hpp"
#include "naive_matcher.hpp"
#include "random_order_flow.hpp"

namespace hte {
namespace {

constexpr int kOpsPerSeed = 200'000;
constexpr std::uint64_t kSeeds[] = {1, 2, 3, 42, 20261212};
constexpr int kFullCheckOps = 20'000;  // check state after every op until here
constexpr int kCheckInterval = 64;     // ... then every kCheckInterval ops

void expect_same_state(const ReferenceMatchingEngine& engine, const test::NaiveMatcher& naive,
                       const test::LeavesLedger& ledger) {
    const auto violation = engine.find_invariant_violation();
    ASSERT_FALSE(violation.has_value()) << *violation;
    ASSERT_EQ(engine.resting_order_count(), naive.resting_order_count());
    ASSERT_EQ(engine.resting_order_count(), ledger.leaves().size());
    for (const auto& [id, leaves] : ledger.leaves()) {
        const auto info = engine.find_order(id);
        ASSERT_TRUE(info.has_value()) << "order " << id.value() << " missing";
        ASSERT_EQ(info->remaining, leaves) << "order " << id.value();
    }
    for (const InstrumentId inst : {InstrumentId{0}, InstrumentId{1}}) {
        ASSERT_EQ(engine.best_bid(inst), naive.best(inst, Side::Buy));
        ASSERT_EQ(engine.best_ask(inst), naive.best(inst, Side::Sell));
    }
}

class MatchingRandomized : public ::testing::TestWithParam<std::uint64_t> {};

TEST_P(MatchingRandomized, MatchesNaiveOracle) {
    const std::uint64_t seed = GetParam();
    test::RequestGenerator generator{seed};
    ReferenceMatchingEngine engine;
    test::NaiveMatcher naive;
    for (std::uint32_t i = 0; i < 2; ++i) {
        ASSERT_TRUE(engine.add_instrument(test::make_instrument(i)));
        naive.add_instrument(test::make_instrument(i));
    }

    test::LeavesLedger ledger;
    std::vector<MatchEvent> engine_out;
    std::vector<MatchEvent> naive_out;
    std::uint64_t trades = 0;

    for (int op = 0; op < kOpsPerSeed; ++op) {
        engine_out.clear();
        naive_out.clear();
        const test::Request request = generator.next(engine);
        if (const auto* order = std::get_if<NewOrder>(&request);
            order != nullptr && !engine.find_order(order->id)) {
            ledger.on_request(order->id, order->quantity);
        }
        test::apply_request(engine, request, engine_out);
        test::apply_request(naive, request, naive_out);

        ASSERT_EQ(engine_out, naive_out) << "seed=" << seed << " op=" << op;
        for (const MatchEvent& event : engine_out) {
            const std::string error = ledger.apply(event);
            ASSERT_TRUE(error.empty()) << error << " seed=" << seed << " op=" << op;
            trades += std::holds_alternative<TradeExecuted>(event) ? 1U : 0U;
        }
        if (op < kFullCheckOps || op % kCheckInterval == 0) {
            ASSERT_NO_FATAL_FAILURE(expect_same_state(engine, naive, ledger))
                << "seed=" << seed << " op=" << op;
        }
    }
    ASSERT_NO_FATAL_FAILURE(expect_same_state(engine, naive, ledger));
    // Guard against a generator that silently stops exercising matching.
    EXPECT_GT(trades, static_cast<std::uint64_t>(kOpsPerSeed / 10));
}

INSTANTIATE_TEST_SUITE_P(Seeds, MatchingRandomized, ::testing::ValuesIn(kSeeds));

}  // namespace
}  // namespace hte
