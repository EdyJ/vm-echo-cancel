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
  // With noise suppression: AEC3's output before it, aligned the same way. Empty otherwise.
  std::vector<float> aec_out;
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
  double seconds_per_audio_second = 0.0;  // processing time
  // Time per process() call (one 192-sample block), in microseconds.
  double block_us_mean = 0.0, block_us_p999 = 0.0, block_us_max = 0.0;
};

Processed process_clip(const Clip& clip, const vmec::AecSettings& settings);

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

// `noise_floor_dbfs` is the mic's background level without playback or speech. With noise
// suppression, the "ns" section (and one "ns <segment>" section per segment) compares the output
// with AEC3's output before it.
ClipMetrics analyze(const Clip& clip, const Processed& processed, double convergence_seconds,
                    double noise_floor_dbfs, const std::filesystem::path& timeseries_csv);

// `processed` with AEC3's output before noise suppression as its output.
Processed aec_only(const Processed& processed);

// The 10th percentile of 100 ms mic levels above 100 Hz: the background level in a clip without
// playback.
double noise_floor_dbfs(const Clip& clip);

}  // namespace harness
