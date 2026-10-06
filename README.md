# trading-infra

Low-latency trading infrastructure experiments in C++20.

There are two projects:

- **[project1](project1/)**: a UDP market data consumer that parses quotes
  into an order book. It compares a simple baseline (text parsing,
  `std::map` book) with an optimized version (binary format,
  zero-copy parsing, flat array book, SPSC ring, busy-poll receive).
- **[project2](project2/)**: a lock-free signal → risk → execution pipeline,
  built on 16-byte atomic positions and Vyukov MPMC queues.

## Project 1 results

Measured on an Apple M4 running macOS 15. Full output is in
[project1/RESULTS.txt](project1/RESULTS.txt).

| | baseline | optimized |
|---|---|---|
| Parse + book update, no network (batched mean) | 366 ns | 1.2 ns |
| recv → book updated, p50 / p99 | 750 / 917 ns | 42 / 250 ns |
| Sender → book updated (incl. kernel UDP), p50 | 10.5 µs | 7.0 µs |
| Throughput, unthrottled | | ~388K msgs/s, no drops |

On macOS, most of the remaining end-to-end time is the kernel's UDP loopback
path. In a Linux Docker VM on the same machine, the optimized path measured
750 ns at p50 and 958 ns at p99 from sender to book. That was a single
clean run, though. Later runs in the VM varied a lot, so a bare-metal
Linux run is still needed to confirm it.

## Project 2 results

| | |
|---|---|
| Lock-free vs. mutex, one position | 11.3x faster at 2 threads, 1.9x at 4, 1.2x at 8 |
| Pipeline throughput, unthrottled | 3.1M orders/s |
| Pipeline latency at 10K orders/s | p50 667–958 ns; p99 3–8 ms (macOS scheduler preemption) |
| ThreadSanitizer | no races |
| 2M-order invariant test | every order accounted for, positions match fills |

See [project2/RESULTS.txt](project2/RESULTS.txt).

## Building

```sh
cd project1 && make && ./run_bench.sh
cd project2 && make && ./run_bench.sh
```

You'll need a C++20 compiler. The Linux io_uring variant of project1 builds
inside its Dockerfile.

## License

MIT
