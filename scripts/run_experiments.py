"""Run the A4 experiment matrix with build/bench(.exe) and build/false_sharing(.exe).

Every run appends one CSV row to data/raw/bench.csv or data/raw/false_sharing.csv. The script is resumable:
points already in the CSV are skipped, so you can stop it (Ctrl+C) and start it again.

    python scripts/run_experiments.py --stages all
    python scripts/run_experiments.py --stages scaling --reps 3 --seconds 0.5
    python scripts/run_experiments.py --dry-run            (print the commands only)

Stages:
  scaling      coarse / striped / rw  x  lookup, insert, erase_heavy, mixed  x  threads 1,2,4,8  x  keys 1e4,1e5,1e6
  stripes      lock-stripe count sweep (1..4096) for striped (std::mutex) and spin, mixed, 4 threads, 1e5 keys
  fs_table     false sharing inside the table: padded vs packed stripe locks (spin vs spin_packed)
  counter      per-stripe counts vs one shared atomic size counter (spin vs spin_global)
  fs_counters  false_sharing.exe: packed vs padded vs shared counters
  pinning      thread placement: spread vs compact vs none (SMT siblings vs separate cores)
  rwinit       reader-writer locks used cold vs warmed up first (rw vs rw_warm), insert-only, 4 and 8 threads
"""
import argparse
import csv
import os
import platform
import random
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
BENCH = os.path.join(ROOT, "build", "bench" + EXE)
FS = os.path.join(ROOT, "build", "false_sharing" + EXE)
ALL = ["scaling", "stripes", "fs_table", "counter", "fs_counters", "pinning", "rwinit"]


def bench_points(stage, a):
    pts = []
    if stage == "scaling":
        for impl in ["coarse", "striped", "rw"]:
            for wl in ["lookup", "insert", "erase_heavy", "mixed"]:
                for t in a.threads:
                    for k in a.keys:
                        pts.append(dict(impl=impl, workload=wl, threads=t, keys=k, stripes=256, pin="spread"))
    elif stage == "stripes":
        for impl in ["striped", "spin"]:
            for s in [1, 4, 16, 64, 256, 1024, 4096]:
                pts.append(dict(impl=impl, workload="mixed", threads=4, keys=100000, stripes=s, pin="spread"))
    elif stage == "fs_table":
        for impl in ["spin", "spin_packed"]:
            for wl in ["lookup", "mixed"]:
                for t in [1, 2, 4]:
                    for s in [16, 64]:
                        pts.append(dict(impl=impl, workload=wl, threads=t, keys=10000, stripes=s, pin="spread"))
    elif stage == "counter":
        for impl in ["spin", "spin_global"]:
            for wl in ["insert", "erase_heavy", "mixed"]:
                for t in [1, 2, 4]:
                    pts.append(dict(impl=impl, workload=wl, threads=t, keys=100000, stripes=256, pin="spread"))
    elif stage == "rwinit":
        for impl in ["rw", "rw_warm", "striped"]:
            for t in [4, 8]:
                for k in [10000, 100000]:
                    pts.append(dict(impl=impl, workload="insert", threads=t, keys=k, stripes=256, pin="spread"))
    elif stage == "pinning":
        for impl in ["coarse", "striped"]:
            for t in [2, 4]:
                for pin in ["spread", "compact", "none"]:
                    pts.append(dict(impl=impl, workload="mixed", threads=t, keys=100000, stripes=256, pin=pin))
    return pts


def fs_points(a):
    pts = []
    for layout in ["packed", "padded", "shared"]:
        for mode in ["atomic", "plain"]:
            if layout == "shared" and mode == "plain":
                continue  # would lose updates; not a meaningful comparison
            for t in [1, 2, 4]:
                pts.append(dict(layout=layout, mode=mode, threads=t, pin="spread"))
    return pts


def key_bench(d):
    # bench.exe reports stripes=1 for coarse, so normalise here (otherwise coarse points are re-run on every resume)
    stripes = "1" if d["impl"] == "coarse" else str(d["stripes"])
    return (d["label"], d["impl"], d["workload"], str(d["keys"]), str(d["threads"]), stripes, d["pin"], str(d["rep"]))


def key_fs(d):
    return (d["layout"], d["mode"], str(d["threads"]), d["pin"], str(d["rep"]))


def load_done(path, keyf):
    done = set()
    if os.path.exists(path):
        with open(path, newline="") as f:
            for row in csv.DictReader(f):
                done.add(keyf(row))
    return done


TIMEOUT_LOG = None


def run_cmd(cmd, dry, timeout=60):
    if dry:
        print(" ".join(cmd))
        return None
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        # A run that never finishes is a result too (e.g. a deadlock); record it and move on.
        print(f"  !! TIMEOUT after {timeout} s (killed): {' '.join(cmd[1:])}", file=sys.stderr)
        if TIMEOUT_LOG:
            with open(TIMEOUT_LOG, "a") as f:
                f.write(time.strftime("%Y-%m-%dT%H:%M:%S") + "," + " ".join(cmd[1:]) + "\n")
        return None
    if p.returncode != 0:
        print(f"  !! exit {p.returncode}: {p.stderr.strip()[:300]}", file=sys.stderr)
    return p.stdout.strip()


def ensure_header(path, exe, dry):
    if dry or os.path.exists(path):
        return
    hdr = subprocess.run([exe, "--header"], capture_output=True, text=True).stdout.strip()
    with open(path, "w", newline="") as f:
        f.write(hdr + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stages", default="all", help="comma list or 'all': " + ",".join(ALL))
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--seconds", type=float, default=0.5, help="measured seconds per bench run")
    ap.add_argument("--threads", default="1,2,4,8")
    ap.add_argument("--keys", default="10000,100000,1000000")
    ap.add_argument("--fs-iters", type=int, default=10000000, help="increments per thread in false_sharing")
    ap.add_argument("--out-dir", default=os.path.join(ROOT, "data", "raw"))
    ap.add_argument("--seed", type=int, default=2026)
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    a.threads = [int(x) for x in a.threads.split(",")]
    a.keys = [int(x) for x in a.keys.split(",")]
    stages = ALL if a.stages == "all" else a.stages.split(",")
    for exe in (BENCH, FS):
        if not os.path.exists(exe) and not a.dry_run:
            sys.exit(f"missing {exe}: build first (scripts\\build.ps1)")
    os.makedirs(a.out_dir, exist_ok=True)
    bench_csv = os.path.join(a.out_dir, "bench.csv")
    fs_csv = os.path.join(a.out_dir, "false_sharing.csv")
    ensure_header(bench_csv, BENCH, a.dry_run)
    ensure_header(fs_csv, FS, a.dry_run)
    global TIMEOUT_LOG
    TIMEOUT_LOG = os.path.join(a.out_dir, "timeouts.txt")
    done_b = load_done(bench_csv, key_bench)
    done_f = load_done(fs_csv, key_fs)

    rng = random.Random(a.seed)
    jobs = []
    for rep in range(1, a.reps + 1):
        batch = []
        for st in stages:
            if st == "fs_counters":
                for p in fs_points(a):
                    batch.append(("fs", dict(p, rep=rep)))
            elif st in ALL:
                for p in bench_points(st, a):
                    batch.append(("bench", dict(p, rep=rep, label=st)))
            else:
                sys.exit(f"unknown stage {st}")
        rng.shuffle(batch)  # randomize order within each repetition (decorrelates thermal/background drift)
        jobs += batch

    todo = [j for j in jobs if (key_bench(j[1]) not in done_b if j[0] == "bench" else key_fs(j[1]) not in done_f)]
    print(f"{len(jobs)} runs in matrix, {len(jobs) - len(todo)} already done, {len(todo)} to run")
    # config record (for the report)
    if not a.dry_run:
        with open(os.path.join(a.out_dir, "run_config.txt"), "a") as f:
            f.write(f"{time.strftime('%Y-%m-%dT%H:%M:%S')} stages={stages} reps={a.reps} seconds={a.seconds} "
                    f"threads={a.threads} keys={a.keys} fs_iters={a.fs_iters} seed={a.seed} "
                    f"python={platform.python_version()} os={platform.platform()}\n")
    t_start = time.time()
    for i, (kind, p) in enumerate(todo, 1):
        if kind == "bench":
            cmd = [BENCH, "--label", p["label"], "--impl", p["impl"], "--workload", p["workload"],
                   "--keys", str(p["keys"]), "--threads", str(p["threads"]), "--stripes", str(p["stripes"]),
                   "--pin", p["pin"], "--rep", str(p["rep"]), "--seconds", str(a.seconds)]
            out_csv = bench_csv
        else:
            cmd = [FS, "--layout", p["layout"], "--mode", p["mode"], "--threads", str(p["threads"]),
                   "--pin", p["pin"], "--rep", str(p["rep"]), "--iters", str(a.fs_iters)]
            out_csv = fs_csv
        line = run_cmd(cmd, a.dry_run, timeout=max(60, 30 * a.seconds))
        if line:
            with open(out_csv, "a", newline="") as f:
                f.write(line + "\n")
        if not a.dry_run and (i % 10 == 0 or i == len(todo)):
            el = time.time() - t_start
            print(f"  {i}/{len(todo)} done, {el / 60:.1f} min elapsed, ~{el / i * (len(todo) - i) / 60:.1f} min left")
    print("finished")


if __name__ == "__main__":
    main()
