#include "hte/core/random.hpp"

#include "fixtures.hpp"

namespace hte::oms::test {
namespace {

TEST(Portfolio, AverageCostPartialCloseReversalsAndFees) {
    const auto registry = instruments();
    Portfolio book{registry};
    book.set_cash("USD", a(500));
    ASSERT_TRUE(book.apply_fill(x, Side::Buy, p(10), q(2), a(1)));
    ASSERT_TRUE(book.apply_fill(x, Side::Buy, p(20), q(2), a(1)));
    ASSERT_TRUE(book.apply_fill(x, Side::Sell, p(25), q(1), {}));
    const auto& pos = book.position(x);
    EXPECT_EQ(pos.cost_basis, a(45));
    EXPECT_EQ(pos.realized_pnl, a(10));
    EXPECT_EQ(book.unrealized_pnl(x, p(14)), a(-3));
    EXPECT_EQ(book.cash("USD"), a(463));
    ASSERT_TRUE(book.apply_fill(x, Side::Sell, p(17), q(5), {}));
    EXPECT_EQ(pos.quantity, q(-2));
    EXPECT_EQ(pos.cost_basis, a(-34));
    EXPECT_EQ(pos.realized_pnl, a(16));
    EXPECT_EQ(book.unrealized_pnl(x, p(14)), a(6));
    ASSERT_TRUE(book.apply_fill(x, Side::Buy, p(14), q(3), {}));
    EXPECT_EQ(pos.cost_basis, a(14));
    EXPECT_EQ(pos.realized_pnl, a(22));
    ASSERT_TRUE(book.apply_fill(x, Side::Sell, p(12), q(1), a(1)));
    EXPECT_EQ(pos.cost_basis, a(0));
    EXPECT_EQ(pos.bought, q(7));
    EXPECT_EQ(pos.sold, q(7));
    EXPECT_EQ(pos.fees, a(3));
    EXPECT_EQ(pos.realized_pnl, a(20));
    EXPECT_EQ(book.cash("USD"), a(517));
    ASSERT_TRUE(book.apply_fill(z, Side::Buy, p(20), q(1), a(1)));
    EXPECT_EQ(book.cash("EUR"), a(-21));
    EXPECT_EQ(book.cash("USD"), a(517));
}

TEST(Portfolio, ConservationAcrossFractionalFillsAndRounding) {
    const auto registry = instruments();
    Portfolio book{registry};
    Rng rng{711};
    for (int i = 0; i < 10000; ++i) {
        const auto price = Price::from_raw(uniform_int(rng, 1, 2000000000));
        const auto qty = Quantity::from_raw(uniform_int(rng, 1, 1000000000));
        const auto side = uniform_int(rng, 0, 1) == 0 ? Side::Buy : Side::Sell;
        ASSERT_TRUE(book.apply_fill(x, side, price, qty, Amount::from_raw(1)));
        const auto& pos = book.position(x);
        EXPECT_EQ(book.cash("USD") + pos.cost_basis, pos.realized_pnl - pos.fees);
        EXPECT_EQ(pos.bought - pos.sold, pos.quantity);
    }
    ASSERT_TRUE(book.apply_fill(z, Side::Buy, Price::from_raw(1), Quantity::from_raw(1), {}));
    ASSERT_TRUE(book.apply_fill(z, Side::Sell, Price::from_raw(1), Quantity::from_raw(1), {}));
    EXPECT_EQ(book.cash("EUR"), Amount::from_raw(-1));
    EXPECT_EQ(book.position(z).realized_pnl, Amount::from_raw(-1));
}

TEST(Portfolio, InvalidFillsAndOverflowAreAtomic) {
    const auto registry = instruments();
    Portfolio book{registry};
    EXPECT_FALSE(book.apply_fill({}, Side::Buy, p(1), q(1), {}));
    EXPECT_FALSE(book.apply_fill(x, Side::Buy, p(0), q(1), {}));
    EXPECT_FALSE(book.apply_fill(x, Side::Buy, p(1), q(0), {}));
    EXPECT_FALSE(book.apply_fill(x, Side::Buy, p(1), q(1), a(-1)));
    EXPECT_FALSE(book.unrealized_pnl(x, p(0)));
    EXPECT_FALSE(book.unrealized_pnl({}, p(1)));
    EXPECT_FALSE(book.apply_fill(x, Side::Buy, Price::from_raw(INT64_MAX), q(2), {}));
    const auto max = Quantity::from_raw(INT64_MAX);
    ASSERT_TRUE(book.apply_fill(x, Side::Buy, Price::from_raw(1), max, {}));
    const auto before = book.cash("USD");
    EXPECT_EQ(book.apply_fill(x, Side::Buy, Price::from_raw(1), q(1), {}),
              std::unexpected(PortfolioError::Overflow));
    EXPECT_EQ(book.position(x).bought, max);
    EXPECT_EQ(book.cash("USD"), before);
    EXPECT_FALSE(book.unrealized_pnl(x, p(2)));
    book.set_cash("EUR", Amount::from_raw(INT64_MAX));
    EXPECT_FALSE(book.apply_fill(z, Side::Sell, p(10), q(1), {}));
    EXPECT_EQ(book.position(z).quantity, q(0));
}
}  // namespace
}  // namespace hte::oms::test
