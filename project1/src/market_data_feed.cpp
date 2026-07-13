// Market data feed consumer: UDP → parse → order book, with a latency
// harness reporting nanosecond percentiles.
//
// Modes:
//   --mode baseline   blocking recv, text parsing (std::string, strtok-style),
//                     std::map order book, per-message heap allocation.
//   --mode optimized  nonblocking busy-poll recv, zero-copy binary parse,
//                     flat array order book, lock-free SPSC ring buffer
//                     handing off to a book thread, threads pinned via
//                     QoS / affinity hints.
//   --bench proc      no network: in-memory parse+book-update microbenchmark
//                     (1M iterations each path), isolates processing cost.
//
// Latency reported two ways in network mode:
//   proc   = recv return → book updated (what we control in userspace)
//   e2e    = sender timestamp → book updated (wire-to-book, includes
//            kernel + socket queueing; sender is same host/clock)
#include "protocol.h"
#include "order_book.h"
#include "ring_buffer.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/thread_policy.h>
#endif

using namespace md;

// ---------------------------------------------------------------- utilities

static void pin_thread(int tag) {
#ifdef __APPLE__
    // macOS has no hard CPU pinning; affinity tags hint the scheduler to
    // keep threads with different tags on different L2 domains, and
    // USER_INTERACTIVE QoS keeps us on performance cores.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    thread_affinity_policy_data_t policy = { tag };
    thread_policy_set(mach_thread_self(), THREAD_AFFINITY_POLICY,
                      (thread_policy_t)&policy, THREAD_AFFINITY_POLICY_COUNT);
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(tag, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
#endif
}

struct LatencyStats {
    std::vector<uint64_t> samples;
    void reserve(size_t n) { samples.reserve(n); }
    void add(uint64_t ns) { samples.push_back(ns); }
    void report(const char* label) {
        if (samples.empty()) { printf("%s: no samples\n", label); return; }
        std::sort(samples.begin(), samples.end());
        auto pct = [&](double p) { return samples[std::min(samples.size() - 1,
                                   (size_t)(p * samples.size()))]; };
        printf("%-28s n=%-8zu p50=%6llu ns  p90=%6llu ns  p99=%6llu ns  "
               "p99.9=%7llu ns  max=%8llu ns\n",
               label, samples.size(),
               (unsigned long long)pct(0.50), (unsigned long long)pct(0.90),
               (unsigned long long)pct(0.99), (unsigned long long)pct(0.999),
               (unsigned long long)samples.back());
    }
};

static int open_udp(int port, bool nonblock, int rcvbuf) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (rcvbuf) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); exit(1); }
    if (nonblock) fcntl(fd, F_SETFL, O_NONBLOCK);
    return fd;
}

// ------------------------------------------------------------- baseline path

// Text parse the way a first-cut implementation does it: split into
// std::strings (heap allocations), convert with stoll/stoul.
static bool parse_text(const char* buf, size_t len, BinaryQuote& out, std::string& symbol) {
    std::string line(buf, len);                    // copy #1
    std::istringstream ss(line);                   // copy #2 + stream setup
    std::string field;
    std::vector<std::string> fields;               // per-field allocations
    while (std::getline(ss, field, '|')) fields.push_back(field);
    if (fields.size() != 9 || fields[0] != "Q") return false;
    out.seq        = std::stoull(fields[1]);
    out.send_ts_ns = std::stoull(fields[2]);
    out.asset_class = (uint8_t)std::max(0,
        asset_class_from_name(fields[3].data(), (int)fields[3].size()));
    symbol         = fields[3] + ":" + fields[4];   // class-qualified key
    out.bid_px_nano = std::stoll(fields[5]);
    out.bid_sz      = (uint32_t)std::stoul(fields[6]);
    out.ask_px_nano = std::stoll(fields[7]);
    out.ask_sz      = (uint32_t)std::stoul(fields[8]);
    return true;
}

static void run_baseline(int port, uint64_t expect) {
    int fd = open_udp(port, /*nonblock=*/false, /*rcvbuf=*/4 << 20);
    MapOrderBook book;
    LatencyStats proc, e2e;
    proc.reserve(expect); e2e.reserve(expect);
    char buf[512];
    uint64_t received = 0, dropped_parse = 0;
    fprintf(stderr, "baseline consumer listening on udp:%d\n", port);

    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) continue;
        uint64_t t0 = now_ns();
        BinaryQuote q; std::string sym;
        if (!parse_text(buf, (size_t)n, q, sym)) { dropped_parse++; continue; }
        if (q.seq == 0) break;  // end-of-stream
        book.update(sym, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
        uint64_t t1 = now_ns();
        proc.add(t1 - t0);
        e2e.add(t1 - q.send_ts_ns);
        received++;
    }
    close(fd);
    printf("\n=== BASELINE (blocking recv, text parse, std::map book) ===\n");
    printf("received=%llu parse_errors=%llu book_updates=%llu\n",
           (unsigned long long)received, (unsigned long long)dropped_parse,
           (unsigned long long)book.total_updates());
    proc.report("baseline proc (parse+book)");
    e2e.report("baseline e2e (wire→book)");
}

// ------------------------------------------------------------ optimized path

// RX thread busy-polls the socket and pushes fixed-size messages into the
// SPSC ring; book thread pops and updates the flat book. No allocation,
// no locks, no syscalls other than recv itself.
static void run_optimized(int port, uint64_t expect) {
    static SpscRing<BinaryQuote, 1 << 16> ring;  // static: too big for stack
    std::atomic<bool> done{false};
    std::atomic<uint64_t> rx_count{0}, ring_drops{0};

    std::thread rx([&] {
        pin_thread(1);
        int fd = open_udp(port, /*nonblock=*/true, /*rcvbuf=*/8 << 20);
        fprintf(stderr, "optimized consumer listening on udp:%d\n", port);
        BinaryQuote q;
        for (;;) {
            ssize_t n = recv(fd, &q, sizeof(q), 0);   // zero-copy: recv straight into POD
            if (n != sizeof(q)) continue;              // EWOULDBLOCK → spin
            q.rx_ts_ns = now_ns();
            while (!ring.try_push(q)) { ring_drops++; break; }
            rx_count.fetch_add(1, std::memory_order_relaxed);
            if (q.seq == 0) break;
        }
        close(fd);
        done.store(true, std::memory_order_release);
    });

    LatencyStats proc, e2e;
    proc.reserve(expect); e2e.reserve(expect);
    ArrayOrderBook book;
    pin_thread(2);

    for (;;) {
        const BinaryQuote* q = ring.front();
        if (!q) {
            if (done.load(std::memory_order_acquire) && !ring.front()) break;
            continue;  // busy-wait; no sleep syscalls in hot loop
        }
        if (q->seq == 0) { ring.pop(); break; }
        book.update(q->instrument_id, q->bid_px_nano, q->bid_sz,
                    q->ask_px_nano, q->ask_sz, q->seq);
        uint64_t t1 = now_ns();
        proc.add(t1 - q->rx_ts_ns);       // rx→book (includes ring handoff)
        e2e.add(t1 - q->send_ts_ns);      // wire→book
        ring.pop();
    }
    rx.join();

    printf("\n=== OPTIMIZED (busy-poll recv, zero-copy binary, SPSC ring, array book) ===\n");
    printf("received=%llu ring_drops=%llu book_updates=%llu\n",
           (unsigned long long)rx_count.load(), (unsigned long long)ring_drops.load(),
           (unsigned long long)book.total_updates());
    proc.report("optimized proc (rx→book)");
    e2e.report("optimized e2e (wire→book)");
}

// ----------------------------------------------------------------- live mode

// Consume a real feed (from feed_bridge.py) on the optimized path and print
// the multi-asset book every few seconds. Runs for --expect seconds.
static void run_live(int port, uint64_t duration_s) {
    int fd = open_udp(port, /*nonblock=*/true, /*rcvbuf=*/8 << 20);
    fprintf(stderr, "live consumer on udp:%d for %llus\n", port, (unsigned long long)duration_s);
    ArrayOrderBook book;
    struct Meta { char symbol[9]; uint8_t cls; bool seen; uint64_t rx_ts; };
    static Meta meta[kMaxInstruments] = {};
    LatencyStats proc;
    proc.reserve(1 << 20);

    uint64_t t_end = now_ns() + duration_s * 1000000000ull;
    uint64_t next_print = now_ns() + 3000000000ull;
    uint64_t received = 0;
    BinaryQuote q;

    while (now_ns() < t_end) {
        ssize_t n = recv(fd, &q, sizeof(q), 0);
        if (n == sizeof(q) && q.seq != 0) {
            uint64_t t0 = now_ns();
            book.update(q.instrument_id, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
            proc.add(now_ns() - t0);
            Meta& m = meta[q.instrument_id & (kMaxInstruments - 1)];
            memcpy(m.symbol, q.symbol, 8);
            m.symbol[8] = 0;
            m.cls = q.asset_class;
            m.seen = true;
            m.rx_ts = t0;
            received++;
        }
        if (now_ns() >= next_print) {
            next_print += 3000000000ull;
            printf("\n--- book @ +%llus (%llu updates) ---\n",
                   (unsigned long long)((now_ns() - (t_end - duration_s * 1000000000ull)) / 1000000000ull),
                   (unsigned long long)received);
            for (int i = 0; i < kMaxInstruments; i++) {
                if (!meta[i].seen) continue;
                const Level& l = book.get(i);
                printf("  %-7s %-8s bid %14.6f x %-8u ask %14.6f x %-8u (%llu upd)\n",
                       asset_class_name(meta[i].cls), meta[i].symbol,
                       l.bid_px_nano / 1e9, l.bid_sz, l.ask_px_nano / 1e9, l.ask_sz,
                       (unsigned long long)l.update_count);
            }
            fflush(stdout);
        }
    }
    close(fd);
    printf("\nlive session done: %llu updates across instruments\n", (unsigned long long)received);
    proc.report("live book update");
}

// ------------------------------------------------------------- io_uring path

#ifdef __linux__
#include <liburing.h>

// io_uring RX: a pool of pre-allocated buffers with recv SQEs kept in
// flight; completions are drained without extra syscalls (peek), stamped,
// and handed to the book thread over the same SPSC ring. Eliminates the
// per-message recv() syscall of the busy-poll path.
static void run_uring(int port, uint64_t expect) {
    static SpscRing<BinaryQuote, 1 << 16> ring;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> rx_count{0}, ring_drops{0};

    std::thread rx([&] {
        pin_thread(1);
        int fd = open_udp(port, /*nonblock=*/false, /*rcvbuf=*/8 << 20);

        constexpr int kInflight = 64;
        static BinaryQuote bufs[kInflight];
        struct io_uring uring;
        if (io_uring_queue_init(256, &uring, 0) < 0) { perror("io_uring_queue_init"); exit(1); }

        auto submit_recv = [&](int idx) {
            struct io_uring_sqe* sqe = io_uring_get_sqe(&uring);
            io_uring_prep_recv(sqe, fd, &bufs[idx], sizeof(BinaryQuote), 0);
            io_uring_sqe_set_data64(sqe, (uint64_t)idx);
        };
        for (int i = 0; i < kInflight; i++) submit_recv(i);
        io_uring_submit(&uring);
        fprintf(stderr, "io_uring consumer listening on udp:%d\n", port);

        bool stop = false;
        struct io_uring_cqe* cqes[kInflight];
        while (!stop) {
            // Drain every ready completion in one pass, then refill all
            // consumed slots with a single submit: amortizes syscalls
            // across the batch instead of paying two per message.
            unsigned n = io_uring_peek_batch_cqe(&uring, cqes, kInflight);
            if (n == 0) {
                if (io_uring_wait_cqe(&uring, &cqes[0]) != 0) continue;
                n = io_uring_peek_batch_cqe(&uring, cqes, kInflight);
                if (n == 0) continue;
            }
            uint64_t rx_ts = now_ns();
            for (unsigned i = 0; i < n; i++) {
                int idx = (int)io_uring_cqe_get_data64(cqes[i]);
                if (cqes[i]->res == (int)sizeof(BinaryQuote)) {
                    BinaryQuote q = bufs[idx];
                    q.rx_ts_ns = rx_ts;
                    if (!ring.try_push(q)) ring_drops++;
                    rx_count.fetch_add(1, std::memory_order_relaxed);
                    if (q.seq == 0) stop = true;
                }
                submit_recv(idx);
            }
            io_uring_cq_advance(&uring, n);
            io_uring_submit(&uring);
        }
        io_uring_queue_exit(&uring);
        close(fd);
        done.store(true, std::memory_order_release);
    });

    LatencyStats proc, e2e;
    proc.reserve(expect); e2e.reserve(expect);
    ArrayOrderBook book;
    pin_thread(2);

    for (;;) {
        const BinaryQuote* q = ring.front();
        if (!q) {
            if (done.load(std::memory_order_acquire) && !ring.front()) break;
            continue;
        }
        if (q->seq == 0) { ring.pop(); break; }
        book.update(q->instrument_id, q->bid_px_nano, q->bid_sz,
                    q->ask_px_nano, q->ask_sz, q->seq);
        uint64_t t1 = now_ns();
        proc.add(t1 - q->rx_ts_ns);
        e2e.add(t1 - q->send_ts_ns);
        ring.pop();
    }
    rx.join();

    printf("\n=== IO_URING (uring RX, zero-copy binary, SPSC ring, array book) ===\n");
    printf("received=%llu ring_drops=%llu book_updates=%llu\n",
           (unsigned long long)rx_count.load(), (unsigned long long)ring_drops.load(),
           (unsigned long long)book.total_updates());
    proc.report("io_uring proc (rx→book)");
    e2e.report("io_uring e2e (wire→book)");
}
#endif // __linux__

// --------------------------------------------- processing-only microbenchmark

// Isolates parse + book-update cost with no network: the M2/M3 harness.
// 1M warmup + 1M measured iterations per path.
static void bench_proc() {
    constexpr int kIters = 1000000;
    // Pre-generate one message stream, both encodings.
    std::vector<BinaryQuote> msgs(kIters);
    std::vector<std::string> texts(kIters);
    srand(42);
    for (int i = 0; i < kIters; i++) {
        BinaryQuote& q = msgs[i];
        q.seq = i + 1;
        q.instrument_id = rand() % kNumSymbols;
        q.asset_class = AC_EQUITY;
        set_symbol(q, symbol_name(q.instrument_id));
        q.bid_px_nano = 100000000000ll + (rand() % 1000) * 1000000ll;
        q.ask_px_nano = q.bid_px_nano + 10000000;
        q.bid_sz = 100 + rand() % 900;
        q.ask_sz = 100 + rand() % 900;
        char buf[256];
        int len = encode_text(q, buf, sizeof(buf));
        texts[i].assign(buf, len);
    }

    pin_thread(1);

    // Baseline: text parse + map book.
    {
        MapOrderBook book;
        BinaryQuote q; std::string sym;
        for (int i = 0; i < kIters; i++)  // warmup
            parse_text(texts[i].data(), texts[i].size(), q, sym);
        LatencyStats s; s.reserve(kIters);
        for (int i = 0; i < kIters; i++) {
            uint64_t t0 = now_ns();
            parse_text(texts[i].data(), texts[i].size(), q, sym);
            book.update(sym, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
            uint64_t t1 = now_ns();
            s.add(t1 - t0);
        }
        printf("\n=== PROCESSING MICROBENCH (1M iters, no network) ===\n");
        s.report("baseline parse+book");
        uint64_t b0 = now_ns();
        for (int i = 0; i < kIters; i++) {
            parse_text(texts[i].data(), texts[i].size(), q, sym);
            book.update(sym, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
        }
        printf("%-28s %.1f ns/op (batched, no timer overhead)\n",
               "baseline mean", (double)(now_ns() - b0) / kIters);
        if (book.total_updates() == 0) printf("!\n");  // keep the work observable
    }

    // Optimized: zero-copy "parse" (already binary) + array book.
    {
        ArrayOrderBook book;
        LatencyStats s; s.reserve(kIters);
        for (int i = 0; i < kIters; i++) {  // warmup
            const BinaryQuote& q = msgs[i];
            book.update(q.instrument_id, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
        }
        for (int i = 0; i < kIters; i++) {
            uint64_t t0 = now_ns();
            const BinaryQuote& q = *reinterpret_cast<const BinaryQuote*>(&msgs[i]);
            book.update(q.instrument_id, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
            uint64_t t1 = now_ns();
            s.add(t1 - t0);
        }
        s.report("optimized parse+book");
        uint64_t b0 = now_ns();
        for (int i = 0; i < kIters; i++) {
            const BinaryQuote& q = msgs[i];
            book.update(q.instrument_id, q.bid_px_nano, q.bid_sz, q.ask_px_nano, q.ask_sz, q.seq);
        }
        printf("%-28s %.2f ns/op (batched, no timer overhead)\n",
               "optimized mean", (double)(now_ns() - b0) / kIters);
        if (book.total_updates() == 0) printf("!\n");
    }
}

// ----------------------------------------------------------------------- main

int main(int argc, char** argv) {
    const char* mode = "optimized";
    int port = 9901;
    uint64_t expect = 1000000;
    bool proc_only = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--bench") && i + 1 < argc && !strcmp(argv[i + 1], "proc")) { proc_only = true; i++; }
        else { fprintf(stderr, "usage: %s [--mode baseline|optimized|uring|live] [--port P] [--expect N] [--bench proc]\n", argv[0]); return 1; }
    }

    if (proc_only) { bench_proc(); return 0; }
    if (!strcmp(mode, "baseline")) run_baseline(port, expect);
    else if (!strcmp(mode, "live")) run_live(port, expect ? expect : 30);
#ifdef __linux__
    else if (!strcmp(mode, "uring")) run_uring(port, expect);
#endif
    else run_optimized(port, expect);
    return 0;
}
