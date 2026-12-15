// Offline validation and held-out evaluation on a closed L2 recording.
#include <array>
#include <format>
#include <iostream>

#include "hte/backtest/recording.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/log_event_source.hpp"
#include "hte/strategy/policy.hpp"

namespace {
using namespace hte;
using backtest::Error;
using strategy::Family;
using strategy::Setting;
namespace fs = std::filesystem;

constexpr std::array families{Family::Crossover,   Family::Momentum, Family::MeanReversion,
                              Family::Pairs,       Family::Breakout, Family::Imbalance,
                              Family::MarketMaking};

// The replay thread owns this cursor. The first event at the exclusive
// cutoff is never dispatched, including when many events share that time.
class Prefix final : public EventSource {
public:
    Prefix(const fs::path& path, std::optional<Timestamp> end) : source_{{path}}, end_{end} {}
    std::optional<TimedEvent> next() override {
        if (stopped_) {
            return {};
        }
        auto item = source_.next();
        if (end_ && item && item->time >= *end_) {
            stopped_ = true;
            return {};
        }
        return item;
    }
    bool incomplete() const noexcept override { return source_.incomplete(); }

private:
    LogEventSource source_;
    std::optional<Timestamp> end_;
    bool stopped_{};
};

struct Leg {
    InstrumentId id;
    Quantity clip;
};

struct Study {
    fs::path input;
    fs::path directory;
    InstrumentRegistry registry;
    std::array<Leg, 2> legs;
    Timestamp validation;
    Timestamp test;
};

struct Trial {
    Amount net;
    std::string rows;
};

std::string csv_string(std::string_view text) {
    std::string result{"\""};
    for (const char c : text) {
        if (c == '"') {
            result.push_back('"');
        }
        result.push_back(c);
    }
    result.push_back('"');
    return result;
}

std::expected<Trial, Error> evaluate(const Study& study, Family family, Setting setting,
                                     bool test) {
    Trial trial{};
    const std::size_t count = family == Family::Pairs ? 2U : 1U;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& leg = study.legs[i];
        const auto& inst = *study.registry.find(leg.id);
        auto config = backtest::exercise_config(inst, backtest::Feed::Book, leg.clip);
        if (!config) {
            return std::unexpected(config.error());
        }
        config->measure_from = test ? study.test : study.validation;
        if (family == Family::Pairs) {
            config->reference = study.legs[1 - i].id;
        }
        if (family == Family::MarketMaking) {
            const auto capacity = leg.clip.checked_mul(2);
            if (!capacity) {
                return std::unexpected(Error::Overflow);
            }
            config->limits.max_position = *capacity;
        }
        Prefix source{study.input, test ? std::nullopt : std::optional{study.test}};
        strategy::Policy policy{family, setting, inst.spec.tick_size, leg.clip};
        const auto stage = test ? "test" : "validation";
        const auto value = strategy::parameter(family, setting);
        const auto journal = study.directory /
                             std::format("{}-{}-{}-{}.journal", stage, to_string(family), value, i);
        const auto result =
            backtest::run(source, study.registry, *config, journal, std::ref(policy));
        if (!result) {
            return std::unexpected(result.error());
        }
        const auto activity = policy.activity();
        if (!activity.warmup || !activity.ready) {
            return std::unexpected(Error::NoMarket);
        }
        const auto total = trial.net.checked_add(result->net_pnl);
        if (!total || policy.overflow()) {
            return std::unexpected(Error::Overflow);
        }
        trial.net = *total;
        trial.rows += std::format(
            "{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", stage,
            to_string(family), value, inst.id.value(), csv_string(inst.spec.symbol),
            csv_string(inst.spec.quote_asset), to_string(leg.clip), activity.warmup,
            result->observations, activity.ready, result->submitted, result->rejected,
            result->fills, result->expirations, activity.passive_bids, activity.passive_asks,
            to_string(result->fees), to_string(result->net_pnl), to_string(result->max_drawdown),
            to_string(result->turnover), to_string(result->position), to_string(result->bid),
            format_rfc3339(result->last_mark));
    }
    return trial;
}

std::expected<std::string, Error> run(const Study& study) {
    std::string csv =
        "stage,strategy,parameter,instrument_id,symbol,currency,clip,warmup,observations,ready,"
        "submitted,rejected,"
        "fills,expirations,passive_bid_intents,passive_ask_intents,fees,net_pnl,max_drawdown,"
        "turnover,position,bid,last_mark\n";
    std::array<Setting, families.size()> chosen{};
    // Freeze every selection before opening the holdout. Validation ties
    // always use the first candidate, including a no-trade tie.
    for (std::size_t i = 0; i < families.size(); ++i) {
        const auto first = evaluate(study, families[i], Setting::First, false);
        if (!first) {
            return std::unexpected(first.error());
        }
        const auto second = evaluate(study, families[i], Setting::Second, false);
        if (!second) {
            return std::unexpected(second.error());
        }
        csv += first->rows;
        csv += second->rows;
        chosen[i] = second->net > first->net ? Setting::Second : Setting::First;
    }
    for (std::size_t i = 0; i < families.size(); ++i) {
        const auto result = evaluate(study, families[i], chosen[i], true);
        if (!result) {
            return std::unexpected(result.error());
        }
        csv += result->rows;
    }
    return csv;
}

std::optional<Timestamp> cutoff(std::string_view text) {
    // Bound the external year before converting to signed epoch nanoseconds.
    if (text.size() < 20 || text.substr(0, 4) < "1970" || text.substr(0, 4) > "2199") {
        return {};
    }
    const auto parsed = parse_rfc3339(text);
    return parsed ? std::optional{*parsed} : std::nullopt;
}

std::optional<Study> prepare(char** argv) {
    const auto validation = cutoff(argv[6]);
    const auto test = cutoff(argv[7]);
    if (!validation || !test || *validation >= *test) {
        return {};
    }
    Study study{argv[1], argv[8], {}, {}, *validation, *test};
    for (const auto& inst : LogEventSource::read_instruments({study.input})) {
        if (study.registry.add(inst.spec) != inst.id) {
            return {};
        }
    }
    for (std::size_t i = 0; i < 2; ++i) {
        const auto size = parse_fixed<Quantity>(argv[3 + i * 2]);
        for (const auto& inst : study.registry.instruments()) {
            if (inst.spec.symbol == argv[2 + i * 2]) {
                if (study.legs[i].id.is_valid() || !size ||
                    !is_valid_order_quantity(inst.spec, *size) ||
                    inst.spec.session != SessionType::Continuous ||
                    inst.spec.asset_class != AssetClass::CryptoSpot) {
                    return {};
                }
                study.legs[i] = {inst.id, *size};
            }
        }
        if (!study.legs[i].id.is_valid()) {
            return {};
        }
    }
    const auto* a = study.registry.find(study.legs[0].id);
    const auto* b = study.registry.find(study.legs[1].id);
    if (a == b || a->spec.quote_asset != b->spec.quote_asset || a->spec.venue != b->spec.venue) {
        return {};
    }
    return study;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 9) {
        std::cerr << "Usage: hte_study FILE.hlog SYMBOL CLIP PEER PEER_CLIP VALIDATION_START "
                     "TEST_START NEW_DIR\n";
        return 2;
    }
    const auto study = prepare(argv);
    if (!study) {
        std::cerr << "Check instrument definitions, symbols, clips and RFC 3339 cutoffs\n";
        return 2;
    }
    std::error_code error;
    if (!fs::create_directory(study->directory, error)) {
        std::cerr << "Expected a new journal directory\n";
        return 1;
    }
    const auto report = run(*study);
    if (!report) {
        std::cerr << hte::backtest::to_string(report.error()) << '\n';
        return 1;
    }
    std::cout << *report << std::flush;
    return std::cout ? 0 : 1;
}
