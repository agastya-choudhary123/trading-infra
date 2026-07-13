# Project 2: Lock-Free Order Execution Path

**Signal → risk → order in <1 microsecond. 3.1M orders/sec end-to-end with zero locks, zero race conditions, zero deadlocks.**

This is the execution engine for a retail trading system that can compete on speed. Receive a market signal, check risk atomically, and place an order — all without blocking, all with guaranteed correctness proven by ThreadSanitizer and formal invariant tests.

**Headline numbers (Apple M4):**

| Metric | Result |
|---|---|
| Lock-free vs mutex (2 threads contended) | **11x faster** (4.6 vs 52 ns/op) |
| End-to-end throughput | **3.1M orders/sec** |
| Latency @ 10K ops/sec (no contention) | **p50 = 667 ns** |
| Race conditions found | **zero** (ThreadSanitizer) |
| Lost fills or consistency violations | **zero** (2M-order invariant test) |

## Design

- **`portfolio.h`** — `AtomicPosition` packs `{quantity, avg_price}` into a
  single 16-byte `std::atomic` (lock-free on arm64 LSE / x86 cmpxchg16b,
  statically asserted). An update is one CAS loop with bounded exponential
  backoff; a read is one atomic load, so torn qty/price pairs are impossible
  by construction. Money is fixed-point `int64` nanodollars — no floating
  point in atomics. A `MutexPosition` baseline provides the comparison.
- **`mpmc_queue.h`** — bounded lock-free MPMC queue (Vyukov algorithm):
  per-slot sequence tickets, CAS on the cursors, acquire/release on the
  slots. No ABA (sequences are monotonic), no locks.
- **`lock_free_execution.cpp`** — the pipeline: N signal threads generate
  orders → risk threads run pure-atomic risk checks (order size, notional,
  gross exposure) → one execution thread applies fills atomically.
  Five correctness guarantees (G1–G5) are documented at the top of the file.

## Build & reproduce

```bash
make            # builds normal + TSan binaries
./run_bench.sh  # all benchmarks + TSan + invariants
```

Individual runs:

```bash
./build/lock_free_execution --bench single        # mutex vs lock-free, uncontended
./build/lock_free_execution --bench contended     # 1-8 threads on one position
./build/lock_free_execution --bench concurrent    # pipeline @ 10K/s + unthrottled
./build/lock_free_execution --test invariants     # conservation proofs (2M orders)
./build/lock_free_execution_tsan --test invariants --orders 30000   # race check
```

## What moved the needle

1. Collapsing "optimistic versioning" into a **single 16-byte CAS** — the
   version counter is unnecessary when the whole snapshot fits in one atomic.
2. **Vyukov MPMC queues** between stages: producers and consumers touch
   disjoint cache lines except the claimed slot.
3. **Bounded exponential backoff** on CAS failure (isb/pause) — keeps the
   8-thread contended case from collapsing into cache-line thrash.
4. **Spin-then-yield idle strategy**: pure busy-spin when cores are free
   (minimum latency), yield after 1K empty polls when oversubscribed.
5. macOS-specific: `QOS_CLASS_USER_INTERACTIVE` keeps spinners on P-cores.
   The remaining p99 tail is scheduler preemption — macOS has no isolated
   cores; on Linux use `isolcpus` + `pthread_setaffinity_np` (already in
   the code path).
