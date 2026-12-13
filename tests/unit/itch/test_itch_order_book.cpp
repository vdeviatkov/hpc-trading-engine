#include <gtest/gtest.h>

#include <array>
#include <map>
#include <vector>

#include "hte/core/random.hpp"
#include "hte/itch/order_book.hpp"

#include "itch_test_builder.hpp"

namespace hte::itch {
namespace {

using test::MessageBuilder;

template <typename Book>
void feed(Book& book, const MessageBuilder& m) {
    ASSERT_EQ(decode(m.bytes(), book), DecodeStatus::Ok);
}

template <typename Book>
class ItchOrderBookTest : public ::testing::Test {
protected:
    void TearDown() override {
        const auto violation = book_.find_invariant_violation();
        EXPECT_FALSE(violation.has_value()) << *violation;
    }
    Book book_{OrderBookConfig{.max_orders = 1024}};
};

using Books =
    ::testing::Types<BasicOrderBook<PagedOrderIndex>, BasicOrderBook<BasicOrderIndex<IdentityHash>>,
                     BasicOrderBook<BasicOrderIndex<MixHash>>>;
TYPED_TEST_SUITE(ItchOrderBookTest, Books);

constexpr std::uint16_t kAapl = 13;

TYPED_TEST(ItchOrderBookTest, AddBuildsLevelsWithTotals) {
    auto& book = this->book_;
    feed(book, test::add_order(kAapl, 1, 1, 'B', 100, "AAPL", 1'632'400));
    feed(book, test::add_order(kAapl, 2, 2, 'B', 200, "AAPL", 1'632'400));
    feed(book, test::add_order(kAapl, 3, 3, 'B', 50, "AAPL", 1'632'300));
    feed(book, test::add_order(kAapl, 4, 4, 'S', 70, "AAPL", 1'633'400));
    EXPECT_EQ(book.best_bid(kAapl), (PriceLevel{1'632'400, 300, 2}));
    EXPECT_EQ(book.best_ask(kAapl), (PriceLevel{1'633'400, 70, 1}));
    std::array<PriceLevel, 4> levels{};
    ASSERT_EQ(book.depth(kAapl, 'B', levels), 2U);
    EXPECT_EQ(levels[1], (PriceLevel{1'632'300, 50, 1}));
    EXPECT_EQ(book.live_orders(), 4U);
    EXPECT_EQ(book.live_levels(), 3U);
    EXPECT_EQ(book.stats().peak_orders, 4U);
    EXPECT_FALSE(book.best_bid(kAapl + 1).has_value());  // other stocks unaffected
}

TYPED_TEST(ItchOrderBookTest, ExecutionsAndCancelsAreCumulative) {
    auto& book = this->book_;
    feed(book, test::add_order(kAapl, 1, 1, 'S', 300, "AAPL", 1'000'000));
    feed(book, test::executed(kAapl, 2, 1, 100, 1));
    EXPECT_EQ(book.best_ask(kAapl)->shares, 200U);
    feed(book, test::cancel(kAapl, 3, 1, 50));
    EXPECT_EQ(book.best_ask(kAapl)->shares, 150U);
    MessageBuilder c{'C', 36};
    c.header(kAapl, 0, 4).u64(11, 1).u32(19, 150).u64(23, 2).ch(31, 'Y').u32(32, 999'900);
    feed(book, c);  // executes the remaining 150: the order dies
    EXPECT_FALSE(book.best_ask(kAapl).has_value());
    EXPECT_EQ(book.live_orders(), 0U);
    EXPECT_EQ(book.stats().violations(), 0U);
}

TYPED_TEST(ItchOrderBookTest, DeleteRemovesOrderAndEmptyLevel) {
    auto& book = this->book_;
    feed(book, test::add_order(kAapl, 1, 1, 'B', 100, "AAPL", 500'000));
    feed(book, test::add_order(kAapl, 2, 2, 'B', 100, "AAPL", 490'000));
    feed(book, test::order_delete(kAapl, 3, 1));
    EXPECT_EQ(book.best_bid(kAapl)->price, 490'000U);
    EXPECT_EQ(book.live_levels(), 1U);
}

TYPED_TEST(ItchOrderBookTest, ReplaceMovesOrderKeepsSideAndStock) {
    auto& book = this->book_;
    feed(book, test::add_order(kAapl, 1, 10, 'S', 100, "AAPL", 2'000'000));
    feed(book, test::add_order(kAapl, 2, 11, 'S', 100, "AAPL", 2'000'000));
    feed(book, test::replace(kAapl, 3, 10, 12, 40, 1'990'000));
    EXPECT_EQ(book.best_ask(kAapl), (PriceLevel{1'990'000, 40, 1}));
    // The original reference number is gone; the new one is live.
    feed(book, test::order_delete(kAapl, 4, 10));
    EXPECT_EQ(book.stats().unknown_order, 1U);
    feed(book, test::order_delete(kAapl, 5, 12));
    EXPECT_EQ(book.best_ask(kAapl), (PriceLevel{2'000'000, 100, 1}));
}

TYPED_TEST(ItchOrderBookTest, ReplaceLosesTimePriority) {
    auto& book = this->book_;
    feed(book, test::add_order(kAapl, 1, 1, 'B', 100, "AAPL", 1'000'000));
    feed(book, test::add_order(kAapl, 2, 2, 'B', 100, "AAPL", 1'000'000));
    feed(book, test::replace(kAapl, 3, 1, 3, 100, 1'000'000));  // same price, new ref
    // FIFO is now 2, 3: deleting 2 leaves exactly the replaced order.
    feed(book, test::order_delete(kAapl, 4, 2));
    EXPECT_EQ(book.best_bid(kAapl), (PriceLevel{1'000'000, 100, 1}));
}

TYPED_TEST(ItchOrderBookTest, InconsistentMessagesAreCountedNotApplied) {
    auto& book = this->book_;
    feed(book, test::executed(kAapl, 1, 99, 10, 1));  // unknown order
    feed(book, test::cancel(kAapl, 1, 99, 10));
    feed(book, test::order_delete(kAapl, 1, 99));
    feed(book, test::replace(kAapl, 1, 99, 100, 1, 1));
    EXPECT_EQ(book.stats().unknown_order, 4U);

    feed(book, test::add_order(kAapl, 2, 1, 'B', 100, "AAPL", 1'000'000));
    feed(book, test::add_order(kAapl, 2, 1, 'B', 100, "AAPL", 1'000'000));  // duplicate ref
    EXPECT_EQ(book.stats().duplicate_order, 1U);
    feed(book, test::add_order(kAapl, 2, 2, 'Z', 100, "AAPL", 1'000'000));  // bad side
    EXPECT_EQ(book.stats().invalid_side, 1U);
    feed(book, test::executed(kAapl, 3, 1, 150, 2));  // more than remaining
    EXPECT_EQ(book.stats().overfill, 1U);
    EXPECT_EQ(book.live_orders(), 0U);
}

TYPED_TEST(ItchOrderBookTest, CapacityExceededIsCounted) {
    TypeParam small{OrderBookConfig{.max_orders = 2}};
    feed(small, test::add_order(kAapl, 1, 1, 'B', 1, "AAPL", 1));
    feed(small, test::add_order(kAapl, 1, 2, 'B', 1, "AAPL", 2));
    feed(small, test::add_order(kAapl, 1, 3, 'B', 1, "AAPL", 3));
    EXPECT_EQ(small.stats().capacity_exceeded, 1U);
    EXPECT_EQ(small.live_orders(), 2U);
}

TYPED_TEST(ItchOrderBookTest, StockDirectoryProvidesSymbols) {
    auto& book = this->book_;
    MessageBuilder r{'R', 39};
    r.header(kAapl, 0, 1).alpha(11, 8, "AAPL");
    feed(book, r);
    EXPECT_EQ(book.symbol(kAapl), "AAPL");
    EXPECT_EQ(book.find_locate("AAPL"), kAapl);
    EXPECT_FALSE(book.find_locate("MSFT").has_value());
    EXPECT_EQ(book.symbol(1), "");
}

/// Randomized differential test against a trivially correct model: a map of
/// live orders, with levels recomputed by scanning.
TYPED_TEST(ItchOrderBookTest, RandomizedAgainstNaiveModel) {
    struct ModelOrder {
        std::uint16_t locate;
        char side;
        std::uint32_t price;
        std::uint32_t shares;
    };
    std::map<std::uint64_t, ModelOrder> model;
    TypeParam book{OrderBookConfig{.max_orders = 4096}};
    Rng rng{2019};
    std::uint64_t next_ref = 1;
    std::vector<std::uint64_t> live;

    const auto random_live = [&]() -> std::uint64_t {
        return live[static_cast<std::size_t>(
            uniform_int<std::int64_t>(rng, 0, static_cast<std::int64_t>(live.size()) - 1))];
    };
    const auto drop = [&](std::uint64_t ref) {
        model.erase(ref);
        live.erase(std::ranges::find(live, ref));
    };

    for (int step = 0; step < 100'000; ++step) {
        const int roll = uniform_int(rng, 0, 99);
        const int add_threshold = live.size() > 2000 ? 20 : 40;  // keep the book bounded
        if (roll < add_threshold || live.empty()) {
            const auto locate = static_cast<std::uint16_t>(uniform_int(rng, 1, 3));
            const char side = uniform_int(rng, 0, 1) == 0 ? 'B' : 'S';
            const auto price = static_cast<std::uint32_t>(
                side == 'B' ? uniform_int(rng, 990, 1000) : uniform_int(rng, 1001, 1011));
            const auto shares = static_cast<std::uint32_t>(uniform_int(rng, 1, 500));
            const std::uint64_t ref = next_ref++;
            feed(book, test::add_order(locate, 0, ref, side, shares, "X", price));
            model[ref] = ModelOrder{locate, side, price, shares};
            live.push_back(ref);
        } else if (roll < 60) {
            const std::uint64_t ref = random_live();
            auto& o = model[ref];
            const auto shares = static_cast<std::uint32_t>(
                uniform_int<std::int64_t>(rng, 1, static_cast<std::int64_t>(o.shares)));
            feed(book, roll < 50 ? test::executed(o.locate, 0, ref, shares, 1)
                                 : test::cancel(o.locate, 0, ref, shares));
            o.shares -= shares;
            if (o.shares == 0) {
                drop(ref);
            }
        } else if (roll < 80) {
            const std::uint64_t ref = random_live();
            feed(book, test::order_delete(model[ref].locate, 0, ref));
            drop(ref);
        } else {
            const std::uint64_t ref = random_live();
            const ModelOrder old = model[ref];
            const std::uint64_t new_ref = next_ref++;
            const auto price = static_cast<std::uint32_t>(
                old.side == 'B' ? uniform_int(rng, 990, 1000) : uniform_int(rng, 1001, 1011));
            const auto shares = static_cast<std::uint32_t>(uniform_int(rng, 1, 500));
            feed(book, test::replace(old.locate, 0, ref, new_ref, shares, price));
            drop(ref);
            model[new_ref] = ModelOrder{old.locate, old.side, price, shares};
            live.push_back(new_ref);
        }

        if (step % 97 == 0) {
            ASSERT_EQ(book.live_orders(), model.size());
            for (std::uint16_t locate = 1; locate <= 3; ++locate) {
                for (const char side : {'B', 'S'}) {
                    std::map<std::uint32_t, PriceLevel> expected;
                    for (const auto& [ref, o] : model) {
                        if (o.locate == locate && o.side == side) {
                            auto& level = expected[o.price];
                            level.price = o.price;
                            level.shares += o.shares;
                            ++level.orders;
                        }
                    }
                    std::array<PriceLevel, 32> got{};
                    const std::size_t n = book.depth(locate, side, got);
                    ASSERT_EQ(n, expected.size());
                    std::size_t i = 0;
                    if (side == 'B') {
                        for (auto it = expected.rbegin(); it != expected.rend(); ++it, ++i) {
                            ASSERT_EQ(got[i], it->second);
                        }
                    } else {
                        for (auto it = expected.begin(); it != expected.end(); ++it, ++i) {
                            ASSERT_EQ(got[i], it->second);
                        }
                    }
                }
            }
            const auto violation = book.find_invariant_violation();
            ASSERT_FALSE(violation.has_value()) << *violation;
        }
    }
    EXPECT_EQ(book.stats().violations(), 0U);
    EXPECT_GT(book.stats().peak_orders, 1000U);  // the generator exercised a deep book
}

}  // namespace
}  // namespace hte::itch
