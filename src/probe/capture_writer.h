#pragma once

#include "probe.h"
#include "wav_writer.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace probe {

struct CaptureInfo {
  std::filesystem::path out_dir;
  std::string base_name;  // <yyyymmdd-hhmmss>_<label>
  Probe::Channels in_channels{};
  Probe::Channels out_channels{};
  std::string voicemeeter_type;
  std::string voicemeeter_version;
  std::string remote_dll;
  std::string remote_dll_version;
  std::string patch_insert;  // strip 1 L, R
  bool insert_test = false;
};

// Drains the probe's audio ring on its own thread into mic/ref WAV pairs with a JSON sidecar each.
// Blocks are placed by engine cycle, so mic sample n and ref sample n always come from the same
// cycle; a missing block becomes zeros. A new pair starts at each VoiceMeeter STARTING, or when
// the sample rate or samples per call change.
class CaptureWriter {
 public:
  CaptureWriter(Probe& probe, CaptureInfo info);
  ~CaptureWriter();
  CaptureWriter(const CaptureWriter&) = delete;
  CaptureWriter& operator=(const CaptureWriter&) = delete;

  void start();
  // Drains what is left in the ring, finalizes the open pair and joins the thread. Call after the
  // callback is unregistered.
  void stop();

  double seconds_recorded() const { return seconds_.load(std::memory_order_relaxed); }
  bool failed() const { return failed_.load(std::memory_order_relaxed); }

 private:
  struct ZeroFill {
    Stream stream;
    uint64_t position;
    uint64_t frames;
    const char* reason;
  };

  struct Discontinuity {
    uint64_t position;  // file frame where audio resumed
    double gap_ms;      // time between the blocks on either side
  };

  struct Segment {
    uint32_t id = 0;
    int file_index = 0;
    std::string name;
    int32_t sample_rate = 0;
    int32_t frames_per_call = 0;
    uint64_t first_cycle = 0;
    int64_t start_qpc = 0;
    std::string start_utc;
    vmec::WavWriter wav[2];

    uint64_t position_origin[2] = {0, 0};
    bool has_position_origin[2] = {false, false};
    uint64_t position_mismatches = 0;  // times a stream's sample position slipped against its cycle
    uint64_t duplicate_blocks = 0;

    uint64_t current_cycle = 0;
    bool cycle_seen[2] = {false, false};
    int64_t cycle_in_qpc = 0;
    uint64_t cycles = 0;
    uint64_t complete_cycles = 0;
    uint64_t in_only_cycles = 0;
    uint64_t out_only_cycles = 0;
    double in_to_out_sum_us = 0.0;
    double in_to_out_max_us = 0.0;
    std::map<int32_t, uint64_t> nnn;

    int64_t last_qpc = 0;
    std::vector<Discontinuity> discontinuities;

    std::vector<ZeroFill> fills;
    uint64_t fills_omitted = 0;
    uint64_t fill_frames[2] = {0, 0};

    uint32_t ring_drops = 0;
    uint32_t oversize = 0;
  };

  void run();
  void handle(const AudioBlock& block);
  bool open_segment(const AudioBlock& block);
  void close_segment();
  void end_cycle();
  bool zero_fill(Stream stream, uint64_t frames, const char* reason);
  void write_sidecar(bool final);
  void fail(const std::string& message);

  Probe& probe_;
  const CaptureInfo info_;
  int64_t qpc_frequency_ = 0;
  std::unique_ptr<Segment> segment_;
  int files_opened_ = 0;
  double seconds_closed_ = 0.0;

  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> failed_{false};
  std::atomic<double> seconds_{0.0};
};

}  // namespace probe
