// live::AutoDelay on synthetic tracker levels (1 s windows), and with the tracker on a synthetic
// echo:
// - learned at 44 ms / 21 blocks, a sawtooth like M3's (48.6-70.5 ms, a resync every 400 s) and
//   one like M4's with sparse accepted windows leave it unchanged;
// - the level coming within 1 ms of the stream delay steps it down one block, with one filter
//   block more;
// - the band moving down twice and back up, twice over: the filter returns to 21 blocks and the
//   far end stays at 128 ms;
// - the up-rule needs a confirmed positive jump in its window;
// - the filter length is capped;
// - a fixed delay's filter length reaches the seed's 128 ms window end: 21 blocks at 44 ms;
// - first run with the echo at 120 ms: the fast guess after 10 accepted windows, then one block
//   below the lowest level with 21 blocks after an hour and 100 accepted windows; the same split
//   over three runs through the saved state; settling waits for its accepted windows;
// - first run with the echo at 43.9 ms: settles at 36 ms with 23 blocks, keeping the 128 ms far
//   end; a learned state with a 120 ms far end loads with 128 ms;
// - the tracker and the controller together on a speech-like echo at 120 ms: the fast guess lands
//   within 60 s.

#include "auto_delay.h"
#include "delay_tracker.h"
#include "test_signals.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using live::AutoDelay;
using live::DelayState;
using Reason = AutoDelay::Reason;

bool g_ok = true;
void expect(bool condition, const std::string& what) {
  if (!condition) std::printf("FAIL: %s\n", what.c_str());
  g_ok = g_ok && condition;
}

DelayState learned(int delay_ms = 44, int far_end_ms = 128) {
  DelayState s;
  s.stage = DelayState::Stage::Learned;
  s.stream_delay_ms = delay_ms;
  s.far_end_ms = far_end_ms;
  return s;
}

std::string describe(const AutoDelay::Change& c) {
  char text[160];
  std::snprintf(text, sizeof text, "%s %d -> %d ms, %d -> %d blocks (level %.1f ms)",
                live::reason_name(c.reason), c.from_ms, c.to_ms, c.from_blocks, c.to_blocks,
                c.level_ms);
  return text;
}

// A sawtooth echo delay: drifting down from bottom + span to bottom over each period, then a
// confirmed jump back up. One window per second; every `accept_every`-th is accepted.
struct Sawtooth {
  double bottom, span, period;
  int accept_every = 1;
};

class Feed {
 public:
  explicit Feed(AutoDelay& controller) : c_(controller) {}

  void run(const Sawtooth& s, double seconds) {
    for (double end = phase_t_ + seconds; phase_t_ < end; phase_t_ += 1.0) {
      const double phase = std::fmod(phase_t_, s.period);
      const double level = s.bottom + s.span * (1.0 - phase / s.period);
      const bool jump = phase_t_ > 0.0 && phase < 1.0;
      const bool accepted = ++windows_ % s.accept_every == 0;
      add(accepted, level, jump);
    }
  }

  void constant(double level, double seconds, int accept_every = 1) {
    for (int i = 0; i < static_cast<int>(seconds); ++i)
      add(++windows_ % accept_every == 0, level, false);
  }

  std::vector<AutoDelay::Change> changes;

 private:
  void add(bool accepted, double level, bool jump) {
    if (auto change = c_.add_window(1.0, accepted, level, jump)) {
      std::printf("  %s\n", describe(*change).c_str());
      changes.push_back(*change);
    }
  }

  AutoDelay& c_;
  double phase_t_ = 0.0;
  long windows_ = 0;
};

void test_reference_machine() {
  std::printf("reference machine, M3-like sawtooth for 2 h:\n");
  AutoDelay m3(learned());
  Feed f3(m3);
  f3.run({48.6, 21.9, 400.0}, 7200);
  expect(f3.changes.empty() && m3.stream_delay_ms() == 44 && m3.filter_blocks() == 21,
         "M3-like band keeps 44 ms / 21 blocks");

  std::printf("reference machine, M4-like sawtooth, 1 window in 10 accepted, for 2 h:\n");
  AutoDelay m4(learned());
  Feed f4(m4);
  f4.run({50.6, 18.5, 380.0, 10}, 7200);
  expect(f4.changes.empty(), "M4-like band keeps 44 ms / 21 blocks");
}

void test_down() {
  std::printf("down: band bottom at 44.5 ms:\n");
  AutoDelay c(learned());
  Feed f(c);
  f.run({44.5, 20.0, 400.0}, 1800);
  expect(f.changes.size() == 1 && f.changes[0].reason == Reason::Down &&
             f.changes[0].to_ms == 40 && f.changes[0].to_blocks == 22,
         "one step down to 40 ms with 22 blocks");
  expect(c.state().far_end_ms == 128, "far end stays at 128 ms");
}

void test_band_moves() {
  std::printf("band moves down twice and back up, twice over:\n");
  AutoDelay c(learned());
  Feed f(c);
  for (int cycle = 0; cycle < 2; ++cycle) {
    const size_t first = f.changes.size();
    f.run({44.5, 20.0, 400.0}, 600);
    f.run({40.5, 20.0, 400.0}, 600);
    f.run({48.5, 20.0, 400.0}, 4500);
    f.run({52.5, 20.0, 400.0}, 4500);
    f.run({48.6, 20.0, 400.0}, 4500);
    std::vector<std::vector<int>> got;
    for (size_t i = first; i < f.changes.size(); ++i)
      got.push_back({static_cast<int>(f.changes[i].reason), f.changes[i].to_ms,
                     f.changes[i].to_blocks});
    const std::vector<std::vector<int>> want = {{static_cast<int>(Reason::Down), 40, 22},
                                                {static_cast<int>(Reason::Down), 36, 23},
                                                {static_cast<int>(Reason::Up), 40, 22},
                                                {static_cast<int>(Reason::Up), 44, 21}};
    expect(got == want, "cycle " + std::to_string(cycle + 1) +
                            ": down to 40/22 and 36/23, up to 40/22 and 44/21");
  }
  expect(c.stream_delay_ms() == 44 && c.filter_blocks() == 21 && c.state().far_end_ms == 128,
         "back at 44 ms / 21 blocks, far end 128 ms");
}

void test_up_needs_jump() {
  std::printf("up: level 60 ms for 2 h without jumps, then with them:\n");
  AutoDelay c(learned());
  Feed f(c);
  f.constant(60.0, 7200);
  expect(f.changes.empty(), "no step up without a positive jump");
  f.run({60.0, 10.0, 400.0}, 3600);
  expect(f.changes.size() == 1 && f.changes[0].reason == Reason::Up && f.changes[0].to_ms == 48 &&
             f.changes[0].to_blocks == 20,
         "one step up to 48 ms with 20 blocks once the window holds a jump");
}

void test_cap() {
  AutoDelay c(learned(44, 300));
  expect(c.filter_blocks() == live::kMaxFilterBlocks, "filter length capped");
}

// A fixed stream delay sizes the filter like the auto delay: the seed's window end, 128 ms.
void test_fixed_reach() {
  const DelayState seed = live::seed_delay_state();
  expect(seed.stream_delay_ms == 44 && seed.far_end_ms == 128, "seed 44 ms, far end 128 ms");
  const int cases[][2] = {{44, 21}, {40, 22}, {36, 23}, {48, 20}, {50, 20}, {0, 32},
                          {120, 2}, {128, 1}, {200, 1}};
  for (const auto& c : cases)
    expect(live::reach_blocks(seed.far_end_ms, c[0]) == c[1],
           "fixed " + std::to_string(c[0]) + " ms: " + std::to_string(c[1]) + " blocks");
  expect(live::reach_blocks(300, 0) == live::kMaxFilterBlocks, "capped at 40 blocks");
}

void test_first_run() {
  std::printf("first run, echo at 120 ms:\n");
  AutoDelay c{DelayState()};
  const AutoDelay::Options& o = c.options();
  const int guess = static_cast<int>(std::floor((120.0 - o.fast_span_ms) / 4.0) * 4.0);
  expect(c.stream_delay_ms() == 44 && c.filter_blocks() == 21, "starts at 44 ms / 21 blocks");
  Feed f(c);
  f.constant(120.0, o.fast_windows - 1);
  expect(f.changes.empty(), "no change before the fast guess");
  f.constant(120.0, 1);
  expect(f.changes.size() == 1 && f.changes[0].reason == Reason::FastGuess &&
             f.changes[0].to_ms == guess && f.changes[0].to_blocks == o.fast_blocks,
         "fast guess after " + std::to_string(o.fast_windows) + " windows");
  f.constant(120.0, 3599);
  expect(f.changes.size() == 1, "no change while settling");
  f.constant(120.0, 1);
  expect(f.changes.size() == 2 && f.changes[1].reason == Reason::Settled &&
             f.changes[1].to_ms == 116 && f.changes[1].to_blocks == 21,
         "settles at 116 ms / 21 blocks after an hour");
  expect(c.state().stage == DelayState::Stage::Learned && c.state().far_end_ms == 200,
         "learned, far end 200 ms");
}

// The validation day's band: lowest echo delay 43.9 ms.
void test_settle_keeps_far_end() {
  std::printf("first run, echo at 43.9 ms:\n");
  AutoDelay c{DelayState()};
  Feed f(c);
  f.constant(43.9, 3610);
  expect(f.changes.size() == 2 && f.changes[1].reason == Reason::Settled &&
             f.changes[1].to_ms == 36 && f.changes[1].to_blocks == 23,
         "settles at 36 ms / 23 blocks");
  expect(c.state().far_end_ms == 128, "far end stays at 128 ms");

  AutoDelay loaded(learned(36, 120));
  expect(loaded.state().far_end_ms == 128 && loaded.stream_delay_ms() == 36 &&
             loaded.filter_blocks() == 23,
         "a learned 36 ms / 120 ms far end loads as 36 ms / 23 blocks");
}

void test_first_run_split() {
  std::printf("first run over three runs:\n");
  const AutoDelay::Options o;
  AutoDelay a{DelayState()};
  Feed fa(a);
  fa.constant(120.0, o.fast_windows / 2);
  expect(fa.changes.empty(), "run 1: no change");

  AutoDelay b(a.state());
  Feed fb(b);
  fb.constant(120.0, o.fast_windows - o.fast_windows / 2);
  fb.constant(120.0, 1800);
  expect(fb.changes.size() == 1 && fb.changes[0].reason == Reason::FastGuess,
         "run 2: the fast guess, counting run 1's windows");

  AutoDelay c(b.state());
  Feed fc(c);
  fc.constant(120.0, 1799);
  expect(fc.changes.empty(), "run 3: settling continues from run 2's progress");
  fc.constant(120.0, 1);
  expect(fc.changes.size() == 1 && fc.changes[0].reason == Reason::Settled &&
             fc.changes[0].to_ms == 116,
         "run 3: settles once the runs add up to an hour");
}

void test_settle_needs_windows() {
  std::printf("settling with one accepted window a minute:\n");
  DelayState s;
  s.stage = DelayState::Stage::Settling;
  s.stream_delay_ms = 96;
  s.far_end_ms = 204;
  s.lowest_ms = 120.0;
  AutoDelay c(s);
  Feed f(c);
  f.constant(120.0, 3600, 60);
  expect(f.changes.empty(), "not settled with 60 accepted windows");
  f.constant(120.0, 2400, 60);
  expect(f.changes.size() == 1 && f.changes[0].reason == Reason::Settled,
         "settled at 100 accepted windows");
}

void test_tracker_120ms() {
  using namespace test_signals;
  const size_t total = static_cast<size_t>(60 * kSampleRate);
  const size_t delay = kSampleRate * 120 / 1000;
  const std::vector<float> ref = speech_like(total, 11, 4.0, -20.0);
  const std::vector<float> noise = speech_like(total, 98, 50.0, -50.0);
  std::vector<float> mic(total);
  for (size_t n = 0; n < total; ++n) mic[n] = (n >= delay ? 0.3f * ref[n - delay] : 0.0f) + noise[n];

  live::DelayTracker tracker(kSampleRate);
  AutoDelay c{DelayState()};
  std::optional<AutoDelay::Change> guess;
  double at = 0.0;
  constexpr size_t kBlock = 192;
  for (size_t n = 0; n + kBlock <= total && !guess; n += kBlock) {
    tracker.add(mic.data() + n, ref.data() + n, kBlock);
    guess = c.observe(tracker);
    at = tracker.seconds();
  }
  if (guess) std::printf("tracker, echo at 120 ms: %s at %.1f s\n", describe(*guess).c_str(), at);
  const int expected = static_cast<int>(std::floor((120.0 - c.options().fast_span_ms) / 4.0) * 4.0);
  expect(guess && guess->reason == Reason::FastGuess && guess->to_ms == expected &&
             guess->to_blocks == c.options().fast_blocks,
         "tracker and controller: fast guess within 60 s");
  expect(guess && guess->to_ms + 4 * guess->to_blocks >= 120 + 4 * c.options().default_blocks,
         "the guessed window reaches past the echo plus the default reach");
}

}  // namespace

int main() {
  test_reference_machine();
  test_down();
  test_band_moves();
  test_up_needs_jump();
  test_cap();
  test_fixed_reach();
  test_first_run();
  test_settle_keeps_far_end();
  test_first_run_split();
  test_settle_needs_windows();
  test_tracker_120ms();
  if (!g_ok) return 1;
  std::printf("PASS\n");
  return 0;
}
