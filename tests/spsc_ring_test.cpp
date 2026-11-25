// SpscRing across two threads: every item arrives once, in order, with its payload intact, and a
// full ring refuses further slots.

#include "spsc_ring.h"

#include <cstdint>
#include <cstdio>
#include <thread>

namespace {

struct Item {
  uint64_t sequence;
  uint64_t payload[15];
};

constexpr size_t kCapacity = 64;
constexpr uint64_t kItems = 2'000'000;

uint64_t payload_word(uint64_t sequence, int i) { return sequence * 31 + i; }

}  // namespace

int main() {
  vmec::SpscRing<Item> ring(kCapacity);

  for (size_t i = 0; i < kCapacity; ++i) {
    if (ring.try_acquire() == nullptr) {
      std::printf("FAIL: slot %zu refused before the ring was full\n", i);
      return 1;
    }
    ring.commit();
  }
  if (ring.try_acquire() != nullptr) {
    std::printf("FAIL: full ring returned a slot\n");
    return 1;
  }
  while (ring.front() != nullptr) ring.pop();

  uint64_t refused = 0;
  std::thread producer([&] {
    for (uint64_t s = 0; s < kItems;) {
      Item* slot = ring.try_acquire();
      if (slot == nullptr) {
        ++refused;
        std::this_thread::yield();
        continue;
      }
      slot->sequence = s;
      for (int i = 0; i < 15; ++i) slot->payload[i] = payload_word(s, i);
      ring.commit();
      ++s;
    }
  });

  uint64_t expected = 0;
  bool ok = true;
  while (expected < kItems) {
    const Item* item = ring.front();
    if (item == nullptr) {
      std::this_thread::yield();
      continue;
    }
    if (ok && item->sequence != expected) {
      std::printf("FAIL: got item %llu, expected %llu\n",
                  static_cast<unsigned long long>(item->sequence),
                  static_cast<unsigned long long>(expected));
      ok = false;
    }
    for (int i = 0; i < 15 && ok; ++i) {
      if (item->payload[i] != payload_word(expected, i)) {
        std::printf("FAIL: item %llu payload word %d corrupted\n",
                    static_cast<unsigned long long>(expected), i);
        ok = false;
      }
    }
    ring.pop();
    ++expected;
  }
  producer.join();
  if (!ok) return 1;

  std::printf("PASS: %llu items in order through a %zu-slot ring (%llu full-ring retries)\n",
              static_cast<unsigned long long>(kItems), kCapacity,
              static_cast<unsigned long long>(refused));
  return 0;
}
