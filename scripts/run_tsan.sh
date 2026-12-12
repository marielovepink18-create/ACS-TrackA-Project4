#!/usr/bin/env bash
# ThreadSanitizer checks. Needs Linux or WSL with g++ (MinGW on Windows has no TSan).
# Usage (repo root):  bash scripts/run_tsan.sh
set -u
mkdir -p build data/tsan
g++ -O1 -g -std=c++17 -pthread -fsanitize=thread tests/stress.cpp -o build/stress_tsan
g++ -O1 -g -std=c++17 -pthread -fsanitize=thread tests/tsan_buggy.cpp -o build/tsan_buggy
{ echo "# $(date -Is) $(uname -srm) $(g++ --version | head -1) nproc=$(nproc)"
  A4_SKIP_BUGGY=1 ./build/stress_tsan --threads 4 --iters 20000 --seeds 2; echo "exit=$?"; } > data/tsan/stress_tsan.log 2>&1
{ echo "# $(date -Is) negative control, a race report is EXPECTED"
  ./build/tsan_buggy; echo "exit=$?"; } > data/tsan/buggy_tsan.log 2>&1
echo "stress under TSan: $(grep -c 'WARNING: ThreadSanitizer' data/tsan/stress_tsan.log) race reports (want 0)"
echo "buggy under TSan:  $(grep -c 'WARNING: ThreadSanitizer' data/tsan/buggy_tsan.log) race reports (want >= 1)"
