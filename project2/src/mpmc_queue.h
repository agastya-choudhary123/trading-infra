// Bounded lock-free MPMC queue (Dmitry Vyukov's algorithm).
//
// Each slot carries a sequence number; producers and consumers claim slots
// with a single CAS on their cursor and then synchronize on the slot's
// sequence with acquire/release — no locks anywhere, no ABA (sequence
// numbers are monotonically increasing tickets).
#pragma once

#include <atomic>
#include <cstddef>

namespace exe {

template <typename T, size_t CapacityPow2>
class MpmcQueue {
    static_assert((CapacityPow2 & (CapacityPow2 - 1)) == 0);
public:
    MpmcQueue() {
        for (size_t i = 0; i < CapacityPow2; i++)
            slots_[i].seq.store(i, std::memory_order_relaxed);
    }

    bool try_push(const T& v) {
        Slot* s;
        size_t pos = head_.load(std::memory_order_relaxed);
        for (;;) {
            s = &slots_[pos & (CapacityPow2 - 1)];
            size_t seq = s->seq.load(std::memory_order_acquire);
            intptr_t dif = (intptr_t)seq - (intptr_t)pos;
            if (dif == 0) {
                if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                    break;
            } else if (dif < 0) {
                return false;                    // full
            } else {
                pos = head_.load(std::memory_order_relaxed);
            }
        }
        s->val = v;
        s->seq.store(pos + 1, std::memory_order_release);
        return true;
    }

    bool try_pop(T& out) {
        Slot* s;
        size_t pos = tail_.load(std::memory_order_relaxed);
        for (;;) {
            s = &slots_[pos & (CapacityPow2 - 1)];
            size_t seq = s->seq.load(std::memory_order_acquire);
            intptr_t dif = (intptr_t)seq - (intptr_t)(pos + 1);
            if (dif == 0) {
                if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                    break;
            } else if (dif < 0) {
                return false;                    // empty
            } else {
                pos = tail_.load(std::memory_order_relaxed);
            }
        }
        out = s->val;
        s->seq.store(pos + CapacityPow2, std::memory_order_release);
        return true;
    }

private:
    struct Slot {
        std::atomic<size_t> seq;
        T val;
    };
    alignas(64) Slot slots_[CapacityPow2];
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

} // namespace exe
