# Pre-experiment hypotheses


Machine: `<<CPU, cores/threads, RAM from data/env/environment.txt>>`

Variants measured: **coarse** (one global `std::mutex`), **striped** (256 `std::mutex` stripes, each on its own cache
line), **rw** (256 `std::shared_mutex` stripes; find takes the lock in shared/reader mode). Extra variants for the
focused experiments: **spin** (striped spinlocks, padded), **spin_packed** (same but 4 stripes share one cache line),
**spin_global** (spin + one shared atomic size counter).

## H1. Thread scaling, coarse lock (threads 1, 2, 4, 8; all four workloads)
What happens to coarse-lock throughput as threads go from 1 to 2 to 4? Does it go up, stay flat, or go down? Why?
- I expect throughput to stay about the same or decrease as more threads are added because only one thread can access the table at a time. Additional threads will spend more time waiting for the global lock, increasing contention.

## H2. Thread scaling, striped and reader-writer locks
How do striped and rw scale compared with coarse? Which workload scales best, which worst?
Does rw beat striped on lookup-only? On mixed 70/30?
- I expect striped locks to scale better than coarse locks because multiple threads can access different buckets simultaneously. Lookup-only should scale the best, while insert-only and erase-heavy may scale less; rw should perform better than striped on lookup-only because multiple readers can access the same lock together.

## H3. Oversubscription (8 threads on a 4-thread CPU)
What happens when there are more threads than logical CPUs?
- I expect throughput to decrease or stay nearly the same when increasing from 4 to 8 threads because the CPU only has 4 logical CPUs. Coarse locks may suffer more because threads can be switched out while holding the global lock..

## H4. Dataset size (10^4, 10^5, 10^6 keys)
How does throughput change as the table grows from fitting in cache to not fitting? Does the size change which
variant wins?
- I expect throughput to decrease as the dataset grows because the larger table eventually exceeds cache capacity and requires slower RAM access. Striped locks should maintain an advantage over coarse locks because they allow multiple threads to work on separate buckets.

## H5. Tail latency (p50 vs p99)
How do p99 latencies of coarse vs striped change as threads increase?
- I expect p99 latency to increase significantly for coarse locks as more threads compete for the same lock. Striped locks should have lower p99 latency because fewer threads need to wait for the same lock.

## H6. Number of lock stripes (1, 4, 16, 64, 256, 1024, 4096; mixed, 4 threads)
With 1 stripe, striped is basically coarse. Where do you expect throughput to stop improving, and why?
- I expect throughput to increase as the number of stripes grows because there will be fewer lock conflicts between threads. Eventually, performance should level off around 256 stripes because additional locks will provide little benefit with only 4 threads.

## H7. False sharing
(a) Per-thread counters, packed in one cache line vs each padded to 64 bytes vs one shared counter (1, 2, 4 threads):
- I expect padded counters to perform the best because each thread gets its own cache line, preventing false sharing. Packed counters should perform worse as threads increase because their cache lines constantly move between cores, while a shared counter should perform the worst due to direct contention.

(b) Padded vs packed stripe locks inside the hash table (spin vs spin_packed, 10k keys):
- I expect padded spinlocks to perform better because each lock has its own cache line. Packed locks may experience false sharing when different threads access separate locks on the same cache line.

## H8. Global size counter (per-stripe counts vs one shared atomic counter; insert, erase-heavy, mixed)
- I expect the global atomic counter to hurt insert-heavy and erase-heavy workloads the most because every operation updates the same shared variable. Lookup-only should be affected the least because lookups do not update the counter.

## H9. Thread placement (spread = separate physical cores first, compact = two SMT threads of one core first)
For 2 threads, which placement is faster, and does it matter more for coarse or striped?
- I expect spreading two threads across separate physical cores to be faster because each thread gets its own execution resources. This difference may be more noticeable with coarse locks because the shared lock must frequently move between cores, while striped locks reduce lock contention..
