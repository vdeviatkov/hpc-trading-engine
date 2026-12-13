// hte_itch_replay: replays a Nasdaq TotalView-ITCH 5.0 BinaryFILE through
// the decoder and (optionally) the L3 order book, and reports throughput,
// per-message latency, message statistics and book consistency.
//
//   hte_itch_replay FILE [--mode parse|book] [--index paged|paged12|identity|mix]
//                   [--max-orders N] [--latency] [--audit]
//                   [--symbols AAPL,MSFT] [--at HH:MM:SS]...
//
// The file must be uncompressed and is memory-mapped. Results describe
// in-process decoding/book maintenance only (no network, no feed handler).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "hte/core/spsc_queue.hpp"
#include "hte/core/thread.hpp"
#include "hte/data/mapped_file.hpp"
#include "hte/itch/binary_file.hpp"
#include "hte/itch/itch_messages.hpp"
#include "hte/itch/order_book.hpp"

#include "common/cycle_timer.hpp"

namespace {

using namespace hte;
using namespace hte::itch;

template <typename... Args>
void out(std::format_string<Args...> format, Args&&... args) {
    std::fputs(std::format(format, std::forward<Args>(args)...).c_str(), stdout);
}

struct Options {
    std::string file;
    bool book = true;
    std::string index = "paged";
    std::uint32_t max_orders = 1U << 24;
    bool latency = false;
    bool audit = false;
    std::vector<std::string> symbols;
    std::vector<std::uint64_t> checkpoints;       // ns since midnight
    std::optional<std::pair<int, int>> pipeline;  // producer CPU, consumer CPU
    int cpu = -1;                                 // pin the single-threaded run
};

std::optional<std::uint64_t> parse_hms(std::string_view text) {
    unsigned h = 0;
    unsigned m = 0;
    unsigned s = 0;
    if (std::sscanf(std::string{text}.c_str(), "%u:%u:%u", &h, &m, &s) != 3 || h > 23 || m > 59 ||
        s > 59) {
        return std::nullopt;
    }
    return ((h * 3600ULL) + (m * 60ULL) + s) * 1'000'000'000ULL;
}

std::string format_time(std::uint64_t ns) {
    const std::uint64_t s = ns / 1'000'000'000ULL;
    return std::format("{:02}:{:02}:{:02}.{:09}", s / 3600, (s / 60) % 60, s % 60,
                       ns % 1'000'000'000ULL);
}

std::string format_price(std::uint32_t price) {
    return std::format("{}.{:04}", price / kPrice4Scale, price % kPrice4Scale);
}

std::optional<Options> parse_options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto next = [&]() -> std::optional<std::string_view> {
            return i + 1 < argc ? std::optional<std::string_view>{argv[++i]} : std::nullopt;
        };
        if (arg == "--mode") {
            const auto v = next();
            if (!v || (*v != "parse" && *v != "book")) {
                return std::nullopt;
            }
            o.book = *v == "book";
        } else if (arg == "--index") {
            const auto v = next();
            if (!v || (*v != "paged" && *v != "paged12" && *v != "identity" && *v != "mix")) {
                return std::nullopt;
            }
            o.index = std::string{*v};
        } else if (arg == "--max-orders") {
            const auto v = next();
            if (!v) {
                return std::nullopt;
            }
            o.max_orders = static_cast<std::uint32_t>(std::stoul(std::string{*v}));
        } else if (arg == "--pipeline") {
            const auto v = next();
            int producer = -1;
            int consumer = -1;
            if (!v || std::sscanf(std::string{*v}.c_str(), "%d,%d", &producer, &consumer) != 2) {
                return std::nullopt;
            }
            o.pipeline = std::pair{producer, consumer};
        } else if (arg == "--cpu") {
            const auto v = next();
            if (!v) {
                return std::nullopt;
            }
            o.cpu = std::stoi(std::string{*v});
        } else if (arg == "--latency") {
            o.latency = true;
        } else if (arg == "--audit") {
            o.audit = true;
        } else if (arg == "--symbols") {
            const auto v = next();
            if (!v) {
                return std::nullopt;
            }
            std::stringstream list{std::string{*v}};
            for (std::string s; std::getline(list, s, ',');) {
                o.symbols.push_back(s);
            }
        } else if (arg == "--at") {
            const auto v = next();
            const auto t = v ? parse_hms(*v) : std::nullopt;
            if (!t) {
                return std::nullopt;
            }
            o.checkpoints.push_back(*t);
        } else if (!arg.starts_with("--") && o.file.empty()) {
            o.file = arg;
        } else {
            return std::nullopt;
        }
    }
    std::ranges::sort(o.checkpoints);
    if (o.file.empty()) {
        return std::nullopt;
    }
    return o;
}

/// Log-free latency histogram in timer ticks with 1-tick resolution up to
/// kBuckets ticks; larger samples are counted in an overflow bucket (max kept).
class TickHistogram {
public:
    void add(std::uint64_t ticks) noexcept {
        if (ticks < kBuckets) {
            ++counts_[ticks];
        } else {
            ++overflow_;
        }
        max_ = std::max(max_, ticks);
        ++total_;
    }
    [[nodiscard]] double percentile_ns(double p, double ns_per_tick) const noexcept {
        const auto target = static_cast<std::uint64_t>(p * static_cast<double>(total_ - 1));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += counts_[i];
            if (seen > target) {
                return static_cast<double>(i) * ns_per_tick;
            }
        }
        return static_cast<double>(max_) * ns_per_tick;  // inside overflow
    }
    [[nodiscard]] double max_ns(double ns_per_tick) const noexcept {
        return static_cast<double>(max_) * ns_per_tick;
    }
    [[nodiscard]] std::uint64_t overflow() const noexcept { return overflow_; }

private:
    static constexpr std::size_t kBuckets = 1U << 20;
    std::vector<std::uint64_t> counts_ = std::vector<std::uint64_t>(kBuckets);
    std::uint64_t overflow_ = 0;
    std::uint64_t max_ = 0;
    std::uint64_t total_ = 0;
};

template <typename Book>
void print_symbols(const Book& book, const Options& options, std::string_view label) {
    for (const std::string& symbol : options.symbols) {
        const auto locate = book.find_locate(symbol);
        if (!locate) {
            out("  [{}] {:<6} not in stock directory\n", label, symbol);
            continue;
        }
        const auto bid = book.best_bid(*locate);
        const auto ask = book.best_ask(*locate);
        out("  [{}] {:<6} bid {} x {:<7} ask {} x {:<7}\n", label, symbol,
            bid ? format_price(bid->price) : std::string{"-"}, bid ? bid->shares : 0,
            ask ? format_price(ask->price) : std::string{"-"}, ask ? ask->shares : 0);
    }
}

/// Compact book operation passed from the decode thread to the book thread
/// (32 bytes: two per x86 cache line).
struct BookOp {
    std::uint64_t reference;
    std::uint64_t aux;  ///< New reference ('U') or 8-byte stock symbol ('R')
    std::uint32_t shares;
    std::uint32_t price;
    std::uint16_t locate;
    char type;  ///< ITCH type; '\0' = end of stream
    char side;
    std::array<char, 4> unused;
};
static_assert(sizeof(BookOp) == 32);

/// Pipelined replay: a producer thread frames and decodes the file and
/// forwards book-affecting messages as BookOps through an SpscQueue; the
/// consumer (calling) thread owns the book and applies them.
template <typename Book>
int run_pipelined(const Options& options, std::span<const std::byte> data) {
    constexpr std::size_t kQueueCapacity = 1U << 16;
    using Queue = SpscQueue<BookOp, kQueueCapacity>;
    auto queue = std::make_unique<Queue>();
    auto book = std::make_unique<Book>(OrderBookConfig{.max_orders = options.max_orders});
    const auto [producer_cpu, consumer_cpu] = *options.pipeline;

    std::uint64_t produced = 0;
    std::uint64_t messages = 0;
    std::uint64_t full_spins = 0;
    std::atomic<bool> go{false};
    std::thread producer([&] {
        pin_current_thread(producer_cpu);
        set_current_thread_name("itch-decode");
        while (!go.load(std::memory_order_acquire)) {
            cpu_relax();
        }
        const auto push = [&](const BookOp& op) {
            while (!queue->try_push(op)) {
                ++full_spins;
                cpu_relax();
            }
            ++produced;
        };
        auto handler = [&](const auto& m) {
            using M = std::decay_t<decltype(m)>;
            BookOp op{};
            op.locate = m.header.stock_locate;
            op.type = m.header.type;
            if constexpr (std::is_same_v<M, AddOrder>) {
                op.reference = m.order_reference_number;
                op.side = m.side;
                op.shares = m.shares;
                op.price = m.price;
            } else if constexpr (std::is_same_v<M, OrderExecuted>) {
                op.reference = m.order_reference_number;
                op.shares = m.executed_shares;
            } else if constexpr (std::is_same_v<M, OrderExecutedWithPrice>) {
                op.reference = m.order_reference_number;
                op.shares = m.executed_shares;
            } else if constexpr (std::is_same_v<M, OrderCancel>) {
                op.reference = m.order_reference_number;
                op.shares = m.cancelled_shares;
            } else if constexpr (std::is_same_v<M, OrderDelete>) {
                op.reference = m.order_reference_number;
            } else if constexpr (std::is_same_v<M, OrderReplace>) {
                op.reference = m.original_order_reference_number;
                op.aux = m.new_order_reference_number;
                op.shares = m.shares;
                op.price = m.price;
            } else if constexpr (std::is_same_v<M, StockDirectory>) {
                std::memcpy(&op.aux, m.stock.data(), 8);
            } else {
                return;  // not book-affecting
            }
            push(op);
        };
        BinaryFileReader reader{data};
        std::span<const std::byte> payload;
        while (reader.next(payload) == FrameStatus::Message) {
            ++messages;
            decode(payload, handler);
        }
        push(BookOp{});  // end of stream
    });

    pin_current_thread(consumer_cpu);
    const Header no_header{};
    std::array<BookOp, 64> batch{};
    std::uint64_t consumed = 0;
    bool done = false;
    const auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    while (!done) {
        const std::size_t n = queue->pop_batch(batch);
        if (n == 0) {
            cpu_relax();
            continue;
        }
        for (std::size_t i = 0; i < n && !done; ++i) {
            const BookOp& op = batch[i];
            Header h = no_header;
            h.type = op.type;
            h.stock_locate = op.locate;
            switch (op.type) {
                case 'A':
                case 'F':
                    (*book)(AddOrder{.header = h,
                                     .order_reference_number = op.reference,
                                     .side = op.side,
                                     .shares = op.shares,
                                     .stock = {},
                                     .price = op.price,
                                     .attribution = {}});
                    break;
                case 'E':
                case 'C':
                    (*book)(OrderExecuted{.header = h,
                                          .order_reference_number = op.reference,
                                          .executed_shares = op.shares,
                                          .match_number = 0});
                    break;
                case 'X':
                    (*book)(OrderCancel{.header = h,
                                        .order_reference_number = op.reference,
                                        .cancelled_shares = op.shares});
                    break;
                case 'D':
                    (*book)(OrderDelete{.header = h, .order_reference_number = op.reference});
                    break;
                case 'U':
                    (*book)(OrderReplace{.header = h,
                                         .original_order_reference_number = op.reference,
                                         .new_order_reference_number = op.aux,
                                         .shares = op.shares,
                                         .price = op.price});
                    break;
                case 'R': {
                    StockDirectory r{};
                    r.header = h;
                    std::memcpy(r.stock.data(), &op.aux, 8);
                    (*book)(r);
                    break;
                }
                default:
                    done = true;  // end of stream
                    break;
            }
            ++consumed;
        }
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    producer.join();
    const OrderBookStats& s = book->stats();
    out("pipelined replay: decode on cpu {}, book on cpu {}: {:.3f} s, {:.1f} M msg/s, "
        "{:.1f} ns/msg avg | {} book ops forwarded, producer waited on full queue {} times\n",
        producer_cpu, consumer_cpu, seconds, static_cast<double>(messages) / seconds / 1e6,
        seconds * 1e9 / static_cast<double>(messages), produced - 1, full_spins);
    out("book: peak orders={} | end: live orders={} crossed stocks={} | violations={}\n",
        s.peak_orders, book->live_orders(), book->crossed_stocks(), s.violations());
    print_symbols(*book, options, "end");
    return s.violations() == 0 && consumed == produced ? 0 : 1;
}

template <typename Book>
int run(const Options& options, std::span<const std::byte> data) {
    if (options.pipeline) {
        return run_pipelined<Book>(options, data);
    }
    if (options.cpu >= 0 && !pin_current_thread(options.cpu)) {
        out("warning: could not pin to cpu {}\n", options.cpu);
    }
    std::unique_ptr<Book> book;
    if (options.book) {
        const auto t0 = std::chrono::steady_clock::now();
        book = std::make_unique<Book>(OrderBookConfig{.max_orders = options.max_orders});
        out("book: capacity {} orders, allocated in {:.2f} s\n", options.max_orders,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }

    std::array<std::uint64_t, 256> type_counts{};
    std::uint64_t messages = 0;
    std::uint64_t bad_length = 0;
    std::uint64_t unknown = 0;
    std::uint64_t checksum = 0;    // keeps parse-only decoding from being optimized away
    bool end_of_messages = false;  // System Event 'C' (spec 1.1): last message of the day
    std::uint64_t first_ts = 0;
    std::uint64_t last_ts = 0;
    std::size_t next_checkpoint = 0;
    std::optional<TickHistogram> histogram;
    if (options.latency) {
        histogram.emplace();
    }

    auto handler = [&](const auto& message) {
        if constexpr (std::is_same_v<std::decay_t<decltype(message)>, SystemEvent>) {
            end_of_messages = end_of_messages || message.event_code == 'C';
        }
        if constexpr (requires { message.header; }) {
            last_ts = message.header.timestamp;
            checksum += message.header.timestamp ^ message.header.stock_locate;
            if (book) {
                (*book)(message);
            }
        }
    };

    BinaryFileReader reader{data};
    std::span<const std::byte> payload;
    FrameStatus status = FrameStatus::Message;
    const auto wall_start = std::chrono::steady_clock::now();
    while ((status = reader.next(payload)) == FrameStatus::Message) {
        ++messages;
        ++type_counts[static_cast<unsigned char>(payload[0])];
        std::uint64_t start = 0;
        if (histogram) {
            start = bench::timer_start();
        }
        const DecodeStatus decoded = decode(payload, handler);
        if (histogram) {
            histogram->add(bench::timer_stop() - start);
        }
        if (decoded == DecodeStatus::BadLength) {
            ++bad_length;
        } else if (decoded == DecodeStatus::UnknownType) {
            ++unknown;
        }
        if (messages == 1) {
            first_ts = last_ts;
        }
        if (book && next_checkpoint < options.checkpoints.size() &&
            last_ts >= options.checkpoints[next_checkpoint]) {
            const std::string label = format_time(options.checkpoints[next_checkpoint]);
            out("  [{}] live orders {}, levels {}, crossed stocks {}\n", label, book->live_orders(),
                book->live_levels(), book->crossed_stocks());
            print_symbols(*book, options, label);
            ++next_checkpoint;
        }
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - wall_start).count();

    // BinaryFILE says a file without the zero-length marker may be incomplete;
    // ITCH itself marks the end of the day with System Event 'C'. Nasdaq's
    // sample files end with 'C' but without the marker, so both are reported
    // and 'C' (with no truncated frame) is treated as complete.
    out("file: {} bytes, {} messages, framing: {}, End of Messages ('C'): {}\n", data.size(),
        messages,
        status == FrameStatus::EndOfSession ? "end-of-session marker"
        : status == FrameStatus::EndOfData  ? "no end-of-session marker"
                                            : "TRUNCATED frame",
        end_of_messages ? "seen" : "MISSING");
    out("feed time: {} .. {}\n", format_time(first_ts), format_time(last_ts));
    out("decode: {} bad length, {} unknown type (checksum {:x})\n", bad_length, unknown, checksum);
    out("replay ({}{}): {:.3f} s, {:.1f} M msg/s, {:.0f} MB/s, {:.1f} ns/msg avg\n",
        options.book ? "decode + book" : "decode only",
        options.latency ? ", with per-message timing" : "", seconds,
        static_cast<double>(messages) / seconds / 1e6,
        static_cast<double>(data.size()) / seconds / 1e6,
        seconds * 1e9 / static_cast<double>(messages));

    out("message types:");
    int column = 0;
    for (std::size_t t = 0; t < type_counts.size(); ++t) {
        if (type_counts[t] != 0) {
            out("{}{}={}", column++ % 6 == 0 ? "\n  " : "  ", static_cast<char>(t), type_counts[t]);
        }
    }
    out("\n");

    if (histogram) {
        const double scale = bench::ns_per_tick();
        out("latency per message ({}; timer overhead ~{:.1f} ns included):\n", bench::kTimerName,
            bench::timer_overhead_ns());
        out("  p50 {:.1f}  p90 {:.1f}  p99 {:.1f}  p99.9 {:.1f}  p99.99 {:.1f}  max {:.1f} ns\n",
            histogram->percentile_ns(0.50, scale), histogram->percentile_ns(0.90, scale),
            histogram->percentile_ns(0.99, scale), histogram->percentile_ns(0.999, scale),
            histogram->percentile_ns(0.9999, scale), histogram->max_ns(scale));
    }

    const bool complete = status != FrameStatus::Truncated &&
                          (status == FrameStatus::EndOfSession || end_of_messages);
    int exit_code = (complete && bad_length == 0) ? 0 : 1;
    if (book) {
        const OrderBookStats& s = book->stats();
        out("book: adds={} executions={} cancels={} deletes={} replaces={}\n", s.adds, s.executions,
            s.cancels, s.deletes, s.replaces);
        out("book: peak orders={} peak levels={} max reference={} | end: live orders={} levels={} "
            "crossed stocks={}\n",
            s.peak_orders, s.peak_levels, s.max_reference, book->live_orders(), book->live_levels(),
            book->crossed_stocks());
        out("book: violations={} (unknown_order={} overfill={} duplicate={} invalid_side={} "
            "capacity={})\n",
            s.violations(), s.unknown_order, s.overfill, s.duplicate_order, s.invalid_side,
            s.capacity_exceeded);
        if constexpr (requires { book->index().memory_bytes(); }) {
            out("index: paged, {} slots/page, peak memory {:.1f} MiB\n",
                1U << std::remove_cvref_t<decltype(book->index())>::kPageBits,
                static_cast<double>(book->index().memory_bytes()) / (1 << 20));
        }
        if (s.violations() != 0) {
            exit_code = 1;
        }
        print_symbols(*book, options, "end");
        if (options.audit) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto violation = book->find_invariant_violation();
            out("audit: {} ({:.1f} s)\n",
                violation ? *violation : std::string{"all invariants hold"},
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            if (violation) {
                exit_code = 1;
            }
        }
    }
    return exit_code;
}

}  // namespace

int main(int argc, char** argv) {
    const auto options = parse_options(argc, argv);
    if (!options) {
        std::fputs(
            "usage: hte_itch_replay FILE [--mode parse|book] [--index paged|paged12|identity|mix]\n"
            "                       [--max-orders N] [--latency] [--audit] [--cpu N]\n"
            "                       [--pipeline PRODUCER_CPU,CONSUMER_CPU]\n"
            "                       [--symbols AAPL,MSFT] [--at HH:MM:SS]...\n",
            stderr);
        return 64;
    }
    auto file = MappedFile::open(options->file);
    if (!file) {
        std::fprintf(stderr, "%s\n", file.error().c_str());
        return 1;
    }
    if (options->index == "identity") {
        return run<BasicOrderBook<BasicOrderIndex<IdentityHash>>>(*options, file->bytes());
    }
    if (options->index == "mix") {
        return run<BasicOrderBook<BasicOrderIndex<MixHash>>>(*options, file->bytes());
    }
    if (options->index == "paged12") {
        return run<BasicOrderBook<BasicPagedOrderIndex<12>>>(*options, file->bytes());
    }
    return run<BasicOrderBook<PagedOrderIndex>>(*options, file->bytes());
}
