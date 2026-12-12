// Small platform layer: thread pinning, cycle counter, CPU count. Windows (MinGW) and Linux.
#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif
#include <x86intrin.h>

namespace a4 {

inline unsigned logical_cpus() {
    unsigned n = std::thread::hardware_concurrency();
    return n ? n : 1;
}

inline uint64_t cycles() { return __rdtsc(); }

// TSC ticks per nanosecond, measured against steady_clock over ~200 ms.
inline double tsc_per_ns() {
    using clk = std::chrono::steady_clock;
    auto t0 = clk::now();
    uint64_t c0 = cycles();
    while (clk::now() - t0 < std::chrono::milliseconds(200)) {
    }
    auto t1 = clk::now();
    uint64_t c1 = cycles();
    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return double(c1 - c0) / ns;
}

// Logical CPU for thread `tid` under a pinning policy.
//  "spread":  one thread per physical core first, then the SMT siblings. Assumes the OS numbers SMT siblings
//             adjacently (CPU 0,1 = core 0; 2,3 = core 1 ...), which is what Windows and Linux do on AMD/Intel
//             laptops. Check data/env/environment.txt ("Logical processor -> core").
//  "compact": fill both SMT threads of a core before moving on (0,1,2,3...).
//  "none":    no pinning (the OS scheduler decides).
inline int cpu_for(int tid, const std::string& policy) {
    int n = (int)logical_cpus();
    if (policy == "compact") return tid % n;
    if (policy == "spread") {
        int half = n / 2;
        int k = tid % n;
        if (half == 0) return 0;
        return k < half ? 2 * k : 2 * (k - half) + 1;
    }
    return -1;
}

inline bool pin_current_thread(int cpu) {
    if (cpu < 0) return true;
#ifdef _WIN32
    DWORD_PTR mask = (DWORD_PTR)1 << cpu;
    return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
#else
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#endif
}

inline std::string platform_name() {
#ifdef _WIN32
    return "windows";
#else
    return "linux";
#endif
}

}  // namespace a4
