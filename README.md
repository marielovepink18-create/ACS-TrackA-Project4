# Concurrent Hash Table and Memory Coherence (ECSE 4320/6320, Track A Project A4)

A chained hash table with integer keys and fixed-size (16-byte) values, built with interchangeable synchronization
strategies, then stress-tested and benchmarked to relate performance to contention, cache coherence and false sharing.

| Variant (`--impl`) | Synchronization |
|---|---|
| `coarse` | **baseline**: one global `std::mutex` protects the whole table |
| `striped` | lock striping: 256 `std::mutex` stripes, stripe `s` protects buckets `b % 256 == s`; each stripe on its own 64-byte cache line |
| `rw` | lock striping with `std::shared_mutex` (reader-writer): `find` takes the stripe in shared mode |
| `spin` | lock striping with a 4-byte test-and-test-and-set spinlock, padded to 64 B per stripe |
| `spin_packed` | same, but stripes packed (16 B each, 4 per cache line) -> false-sharing experiment |
| `spin_global` | `spin` + one shared `std::atomic` size counter -> coherence hot-spot experiment |
| `rw_warm` | `rw`, but every lock is used once by one thread before the run (works around a MinGW problem, REPORT 3.3) |

API: `insert(key, value)`, `find(key, &value)`, `erase(key)`, `size()`. Invariants, lock ordering and memory-safety
assumptions are documented at the top of [`src/hashtable.hpp`](src/hashtable.hpp) and in REPORT.md section 1.

## What I actually ran (my results)

- **Machine:** HP Laptop 17z-cp000, AMD Athlon Gold 3150U (2 cores / 4 threads), about 10 GB RAM, Windows 11 Home 22631,
  on AC power, HP Recommended power plan. Details in `data/env/environment.txt`.
- **Compiler:** CLion 2026.2.3 bundled MinGW g++ 15.2.0. The fully static link failed with this toolchain, so
  `build.ps1` used `-static-libgcc -static-libstdc++` (+ `libwinpthread-1.dll` copied into `build\`); see `data/env/compiler.txt`.
- **Profile:** 3 repetitions per point, 0.5 s measured per run, run order shuffled within each repetition, 739 bench runs
  + 45 false-sharing runs. Each run is killed after 60 s if it hangs (`data/raw/timeouts.txt`, 11 runs).
- **Commands (PowerShell, in the repo folder):**
  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1
  powershell -ExecutionPolicy Bypass -File scripts\capture_env.ps1
  .\build\stress.exe --iters 50000 --seeds 2
  python scripts\run_experiments.py --stages all      # interrupted once, then resumed (it skips finished points)
  python -X utf8 scripts\analyze_plots.py
  ```
- **Stress test:** all variants passed (`data/env/stress_first_run_transcribed.txt`); the "rw, cold locks" suite added later
  hangs on MinGW (see REPORT section 3.3).
- **Race detection:** ThreadSanitizer is not available for MinGW. The TSan logs in `data/tsan/` come from a Linux run of the same code.
- **Background:** Defender real-time protection off; Chrome, CLion and the Claude app were open during the runs.

## One-time setup (Windows)

1. **Python 3.10+** with `pip install -r requirements.txt` (same as earlier projects).
2. **Compiler:** nothing to install if CLion is installed. `scripts\build.ps1` finds CLion's bundled MinGW `g++.exe`
   automatically. If it can't, pass the path: `-Gpp "C:\Program Files\JetBrains\CLion 2025.x\bin\mingw\bin\g++.exe"`.
3. Plug in the laptop, close browsers/games/sync clients, and don't use the PC while it runs.

## Run everything (about 20-30 min on a 2-core laptop, < 5 MB of data)

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1          # compile (writes data\env\compiler.txt)
powershell -ExecutionPolicy Bypass -File scripts\capture_env.ps1    # machine description
.\build\stress.exe                                                    # correctness tests: must end with "RESULT: ALL PASSED"
.\build\stress.exe --threads 8 --iters 400000 --seeds 10 | Tee-Object data\env\stress_8threads.txt
# ---- commit HYPOTHESES.md before this line ----
python scripts\run_experiments.py --stages all
python -X utf8 scripts\analyze_plots.py
```

`run_experiments.py` is resumable: if it is interrupted, run the same command again and it continues. Use
`--dry-run` to see the commands, `--stages scaling,stripes` to run a subset, `--reps`/`--seconds` to change the effort.

One benchmark point by hand (prints one CSV row; `--header` prints the column names):
```powershell
.\build\bench.exe --header
.\build\bench.exe --impl striped --workload mixed --keys 100000 --threads 4 --seconds 1
.\build\false_sharing.exe --layout packed --mode atomic --threads 4
```

## Experiments

| Stage | What it varies | Figure |
|---|---|---|
| `scaling` | coarse / striped / rw x 4 workloads x threads 1,2,4,8 x keys 10^4,10^5,10^6 | `01_*`, `02_speedup`, `03_dataset_size`, `04_tail_latency` |
| `stripes` | number of lock stripes 1..4096 (mixed, 4 threads) | `05_stripe_sweep` |
| `fs_counters` | per-thread counters packed vs padded vs one shared counter | `06_false_sharing_counters` |
| `fs_table` | padded vs packed stripe locks inside the table | `07_false_sharing_table` |
| `counter` | per-stripe size counts vs one global atomic counter | `08_global_counter` |
| `pinning` | thread placement: separate cores first vs SMT siblings first vs OS default | `09_pinning` |
| `rwinit` | reader-writer locks used cold vs warmed first (insert-only) | `10_rw_lock_init` |

Workloads: `lookup` = 100% find (50% hit rate), `insert` = fill an empty table with N new keys,
`erase_heavy` = 50% erase / 50% insert (table size stays near N), `mixed` = 70% find / 15% insert / 15% erase.
Keys are drawn uniformly from 0..2N-1; the table is prefilled with the N even keys (untimed).

## Correctness checks

- `tests/stress.cpp`: (1) single-thread random ops vs `std::unordered_map`; (2) multi-thread, each thread owns a
  disjoint key subset with its own reference map; final table must equal the union exactly; (3) multi-thread on 64
  hot keys: values must always match their key (no torn values) and final size must equal prefill + inserts - erases;
  (4) a deliberately broken variant (`BuggyCountHT`) must be caught.
- Every benchmark run re-checks values on each successful find and walks the final table (bucket placement,
  value consistency, size conservation). The `errors` column in `data/raw/bench.csv` must be 0.
- ThreadSanitizer: `bash scripts/run_tsan.sh` (Linux or WSL). Logs in `data/tsan/`.

## Repository layout

| Path | Content |
|---|---|
| `src/hashtable.hpp` | all table variants, locks, invariants |
| `src/platform.hpp` | thread pinning (Windows/Linux), cycle counter |
| `src/bench.cpp`, `src/false_sharing.cpp` | benchmark drivers (one CSV row per run) |
| `tests/stress.cpp`, `tests/tsan_buggy.cpp` | stress tests; TSan negative control |
| `scripts/build.ps1`, `capture_env.ps1` | build with CLion's MinGW; environment capture |
| `scripts/run_experiments.py`, `analyze_plots.py` | experiment matrix runner; tables + plots |
| `scripts/run_tsan.sh` | ThreadSanitizer run (Linux/WSL) |
| `data/raw/`, `data/processed/`, `plots/` | measurements, summaries, figures |
| `HYPOTHESES.md` | my pre-experiment predictions |
| `REPORT.md` | the report, including the AI-use note |
| `docs/STUDENT_CHECKLIST.md` | what to check by hand |
