#include "capture_writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace probe {
namespace {

constexpr DWORD kPollMs = 10;
constexpr DWORD kFlushMs = 1000;
constexpr size_t kMaxListEntries = 1000;
// VoiceMeeter restarts (audio engine or application) send no callback event; they show up only
// as a pause between blocks.
constexpr double kDiscontinuityMs = 50.0;
constexpr const char* kStreamFile[kStreams] = {"mic", "ref", "out"};
constexpr const char* kHookModeName[] = {"pass-through", "processed", "bypass", "watchdog"};

std::string json_string(const std::string& s) {
  std::string out = "\"";
  for (const char ch : s) {
    switch (ch) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      default:
        if (static_cast<unsigned char>(ch) < 0x20) {
          char escaped[8];
          std::snprintf(escaped, sizeof(escaped), "\\u%04x", ch);
          out += escaped;
        } else {
          out += ch;
        }
    }
  }
  return out + "\"";
}

// UTC wall-clock time of a QueryPerformanceCounter value in the recent past, ISO 8601 with ms.
std::string utc_of_qpc(int64_t qpc, int64_t frequency) {
  FILETIME now_ft;
  LARGE_INTEGER now_qpc;
  GetSystemTimePreciseAsFileTime(&now_ft);
  QueryPerformanceCounter(&now_qpc);
  ULARGE_INTEGER t;
  t.LowPart = now_ft.dwLowDateTime;
  t.HighPart = now_ft.dwHighDateTime;
  t.QuadPart -= (now_qpc.QuadPart - qpc) * 10'000'000 / frequency;
  FILETIME ft{t.LowPart, t.HighPart};
  SYSTEMTIME st;
  FileTimeToSystemTime(&ft, &st);
  char text[32];
  std::snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", st.wYear, st.wMonth,
                st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  return text;
}

}  // namespace

CaptureWriter::CaptureWriter(Probe& probe, CaptureInfo info)
    : probe_(probe), info_(std::move(info)), streams_(probe.has_hook() ? kStreams : 2) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  qpc_frequency_ = f.QuadPart;
}

CaptureWriter::~CaptureWriter() { stop(); }

void CaptureWriter::start() { thread_ = std::thread([this] { run(); }); }

void CaptureWriter::stop() {
  stop_.store(true, std::memory_order_release);
  if (thread_.joinable()) thread_.join();
}

void CaptureWriter::run() {
  vmec::SpscRing<AudioBlock>& ring = *probe_.audio();
  ULONGLONG last_flush = GetTickCount64();
  for (;;) {
    const bool stopping = stop_.load(std::memory_order_acquire);
    while (const AudioBlock* block = ring.front()) {
      if (!failed()) handle(*block);
      ring.pop();
    }
    if (stopping) break;
    if (segment_ != nullptr && GetTickCount64() - last_flush >= kFlushMs) {
      last_flush = GetTickCount64();
      for (int s = 0; s < streams_; ++s)
        if (!segment_->wav[s].update_header()) fail("cannot update WAV headers of " + segment_->name);
      write_sidecar(false);
    }
    Sleep(kPollMs);
  }
  close_segment();
}

void CaptureWriter::handle(const AudioBlock& block) {
  if (segment_ != nullptr &&
      (block.segment != segment_->id || block.sample_rate != segment_->sample_rate ||
       block.frames != segment_->frames_per_call))
    close_segment();
  if (segment_ == nullptr && !open_segment(block)) return;
  Segment& seg = *segment_;
  const int s = static_cast<int>(block.stream);
  if (s >= streams_) return;

  if (block.cycle != seg.current_cycle) {
    end_cycle();
    seg.current_cycle = block.cycle;
  }
  // A Processed block repeats its In block's cycle, time and nnn.
  if (block.stream != Stream::Processed) {
    if (!seg.cycle_seen[0] && !seg.cycle_seen[1]) ++seg.cycles;
    if (block.stream == Stream::In) {
      seg.cycle_in_qpc = block.qpc;
    } else if (seg.cycle_seen[static_cast<int>(Stream::In)]) {
      const double us = (block.qpc - seg.cycle_in_qpc) * 1e6 / qpc_frequency_;
      seg.in_to_out_sum_us += us;
      seg.in_to_out_max_us = std::max(seg.in_to_out_max_us, us);
    }
    const double gap_ms = (block.qpc - seg.last_qpc) * 1000.0 / qpc_frequency_;
    if (seg.last_qpc != 0 && gap_ms >= kDiscontinuityMs &&
        seg.discontinuities.size() < kMaxListEntries)
      seg.discontinuities.push_back({(block.cycle - seg.first_cycle) * seg.frames_per_call, gap_ms});
    seg.last_qpc = block.qpc;
    seg.cycle_seen[s] = true;
    ++seg.nnn[block.nnn];
  }
  seg.ring_drops = block.ring_drops;
  seg.oversize = block.oversize;

  const uint64_t target = (block.cycle - seg.first_cycle) * seg.frames_per_call;
  const uint64_t written = seg.wav[s].frames_written();
  if (written > target) {
    ++seg.duplicate_blocks;
    return;
  }
  if (written < target && !zero_fill(block.stream, target - written, "missing block")) return;

  if (!seg.has_position_origin[s]) {
    seg.position_origin[s] = block.position - target;
    seg.has_position_origin[s] = true;
  } else if (block.position - seg.position_origin[s] != target) {
    ++seg.position_mismatches;
    seg.position_origin[s] = block.position - target;
  }
  if (block.stream == Stream::Processed) track_hook_state(block, target);

  const float* planes[kCaptureChannels] = {block.samples[0], block.samples[1]};
  if (!seg.wav[s].write(planes, block.frames)) {
    fail("cannot write " + seg.wav[s].path().string());
    return;
  }
  const uint64_t frames = std::min(seg.wav[0].frames_written(), seg.wav[1].frames_written());
  seconds_.store(seconds_closed_ + static_cast<double>(frames) / seg.sample_rate,
                 std::memory_order_relaxed);
}

bool CaptureWriter::open_segment(const AudioBlock& block) {
  auto seg = std::make_unique<Segment>();
  seg->id = block.segment;
  seg->file_index = ++files_opened_;
  seg->name = info_.base_name;
  if (seg->file_index > 1) seg->name += "_" + std::to_string(seg->file_index);
  seg->sample_rate = block.sample_rate;
  seg->frames_per_call = block.frames;
  seg->first_cycle = block.cycle;
  seg->current_cycle = block.cycle;
  seg->start_qpc = block.qpc;
  seg->start_utc = utc_of_qpc(block.qpc, qpc_frequency_);

  for (int s = 0; s < streams_; ++s) {
    std::string error;
    const auto path = info_.out_dir / (seg->name + "_" + kStreamFile[s] + ".wav");
    if (!seg->wav[s].open(path, block.sample_rate, kCaptureChannels, error)) {
      fail(error);
      return false;
    }
  }
  std::printf("capture: recording %s_{%s}.wav (%d Hz, %d samples per call)\n", seg->name.c_str(),
              streams_ == kStreams ? "mic,ref,out" : "mic,ref", seg->sample_rate,
              seg->frames_per_call);
  std::fflush(stdout);
  segment_ = std::move(seg);
  return true;
}

void CaptureWriter::end_cycle() {
  Segment& seg = *segment_;
  if (seg.cycle_seen[0] && seg.cycle_seen[1])
    ++seg.complete_cycles;
  else if (seg.cycle_seen[0])
    ++seg.in_only_cycles;
  else if (seg.cycle_seen[1])
    ++seg.out_only_cycles;
  seg.cycle_seen[0] = seg.cycle_seen[1] = false;
}

bool CaptureWriter::zero_fill(Stream stream, uint64_t frames, const char* reason) {
  Segment& seg = *segment_;
  const int s = static_cast<int>(stream);
  if (seg.fills.size() < kMaxListEntries)
    seg.fills.push_back({stream, seg.wav[s].frames_written(), frames, reason});
  else
    ++seg.fills_omitted;
  seg.fill_frames[s] += frames;
  if (!seg.wav[s].write_silence(frames)) {
    fail("cannot write " + seg.wav[s].path().string());
    return false;
  }
  return true;
}

void CaptureWriter::track_hook_state(const AudioBlock& block, uint64_t position) {
  Segment& seg = *segment_;
  const HookState& now = block.hook;
  const HookState& was = seg.hook_state;
  if (seg.has_hook_state && now.markers > was.markers) {
    for (uint32_t m = was.markers; m < now.markers && seg.markers.size() < kMaxListEntries; ++m)
      seg.markers.push_back(position);
  }
  if (!seg.has_hook_state || now.mode != was.mode || now.stream_delay_ms != was.stream_delay_ms ||
      now.output_delay_samples != was.output_delay_samples) {
    if (seg.hook_changes.size() < kMaxListEntries)
      seg.hook_changes.push_back({position, now});
    else
      ++seg.hook_changes_omitted;
  }
  seg.hook_state = now;
  seg.has_hook_state = true;
}

void CaptureWriter::close_segment() {
  if (segment_ == nullptr) return;
  Segment& seg = *segment_;
  end_cycle();
  if (!failed()) {
    uint64_t length = 0;
    for (int s = 0; s < streams_; ++s) length = std::max(length, seg.wav[s].frames_written());
    for (int s = 0; s < streams_; ++s) {
      const uint64_t written = seg.wav[s].frames_written();
      if (written < length) zero_fill(static_cast<Stream>(s), length - written, "end padding");
    }
  }
  for (int s = 0; s < streams_; ++s)
    if (!seg.wav[s].close()) fail("cannot finalize " + seg.wav[s].path().string());
  write_sidecar(true);

  const double seconds = static_cast<double>(seg.wav[0].frames_written()) / seg.sample_rate;
  seconds_closed_ += seconds;
  seconds_.store(seconds_closed_, std::memory_order_relaxed);
  std::printf("capture: closed %s, %.1f s, %llu zero-filled mic / %llu ref", seg.name.c_str(),
              seconds, static_cast<unsigned long long>(seg.fill_frames[0]),
              static_cast<unsigned long long>(seg.fill_frames[1]));
  if (streams_ == kStreams)
    std::printf(" / %llu out", static_cast<unsigned long long>(seg.fill_frames[2]));
  std::printf(" samples\n");
  std::fflush(stdout);
  segment_.reset();
}

void CaptureWriter::write_sidecar(bool final) {
  const Segment& seg = *segment_;
  char in_to_out[64];
  std::snprintf(in_to_out, sizeof(in_to_out), "{\"mean\": %.1f, \"max\": %.1f}",
                seg.complete_cycles ? seg.in_to_out_sum_us / seg.complete_cycles : 0.0,
                seg.in_to_out_max_us);

  std::ostringstream j;
  j << "{\n";
  j << "  \"format\": 1,\n";
  j << "  \"complete\": " << (final ? "true" : "false") << ",\n";
  const bool processed = streams_ == kStreams;
  j << "  \"files\": {\"mic\": " << json_string(seg.wav[0].path().filename().string())
    << ", \"ref\": " << json_string(seg.wav[1].path().filename().string());
  if (processed) j << ", \"out\": " << json_string(seg.wav[2].path().filename().string());
  j << "},\n";
  j << "  \"channels\": {\"mic\": {\"insert\": \"input\", \"indices\": [" << info_.in_channels[0]
    << ", " << info_.in_channels[1] << "]}, \"ref\": {\"insert\": \"output\", \"indices\": ["
    << info_.out_channels[0] << ", " << info_.out_channels[1] << "]}";
  if (processed)
    j << ", \"out\": {\"insert\": \"input\", \"buffer\": \"write\", \"indices\": ["
      << info_.in_channels[0] << ", " << info_.in_channels[1] << "]}";
  j << "},\n";
  j << "  \"voicemeeter\": {\"type\": " << json_string(info_.voicemeeter_type)
    << ", \"version\": " << json_string(info_.voicemeeter_version)
    << ", \"remote_dll\": " << json_string(info_.remote_dll)
    << ", \"remote_dll_version\": " << json_string(info_.remote_dll_version) << "},\n";
  j << "  \"sample_rate\": " << seg.sample_rate << ",\n";
  j << "  \"samples_per_call\": " << seg.frames_per_call << ",\n";
  j << "  \"frames\": " << std::min(seg.wav[0].frames_written(), seg.wav[1].frames_written())
    << ",\n";
  j << "  \"start\": {\"qpc\": " << seg.start_qpc << ", \"qpc_frequency\": " << qpc_frequency_
    << ", \"utc\": " << json_string(seg.start_utc) << "},\n";
  j << "  \"alignment\": {\n";
  j << "    \"basis\": \"a cycle is an IN block and the OUT block after it (VoiceMeeter mixes the "
       "buses after the input inserts); mic[n] and ref[n] come from the same cycle\",\n";
  j << "    \"mic_to_ref_offset_samples\": 0,\n";
  j << "    \"cycles\": " << seg.cycles << ",\n";
  j << "    \"complete_cycles\": " << seg.complete_cycles << ",\n";
  j << "    \"in_only_cycles\": " << seg.in_only_cycles << ",\n";
  j << "    \"out_only_cycles\": " << seg.out_only_cycles << ",\n";
  j << "    \"in_to_out_us\": " << in_to_out << ",\n";
  j << "    \"live_ref_delay_samples\": " << seg.frames_per_call << ",\n";
  j << "    \"live_ref_delay_basis\": \"the input insert of cycle c sees A1 up to cycle c-1; replay "
       "ref delayed by this many samples\",\n";
  j << "    \"position_mismatches\": " << seg.position_mismatches << ",\n";
  j << "    \"duplicate_blocks\": " << seg.duplicate_blocks << "\n";
  j << "  },\n";
  j << "  \"nnn\": {";
  for (auto it = seg.nnn.begin(); it != seg.nnn.end(); ++it)
    j << (it == seg.nnn.begin() ? "" : ", ") << "\"" << it->first << "\": " << it->second;
  j << "},\n";
  j << "  \"drops\": {\"audio_ring_full\": " << seg.ring_drops
    << ", \"oversize_blocks\": " << seg.oversize << "},\n";
  j << "  \"zero_fill_samples\": {\"mic\": " << seg.fill_frames[0]
    << ", \"ref\": " << seg.fill_frames[1];
  if (processed) j << ", \"out\": " << seg.fill_frames[2];
  j << "},\n";
  j << "  \"zero_fill_entries_omitted\": " << seg.fills_omitted << ",\n";
  j << "  \"zero_fill\": [";
  for (size_t i = 0; i < seg.fills.size(); ++i) {
    const ZeroFill& f = seg.fills[i];
    j << (i == 0 ? "\n" : ",\n") << "    {\"stream\": \"" << kStreamFile[static_cast<int>(f.stream)]
      << "\", \"position\": " << f.position << ", \"samples\": " << f.frames
      << ", \"reason\": \"" << f.reason << "\"}";
  }
  j << (seg.fills.empty() ? "" : "\n  ") << "],\n";
  j << "  \"discontinuities\": [";
  for (size_t i = 0; i < seg.discontinuities.size(); ++i) {
    const Discontinuity& d = seg.discontinuities[i];
    char gap[32];
    std::snprintf(gap, sizeof(gap), "%.1f", d.gap_ms);
    j << (i == 0 ? "\n" : ",\n") << "    {\"position\": " << d.position << ", \"gap_ms\": " << gap
      << "}";
  }
  j << (seg.discontinuities.empty() ? "" : "\n  ") << "],\n";
  if (processed) {
    j << "  \"processing\": {\n";
    j << "    \"basis\": \"out holds the input insert's mic channels as the block hook wrote them; "
         "out[n] corresponds to mic[n - output_delay_samples]\",\n";
    j << "    \"output_delay_samples\": "
      << (seg.hook_changes.empty() ? 0 : seg.hook_changes.front().state.output_delay_samples)
      << ",\n";
    j << "    \"changes_omitted\": " << seg.hook_changes_omitted << ",\n";
    j << "    \"changes\": [";
    for (size_t i = 0; i < seg.hook_changes.size(); ++i) {
      const HookChange& c = seg.hook_changes[i];
      j << (i == 0 ? "\n" : ",\n") << "      {\"position\": " << c.position << ", \"mode\": \""
        << kHookModeName[static_cast<int>(c.state.mode)]
        << "\", \"stream_delay_ms\": " << c.state.stream_delay_ms
        << ", \"output_delay_samples\": " << c.state.output_delay_samples << "}";
    }
    j << (seg.hook_changes.empty() ? "" : "\n    ") << "],\n";
    j << "    \"markers\": [";
    for (size_t i = 0; i < seg.markers.size(); ++i) j << (i == 0 ? "" : ", ") << seg.markers[i];
    j << "]\n";
    j << "  },\n";
  }
  j << "  \"patch_insert_strip1\": " << json_string(info_.patch_insert) << ",\n";
  j << "  \"insert_test\": " << (info_.insert_test ? "true" : "false") << "\n";
  j << "}\n";

  const auto path = info_.out_dir / (seg.name + ".json");
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << j.str();
  if (!out) fail("cannot write " + path.string());
}

void CaptureWriter::fail(const std::string& message) {
  if (!failed_.exchange(true)) {
    std::fprintf(stderr, "capture: %s; recording stopped\n", message.c_str());
    std::fflush(stderr);
  }
}

}  // namespace probe
