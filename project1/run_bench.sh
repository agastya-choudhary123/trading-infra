#!/bin/bash
# Reproduce all Project 1 benchmarks. Usage: ./run_bench.sh
set -euo pipefail
cd "$(dirname "$0")"
make

echo "--- 1. Processing microbenchmark (no network) ---"
./build/market_data_feed --bench proc

echo
echo "--- 2. Baseline: text feed @ 100K msgs/sec ---"
./build/market_data_feed --mode baseline --port 9901 &
sleep 0.5
./build/feed_generator --text --rate 100000 --count 500000 --port 9901
wait

echo
echo "--- 3. Optimized: binary feed @ 100K msgs/sec ---"
./build/market_data_feed --mode optimized --port 9902 &
sleep 0.5
./build/feed_generator --binary --rate 100000 --count 500000 --port 9902
wait

echo
echo "--- 4. Optimized: unthrottled throughput test (1M msgs) ---"
./build/market_data_feed --mode optimized --port 9903 &
sleep 0.5
time ./build/feed_generator --binary --rate 0 --count 1000000 --port 9903
wait
