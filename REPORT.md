# Concurrent Data Structures and Memory Coherence: Report

**Course:** ECSE 4320/6320 Advanced Computer Systems, Track A Project A4  **Author:** `Marie Morales`  **Date:** 12/12/2026

## 0. AI-use note

**Tools:** Claude (Anthropic), in a chat/coding session.

**What it generated:** the hash table variants and locks (`src/hashtable.hpp`), the benchmark and false-sharing
programs, the stress tests and the deliberately broken negative-control variant, the build/run/plot scripts, the
environment-capture script, the README, the background notes I used for my hypotheses, and the draft of this report
(written from my tables and plots).

**What it ran:** before handing the code over, it compiled and ran the stress tests, ThreadSanitizer (`data/tsan/`)
and a short trial of the experiment matrix in a Linux container to check the scripts. None of those trial numbers are
used here; every measurement in this report comes from my laptop.

**What I did myself:**
- I wrote my own predictions (H1-H9) in `HYPOTHESES.md` and committed them before any benchmark ran.
- I built everything with CLion's bundled MinGW (GCC 15.2). The fully static build failed to link
  (`undefined reference to __intrinsic_setjmpex` / `__ms_vsnprintf`); the build script then used static libstdc++ with
  the winpthreads DLL, which worked.
- I ran the stress tests and all experiments on my laptop. The first full stress run showed no progress for about
  11 minutes and I stopped it; the shorter run passed. When I rebuilt with the extra "cold reader-writer lock" stress
  suite, that suite hung and I stopped it with Ctrl+C (section 3).
- My first experiment run stopped partway; I resumed it (the runner skips finished points). The benchmark's own checks
  then showed lost keys in the reader-writer variant, which led to the extra `rwinit` experiment.
- I checked results by hand afterwards (same laptop, one run each):
  - **Single run vs table:** `bench.exe --impl striped --workload mixed --keys 100000 --threads 4 --seconds 1` gave
    15.28 Mops/s with `errors` = 0 and find hit rate 0.5004 (expected about 0.50). The table value is 20.4 ± 0.8, so my run
    was about 25% lower. A 20 s run gave 15.92. Chrome and other apps were open, so I read this as normal laptop variation,
    not a different result. Coarse with 4 threads for 20 s gave 3.25 Mops/s, which matches the table (3.16).
  - **Calculator (speedup and Amdahl):** the same striped run with 1 thread gave 5.08 Mops/s (table: 6.5). My speedup
    is S = 15.28 / 5.08 = 3.0x (table: 3.1x), and the serial fraction is f = (1/3.0 - 1/4) / (1 - 1/4) = 0.11
    (table: 0.09). Both of my numbers were lower than the table, so the speedup came out almost the same.
  - **Task Manager (logical processors view):** during the two 20 s runs (striped, then coarse, 4 threads) all 4 logical
    CPUs went up to a high level and stayed high through the end of the coarse run. My screenshot doesn't separate the two
    runs cleanly, but the CPUs did not go idle during the coarse run, even though it did only 3.25 Mops/s. So the coarse
    threads mostly keep the CPUs busy (spinning or handing the lock back and forth) rather than sleeping.

## 1. Design

### 1.1 Data structure
Separate-chaining hash table: power-of-two bucket count >= N (load factor <= 1, never resized), splitmix64 hash,
`uint64_t` keys and 16-byte values. Nodes are allocated with `new`/`delete`. Each value is derived from its key, so any
reader can check that a value belongs to its key (this catches torn or misplaced values).

### 1.2 Synchronization strategies
- **Coarse (baseline):** one `std::mutex` around every operation.
- **Lock striping:** S stripes (default 256); bucket b is protected by stripe `b mod S`. Each stripe holds its lock and
  its element count, padded to its own 64-byte cache line. Lock types: `std::mutex` ("striped"),
  `std::shared_mutex` ("rw": `find` takes the stripe in shared mode), and a 4-byte test-and-test-and-set spinlock
  ("spin"; "spin_packed" = 16 bytes per stripe, so 4 stripes share a cache line; "spin_global" = one shared atomic
  size counter instead of per-stripe counts).

### 1.3 Invariants, lock ordering, memory safety
- I1: a key appears at most once, and only in bucket `hash(key) & mask`.
- I2: a bucket's chain is read or written only while holding the lock that protects it (shared mode only for reads).
- I3: a node is freed only after it has been unlinked, while its bucket's lock is held exclusively. Every reader also
  holds that lock, so no thread can still be reading the node. There is no use-after-free, and no hazard pointers or
  epochs are needed.
- I4: `size()` is the sum of the per-stripe counts, and each count changes only under its own stripe lock.
- **Deadlock avoidance:** every operation takes exactly one lock and releases it before returning. No thread ever holds
  two locks, so no lock-order cycle can exist. `size()` locks the stripes one at a time.
- **Assumptions:** a fixed bucket count (resizing would need all stripes, taken in index order); the table outlives its
  threads; `for_each` runs only when no other thread is active; **the lock implementation itself is correct**. On
  MinGW that last assumption failed for `std::shared_mutex` (section 3.3).

## 2. Methodology

| Item | Value |
|---|---|
| Machine | HP Laptop 17z-cp000; AMD Athlon Gold 3150U, 2 cores / 4 threads (SMT), 2.4 GHz base; L2 1 MB total, L3 4 MB; about 10 GB DDR4 running at 2400 MT/s |
| Core map | core 0 = logical CPUs 0,1; core 1 = logical CPUs 2,3 (`data/env/environment.txt`) |
| OS | Windows 11 Home 22631 |
| Compiler / flags | CLion 2026.2.3 bundled MinGW-w64 g++ 15.2.0; `-O2 -std=c++17 -pthread -static-libgcc -static-libstdc++` (`data/env/compiler.txt`) |
| SMT / pinning | SMT on (cannot be disabled on this laptop). Threads pinned with `SetThreadAffinityMask`, "spread" policy (CPU 0, 2, 1, 3, ...: separate physical cores first) unless stated. With 8 threads, two threads share each logical CPU. |
| Frequency / power | HP Recommended power plan, on AC power; Windows has no fixed-frequency governor, and the CPU boosted above base (93-128% of base during environment capture) |
| Background | Defender real-time protection off. Chrome, CLion and the Claude app were open while the experiments ran. |
| Runs | 3 repetitions x 0.5 s per point, order shuffled within each repetition, mean ± std. Coarse points have 4-5 repetitions because a bug in the runner's resume check re-ran them (fixed afterwards; all runs kept). |
| Workloads | keys drawn uniformly from 0..2N-1, table prefilled (untimed) with the N even keys; lookup = 100% find (50% hits); insert = fill an empty table with N new keys, repeated with a new table until 0.5 s of measured time; erase-heavy = 50% erase / 50% insert; mixed = 70% find / 15% insert / 15% erase |
| Latency | every 8th operation timed with `rdtsc` (2.395 GHz TSC, calibrated against `steady_clock`); p50/p95/p99 over all samples |
| Counters | No hardware counters: LLC-miss and coherence counters need AMD uProf or a kernel driver, and I did not have disk space for uProf. I report TSC cycles per operation instead (`cycles_per_op` in the data) and infer coherence effects from controlled experiments (padding, counters, placement). |

Hypotheses are in `HYPOTHESES.md`, committed before the first run (git history: "Pre-experiment hypotheses").

## 3. Correctness

### 3.1 Stress tests (`tests/stress.cpp`)
Three tests run for each variant: (1) single-thread random operations compared with `std::unordered_map`; (2) 4
threads on disjoint key sets, each with its own reference map, where the final table must equal the union exactly;
(3) 4 threads on 64 hot keys, where values must always match their keys and the final size must equal
prefill + successful inserts - successful erases. A deliberately broken variant (`BuggyCountHT`) must be caught.

Result on my laptop (`--iters 50000 --seeds 2`, `data/env/stress_first_run_transcribed.txt`): **all 8 variants
passed, and the broken variant was detected** (its size counter wrapped to 18446744073709545225 while 25 nodes were
in the table). The rebuilt test passed all variants again, including `rw` with warmed-up locks, but hung in the
"rw, cold locks" suite (section 3.3).

### 3.2 Checks inside every benchmark run, and race detection
Every benchmark run re-checks each value it finds and then walks the final table (bucket placement, value
consistency, size conservation). Out of 739 completed runs, **every variant had 0 errors except `rw` insert-only**
(`data/processed/correctness.csv`).

ThreadSanitizer is not available for MinGW. It ran on Linux (same source code, g++ 13) and reported 0 races for all
real variants and 5 race reports for the broken one (`data/tsan/`). That run uses glibc's `pthread_rwlock`, not
winpthreads, so it could not catch the Windows-only problem below.

### 3.3 A Windows-only reader-writer lock failure (Fig. 10)

| Variant (insert-only, 4 and 8 threads, 10k and 100k keys) | Attempted | Completed | Hung (killed after 60 s) | Completed but lost keys |
|---|---|---|---|---|
| `rw`: `std::shared_mutex`, used cold | 12 | 6 | 6 | 2 |
| `rw_warm`: same, but each lock used once by one thread first | 12 | 12 | 0 | 0 |
| `striped`: `std::mutex` | 12 | 10 | 2 | 0 |

Across all experiments, `rw` insert-only had 11 runs with lost keys (18 bad rounds) and 7 hung runs. `rw` never failed
in the other workloads. Those workloads prefill the table from one thread before the timed phase, so every lock has
already been used once. Insert-only builds a new table each round, so 4-8 threads hit 256 brand-new locks at the same
moment. In libstdc++ on MinGW, `std::shared_mutex` wraps a winpthreads `pthread_rwlock_t` set up with
`PTHREAD_RWLOCK_INITIALIZER`, which is only fully set up when it is first used. My explanation is that this first-use
setup is not safe when several threads arrive together, so two writers can both "own" the lock (lost keys) or the lock
gets stuck (hangs). Warming each lock from one thread removed every error and every hang in 12 runs. I did not read the
winpthreads source to confirm the exact mechanism.

`striped` (plain `std::mutex`) also timed out in 2 of these 12 runs (3 of 45 insert runs overall; `coarse` 1 of 53),
with no wrong results. So not every hang comes from the reader-writer lock. A likely contributor is my benchmark
itself: in insert-only, threads are re-created every round and wait at a start barrier that spins without yielding.
With 8 pinned threads on 4 CPUs, a spinning thread can hold a CPU for a whole Windows time slice while the thread it
waits for cannot run. I did not separate these causes.

## 4. Hypotheses and outcome

| H | My prediction (short) | Outcome |
|---|---|---|
| H1 | Coarse stays flat or drops with threads | **Matched, stronger than expected:** at 100k keys, coarse lost 63-72% of its 1-thread throughput at 2 threads in lookup, mixed and erase-heavy (insert 47%), and never got back to its 1-thread level |
| H2 | Striped scales; lookup best; rw beats striped on lookups | **Partly.** Striped scaled (mixed 3.1x, lookup 2.6x at 4 threads, 100k keys). rw was slower than striped everywhere, including lookup-only, and got slower from 2 to 4 threads |
| H3 | 8 threads: flat or lower; coarse suffers more | **Partly.** Striped dropped 13-28% at 100k keys (lookup, erase-heavy, mixed), but coarse went *up* from 4 to 8 threads (lookup, mixed, erase-heavy; insert flat) |
| H4 | Larger table = slower; striped keeps its lead | **Matched.** 1-thread mixed: 20.4 → 7.9 → 3.7 Mops/s (coarse) for 10k → 100k → 1M keys; striped stayed ahead at 2+ threads at every size |
| H5 | Coarse p99 rises a lot; striped lower | **Matched:** mixed 100k p99 at 2 threads, 25.2 µs coarse vs 0.6 µs striped |
| H6 | Throughput rises with stripes, levels off near 256 | **Matched** for std::mutex (3.6 → 14.9 → 17.7 Mops/s at 1 → 64 → 256, then about flat). The spinlock version levelled off earlier (about 16 stripes) |
| H7a | Padded best, packed worse, shared worst | **Matched.** At 4 threads (atomic): padded 542, packed 96, shared 87 M increments/s. Packed was about as bad as one shared counter |
| H7b | Padded locks faster than packed | **Not clearly.** Small differences (lookup 4 thr, 64 stripes: 81 vs 72 Mops/s) within very large run-to-run spread |
| H8 | Global counter hurts insert/erase, not lookups | **Not observed.** spin vs spin_global within noise at 1-4 threads in all three workloads |
| H9 | Spread faster than compact, more for coarse | **Matched for striped** (2 threads: 15.4 vs 9.8 Mops/s), **small for coarse** (2.8 vs 2.2) |

## 5. Results

Numbers are Mops/s (million operations per second, all threads together), mean of 3-5 runs. Full tables:
`data/processed/tables.md`.

### 5.1 Thread scaling (Figs. 01, 02)

| 100k keys | coarse 1 → 2 → 4 → 8 | striped 1 → 2 → 4 → 8 | rw 1 → 2 → 4 → 8 |
|---|---|---|---|
| lookup | 11.2 → 3.1 → 3.8 → 4.8 | 8.8 → 20.0 → 22.7 → 18.6 | 4.5 → 6.5 → 3.0 → 1.8 |
| mixed 70/30 | 7.9 → 2.6 → 3.2 → 5.4 | 6.5 → 15.8 → 20.4 → 17.7 | 4.0 → 5.8 → 2.9 → 2.7 |
| erase-heavy | 6.0 → 2.2 → 2.8 → 5.0 | 5.8 → 10.4 → 14.9 → 10.7 | 3.7 → 6.0 → 3.4 → 2.0 |
| insert-only | 5.1 → 2.7 → 3.8 → 3.9 | 7.4 → 9.8 → 9.8 → 8.6 | 4.6 → 5.2 → 3.6 → 1.3 |

- **Coarse** is the fastest variant with one thread in lookup and mixed, because one uncontended mutex costs little.
  With two threads it collapses by about 3x: the threads mostly wait for each other, and every hand-over moves the
  lock's cache line (and the bucket data) between the two cores. It then recovers a little at 4 and 8 threads (see 6.1).
- **Striped** scales because two threads rarely want the same one of 256 stripes. At 4 threads it is 6.4x faster than
  coarse in mixed and 6.0x in lookup. Insert-only scales worst: it fills an empty table, and every insert calls the
  memory allocator.
- **rw** is the slowest variant with one thread (4.5 vs 8.8 Mops/s lookup) and stops scaling after 2 threads. A shared
  lock acquisition is still a write to the lock word (the reader count), so readers bounce the same cache line just
  like writers, and the winpthreads reader-writer lock does more work per acquisition than a mutex.
- With 4 threads on 2 cores, the second thread on each core is an SMT sibling, so going from 2 to 4 threads adds much
  less than 2x (striped mixed 15.8 → 20.4).

### 5.2 Dataset size (Fig. 03)
1-thread mixed throughput falls as the table grows: coarse 20.4 → 7.9 → 3.7 Mops/s, striped 16.8 → 6.5 → 3.3 for
10k → 100k → 1M keys. The 10k table (about 0.5 MB) fits in L2/L3. The 100k table (about 5 MB) is just over the 4 MB L3.
The 1M table (about 50 MB) means nearly every lookup misses in cache and waits for DRAM. Striping still helps at 1M keys
(mixed 8.4 vs 3.4 Mops/s at 8 threads), but the gain is smaller (2.5x vs 6.4x at 100k) because every thread is now
limited by memory latency.

### 5.3 Tail latency (Fig. 04)
At 100k keys, mixed: striped p99 stays under 1 µs at every thread count (0.71 / 0.60 / 0.89 / 0.90 µs). Coarse p99
jumps from 0.50 µs (1 thread) to **25.2 µs at 2 threads**, then falls to 4.0 µs at 4 threads. The median barely moves
(83 → 185 ns). So most coarse operations still get the lock quickly, and a few wait a very long time. A 25 µs wait is
much longer than any critical section. It looks like the cost of a waiting thread being put to sleep and woken up by
the OS. rw p99 is about 3-3.6 µs at 4 and 8 threads.

### 5.4 Stripe count (Fig. 05)
Mixed, 4 threads, 100k keys, std::mutex stripes: 1 → 3.6, 4 → 4.2, 16 → 9.7, 64 → 14.9, 256 → 17.7,
1024 → 16.5, 4096 → 19.6 Mops/s. With 1 stripe the table behaves like coarse (3.2 Mops/s for coarse at 4 threads).
The gain flattens after about 256 stripes. With 4 threads and S stripes, the chance that two given threads pick the
same stripe is about 1/S, which is already under 1% at 256. The spinlock version reached its plateau sooner (21.7 at
16 stripes), but its error bars are large (± 5-8 Mops/s at 64-1024).

### 5.5 False sharing (Figs. 06, 07)
Per-thread counters, atomic increments (ns per increment per thread):

| threads | padded | packed (same line) | shared (one counter) |
|---|---|---|---|
| 1 | 7.2 | 7.1 | 7.1 |
| 2 | 8.5 | 20.6 | 21.0 |
| 4 | 7.4 | 41.7 | 47.4 |

With plain (non-atomic) increments, padded scales to 1,323 M/s at 4 threads while packed is stuck at 150 M/s. That is
**8.8x slower, even though the threads never touch each other's counter**. Packed counters cost almost exactly as much
as one truly shared counter, because the hardware sees one 64-byte line being written by every core, whatever the
byte offsets are.

Inside the table (spin vs spin_packed, 10k keys) the effect is small and noisy. With 64 stripes, lookup at 4 threads
was 81.2 ± 3.0 (padded) vs 71.5 ± 20.9 (packed); mixed at 4 threads came out the other way (35.6 vs 43.9) with ± 13-21
spreads. A table operation spends most of its time hashing and following the chain, not touching the lock word, and
the threads pick random stripes, so two threads rarely hit neighbouring stripes at the same moment. This is a case
where a technique that matters a lot in a microbenchmark barely shows up in a real data structure.

### 5.6 Global size counter (Fig. 08)
spin vs spin_global at 100k keys: insert 4 threads 11.3 ± 6.4 vs 11.7 ± 4.5; erase-heavy 17.1 vs 16.0; mixed 16.0
vs 15.7 Mops/s. No difference above the noise. A shared atomic counter costs about 20-50 ns per update when contended
(section 5.5), while each insert/erase here takes 250-1,000 ns of thread time. With 2 cores, the counter's line only
moves between two L2 caches, so the hot spot is not the bottleneck at this scale. With many more cores it would
be (Amdahl, section 6.3).

### 5.7 Thread placement and SMT (Fig. 09)
Striped, mixed, 2 threads: spread (two physical cores) 15.4, OS default 12.3, compact (two SMT threads of one core)
9.8 Mops/s. Two SMT siblings share one core's execution units and L1/L2, so they compete for the same hardware. Coarse
at 2 threads barely changes (2.8 / 3.7 / 2.2) because it is limited by the lock, not by compute. At 4 threads all
placements use all 4 logical CPUs and differ less (striped 17.3 / 14.3 / 14.5).

## 6. Analysis

### 6.1 Why striping helps, and why coarse first drops and then partly recovers
With one global lock, the critical section is the whole operation, so the work is fully serialized. On top of that,
every hand-over between threads on different cores moves the mutex's cache line and the touched bucket lines, and
waiting threads may sleep in the kernel. That is why coarse with 2 threads is about 3x *slower* than 1 thread, not
just equal. At 4 and 8 threads coarse recovers somewhat (mixed 2.6 → 3.2 → 5.4). A likely reason is that with more
threads the lock is more often handed to a thread that is already running (or that shares a core and its L1/L2 with
the previous owner), so fewer hand-overs pay for a sleep/wake-up and a cross-core cache-line transfer. The p99 drop from
25 µs to 4 µs fits this explanation, but I did not measure it directly.
Striping removes most of this: lock words, counts and buckets are spread over 256 lines, so cores mostly write
different lines and rarely wait.

### 6.2 Contention points and coherence hot spots
1. **The single mutex** (coarse): every operation writes it, so it is the hottest line in the program.
2. **Reader-writer lock words:** even "read-only" lookups write the reader count, so rw lookups bounce lines like
   writes. This is why rw does not beat striped on lookup-only.
3. **Packed lock words or counters** (false sharing): 5.6-8.8x slowdown in the counter microbenchmark at 4 threads,
   but small inside the table.
4. **Memory allocator:** every insert calls `new` and every erase calls `delete`. That is a shared resource and a
   likely reason insert-only scales worst (9.8 Mops/s at 2 and 4 threads).
5. **The global size counter:** a true hot spot on every write, but not measurable at 2 cores.

### 6.3 Amdahl's Law
Speedup `S(p) = 1 / (f + (1-f)/p)`. From a measured speedup, the serial fraction is
`f = (1/S - 1/p) / (1 - 1/p)` (Karp-Flatt, `data/processed/amdahl.csv`). For striped mixed at 100k keys:
S(2) = 2.43 and S(4) = 3.12, giving f ≈ 0 and 0.09. The 2-thread value above 2x is because 1-thread numbers are noisy
and boost frequency changes. At 4 threads, f ≈ 0.09 bounds the speedup at about 11x on many cores, if nothing else
changed. For coarse, S(p) < 1 (0.33 at 2 threads), which Amdahl's Law cannot produce: the formula assumes the serial
part costs the same no matter how many threads wait for it. Here the serial part gets *more expensive* with more
threads (cache-line transfers and OS sleep/wake-up on every hand-over). For the global counter, f per operation is
small (one atomic update), but on a machine with many more cores it would grow with p for the same coherence reason.
On my 2-core / 4-thread laptop the hard ceiling is the core count: SMT siblings add only about 30% (striped mixed
15.8 → 20.4).

### 6.4 A concurrency bug AI-generated code could easily miss
**Planned example (`BuggyCountHT`):** every structural change is under "a lock", but the shared element count is
updated under *different* stripe locks, so two threads in different stripes race on it and lose updates. Each line
looks locked, but the invariant is not protected. The hot-key stress test (size wrapped to 1.8e19 with 25 nodes left) and
ThreadSanitizer both catch it.

**The one that actually bit this project:** the `rw` variant is correct C++ as written: one lock per operation,
`std::shared_lock` for reads, `std::unique_lock` for writes. It passed ThreadSanitizer on Linux. Yet on my laptop it
lost keys in 11 runs and hung in 7, only when many threads used brand-new locks at once (section 3.3). Code review and
TSan on another platform cannot find this, because the bug is in an assumption: that the platform's lock
works correctly on first use from many threads. Only running the stress and invariant checks on the target platform
showed it. The fix (use each lock once from one thread before sharing the table) removed it in 12 runs.

## 7. Negative / failure cases
- Coarse locking gets slower with more threads (about 3x drop at 2 threads); adding threads can hurt.
- The reader-writer lock is slower than a plain mutex even for 100% reads, and on MinGW it is unreliable when cold.
- 8 threads on 4 logical CPUs: striped throughput drops (lookup 22.7 → 18.6, erase-heavy 14.9 → 10.7 at 100k keys).
- Stripes beyond about 256 add nothing at 4 threads; 1 stripe is no better than coarse.
- False-sharing padding, which is dramatic in a microbenchmark, made no reliable difference inside the table.
- The global atomic counter, a textbook hot spot, was not measurable at this core count.
- My insert-only benchmark design (thread start barrier that spins, repeated every round) can stall under
  oversubscription. That is a measurement pitfall, not a data-structure property.

## 8. Limitations
Only 2 cores / 4 threads, so coherence effects that grow with core count are small here. No hardware counters. Only
3 repetitions, and the laptop had a browser, CLion and the Claude app open, so run-to-run spread is large (often
± 20-50% at 4-8 threads). Bucket count fixed (no resize). Latency sampling uses `rdtsc` and adds about 20 ns per sampled
operation. Windows does not let me fix the CPU frequency.
