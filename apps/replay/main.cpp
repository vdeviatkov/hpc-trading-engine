// hte_replay: deterministic replay of recorded event logs through the
// event loop on a SimulatedClock.
//
//   hte_replay PATH... [--source normalized|raw|both] [--repeat N] [--interval-ms N]
//
// PATH may be .hlog files or directories (all *.hlog, in name order).
// The DeterminismProbe handler maintains L2 books, fires a snapshot timer
// every interval of simulated time and fingerprints every callback.
// --repeat replays N times and requires identical fingerprints; --source
// both replays the recorded normalized events and the raw venue messages
// (re-normalized) and requires them to match. Exit status 1 on mismatch.

#include <chrono>
#include <cstdio>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hte/adapters/coinbase/coinbase_log_source.hpp"
#include "hte/core/clock.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/log_event_source.hpp"
#include "hte/events/determinism_probe.hpp"
#include "hte/events/event_loop.hpp"

namespace {

using namespace hte;

template <typename... Args>
void out(std::format_string<Args...> format, Args&&... args) {
    std::fputs(std::format(format, std::forward<Args>(args)...).c_str(), stdout);
}

struct Result {
    std::uint64_t fingerprint = 0;
    ReplayStats stats;
    double wall_seconds = 0;
    std::optional<std::string> error;
};

Result replay_once(const std::vector<std::filesystem::path>& files, bool raw,
                   std::size_t instrument_count, Duration interval, bool print_books) {
    std::unique_ptr<EventSource> source;
    LogEventSource* normalized = nullptr;
    coinbase::RawLogEventSource* raw_source = nullptr;
    if (raw) {
        auto s = std::make_unique<coinbase::RawLogEventSource>(files);
        raw_source = s.get();
        source = std::move(s);
    } else {
        auto s = std::make_unique<LogEventSource>(files);
        normalized = s.get();
        source = std::move(s);
    }

    SimulatedClock clock;
    DeterminismProbe probe{instrument_count, interval};
    ReplayLoop loop{clock, probe};
    const auto start = std::chrono::steady_clock::now();
    Result result;
    result.stats = loop.run(*source);
    result.wall_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    result.fingerprint = probe.fingerprint();
    result.error = raw ? raw_source->error() : normalized->error();

    if (print_books) {
        for (const L2Book& book : probe.books()) {
            const auto bid = book.best_bid();
            const auto ask = book.best_ask();
            out("    book {}: {} levels {}/{} best {} / {}\n", book.instrument().value(),
                to_string(book.state()), book.level_count(Side::Buy), book.level_count(Side::Sell),
                bid ? to_string(bid->price) : std::string{"-"},
                ask ? to_string(ask->price) : std::string{"-"});
        }
    }
    return result;
}

void print_result(std::string_view label, const Result& r) {
    const double span =
        std::chrono::duration<double>(r.stats.last_event - r.stats.first_event).count();
    out("  {:<10} fingerprint {:016x} | events {} timers {} clock regressions {} | "
        "simulated {:.1f} s in {:.3f} s wall ({:.1f} M events/s, {:.0f}x real time)\n",
        label, r.fingerprint, r.stats.events, r.stats.timers_fired, r.stats.clock_regressions, span,
        r.wall_seconds, static_cast<double>(r.stats.events) / r.wall_seconds / 1e6,
        span / r.wall_seconds);
    if (r.error) {
        out("  ERROR {}\n", *r.error);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::filesystem::path> paths;
    std::string source = "normalized";
    int repeat = 1;
    long interval_ms = 1000;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--source" && i + 1 < argc) {
            source = argv[++i];
        } else if (arg == "--repeat" && i + 1 < argc) {
            repeat = std::stoi(argv[++i]);
        } else if (arg == "--interval-ms" && i + 1 < argc) {
            interval_ms = std::stol(argv[++i]);
        } else if (!arg.starts_with("--")) {
            paths.emplace_back(arg);
        } else {
            paths.clear();
            break;
        }
    }
    if (paths.empty() || repeat < 1 || interval_ms < 1 ||
        (source != "normalized" && source != "raw" && source != "both")) {
        std::fputs(
            "usage: hte_replay PATH... [--source normalized|raw|both] [--repeat N] "
            "[--interval-ms N]\n",
            stderr);
        return 64;
    }

    const auto files = expand_log_paths(paths);
    const auto instruments = LogEventSource::read_instruments(files);
    out("replaying {} file(s), {} instrument(s):", files.size(), instruments.size());
    for (const Instrument& instrument : instruments) {
        out(" {}={}", instrument.id.value(), instrument.spec.symbol);
    }
    out("\n");

    const Duration interval = std::chrono::milliseconds{interval_ms};
    bool ok = true;
    std::optional<std::uint64_t> reference;
    const auto check = [&](const Result& r) {
        ok = ok && !r.error && r.stats.events > 0;
        if (!reference) {
            reference = r.fingerprint;
        } else if (*reference != r.fingerprint) {
            ok = false;
        }
    };
    for (int run = 0; run < repeat; ++run) {
        const bool last = run == repeat - 1;
        if (source != "raw") {
            const Result r = replay_once(files, false, instruments.size(), interval,
                                         last && source == "normalized");
            print_result(std::format("normalized#{}", run + 1), r);
            check(r);
        }
        if (source != "normalized") {
            const Result r = replay_once(files, true, instruments.size(), interval, last);
            print_result(std::format("raw#{}", run + 1), r);
            check(r);
        }
    }
    out("{}\n", ok ? "DETERMINISTIC: all fingerprints identical"
                   : "FAILED: fingerprints differ or replay error");
    return ok ? 0 : 1;
}
