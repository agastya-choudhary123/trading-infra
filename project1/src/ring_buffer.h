// Lock-free single-producer / single-consumer ring buffer.
//
// Slots are pre-allocated at construction (no malloc in the hot path).
// head_ and tail_ live on separate cache lines to avoid false sharing;
// each side keeps a cached copy of the other's index so the common case
// touches only its own line.
//
// Memory ordering: producer publishes with release on head_, consumer
// acquires it; symmetrically for tail_. This is the standard SPSC
// correctness argument — the release/acquire pair on the index guarantees
// the slot write happens-before the read.
#pragma once

#include <atomic>
#include <cstddef>

namespace md {

template <typename T, size_t CapacityPow2>
class SpscRing {
    static_assert((CapacityPow2 & (CapacityPow2 - 1)) == 0, "capacity must be power of two");
public:
    // Producer side. Returns false when full (caller decides: drop or spin).
    bool try_push(const T& v) {
        const size_t head = head_.load(std::memory_order_relaxed);
        if (head - cached_tail_ >= CapacityPow2) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head - cached_tail_ >= CapacityPow2) return false;
        }
        slots_[head & (CapacityPow2 - 1)] = v;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Consumer side. Returns nullptr when empty.
    const T* front() {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == cached_head_) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail == cached_head_) return nullptr;
        }
        return &slots_[tail & (CapacityPow2 - 1)];
    }
    void pop() {
        tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }

private:
    alignas(64) std::atomic<size_t> head_{0};   // producer writes
    alignas(64) size_t cached_tail_{0};          // producer-local
    alignas(64) std::atomic<size_t> tail_{0};   // consumer writes
    alignas(64) size_t cached_head_{0};          // consumer-local
    alignas(64) T slots_[CapacityPow2];
};

} // namespace md
