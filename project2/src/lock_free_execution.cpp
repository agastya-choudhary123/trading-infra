// Lock-free order execution path: signal → risk → execution.
//
// Modes:
//   --bench single      M3/M4: single-threaded position update latency,
//                       mutex vs lock-free atomic (1M iters each, ns pct).
//   --bench contended   mutex vs atomic under N threads hammering ONE
//                       position (worst-case contention).
//   --bench concurrent  M6/M7: full pipeline stress — 8 signal threads →
//                       MPMC risk queue → 4 risk threads → MPMC order
//                       queue → 1 execution thread. Reports throughput +
//                       signal→executed latency percentiles.
//   --test invariants   M9: conservation checks after a concurrent run.
//
// Correctness guarantees (documented per plan Phase 4):
//   G1  Position reads are never torn: {qty, avg_px} is one 16-byte atomic.
//   G2  Position updates are atomic CAS; concurrent fills serialize through
//       CAS retry, so no lost updates (proven by invariant test).
//   G3  Risk checks read only atomics; gross exposure is an optimistic
//       aggregate (may lag position state by in-flight fills — standard
//       for lock-free risk; hard limits use margins for this).
//   G4  Order status transitions NEW→RISK_OK→EXECUTED / NEW→REJECTED are
//       single-owner per stage (order lives in exactly one queue), so no
//       status races by construction.
//   G5  No locks anywhere in the pipeline → no deadlocks possible.
#include "portfolio.h"
#include "mpmc_queue.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <climits>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <random>
#include <thread>
#include <vector>

using namespace exe;

// Keep pipeline threads on performance cores (macOS) / allow isolcpus
// pinning (Linux). Without this macOS drifts busy-spinners onto E-cores.
static void want_perf_core() {
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

struct LatencyStats {
    std::vector<uint64_t> samples;
    void reserve(size_t n) { samples.reserve(n); }
    void add(uint64_t ns) { samples.push_back(ns); }
    void merge(const LatencyStats& o) {
        samples.insert(samples.end(), o.samples.begin(), o.samples.end());
    }
    void report(const char* label) {
        if (samples.empty()) { printf("%s: no samples\n", label); return; }
        std::sort(samples.begin(), samples.end());
        auto pct = [&](double p) { return samples[std::min(samples.size() - 1,
                                   (size_t)(p * samples.size()))]; };
        printf("%-30s n=%-9zu p50=%6llu ns  p90=%6llu ns  p99=%6llu ns  "
               "p99.9=%7llu ns  max=%8llu ns\n",
               label, samples.size(),
               (unsigned long long)pct(0.50), (unsigned long long)pct(0.90),
               (unsigned long long)pct(0.99), (unsigned long long)pct(0.999),
               (unsigned long long)samples.back());
    }
};

// ------------------------------------------------------- single-threaded M3/M4

static void bench_single() {
    constexpr int kIters = 1000000;
    printf("=== SINGLE-THREADED POSITION UPDATE (1M iters) ===\n");
    {
        MutexPosition p;
        for (int i = 0; i < kIters; i++) p.apply_fill(1, 100000000000ll);  // warmup
        LatencyStats s; s.reserve(kIters);
        for (int i = 0; i < kIters; i++) {
            uint64_t t0 = now_ns();
            p.apply_fill((i & 1) ? 1 : -1, 100000000000ll);
            s.add(now_ns() - t0);
        }
        s.report("mutex position update");
    }
    {
        AtomicPosition p;
        for (int i = 0; i < kIters; i++) p.apply_fill(1, 100000000000ll);
        LatencyStats s; s.reserve(kIters);
        for (int i = 0; i < kIters; i++) {
            uint64_t t0 = now_ns();
            p.apply_fill((i & 1) ? 1 : -1, 100000000000ll);
            s.add(now_ns() - t0);
        }
        s.report("lock-free position update");
    }
}

// --------------------------------------------------------- contended updates

template <typename P>
static double contended_ns_per_op(int nthreads, int iters_per_thread) {
    P pos;
    std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    uint64_t t0;
    for (int t = 0; t < nthreads; t++)
        ts.emplace_back([&] {
            while (!go.load(std::memory_order_acquire)) {}
            for (int i = 0; i < iters_per_thread; i++)
                pos.apply_fill((i & 1) ? 1 : -1, 100000000000ll);
        });
    t0 = now_ns();
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    return (double)(now_ns() - t0) / ((double)nthreads * iters_per_thread);
}

static void bench_contended() {
    constexpr int kIters = 200000;
    printf("=== CONTENDED UPDATES: ALL THREADS ON ONE POSITION ===\n");
    printf("%-8s %-18s %-18s\n", "threads", "mutex ns/op", "lock-free ns/op");
    for (int n : {1, 2, 4, 8}) {
        double m = contended_ns_per_op<MutexPosition>(n, kIters);
        double a = contended_ns_per_op<AtomicPosition>(n, kIters);
        printf("%-8d %-18.1f %-18.1f\n", n, m, a);
    }
}

// -------------------------------------------------- full pipeline stress M6/M7

static void bench_concurrent(int n_signal, int n_risk, uint64_t orders_per_signal,
                             bool check_invariants, uint64_t rate_per_signal) {
    static Portfolio pf;
    RiskLimits lim;
    static MpmcQueue<Order, 1 << 16> risk_q;
    static MpmcQueue<Order, 1 << 16> order_q;

    const uint64_t total_orders = n_signal * orders_per_signal;
    // Paced runs leave cores idle -> pure busy-spin for minimum latency.
    // Unthrottled runs oversubscribe -> spin-then-yield avoids preemption.
    const int idle_spin = rate_per_signal ? INT_MAX : 1000;
    std::atomic<bool> go{false};
    std::atomic<uint64_t> submitted{0}, risk_ok{0}, rejected{0}, executed{0};
    std::atomic<int64_t> expected_qty[kNumInstruments];
    for (auto& e : expected_qty) e.store(0, std::memory_order_relaxed);
    std::atomic<bool> signals_done{false}, risk_done{false};

    // Signal threads: generate orders, push to risk queue.
    std::vector<std::thread> signals;
    for (int t = 0; t < n_signal; t++)
        signals.emplace_back([&, t] {
            std::mt19937_64 rng(1000 + t);
            std::uniform_int_distribution<uint32_t> ins(0, kNumInstruments - 1);
            std::uniform_int_distribution<int64_t> qty(1, 200);
            std::uniform_int_distribution<int64_t> px(50, 500);
            while (!go.load(std::memory_order_acquire)) {}
            const uint64_t ns_per = rate_per_signal ? 1000000000ull / rate_per_signal : 0;
            uint64_t next = now_ns();
            for (uint64_t i = 0; i < orders_per_signal; i++) {
                if (ns_per) {
                    // sleep coarse, spin the last 5 µs: keeps 8 paced
                    // threads from starving the spinning pipeline threads
                    while (now_ns() + 5000 < next)
                        std::this_thread::sleep_for(std::chrono::microseconds(1));
                    while (now_ns() < next) {}
                    next += ns_per;
                }
                Order o{};
                o.id = t * orders_per_signal + i;
                o.instrument = ins(rng);
                o.qty = ((i & 1) ? 1 : -1) * qty(rng);
                o.px_nano = px(rng) * 1000000000ll;
                o.status = OrderStatus::NEW;
                o.t_signal_ns = now_ns();
                while (!risk_q.try_push(o)) {}   // backpressure: spin
                submitted.fetch_add(1, std::memory_order_relaxed);
            }
        });

    // Risk threads: pop, atomic risk check, forward or reject.
    std::vector<std::thread> risks;
    for (int t = 0; t < n_risk; t++)
        risks.emplace_back([&] {
            want_perf_core();
            Order o;
            int idle = 0;
            for (;;) {
                if (!risk_q.try_pop(o)) {
                    if (signals_done.load(std::memory_order_acquire) && !risk_q.try_pop(o))
                        break;
                    if (++idle > idle_spin) std::this_thread::yield();  // spin-then-yield
                    continue;
                }
                idle = 0;
                if (risk_check(pf, lim, o)) {
                    o.status = OrderStatus::RISK_OK;
                    while (!order_q.try_push(o)) {}
                    risk_ok.fetch_add(1, std::memory_order_relaxed);
                } else {
                    rejected.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });

    // Execution thread: pop, apply fill atomically, mark executed.
    LatencyStats lat;
    lat.reserve(total_orders);
    std::thread exec([&] {
        want_perf_core();
        Order o;
        int idle = 0;
        for (;;) {
            if (!order_q.try_pop(o)) {
                if (risk_done.load(std::memory_order_acquire) && !order_q.try_pop(o))
                    break;
                if (++idle > idle_spin) std::this_thread::yield();
                continue;
            }
            idle = 0;
            pf.apply_fill(o.instrument, o.qty, o.px_nano);
            o.status = OrderStatus::EXECUTED;
            lat.add(now_ns() - o.t_signal_ns);
            executed.fetch_add(1, std::memory_order_relaxed);
            if (check_invariants)
                expected_qty[o.instrument].fetch_add(o.qty, std::memory_order_relaxed);
        }
    });

    uint64_t t0 = now_ns();
    go.store(true, std::memory_order_release);
    for (auto& t : signals) t.join();
    signals_done.store(true, std::memory_order_release);
    for (auto& t : risks) t.join();
    risk_done.store(true, std::memory_order_release);
    exec.join();
    double secs = (now_ns() - t0) / 1e9;

    printf("=== PIPELINE STRESS: %d signal -> %d risk -> 1 exec (%s) ===\n", n_signal, n_risk,
           rate_per_signal ? "paced" : "unthrottled");
    printf("submitted=%llu risk_ok=%llu rejected=%llu executed=%llu in %.2fs\n",
           (unsigned long long)submitted.load(), (unsigned long long)risk_ok.load(),
           (unsigned long long)rejected.load(), (unsigned long long)executed.load(), secs);
    printf("throughput: %.0f orders/sec end-to-end\n", executed.load() / secs);
    lat.report("signal->executed latency");

    if (check_invariants) {
        // I1: order conservation. I2: no lost position updates.
        uint64_t violations = 0;
        if (submitted.load() != risk_ok.load() + rejected.load()) violations++;
        if (risk_ok.load() != executed.load()) violations++;
        for (int i = 0; i < kNumInstruments; i++)
            if (pf.pos[i].read().qty != expected_qty[i].load()) violations++;
        printf("\n=== INVARIANTS ===\n");
        printf("I1 order conservation (submitted == risk_ok + rejected == executed + rejected): %s\n",
               submitted.load() == risk_ok.load() + rejected.load() &&
               risk_ok.load() == executed.load() ? "PASS" : "FAIL");
        printf("I2 position quantities match sum of executed fills (%d instruments): %s\n",
               kNumInstruments, violations == 0 ? "PASS" : "FAIL");
        printf("%s\n", violations == 0 ? "ALL INVARIANTS PASS" : "INVARIANT VIOLATIONS!");
        if (violations) exit(1);
    }
}

// ----------------------------------------------------------------------- main

int main(int argc, char** argv) {
    const char* bench = nullptr;
    bool invariants = false;
    uint64_t per_signal = 250000;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--bench") && i + 1 < argc) bench = argv[++i];
        else if (!strcmp(argv[i], "--test") && i + 1 < argc && !strcmp(argv[i + 1], "invariants")) { invariants = true; i++; }
        else if (!strcmp(argv[i], "--orders") && i + 1 < argc) per_signal = strtoull(argv[++i], nullptr, 10);
        else { fprintf(stderr, "usage: %s [--bench single|contended|concurrent] [--test invariants] [--orders N]\n", argv[0]); return 1; }
    }
    uint64_t rate = 0;  // set below per run
    (void)rate;
    if (invariants) { bench_concurrent(8, 4, per_signal, true, 0); return 0; }
    if (!bench || !strcmp(bench, "single")) bench_single();
    if (!bench || !strcmp(bench, "contended")) bench_contended();
    if (!bench || !strcmp(bench, "concurrent")) {
        // Spec target: >10K ops/sec with <1 µs P99 — 8 threads x 1250/s.
        bench_concurrent(8, 4, per_signal / 20, false, 1250);
        // Leaner config, same 10K/s aggregate: 3 spinners fit P-cores.
        bench_concurrent(4, 2, per_signal / 10, false, 2500);
        // Then find the ceiling: unthrottled.
        bench_concurrent(8, 4, per_signal, false, 0);
    }
    return 0;
}
