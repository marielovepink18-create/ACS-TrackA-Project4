# Background for writing HYPOTHESES.md (Project A4)

This page explains what each experiment does and the ideas behind it, so you can write your own predictions.
It does **not** tell you what will happen. For each hypothesis, answer the guiding question in your own words:
"I expect ___ because ___."

---

## Shared basics

**The hash table.** A table of "buckets" (slots). To store a key, the program scrambles the key into a number
(the *hash*) and uses it to pick a bucket. Each bucket holds a short linked list of the keys that landed there.
`insert` adds a key, `find` looks one up, `erase` removes one. Different keys usually land in different buckets.

**Why locks are needed.** If two threads change the same bucket's list at the same moment, the list can break
(lost keys, crashes). A *lock* (mutex) lets only one thread at a time into a protected piece of code. A thread that
finds the lock taken must wait.

**The four ways of locking in this project**
| Name | How it works | Cost / benefit in one line |
|---|---|---|
| coarse | ONE lock for the whole table. Every operation takes it. | Simple and obviously correct, but only one thread can work at a time. |
| striped | 256 locks. Bucket number mod 256 says which lock guards that bucket. | Threads working on different buckets usually don't wait for each other. |
| rw (reader-writer) | Like striped, but each lock has a "shared" mode: many `find`s can hold it together; `insert`/`erase` need it alone. | Reads never block reads, but the lock itself is more complicated (more bookkeeping per operation). |
| spin (spinlock) | Like striped, but a waiting thread keeps re-checking the lock in a loop ("spinning") instead of asking Windows to put it to sleep. | Very fast to take and release when it's free; wastes CPU time when a thread has to wait long. |

**Contention.** When several threads want the *same* lock at the same time, they queue up. That queueing is
contention. More threads + fewer locks = more contention.

**Cache lines and coherence.** The CPU doesn't move single bytes between memory and its caches; it moves 64-byte
blocks called *cache lines*. Each core has its own small fast cache. When one core *writes* to a line, every other
core's copy of that line becomes invalid, and they must fetch it again. Keeping the copies consistent is called
*cache coherence*, and that "ping-pong" of a line between cores is slow (tens to hundreds of nanoseconds).
Every lock is itself a variable that gets written when taken or released, so a lock used by many cores bounces
between them.

**False sharing.** Two threads write to two *different* variables that happen to sit in the *same* 64-byte line.
They share no data, but the hardware still bounces the line between their cores as if they did. The fix is
*padding*: give each variable its own 64-byte line.

**Your laptop.** AMD Athlon Gold 3150U: **2 physical cores, each running 2 hardware threads (SMT)** = 4 "logical
CPUs". Two SMT threads on the same core share that core's execution units and its L1/L2 caches. Two threads on
different cores have separate L1/L2 caches and must talk through coherence. There are only 4 logical CPUs, so
8 threads means some threads have to take turns. Its L3 cache is about 4 MB.

**Amdahl's Law.** If a fraction `f` of the work can only be done by one thread at a time (for example, everything
inside a single global lock), the best possible speedup with `p` threads is `1 / (f + (1 - f)/p)`. As `p` grows,
the speedup can never go above `1/f`.

---

## H1. Thread scaling, coarse lock
**Experiment:** run the coarse table with 1, 2, 4 and 8 threads on all four workloads; measure operations per second.
**Background:** with one global lock, only one thread is ever inside the table. Extra threads add no parallel work,
but they do add waiting, and the lock variable has to move from core to core each time a different thread takes it.
Taking a lock nobody else wants is cheap; taking a lock other threads also want can mean Windows puts a thread to
sleep and wakes it later, which is much slower.
**Guiding question:** compared with 1 thread, does adding threads to the coarse table make total throughput go up,
stay the same, or go down, and what extra costs appear when threads compete for one lock?

## H2. Thread scaling, striped and reader-writer
**Experiment:** same thread counts and workloads for striped (256 mutexes) and rw (256 reader-writer locks).
**Background:** with 256 locks and keys spread randomly, two threads rarely need the same lock at the same moment.
The workloads differ in how much they *write*: lookup-only is 100% reads, mixed is 70% reads, erase-heavy and
insert-only are 100% writes. Reader-writer locks only help when many threads want to *read* under the same lock at
once, and they cost a bit more per operation than a plain mutex.
**Guiding question:** how close to "2x with 2 threads, 4x with 4 threads" do you think striped gets, which workload
scales best, and does rw beat striped on lookup-only? On mixed?

## H3. Oversubscription (8 threads on 4 logical CPUs)
**Experiment:** the 8-thread points in the scaling runs.
**Background:** with more threads than logical CPUs, Windows switches threads on and off the CPUs (every few
milliseconds or when a thread waits). If a thread is switched out *while holding a lock*, every thread that needs
that lock must wait until it gets a CPU again.
**Guiding question:** going from 4 to 8 threads, what happens to throughput for coarse, and for striped, and why
might the effect differ between them?

## H4. Dataset size (10,000 vs 100,000 vs 1,000,000 keys)
**Experiment:** throughput of the mixed workload at each table size.
**Background:** rough memory used: about 0.5 MB at 10k keys, 5 MB at 100k, 50 MB at 1M. Your L3 cache is about
4 MB, L2 is 512 KB per core. When the table fits in cache, each lookup is fast; when it doesn't, most lookups have to
wait for main memory (around 100 ns). Note that a larger table also spreads threads over more buckets.
**Guiding question:** how does throughput change as the table grows past the cache size, and does the gap between
coarse and striped get bigger or smaller with size?

## H5. Tail latency (p50 vs p99)
**Experiment:** every 8th operation is timed; p50 = the median time, p99 = the time that 99% of operations beat.
**Background:** most operations take about the same short time, but an operation that has to wait for a lock (or
whose thread gets switched out) can take far longer. The p99 is very sensitive to those rare waits.
**Guiding question:** as threads increase, what happens to p99 for coarse compared with striped, and do you expect
p50 and p99 to move together or apart?

## H6. Number of lock stripes (1, 4, 16, 64, 256, 1024, 4096)
**Experiment:** mixed workload, 4 threads, 100k keys; only the number of locks changes.
**Background:** with 1 stripe the striped table is basically the coarse table. More stripes = smaller chance two
threads pick the same lock. But with only 4 threads, the chance of a collision is already small at some point, and
each stripe uses a 64-byte line, so very many stripes take more cache space.
**Guiding question:** how quickly does throughput rise as stripes are added, and at roughly what stripe count do you
think adding more stops helping?

## H7. False sharing
**(a) Counters experiment:** each thread adds 1 to its *own* counter millions of times. Three layouts: packed (all
counters next to each other, so in one 64-byte line), padded (each counter on its own line), shared (all threads
use one counter). "atomic" mode uses a locked CPU instruction; "plain" mode is a normal add.
**(b) Inside the table:** spin (each lock on its own 64-byte line) vs spin_packed (4 locks share one line), small
table (10k keys) so the locks are hit often.
**Background:** see "false sharing" above. Note the threads in (a) never touch each other's counter. Also think about
the SMT detail: two threads on the *same* core share one L1 cache, so a line doesn't have to travel between them.
**Guiding question:** (a) how do you expect packed to compare with padded, and with shared, as threads go from 1 to
4? (b) do you expect packing the locks to hurt, and is the effect bigger or smaller than in (a)?

## H8. Global size counter
**Experiment:** spin (each stripe keeps its own count of keys) vs spin_global (one shared atomic counter that every
successful insert/erase updates), on insert, erase-heavy and mixed.
**Background:** the stripes rarely conflict, but in spin_global every write also updates the *same* variable, so that
one cache line bounces between all cores on every insert/erase (true sharing, not false sharing). Reads (`find`)
don't touch the counter.
**Guiding question:** which workload do you expect to be hurt most by the global counter, which least, and how does
the effect change with more threads?

## H9. Thread placement
**Experiment:** coarse and striped, mixed workload, 2 and 4 threads, with three placements: spread (thread 0 on core
0, thread 1 on core 1, then the SMT siblings), compact (both threads on the two SMT halves of core 0), none
(Windows chooses).
**Background:** two threads on one core share its execution units (they compete for them) but also share its L1/L2
cache (lock and data lines don't have to travel). Two threads on different cores each get a full core but must pass
cache lines through coherence.
**Guiding question:** for 2 threads, do you expect spread or compact to be faster, and do you expect the answer to
be the same for coarse (lots of lock passing) and striped (little lock passing)?
