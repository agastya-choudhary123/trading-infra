// Portfolio data structures: mutex-protected baseline and lock-free version.
//
// Lock-free Position packs {quantity, avg_price} into one 16-byte atomic,
// so a position update is a single CAS: readers can never observe a torn
// qty/price pair (the "optimistic versioning" of the plan collapses into
// the CAS itself — if the snapshot changed, the CAS fails and we retry).
// 16-byte atomics are lock-free on arm64 (LSE) and x86-64 (cmpxchg16b);
// statically asserted below.
//
// Money is fixed-point int64 nanodollars; quantities are int64 shares.
// No doubles in atomics: FP atomics can't CAS reliably across NaN/-0.0.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>

namespace exe {

constexpr int kNumInstruments = 256;   // power of two

// ---------------------------------------------------------------- baseline

struct MutexPosition {
    std::mutex mtx;
    int64_t qty = 0;
    int64_t avg_px_nano = 0;

    // Returns resulting notional delta in nanodollars.
    int64_t apply_fill(int64_t fill_qty, int64_t px_nano) {
        std::lock_guard<std::mutex> g(mtx);
        int64_t new_qty = qty + fill_qty;
        if (new_qty != 0) {
            // weighted average entry price on adds; keep on reduces
            if ((qty >= 0) == (fill_qty >= 0))
                avg_px_nano = (avg_px_nano * qty + px_nano * fill_qty) / new_qty;
        } else {
            avg_px_nano = 0;
        }
        int64_t old_qty = qty;
        qty = new_qty;
        // exposure delta: change in absolute position notional (micro-$)
        return (llabs(new_qty) - llabs(old_qty)) * (px_nano / 1000);
    }
    void read(int64_t& q, int64_t& px) {
        std::lock_guard<std::mutex> g(mtx);
        q = qty; px = avg_px_nano;
    }
};

// --------------------------------------------------------------- lock-free

struct PosSnap {
    int64_t qty;
    int64_t avg_px_nano;
    bool operator==(const PosSnap&) const = default;
};

struct alignas(64) AtomicPosition {
    std::atomic<PosSnap> state{PosSnap{0, 0}};
    static_assert(std::atomic<PosSnap>::is_always_lock_free,
                  "need lock-free 16-byte atomics (arm64 LSE / x86 cmpxchg16b)");

    // Lock-free CAS loop with bounded exponential backoff.
    // Returns micro-dollar notional delta (same contract as baseline).
    int64_t apply_fill(int64_t fill_qty, int64_t px_nano) {
        PosSnap cur = state.load(std::memory_order_acquire);
        for (int spin = 1;; spin = spin < 64 ? spin * 2 : 64) {
            PosSnap next;
            next.qty = cur.qty + fill_qty;
            if (next.qty != 0) {
                next.avg_px_nano = ((cur.qty >= 0) == (fill_qty >= 0))
                    ? (cur.avg_px_nano * cur.qty + px_nano * fill_qty) / next.qty
                    : cur.avg_px_nano;
            } else {
                next.avg_px_nano = 0;
            }
            if (state.compare_exchange_weak(cur, next,
                    std::memory_order_acq_rel, std::memory_order_acquire))
                return (llabs(next.qty) - llabs(cur.qty)) * (px_nano / 1000);
            for (int i = 0; i < spin; i++)   // backoff under contention
#if defined(__aarch64__)
                asm volatile("isb" ::: "memory");
#else
                __builtin_ia32_pause();
#endif
        }
    }
    PosSnap read() const { return state.load(std::memory_order_acquire); }
};

// ---------------------------------------------------------------- portfolio

enum class OrderStatus : uint8_t { NEW = 0, RISK_OK, REJECTED, EXECUTED };

struct Order {
    uint64_t id;
    uint32_t instrument;
    int64_t  qty;           // signed: buy > 0, sell < 0
    int64_t  px_nano;
    uint64_t t_signal_ns;   // for latency measurement
    OrderStatus status;
};

struct Portfolio {
    AtomicPosition pos[kNumInstruments];
    // Gross exposure tracked as an aggregate atomic (micro-dollars).
    // fetch_add is wait-free; slight staleness vs positions is inherent
    // to any aggregate maintained outside a global lock, and risk limits
    // are checked against it optimistically (documented guarantee).
    alignas(64) std::atomic<int64_t> gross_exposure_micro{0};

    int64_t apply_fill(uint32_t ins, int64_t qty, int64_t px_nano) {
        int64_t delta = pos[ins & (kNumInstruments - 1)].apply_fill(qty, px_nano);
        gross_exposure_micro.fetch_add(delta, std::memory_order_relaxed);
        return delta;
    }
};

// -------------------------------------------------------------- risk limits

struct RiskLimits {
    int64_t max_order_qty      = 10000;
    int64_t max_order_notional_micro = 5000000LL * 1000000;   // $5M
    int64_t max_gross_exposure_micro = 1000000000LL * 1000000; // $1B
};

// Pure atomic reads — no locks, no torn values (position read is one
// 16-byte atomic load; exposure is one 8-byte load).
inline bool risk_check(const Portfolio& pf, const RiskLimits& lim, const Order& o) {
    if (o.qty > lim.max_order_qty || -o.qty > lim.max_order_qty) return false;
    int64_t notional = (o.qty < 0 ? -o.qty : o.qty) * (o.px_nano / 1000);
    if (notional > lim.max_order_notional_micro) return false;
    if (pf.gross_exposure_micro.load(std::memory_order_acquire) + notional
        > lim.max_gross_exposure_micro) return false;
    return true;
}

inline uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

} // namespace exe
