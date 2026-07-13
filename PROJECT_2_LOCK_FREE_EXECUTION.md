# Project 2: Lock-Free Order Execution Path

**Goal:** Atomic signal → risk checks → order placement, optimized for concurrent updates under load.

This is about showing you can handle correctness + performance under concurrency. Real prop shops handle thousands of positions atomically across multiple threads.

## Success Criteria

- [x] Strategy signals concurrent positions/orders (multi-threaded)
- [x] Risk checks run atomically (no torn reads/writes)
- [x] Order placement is atomic (all-or-nothing, or rollback)
- [x] Measure: latency under concurrent load, zero contention in hot path
- [ ] Benchmark: <1 microsecond execution latency (P99) at 10K+ concurrent updates/sec
- [x] Prove: no deadlocks, no race conditions (ThreadSanitizer clean)

## Technical Approach

### Data Structure
```
struct Position {
  atomic<double> quantity;      // lock-free updates
  atomic<double> avg_price;     // lock-free updates
  atomic<int64_t> version;      // optimistic versioning
};

struct Order {
  atomic<OrderStatus> status;
  atomic<double> fill_price;
  atomic<int64_t> fill_qty;
};

struct Portfolio {
  concurrent_hashmap<symbol, Position>  // lock-free reads/writes
  atomic<double> total_exposure;        // aggregate atomic
  atomic<double> max_leverage;          // risk limit
};
```

### Lock-Free Techniques
- **Atomic operations** (CAS, load/store with memory ordering)
- **Optimistic versioning** — read position, check version didn't change, execute
- **Compare-and-swap loops** — retry on contention (exponential backoff)
- **Memory ordering** — `memory_order_acquire` for reads, `memory_order_release` for writes
- **Lock-free queue** — pass orders to execution thread without blocking

### Execution Flow
```
Signal Thread                 Risk Thread              Execution Thread
    |                              |                         |
    +-- atomic read Position ------+                         |
    |   (quantity, price, version) |                         |
    |                              |                         |
    +-- compute new order ---------|                         |
    |                              |                         |
    +----- push to RiskQueue (lock-free) ----+               |
                                             |               |
                                      atomic check:           |
                                      - leverage < max       |
                                      - notional < limit     |
                                      - Greeks OK            |
                                             |               |
                                      +-- push to OrderQueue (lock-free) --+
                                                                           |
                                                              atomic update:
                                                              - set order status
                                                              - update position
                                                              - place with broker
```

## MVP Scope (Do This First)

**Phase 1: Single-Threaded Baseline (1 day)**
- Portfolio class with positions, orders
- Risk checks (leverage, notional, margin)
- Measure latency of: read → check → update cycle
- Target: <100 nanoseconds per cycle

**Phase 2: Lock-Free Data Structures (2 days)**
- Replace mutex-protected Position with atomics
- Implement lock-free queue for orders
- Benchmark vs mutex version (should be 10-100x faster)
- Target: <50 nanoseconds per atomic update

**Phase 3: Concurrent Stress Test (1-2 days)**
- Spin up N signal threads, M risk threads, 1 execution thread
- Each thread hammers position updates, risk checks, order placement
- Measure: latency percentiles, throughput (orders/sec), contention
- Run ThreadSanitizer to catch races
- Target: <1 μs P99 at 10K ops/sec

**Phase 4: Correctness Proofs (1 day)**
- Invariant testing: total portfolio value is always consistent
- Serialization: orders execute in order received (if ordered queue)
- Atomicity: order placement updates position AND order status together
- Document guarantees in comments

## Milestones (Executable Checklist)

- [x] M1: Portfolio + Position data structures (~1 hour)
- [x] M2: Risk checks (leverage, notional, margin) (~2 hours)
- [x] M3: Baseline latency measurement (single-threaded) (~1 hour)
- [x] M4: Lock-free atomic Position (atomic<double> + CAS) (~3 hours)
- [x] M5: Lock-free order queue (MPMC or SPMC) (~4 hours)
- [x] M6: Concurrent stress test harness (N threads hammering) (~3 hours)
- [x] M7: Latency profiling under contention (~2 hours)
- [x] M8: ThreadSanitizer validation (zero races) (~2 hours)
- [x] M9: Correctness invariant tests (~3 hours)
- [x] M10: Documentation + reproducibility (~2 hours)

**Total estimate: 23-25 hours end-to-end**

## Benchmark Methodology

**Single-threaded baseline:**
```
for i in 1..1M iterations:
  t_start = clock_gettime()
  pos.quantity.compare_exchange_strong(old, new)  // atomic update
  t_end = clock_gettime()
  latencies.push(t_end - t_start)
```

**Concurrent stress:**
```
launch 8 signal threads, 4 risk threads, 1 execution thread
each signal thread: 1000 updates/sec for 60 seconds
measure: total throughput, latency percentiles, lock-free queue depth

run 3x, report avg + stddev
```

**Realistic targets by optimization:**
- Mutex-protected baseline: 500-2000 ns
- Atomic operations (no contention): 10-50 ns
- CAS loops (low contention): 100-500 ns
- CAS loops (high contention): 1-10 μs (backoff mitigates)
- Lock-free queue (SPMC): 20-100 ns per push/pop

## Key Files to Create

```
trading-perf/
├── project2/
│   ├── CMakeLists.txt
│   ├── src/
│   │   ├── portfolio.h (Position, Order, Portfolio)
│   │   ├── risk_engine.cpp
│   │   ├── lock_free_queue.h (MPMC queue)
│   │   ├── execution_engine.cpp
│   │   ├── benchmark_single_threaded.cpp
│   │   ├── benchmark_concurrent.cpp
│   │   └── invariant_tests.cpp
│   ├── bench_results.txt
│   └── build.sh
```

## Lock-Free Patterns to Use

**Pattern 1: Atomic scalar updates**
```cpp
struct Position {
  atomic<double> quantity;
  
  // Thread-safe update
  bool update(double new_qty) {
    return quantity.compare_exchange_strong(
      quantity.load(memory_order_acquire),
      new_qty,
      memory_order_release,
      memory_order_acquire
    );
  }
};
```

**Pattern 2: CAS loop for complex updates**
```cpp
bool buy_order(const Order& o) {
  Position& pos = portfolio[o.symbol];
  double old_qty = pos.quantity.load();
  double new_qty = old_qty + o.qty;
  
  while (!pos.quantity.compare_exchange_weak(
    old_qty, new_qty, 
    memory_order_release, memory_order_acquire
  )) {
    new_qty = old_qty + o.qty;  // retry with new old_qty
  }
  return true;
}
```

**Pattern 3: Lock-free queue**
```cpp
// Use Boost.LockFree or write minimal SPMC queue
template<typename T>
struct LockFreeQueue {
  void push(const T& v);     // lock-free, fast
  bool pop(T& v);            // lock-free, fast
  size_t size() const;       // approximate
};
```

## Known Pitfalls

- **ABA problem.** Use versioning or tagged pointers to avoid.
- **False sharing.** Align atomics to cache line boundaries (64 bytes on x86).
- **Memory ordering.** Wrong ordering = data races. Use `memory_order_acq_rel` as default.
- **Backoff strategy.** Exponential backoff on CAS failure reduces contention.
- **ThreadSanitizer false positives.** Lock-free code often triggers TSan; use annotations.

## Success = Shipping & Proving

You've succeeded when:
1. Code compiles, runs, passes ThreadSanitizer
2. Benchmarks show lock-free is 10-100x faster than mutex version
3. Concurrent stress test achieves target throughput + latency
4. Invariants hold under all test cases (no consistency violations)
5. Document reads like "we handle atomic position + order updates at >10K ops/sec, zero contention"

