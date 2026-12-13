#pragma once
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <optional>

#include "hte/oms/order_manager.hpp"

#include <unistd.h>

namespace hte::oms::test {
using namespace std::chrono_literals;

constexpr Price p(std::int64_t value) {
    return *Price::from_units(value);
}
constexpr Quantity q(std::int64_t value) {
    return *Quantity::from_units(value);
}
constexpr Amount a(std::int64_t value) {
    return *Amount::from_units(value);
}

inline InstrumentRegistry instruments() {
    InstrumentRegistry registry;
    for (const auto* symbol : {"X", "Y", "Z"}) {
        const auto result =
            registry.add({symbol, Venue::Simulated, AssetClass::CryptoSpot, symbol,
                          *symbol == 'Z' ? "EUR" : "USD", Price::from_raw(500'000'000),
                          Quantity::from_raw(500'000'000), q(1), a(95), SessionType::Continuous});
        EXPECT_TRUE(result);
    }
    return registry;
}

constexpr InstrumentId x{0};
constexpr InstrumentId y{1};
constexpr InstrumentId z{2};

inline OrderIntent buy(std::int64_t units = 2, InstrumentId id = x) {
    return {id, Side::Buy, OrderType::Limit, TimeInForce::GoodTillCancel, p(100), q(units)};
}

class Oms : public ::testing::Test {
protected:
    using State = OrderState;
    using Error = OrderError;
    InstrumentRegistry registry = instruments();
    SimulatedClock clock{Timestamp{10s}};
    AdmissionLimits limits{q(10), a(1000), q(15), a(2500), a(50), a(1), 1000, 20, 5s, 1s};
    std::map<std::string, Amount> funds{{"USD", a(5000)}, {"EUR", a(5000)}};
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("hte-oms-" + std::to_string(::getpid()) + "-" +
         ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::optional<OrderManager> manager;

    bool owns_path{};
    void SetUp() override {
        ASSERT_FALSE(std::filesystem::exists(path));
        owns_path = true;
    }
    void TearDown() override {
        if (!owns_path) {
            return;
        }
        manager.reset();
        std::filesystem::remove(path);
    }
    void market(InstrumentId id = x, std::int64_t mid = 100,
                TradingStatus status = TradingStatus::Trading) {
        manager->update_market(
            {{id, clock.now(), clock.now(), 1}, p(mid - 1), q(1), p(mid + 1), q(1)}, status);
    }
    void start() {
        manager.emplace(registry, clock, limits, funds, path);
        ASSERT_FALSE(manager->fault());
        manager->set_account_trusted(true);
        market(x);
        market(y);
        market(z);
    }
    SimulatedGateway& venue() { return manager->simulator(); }
    const ManagedOrder& order(ClientOrderId id) { return *manager->find(id); }
    ClientOrderId open(OrderIntent intent = buy()) {
        auto result = manager->submit(intent);
        EXPECT_TRUE(result);
        EXPECT_TRUE(venue().process_next());
        return result.value();
    }
    void denied(OrderIntent intent, Error expected) {
        const auto pending = venue().pending();
        EXPECT_EQ(manager->submit(intent), std::unexpected(expected));
        EXPECT_EQ(venue().pending(), pending);
    }
};
}  // namespace hte::oms::test
