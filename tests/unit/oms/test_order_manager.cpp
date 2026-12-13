#include <fstream>
#include <iterator>

#include "fixtures.hpp"

namespace hte::oms::test {
namespace {
static_assert(!std::is_default_constructible_v<GatewayKey>);
static_assert(!std::is_copy_constructible_v<GatewayKey>);
static_assert(!std::is_copy_constructible_v<OrderManager>);

TEST_F(Oms, NewAckPartialFullAndTerminalGuards) {
    start();
    EXPECT_FALSE(manager->find({}));
    EXPECT_EQ(manager->cancel({}), std::unexpected(Error::UnknownOrder));
    EXPECT_EQ(manager->replace({}, {}, {}), std::unexpected(Error::UnknownOrder));
    EXPECT_EQ(manager->reconcile({}), std::unexpected(Error::UnknownOrder));
    const auto id = manager->submit(buy(3)).value();
    EXPECT_EQ(order(id).state(), State::PendingNew);
    EXPECT_FALSE(manager->cancel(id));
    EXPECT_FALSE(manager->replace(id, p(99), q(2)));
    EXPECT_FALSE(venue().fill(id, p(100), q(1)));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_NE(order(id).venue_order_id, 0U);
    ASSERT_TRUE(venue().fill(id, p(99), q(1), a(1), Delivery::Duplicate));
    EXPECT_EQ(order(id).state(), State::PartiallyFilled);
    EXPECT_EQ(order(id).leaves, q(2));
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    EXPECT_EQ(order(id).state(), State::PartiallyFilled);
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    EXPECT_EQ(order(id).state(), State::Filled);
    EXPECT_EQ(order(id).filled, q(3));
    EXPECT_EQ(order(id).leaves, q(0));
    EXPECT_EQ(manager->portfolio().cash("USD"), a(4700));
    EXPECT_FALSE(manager->cancel(id));
    EXPECT_FALSE(manager->replace(id, p(99), q(2)));
    EXPECT_FALSE(manager->reconcile(id));
    EXPECT_FALSE(venue().fill(id, p(100), q(1)));
    EXPECT_FALSE(venue().expire(id));
    EXPECT_FALSE(venue().process_next());
    EXPECT_NE(open(), id);
}

TEST_F(Oms, RejectAndExpiryReleaseReservations) {
    limits.max_position = q(2);
    start();
    const auto id = manager->submit(buy()).value();
    ASSERT_TRUE(venue().process_next(RequestOutcome::Reject, Delivery::Duplicate));
    EXPECT_EQ(order(id).state(), State::Rejected);
    EXPECT_EQ(order(id).leaves, q(0));
    const auto next = open();
    EXPECT_NE(next, id);
    ASSERT_TRUE(venue().expire(next));
    EXPECT_EQ(order(next).state(), State::Canceled);
    const auto third = open();
    ASSERT_TRUE(venue().fill(third, p(99), q(1)));
    ASSERT_TRUE(venue().expire(third));
    EXPECT_EQ(order(third).filled, q(1));
    EXPECT_EQ(order(third).leaves, q(0));
    EXPECT_EQ(venue().accepted(), 2U);
}

TEST_F(Oms, CancelRejectAndPartialFillRace) {
    start();
    const auto id = open(buy(4));
    for (const auto expected : {State::Open, State::PartiallyFilled}) {
        ASSERT_TRUE(manager->cancel(id));
        EXPECT_EQ(order(id).state(), State::PendingCancel);
        EXPECT_FALSE(manager->cancel(id));
        EXPECT_FALSE(manager->replace(id, p(99), q(2)));
        ASSERT_TRUE(venue().process_next(RequestOutcome::Reject));
        EXPECT_EQ(order(id).state(), expected);
        ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    }
    ASSERT_TRUE(manager->cancel(id));
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    EXPECT_EQ(order(id).state(), State::PendingCancel);
    ASSERT_TRUE(venue().process_next(RequestOutcome::Process, Delivery::Duplicate));
    EXPECT_EQ(order(id).state(), State::Canceled);
    EXPECT_EQ(order(id).filled, q(3));
    EXPECT_EQ(order(id).leaves, q(0));
}

TEST_F(Oms, TerminalOutcomeWinsOutstandingMutation) {
    start();
    for (bool cancel : {false, true}) {
        for (bool expire : {false, true}) {
            const auto id = open();
            ASSERT_TRUE(cancel ? manager->cancel(id) : manager->replace(id, p(100), q(3)));
            ASSERT_TRUE(expire ? venue().expire(id) : venue().fill(id, p(100), q(2)));
            ASSERT_TRUE(venue().process_next());
            EXPECT_EQ(order(id).state(), expire ? State::Canceled : State::Filled);
            EXPECT_FALSE(manager->fault());
        }
    }
}

TEST_F(Oms, ReplaceAcknowledgmentRejectionAndFillRace) {
    start();
    const auto id = open();
    ASSERT_TRUE(manager->replace(id, p(99), q(4)));
    EXPECT_EQ(order(id).state(), State::PendingReplace);
    EXPECT_FALSE(manager->cancel(id));
    EXPECT_EQ(order(id).leaves, q(2));
    ASSERT_TRUE(venue().process_next(RequestOutcome::Reject));
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_EQ(order(id).price, p(100));
    ASSERT_TRUE(manager->replace(id, p(99), q(4)));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_EQ(order(id).original.quantity, q(2));
    EXPECT_EQ(order(id).price, p(99));
    ASSERT_TRUE(manager->replace(id, p(101), q(5)));
    ASSERT_TRUE(venue().fill(id, p(99), q(1)));
    EXPECT_EQ(order(id).state(), State::PendingReplace);
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::PartiallyFilled);
    EXPECT_EQ(order(id).price, p(99));
    EXPECT_EQ(order(id).leaves, q(3));
    ASSERT_TRUE(manager->replace(id, p(100), q(1)));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::PartiallyFilled);
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    EXPECT_EQ(order(id).filled, q(2));
    EXPECT_EQ(order(id).state(), State::Filled);
}

TEST_F(Oms, LostSubmitAndStatusNeverResubmit) {
    start();
    const auto id = manager->submit(buy()).value();
    ASSERT_TRUE(venue().process_next(RequestOutcome::Lost));
    ASSERT_TRUE(clock.advance_by(1s));
    denied(buy(), Error::Unreconciled);
    EXPECT_EQ(order(id).state(), State::Unknown);
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next(RequestOutcome::Lost));
    denied(buy(), Error::Unreconciled);
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Rejected);
    EXPECT_EQ(venue().accepted(), 0U);
    EXPECT_NE(open(), id);
}

TEST_F(Oms, LostAckAndDroppedStatusReplyRecoverOneWorkingOrder) {
    start();
    const auto id = manager->submit(buy()).value();
    ASSERT_TRUE(venue().process_next(RequestOutcome::Process, Delivery::Lost));
    ASSERT_TRUE(clock.advance_by(1s));
    manager->poll();
    EXPECT_EQ(order(id).state(), State::Unknown);
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next(RequestOutcome::Process, Delivery::Lost));
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next(RequestOutcome::Process, Delivery::Duplicate));
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_EQ(venue().accepted(), 1U);
    EXPECT_EQ(venue().pending(), 0U);
}

TEST_F(Oms, ReplaysMissingFillsInOrderAcrossInstruments) {
    start();
    const auto first = open();
    const auto second = open(buy(3, y));
    ASSERT_TRUE(venue().fill(first, p(99), q(2), a(1), Delivery::Lost));
    ASSERT_TRUE(venue().fill(second, p(100), q(1), a(2), Delivery::Duplicate));
    EXPECT_EQ(manager->portfolio().cash("USD"), a(5000));
    denied(buy(), Error::Unreconciled);
    ASSERT_TRUE(clock.advance_by(1s));
    ASSERT_TRUE(manager->reconcile(first));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(first).state(), State::Filled);
    EXPECT_EQ(order(second).state(), State::PartiallyFilled);
    EXPECT_EQ(manager->portfolio().cash("USD"), a(4699));
    EXPECT_EQ(manager->portfolio().position(y).fees, a(2));
    ASSERT_TRUE(manager->reconcile(second));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(manager->portfolio().cash("USD"), a(4699));
    EXPECT_EQ(venue().accepted(), 2U);
    EXPECT_TRUE(manager->submit(buy()));
}

TEST_F(Oms, LostMutationsAndLostRepliesReconcileAgainstVenue) {
    start();
    const auto id = open();
    ASSERT_TRUE(venue().fill(id, p(100), q(1)));
    for (const bool cancel : {false, true}) {
        for (const bool lost : {true, false}) {
            ASSERT_TRUE(cancel ? manager->cancel(id) : manager->replace(id, p(98), q(4)));
            ASSERT_TRUE(venue().process_next(lost ? RequestOutcome::Lost : RequestOutcome::Process,
                                             Delivery::Lost));
            ASSERT_TRUE(clock.advance_by(1s));
            manager->poll();
            EXPECT_EQ(order(id).state(), State::Unknown);
            ASSERT_TRUE(manager->reconcile(id));
            ASSERT_TRUE(venue().process_next());
            EXPECT_EQ(order(id).state(),
                      cancel && !lost ? State::Canceled : State::PartiallyFilled);
            EXPECT_EQ(order(id).price, !cancel && lost ? p(100) : p(98));
            EXPECT_EQ(order(id).filled, q(1));
        }
    }
    EXPECT_EQ(venue().accepted(), 1U);
}

TEST_F(Oms, LostFinalFillBlocksAdmissionEvenWithoutLaterTraffic) {
    start();
    const auto id = open();
    ASSERT_TRUE(venue().fill(id, p(99), q(2), a(2), Delivery::Lost));
    EXPECT_TRUE(manager->has_report_gap());
    denied(buy(), Error::Unreconciled);
    EXPECT_EQ(manager->replace(id, p(101), q(1)), std::unexpected(Error::Unreconciled));
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_FALSE(manager->has_report_gap());
    EXPECT_EQ(order(id).state(), State::Filled);
    EXPECT_EQ(manager->portfolio().cash("USD"), a(4800));
}

TEST_F(Oms, EarlierQueryResponseCannotUnlockNewerRequest) {
    start();
    const auto id = open();
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Unknown);
    EXPECT_FALSE(manager->cancel(id));
    denied(buy(), Error::Unreconciled);
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_TRUE(manager->cancel(id));
}

TEST_F(Oms, KillCancelsPendingNewAndReplaceOnceConfirmed) {
    start();
    const auto id = open();
    ASSERT_TRUE(manager->replace(id, p(99), q(1)));
    const auto next = manager->submit(buy()).value();
    manager->kill();
    ASSERT_TRUE(venue().process_next());
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(venue().pending(), 2U);
    EXPECT_EQ(order(id).state(), State::PendingCancel);
    EXPECT_EQ(order(next).state(), State::PendingCancel);
    ASSERT_TRUE(venue().process_next(RequestOutcome::Reject));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_EQ(order(next).state(), State::Canceled);
    EXPECT_EQ(venue().pending(), 0U);
    denied(buy(), Error::Killed);
}

TEST_F(Oms, LateAckAfterTimeoutRequiresStatusBeforeTrading) {
    start();
    const auto id = manager->submit(buy()).value();
    ASSERT_TRUE(clock.advance_by(1s));
    manager->poll();
    ASSERT_TRUE(manager->reconcile(id));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::Unknown);
    ASSERT_TRUE(venue().fill(id, p(99), q(1)));
    ASSERT_TRUE(venue().process_next());
    EXPECT_EQ(order(id).state(), State::PartiallyFilled);
    EXPECT_EQ(order(id).filled, q(1));
    EXPECT_EQ(venue().accepted(), 1U);
}

TEST_F(Oms, CashOverflowAfterImprovedSaleLatchesAccountingFault) {
    funds["USD"] = Amount::from_raw(INT64_MAX);
    start();
    const auto id = open();
    ASSERT_TRUE(venue().fill(id, p(100), q(2)));
    auto sell = buy();
    sell.side = Side::Sell;
    const auto sale = open(sell);
    ASSERT_TRUE(venue().fill(sale, p(101), q(2)));
    EXPECT_EQ(manager->fault(), Error::Accounting);
    EXPECT_EQ(manager->portfolio().position(x).quantity, q(2));
    EXPECT_EQ(order(sale).filled, q(0));
    denied(buy(), Error::Accounting);
}

TEST_F(Oms, InvalidSimulatedFillsNeverChangeState) {
    start();
    auto id = open();
    EXPECT_FALSE(venue().fill(id, p(101), q(1)));
    EXPECT_FALSE(venue().fill(id, p(99), q(3)));
    EXPECT_FALSE(venue().fill(id, p(99), q(0)));
    EXPECT_FALSE(venue().fill(id, p(99), Quantity::from_raw(1)));
    EXPECT_FALSE(venue().fill(id, p(99), q(1), a(-1)));
    EXPECT_FALSE(venue().fill(id, p(99), q(1), a(3)));
    EXPECT_EQ(order(id).state(), State::Open);
    EXPECT_EQ(manager->portfolio().cash("USD"), a(5000));
}

TEST_F(Oms, RepeatedFailureSequenceProducesIdenticalJournal) {
    auto run = [&] {
        start();
        const auto rejected = manager->submit(buy()).value();
        ASSERT_TRUE(venue().process_next(RequestOutcome::Reject, Delivery::Lost));
        ASSERT_TRUE(manager->reconcile(rejected));
        ASSERT_TRUE(venue().process_next());
        ASSERT_EQ(order(rejected).state(), State::Rejected);
        const auto id = open();
        ASSERT_TRUE(manager->replace(id, p(99), q(3)));
        ASSERT_TRUE(venue().process_next(RequestOutcome::Process, Delivery::Duplicate));
        ASSERT_TRUE(venue().fill(id, p(98), q(1), a(1), Delivery::Lost));
        ASSERT_TRUE(manager->cancel(id));
        ASSERT_TRUE(venue().process_next());
        ASSERT_TRUE(manager->reconcile(id));
        ASSERT_TRUE(venue().process_next());
        ASSERT_EQ(order(id).state(), State::Canceled);
        ASSERT_EQ(order(id).filled, q(1));
        ASSERT_EQ(manager->portfolio().cash("USD"), a(4901));
        ASSERT_EQ(venue().accepted(), 1U);
        manager.reset();
    };
    auto bytes = [&] {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>{file}, {});
    };
    ASSERT_NO_FATAL_FAILURE(run());
    const auto first = bytes();
    ASSERT_FALSE(first.empty());
    ASSERT_TRUE(std::filesystem::remove(path));
    ASSERT_NO_FATAL_FAILURE(run());
    EXPECT_EQ(bytes(), first);
}

TEST_F(Oms, JournalPrecedesDispatchAndRecordsEachExecutionOnce) {
    start();
    const auto id = manager->submit(buy()).value();
    auto reader = EventLogReader::open(path).value();
    EXPECT_EQ(reader.header().source, "hte-oms-v1");
    LogRecord rec;
    for (int i = 0; i < 6; ++i) {
        ASSERT_EQ(reader.next(rec), LogReadStatus::Ok);
    }
    auto text = [&] {
        return std::string_view{reinterpret_cast<const char*>(rec.payload.data()),
                                rec.payload.size()};
    };
    EXPECT_EQ(text(), "submit 1 0 buy 100000000000 2000000000");
    EXPECT_EQ(venue().accepted(), 0U);
    ASSERT_TRUE(venue().process_next());
    ASSERT_TRUE(venue().fill(id, p(99), q(1), a(1), Delivery::Duplicate));
    manager.reset();
    ASSERT_EQ(reader.next(rec), LogReadStatus::Ok);
    EXPECT_TRUE(text().ends_with("ack 1"));
    ASSERT_EQ(reader.next(rec), LogReadStatus::Ok);
    EXPECT_EQ(text(), "report 2 1 10000000000 fill 99000000000 1000000000 1000000000 0");
    EXPECT_EQ(reader.next(rec), LogReadStatus::End);
    manager.emplace(registry, clock, limits, funds, path);
    EXPECT_EQ(manager->fault(), Error::Journal);
    denied(buy(), Error::Journal);
}
}  // namespace
}  // namespace hte::oms::test
