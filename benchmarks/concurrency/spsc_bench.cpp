// hte_spsc_bench: inter-thread SpscQueue throughput and round-trip latency
// between two pinned threads.
//
//   hte_spsc_bench --cpus P,C [--items N] [--mode throughput|pingpong] [--payload 8|64]
//
// throughput: P pushes N items, C pops them (single pops, or pop_batch with
//   --batch); reports items/s and ns/item.
// pingpong: P sends a sequence number to C through one queue, C echoes it
//   back through another; the round-trip time of each exchange is measured
//   with the cycle timer. One-way latency ~ RTT / 2.
// Pinning requires Linux; elsewhere the threads run unpinned (reported).

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "hte/core/spsc_queue.hpp"
#include "hte/core/thread.hpp"

#include "common/cycle_timer.hpp"

namespace {

using namespace hte;

template <typename... Args>
void out(std::format_string<Args...> format, Args&&... args) {
    std::fputs(std::format(format, std::forward<Args>(args)...).c_str(), stdout);
}

struct Options {
    int producer_cpu = -1;
    int consumer_cpu = -1;
    std::uint64_t items = 100'000'000;
    bool pingpong = false;
    bool batch = false;
    int payload = 8;
};

template <std::size_t Bytes>
struct Payload {
    std::uint64_t sequence;
    std::array<std::byte, Bytes - sizeof(std::uint64_t)> padding;
};
template <>
struct Payload<8> {  // std::array<T, 0> still occupies a byte
    std::uint64_t sequence;
};
static_assert(sizeof(Payload<8>) == 8 && sizeof(Payload<64>) == 64);

template <typename Item>
void throughput(const Options& o) {
    constexpr std::size_t kCapacity = 1U << 16;
    auto queue = std::make_unique<SpscQueue<Item, kCapacity>>();
    std::atomic<bool> ready{false};
    bool pinned_producer = false;

    std::thread producer([&] {
        pinned_producer = pin_current_thread(o.producer_cpu);
        while (!ready.load(std::memory_order_acquire)) {
            cpu_relax();
        }
        Item item{};
        for (std::uint64_t i = 0; i < o.items; ++i) {
            item.sequence = i;
            while (!queue->try_push(item)) {
                cpu_relax();
            }
        }
    });
    const bool pinned_consumer = pin_current_thread(o.consumer_cpu);
    std::uint64_t received = 0;
    std::uint64_t errors = 0;
    std::array<Item, 256> batch{};
    const auto start = std::chrono::steady_clock::now();
    ready.store(true, std::memory_order_release);
    if (o.batch) {
        while (received < o.items) {
            const std::size_t n = queue->pop_batch(batch);
            for (std::size_t i = 0; i < n; ++i) {
                errors += batch[i].sequence != received++;
            }
            if (n == 0) {
                cpu_relax();
            }
        }
    } else {
        Item item{};
        while (received < o.items) {
            if (queue->try_pop(item)) {
                errors += item.sequence != received++;
            } else {
                cpu_relax();
            }
        }
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    producer.join();
    out("throughput: cpus {},{} (pinned {}/{}), payload {} B, {}: {:.1f} M items/s, "
        "{:.2f} ns/item, {:.2f} GB/s, errors {}\n",
        o.producer_cpu, o.consumer_cpu, pinned_producer ? "yes" : "no",
        pinned_consumer ? "yes" : "no", sizeof(Item), o.batch ? "pop_batch" : "try_pop",
        static_cast<double>(o.items) / seconds / 1e6, seconds * 1e9 / static_cast<double>(o.items),
        static_cast<double>(o.items * sizeof(Item)) / seconds / 1e9, errors);
}

void pingpong(const Options& o) {
    auto request = std::make_unique<SpscQueue<std::uint64_t, 64>>();
    auto response = std::make_unique<SpscQueue<std::uint64_t, 64>>();
    const std::uint64_t rounds = std::min<std::uint64_t>(o.items, 10'000'000);
    std::atomic<bool> stop{false};

    std::thread echo([&] {
        pin_current_thread(o.consumer_cpu);
        std::uint64_t value = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            if (request->try_pop(value)) {
                while (!response->try_push(value)) {
                    cpu_relax();
                }
            }
        }
    });
    pin_current_thread(o.producer_cpu);
    std::vector<std::uint64_t> samples(rounds);
    std::uint64_t value = 0;
    // Warm-up.
    for (std::uint64_t i = 0; i < 100'000; ++i) {
        while (!request->try_push(i)) {
        }
        while (!response->try_pop(value)) {
        }
    }
    for (std::uint64_t i = 0; i < rounds; ++i) {
        const std::uint64_t start = bench::timer_start();
        while (!request->try_push(i)) {
        }
        while (!response->try_pop(value)) {
        }
        samples[i] = bench::timer_stop() - start;
    }
    stop.store(true);
    echo.join();
    std::ranges::sort(samples);
    const double scale = bench::ns_per_tick();
    const auto pct = [&](double p) {
        return static_cast<double>(
                   samples[static_cast<std::size_t>(p * static_cast<double>(rounds - 1))]) *
               scale;
    };
    out("pingpong: cpus {},{}, {} round trips ({}): RTT p50 {:.1f}  p90 {:.1f}  p99 {:.1f}  "
        "p99.9 {:.1f}  max {:.1f} ns (timer overhead ~{:.1f} ns included)\n",
        o.producer_cpu, o.consumer_cpu, rounds, bench::kTimerName, pct(0.5), pct(0.9), pct(0.99),
        pct(0.999), static_cast<double>(samples.back()) * scale, bench::timer_overhead_ns());
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--cpus" && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%d,%d", &o.producer_cpu, &o.consumer_cpu) != 2) {
                return 64;
            }
        } else if (arg == "--items" && i + 1 < argc) {
            o.items = std::stoull(argv[++i]);
        } else if (arg == "--mode" && i + 1 < argc) {
            o.pingpong = std::string_view{argv[++i]} == "pingpong";
        } else if (arg == "--batch") {
            o.batch = true;
        } else if (arg == "--payload" && i + 1 < argc) {
            o.payload = std::stoi(argv[++i]);
        } else {
            std::fputs(
                "usage: hte_spsc_bench --cpus P,C [--items N] [--mode throughput|pingpong] "
                "[--batch] [--payload 8|64]\n",
                stderr);
            return 64;
        }
    }
    if (o.pingpong) {
        pingpong(o);
    } else if (o.payload == 64) {
        throughput<Payload<64>>(o);
    } else {
        throughput<Payload<8>>(o);
    }
    return 0;
}
