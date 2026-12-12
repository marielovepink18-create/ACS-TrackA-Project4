# Your checklist

The assignment says you must be able to understand, validate and explain everything you submit.
Do these yourself; they also give you the "independently tested" content for the AI-use note.

## Order
1. Build (`scripts\build.ps1`), capture environment, run `build\stress.exe` (must say ALL PASSED).
2. Fill in `HYPOTHESES.md` and **git commit it before any measurement**.
3. `python scripts\run_experiments.py --stages all` (about 20-30 min, don't use the PC meanwhile).
4. `python -X utf8 scripts\analyze_plots.py`, then fill in REPORT.md from `data/processed/tables.md` and `plots/`.
5. Push to GitHub (raw + processed data, plots, scripts; `build/` is git-ignored).

## Validate by hand (pick at least 3, mention them in the report)
- Run one point by hand, e.g. `.\build\bench.exe --impl coarse --workload mixed --keys 100000 --threads 2 --seconds 1`,
  and compare with the same point in `data/raw/bench.csv`.
- Check that `errors` is 0 in every row of `data/raw/bench.csv` and `find_hit_rate` is about 0.50.
- Open Task Manager (Performance > CPU, "logical processors" view) during an 8-thread run: are all 4 logical CPUs busy?
- Edit `tests/stress.cpp` to use `BuggyCountHT` in a normal suite and confirm it fails; then put it back.
- Check `data/env/environment.txt` "Logical processor -> physical core": are CPU 0 and 1 the same core? (the
  "spread" pinning assumes so).
- Re-run one point after a reboot and report the difference.

## Questions you should be able to answer
1. Why can throughput with one global mutex go DOWN when you add threads?
2. What is a cache line, and why do two counters in the same line slow each other down even though no data is shared?
3. Why does the stripe count stop mattering after some point?
4. Why might a reader-writer lock be no faster (or slower) than a plain mutex for short critical sections?
5. State Amdahl's Law. What serial fraction does your coarse result imply?
6. Why can't the table deadlock? What would change if `insert` had to resize the table?
7. Why is it safe to `delete` a node in `erase` without hazard pointers?
8. Why does a spinlock behave badly when there are more threads than CPUs?
