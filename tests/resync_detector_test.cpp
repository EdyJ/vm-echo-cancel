// ResyncDetector on synthetic 192-sample stereo blocks of noise and exact zeros.
//
// - Runs of 2-5 zero blocks between blocks of signal are resyncs of that length, announced by
//   kRunStarted on their first block.
// - Not resyncs: a single zero block, runs over 5 blocks (rejected on the 6th), a muted or
//   disconnected mic (a long run, also at the start of the stream), a run at the start of the
//   stream, zeros in one channel only, and a gated source whose silence starts or ends mid-block.
// - Edge zeros: up to 4 exact zeros next to the run are accepted, 5 are not.
// - The bounds are settings: with 1-8 blocks, runs of 1 and 8 blocks are resyncs.

#include "resync_detector.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using vmec::ResyncDetector;
using Event = ResyncDetector::Event;

constexpr int kBlock = 192;

struct Block {
  std::vector<float> left, right;
};

uint32_t g_state = 1;

float noise() {
  g_state ^= g_state << 13;
  g_state ^= g_state >> 17;
  g_state ^= g_state << 5;
  // Never exactly zero.
  return (static_cast<float>(g_state % 2000) + 1.0f) * 1e-5f * (g_state & 1 ? 1.0f : -1.0f);
}

Block signal(int zeros_at_start = 0, int zeros_at_end = 0) {
  Block b{std::vector<float>(kBlock), std::vector<float>(kBlock)};
  for (int i = zeros_at_start; i < kBlock - zeros_at_end; ++i) b.left[i] = b.right[i] = noise();
  return b;
}

Block zeros() { return {std::vector<float>(kBlock, 0.0f), std::vector<float>(kBlock, 0.0f)}; }

struct Seen {
  int started = 0, rejected = 0;
  std::vector<int> resyncs;  // run lengths
};

Seen run(ResyncDetector& detector, const std::vector<Block>& blocks) {
  Seen seen;
  for (const Block& b : blocks) {
    const float* const planes[] = {b.left.data(), b.right.data()};
    switch (detector.process(planes, 2, kBlock)) {
      case Event::kRunStarted: ++seen.started; break;
      case Event::kRunRejected: ++seen.rejected; break;
      case Event::kResync: seen.resyncs.push_back(detector.run_blocks()); break;
      case Event::kNone: break;
    }
  }
  return seen;
}

std::vector<Block> with_run(int run, Block before = signal(), Block after = signal()) {
  std::vector<Block> blocks = {signal(), signal(), before};
  for (int i = 0; i < run; ++i) blocks.push_back(zeros());
  blocks.push_back(after);
  blocks.push_back(signal());
  return blocks;
}

int failures = 0;

void expect(const std::string& name, const Seen& seen, int started, int rejected,
            const std::vector<int>& resyncs) {
  if (seen.started == started && seen.rejected == rejected && seen.resyncs == resyncs) return;
  std::printf("FAIL %s: started %d (want %d), rejected %d (want %d), resyncs", name.c_str(),
              seen.started, started, seen.rejected, rejected);
  for (int r : seen.resyncs) std::printf(" %d", r);
  std::printf(" (want");
  for (int r : resyncs) std::printf(" %d", r);
  std::printf(")\n");
  ++failures;
}

}  // namespace

int main() {
  for (int n = 2; n <= 5; ++n) {
    ResyncDetector d(2, 5);
    expect("run of " + std::to_string(n), run(d, with_run(n)), 1, 0, {n});
  }
  {
    ResyncDetector d(2, 5);
    expect("single zero block", run(d, with_run(1)), 1, 1, {});
  }
  {
    ResyncDetector d(2, 5);
    expect("run of 6", run(d, with_run(6)), 1, 1, {});
  }
  {
    ResyncDetector d(2, 5);
    expect("muted mic", run(d, with_run(1000)), 1, 1, {});
  }
  {
    ResyncDetector d(2, 5);
    std::vector<Block> blocks;
    for (int i = 0; i < 3; ++i) blocks.push_back(zeros());
    blocks.push_back(signal());
    expect("run at the start of the stream", run(d, blocks), 0, 0, {});
  }
  {
    ResyncDetector d(2, 5);
    std::vector<Block> blocks;
    for (int i = 0; i < 5000; ++i) blocks.push_back(zeros());
    expect("disconnected mic from the start", run(d, blocks), 0, 0, {});
  }
  {
    ResyncDetector d(2, 5);
    std::vector<Block> blocks = with_run(3);
    for (Block& b : blocks)
      if (b.left[0] == 0.0f && b.left[kBlock - 1] == 0.0f) b.right = signal().right;
    expect("one channel only", run(d, blocks), 0, 0, {});
  }
  {
    ResyncDetector d(2, 5);
    expect("4 zeros before and after", run(d, with_run(3, signal(0, 4), signal(4, 0))), 1, 0, {3});
  }
  {
    ResyncDetector d(2, 5);
    expect("5 zeros before", run(d, with_run(3, signal(0, 5), signal())), 0, 0, {});
  }
  {
    ResyncDetector d(2, 5);
    expect("5 zeros after", run(d, with_run(3, signal(), signal(5, 0))), 1, 1, {});
  }
  {
    ResyncDetector d(2, 5);
    expect("gated source", run(d, with_run(3, signal(0, 50), signal(30, 0))), 0, 0, {});
  }
  {
    ResyncDetector d(2, 5);
    std::vector<Block> blocks = with_run(3);
    const std::vector<Block> second = with_run(1000);
    const std::vector<Block> third = with_run(4);
    blocks.insert(blocks.end(), second.begin(), second.end());
    blocks.insert(blocks.end(), third.begin(), third.end());
    expect("resync, mute, resync", run(d, blocks), 3, 1, {3, 4});
  }
  {
    ResyncDetector d(1, 8);
    std::vector<Block> blocks = with_run(1);
    const std::vector<Block> second = with_run(8);
    const std::vector<Block> third = with_run(9);
    blocks.insert(blocks.end(), second.begin(), second.end());
    blocks.insert(blocks.end(), third.begin(), third.end());
    expect("bounds 1-8", run(d, blocks), 3, 1, {1, 8});
  }

  if (failures == 0) std::printf("resync_detector: all checks passed\n");
  return failures == 0 ? 0 : 1;
}
