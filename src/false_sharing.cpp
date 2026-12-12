// False-sharing microbenchmark: each thread increments ITS OWN counter. Only the memory layout changes.
//   packed : counters are adjacent 8-byte slots -> all share one 64-byte cache line (false sharing)
//   padded : each counter on its own 64-byte line (no sharing)
//   shared : all threads increment ONE counter (true sharing; the worst case, for reference)
// mode atomic: std::atomic fetch_add (lock-prefixed RMW). mode plain: ordinary load+add+store through volatile
// (no atomic instruction, so any slowdown is purely the cache line bouncing between cores).
// Usage: false_sharing.exe --layout packed --mode atomic --threads 4 --iters 20000000 --rep 1 [--pin spread]
//        false_sharing.exe --header
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "platform.hpp"

using namespace a4;

struct alignas(64) PaddedCounter {
    std::atomic<uint64_t> v{0};
    char pad[64 - sizeof(std::atomic<uint64_t>)];
};

int main(int argc, char** argv) {
    std::string layout = "packed", mode = "atomic", pin = "spread";
    int threads = 2, rep = 1;
    uint64_t iters = 20000000;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--header") {
            std::puts("layout,mode,threads,pin,rep,iters_per_thread,elapsed_s,total_mops,ns_per_inc,counter_stride_bytes,check,platform");
            return 0;
        }
        if (i + 1 >= argc) return 2;
        std::string v = argv[++i];
        if (a == "--layout") layout = v;
        else if (a == "--mode") mode = v;
        else if (a == "--threads") threads = std::atoi(v.c_str());
        else if (a == "--iters") iters = std::strtoull(v.c_str(), nullptr, 10);
        else if (a == "--rep") rep = std::atoi(v.c_str());
        else if (a == "--pin") pin = v;
        else return 2;
    }
    alignas(64) static std::atomic<uint64_t> packed[64];
    static PaddedCounter padded[64];
    alignas(64) static std::atomic<uint64_t> shared{0};
    for (auto& c : packed) c.store(0);
    for (auto& c : padded) c.v.store(0);
    shared.store(0);

    auto slot = [&](int t) -> std::atomic<uint64_t>& {
        if (layout == "packed") return packed[t];
        if (layout == "padded") return padded[t].v;
        return shared;
    };
    std::size_t stride = layout == "packed" ? sizeof(packed[0]) : layout == "padded" ? sizeof(PaddedCounter) : 0;

    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> th;
    for (int t = 0; t < threads; ++t) {
        th.emplace_back([&, t] {
            pin_current_thread(cpu_for(t, pin));
            std::atomic<uint64_t>& c = slot(t);
            ready.fetch_add(1);
            while (!go.load(std::memory_order_acquire)) {
            }
            if (mode == "atomic") {
                for (uint64_t i = 0; i < iters; ++i) c.fetch_add(1, std::memory_order_relaxed);
            } else {  // plain: not atomic; only valid for packed/padded (own counter). For shared it loses updates.
                volatile uint64_t* p = reinterpret_cast<volatile uint64_t*>(&c);
                for (uint64_t i = 0; i < iters; ++i) *p = *p + 1;
            }
        });
    }
    while (ready.load() < threads) std::this_thread::yield();
    auto t0 = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (auto& x : th) x.join();
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    // check: every own counter must equal iters (shared+atomic must equal threads*iters)
    const char* check = "ok";
    if (layout == "shared") {
        if (mode == "atomic" && shared.load() != iters * threads) check = "BAD";
        if (mode == "plain" && shared.load() != iters * threads) check = "lost_updates_expected";
    } else {
        for (int t = 0; t < threads; ++t)
            if (slot(t).load() != iters) check = "BAD";
    }
    double total = double(iters) * threads;
    std::printf("%s,%s,%d,%s,%d,%llu,%.6f,%.3f,%.3f,%zu,%s,%s\n", layout.c_str(), mode.c_str(), threads, pin.c_str(), rep,
                (unsigned long long)iters, el, total / el / 1e6, el * 1e9 * threads / total, stride, check,
                platform_name().c_str());
    return 0;
}
