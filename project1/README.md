# Project 1: market data feed

A UDP market data consumer that parses quotes and updates a top-of-book
order book. There are two versions of the code path so they can be compared:

- **baseline**: blocking `recv`, a text format parsed with `istringstream`,
  and a `std::map` keyed by symbol string.
- **optimized**: nonblocking busy-poll `recv` straight into a 64-byte POD
  struct (so parsing is just a cast), an SPSC ring between the receive
  thread and the book thread, a flat cache-line-aligned array as the book,
  an 8 MB `SO_RCVBUF`, and thread pinning (strict on Linux, QoS hints on
  macOS).

## Results

Apple M4, macOS 15, clang 17, `-O3 -march=native`. The timer resolution is
about 42 ns, so anything shown as 42 ns is at the resolution floor. All the
numbers are in [RESULTS.txt](RESULTS.txt).

**Parse + book update with no network** (1M iterations):

| | p50 | p99 | batched mean |
|---|---|---|---|
| baseline | 375 ns | 459 ns | 365.6 ns |
| optimized | <42 ns | 42 ns | 1.18 ns |

**Over UDP loopback**, 500K messages at 100K/s. "proc" is the time from
`recv` returning until the book is updated. "e2e" is measured from the
sender's timestamp, so it includes the kernel UDP path:

| | proc p50 | proc p99 | e2e p50 | e2e p99 | drops |
|---|---|---|---|---|---|
| baseline | 750 ns | 917 ns | 10.5 µs | 16.2 µs | 0 |
| optimized | 42 ns | 250 ns | 7.0 µs | 12.0 µs | 0 |

Most of the remaining ~7 µs end-to-end is the macOS kernel's UDP loopback
path. The optimized version's p99.9 (370 µs) comes from the scheduler
preempting the busy-poll threads, because macOS can't isolate cores.

**Unthrottled**, the consumer sustained about 388K msgs/s over 1M messages
with no drops.

### Linux

The Dockerfile builds a Linux version that also has a `--mode uring`
consumer using liburing:

```sh
docker build -t mdfeed . && docker run --rm --security-opt seccomp=unconfined mdfeed
```

In a Docker Desktop VM on the same M4, the first clean run looked like this:

| | proc p50 | proc p99 | e2e p50 | e2e p99 |
|---|---|---|---|---|
| baseline | 583 ns | 959 ns | 8.8 µs | 15.3 µs |
| optimized | 83 ns | 125 ns | 750 ns | 958 ns |
| io_uring | 84 ns | 208 ns | 19.4 µs | 78.8 µs |

Later runs in the VM were much worse because of CFS throttling and VM
scheduling, so these numbers still need a bare-metal Linux run to confirm.
For a single socket with small datagrams, io_uring was slower than plain
busy-poll `recv`. SQPOLL mode hung under Docker Desktop, so I removed it.

## Real data

`feed_bridge/feed_bridge.py` sends real quotes to the consumer in its binary
format:

- crypto from the Coinbase WebSocket
- equities, indices, treasury yields, futures, FX, and a SPY option from
  Yahoo Finance
- an EURUSD 3M forward and a USD 10Y swap, both derived from spot and the
  treasury curve, because free feeds for those don't exist

In a 45-second session, the consumer took in 410 updates across 27
instruments, with a p99 book update time of 167 ns.

```sh
cd feed_bridge && python3 -m venv venv && ./venv/bin/pip install websockets yfinance
../build/market_data_feed --mode live --port 9910 --expect 60 &
./venv/bin/python feed_bridge.py --port 9910 --duration 55
```

## Build and run

```sh
make            # binaries go in build/
./run_bench.sh  # all four benchmarks
```

Running pieces individually:

```sh
./build/market_data_feed --bench proc
./build/market_data_feed --mode optimized --port 9902 &
./build/feed_generator --binary --rate 100000 --count 500000 --port 9902
```

## Files

```
src/protocol.h            wire formats (text and 64-byte binary), timestamps
src/order_book.h          MapOrderBook (baseline) and ArrayOrderBook (optimized)
src/ring_buffer.h         lock-free SPSC ring
src/market_data_feed.cpp  consumer, both paths, latency measurement
src/feed_generator.cpp    synthetic feed
feed_bridge/              real-data bridge
```
