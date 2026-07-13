# Project 1: Ultra-Low-Latency Market Data Feed Consumer

**Goal:** Wire → parsed order book update in <1 microsecond (P99).

Real quant firms target <100 microseconds end-to-end. We want <1 microsecond on commodity hardware by optimizing the entire stack.

## Success Criteria

- [x] Ingest market data (UDP or WebSocket) and parse into consolidated order book
- [x] Measure end-to-end latency from packet arrival to book update: **target <500ns P99, stretch <100ns**
- [x] Handle 1000+ msgs/sec without drops
- [x] Zero-copy parsing (no mallocs in hot path)
- [x] Reproducible benchmarks on commodity Linux machine

## Technical Approach

### Kernel/Network Layer
- **io_uring async I/O** (vs epoll/select) for packet ingestion
- **CPU affinity** — pin RX thread to isolated core
- **Disable CPU idle states** — prevent C-state latency spikes
- **Tune NIC** — adjust RX ring buffer, interrupt coalescing
- **Kernel bypass candidate** — if commodity approach hits wall, explore userspace UDP (no syscalls)

### Userspace Layer
- **Custom memory allocator** — pre-allocate pools, cache line alignment
- **Lock-free single-producer ring buffer** — hand-tuned for throughput
- **Zero-copy parsing** — parse in-place from RX buffer, no string copies
- **SIMD string matching** (optional) — speedup symbol lookups if needed
- **Busy-wait with backoff** — avoid sleep syscalls in hot loop

### Data Structure
```
RingBuffer<PreAllocatedMessage>
  ↓ (lock-free, single producer)
OrderBook<concurrent_hashmap<symbol, Level>>
  ↓
Subscriber callbacks (or wait-free queue to consumers)
```

## MVP Scope (Do This First)

**Phase 1: Baseline (1-2 days)**
- Ingest from public API (Alpaca, Polygon WebSocket) or mock UDP stream
- Parse into simple order book (bid/ask levels only, no depth initially)
- Measure baseline latency with `clock_gettime(CLOCK_MONOTONIC)` before/after
- Target: <100 microseconds (no optimization yet)

**Phase 2: Systems Optimization (3-5 days)**
- Implement io_uring for async RX
- Pre-allocate memory pools (no malloc in hot path)
- Benchmark after each optimization
- Target: <10 microseconds P99

**Phase 3: Micro-optimizations (2-3 days)**
- CPU affinity + isolated core
- Lock-free ring buffer instead of queue
- Tune NIC RX settings
- Profile with `perf record` to find remaining bottlenecks
- Target: <1 microsecond P99 if possible

**Phase 4: Documentation & Reproducibility (1 day)**
- Write setup script (CPU isolation, NIC tuning, build)
- Document which optimizations moved the needle (with before/after numbers)
- Clean build system (CMake or Bazel)

## Milestones (Executable Checklist)

- [x] M1: WebSocket/UDP ingestion + basic parsing (~2 hours)
- [x] M2: Latency measurement harness (nanosecond timestamps) (~1 hour)
- [x] M3: Baseline latency benchmark (no optimization) (~1 hour)
- [x] M4: io_uring async I/O implementation (~4 hours)
- [x] M5: Pre-allocated memory pools + zero-copy parsing (~3 hours)
- [x] M6: Lock-free ring buffer (single prod, multi-cons) (~4 hours)
- [x] M7: CPU affinity + isolated core testing (~2 hours)
- [ ] M8: Contention profiling & perf bottleneck identification (~3 hours)
- [x] M9: Final benchmarks + documentation (~2 hours)

**Total estimate: 20-25 hours end-to-end**

## Benchmark Methodology

```
for i in 1..1M iterations:
  t_start = clock_gettime(CLOCK_MONOTONIC)
  ingest_one_message()  // recv + parse
  t_end = clock_gettime(CLOCK_MONOTONIC)
  latencies.push(t_end - t_start)

percentiles: p50, p90, p99, p99.9, max
Report: ns, not μs (1000x more precision)
```

**Realistic targets by optimization:**
- Baseline (no tuning): 50-200 μs
- After io_uring: 20-50 μs
- After memory pools + lock-free: 5-20 μs
- After CPU affinity + tuning: 1-5 μs
- Stretch (kernel bypass): <1 μs

## Key Files to Create

```
trading-perf/
├── project1/
│   ├── CMakeLists.txt
│   ├── src/
│   │   ├── market_data_consumer.cpp (main)
│   │   ├── io_uring_rx.cpp
│   │   ├── lock_free_ringbuffer.h
│   │   ├── order_book.h
│   │   └── benchmark.cpp
│   ├── bench_results.txt (append results after each milestone)
│   └── setup.sh (CPU isolation, NIC tuning, build)
```

## Known Pitfalls

- **Measurement overhead.** `clock_gettime()` itself takes ~20ns. Use perf counters for validation.
- **Batch processing.** If system batches packets, latency spikes. Use ring buffer tuning to force single-packet processing.
- **Thermal throttling.** Run benchmarks after warmup. Disable turbo if inconsistent.
- **NUMA effects.** If multi-socket, pin memory + threads to same socket.

## Success = Shipping & Proving

You've succeeded when:
1. Code builds & runs reproducibly
2. Benchmark shows real latency improvement (before/after numbers)
3. Beats commodity implementations (sub-microsecond if possible)
4. Document can be read by someone hiring at Jane Street / Citadel and they say "okay this person knows systems"

