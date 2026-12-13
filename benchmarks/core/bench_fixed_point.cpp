// Baseline microbenchmarks for Phase 1 primitives.
//
// These establish a reference point, not a performance claim. Record results
// together with hardware, compiler and flags (see docs/benchmarking.md once it
// exists). Run Release builds only.

#include <benchmark/benchmark.h>

#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "hte/core/decimal.hpp"
#include "hte/core/fixed_point.hpp"
#include "hte/core/random.hpp"

namespace {

using hte::Price;
using hte::Quantity;
using hte::RoundingMode;

std::vector<std::string> make_decimal_strings(std::size_t count) {
    hte::Rng rng{7};
    std::vector<std::string> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        // Mimic venue strings: prices with 2..8 decimals.
        const std::int64_t raw =
            hte::uniform_int<std::int64_t>(rng, 1, 200'000'000'000'000) / 10 * 10;
        out.push_back(hte::format_decimal(raw, 9));
    }
    return out;
}

void BM_ParseDecimal(benchmark::State& state) {
    const auto inputs = make_decimal_strings(4096);
    std::size_t i = 0;
    for (auto _ : state) {
        auto result = hte::parse_decimal(inputs[i++ & 4095], 9);
        benchmark::DoNotOptimize(result);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_ParseDecimal);

void BM_FormatDecimal(benchmark::State& state) {
    hte::Rng rng{11};
    std::array<std::int64_t, 4096> values{};
    for (auto& v : values) {
        v = static_cast<std::int64_t>(rng() >> 20);
    }
    std::array<char, hte::kMaxFormattedDecimalLength> buffer{};
    std::size_t i = 0;
    for (auto _ : state) {
        auto length = hte::format_decimal(buffer, values[i++ & 4095], 9);
        benchmark::DoNotOptimize(length);
        benchmark::DoNotOptimize(buffer.data());
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_FormatDecimal);

template <RoundingMode Mode>
void BM_Notional(benchmark::State& state) {
    hte::Rng rng{3};
    std::array<std::pair<Price, Quantity>, 4096> inputs{};
    for (auto& [p, q] : inputs) {
        p = Price::from_raw(hte::uniform_int<std::int64_t>(rng, 1, 100'000'000'000'000));
        q = Quantity::from_raw(hte::uniform_int<std::int64_t>(rng, 1, 10'000'000'000));
    }
    std::size_t i = 0;
    for (auto _ : state) {
        const auto& [p, q] = inputs[i++ & 4095];
        auto result = hte::notional(p, q, Mode);
        benchmark::DoNotOptimize(result);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_Notional<RoundingMode::TowardZero>);
BENCHMARK(BM_Notional<RoundingMode::HalfEven>);

void BM_CheckedAdd(benchmark::State& state) {
    Price accumulator = Price::zero();
    const Price step = Price::from_raw(10'000'000);
    for (auto _ : state) {
        auto result = accumulator.checked_add(step);
        accumulator = result.value_or(Price::zero());
        benchmark::DoNotOptimize(accumulator);
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_CheckedAdd);

}  // namespace
