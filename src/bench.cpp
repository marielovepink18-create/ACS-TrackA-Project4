// Throughput / latency benchmark for the concurrent hash table variants. Prints ONE CSV row per run.
// Example:  bench.exe --impl striped --workload mixed --keys 100000 --threads 4 --seconds 1 --rep 1
//           bench.exe --header      (prints the CSV header)
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "hashtable.hpp"
#include "platform.hpp"

using namespace a4;

struct Opts {
    std::string impl = "coarse", workload = "mixed", pin = "spread", label = "";
    std::size_t keys = 100000, stripes = 256;
    int threads = 1, rep = 1, sample_every = 8;
    double seconds = 1.0;
    uint64_t seed = 12345;
};

static const char* kHeader =
    "label,impl,workload,keys,threads,stripes,pin,rep,seconds,ops,elapsed_s,mops,thread_ns_per_op,"
    "cycles_per_op,p50_ns,p95_ns,p99_ns,p999_ns,samples,find_hit_rate,errors,final_size,expected_size,"
    "stripe_bytes,tsc_ghz,cpus,platform";

struct Rng {  // xorshift64*
    uint64_t s;
    explicit Rng(uint64_t seed) : s(mix64(seed) | 1) {}
    uint64_t next() {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return s * 2685821657736338717ull;
    }
    uint64_t below(uint64_t n) { return (uint64_t)(((unsigned __int128)next() * n) >> 64); }
};

struct alignas(64) ThreadOut {  // padded: per-thread results must not false-share either
    uint64_t ops = 0, finds = 0, hits = 0, errors = 0;
    int64_t net_inserts = 0;
    std::vector<uint32_t> lat;  // sampled per-op latency in TSC ticks
};

// Operation mix in percent: find / insert / erase.
struct Mix {
    int find, insert, erase;
};
static Mix mix_for(const std::string& w) {
    if (w == "lookup") return {100, 0, 0};
    if (w == "mixed") return {70, 15, 15};        // 70% reads / 30% writes
    if (w == "erase_heavy") return {0, 50, 50};   // write-only churn, half erases; table size stays ~N
    if (w == "insert") return {0, 100, 0};        // handled separately (fills an empty table)
    std::fprintf(stderr, "unknown workload %s\n", w.c_str());
    std::exit(2);
}

static double pct(std::vector<uint32_t>& v, double p) {
    if (v.empty()) return NAN;
    std::size_t i = (std::size_t)std::min<double>(v.size() - 1, std::floor(p * (v.size() - 1)));
    std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[i];
}

template <class HT>
static void worker(HT& ht, const Opts& o, Mix mix, int tid, std::atomic<int>& ready, std::atomic<bool>& go,
                   std::atomic<bool>& stop, ThreadOut& out, uint64_t key_lo, uint64_t key_hi) {
    pin_current_thread(cpu_for(tid, o.pin));
    Rng rng(o.seed * 1000003ull + tid * 7919ull + o.rep);
    out.lat.reserve(1u << 20);
    const bool insert_only = (o.workload == "insert");
    const uint64_t range = 2 * o.keys;  // key ids 0..2N-1, prefilled with the even ids -> ~50% find hit rate
    ready.fetch_add(1);
    while (!go.load(std::memory_order_acquire)) {
    }
    uint64_t ops = 0, finds = 0, hits = 0, errors = 0;
    int64_t net = 0;
    uint64_t next_key = key_lo;
    Value tmp;
    for (;;) {
        if ((ops & 63) == 0 && stop.load(std::memory_order_relaxed)) break;
        if (insert_only && next_key >= key_hi) break;
        bool sample = (ops % (uint64_t)o.sample_every) == 0 && out.lat.size() < (4u << 20);
        uint64_t t0 = sample ? cycles() : 0;
        if (insert_only) {
            uint64_t k = next_key++;
            net += ht.insert(k, make_value(k, 1)) ? 1 : 0;
        } else {
            uint64_t k = rng.below(range);
            int r = (int)rng.below(100);
            if (r < mix.find) {
                ++finds;
                if (ht.find(k, tmp)) {
                    ++hits;
                    if (!value_matches(k, tmp)) ++errors;
                }
            } else if (r < mix.find + mix.insert) {
                net += ht.insert(k, make_value(k, ops)) ? 1 : 0;
            } else {
                net -= ht.erase(k) ? 1 : 0;
            }
        }
        if (sample) out.lat.push_back((uint32_t)std::min<uint64_t>(cycles() - t0, 0xFFFFFFFFull));
        ++ops;
    }
    out.ops = ops;
    out.finds = finds;
    out.hits = hits;
    out.errors = errors;
    out.net_inserts = net;
}

struct RunResult {
    uint64_t ops = 0, finds = 0, hits = 0, errors = 0;
    double elapsed = 0;
    uint64_t tsc = 0;
    std::vector<uint32_t> lat;
    std::size_t final_size = 0;
    int64_t expected_size = 0;
};

// One timed phase on an existing table.
template <class HT>
static void timed_phase(HT& ht, const Opts& o, RunResult& R, uint64_t base_key) {
    Mix mix = mix_for(o.workload);
    std::vector<ThreadOut> outs(o.threads);
    std::vector<std::thread> th;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false}, stop{false};
    uint64_t per = o.keys / o.threads;
    for (int t = 0; t < o.threads; ++t) {
        uint64_t lo = base_key + t * per, hi = (t == o.threads - 1) ? base_key + o.keys : lo + per;
        th.emplace_back(worker<HT>, std::ref(ht), std::cref(o), mix, t, std::ref(ready), std::ref(go),
                        std::ref(stop), std::ref(outs[t]), lo, hi);
    }
    while (ready.load() < o.threads) std::this_thread::yield();
    auto t0 = std::chrono::steady_clock::now();
    uint64_t c0 = cycles();
    go.store(true, std::memory_order_release);
    if (o.workload != "insert") {
        std::this_thread::sleep_for(std::chrono::duration<double>(o.seconds));
        stop.store(true);
    }
    for (auto& x : th) x.join();
    uint64_t c1 = cycles();
    R.elapsed += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    R.tsc += c1 - c0;
    for (auto& x : outs) {
        R.ops += x.ops;
        R.finds += x.finds;
        R.hits += x.hits;
        R.errors += x.errors;
        R.expected_size += x.net_inserts;
        R.lat.insert(R.lat.end(), x.lat.begin(), x.lat.end());
    }
}

template <class HT, class Make>
static RunResult run(const Opts& o, Make make) {
    RunResult R;
    if (o.workload == "insert") {
        // Fill an empty table with N fresh keys; repeat with a new table until `seconds` of measured time.
        int rounds = 0;
        do {
            auto ht = make();
            R.expected_size = 0;
            timed_phase(*ht, o, R, 0);
            R.final_size = ht->size();
            if ((int64_t)R.final_size != (int64_t)o.keys) ++R.errors;
            R.expected_size = (int64_t)o.keys;
            ++rounds;
        } while (R.elapsed < o.seconds && rounds < 1000);
    } else {
        auto ht = make();
        for (uint64_t i = 0; i < o.keys; ++i) ht->insert(2 * i, make_value(2 * i, 0));  // prefill (untimed)
        timed_phase(*ht, o, R, 0);
        R.final_size = ht->size();
        R.expected_size += (int64_t)o.keys;
        std::size_t walked = 0;
        ht->for_each([&](uint64_t k, const Value& v, std::size_t b) {
            ++walked;
            if (!value_matches(k, v) || ht->bucket_of(k) != b) ++R.errors;
        });
        if (walked != R.final_size || (int64_t)walked != R.expected_size) ++R.errors;
    }
    return R;
}

int main(int argc, char** argv) {
    Opts o;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--header") {
            std::puts(kHeader);
            return 0;
        } else if (a == "--impl") o.impl = val();
        else if (a == "--workload") o.workload = val();
        else if (a == "--keys") o.keys = std::strtoull(val().c_str(), nullptr, 10);
        else if (a == "--threads") o.threads = std::atoi(val().c_str());
        else if (a == "--stripes") o.stripes = std::strtoull(val().c_str(), nullptr, 10);
        else if (a == "--seconds") o.seconds = std::atof(val().c_str());
        else if (a == "--rep") o.rep = std::atoi(val().c_str());
        else if (a == "--pin") o.pin = val();
        else if (a == "--sample-every") o.sample_every = std::max(1, std::atoi(val().c_str()));
        else if (a == "--seed") o.seed = std::strtoull(val().c_str(), nullptr, 10);
        else if (a == "--label") o.label = val();
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    mix_for(o.workload);
    const std::size_t nb = o.keys;  // buckets = next power of two >= N  (load factor <= 1)
    RunResult R;
    std::size_t sbytes = 0;
    if (o.impl == "coarse") {
        R = run<CoarseHT>(o, [&] { return std::make_unique<CoarseHT>(nb); });
    } else if (o.impl == "striped") {
        sbytes = StripedMutexHT::stripe_bytes();
        R = run<StripedMutexHT>(o, [&] { return std::make_unique<StripedMutexHT>(nb, o.stripes); });
    } else if (o.impl == "rw") {
        sbytes = StripedRWHT::stripe_bytes();
        R = run<StripedRWHT>(o, [&] { return std::make_unique<StripedRWHT>(nb, o.stripes); });
    } else if (o.impl == "rw_warm") {  // rw, but every stripe lock is used once by one thread before the run
        sbytes = StripedRWHT::stripe_bytes();
        R = run<StripedRWHT>(o, [&] {
            auto p = std::make_unique<StripedRWHT>(nb, o.stripes);
            p->warm_locks();
            return p;
        });
    } else if (o.impl == "spin") {
        sbytes = StripedSpinHT::stripe_bytes();
        R = run<StripedSpinHT>(o, [&] { return std::make_unique<StripedSpinHT>(nb, o.stripes); });
    } else if (o.impl == "spin_packed") {
        sbytes = StripedSpinPackedHT::stripe_bytes();
        R = run<StripedSpinPackedHT>(o, [&] { return std::make_unique<StripedSpinPackedHT>(nb, o.stripes); });
    } else if (o.impl == "spin_global") {
        sbytes = StripedSpinGlobalCountHT::stripe_bytes();
        R = run<StripedSpinGlobalCountHT>(o,
                                          [&] { return std::make_unique<StripedSpinGlobalCountHT>(nb, o.stripes); });
    } else {
        std::fprintf(stderr, "unknown impl %s (coarse|striped|rw|rw_warm|spin|spin_packed|spin_global)\n", o.impl.c_str());
        return 2;
    }
    double tpn = tsc_per_ns();
    double mops = R.ops / R.elapsed / 1e6;
    double thread_ns = R.elapsed * 1e9 * o.threads / std::max<uint64_t>(1, R.ops);
    double cyc = double(R.tsc) * o.threads / std::max<uint64_t>(1, R.ops);
    double p50 = pct(R.lat, 0.50) / tpn, p95 = pct(R.lat, 0.95) / tpn, p99 = pct(R.lat, 0.99) / tpn,
           p999 = pct(R.lat, 0.999) / tpn;
    double hit = R.finds ? double(R.hits) / R.finds : NAN;
    std::size_t stripes = (o.impl == "coarse") ? 1 : o.stripes;
    std::printf("%s,%s,%s,%zu,%d,%zu,%s,%d,%.3f,%llu,%.6f,%.4f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%zu,%.4f,%llu,%zu,%lld,%zu,%.4f,%u,%s\n",
                o.label.c_str(), o.impl.c_str(), o.workload.c_str(), o.keys, o.threads, stripes, o.pin.c_str(), o.rep,
                o.seconds, (unsigned long long)R.ops, R.elapsed, mops, thread_ns, cyc, p50, p95, p99, p999,
                R.lat.size(), hit, (unsigned long long)R.errors, R.final_size, (long long)R.expected_size, sbytes,
                tpn, logical_cpus(), platform_name().c_str());
    return R.errors ? 1 : 0;
}
