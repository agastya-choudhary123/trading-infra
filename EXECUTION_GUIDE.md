# Execution Guide: Which Project First & How to Ship

## TL;DR

**Do Project 1 (Market Data Feed) first.** It's cleaner scope, easier to measure, and showcases systems optimization clearly.

Then do Project 2 (Lock-Free Execution) if you want to show concurrency chops.

Both together = hiring gold. Either one shipped credibly = strong portfolio piece.

---

## Project 1 vs Project 2: Trade-offs

| Factor | Project 1 (Market Data) | Project 2 (Lock-Free) |
|--------|-----------|-----------|
| **Scope clarity** | Very clear (wire → book) | More nuanced (correctness + perf) |
| **Measurement** | Easy (nanosecond latency) | Harder (need contention profiles) |
| **Dependencies** | Just OS/kernel, maybe public API | Needs solid C++ concurrency knowledge |
| **Time to MVP** | 20-25 hours | 23-25 hours |
| **Hiring appeal** | "Can optimize the full stack" | "Can write lock-free code correctly" |
| **Risk of failure** | Low (baseline always works) | Medium (concurrency bugs creep in) |

**Recommendation: Do Project 1 first (faster feedback loop), then Project 2 if you have momentum.**

---

## Week-by-Week Execution Plan (Aggressive)

### Week 1: Project 1 (Market Data Feed)

**Goal: Get to "sub-10 microsecond latency" by end of week.**

- **Day 1-2:** M1-M3 (baseline ingestion + measurement)
  - WebSocket consumer from Alpaca/Polygon
  - Latency measurement harness
  - Baseline benchmark (should be 50-100 μs)

- **Day 3:** M4-M5 (io_uring + memory pools)
  - Implement io_uring async RX
  - Pre-allocated pools, zero-copy parsing
  - Benchmark (target: <20 μs)

- **Day 4:** M6-M7 (lock-free ringbuffer + CPU tuning)
  - Lock-free single-producer ring buffer
  - CPU affinity + isolated core
  - Benchmark (target: <5 μs)

- **Day 5:** M8-M9 (profiling + documentation)
  - `perf record` bottleneck analysis
  - Final benchmarks
  - Clean up code + write README

**Deliverable:** Working binary + benchmark results showing 10-50x speedup over baseline.

### Week 2: Project 2 (Lock-Free Execution) [Optional but Recommended]

**Goal: Ship lock-free portfolio with atomic order execution.**

- **Day 1-2:** M1-M4 (baseline + atomic Position)
  - Portfolio data structures
  - Risk checks
  - Lock-free atomic updates
  - Benchmark vs mutex (should be 10x faster)

- **Day 3:** M5-M7 (lock-free queue + stress test)
  - MPMC lock-free queue
  - Concurrent stress test (8 signal, 4 risk, 1 exec thread)
  - Measure throughput + latency

- **Day 4:** M8-M9 (validation + documentation)
  - ThreadSanitizer run (zero races)
  - Invariant testing
  - Document guarantees

**Deliverable:** Working binary + benchmark showing >10K ops/sec with <1 μs P99 latency.

---

## Setup & Build System (Both Projects)

### Prerequisites
```bash
# Ubuntu/Debian
sudo apt-get install build-essential cmake libboost-all-dev linux-tools-generic

# macOS (if possible, but targeting Linux)
brew install cmake boost
```

### CMake Template (For Both)

**CMakeLists.txt:**
```cmake
cmake_minimum_required(VERSION 3.16)
project(TradingPerf)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -march=native -fno-omit-frame-pointer")

add_executable(market_data_feed 
  src/market_data_consumer.cpp 
  src/io_uring_rx.cpp 
  src/benchmark.cpp
)

add_executable(lock_free_execution 
  src/portfolio.cpp 
  src/risk_engine.cpp 
  src/execution_engine.cpp 
  src/benchmark_concurrent.cpp
)

target_link_libraries(market_data_feed pthread)
target_link_libraries(lock_free_execution pthread)
```

### Build & Run
```bash
cd trading-perf/project1
mkdir -p build && cd build
cmake ..
cmake --build . --config Release
./market_data_feed --benchmark
```

---

## Benchmarking Best Practices

### Warmup & Stability
```cpp
// Run 1M iterations to warmup CPU cache & scheduler
for (int i = 0; i < 1000000; i++) {
  dummy_work();
}

// Then measure 1M iterations
vector<uint64_t> latencies;
for (int i = 0; i < 1000000; i++) {
  uint64_t t_start = rdtsc();  // or clock_gettime()
  work_to_measure();
  uint64_t t_end = rdtsc();
  latencies.push_back(t_end - t_start);
}

// Report percentiles
sort(latencies.begin(), latencies.end());
p50 = latencies[500000];
p99 = latencies[990000];
p999 = latencies[999000];
```

### Disable CPU Throttling
```bash
# Disable CPU idle states (prevents C-state latency spikes)
echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo

# Disable transparent hugepages (can cause jitter)
echo never | sudo tee /sys/kernel/mm/transparent_hugepage/enabled

# Pin process to isolated core
taskset -c 3 ./market_data_feed --benchmark
```

### Use `perf` for Validation
```bash
# Record CPU cycles, cache misses, context switches
perf record -e cycles,cache-misses,context-switches ./market_data_feed

# Report
perf report
```

---

## How to Validate You've Succeeded

### Project 1: Market Data Feed
- [ ] Baseline: >50 μs latency
- [ ] After optimization: <10 μs (target) or <50 μs (conservative)
- [ ] Throughput: >1000 msgs/sec without drops
- [ ] Perf report shows no obvious hotspots after optimization
- [ ] Code is clean, builds with `-Wall -Werror`

### Project 2: Lock-Free Execution
- [ ] Mutex version: 500-2000 ns per update
- [ ] Lock-free version: <100 ns per update
- [ ] Concurrent throughput: >10K ops/sec
- [ ] ThreadSanitizer: 0 data races
- [ ] Invariant tests pass

### Portfolio Impact
- [ ] Both projects have working binaries
- [ ] Both have before/after benchmarks (numbers that prove optimization)
- [ ] Code is readable, commented, safe (no UB)
- [ ] README explains what systems techniques were used and why they mattered

---

## Red Flags to Avoid

❌ **Don't ship without measurements.** "It's faster" means nothing. Show numbers.

❌ **Don't ignore ThreadSanitizer.** If TSan complains, fix it. Lock-free bugs are silent and deadly.

❌ **Don't over-optimize.** If you've hit target latency, stop. Document what moved the needle.

❌ **Don't use unrealistic hardware assumptions.** Measure on commodity Linux box (not stripped-down HFT rig).

❌ **Don't skip documentation.** Hiring managers want to see: what did you optimize, how, and why did it matter?

---

## Shipping Checklist

### For Each Project, Before "Done":
- [ ] Code compiles with `-O3 -march=native`
- [ ] Benchmark binary runs and produces latency percentiles
- [ ] `perf` profile is included (showing where time goes)
- [ ] ThreadSanitizer clean (for Project 2)
- [ ] README explains:
  - What the system does
  - What systems optimizations were applied
  - Before/after latency or throughput numbers
  - How to reproduce results
- [ ] Commit message references which milestones shipped

### Final Artifact
```
trading-perf/
├── project1/
│   ├── src/
│   ├── build/market_data_feed (executable)
│   ├── RESULTS.txt (before/after benchmarks)
│   ├── README.md (what you did + how to run)
│   └── CMakeLists.txt
├── project2/
│   ├── src/
│   ├── build/lock_free_execution (executable)
│   ├── RESULTS.txt (throughput + latency)
│   ├── README.md (what you did + how to run)
│   └── CMakeLists.txt
└── EXECUTION_GUIDE.md (this file)
```

This folder is your portfolio piece. Show it to hiring managers.

---

## When You're Done

1. **Write a short case study** (1 page): "We shipped lock-free execution handling 10K ops/sec with <1 μs P99 latency by using atomic CAS loops and optimistic versioning. Here's the before/after."

2. **Push to GitHub** (optional but smart): Shows you can version control and ship real code.

3. **Mention in interviews:** "I built a market data feed consumer that processes quotes in <10 microseconds using io_uring and lock-free data structures. Here's the benchmark data."

That's hiring gold.
