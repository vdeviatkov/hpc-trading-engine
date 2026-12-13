#pragma once

#include <string_view>

namespace hte {

/// Pins the calling thread to one CPU. Returns false if the platform does
/// not support it (macOS has no affinity API on Apple Silicon) or the call
/// failed (e.g. the CPU does not exist or is excluded by cgroups).
bool pin_current_thread(int cpu) noexcept;

/// True if pin_current_thread() can work on this platform.
[[nodiscard]] bool thread_pinning_supported() noexcept;

/// Names the calling thread for debuggers and profilers (truncated to the
/// platform limit, 15 characters on Linux). Best effort.
void set_current_thread_name(std::string_view name) noexcept;

/// CPU-friendly spin-wait hint (x86 PAUSE / ARM YIELD).
inline void cpu_relax() noexcept {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#endif
}

}  // namespace hte
