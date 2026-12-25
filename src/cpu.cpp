#include "tickforge/cpu.hpp"

#include <cstddef>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace tickforge {

bool pin_current_thread(int cpu) noexcept {
    if (cpu < 0) return false;
#if defined(_WIN32)
    if (cpu >= 64) return false;
    const DWORD_PTR mask = DWORD_PTR{1} << static_cast<unsigned>(cpu);
    return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<std::size_t>(cpu), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#else
    return false;  // macOS has no hard affinity API
#endif
}

}  // namespace tickforge
