# Concurrent Data Structures and Memory Coherence: Report

**Course:** ECSE 4320/6320 Advanced Computer Systems, Track A Project A4  **Author:** `Marie Morales`  **Date:** `<<date>>`

> Draft skeleton. Sections marked `<<...>>` are filled in after the runs from `data/processed/tables.md` and `plots/`.

## 0. AI-use note

**Tools:** Claude (Anthropic), in a chat/coding session.

**What it generated:** the hash table variants and locks (`src/hashtable.hpp`), the benchmark and false-sharing
drivers, the stress tests and the deliberately broken negative-control variant, the build/run/plot scripts, the
environment-capture script, the README, and the skeleton of this report.

**What it ran:** before handing the code over, the AI compiled and ran the stress tests, ThreadSanitizer
(`data/tsan/`) and a short trial of the experiment matrix in a Linux container to check that the scripts work. None of
those trial numbers are used in this report; every number below comes from my own laptop.

**What I did myself:** `<<e.g. wrote HYPOTHESES.md before running; built with CLion's MinGW; ran the stress tests and
all experiments on my laptop; checked items from docs/STUDENT_CHECKLIST.md; fixes I had to make; read and corrected
each section>>`

## 1. Design

### 1.1 Data structure
Separate-chaining hash table, fixed power-of-two bucket count >= N (load factor <= 1, never resized), splitmix64
hash, `uint64_t` keys, 16-byte values. Nodes allocated with `new`/`delete`. Values are derived from the key so any
reader can verify a value belongs to its key (detects torn or misplaced values).

### 1.2 Synchronization strategies
- **Coarse (baseline):** one `std::mutex` around every operation.
- **Lock striping:** S lock stripes (default 256); bucket b is protected by stripe `b mod S`. Each stripe holds its
  lock and its element count on its own 64-byte cache line. Variants: `std::mutex`, `std::shared_mutex`
  (reader-writer), a test-and-test-and-set spinlock (padded and packed).

### 1.3 Invariants, lock ordering, memory safety
- I1 a key appears at most once, only in bucket `hash(key) & mask`.
- I2 a bucket's chain is read or written only while holding the lock that protects it (shared mode for reads only).
- I3 a node is freed only after being unlinked, while its bucket's lock is held exclusively. Every reader also holds
  that lock, so no thread can still be reading the node: no use-after-free, no hazard pointers or epochs needed.
- I4 `size()` = sum of per-stripe counts; each count changes only under its own stripe lock.
- **Deadlock avoidance:** every operation takes exactly one lock and releases it before returning; no thread ever
  holds two locks, so no lock-order cycle can exist. `size()` locks stripes one at a time.
- **Assumptions:** fixed bucket count (resizing would need all stripes, in index order); the table outlives the
  threads; `for_each` is called only when no other thread is running.

## 2. Methodology

| Item | Value |
|---|---|
| Machine | `<<model, CPU, cores/threads, caches, RAM>>` |
| OS | `<<Windows build>>` |
| Compiler / flags | `<<MinGW g++ version>>`, `-O2 -std=c++17 -pthread` + `<<link variant from data/env/compiler.txt>>` |
| SMT / pinning | SMT on (cannot be turned off on this laptop); threads pinned with `SetThreadAffinityMask`, "spread" policy (separate physical cores first) unless stated |
| Frequency / power | `<<power mode, plugged in; Windows does not expose a fixed-frequency governor>>` |
| Runs | 3 repetitions x 0.5 s per point, order shuffled within each repetition; mean ± std |
| Latency | every 8th operation timed with `rdtsc`, converted with a measured TSC rate; p50/p95/p99 over all samples |
| Counters | `<<hardware counters (LLC misses, cycles) need AMD uProf or a kernel driver; I used TSC cycles per op instead, or say what you used>>` |

Hypotheses are in `HYPOTHESES.md`, committed before the first run (`<<commit hash>>`).

## 3. Correctness

`<<paste the stress.exe summary; mention 8-thread run; TSan status; errors column = 0 for all N runs>>`

## 4. Hypotheses and outcome

| H | Prediction (short) | Outcome |
|---|---|---|
| H1 | | |
| H2 | | |
| H3 | | |
| H4 | | |
| H5 | | |
| H6 | | |
| H7 | | |
| H8 | | |
| H9 | | |

## 5. Results
### 5.1 Thread scaling (Figs. 01, 02)
### 5.2 Dataset size (Fig. 03)
### 5.3 Tail latency (Fig. 04)
### 5.4 Stripe count (Fig. 05)
### 5.5 False sharing (Figs. 06, 07)
### 5.6 Coherence hot spot: global size counter (Fig. 08)
### 5.7 Thread placement and SMT (Fig. 09)

## 6. Analysis
### 6.1 Why striping helps (or hurts) relative to coarse locking
### 6.2 Contention points and coherence hot spots
### 6.3 Amdahl's Law
Speedup `S(p) = 1 / (f + (1-f)/p)`; from a measured speedup the serial fraction is `f = (1/S - 1/p) / (1 - 1/p)`
(Karp-Flatt). `data/processed/amdahl.csv`. `<<interpret>>`
### 6.4 A concurrency bug AI-generated code could easily miss
`BuggyCountHT`: every structural change is under "a lock", but the shared element count is updated under
*different* stripe locks, so two threads in different stripes race on it and lose updates. Each line looks locked;
the invariant is not. The stress test (hot-key conservation check) and ThreadSanitizer both catch it.
`<<add your own observations>>`

## 7. Negative / failure cases
`<<e.g. coarse slows down with more threads; oversubscription at 8 threads; rw no better than mutex; 1 stripe = coarse>>`

## 8. Limitations
`<<2 cores/4 threads only; no hardware counters; 3 reps; laptop noise; fixed-size table>>`
