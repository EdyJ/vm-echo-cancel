#include "clips.h"

#include "wav_reader.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace harness {
namespace {

constexpr int kBlock = 192;

bool read_text(const std::filesystem::path& path, std::string& text, std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "cannot open " + path.string();
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  text = ss.str();
  return true;
}

// A sample position at `seconds`, rounded down to a VoiceMeeter block.
size_t block_position(double seconds, int sample_rate) {
  const size_t n = static_cast<size_t>(seconds * sample_rate);
  return n / kBlock * kBlock;
}

void trim_to_common_length(Clip& clip) {
  const size_t n = std::min({clip.mic.size(), clip.ref[0].size(), clip.ref[1].size()});
  clip.mic.resize(n);
  clip.ref[0].resize(n);
  clip.ref[1].resize(n);
  if (!clip.near_end.empty()) clip.near_end.resize(n);
  if (!clip.echo.empty()) clip.echo.resize(n);
}

// Moves events after `at` (seconds) by `delta` seconds.
void shift_events(Clip& clip, double at, double delta) {
  for (auto& e : clip.events)
    if (e.time >= at) e.time += delta;
}

}  // namespace

bool RecordingSet::load(const std::filesystem::path& manifest, const std::filesystem::path& captures,
                        std::string& error) {
  std::string text;
  if (!read_text(manifest, text, error)) return false;
  if (!Json::parse(text, manifest_, error)) {
    error = manifest.string() + ": " + error;
    return false;
  }
  if (manifest_["format"].number() != 1) {
    error = manifest.string() + ": unsupported format";
    return false;
  }
  convergence_seconds_ = manifest_["convergence_seconds"].number(5.0);
  captures_ = captures;
  return true;
}

std::vector<std::string> RecordingSet::names() const {
  std::vector<std::string> names;
  for (const char* list : {"recordings", "synthetic"})
    for (const Json& entry : manifest_[list].items()) names.push_back(entry["name"].string());
  return names;
}

const Json* RecordingSet::find(const char* list, const std::string& name) const {
  for (const Json& entry : manifest_[list].items())
    if (entry["name"].string() == name) return &entry;
  return nullptr;
}

bool RecordingSet::load_recording(const Json& entry, Clip& clip, std::string& error) const {
  const std::string base = entry["base"].string();
  clip = Clip();
  clip.name = entry["name"].string();
  clip.kind = entry["kind"].string();
  clip.description = base;

  std::string text;
  Json sidecar;
  if (!read_text(captures_ / (base + ".json"), text, error) ||
      !Json::parse(text, sidecar, error))
    return false;
  const Json& delay = sidecar["alignment"]["live_ref_delay_samples"];
  if (delay.type() != Json::Type::Number) {
    error = base + ".json has no alignment.live_ref_delay_samples";
    return false;
  }
  clip.live_ref_delay = static_cast<int>(delay.number());

  vmec::WavData mic, ref;
  if (!vmec::read_wav(captures_ / (base + "_mic.wav"), mic, error) ||
      !vmec::read_wav(captures_ / (base + "_ref.wav"), ref, error))
    return false;
  if (mic.channels.size() != 2 || ref.channels.size() != 2 || mic.sample_rate != ref.sample_rate) {
    error = base + ": expected stereo mic and ref at the same sample rate";
    return false;
  }
  clip.sample_rate = static_cast<int>(mic.sample_rate);
  clip.mic.resize(mic.frames());
  for (size_t n = 0; n < mic.frames(); ++n)
    clip.mic[n] = 0.5f * (mic.channels[0][n] + mic.channels[1][n]);
  clip.ref[0] = std::move(ref.channels[0]);
  clip.ref[1] = std::move(ref.channels[1]);
  trim_to_common_length(clip);

  for (const Json& e : entry["events"].items())
    clip.events.push_back({e["time"].number(), e["type"].string(), e["note"].string()});
  for (const Json& d : sidecar["discontinuities"].items()) {
    const double at = d["position"].number() / clip.sample_rate;
    clip.events.push_back({at, "pause", "callbacks paused " + std::to_string(d["gap_ms"].number()) +
                                            " ms (sidecar)"});
  }
  for (const Json& interval : entry["far_end_only"].items()) {
    if (interval.items().size() == 2)
      clip.far_end_only.emplace_back(interval.items()[0].number(), interval.items()[1].number());
  }
  for (const Json& s : entry["segments"].items())
    clip.segments.push_back({s["name"].string(), s["start"].number(), s["end"].number()});
  if (!sidecar["files"]["out"].is_null() && !load_live_output(sidecar, base, clip, error))
    return false;
  if (!entry["start"].is_null() || !entry["end"].is_null()) trim(entry, clip);
  return true;
}

// Cuts the recording to [start, end) seconds of the mic, block-aligned. The entry's own times are
// relative to the cut; the sidecar's pauses move with it.
void RecordingSet::trim(const Json& entry, Clip& clip) const {
  const size_t first = std::min(block_position(entry["start"].number(0.0), clip.sample_rate),
                                clip.mic.size());
  const size_t last = entry["end"].is_null()
                          ? clip.mic.size()
                          : std::clamp(block_position(entry["end"].number(), clip.sample_rate),
                                       first, clip.mic.size());
  auto cut = [&](std::vector<float>& x) {
    if (x.empty()) return;
    x.erase(x.begin() + last, x.end());
    x.erase(x.begin(), x.begin() + first);
  };
  cut(clip.mic);
  cut(clip.ref[0]);
  cut(clip.ref[1]);
  cut(clip.live_out);
  const double offset = static_cast<double>(first) / clip.sample_rate;
  const double length = static_cast<double>(last - first) / clip.sample_rate;
  std::vector<Event> events;
  for (Event e : clip.events) {
    if (e.type == "pause") e.time -= offset;
    if (e.time >= 0.0 && e.time < length) events.push_back(e);
  }
  clip.events = std::move(events);
  for (auto& [a, b] : clip.unprocessed) {
    a = std::max(0.0, a - offset);
    b = std::max(0.0, b - offset);
  }
}

bool RecordingSet::load_live_output(const Json& sidecar, const std::string& base, Clip& clip,
                                    std::string& error) const {
  vmec::WavData out;
  if (!vmec::read_wav(captures_ / (base + "_out.wav"), out, error)) return false;
  if (out.channels.size() != 2 || out.sample_rate != static_cast<uint32_t>(clip.sample_rate)) {
    error = base + ": expected a stereo out file at the mic's sample rate";
    return false;
  }
  const Json& processing = sidecar["processing"];
  clip.live_output_delay = static_cast<int>(processing["output_delay_samples"].number());
  const size_t delay = static_cast<size_t>(clip.live_output_delay);
  clip.live_out.assign(clip.mic.size(), 0.0f);
  for (size_t n = 0; n < clip.mic.size() && n + delay < out.frames(); ++n)
    clip.live_out[n] = 0.5f * (out.channels[0][n + delay] + out.channels[1][n + delay]);

  // Mode changes, in the out file's positions: an interval where it was not "processed" is
  // unprocessed in the mic's time from its start until the next change, both shifted back by the
  // output delay.
  const std::vector<Json>& changes = processing["changes"].items();
  for (size_t i = 0; i < changes.size(); ++i) {
    if (static_cast<int>(changes[i]["output_delay_samples"].number()) != clip.live_output_delay) {
      error = base + ": the output delay changes within the recording";
      return false;
    }
    if (changes[i]["mode"].string() == "processed") continue;
    const double from = (changes[i]["position"].number() - delay) / clip.sample_rate;
    const double to = i + 1 < changes.size()
                          ? (changes[i + 1]["position"].number() - delay) / clip.sample_rate
                          : clip.seconds();
    clip.unprocessed.emplace_back(std::max(0.0, from), to);
  }
  return true;
}

bool RecordingSet::build(const std::string& name, Clip& clip, std::string& error) const {
  if (const Json* entry = find("recordings", name)) return load_recording(*entry, clip, error);
  const Json* recipe = find("synthetic", name);
  if (recipe == nullptr) {
    error = "no clip named " + name;
    return false;
  }
  const std::string type = (*recipe)["type"].string();

  if (type == "mix") {
    Clip near;
    if (!build((*recipe)["far"].string(), clip, error) ||
        !build((*recipe)["near"].string(), near, error))
      return false;
    if (near.sample_rate != clip.sample_rate) {
      error = name + ": the near-end and far-end recordings differ in sample rate";
      return false;
    }
    const size_t start = block_position((*recipe)["near_start"].number(), clip.sample_rate);
    clip.echo = clip.mic;
    clip.near_end.assign(clip.mic.size(), 0.0f);
    for (size_t n = start; n < clip.mic.size() && n - start < near.mic.size(); ++n) {
      clip.near_end[n] = near.mic[n - start];
      clip.mic[n] += clip.near_end[n];
    }
    clip.description = "mic = " + (*recipe)["far"].string() + " mic + " +
                       (*recipe)["near"].string() + " mic from " +
                       std::to_string((*recipe)["near_start"].number()) + " s; ref = " +
                       (*recipe)["far"].string() + " ref";
    clip.kind = "double-talk";
    clip.far_end_only = {{0.0, static_cast<double>(start) / clip.sample_rate}};
    clip.name = name;
    return true;
  }

  if (!build((*recipe)["source"].string(), clip, error)) return false;
  const int rate = clip.sample_rate;
  clip.description = name + " from " + (*recipe)["source"].string();
  clip.name = name;

  if (type == "mic-shift") {
    for (const Json& shift : (*recipe)["shifts"].items()) {
      const size_t at = block_position(shift["time"].number(), rate);
      const int samples = static_cast<int>(shift["samples"].number());
      if (at >= clip.mic.size()) continue;
      if (samples > 0) {
        clip.mic.insert(clip.mic.begin() + at, samples, 0.0f);
      } else {
        const size_t drop = std::min<size_t>(-samples, clip.mic.size() - at);
        clip.mic.erase(clip.mic.begin() + at, clip.mic.begin() + at + drop);
      }
      shift_events(clip, static_cast<double>(at) / rate, static_cast<double>(samples) / rate);
      clip.events.push_back(
          {static_cast<double>(at) / rate, "delay-jump",
           samples > 0 ? "synthetic: " + std::to_string(samples) + " zero samples inserted into the mic"
                       : "synthetic: " + std::to_string(-samples) + " mic samples dropped"});
    }
    trim_to_common_length(clip);
    std::sort(clip.events.begin(), clip.events.end(),
              [](const Event& a, const Event& b) { return a.time < b.time; });
    return true;
  }

  if (type == "gap") {
    // Applied from the last gap back, so earlier positions stay valid.
    std::vector<const Json*> gaps;
    for (const Json& gap : (*recipe)["gaps"].items()) gaps.push_back(&gap);
    std::sort(gaps.begin(), gaps.end(), [](const Json* a, const Json* b) {
      return (*a)["time"].number() > (*b)["time"].number();
    });
    for (const Json* gap : gaps) {
      const size_t at = block_position((*gap)["time"].number(), rate);
      const size_t cut = block_position((*gap)["seconds"].number(), rate);
      if (at + cut >= clip.mic.size()) continue;
      clip.mic.erase(clip.mic.begin() + at, clip.mic.begin() + at + cut);
      for (auto& r : clip.ref) r.erase(r.begin() + at, r.begin() + at + cut);
      const double at_s = static_cast<double>(at) / rate;
      shift_events(clip, at_s, -static_cast<double>(cut) / rate);
      std::string note = "synthetic: " + std::to_string(static_cast<double>(cut) / rate) +
                         " s of mic and reference cut";
      const int mic_shift = static_cast<int>((*gap)["mic_shift"].number());
      if (mic_shift > 0) {
        clip.mic.insert(clip.mic.begin() + at, mic_shift, 0.0f);
        note += ", then " + std::to_string(mic_shift) + " zero samples inserted into the mic";
      }
      clip.events.push_back({at_s, "pause", note});
    }
    trim_to_common_length(clip);
    std::sort(clip.events.begin(), clip.events.end(),
              [](const Event& a, const Event& b) { return a.time < b.time; });
    return true;
  }

  error = name + ": unknown synthetic type " + type;
  return false;
}

}  // namespace harness
