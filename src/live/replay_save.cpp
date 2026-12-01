#include "replay_save.h"

#include "resync_detector.h"
#include "wav_writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

namespace live {
namespace {

constexpr double kDiscontinuityMs = 50.0;
constexpr int kResyncMinBlocks = 2;
constexpr int kResyncMaxBlocks = 5;
constexpr const char* kHookModeName[] = {"pass-through", "processed", "bypass", "watchdog"};

std::string json_string(const std::string& s) {
  std::string out = "\"";
  for (const char ch : s) {
    if (ch == '"' || ch == '\\') {
      out += '\\';
      out += ch;
    } else if (static_cast<unsigned char>(ch) < 0x20) {
      char escaped[8];
      std::snprintf(escaped, sizeof escaped, "\\u%04x", ch);
      out += escaped;
    } else {
      out += ch;
    }
  }
  return out + "\"";
}

std::string number(double v, int decimals = 2) {
  if (std::isnan(v)) return "null";
  char text[32];
  std::snprintf(text, sizeof text, "%.*f", decimals, v);
  return text;
}

std::string number(const std::optional<double>& v) { return v ? number(*v, 1) : "null"; }

std::string local_time_text() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char text[32];
  std::snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond);
  return text;
}

struct Change {
  uint64_t position;
  probe::HookState state;
};

}  // namespace

ReplayResult save_replay(const probe::ReplayBuffer& buffer, double seconds,
                         const ReplayContext& context) {
  ReplayResult result;
  result.error = buffer.unavailable_reason();
  if (!result.error.empty()) return result;
  const probe::ReplayBuffer::Range range = buffer.newest(seconds);
  if (range.size() == 0) {
    result.error = "nothing captured yet";
    return result;
  }
  std::error_code ec;
  std::filesystem::create_directories(context.folder, ec);
  const std::filesystem::path base = context.folder / context.base_name;
  const char* const names[] = {"_mic.wav", "_ref.wav", "_out.wav"};
  vmec::WavWriter wav[probe::kStreams];
  for (int s = 0; s < probe::kStreams; ++s) {
    std::filesystem::path path = base;
    path += names[s];
    if (!wav[s].open(path, buffer.sample_rate(), probe::kCaptureChannels, result.error))
      return result;
  }

  const int block = buffer.block_frames();
  std::vector<float> planes[probe::kStreams][probe::kCaptureChannels];
  for (auto& stream : planes)
    for (auto& plane : stream) plane.assign(block, 0.0f);
  float* const mic[] = {planes[0][0].data(), planes[0][1].data()};
  float* const ref[] = {planes[1][0].data(), planes[1][1].data()};
  float* const out[] = {planes[2][0].data(), planes[2][1].data()};

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  vmec::ResyncDetector detector(kResyncMinBlocks, kResyncMaxBlocks);
  std::vector<std::pair<uint64_t, int>> resyncs;          // position, samples
  std::vector<std::pair<uint64_t, const char*>> anomalies;  // position, kind
  std::vector<std::pair<uint64_t, double>> pauses;        // position, gap ms
  std::vector<Change> changes;
  std::vector<uint64_t> markers;
  std::optional<uint32_t> markers_seen;
  int64_t first_qpc = 0, previous_qpc = 0;
  uint64_t complete = 0;

  for (uint64_t index = range.first; index < range.end; ++index) {
    probe::ReplayBuffer::CycleInfo info;
    buffer.read(index, mic, ref, out, info);
    const uint64_t position = (index - range.first) * block;
    for (int s = 0; s < probe::kStreams; ++s) {
      const float* const p[] = {planes[s][0].data(), planes[s][1].data()};
      if (!wav[s].write(p, block)) {
        result.error = "cannot write " + base.u8string() + names[s];
        return result;
      }
    }
    if (index == range.first) first_qpc = info.qpc;
    if (previous_qpc != 0) {
      const double gap_ms = (info.qpc - previous_qpc) * 1000.0 / frequency.QuadPart;
      if (gap_ms >= kDiscontinuityMs) pauses.emplace_back(position, gap_ms);
    }
    previous_qpc = info.qpc;
    if (info.has_in && info.has_out) ++complete;
    if (!info.has_in) anomalies.emplace_back(position, "mic missing (OUT without IN)");
    if (!info.has_out) anomalies.emplace_back(position, "reference missing (IN without OUT)");
    if (info.has_in) {
      const probe::HookState& h = info.hook;
      if (changes.empty() || h.mode != changes.back().state.mode ||
          h.stream_delay_ms != changes.back().state.stream_delay_ms ||
          h.output_delay_samples != changes.back().state.output_delay_samples)
        changes.push_back({position, h});
      if (markers_seen)
        for (uint32_t m = *markers_seen; m < h.markers; ++m) markers.push_back(position);
      markers_seen = h.markers;
    }
    const float* const mic_planes[] = {mic[0], mic[1]};
    if (detector.process(mic_planes, probe::kCaptureChannels, block) ==
        vmec::ResyncDetector::Event::kResync) {
      const int samples = detector.run_blocks() * block;
      resyncs.emplace_back(position - samples, samples);
    }
  }
  result.intact = buffer.intact(range.first);
  for (auto& w : wav)
    if (!w.close()) {
      result.error = "cannot finish " + w.path().u8string();
      return result;
    }

  const uint64_t frames = range.size() * block;
  result.seconds = static_cast<double>(frames) / buffer.sample_rate();
  result.resyncs = static_cast<int>(resyncs.size());
  result.anomalies = static_cast<int>(anomalies.size());
  result.pauses = static_cast<int>(pauses.size());

  const vmec::AecStats& a = context.aec_stats;
  std::ostringstream j;
  j << "{\n  \"format\": 1,\n  \"complete\": " << (result.intact ? "true" : "false") << ",\n";
  j << "  \"files\": {\"mic\": " << json_string(context.base_name + names[0])
    << ", \"ref\": " << json_string(context.base_name + names[1])
    << ", \"out\": " << json_string(context.base_name + names[2]) << "},\n";
  j << "  \"channels\": {\"mic\": {\"insert\": \"input\", \"indices\": [" << context.in_channels[0]
    << ", " << context.in_channels[1] << "]}, \"ref\": {\"insert\": \"output\", \"indices\": ["
    << context.out_channels[0] << ", " << context.out_channels[1]
    << "]}, \"out\": {\"insert\": \"input\", \"buffer\": \"write\", \"indices\": ["
    << context.in_channels[0] << ", " << context.in_channels[1] << "]}},\n";
  j << "  \"voicemeeter\": {\"type\": " << json_string(context.voicemeeter_type)
    << ", \"version\": " << json_string(context.voicemeeter_version)
    << ", \"remote_dll\": " << json_string(context.remote_dll)
    << ", \"remote_dll_version\": " << json_string(context.remote_dll_version) << "},\n";
  j << "  \"sample_rate\": " << buffer.sample_rate() << ",\n";
  j << "  \"samples_per_call\": " << block << ",\n";
  j << "  \"frames\": " << frames << ",\n";
  j << "  \"start\": {\"qpc\": " << first_qpc << ", \"qpc_frequency\": " << frequency.QuadPart
    << "},\n";
  j << "  \"alignment\": {\n";
  j << "    \"basis\": \"a cycle is an IN block and the OUT block after it (VoiceMeeter mixes the "
       "buses after the input inserts); mic[n] and ref[n] come from the same cycle\",\n";
  j << "    \"mic_to_ref_offset_samples\": 0,\n";
  j << "    \"cycles\": " << range.size() << ",\n";
  j << "    \"complete_cycles\": " << complete << ",\n";
  j << "    \"live_ref_delay_samples\": " << block << ",\n";
  j << "    \"live_ref_delay_basis\": \"the input insert of cycle c sees A1 up to cycle c-1; replay "
       "ref delayed by this many samples\"\n";
  j << "  },\n";
  j << "  \"discontinuities\": [";
  for (size_t i = 0; i < pauses.size(); ++i)
    j << (i ? ",\n" : "\n") << "    {\"position\": " << pauses[i].first
      << ", \"gap_ms\": " << number(pauses[i].second, 1) << "}";
  j << (pauses.empty() ? "" : "\n  ") << "],\n";
  j << "  \"processing\": {\n";
  j << "    \"basis\": \"out holds the input insert's mic channels as the block hook wrote them; "
       "out[n] corresponds to mic[n - output_delay_samples]\",\n";
  j << "    \"output_delay_samples\": "
    << (changes.empty() ? 0 : changes.front().state.output_delay_samples) << ",\n";
  j << "    \"changes\": [";
  for (size_t i = 0; i < changes.size(); ++i) {
    const probe::HookState& s = changes[i].state;
    j << (i ? ",\n" : "\n") << "      {\"position\": " << changes[i].position << ", \"mode\": \""
      << kHookModeName[static_cast<int>(s.mode)] << "\", \"stream_delay_ms\": "
      << s.stream_delay_ms << ", \"output_delay_samples\": " << s.output_delay_samples << "}";
  }
  j << (changes.empty() ? "" : "\n    ") << "],\n";
  j << "    \"markers\": [";
  for (size_t i = 0; i < markers.size(); ++i) j << (i ? ", " : "") << markers[i];
  j << "]\n  },\n";
  j << "  \"patch_insert_strip1\": " << json_string(context.patch_insert) << ",\n";
  j << "  \"replay\": {\n";
  j << "    \"saved\": " << json_string(local_time_text()) << ",\n";
  j << "    \"seconds\": " << number(result.seconds, 3) << ",\n";
  j << "    \"complete_basis\": \"false when the callback overwrote part of the window while it was "
       "saved\",\n";
  j << "    \"stream_delay\": {\"mode\": " << json_string(context.stream_delay_mode)
    << ", \"ms\": " << context.stream_delay_ms << ", \"filter_blocks\": " << context.filter_blocks
    << "},\n";
  j << "    \"aec3\": {\"erl_db\": " << number(a.erl_db) << ", \"erle_db\": " << number(a.erle_db)
    << ", \"divergent_filter_fraction\": " << number(a.divergent_filter_fraction)
    << ", \"delay_ms\": " << a.delay_ms << ", \"frames\": " << a.frames
    << ", \"resets\": " << a.resets << ", \"reconfigurations\": " << a.reconfigurations
    << ", \"filter_blocks\": " << a.filter_blocks << "},\n";
  j << "    \"echo_delay_ms\": {\"level\": " << number(context.echo_level_ms)
    << ", \"min\": " << number(context.echo_min_ms) << ", \"max\": "
    << number(context.echo_max_ms) << "},\n";
  j << "    \"resyncs\": [";
  for (size_t i = 0; i < resyncs.size(); ++i)
    j << (i ? ", " : "") << "{\"position\": " << resyncs[i].first
      << ", \"samples\": " << resyncs[i].second << "}";
  j << "],\n";
  j << "    \"anomalies\": [";
  for (size_t i = 0; i < anomalies.size(); ++i)
    j << (i ? ", " : "") << "{\"position\": " << anomalies[i].first
      << ", \"kind\": " << json_string(anomalies[i].second) << "}";
  j << "],\n";
  j << "    \"skipped_blocks\": " << buffer.skipped_blocks() << "\n";
  j << "  }\n}\n";

  result.sidecar = base;
  result.sidecar += ".json";
  result.manifest = base;
  result.manifest += "_set.json";
  {
    std::ofstream sidecar(result.sidecar, std::ios::binary | std::ios::trunc);
    sidecar << j.str();
    std::ofstream manifest(result.manifest, std::ios::binary | std::ios::trunc);
    manifest << "{\n  \"format\": 1,\n  \"convergence_seconds\": 5.0,\n  \"recordings\": [\n"
             << "    {\"name\": \"replay\", \"base\": " << json_string(context.base_name)
             << ", \"kind\": \"far-end\"}\n  ]\n}\n";
    if (!sidecar || !manifest) {
      result.error = "cannot write " + result.sidecar.u8string();
      return result;
    }
  }
  result.ok = true;
  return result;
}

}  // namespace live
