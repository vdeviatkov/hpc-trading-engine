// hte_log_inspect: validates and summarizes event log files.
//
// For each file:
// - verifies the header and every record checksum, and reports how the file
//   ends (clean end, truncated tail, or corruption with byte offset);
// - counts records by type and annotation kind, and the time span;
// - with --verify-replay (Coinbase logs): re-normalizes every raw message
//   with a fresh FeedHandler and checks the result is byte-identical to the
//   recorded normalized events (deterministic normalization), then rebuilds
//   the L2 books from the normalized stream and reports their final state.
//
// Exit status: 0 if all files are intact (a truncated tail is reported but
// tolerated, since it is the expected result of a crash), 1 otherwise.

#include <cstdio>
#include <deque>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/event_codec.hpp"
#include "hte/data/event_log.hpp"
#include "hte/market/instrument_registry.hpp"
#include "hte/orderbook/l2_book.hpp"

namespace {

using namespace hte;

template <typename... Args>
void out(std::format_string<Args...> format, Args&&... args) {
    std::fputs(std::format(format, std::forward<Args>(args)...).c_str(), stdout);
}

struct FileReport {
    bool intact = true;
    bool replay_ok = true;
};

void apply_to_books(std::vector<L2Book>& books, const MarketEvent& event) {
    const auto index = header_of(event).instrument.value();
    if (index >= books.size()) {
        return;
    }
    std::visit(
        [&](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, BookResetEvent> || std::is_same_v<T, BookLevelUpdate> ||
                          std::is_same_v<T, BookSnapshotEndEvent>) {
                (void)books[index].apply(e);
            }
        },
        event);
}

FileReport inspect(const std::string& path, bool verify_replay) {
    FileReport report;
    auto reader = EventLogReader::open(path);
    if (!reader) {
        out("{}: ERROR {}\n", path, reader.error());
        report.intact = false;
        return report;
    }
    out("{}\n  format v{}, source '{}', created {}\n", path, reader->header().version,
        reader->header().source, format_rfc3339(reader->header().created_at));

    std::map<std::string, std::uint64_t> counts;
    Timestamp first{};
    Timestamp last{};
    std::uint64_t records = 0;

    // Replay state.
    InstrumentRegistry registry;
    std::unique_ptr<coinbase::FeedHandler> handler;
    std::deque<std::vector<std::byte>> expected;  // re-normalized, encoded
    std::vector<L2Book> books;
    std::uint64_t compared = 0;
    std::uint64_t mismatches = 0;
    std::vector<std::byte> scratch;

    const auto ensure_handler = [&] {
        if (!handler) {
            for (const Instrument& instrument : registry.instruments()) {
                books.emplace_back(instrument.id);
            }
            handler =
                std::make_unique<coinbase::FeedHandler>(registry, [&](const MarketEvent& event) {
                    std::vector<std::byte> bytes;
                    encode_market_event(event, bytes);
                    expected.push_back(std::move(bytes));
                });
        }
    };

    LogRecord record;
    LogReadStatus status = LogReadStatus::Ok;
    while ((status = reader->next(record)) == LogReadStatus::Ok) {
        if (records++ == 0) {
            first = record.receive_time;
        }
        last = record.receive_time;
        ++counts[std::string{to_string(record.type)}];

        switch (record.type) {
            case RecordType::Instrument: {
                const auto instrument = decode_instrument(record.payload);
                if (!instrument) {
                    out("  ERROR bad instrument record: {}\n", to_string(instrument.error()));
                    report.intact = false;
                    break;
                }
                if (verify_replay && !handler) {
                    if (!registry.find(instrument->spec.venue, instrument->spec.symbol)) {
                        const auto id = registry.add(instrument->spec);
                        if (!id || *id != instrument->id) {
                            out("  ERROR instrument id mismatch for {}\n", instrument->spec.symbol);
                            report.replay_ok = false;
                        }
                    }
                }
                break;
            }
            case RecordType::Annotation: {
                const auto annotation = decode_annotation(record.payload);
                if (!annotation) {
                    report.intact = false;
                    break;
                }
                ++counts["  annotation:" + std::string{to_string(annotation->kind)}];
                if (annotation->kind == AnnotationKind::SequenceGap ||
                    annotation->kind == AnnotationKind::Disconnected ||
                    annotation->kind == AnnotationKind::Note) {
                    out("  {} {}: {}\n", format_rfc3339(record.receive_time),
                        to_string(annotation->kind), annotation->text.substr(0, 160));
                }
                // Mirror the recorder: it resets the handler on connect/disconnect.
                if (verify_replay && (annotation->kind == AnnotationKind::Connected ||
                                      annotation->kind == AnnotationKind::Disconnected)) {
                    ensure_handler();
                    handler->on_connection_reset(record.receive_time);
                }
                break;
            }
            case RecordType::RawMessage:
                if (verify_replay) {
                    ensure_handler();
                    const std::string_view text{
                        reinterpret_cast<const char*>(record.payload.data()),
                        record.payload.size()};
                    (void)handler->on_message(text, record.receive_time);
                }
                break;
            case RecordType::NormalizedEvent: {
                const auto event = decode_market_event(record.payload);
                if (!event) {
                    out("  ERROR bad event record: {}\n", to_string(event.error()));
                    report.intact = false;
                    break;
                }
                if (verify_replay) {
                    ensure_handler();
                    ++compared;
                    const std::vector<std::byte> recorded(record.payload.begin(),
                                                          record.payload.end());
                    if (expected.empty() || expected.front() != recorded) {
                        if (mismatches++ < 5) {
                            out("  MISMATCH at record {}\n", records);
                        }
                    }
                    if (!expected.empty()) {
                        expected.pop_front();
                    }
                    apply_to_books(books, *event);
                }
                break;
            }
            default:
                ++counts["unknown_type"];
                break;
        }
    }

    const double span_s = std::chrono::duration<double>(last - first).count();
    out("  {} records over {:.1f} s ({} .. {})\n", records, span_s, format_rfc3339(first),
        format_rfc3339(last));
    for (const auto& [name, count] : counts) {
        out("  {:<28} {}\n", name, count);
    }
    out("  end of file: {} at byte {}\n", to_string(status), reader->offset());
    if (status == LogReadStatus::Corrupt) {
        report.intact = false;
    }

    if (verify_replay && handler) {
        // Events still pending can only be a tail cut by truncation.
        const bool tail_ok = expected.empty() || status == LogReadStatus::TruncatedTail;
        report.replay_ok = report.replay_ok && mismatches == 0 && tail_ok;
        out("  replay: {} normalized events compared, {} mismatches, {} pending -> {}\n", compared,
            mismatches, expected.size(), report.replay_ok ? "DETERMINISTIC" : "FAILED");
        const auto& stats = handler->stats();
        out("  feed: msgs={} heartbeats={} snapshots={} l2_updates={} trades={} gaps={} errors={} "
            "before_snapshot={}\n",
            stats.messages, stats.heartbeats, stats.l2_snapshots, stats.l2_updates, stats.trades,
            stats.sequence_gaps, stats.protocol_errors, stats.updates_before_snapshot);
        for (std::size_t i = 0; i < books.size(); ++i) {
            const L2Book& book = books[i];
            const auto bid = book.best_bid();
            const auto ask = book.best_ask();
            out("  book {:<10} {:<12} levels {}/{} best {} / {}{}\n",
                registry.instruments()[i].spec.symbol, to_string(book.state()),
                book.level_count(Side::Buy), book.level_count(Side::Sell),
                bid ? to_string(bid->price) : std::string{"-"},
                ask ? to_string(ask->price) : std::string{"-"},
                book.is_crossed() ? " CROSSED" : "");
        }
    }
    return report;
}

}  // namespace

int main(int argc, char** argv) {
    bool verify_replay = false;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--verify-replay") {
            verify_replay = true;
        } else if (arg.starts_with("--")) {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 64;
        } else {
            files.emplace_back(arg);
        }
    }
    if (files.empty()) {
        std::puts("usage: hte_log_inspect [--verify-replay] FILE...");
        return 64;
    }
    bool ok = true;
    for (const std::string& file : files) {
        const FileReport report = inspect(file, verify_replay);
        ok = ok && report.intact && report.replay_ok;
    }
    return ok ? 0 : 1;
}
