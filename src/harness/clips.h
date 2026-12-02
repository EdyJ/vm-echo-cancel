#pragma once

#include "json.h"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace harness {

struct Event {
  double time;       // seconds into the clip's mic
  std::string type;  // delay-jump, echo-gain, ref-gain, echo-path, pause
  std::string note;
};

// A stretch of a clip measured on its own, such as one step of a recording script.
struct Segment {
  std::string name;
  double start, end;  // seconds into the clip's mic
};

// A mic/reference pair as the live input insert would see it, before the live reference delay.
struct Clip {
  std::string name;
  std::string kind;         // far-end, near-end or double-talk
  std::string description;  // recording base name or synthetic recipe
  int sample_rate = 0;
  int live_ref_delay = 0;   // samples; the harness delays the reference by this much
  std::vector<float> mic;   // mono: the average of the recorded L and R (identical on the C270)
  std::vector<float> ref[2];
  // Synthetic double-talk: the clean near-end and echo components of `mic`.
  std::vector<float> near_end;
  std::vector<float> echo;
  // Double-talk recordings: the intervals without near-end speech, in seconds.
  std::vector<std::pair<double, double>> far_end_only;
  std::vector<Event> events;
  std::vector<Segment> segments;
  // vm_aec recordings: the live output aligned with `mic` (the sidecar's output delay removed),
  // and the intervals, in seconds, where it was not AEC3's output (bypass, watchdog,
  // pass-through), which the metrics skip.
  std::vector<float> live_out;
  int live_output_delay = 0;
  std::vector<std::pair<double, double>> unprocessed;

  bool has_ground_truth() const { return !near_end.empty(); }
  double seconds() const { return static_cast<double>(mic.size()) / sample_rate; }
};

// The recording set: recordings in `captures` described by the manifest, plus synthetic clips
// built from them.
class RecordingSet {
 public:
  bool load(const std::filesystem::path& manifest, const std::filesystem::path& captures,
            std::string& error);

  std::vector<std::string> names() const;
  double convergence_seconds() const { return convergence_seconds_; }
  bool build(const std::string& name, Clip& clip, std::string& error) const;

 private:
  bool load_recording(const Json& entry, Clip& clip, std::string& error) const;
  bool load_live_output(const Json& sidecar, const std::string& base, Clip& clip,
                        std::string& error) const;
  void trim(const Json& entry, Clip& clip) const;
  const Json* find(const char* list, const std::string& name) const;

  Json manifest_;
  std::filesystem::path captures_;
  double convergence_seconds_ = 5.0;
};

}  // namespace harness
