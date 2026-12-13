// hte_market_recorder: records Coinbase Advanced Trade public market data
// (level2 + market_trades + heartbeats) to versioned binary event logs.
//
// Records, per message: the raw WebSocket text (source of truth) and the
// normalized events derived from it. Connectivity changes and sequence gaps
// are annotated. Each output file is self-contained: it starts with
// instrument definitions, and rotation forces a reconnect so every file
// begins with fresh book snapshots.
//
// Market data only: this program never sends orders and uses no credentials.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "hte/adapters/coinbase/coinbase_feed_handler.hpp"
#include "hte/adapters/coinbase/coinbase_products.hpp"
#include "hte/adapters/coinbase/coinbase_protocol.hpp"
#include "hte/core/clock.hpp"
#include "hte/core/decimal.hpp"
#include "hte/data/event_log.hpp"
#include "hte/market/instrument_registry.hpp"
#include "hte/net/https_client.hpp"
#include "hte/net/websocket_client.hpp"
#include "hte/orderbook/l2_book.hpp"

namespace {

using namespace hte;
namespace fs = std::filesystem;

volatile std::sig_atomic_t g_stop_signal = 0;

extern "C" void handle_signal(int signal) {
    g_stop_signal = signal;
}

struct Options {
    std::vector<std::string> products{"BTC-USD", "ETH-USD", "SOL-USD"};
    fs::path out_dir = "data/coinbase";
    std::uint64_t rotate_bytes = 256ULL << 20;
    std::chrono::minutes rotate_interval{60};
    std::uint64_t max_disk_bytes = 20ULL << 30;
    std::chrono::seconds duration{0};  // 0 = until signalled
    std::chrono::seconds health_interval{10};
    std::chrono::seconds stale_timeout{5};
    bool record_normalized = true;
};

void print_usage() {
    std::puts(
        "usage: hte_market_recorder [options]\n"
        "  --products LIST        comma-separated product ids (default BTC-USD,ETH-USD,SOL-USD)\n"
        "  --out DIR              output directory (default data/coinbase)\n"
        "  --rotate-mb N          rotate files after N MiB (default 256)\n"
        "  --rotate-minutes N     rotate files after N minutes (default 60)\n"
        "  --max-disk-gb N        stop when *.hlog in DIR exceed N GiB (default 20)\n"
        "  --duration-s N         stop after N seconds (default: run until SIGINT/SIGTERM)\n"
        "  --health-interval-s N  health log period (default 10)\n"
        "  --stale-timeout-s N    reconnect if no message for N seconds (default 5)\n"
        "  --no-normalized        record raw messages only");
}

std::optional<Options> parse_options(int argc, char** argv) {
    Options options;
    const auto number = [](std::string_view text) -> std::optional<std::uint64_t> {
        std::uint64_t value = 0;
        for (const char c : text) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            value = value * 10 + static_cast<std::uint64_t>(c - '0');
        }
        return text.empty() ? std::nullopt : std::optional{value};
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto value = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= argc) {
                return std::nullopt;
            }
            return std::string_view{argv[++i]};
        };
        const auto numeric = [&]() -> std::optional<std::uint64_t> {
            const auto v = value();
            return v ? number(*v) : std::nullopt;
        };
        if (arg == "--products") {
            const auto v = value();
            if (!v) {
                return std::nullopt;
            }
            options.products.clear();
            std::stringstream list{std::string{*v}};
            for (std::string item; std::getline(list, item, ',');) {
                if (!coinbase::is_valid_product_id(item)) {
                    std::fprintf(stderr, "invalid product id: %s\n", item.c_str());
                    return std::nullopt;
                }
                options.products.push_back(item);
            }
        } else if (arg == "--out") {
            const auto v = value();
            if (!v) {
                return std::nullopt;
            }
            options.out_dir = std::string{*v};
        } else if (arg == "--rotate-mb") {
            const auto v = numeric();
            if (!v || *v == 0) {
                return std::nullopt;
            }
            options.rotate_bytes = *v << 20;
        } else if (arg == "--rotate-minutes") {
            const auto v = numeric();
            if (!v || *v == 0) {
                return std::nullopt;
            }
            options.rotate_interval = std::chrono::minutes{*v};
        } else if (arg == "--max-disk-gb") {
            const auto v = numeric();
            if (!v || *v == 0) {
                return std::nullopt;
            }
            options.max_disk_bytes = *v << 30;
        } else if (arg == "--duration-s") {
            const auto v = numeric();
            if (!v) {
                return std::nullopt;
            }
            options.duration = std::chrono::seconds{*v};
        } else if (arg == "--health-interval-s") {
            const auto v = numeric();
            if (!v || *v == 0) {
                return std::nullopt;
            }
            options.health_interval = std::chrono::seconds{*v};
        } else if (arg == "--stale-timeout-s") {
            const auto v = numeric();
            if (!v || *v == 0) {
                return std::nullopt;
            }
            options.stale_timeout = std::chrono::seconds{*v};
        } else if (arg == "--no-normalized") {
            options.record_normalized = false;
        } else {
            return std::nullopt;
        }
    }
    if (options.products.empty()) {
        return std::nullopt;
    }
    return options;
}

std::string compact_utc(Timestamp t) {
    // 2026-12-12T19:21:05.123456789Z -> 20261212T192105Z
    const std::string s = format_rfc3339(t);
    return s.substr(0, 4) + s.substr(5, 2) + s.substr(8, 2) + "T" + s.substr(11, 2) +
           s.substr(14, 2) + s.substr(17, 2) + "Z";
}

std::uint64_t directory_log_bytes(const fs::path& dir) {
    std::uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".hlog") {
            total += entry.file_size(ec);
        }
    }
    return total;
}

void log_line(const std::string& text) {
    std::printf("%s %s\n", format_rfc3339(RealtimeClock{}.now()).c_str(), text.c_str());
    std::fflush(stdout);
}

class Recorder {
public:
    Recorder(Options options, InstrumentRegistry registry)
        : options_{std::move(options)},
          registry_{std::move(registry)},
          handler_{registry_, [this](const MarketEvent& event) { on_event(event); }} {
        for (const Instrument& instrument : registry_.instruments()) {
            books_.emplace_back(instrument.id);
        }
        std::vector<std::string> subscribe;
        subscribe.push_back(coinbase::make_subscribe_message(coinbase::kChannelHeartbeats, {}));
        subscribe.push_back(
            coinbase::make_subscribe_message(coinbase::kChannelLevel2, options_.products));
        subscribe.push_back(
            coinbase::make_subscribe_message(coinbase::kChannelMarketTrades, options_.products));
        subscribe_messages_ = subscribe;

        net::WebSocketConfig config{
            .host = std::string{coinbase::kWebSocketHost},
            .port = std::string{coinbase::kWebSocketPort},
            .target = std::string{coinbase::kWebSocketTarget},
            .subscribe_messages = std::move(subscribe),
            .stale_timeout = options_.stale_timeout,
        };
        client_.emplace(
            std::move(config),
            net::WebSocketCallbacks{
                .on_connected = [this] { on_connected(); },
                .on_message = [this](std::string_view m, Timestamp t) { on_message(m, t); },
                .on_disconnected = [this](std::string_view r) { on_disconnected(r); },
                .on_tick = [this](Timestamp now) { on_tick(now); },
            },
            clock_);
    }

    int run() {
        std::error_code ec;
        fs::create_directories(options_.out_dir, ec);
        if (ec) {
            log_line("ERROR cannot create output directory: " + ec.message());
            return 1;
        }
        if (!open_file(clock_.now(), "start")) {
            return 1;
        }
        started_ = clock_.now();
        last_health_ = started_;
        client_->run();
        close_file();
        log_health(clock_.now(), true);
        return exit_code_;
    }

private:
    bool open_file(Timestamp now, std::string_view why) {
        const std::uint64_t used = directory_log_bytes(options_.out_dir);
        if (used >= options_.max_disk_bytes) {
            log_line("ERROR disk budget exhausted (" + std::to_string(used >> 20) +
                     " MiB used); not recording more data");
            exit_code_ = 2;
            return false;
        }
        const fs::path path = options_.out_dir / ("coinbase-" + compact_utc(now) + "-" +
                                                  std::to_string(file_index_++) + ".hlog");
        auto writer = EventLogWriter::create(
            path,
            EventLogHeader{.version = kEventLogVersion, .created_at = now, .source = "coinbase"});
        if (!writer) {
            log_line("ERROR " + writer.error());
            exit_code_ = 1;
            return false;
        }
        writer_.emplace(std::move(*writer));
        file_opened_ = now;
        std::string session = "hte_market_recorder; reason=" + std::string{why} + "; products=";
        for (std::size_t i = 0; i < options_.products.size(); ++i) {
            session += (i > 0 ? "," : "") + options_.products[i];
        }
        writer_->write_annotation(now, AnnotationKind::SessionStart, session);
        for (const Instrument& instrument : registry_.instruments()) {
            writer_->write_instrument(now, instrument);
        }
        log_line("INFO recording to " + path.string());
        return writer_->ok();
    }

    void close_file() {
        if (writer_) {
            const auto bytes = writer_->bytes_written();
            const bool ok = writer_->close();
            log_line(std::string{ok ? "INFO" : "ERROR"} + " closed " + writer_->path().string() +
                     " (" + std::to_string(bytes) + " bytes)");
            writer_.reset();
        }
    }

    /// Any write failure is fatal: continuing would lose data silently.
    void check_writer() {
        if (writer_ && !writer_->ok() && exit_code_ == 0) {
            log_line("ERROR write to " + writer_->path().string() + " failed; stopping");
            exit_code_ = 1;
            client_->stop();
        }
    }

    void on_event(const MarketEvent& event) {
        ++events_;
        const EventHeader& header = header_of(event);
        if (options_.record_normalized && writer_) {
            writer_->write_event(header.receive_time, event);
        }
        if (header.instrument.value() < books_.size()) {
            L2Book& book = books_[header.instrument.value()];
            std::visit(
                [&book](const auto& e) {
                    using T = std::decay_t<decltype(e)>;
                    if constexpr (std::is_same_v<T, BookResetEvent> ||
                                  std::is_same_v<T, BookLevelUpdate> ||
                                  std::is_same_v<T, BookSnapshotEndEvent>) {
                        (void)book.apply(e);
                    }
                },
                event);
        }
    }

    void on_connected() {
        if (!writer_) {
            return;
        }
        const Timestamp now = clock_.now();
        writer_->write_annotation(now, AnnotationKind::Connected,
                                  std::string{coinbase::kWebSocketHost});
        handler_.on_connection_reset(now);
        for (const std::string& message : subscribe_messages_) {
            writer_->write_annotation(now, AnnotationKind::Subscribed, message);
        }
        log_line("INFO connected to " + std::string{coinbase::kWebSocketHost});
        check_writer();
    }

    void on_message(std::string_view message, Timestamp receive_time) {
        if (!writer_) {
            return;
        }
        // Raw first: it is the source of truth for re-normalization.
        writer_->write_raw(receive_time, message);
        const coinbase::FeedStatus status = handler_.on_message(message, receive_time);
        if (status == coinbase::FeedStatus::SequenceGap ||
            status == coinbase::FeedStatus::ProtocolError) {
            const bool gap = status == coinbase::FeedStatus::SequenceGap;
            writer_->write_annotation(receive_time,
                                      gap ? AnnotationKind::SequenceGap : AnnotationKind::Note,
                                      handler_.last_error());
            log_line(std::string{"WARN "} + std::string{coinbase::to_string(status)} + ": " +
                     handler_.last_error().substr(0, 300) + "; reconnecting");
            client_->request_reconnect(std::string{coinbase::to_string(status)});
        }
        check_writer();
    }

    void on_disconnected(std::string_view reason) {
        const Timestamp now = clock_.now();
        if (writer_) {
            writer_->write_annotation(now, AnnotationKind::Disconnected, reason);
            handler_.on_connection_reset(now);
        }
        log_line("WARN disconnected: " + std::string{reason});
        if (rotate_pending_ && exit_code_ == 0 && g_stop_signal == 0) {
            rotate_pending_ = false;
            close_file();
            if (!open_file(now, "rotation")) {
                client_->stop();
            }
        }
        check_writer();
    }

    void on_tick(Timestamp now) {
        if (g_stop_signal != 0) {
            log_line("INFO signal " + std::to_string(g_stop_signal) + " received; stopping");
            client_->stop();
            return;
        }
        if (options_.duration.count() > 0 && now - started_ >= options_.duration) {
            log_line("INFO duration reached; stopping");
            client_->stop();
            return;
        }
        if (writer_) {
            writer_->flush();
            const bool too_big = writer_->bytes_written() >= options_.rotate_bytes;
            const bool too_old = now - file_opened_ >= options_.rotate_interval;
            if ((too_big || too_old) && !rotate_pending_) {
                // Reconnect so the next file starts with fresh snapshots.
                rotate_pending_ = true;
                if (client_->connected()) {
                    client_->request_reconnect("file rotation");
                }
            }
        }
        if (now - last_health_ >= options_.health_interval) {
            log_health(now, false);
            last_health_ = now;
            if (directory_log_bytes(options_.out_dir) >= options_.max_disk_bytes) {
                log_line("ERROR disk budget exhausted; stopping");
                exit_code_ = 2;
                client_->stop();
            }
        }
        check_writer();
    }

    void log_health(Timestamp now, bool final_report) {
        const auto& ws = client_->stats();
        const auto& fs_stats = handler_.stats();
        const double seconds =
            std::chrono::duration<double>(now - (final_report ? started_ : last_health_)).count();
        const std::uint64_t messages = ws.messages - (final_report ? 0 : last_messages_);
        last_messages_ = ws.messages;
        std::string line =
            std::string{final_report ? "SUMMARY" : "HEALTH"} +
            " connected=" + (client_->connected() ? "1" : "0") +
            " msgs=" + std::to_string(ws.messages) + " msg/s=" +
            std::to_string(
                static_cast<int>(static_cast<double>(messages) / std::max(seconds, 1e-9))) +
            " events=" + std::to_string(events_) + " trades=" + std::to_string(fs_stats.trades) +
            " snapshots=" + std::to_string(fs_stats.l2_snapshots) +
            " gaps=" + std::to_string(fs_stats.sequence_gaps) +
            " errors=" + std::to_string(fs_stats.protocol_errors) +
            " connects=" + std::to_string(ws.connections) +
            " file_mb=" + std::to_string(writer_ ? writer_->bytes_written() >> 20 : 0);
        for (std::size_t i = 0; i < books_.size(); ++i) {
            const L2Book& book = books_[i];
            line += " | " + registry_.instruments()[i].spec.symbol + " " +
                    std::string{to_string(book.state())};
            const auto bid = book.best_bid();
            const auto ask = book.best_ask();
            if (book.is_valid() && bid && ask) {
                line += " " + to_string(bid->price) + "/" + to_string(ask->price) +
                        (book.is_crossed() ? " CROSSED" : "") +
                        " lv=" + std::to_string(book.level_count(Side::Buy)) + "/" +
                        std::to_string(book.level_count(Side::Sell));
            }
        }
        log_line(line);
    }

    Options options_;
    InstrumentRegistry registry_;
    RealtimeClock clock_;
    coinbase::FeedHandler handler_;
    std::vector<L2Book> books_;
    std::vector<std::string> subscribe_messages_;
    std::optional<net::WebSocketClient> client_;
    std::optional<EventLogWriter> writer_;
    Timestamp started_{};
    Timestamp file_opened_{};
    Timestamp last_health_{};
    std::uint64_t last_messages_ = 0;
    std::uint64_t events_ = 0;
    std::uint32_t file_index_ = 0;
    bool rotate_pending_ = false;
    int exit_code_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    const auto options = parse_options(argc, argv);
    if (!options) {
        print_usage();
        return 64;
    }
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    // Reference data from the venue (never hardcoded tick/lot sizes).
    InstrumentRegistry registry;
    for (const std::string& product_id : options->products) {
        const auto response =
            net::https_get(std::string{coinbase::kRestHost}, std::string{coinbase::kRestPort},
                           std::string{coinbase::kPublicProductPath} + product_id);
        if (!response) {
            log_line("ERROR " + response.error());
            return 1;
        }
        if (response->status != 200) {
            log_line("ERROR product " + product_id + ": HTTP " + std::to_string(response->status) +
                     " " + response->body.substr(0, 200));
            return 1;
        }
        const auto product = coinbase::parse_product(response->body);
        if (!product) {
            log_line("ERROR product " + product_id + ": " + product.error());
            return 1;
        }
        const auto id = registry.add(product->spec);
        if (!id) {
            log_line("ERROR product " + product_id + ": " + std::string{to_string(id.error())});
            return 1;
        }
        log_line("INFO " + product_id + " tick=" + to_string(product->spec.tick_size) +
                 " lot=" + to_string(product->spec.lot_size) + " status=" + product->status);
    }

    Recorder recorder{*options, std::move(registry)};
    return recorder.run();
}
