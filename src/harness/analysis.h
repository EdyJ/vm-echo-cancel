#pragma once

#include "aec_processor.h"
#include "clips.h"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace harness {

// One AecProcessor run over a clip, fed as the live input insert would be: 192-sample blocks, the
// reference delayed by the clip's live_ref_delay, a reset requested at each pause when the
// settings ask for it, and service() after every block.
struct Processed {
  // Aligned with clip.mic: the processor latency and APM's internal delay removed.
  std::vector<float> out;
  std::vector<float> linear;  // AEC3's linear filter output, 0-8 kHz at 16 kHz, frame-aligned
  struct Frame {
    float erl_db, erle_db;
    int delay_ms;
  };
  std::vector<Frame> frames;  // AEC3's reported metrics per 10 ms frame
  int latency_samples = 0;       // AecProcessor's FIFO
  int engine_delay_samples = 0;  // APM's own, see vmec::measure_engine_delay()
  uint64_t resets = 0;
  uint64_t apm_errors = 0;
  uint64_t resyncs = 0;  // absorbed
  // The snapshots and shifts AEC3 applied while absorbing resyncs; blocks are 4 ms from the start.
  std::vector<vmec::Aec3Factory::EchoPathOperation> operations;
  double seconds_per_audio_second = 0.0;  // processing time
};

Processed process_clip(const Clip& clip, const vmec::AecSettings& settings);

// A run of whole 192-sample blocks of exact zeros in the mic, with the zeros next to it.
struct ZeroRun {
  double time;  // seconds, first sample of the run
  int blocks;
  int zeros_before;  // exact zeros ending the block before; -1 at the start of the clip
  int zeros_after;   // exact zeros starting the block after; -1 at the end of the clip
  bool resync;       // what vmec::ResyncDetector reports with `min_blocks` and `max_blocks`
};
std::vector<ZeroRun> zero_runs(const Clip& clip, int min_blocks, int max_blocks);

using Values = std::vector<std::pair<std::string, double>>;

struct EventMetrics {
  Event event;
  Values values;
};

struct ClipMetrics {
  std::vector<std::pair<std::string, Values>> sections;
  std::vector<EventMetrics> events;

  // NaN when absent.
  double get(const std::string& section, const std::string& key) const;
};

// `noise_floor_dbfs` is the mic's background level without playback or speech. Resyncs are found
// with the default AecSettings bounds, whatever the processing used, so that every run of a clip
// is measured on the same windows.
ClipMetrics analyze(const Clip& clip, const Processed& processed, double convergence_seconds,
                    double noise_floor_dbfs, const std::filesystem::path& timeseries_csv);

// The 10th percentile of 100 ms mic levels above 100 Hz: the background level in a clip without
// playback.
double noise_floor_dbfs(const Clip& clip);

}  // namespace harness
