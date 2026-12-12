// Correctness and stress tests for every hash table variant.
//   T1 sequential reference: random ops on one thread, every return value compared with std::unordered_map.
//   T2 concurrent, disjoint keys: each thread owns keys with (key % T == tid) and keeps its own
//      std::unordered_map reference; every return value is checked live, and at the end the table must equal
//      the union of the references EXACTLY (keys and values).
//   T3 concurrent, overlapping hot keys (high contention on a few buckets/stripes): values must always match
//      their key (no torn/misplaced values), and the conservation invariant must hold:
//      final size == prefill + sum over threads of (successful inserts - successful erases) == nodes walked.
//   T4 the deliberately broken BuggyCountHT must FAIL T3's invariant (proves the test can catch a race).
// Usage: stress.exe [--threads 4] [--iters 200000] [--seeds 5]      exit code 0 = all passed
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../src/hashtable.hpp"

using namespace a4;

static int g_fail = 0;
#define CHECK(cond, ...)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            std::printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf(__VA_ARGS__);                          \
            std::printf("\n");                                 \
            ++g_fail;                                          \
            return false;                                      \
        }                                                      \
    } while (0)

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(mix64(seed) | 1) {}
    uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
    uint64_t below(uint64_t n) { return next() % n; }
};

template <class HT>
static bool t1_sequential(std::function<std::unique_ptr<HT>()> make, uint64_t seed, int iters) {
    auto ht = make();
    std::unordered_map<uint64_t, Value> ref;
    Rng r(seed);
    for (int i = 0; i < iters; ++i) {
        uint64_t k = r.below(5000);
        int op = (int)r.below(3);
        Value v = make_value(k, i), got{};
        if (op == 0) {
            bool fresh = ht->insert(k, v);
            bool rfresh = ref.find(k) == ref.end();
            ref[k] = v;
            CHECK(fresh == rfresh, "insert(%llu) returned %d, reference %d", (unsigned long long)k, fresh, rfresh);
        } else if (op == 1) {
            bool f = ht->find(k, got);
            auto it = ref.find(k);
            CHECK(f == (it != ref.end()), "find(%llu) presence mismatch", (unsigned long long)k);
            if (f) CHECK(got.a == it->second.a && got.b == it->second.b, "find(%llu) wrong value", (unsigned long long)k);
        } else {
            bool e = ht->erase(k);
            bool re = ref.erase(k) == 1;
            CHECK(e == re, "erase(%llu) returned %d, reference %d", (unsigned long long)k, e, re);
        }
    }
    CHECK(ht->size() == ref.size(), "size %zu vs reference %zu", ht->size(), ref.size());
    std::size_t n = 0;
    bool ok = true;
    ht->for_each([&](uint64_t k, const Value& v, std::size_t b) {
        ++n;
        auto it = ref.find(k);
        if (it == ref.end() || it->second.a != v.a || ht->bucket_of(k) != b) ok = false;
    });
    CHECK(ok && n == ref.size(), "final contents differ from reference");
    return true;
}

template <class HT>
static bool t2_disjoint(std::function<std::unique_ptr<HT>()> make, uint64_t seed, int T, int iters) {
    auto ht = make();
    std::vector<std::unordered_map<uint64_t, Value>> refs(T);
    std::atomic<int> bad{0};
    std::vector<std::thread> th;
    for (int t = 0; t < T; ++t) {
        th.emplace_back([&, t] {
            Rng r(seed * 31 + t);
            auto& ref = refs[t];
            Value got{};
            for (int i = 0; i < iters; ++i) {
                uint64_t k = r.below(20000) * T + t;  // owned by thread t
                int op = (int)r.below(10);
                if (op < 4) {
                    Value v = make_value(k, i);
                    bool fresh = ht->insert(k, v);
                    bool rfresh = ref.find(k) == ref.end();
                    ref[k] = v;
                    if (fresh != rfresh) bad++;
                } else if (op < 7) {
                    bool f = ht->find(k, got);
                    auto it = ref.find(k);
                    if (f != (it != ref.end()) || (f && got.a != it->second.a)) bad++;
                } else {
                    if (ht->erase(k) != (ref.erase(k) == 1)) bad++;
                }
            }
        });
    }
    for (auto& x : th) x.join();
    CHECK(bad.load() == 0, "%d live return-value mismatches", bad.load());
    std::size_t total = 0;
    for (auto& m : refs) total += m.size();
    CHECK(ht->size() == total, "size %zu vs union of references %zu", ht->size(), total);
    std::size_t n = 0;
    bool ok = true;
    ht->for_each([&](uint64_t k, const Value& v, std::size_t) {
        ++n;
        auto& m = refs[k % T];
        auto it = m.find(k);
        if (it == m.end() || it->second.a != v.a || it->second.b != v.b) ok = false;
    });
    CHECK(ok && n == total, "final table differs from the sequential reference (walked %zu, expected %zu)", n, total);
    return true;
}

template <class HT>
static bool t3_hot(std::function<std::unique_ptr<HT>()> make, uint64_t seed, int T, int iters, bool expect_fail) {
    auto ht = make();
    const uint64_t hot = 64;  // few keys -> heavy contention
    for (uint64_t k = 0; k < hot; k += 2) ht->insert(k, make_value(k, 0));
    std::atomic<int64_t> net{(int64_t)hot / 2};
    std::atomic<int> torn{0};
    std::vector<std::thread> th;
    for (int t = 0; t < T; ++t) {
        th.emplace_back([&, t] {
            Rng r(seed * 131 + t);
            int64_t mynet = 0;
            Value got{};
            for (int i = 0; i < iters; ++i) {
                uint64_t k = r.below(hot);
                int op = (int)r.below(3);
                if (op == 0) mynet += ht->insert(k, make_value(k, (uint64_t)t << 32 | i));
                else if (op == 1) mynet -= ht->erase(k);
                else if (ht->find(k, got) && !value_matches(k, got)) torn++;
            }
            net += mynet;
        });
    }
    for (auto& x : th) x.join();
    std::size_t n = 0;
    bool vals = true;
    ht->for_each([&](uint64_t k, const Value& v, std::size_t) {
        ++n;
        if (!value_matches(k, v)) vals = false;
    });
    bool ok = torn.load() == 0 && vals && (int64_t)n == net.load() && ht->size() == n;
    if (expect_fail) {
        CHECK(!ok, "BUGGY variant passed (race not exposed this time; increase --iters)");
        std::printf("  (expected) broken variant caught: size()=%zu, nodes walked=%zu, net=%lld\n", ht->size(), n,
                    (long long)net.load());
        return true;
    }
    CHECK(torn.load() == 0 && vals, "torn/misplaced values: %d", torn.load());
    CHECK((int64_t)n == net.load(), "conservation violated: walked %zu, inserts-erases %lld", n, (long long)net.load());
    CHECK(ht->size() == n, "size() %zu != walked %zu", ht->size(), n);
    return true;
}

template <class HT>
static void suite(const char* name, std::function<std::unique_ptr<HT>()> make, int T, int iters, int seeds) {
    int before = g_fail;
    auto t0 = std::chrono::steady_clock::now();
    std::printf("%-26s ", name);
    for (int s = 1; s <= seeds; ++s) {
        t1_sequential<HT>(make, s, iters / 4);
        t2_disjoint<HT>(make, s, T, iters);
        t3_hot<HT>(make, s, T, iters, false);
        std::printf(".");  // one dot per seed = progress
    }
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf(" %s (%.1f s)\n", g_fail == before ? "PASS" : "FAIL", sec);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // show progress immediately, even when piped (Tee-Object)
    int T = 4, iters = 200000, seeds = 5;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string a = argv[i];
        if (a == "--threads") T = std::atoi(argv[i + 1]);
        else if (a == "--iters") iters = std::atoi(argv[i + 1]);
        else if (a == "--seeds") seeds = std::atoi(argv[i + 1]);
    }
    std::printf("stress: threads=%d iters/thread=%d seeds=%d\n", T, iters, seeds);
    const std::size_t NB = 1024;  // small table: long chains + many threads per stripe = more interleavings
    suite<CoarseHT>("coarse", [&] { return std::make_unique<CoarseHT>(NB); }, T, iters, seeds);
    for (std::size_t S : {1, 16, 256}) {
        std::string n = "striped(S=" + std::to_string(S) + ")";
        suite<StripedMutexHT>(n.c_str(), [&] { return std::make_unique<StripedMutexHT>(NB, S); }, T, iters, seeds);
    }
    suite<StripedRWHT>("rw(S=64, warmed)", [&] {
        auto p = std::make_unique<StripedRWHT>(NB, 64);
        p->warm_locks();
        return p;
    }, T, iters, seeds);
    suite<StripedSpinHT>("spin(S=64)", [&] { return std::make_unique<StripedSpinHT>(NB, 64); }, T, iters, seeds);
    suite<StripedSpinPackedHT>("spin_packed(S=64)", [&] { return std::make_unique<StripedSpinPackedHT>(NB, 64); }, T,
                               iters, seeds);
    suite<StripedSpinGlobalCountHT>("spin_global(S=64)",
                                    [&] { return std::make_unique<StripedSpinGlobalCountHT>(NB, 64); }, T, iters, seeds);

    // Cold reader-writer locks: threads hit never-used std::shared_mutex objects at the same moment. Correct on
    // Linux; on MinGW (winpthreads) this lost inserts in the benchmark. Run last because if the lock really is
    // broken here, the corrupted chains can also make this test crash or hang (then press Ctrl+C).
    suite<StripedRWHT>("rw(S=64, cold locks)", [&] { return std::make_unique<StripedRWHT>(NB, 64); }, T, iters, seeds);

    if (std::getenv("A4_SKIP_BUGGY") == nullptr) {
        std::printf("negative control: deliberately broken counter (must be detected)\n");
        int before = g_fail;
        bool caught = false;
        for (int s = 1; s <= 10 && !caught; ++s) {
            int f0 = g_fail;
            t3_hot<BuggyCountHT>([&] { return std::make_unique<BuggyCountHT>(NB, 64); }, s, T, iters * 5, true);
            caught = (g_fail == f0);
            g_fail = f0;
        }
        if (!caught) {
            std::printf("  WARNING: broken variant not caught in 10 tries (possible with 1 CPU)\n");
        }
        g_fail = before;
        std::printf("%-26s %s\n", "buggy_count (negative)", caught ? "DETECTED (good)" : "NOT DETECTED");
    }
    std::printf(g_fail ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
