#pragma once

#include <atomic>
#include <cstddef>
#include <memory>

namespace vmec {

#pragma warning(push)
#pragma warning(disable : 4324)  // structure padded due to alignment specifier

// Lock-free single-producer/single-consumer ring of fixed-size slots, allocated once in the
// constructor. Slots are filled and read in place: the producer calls try_acquire() then commit(),
// the consumer front() then pop(). No call allocates, locks or waits.
template <typename T>
class SpscRing {
 public:
  // `capacity` must be a power of two.
  explicit SpscRing(size_t capacity)
      : slots_(std::make_unique<T[]>(capacity)), capacity_(capacity), mask_(capacity - 1) {}

  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;

  size_t capacity() const { return capacity_; }

  // Producer: the next free slot, or nullptr when the ring is full.
  T* try_acquire() {
    const size_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - head_cache_ == capacity_) {
      head_cache_ = head_.load(std::memory_order_acquire);
      if (tail - head_cache_ == capacity_) return nullptr;
    }
    return &slots_[tail & mask_];
  }

  // Producer: publishes the slot returned by the last successful try_acquire().
  void commit() { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

  // Consumer: the oldest published slot, or nullptr when the ring is empty.
  const T* front() {
    const size_t head = head_.load(std::memory_order_relaxed);
    if (head == tail_cache_) {
      tail_cache_ = tail_.load(std::memory_order_acquire);
      if (head == tail_cache_) return nullptr;
    }
    return &slots_[head & mask_];
  }

  // Consumer: releases the slot returned by front().
  void pop() { head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }

 private:
  static_assert(std::atomic<size_t>::is_always_lock_free);
  static constexpr size_t kCacheLine = 64;

  const std::unique_ptr<T[]> slots_;
  const size_t capacity_;
  const size_t mask_;

  alignas(kCacheLine) std::atomic<size_t> tail_{0};  // written by the producer
  size_t head_cache_ = 0;                             // producer's copy of head_
  alignas(kCacheLine) std::atomic<size_t> head_{0};  // written by the consumer
  size_t tail_cache_ = 0;                             // consumer's copy of tail_
};

#pragma warning(pop)

}  // namespace vmec
