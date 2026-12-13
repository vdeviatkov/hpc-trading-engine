#include "hte/core/thread.hpp"

#include <algorithm>
#include <array>

#include <pthread.h>

#if defined(__linux__)
#include <sched.h>
#endif

namespace hte {

bool thread_pinning_supported() noexcept {
#if defined(__linux__)
    return true;
#else
    return false;
#endif
}

bool pin_current_thread(int cpu) noexcept {
#if defined(__linux__)
    if (cpu < 0 || cpu >= CPU_SETSIZE) {
        return false;
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<std::size_t>(cpu), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
    (void)cpu;
    return false;
#endif
}

void set_current_thread_name(std::string_view name) noexcept {
    std::array<char, 16> buffer{};
    const std::size_t length = std::min(name.size(), buffer.size() - 1);
    std::copy_n(name.data(), length, buffer.data());
#if defined(__linux__)
    pthread_setname_np(pthread_self(), buffer.data());
#elif defined(__APPLE__)
    pthread_setname_np(buffer.data());
#endif
}

}  // namespace hte
