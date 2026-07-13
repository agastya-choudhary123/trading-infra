#!/bin/bash
# Reproduce all Project 2 benchmarks + validation. Usage: ./run_bench.sh
set -euo pipefail
cd "$(dirname "$0")"
make

echo "--- 1. Single-threaded: mutex vs lock-free ---"
./build/lock_free_execution --bench single
echo
echo "--- 2. Contended updates (1-8 threads, one position) ---"
./build/lock_free_execution --bench contended
echo
echo "--- 3. Pipeline stress (paced 10K/s + unthrottled) ---"
./build/lock_free_execution --bench concurrent
echo
echo "--- 4. Invariant tests (2M orders) ---"
./build/lock_free_execution --test invariants
echo
echo "--- 5. ThreadSanitizer (races -> nonzero exit) ---"
./build/lock_free_execution_tsan --test invariants --orders 30000
echo "TSan clean."
