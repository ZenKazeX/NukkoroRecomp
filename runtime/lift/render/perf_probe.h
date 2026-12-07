#pragma once

// The performance HUD's one probe on the game thread (src/gekko/perf_stats.h). While the HUD shows engine figures the
// game thread stamps each frame packet with its own CPU cycle count (FramePacket::game_cpu_cycles), read once per
// game frame where the packet is handed over. Off - the default, and whenever the HUD is off - the hand-over makes
// one relaxed atomic load and nothing else, so gates and benchmarks run the code they always ran. The stamp is
// host-only: the game never reads it.

#include <atomic>
#include <cstdint>

#if defined(_WIN32)
extern "C" {
__declspec(dllimport) void* __stdcall GetCurrentThread(void);
__declspec(dllimport) int __stdcall QueryThreadCycleTime(void* thread, unsigned long long* cycles);
}
#endif

namespace shadow::render {

inline std::atomic<bool>& game_thread_probe() {
    static std::atomic<bool> on{false};
    return on;
}

// The calling thread's CPU cycles so far (cycles it actually ran: sleeping and waiting add none); 0 when not asked
// for or not available.
inline std::uint64_t thread_cycles_if_probed() noexcept {
#if defined(_WIN32)
    if (game_thread_probe().load(std::memory_order_relaxed)) {
        unsigned long long cycles = 0;
        if (QueryThreadCycleTime(GetCurrentThread(), &cycles))
            return cycles;
    }
#endif
    return 0;
}

inline std::uint64_t thread_cycles_now() noexcept {
#if defined(_WIN32)
    unsigned long long cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles))
        return cycles;
#endif
    return 0;
}

}  // namespace shadow::render
