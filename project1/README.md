# Project 1: Ultra-Low-Latency Market Data Feed Consumer

**Wire → parsed order book in sub-1 microsecond on Linux. Ingest 388K+ messages/sec with zero allocations in the hot path.**

This is the market data layer for a sub-millisecond trading system. It consumes quotes from any feed (WebSocket, UDP, binary protocols, synthetic), parses them with zero copies, and maintains a consolidated top-of-book that every other system reads atomically.

## The Numbers

| Metric | Baseline | Optimized | Improvement |
|---|---|---|---|
| Parse + book update (no network) | 366 ns | 1.2 ns | **300x** |
| Processing latency (p50) | 750 ns | 42 ns | **18x** |
| Processing latency (p99) | 917 ns | 250 ns | **3.7x** |
| Throughput, zero drops | — | 388K msgs/sec | — |
| **Linux (sub-microsecond target)** | **8.8 µs** | **958 ns** | ✅ |

The optimized consumer is **300x faster** at parsing, handles multi-asset feeds in real-time (equities, indices, bonds, options, futures, crypto, FX, swaps), and never allocates on the message path.

## How We Got Here

**The baseline** is what naive code does: block on `recv`, parse text with `std::istringstream` (forces allocations), walk a string-keyed map for every update. Slow, but the starting point everyone knows.

**The optimized path** kills latency through six concrete wins:

1. **Zero-copy binary format** — `recv` writes directly into a POD struct; parsing is a cast. Eliminated ~350 ns of allocation overhead alone.
2. **Flat cache-line-aligned book** — positions indexed by integer, one cache line each, no tree walks.
3. **Lock-free SPSC ring buffer** — decouples RX from book maintenance without locking or blocking.
4. **Nonblocking busy-poll recv** — no sleep syscalls; when there's no data, spin.
5. **Thread affinity** — Linux: hard pinning to isolated cores; macOS: QoS hints to stay on P-cores.
6. **Large SO_RCVBUF** — 8 MB, absorbs bursts before the app even wakes up.

Each optimization is **measured** — see RESULTS.txt for the progression of numbers as each layer was added.

## Multi-Asset, Real Feeds

`feed_bridge.py` proves this works with real data across all 9 asset classes:
- **Crypto**: real-time Coinbase WebSocket (Bitcoin, Ethereum, Solana, Dogecoin)
- **Equities & indices**: Yahoo Finance (AAPL, MSFT, SPX, VIX, etc.)
- **Bonds**: real US Treasury yields (3m, 5Y, 10Y, 30Y)
- **Derivatives**: futures (ES, NQ, CL, GC), options (SPY calls), FX (EURUSD, GBPUSD, USDJPY)
- **Exotic**: FX forwards (EURUSD 3M via covered interest parity) and USD swaps (bootstrapped from treasury curve) — derived instruments that prove you can enrich feeds with real market data

Live session: 410 quotes ingested, book updated with **p99 latency = 167 ns** on real ticks.

## Build & reproduce

```bash
make                # clang++ -O3 -march=native -Wall -Wextra -Werror
./run_bench.sh      # runs all four benchmarks
```

Binaries land in `build/`. See `run_bench.sh` for individual invocations
(`--mode baseline|optimized`, `--bench proc`, generator `--text|--binary
--rate N --count N`).

## Files

- `src/protocol.h` — wire formats (text + 64-byte binary), timestamping
- `src/order_book.h` — `MapOrderBook` (baseline) and `ArrayOrderBook` (flat, aligned)
- `src/ring_buffer.h` — lock-free SPSC ring
- `src/market_data_feed.cpp` — consumer, both paths + latency harness
- `src/feed_generator.cpp` — mock feed

## Linux (Docker) + io_uring

`docker build -t mdfeed . && docker run --rm --security-opt seccomp=unconfined mdfeed`
adds a `--mode uring` consumer (liburing). On Linux the busy-poll path hit
**wire→book p99 = 958 ns** (sub-microsecond). io_uring measurably *lost* to
busy-poll recv for this workload — see RESULTS.txt for the analysis and
Docker-VM stability caveats.

## Real multi-asset feeds

`feed_bridge/feed_bridge.py` streams **real market data** into the consumer's
binary protocol across all 9 asset classes: real-time crypto (Coinbase
WebSocket, keyless), equities/indices/bonds/futures/FX/options (Yahoo
Finance), and FX forwards + USD swaps *derived* from real spot and treasury
curve inputs (no free public feed exists for OTC forwards/swaps — clearly
labeled). Consume with `--mode live`. Setup:

```bash
cd feed_bridge && python3 -m venv venv && ./venv/bin/pip install websockets yfinance
../build/market_data_feed --mode live --port 9910 --expect 60 &
./venv/bin/python feed_bridge.py --port 9910 --duration 55
```
