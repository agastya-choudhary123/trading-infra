# Project 2: lock-free execution path

A multi-threaded signal → risk check → execution pipeline with no locks.
Signal threads generate orders, risk threads check them with atomic
operations, and a single execution thread applies fills to positions. The
stages are connected by bounded lock-free MPMC queues.

## Results

Apple M4 (4 P-cores + 6 E-cores), macOS 15, clang 17, `-O3 -march=native`.
The timer resolution is about 42 ns. Full output is in
[RESULTS.txt](RESULTS.txt).

**Contended position updates**: N threads updating one position, 200K ops
per thread:

| threads | mutex ns/op | lock-free ns/op | speedup |
|---|---|---|---|
| 1 | 4.5 | 4.4 | 1.0x |
| 2 | 52.2 | 4.6 | 11.3x |
| 4 | 14.7 | 7.6 | 1.9x |
| 8 | 20.8 | 17.9 | 1.2x |

The biggest difference is at 2 threads, where a mutex starts paying wake-up
costs. By 8 threads, both versions are mostly limited by cache lines bouncing
between cores.

**Full pipeline** (8 signal → 4 risk → 1 execution thread):

| | p50 | p90 | p99 |
|---|---|---|---|
| paced at 10K orders/s, 8s/4r/1e | 958 ns | 2.2 ms | 7.9 ms |
| paced at 10K orders/s, 4s/2r/1e | 667 ns | 2.5 µs | 3.2 ms |

Unthrottled, the pipeline handles 3.1M orders/s end to end. The median is
under a microsecond, but p99 isn't. On macOS the tail comes from the scheduler
preempting busy-spinning threads, since there's no way to isolate cores. It
should improve on Linux with `isolcpus`, but I haven't tested that.

**Correctness**:

- ThreadSanitizer reports no races in the single-thread, contended, and
  invariant runs, with no suppressions.
- The invariant test sends 2M orders through the pipeline and checks two
  things: every order is either rejected or executed, and every position's
  final quantity equals the sum of its fills (256 instruments).

## Design

- **`portfolio.h`**: `AtomicPosition` packs `{quantity, avg_price}` into a
  single 16-byte `std::atomic`, which is lock-free on arm64 (LSE) and x86
  (`cmpxchg16b`). A static assert checks this. Updates use a CAS loop with
  bounded exponential backoff. Reads are a single load, so quantity and price
  can't tear. Prices are fixed-point `int64`. `MutexPosition` is the baseline.
- **`mpmc_queue.h`**: Vyukov's bounded MPMC queue, with a sequence number
  per slot and CAS on the cursors.
- **`lock_free_execution.cpp`**: the pipeline. Risk checks cover order
  size, notional, and gross exposure. The comment at the top of the file
  lists the guarantees (G1–G5). The risk aggregate is optimistic, which comes
  with doing it lock-free.

What made the biggest difference:

1. Using one 16-byte CAS for the whole position instead of a version counter.
2. Putting MPMC queues between stages, so producers and consumers only share
   the slot they claim.
3. Backing off on CAS failure, so the 8-thread case doesn't collapse.
4. Spinning, then yielding after 1K empty polls when there are more threads
   than cores.
5. On macOS, running spinning threads at `QOS_CLASS_USER_INTERACTIVE` keeps
   them on P-cores.

## Build and run

```sh
make            # normal and TSan builds
./run_bench.sh  # all benchmarks, invariants, and the TSan run
```

```sh
./build/lock_free_execution --bench single        # mutex vs. lock-free, uncontended
./build/lock_free_execution --bench contended     # 1–8 threads on one position
./build/lock_free_execution --bench concurrent    # pipeline, paced and unthrottled
./build/lock_free_execution --test invariants     # 2M-order invariant check
./build/lock_free_execution_tsan --test invariants --orders 30000
```
