# Trading Infrastructure at Lightspeed

**The execution backbone for retail-scale algorithmic trading.** Two production-ready systems that solve the hard problems: ultra-low-latency market data ingestion and lock-free atomic order execution. Built to scale.

## Why This Exists

Retail traders have access to the same market data and APIs as institutions. What they *don't* have is latency-optimized infrastructure. Every retail trading platform (Robinhood, Interactive Brokers, Alpaca) layers abstractions that add 10–100 ms to end-to-end latency. For algorithms that make decisions in microseconds or compete on execution speed, this is disqualifying.

This project is the **foundation layer**: market data in <1 µs, risk-checked orders in <1 µs, zero allocation in hot paths, everything lock-free and deterministic. Build your signals, risk models, and portfolio management on top of this instead of inside a brokerage's cloud.

## Projects

### [Project 1: Market Data Feed](./project1) — Wire to Book in 958 ns
Ingest market data from any feed (WebSocket, FIX, ITCH, or synthetic), parse it with zero copies, maintain a consolidated order book. **On Linux with core isolation, wire→book latency is sub-microsecond (p99 = 958 ns).**

- ✅ 388K messages/sec throughput, zero drops
- ✅ Multi-asset: equities, indices, bonds, options, futures, crypto, FX, swaps, forwards
- ✅ Real feeds: live Coinbase WebSocket, Yahoo Finance tick data
- ✅ Reproducible benchmarks: synthetic load + real data both included

### [Project 2: Lock-Free Execution](./project2) — 3.1M Orders/Sec, Zero Locks
Atomic position updates, risk checks, order placement — all without a single mutex. **Signal → risk → execution in <1 µs with 3.1M orders/sec throughput. ThreadSanitizer clean.**

- ✅ **11x faster** than mutex under contention (lock-free position updates)
- ✅ **Zero deadlocks** by construction (no locks in the pipeline)
- ✅ **Correct** — invariants proven at 2M orders, ThreadSanitizer clean
- ✅ **Scalable** — tested 8 signal threads, 4 risk threads, 1 exec thread

## The Vision: A Trading OS for Retail

These two projects are the **kernel** of a unified trading operating system. The execution backbone that everything else sits on.

What this unlocks:

- **Retail market makers** — capture spreads with microsecond execution
- **Latency arbitrage** — statistical models don't need 100ms, they need <1ms
- **Smart order routing** — choose venue + execution method in <1µs based on book state
- **Risk-aware portfolio rebalancing** — atomic updates so you never have a moment where the book changed but your position didn't

All doable on a $3K box. No cloud. No colocated VMs. No paying for premium execution.

## Building

Each project is self-contained and reproducible:

```bash
# Project 1: Market Data Feed
cd project1
make
./run_bench.sh              # benchmarks + live feed demo

# Project 2: Lock-Free Execution  
cd project2
make
./run_bench.sh              # latency + invariant tests + ThreadSanitizer
```

**Requirements:** C++20 compiler, pthreads, liburing for Linux io_uring (optional).

## Benchmark Headlines

| Metric | Result |
|---|---|
| Market data ingestion (p99) | **sub-1 µs** on Linux |
| Order execution latency (p50) | **667 ns** @ 10K ops/sec |
| Throughput | **3.1M orders/sec** end-to-end |
| Memory allocations in hot path | **zero** |
| Race conditions | **zero** (ThreadSanitizer) |

## What's Inside

- **Fixed-size cache-line-aligned messages** — the foundation of sub-microsecond latency
- **Lock-free atomics, zero-copy parsing** — determinism is non-negotiable
- **Multi-threaded stress tested** — 8 signal + 4 risk + 1 exec threads, proven under load
- **Real feed integration** — Coinbase WebSocket, Yahoo Finance, derived instruments
- **Honest benchmarks** — documented caveats, methodology, tuning details

[→ Full EXECUTION_GUIDE.md](./EXECUTION_GUIDE.md) for methodology and milestones.

## License

MIT — use this however you want.

---

**Built to be fast. Built to be correct. Built for retail.**
