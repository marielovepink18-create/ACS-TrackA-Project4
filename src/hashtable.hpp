// Concurrent chained hash table with interchangeable synchronization strategies.
// ECSE 4320/6320 Track A, Project A4.
//
// API (all variants):  bool insert(key, value)  -> true if the key was new (an existing key's value is overwritten)
//                      bool find(key, &value)   -> true if present
//                      bool erase(key)          -> true if the key was present and removed
//                      size_t size()            -> number of keys (exact when no operation is running)
//
// Common design: fixed number of buckets (power of two, chosen at construction, never resized), separate chaining
// with singly linked nodes, nodes allocated with new/delete. Keys are uint64_t, values are a fixed 16-byte struct.
//
// INVARIANTS (all variants)
//   I1  A key appears at most once in the whole table, and only in bucket hash(key) & mask.
//   I2  A bucket's chain is read or modified only while holding the lock that protects that bucket
//       (coarse: the global mutex; striped: stripe (bucket % S)). Shared (reader) mode allows reads only.
//   I3  A node is deleted only after it has been unlinked, while holding its bucket's lock exclusively. Because
//       every reader also holds that lock, no thread can still be looking at the node (no use-after-free; this
//       is why we need no hazard pointers or epochs).
//   I4  size() == sum of per-stripe counts; each count changes only under its own stripe lock (exclusive), or is
//       a single std::atomic in the "global counter" variant.
// LOCK ORDERING / DEADLOCK: every operation takes exactly ONE lock (one bucket -> one stripe) and releases it before
//   returning. No thread ever holds two locks, so no lock-order cycle (and no deadlock) is possible. size() and
//   for_each() read stripes one at a time (size() may be slightly stale while writers run; for_each() must only be
//   called when no other thread is operating).
// MEMORY SAFETY: the table must outlive all threads using it; the destructor is not thread-safe.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <immintrin.h>
#define A4_PAUSE() _mm_pause()
#else
#define A4_PAUSE() ((void)0)
#endif

namespace a4 {

constexpr std::size_t kLine = 64;  // cache-line size of x86 CPUs (AMD Zen included)

struct Value {
    uint64_t a;
    uint64_t b;
};
// Values written by the tests/bench are always derived from the key, so any reader can check consistency
// (a torn or misplaced value would fail this check).
inline Value make_value(uint64_t key, uint64_t version) { return Value{version, key ^ (version * 0x9E3779B97F4A7C15ull)}; }
inline bool value_matches(uint64_t key, const Value& v) { return v.b == (key ^ (v.a * 0x9E3779B97F4A7C15ull)); }

inline uint64_t mix64(uint64_t x) {  // splitmix64 finalizer
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

inline std::size_t round_pow2(std::size_t n) {
    std::size_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

struct Node {
    uint64_t key;
    Value val;
    Node* next;
};

// ---- Chain helpers (caller must hold the bucket's lock) ---------------------------------------------------------
inline Node* chain_find(Node* head, uint64_t key) {
    for (Node* n = head; n; n = n->next)
        if (n->key == key) return n;
    return nullptr;
}
// returns true if inserted new
inline bool chain_insert(Node*& head, uint64_t key, const Value& v) {
    if (Node* n = chain_find(head, key)) {
        n->val = v;
        return false;
    }
    head = new Node{key, v, head};
    return true;
}
inline bool chain_erase(Node*& head, uint64_t key) {
    for (Node** pp = &head; *pp; pp = &(*pp)->next) {
        if ((*pp)->key == key) {
            Node* dead = *pp;
            *pp = dead->next;  // unlink first (I3) ...
            delete dead;       // ... then free, still under the lock
            return true;
        }
    }
    return false;
}
inline void chain_free(Node*& head) {
    while (head) {
        Node* n = head->next;
        delete head;
        head = n;
    }
}

// ---- Locks ------------------------------------------------------------------------------------------------------
// Test-and-test-and-set spinlock with backoff to yield(). 4 bytes, so its placement in memory is fully under our
// control (unlike std::mutex on MinGW, whose state may live in a separately allocated object).
class SpinLock {
    std::atomic<uint32_t> f_{0};

public:
    void lock() {
        for (;;) {
            if (f_.exchange(1, std::memory_order_acquire) == 0) return;
            int spins = 0;
            while (f_.load(std::memory_order_relaxed) != 0) {
                if (++spins < 64)
                    A4_PAUSE();
                else {
                    std::this_thread::yield();  // essential when threads > CPUs (lock holder may be descheduled)
                    spins = 0;
                }
            }
        }
    }
    void unlock() { f_.store(0, std::memory_order_release); }
};

// ---- Variant 1: coarse-grained (mandatory baseline) ------------------------------------------------------------
class CoarseHT {
    std::vector<Node*> b_;
    std::size_t mask_;
    std::size_t count_ = 0;  // protected by m_
    mutable std::mutex m_;

public:
    explicit CoarseHT(std::size_t nbuckets) : b_(round_pow2(nbuckets), nullptr), mask_(b_.size() - 1) {}
    ~CoarseHT() {
        for (auto& h : b_) chain_free(h);
    }
    bool insert(uint64_t k, const Value& v) {
        std::lock_guard<std::mutex> g(m_);
        bool fresh = chain_insert(b_[mix64(k) & mask_], k, v);
        count_ += fresh;
        return fresh;
    }
    bool find(uint64_t k, Value& out) const {
        std::lock_guard<std::mutex> g(m_);
        Node* n = chain_find(b_[mix64(k) & mask_], k);
        if (n) out = n->val;
        return n != nullptr;
    }
    bool erase(uint64_t k) {
        std::lock_guard<std::mutex> g(m_);
        bool gone = chain_erase(b_[mix64(k) & mask_], k);
        count_ -= gone;
        return gone;
    }
    std::size_t size() const {
        std::lock_guard<std::mutex> g(m_);
        return count_;
    }
    template <class F>
    void for_each(F f) const {  // quiescent only
        for (std::size_t i = 0; i < b_.size(); ++i)
            for (Node* n = b_[i]; n; n = n->next) f(n->key, n->val, i);
    }
    std::size_t bucket_of(uint64_t k) const { return mix64(k) & mask_; }
};

// ---- Variant 2: lock striping ------------------------------------------------------------------------------------
// Stripe s protects all buckets b with (b % S) == s. Each stripe holds its lock + its element count.
//   Padded=true : each stripe occupies its own 64-byte cache line (no false sharing between stripes).
//   Padded=false: stripes are packed together (several stripes share a cache line -> false sharing).
//   GlobalCount=true: the per-stripe count is replaced by ONE shared std::atomic counter (a true-sharing hot spot
//                     that every insert/erase writes, even when the stripes themselves never conflict).
// Lock = std::mutex, SpinLock, or std::shared_mutex (reader-writer: find() takes it in shared mode).
template <class Lock, bool Padded, bool GlobalCount = false>
class StripedHT {
    struct StripeBody {
        mutable Lock lock;
        std::size_t count = 0;
    };
    struct alignas(kLine) PaddedStripe : StripeBody {};
    using Stripe = typename std::conditional<Padded, PaddedStripe, StripeBody>::type;
    static constexpr bool kShared = std::is_same<Lock, std::shared_mutex>::value;

    std::vector<Node*> b_;
    std::size_t mask_;
    std::size_t smask_;
    std::unique_ptr<Stripe[]> s_;
    alignas(kLine) std::atomic<std::size_t> gcount_{0};
    char pad_[kLine - sizeof(std::atomic<std::size_t>)];

    Stripe& stripe_of_bucket(std::size_t bi) const { return s_[bi & smask_]; }

public:
    StripedHT(std::size_t nbuckets, std::size_t nstripes)
        : b_(round_pow2(nbuckets), nullptr),
          mask_(b_.size() - 1),
          smask_(round_pow2(nstripes) - 1),
          s_(new Stripe[round_pow2(nstripes)]) {
        (void)pad_;
        if (smask_ > mask_) smask_ = mask_;  // never more stripes than buckets
    }
    ~StripedHT() {
        for (auto& h : b_) chain_free(h);
    }
    std::size_t num_stripes() const { return smask_ + 1; }
    // Lock and unlock every stripe once from ONE thread before other threads start. Needed on MinGW: libstdc++'s
    // std::shared_mutex there wraps a winpthreads pthread_rwlock_t created with PTHREAD_RWLOCK_INITIALIZER, which is
    // only really initialized on first use. Our measurements showed lost inserts when many threads hit brand-new
    // reader-writer locks at the same moment (see REPORT, negative results); warming the locks first avoids that.
    void warm_locks() {
        for (std::size_t i = 0; i <= smask_; ++i) {
            s_[i].lock.lock();
            s_[i].lock.unlock();
        }
    }
    static constexpr std::size_t stripe_bytes() { return sizeof(Stripe); }

    bool insert(uint64_t k, const Value& v) {
        std::size_t bi = mix64(k) & mask_;
        Stripe& s = stripe_of_bucket(bi);
        bool fresh;
        {
            std::unique_lock<Lock> g(s.lock);
            fresh = chain_insert(b_[bi], k, v);
            if (!GlobalCount) s.count += fresh;
        }
        if (GlobalCount && fresh) gcount_.fetch_add(1, std::memory_order_relaxed);
        return fresh;
    }
    bool find(uint64_t k, Value& out) const {
        std::size_t bi = mix64(k) & mask_;
        Stripe& s = stripe_of_bucket(bi);
        Node* n;
        if constexpr (kShared) {
            std::shared_lock<Lock> g(s.lock);
            n = chain_find(b_[bi], k);
            if (n) out = n->val;
        } else {
            std::unique_lock<Lock> g(s.lock);
            n = chain_find(b_[bi], k);
            if (n) out = n->val;
        }
        return n != nullptr;
    }
    bool erase(uint64_t k) {
        std::size_t bi = mix64(k) & mask_;
        Stripe& s = stripe_of_bucket(bi);
        bool gone;
        {
            std::unique_lock<Lock> g(s.lock);
            gone = chain_erase(b_[bi], k);
            if (!GlobalCount) s.count -= gone;
        }
        if (GlobalCount && gone) gcount_.fetch_sub(1, std::memory_order_relaxed);
        return gone;
    }
    std::size_t size() const {
        if (GlobalCount) return gcount_.load();
        std::size_t t = 0;
        for (std::size_t i = 0; i <= smask_; ++i) {
            std::unique_lock<Lock> g(s_[i].lock);
            t += s_[i].count;
        }
        return t;
    }
    template <class F>
    void for_each(F f) const {  // quiescent only
        for (std::size_t i = 0; i < b_.size(); ++i)
            for (Node* n = b_[i]; n; n = n->next) f(n->key, n->val, i);
    }
    std::size_t bucket_of(uint64_t k) const { return mix64(k) & mask_; }
};

// ---- Deliberately BROKEN variant (tests only, never benchmarked) ------------------------------------------------
// Looks plausible: every structural change happens under "the lock". But the shared element count is a plain
// size_t updated under DIFFERENT stripe locks, so two threads in different stripes race on it (lost updates).
// This is the kind of bug AI-generated code produces easily: each line is locked, the invariant is not.
class BuggyCountHT {
    std::vector<Node*> b_;
    std::size_t mask_, smask_;
    std::unique_ptr<std::mutex[]> s_;
    std::size_t count_ = 0;  // BUG: no single lock protects this

public:
    BuggyCountHT(std::size_t nbuckets, std::size_t nstripes)
        : b_(round_pow2(nbuckets), nullptr), mask_(b_.size() - 1), smask_(round_pow2(nstripes) - 1),
          s_(new std::mutex[round_pow2(nstripes)]) {}
    ~BuggyCountHT() {
        for (auto& h : b_) chain_free(h);
    }
    bool insert(uint64_t k, const Value& v) {
        std::size_t bi = mix64(k) & mask_;
        std::lock_guard<std::mutex> g(s_[bi & smask_]);
        bool fresh = chain_insert(b_[bi], k, v);
        if (fresh) {
            // written as load + store (what "count_++" compiles to) so the lost-update window is visible
            std::size_t c = *(volatile std::size_t*)&count_;
            *(volatile std::size_t*)&count_ = c + 1;
        }
        return fresh;
    }
    bool find(uint64_t k, Value& out) const {
        std::size_t bi = mix64(k) & mask_;
        std::lock_guard<std::mutex> g(s_[bi & smask_]);
        Node* n = chain_find(b_[bi], k);
        if (n) out = n->val;
        return n != nullptr;
    }
    bool erase(uint64_t k) {
        std::size_t bi = mix64(k) & mask_;
        std::lock_guard<std::mutex> g(s_[bi & smask_]);
        bool gone = chain_erase(b_[bi], k);
        if (gone) {
            std::size_t c = *(volatile std::size_t*)&count_;
            *(volatile std::size_t*)&count_ = c - 1;
        }
        return gone;
    }
    std::size_t size() const { return count_; }
    template <class F>
    void for_each(F f) const {
        for (std::size_t i = 0; i < b_.size(); ++i)
            for (Node* n = b_[i]; n; n = n->next) f(n->key, n->val, i);
    }
    std::size_t bucket_of(uint64_t k) const { return mix64(k) & mask_; }
};

// Convenience aliases used by bench and tests.
using StripedMutexHT = StripedHT<std::mutex, true>;
using StripedRWHT = StripedHT<std::shared_mutex, true>;
using StripedSpinHT = StripedHT<SpinLock, true>;
using StripedSpinPackedHT = StripedHT<SpinLock, false>;
using StripedSpinGlobalCountHT = StripedHT<SpinLock, true, true>;

}  // namespace a4
