#pragma once
// Small platform helpers for spinning threads.

namespace tickforge {

// Hint to the CPU that we are in a spin-wait loop. On x86 PAUSE stops the core from
// speculatively issuing many loads of the same line (which causes a memory-order
// machine clear when the line finally changes) and gives the sibling hyperthread
// more resources. It does not yield to the OS scheduler.
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#endif
}

// Pins the calling thread to one logical CPU. Returns false if unsupported or refused.
// Pinning keeps a thread's caches warm and stops the scheduler from moving it mid-run,
// which removes one big source of latency noise (milestone 5 measures this).
bool pin_current_thread(int cpu) noexcept;

}  // namespace tickforge
