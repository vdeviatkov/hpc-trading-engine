#pragma once

// Minimal hardware performance counters around a code region (Linux only).
//
// Uses perf_event_open for user-space-only counting of cycles, instructions,
// branch misses and L1D read misses, opened as one group so the values are
// read atomically. On other platforms, or if the kernel refuses access
// (kernel.perf_event_paranoid too high), available() is false and the
// benchmark simply omits the counters.

#include <array>
#include <cstdint>
#include <utility>

#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace hte::bench {

struct CounterValues {
    std::uint64_t cycles = 0;
    std::uint64_t instructions = 0;
    std::uint64_t branch_misses = 0;
    std::uint64_t l1d_misses = 0;
};

#if defined(__linux__)
class PerfCounters {
public:
    PerfCounters() {
        constexpr std::uint64_t kL1dReadMiss = PERF_COUNT_HW_CACHE_L1D |
                                               (PERF_COUNT_HW_CACHE_OP_READ << 8) |
                                               (PERF_COUNT_HW_CACHE_RESULT_MISS << 16);
        const std::array<std::pair<std::uint32_t, std::uint64_t>, 4> events{{
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES},
            {PERF_TYPE_HW_CACHE, kL1dReadMiss},
        }};
        for (std::size_t i = 0; i < events.size(); ++i) {
            perf_event_attr attr{};
            attr.size = sizeof(attr);
            attr.type = events[i].first;
            attr.config = events[i].second;
            attr.disabled = i == 0 ? 1 : 0;
            attr.exclude_kernel = 1;
            attr.exclude_hv = 1;
            attr.read_format = PERF_FORMAT_GROUP;
            fds_[i] = static_cast<int>(
                syscall(SYS_perf_event_open, &attr, 0, -1, i == 0 ? -1 : fds_[0], 0));
            if (fds_[i] < 0) {
                close_all();
                return;
            }
        }
    }
    PerfCounters(const PerfCounters&) = delete;
    PerfCounters& operator=(const PerfCounters&) = delete;
    ~PerfCounters() { close_all(); }

    [[nodiscard]] bool available() const noexcept { return fds_[0] >= 0; }

    void start() noexcept {
        if (available()) {
            ioctl(fds_[0], PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
            ioctl(fds_[0], PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
        }
    }

    CounterValues stop() noexcept {
        CounterValues values;
        if (!available()) {
            return values;
        }
        ioctl(fds_[0], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
        struct {
            std::uint64_t count;
            std::uint64_t values[4];
        } data{};
        if (read(fds_[0], &data, sizeof(data)) == static_cast<ssize_t>(sizeof(data))) {
            values = {data.values[0], data.values[1], data.values[2], data.values[3]};
        }
        return values;
    }

private:
    void close_all() noexcept {
        for (int& fd : fds_) {
            if (fd >= 0) {
                ::close(fd);
            }
            fd = -1;
        }
    }

    std::array<int, 4> fds_{-1, -1, -1, -1};
};
#else
class PerfCounters {
public:
    [[nodiscard]] bool available() const noexcept { return false; }
    void start() noexcept {}
    CounterValues stop() noexcept { return {}; }
};
#endif

}  // namespace hte::bench
