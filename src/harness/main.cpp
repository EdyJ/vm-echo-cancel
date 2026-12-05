// aec_harness: runs the M2 recording set through AecProcessor as the live add-on would, and writes
// listening files and metrics. See README.md.

#include "analysis.h"
#include "clips.h"
#include "settings_keys.h"
#include "wav_writer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

void usage() {
  std::printf(
      "usage: aec_harness [--captures DIR] [--manifest FILE] [--out DIR] [--clips A,B,...]\n"
      "                   [--preset NAME] [--set KEY=VALUE]... [--live] [--no-audio] [--list]\n"
      "                   [--keys]\n"
      "\n"
      "  --captures DIR   recordings and sidecars (default: captures)\n"
      "  --manifest FILE  recording set (default: src/harness/recording_set.json)\n"
      "  --out DIR        output directory (default: build/m2/<preset>, or build/m3/live)\n"
      "  --clips LIST     comma-separated clip names (default: all)\n"
      "  --preset NAME    starting settings:");
  for (const auto& p : harness::preset_names()) std::printf(" %s", p.c_str());
  std::printf(
      " (default: recommended)\n"
      "  --set KEY=VALUE  change one setting after the preset; repeatable\n"
      "  --live           measure vm_aec's recorded output instead of processing the clips\n"
      "  --no-audio       metrics only, no WAV files\n"
      "  --list           list the clips and exit\n"
      "  --keys           list the settings with their values and exit\n");
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> parts;
  std::stringstream ss(s);
  for (std::string part; std::getline(ss, part, sep);)
    if (!part.empty()) parts.push_back(part);
  return parts;
}

std::string number(double v, int decimals = 2) {
  if (std::isnan(v)) return "null";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
  return buf;
}

std::string cell(double v, int decimals = 1) { return std::isnan(v) ? "–" : number(v, decimals); }

std::string json_string(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}

std::string values_json(const harness::Values& values) {
  std::string out = "{";
  for (size_t i = 0; i < values.size(); ++i)
    out += (i ? ", " : "") + json_string(values[i].first) + ": " + number(values[i].second, 3);
  return out + "}";
}

std::string metrics_json(const harness::Clip& clip, const harness::Processed& p,
                         const harness::ClipMetrics& m) {
  std::string out = "{\n  \"clip\": " + json_string(clip.name) + ",\n  \"kind\": " +
                    json_string(clip.kind) + ",\n  \"source\": " + json_string(clip.description) +
                    ",\n  \"seconds\": " + number(clip.seconds(), 3) +
                    ",\n  \"live_ref_delay_samples\": " + std::to_string(clip.live_ref_delay) +
                    ",\n  \"latency_samples\": " + std::to_string(p.latency_samples) +
                    ",\n  \"engine_delay_samples\": " + std::to_string(p.engine_delay_samples) +
                    ",\n  \"resets\": " + std::to_string(p.resets) +
                    ",\n  \"apm_errors\": " + std::to_string(p.apm_errors) +
                    ",\n  \"processing_realtime_factor\": " + number(p.seconds_per_audio_second, 4) +
                    ",\n  \"block_us\": {\"mean\": " + number(p.block_us_mean, 1) +
                    ", \"p99.9\": " + number(p.block_us_p999, 1) +
                    ", \"max\": " + number(p.block_us_max, 1) + "}" +
                    ",\n  \"sections\": {";
  for (size_t i = 0; i < m.sections.size(); ++i)
    out += std::string(i ? "," : "") + "\n    " + json_string(m.sections[i].first) + ": " +
           values_json(m.sections[i].second);
  out += "\n  },\n  \"events\": [";
  for (size_t i = 0; i < m.events.size(); ++i) {
    const auto& e = m.events[i];
    out += std::string(i ? "," : "") + "\n    {\"time\": " + number(e.event.time, 3) +
           ", \"type\": " + json_string(e.event.type) + ", \"note\": " +
           json_string(e.event.note) + ", \"metrics\": " + values_json(e.values) + "}";
  }
  return out + "\n  ]\n}\n";
}

bool write_mono(const fs::path& path, const std::vector<float>& x, int rate, std::string& error) {
  vmec::WavWriter w;
  const float* planes[] = {x.data()};
  return w.open(path, rate, 1, error) && w.write(planes, x.size()) && w.close();
}

// The live output recorded by vm_aec, already aligned with the mic. It has no linear output or
// AEC3 metrics per frame; latency_samples holds the whole output delay.
harness::Processed live_processed(const harness::Clip& clip) {
  harness::Processed p;
  p.out = clip.live_out;
  p.latency_samples = clip.live_output_delay;
  return p;
}

bool write_audio(const fs::path& dir, const harness::Clip& clip, const harness::Processed& p,
                 std::string& error) {
  vmec::WavWriter ab;
  const float* planes[] = {clip.mic.data(), p.out.data()};
  if (!write_mono(dir / "in.wav", clip.mic, clip.sample_rate, error) ||
      !write_mono(dir / "out.wav", p.out, clip.sample_rate, error) ||
      (!p.linear.empty() && !write_mono(dir / "linear.wav", p.linear, 16000, error)) ||
      !ab.open(dir / "ab.wav", clip.sample_rate, 2, error) || !ab.write(planes, clip.mic.size()) ||
      !ab.close())
    return false;
  if (clip.has_ground_truth() &&
      !write_mono(dir / "near.wav", clip.near_end, clip.sample_rate, error))
    return false;
  if (!p.aec_out.empty() && !write_mono(dir / "aec.wav", p.aec_out, clip.sample_rate, error))
    return false;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  fs::path captures = "captures", manifest = "src/harness/recording_set.json", out_dir;
  std::string preset = "recommended";
  std::vector<std::string> sets, only;
  bool audio = true, list = false, keys = false, live = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::printf("%s needs a value\n", a.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--captures") captures = next();
    else if (a == "--manifest") manifest = next();
    else if (a == "--out") out_dir = next();
    else if (a == "--clips") only = split(next(), ',');
    else if (a == "--preset") preset = next();
    else if (a == "--set") sets.push_back(next());
    else if (a == "--live") live = true;
    else if (a == "--no-audio") audio = false;
    else if (a == "--list") list = true;
    else if (a == "--keys") keys = true;
    else {
      usage();
      return a == "--help" || a == "-h" ? 0 : 2;
    }
  }

  std::string error;
  vmec::AecSettings settings;
  if (!harness::apply_preset(settings, preset, error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  for (const auto& s : sets)
    if (!harness::apply_setting(settings, s, error)) {
      std::printf("%s\n", error.c_str());
      return 2;
    }
  if (keys) {
    for (const auto& line : harness::describe_keys(settings)) std::printf("%s\n", line.c_str());
    return 0;
  }

  harness::RecordingSet set;
  if (!set.load(manifest, captures, error)) {
    std::printf("%s\n", error.c_str());
    return 1;
  }
  if (list) {
    for (const auto& name : set.names()) std::printf("%s\n", name.c_str());
    return 0;
  }
  if (only.empty()) only = set.names();
  if (out_dir.empty()) out_dir = live ? fs::path("build") / "m3" / "live" : fs::path("build") / "m2" / preset;
  fs::create_directories(out_dir);

  // The mic noise floor from the set's near-end recording; a set without one, such as a vm_aec
  // replay's, takes each clip's own.
  harness::Clip nearend;
  std::optional<double> set_floor;
  if (set.build("nearend", nearend, error))
    set_floor = harness::noise_floor_dbfs(nearend);
  else
    std::printf("noise floor: %s; using each clip's own\n", error.c_str());

  const std::vector<std::string> changes = harness::describe_changes(settings);
  {
    std::ofstream s(out_dir / "settings.txt");
    s << "preset=" << preset << "\n";
    for (const auto& line : changes) s << line << "\n";
  }

  std::string far_rows, near_rows, event_rows, ns_rows, echo_rows, cpu_rows, all_json = "[\n";
  bool first_json = true;
  int failures = 0;
  for (const auto& name : only) {
    harness::Clip clip;
    if (!set.build(name, clip, error)) {
      std::printf("%s: %s\n", name.c_str(), error.c_str());
      ++failures;
      continue;
    }
    if (live && clip.live_out.empty()) {
      std::printf("%s: no live output (not a vm_aec recording)\n", name.c_str());
      ++failures;
      continue;
    }
    const fs::path dir = out_dir / name;
    fs::create_directories(dir);
    const harness::Processed p = live ? live_processed(clip) : harness::process_clip(clip, settings);
    const double floor = set_floor ? *set_floor : harness::noise_floor_dbfs(clip);
    harness::ClipMetrics m =
        harness::analyze(clip, p, set.convergence_seconds(), floor, dir / "timeseries.csv");
    // With noise suppression, the same metrics on AEC3's output before it, as "aec <section>".
    if (!p.aec_out.empty()) {
      const harness::ClipMetrics a =
          harness::analyze(clip, harness::aec_only(p), set.convergence_seconds(), floor, {});
      for (const auto& [section, values] : a.sections) m.sections.emplace_back("aec " + section, values);
    }
    const std::string json = metrics_json(clip, p, m);
    std::ofstream(dir / "metrics.json") << json;
    all_json += (first_json ? "" : ",\n") + json;
    first_json = false;
    if (audio && !write_audio(dir, clip, p, error)) {
      std::printf("%s: %s\n", name.c_str(), error.c_str());
      ++failures;
    }

    std::printf("%-16s %6.1f s  ERLE %5s dB (p10 %5s)  linear 0-8k %5s / final %5s  "
                "above floor %5s dB  loud %4s%%",
                name.c_str(), clip.seconds(), cell(m.get("far", "erle_db")).c_str(),
                cell(m.get("far", "erle_1s_p10_db")).c_str(),
                cell(m.get("far", "erle_linear_lowband_db")).c_str(),
                cell(m.get("far", "erle_lowband_db")).c_str(),
                cell(m.get("far", "out_above_floor_db")).c_str(),
                cell(100 * m.get("far", "loud_100ms_fraction"), 0).c_str());
    if (clip.has_ground_truth())
      std::printf("  near att %s (p90 %s) dB  STOI %s (mic %s)",
                  cell(m.get("dt", "near_attenuation_db")).c_str(),
                  cell(m.get("dt", "near_attenuation_p90_db")).c_str(),
                  cell(m.get("dt", "stoi_out"), 3).c_str(), cell(m.get("dt", "stoi_mic"), 3).c_str());
    if (clip.kind == "near-end")
      std::printf("  near gain %s dB  STOI %s", cell(m.get("near", "near_gain_db")).c_str(),
                  cell(m.get("near", "stoi_out_vs_mic"), 3).c_str());
    std::printf("\n");

    if (m.get("far", "seconds") > 0)
      far_rows += "| " + name + " | " + cell(m.get("far", "seconds"), 0) + " | " +
                  cell(m.get("far", "erle_db")) + " | " + cell(m.get("far", "erle_1s_p10_db")) +
                  " | " + cell(m.get("far", "erle_linear_lowband_db")) + " | " +
                  cell(m.get("far", "erle_lowband_db")) + " | " +
                  cell(m.get("far", "erle_highband_db")) + " | " +
                  cell(m.get("far", "out_above_floor_db")) + " | " +
                  cell(100 * m.get("far", "loud_100ms_fraction"), 0) + " | " +
                  cell(m.get("init", "converge_s")) + " | " +
                  cell(m.get("far", "aec3_erle_median_db")) + " |\n";
    if (clip.has_ground_truth())
      near_rows += "| " + name + " | " + cell(m.get("dt", "near_attenuation_db")) + " | " +
                   cell(m.get("dt", "near_attenuation_p50_db")) + " | " +
                   cell(m.get("dt", "near_attenuation_p90_db")) + " | " +
                   cell(m.get("dt", "lsd_db")) + " | " + cell(m.get("dt", "stoi_out"), 3) +
                   " | " + cell(m.get("dt", "stoi_mic"), 3) + " |\n";
    if (clip.kind == "near-end")
      near_rows += "| " + name + " (near-end only) | " + cell(-m.get("near", "near_gain_db")) +
                   " | | | | " + cell(m.get("near", "stoi_out_vs_mic"), 3) + " | 1 |\n";
    if (clip.kind == "double-talk" && !clip.has_ground_truth())
      near_rows += "| " + name + " (talk segments, out/mic incl. echo) | " +
                   cell(-m.get("talk", "talk_level_change_db")) + " | | | | | |\n";
    for (const auto& [section, values] : m.sections) {
      if (section.rfind("ns", 0) != 0) continue;
      auto v = [&](const char* key) { return m.get(section, key); };
      ns_rows += "| " + name + (section.size() > 2 ? " / " + section.substr(3) : "") + " | " +
                 cell(v("seconds"), 0) + " | " + cell(v("quiet_change_db")) + " | " +
                 cell(v("noise_aec_dbfs")) + " | " + cell(v("noise_out_dbfs")) + " | " +
                 cell(v("noise_change_db")) + " | " + cell(v("noise_p95_change_db")) + " | " +
                 cell(v("speech_change_db")) + " | " + cell(v("far_change_db")) + " | " +
                 cell(v("stoi_vs_aec"), 3) + " |\n";
    }
    if (!p.aec_out.empty() && (m.get("far", "seconds") > 0 || clip.has_ground_truth()))
      echo_rows += "| " + name + " | " + cell(m.get("aec far", "out_above_floor_db")) + " | " +
                   cell(m.get("far", "out_above_floor_db")) + " | " +
                   cell(100 * m.get("aec far", "loud_100ms_fraction"), 0) + " | " +
                   cell(100 * m.get("far", "loud_100ms_fraction"), 0) + " | " +
                   cell(m.get("aec dt", "near_attenuation_db")) + " | " +
                   cell(m.get("dt", "near_attenuation_db")) + " | " +
                   cell(m.get("aec dt", "near_attenuation_p90_db")) + " | " +
                   cell(m.get("dt", "near_attenuation_p90_db")) + " | " +
                   cell(m.get("aec dt", "stoi_out"), 3) + " | " + cell(m.get("dt", "stoi_out"), 3) +
                   " |\n";
    if (!live)
      cpu_rows += "| " + name + " | " + cell(p.block_us_mean) + " | " + cell(p.block_us_p999) +
                " | " + cell(p.block_us_max) + " |\n";
    for (const auto& e : m.events) {
      auto v = [&](const char* key) {
        for (const auto& [k, x] : e.values)
          if (k == key) return x;
        return std::nan("");
      };
      event_rows += "| " + name + " | " + cell(e.event.time, 2) + " | " + e.event.type + " | " +
                    cell(v("erle_before_db")) + " | " + cell(v("erle_after_db")) + " | " +
                    cell(v("reconverge_s")) + " | " + cell(v("leak_peak_above_residual_db")) +
                    " | " + cell(v("leak_loud_s")) + " |\n";
    }
  }
  std::ofstream(out_dir / "metrics.json") << all_json << "\n]\n";

  std::ofstream md(out_dir / "summary.md");
  if (live)
    md << "# AEC harness: live output recorded by vm_aec\n\n";
  else
    md << "# AEC harness: preset `" << preset << "`\n\n";
  md << "Settings changed from AecSettings{}:" << (changes.empty() ? " none" : "") << "\n\n";
  for (const auto& line : changes) md << "- `" << line << "`\n";
  if (set_floor)
    md << "\nMic noise floor (nearend, 10th percentile of 100 ms levels above 100 Hz): "
       << cell(*set_floor) << " dBFS.\n\n";
  else
    md << "\nMic noise floor: each clip's own (10th percentile of 100 ms levels above 100 Hz).\n\n";
  md << "## Far-end only\n\n"
        "| clip | s | ERLE dB | 1 s p10 | linear 0-8k | final 0-8k | final >8k | out above floor "
        "dB | loud 100 ms % | converge s | AEC3 ERLE |\n"
        "|---|---|---|---|---|---|---|---|---|---|---|\n"
     << far_rows;
  md << "\n## Near end\n\n"
        "| clip | attenuation dB | p50 | p90 | LSD dB | STOI out | STOI mic |\n"
        "|---|---|---|---|---|---|---|\n"
     << near_rows;
  md << "\n## Events\n\n"
        "| clip | t s | type | ERLE before | ERLE after | reconverge s | leak peak above residual "
        "dB | loud s |\n"
        "|---|---|---|---|---|---|---|---|\n"
     << event_rows;
  if (!ns_rows.empty()) {
    md << "\n## Noise suppression against AEC3's output before it\n\n"
          "Level changes in dB, above 100 Hz. Quiet: no reference, within 3 dB of the 10th "
          "percentile of AEC3's output. Noise: no reference and no annotated near end (p95: of its "
          "100 ms levels). Speech: annotated near end, 10 dB above that percentile. Far: far-end "
          "only, as above.\n\n"
          "| clip / segment | s | quiet | noise dBFS before | after | noise | noise p95 | speech | "
          "far | STOI vs AEC |\n"
          "|---|---|---|---|---|---|---|---|---|---|\n"
       << ns_rows;
    md << "\n## Echo with and without noise suppression\n\n"
          "| clip | above floor dB, AEC | NS | loud %, AEC | NS | near attenuation dB, AEC | NS | "
          "p90, AEC | NS | STOI, AEC | NS |\n"
          "|---|---|---|---|---|---|---|---|---|---|---|\n"
       << echo_rows;
  }
  if (!cpu_rows.empty())
    md << "\n## Processing time per 192-sample block (budget 4000 µs)\n\n"
          "| clip | mean µs | p99.9 | max |\n"
          "|---|---|---|---|\n"
       << cpu_rows;
  std::printf("wrote %s\n", (out_dir / "summary.md").string().c_str());
  return failures ? 1 : 0;
}
