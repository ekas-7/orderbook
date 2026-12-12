// Bounded lock-free single-producer / single-consumer queue.
//
// Exactly one thread may call try_push and exactly one (other) thread may
// call try_pop. Nothing here is safe with more than one producer or consumer.
//
// Design:
//   * Ring buffer, power-of-two capacity, indices are free-running counters
//     (never wrapped), so "full" is tail - head == capacity and "empty" is
//     tail == head, with no wasted slot. size_t wraparound after 2^64 pushes
//     is not a practical concern, and unsigned subtraction handles it anyway.
//   * `tail_` is written only by the producer, `head_` only by the consumer.
//   * Cached indices: the producer keeps a private copy of the last head it
//     saw (`cached_head_`) and re-reads the shared atomic only when the queue
//     looks full; the consumer does the same with `cached_tail_`. In steady
//     state each side touches only its own cache line plus the slot it
//     transfers, instead of bouncing the other side's index line per call.
//   * Each side's hot fields sit on their own 128-byte-aligned block (128 is
//     the cache line size on Apple silicon; it is also a safe multiple of 64
//     for x86). This prevents false sharing between producer and consumer.
//
// Memory ordering (see DESIGN.md for the full argument):
//   * push: write the slot, then tail_.store(release). pop: tail_.load(acquire),
//     then read the slot. The release/acquire pair makes the slot write
//     visible before the consumer can observe the new tail.
//   * pop: read the slot, then head_.store(release). push: head_.load(acquire)
//     before overwriting the slot. This guarantees the consumer has finished
//     reading a slot before the producer reuses it.
//   * An index is read with relaxed ordering by the thread that owns it.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace ob {

inline constexpr std::size_t kCacheLine = 128;

template <class T>
class SpscQueue {
  static_assert(std::is_trivially_copyable_v<T>, "slots are copied without running constructors");

 public:
  // capacity must be a power of two, at least 2.
  explicit SpscQueue(std::size_t capacity)
      : mask_(capacity - 1), capacity_(capacity), buf_(new T[capacity]) {
    if (capacity < 2 || !std::has_single_bit(capacity)) throw std::invalid_argument("capacity must be a power of two >= 2");
  }

  SpscQueue(const SpscQueue&) = delete;
  SpscQueue& operator=(const SpscQueue&) = delete;

  std::size_t capacity() const noexcept { return capacity_; }

  // Producer only. Returns false if the queue is full.
  bool try_push(const T& v) noexcept {
    const std::size_t t = tail_.load(std::memory_order_relaxed);
    if (t - cached_head_ == capacity_) {
      cached_head_ = head_.load(std::memory_order_acquire);
      if (t - cached_head_ == capacity_) return false;
    }
    buf_[t & mask_] = v;
    tail_.store(t + 1, std::memory_order_release);
    return true;
  }

  // Consumer only. Returns false if the queue is empty.
  bool try_pop(T& out) noexcept {
    const std::size_t h = head_.load(std::memory_order_relaxed);
    if (h == cached_tail_) {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if (h == cached_tail_) return false;
    }
    out = buf_[h & mask_];
    head_.store(h + 1, std::memory_order_release);
    return true;
  }

 private:
  // Read-mostly, shared by both threads.
  const std::size_t mask_;
  const std::size_t capacity_;
  std::unique_ptr<T[]> buf_;

  // Producer-owned line: its index and its cached copy of the consumer's.
  alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
  std::size_t cached_head_ = 0;

  // Consumer-owned line.
  alignas(kCacheLine) std::atomic<std::size_t> head_{0};
  std::size_t cached_tail_ = 0;
};

}  // namespace ob
