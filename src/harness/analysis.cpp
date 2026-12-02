#include "analysis.h"

#include "dsp.h"
#include "stoi.h"

#include <share.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>

namespace harness {
namespace {

using vmec::energy;
using vmec::gcc_phat_delay;
using vmec::hann;
using vmec::highpass;
using vmec::power_spectrum;
using vmec::resample;
using vmec::to_db;

constexpr int kBlock = 192;
constexpr int kLowRate = 16000;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Reference activity: mean square above -60 dBFS within the last 80 ms, which covers the echo
// delay (54-75 ms on the reference machine).
constexpr double kFarActivePower = 1e-6;
constexpr int kFarActiveLookbackFrames = 8;
// Levels and echo reduction are measured above this frequency: the C270 picks up low-frequency
// rumble (41% of the near-end recording's energy is below 150 Hz) that APM's high-pass removes.
constexpr double kAnalysisHighpassHz = 100.0;
// Margins around annotated boundaries and events.
constexpr double kGuardSeconds = 0.5;
constexpr double kEventSettleSeconds = 10.0;
constexpr double kAudibleMarginDb = 6.0;

class Recorder final : public vmec::AecFrameTap {
 public:
  Recorder(const vmec::AecProcessor& processor, Processed& result)
      : processor_(processor), result_(result) {}

  void on_frame(const vmec::AecFrame& frame) override {
    if (record_aec_out)
      aec_out.insert(aec_out.end(), frame.aec_out, frame.aec_out + processor_.frame_samples());
    if (frame.linear)
      result_.linear.insert(result_.linear.end(), frame.linear,
                            frame.linear + vmec::AecProcessor::kLinearSamples);
    else
      result_.linear.insert(result_.linear.end(), vmec::AecProcessor::kLinearSamples, 0.0f);
    const vmec::AecStats stats = processor_.stats();
    result_.frames.push_back({static_cast<float>(stats.erl_db),
                              static_cast<float>(stats.erle_db), stats.delay_ms});
  }

  bool record_aec_out = false;
  std::vector<float> aec_out;  // AEC3's output before noise suppression, before the FIFO

 private:
  const vmec::AecProcessor& processor_;
  Processed& result_;
};

double percentile(std::vector<double> v, double p) {
  if (v.empty()) return kNaN;
  const size_t k = static_cast<size_t>(std::clamp(p, 0.0, 1.0) * (v.size() - 1));
  std::nth_element(v.begin(), v.begin() + k, v.end());
  return v[k];
}

double ratio_db(double numerator, double denominator) {
  if (numerator <= 0 || denominator <= 0) return kNaN;
  return 10.0 * std::log10(numerator / denominator);
}

// Per-10 ms-frame signal powers (mean squares) and activity flags.
struct Frames {
  size_t count = 0;
  double seconds_per_frame = 0.01;
  std::vector<double> mic, out, ref, near, mic_low, out_low, linear;
  std::vector<char> far_active, near_present, near_active, far_only;

  double time(size_t f) const { return f * seconds_per_frame; }
  size_t frame_at(double seconds) const {
    return static_cast<size_t>(std::max(0.0, seconds) / seconds_per_frame);
  }
};

std::vector<double> frame_powers(const std::vector<float>& x, size_t frame, size_t count) {
  std::vector<double> p(count, 0.0);
  for (size_t f = 0; f < count && (f + 1) * frame <= x.size(); ++f)
    p[f] = energy(x.data() + f * frame, frame) / frame;
  return p;
}

bool inside(const std::vector<std::pair<double, double>>& intervals, double t, double guard) {
  for (const auto& [a, b] : intervals)
    if (t >= a + guard && t < b - guard) return true;
  return false;
}

Frames make_frames(const Clip& clip, const Processed& processed, double convergence_seconds) {
  Frames fr;
  const size_t frame = clip.sample_rate / 100;
  fr.count = clip.mic.size() / frame;
  const std::vector<float> mic = highpass(clip.mic, kAnalysisHighpassHz, clip.sample_rate);
  const std::vector<float> out = highpass(processed.out, kAnalysisHighpassHz, clip.sample_rate);
  fr.mic = frame_powers(mic, frame, fr.count);
  fr.out = frame_powers(out, frame, fr.count);
  if (clip.has_ground_truth())
    fr.near = frame_powers(highpass(clip.near_end, kAnalysisHighpassHz, clip.sample_rate), frame,
                           fr.count);

  // The reference as AEC3 sees it, delayed by the live reference delay.
  fr.ref.assign(fr.count, 0.0);
  for (size_t f = 0; f < fr.count; ++f) {
    double e = 0.0;
    for (size_t i = f * frame; i < (f + 1) * frame; ++i) {
      if (i < static_cast<size_t>(clip.live_ref_delay)) continue;
      const size_t k = i - clip.live_ref_delay;
      e += 0.5 * (double(clip.ref[0][k]) * clip.ref[0][k] + double(clip.ref[1][k]) * clip.ref[1][k]);
    }
    fr.ref[f] = e / frame;
  }

  const size_t low_frame = kLowRate / 100;
  fr.mic_low = frame_powers(resample(mic, kLowRate, clip.sample_rate), low_frame, fr.count);
  fr.out_low = frame_powers(resample(out, kLowRate, clip.sample_rate), low_frame, fr.count);
  fr.linear = frame_powers(highpass(processed.linear, kAnalysisHighpassHz, kLowRate), low_frame,
                           fr.count);

  fr.far_active.assign(fr.count, 0);
  for (size_t f = 0; f < fr.count; ++f) {
    const size_t first = f >= kFarActiveLookbackFrames ? f - kFarActiveLookbackFrames : 0;
    fr.far_active[f] =
        *std::max_element(fr.ref.begin() + first, fr.ref.begin() + f + 1) > kFarActivePower;
  }

  // Where near-end speech may be present, and where it is.
  fr.near_present.assign(fr.count, 0);
  fr.near_active.assign(fr.count, 0);
  if (clip.has_ground_truth()) {
    const double start = clip.far_end_only.empty() ? 0.0 : clip.far_end_only[0].second;
    std::vector<double> levels;
    for (size_t f = fr.frame_at(start); f < fr.count; ++f) levels.push_back(fr.near[f]);
    const double floor = percentile(levels, 0.1);
    for (size_t f = 0; f < fr.count; ++f) {
      fr.near_present[f] = fr.time(f) >= start - kGuardSeconds;
      fr.near_active[f] = fr.time(f) >= start && fr.near[f] > 10.0 * floor;
    }
  } else if (clip.kind == "near-end") {
    const double floor = percentile(fr.mic, 0.1);
    for (size_t f = 0; f < fr.count; ++f) {
      fr.near_present[f] = 1;
      fr.near_active[f] = fr.mic[f] > 10.0 * floor;
    }
  } else if (clip.kind == "double-talk") {
    for (size_t f = 0; f < fr.count; ++f) {
      fr.near_present[f] = !inside(clip.far_end_only, fr.time(f), kGuardSeconds);
      fr.near_active[f] = !inside(clip.far_end_only, fr.time(f), 0.0);
    }
  }

  // Live recordings: frames whose output was not AEC3's, with a guard, take no part in the metrics.
  for (size_t f = 0; f < fr.count; ++f) {
    if (inside(clip.unprocessed, fr.time(f), -kGuardSeconds))
      fr.far_active[f] = fr.near_active[f] = 0;
  }

  fr.far_only.assign(fr.count, 0);
  for (size_t f = 0; f < fr.count; ++f) {
    const double t = fr.time(f);
    bool near_event = false;
    for (const Event& e : clip.events)
      if (t >= e.time - kGuardSeconds && t < e.time + kEventSettleSeconds) near_event = true;
    fr.far_only[f] = fr.far_active[f] && !fr.near_present[f] && !near_event &&
                     t >= convergence_seconds;
  }
  return fr;
}

// Echo reduction over [first, last) frames that pass `use`, or NaN with too few of them.
double window_erle(const Frames& fr, size_t first, size_t last, const std::vector<char>& use) {
  double mic = 0, out = 0;
  size_t n = 0;
  for (size_t f = first; f < std::min(last, fr.count); ++f) {
    if (!use[f]) continue;
    mic += fr.mic[f];
    out += fr.out[f];
    ++n;
  }
  if (n * 2 < last - first) return kNaN;
  return ratio_db(mic, out);
}

Values far_metrics(const Frames& fr, const Processed& processed, double noise_floor_dbfs) {
  double mic = 0, out = 0, mic_low = 0, out_low = 0, linear = 0;
  size_t n = 0;
  std::vector<double> aec3_erle, aec3_erl, aec3_delay;
  for (size_t f = 0; f < fr.count; ++f) {
    if (!fr.far_only[f]) continue;
    mic += fr.mic[f];
    out += fr.out[f];
    mic_low += fr.mic_low[f];
    out_low += fr.out_low[f];
    linear += fr.linear[f];
    ++n;
    if (f < processed.frames.size()) {
      const auto& s = processed.frames[f];
      if (!std::isnan(s.erle_db)) aec3_erle.push_back(s.erle_db);
      if (!std::isnan(s.erl_db)) aec3_erl.push_back(s.erl_db);
      if (s.delay_ms >= 0) aec3_delay.push_back(s.delay_ms);
    }
  }
  if (n == 0) return {};

  // 1 s windows: how the reduction is spread over time.
  std::vector<double> erle_1s;
  for (size_t f = 0; f + 100 <= fr.count; f += 100) {
    const double e = window_erle(fr, f, f + 100, fr.far_only);
    if (!std::isnan(e)) erle_1s.push_back(e);
  }
  // 100 ms windows: how often the residual is clearly above the background.
  size_t windows = 0, loud = 0;
  for (size_t f = 0; f + 10 <= fr.count; f += 10) {
    if (!std::all_of(fr.far_only.begin() + f, fr.far_only.begin() + f + 10,
                     [](char c) { return c != 0; }))
      continue;
    double e = 0;
    for (size_t k = f; k < f + 10; ++k) e += fr.out[k];
    ++windows;
    if (to_db(e / 10) > noise_floor_dbfs + kAudibleMarginDb) ++loud;
  }

  const double out_dbfs = to_db(out / n);
  return {
      {"seconds", n * fr.seconds_per_frame},
      {"erle_db", ratio_db(mic, out)},
      {"erle_1s_median_db", percentile(erle_1s, 0.5)},
      {"erle_1s_p10_db", percentile(erle_1s, 0.1)},
      {"erle_lowband_db", ratio_db(mic_low, out_low)},
      {"erle_linear_lowband_db", ratio_db(mic_low, linear)},
      {"erle_highband_db", ratio_db(mic - mic_low, out - out_low)},
      {"mic_dbfs", to_db(mic / n)},
      {"out_dbfs", out_dbfs},
      {"out_above_floor_db", out_dbfs - noise_floor_dbfs},
      {"loud_100ms_fraction", windows ? static_cast<double>(loud) / windows : kNaN},
      {"aec3_erle_median_db", percentile(aec3_erle, 0.5)},
      {"aec3_erl_median_db", percentile(aec3_erl, 0.5)},
      {"aec3_delay_median_ms", percentile(aec3_delay, 0.5)},
  };
}

// Time until 500 ms windowed echo reduction first stays within 3 dB of `target` for 1 s.
double time_to_reach(const Frames& fr, size_t from, size_t until, double target,
                     const std::vector<char>& use) {
  for (size_t f = from; f + 150 <= std::min(until, fr.count); f += 10) {
    bool held = true;
    for (size_t g = f; g <= f + 100 && held; g += 10) {
      const double e = window_erle(fr, g, g + 50, use);
      held = !std::isnan(e) && e >= target - 3.0;
    }
    if (held) return fr.time(f - from);
  }
  return kNaN;
}

Values init_metrics(const Frames& fr, double steady_erle_db) {
  if (std::isnan(steady_erle_db)) return {};
  std::vector<char> use(fr.count);
  for (size_t f = 0; f < fr.count; ++f) use[f] = fr.far_active[f] && !fr.near_present[f];
  return {{"converge_s", time_to_reach(fr, 0, fr.count, steady_erle_db, use)},
          {"erle_first_2s_db", window_erle(fr, 0, 200, use)}};
}

Values event_metrics(const Frames& fr, const Clip& clip, size_t index, double convergence) {
  const Event& e = clip.events[index];
  const double previous = index > 0 ? clip.events[index - 1].time + kEventSettleSeconds : 0.0;
  const double next = index + 1 < clip.events.size() ? clip.events[index + 1].time : clip.seconds();
  const size_t at = fr.frame_at(e.time);
  const size_t before_first = fr.frame_at(std::max({e.time - 5.0, previous, convergence}));
  const size_t before_last = fr.frame_at(e.time - kGuardSeconds);
  const size_t after_last = fr.frame_at(std::min(next, e.time + 15.0));

  std::vector<char> use(fr.count);
  for (size_t f = 0; f < fr.count; ++f) use[f] = fr.far_active[f] && !fr.near_present[f];

  std::vector<double> before_erle, before_out;
  for (size_t f = before_first; f + 50 <= before_last; f += 10) {
    const double w = window_erle(fr, f, f + 50, use);
    if (!std::isnan(w)) before_erle.push_back(w);
  }
  for (size_t f = before_first; f + 10 <= before_last; f += 10) {
    double o = 0;
    for (size_t k = f; k < f + 10; ++k) o += fr.out[k];
    before_out.push_back(to_db(o / 10));
  }
  std::vector<double> after_erle;
  for (size_t f = fr.frame_at(e.time + 8.0); f + 50 <= after_last; f += 10) {
    const double w = window_erle(fr, f, f + 50, use);
    if (!std::isnan(w)) after_erle.push_back(w);
  }
  const double before = percentile(before_erle, 0.5);
  const double after = percentile(after_erle, 0.5);
  const double residual = percentile(before_out, 0.5);
  // Back to the reduction before the event; the steady state after it when there is no "before".
  const double target = std::isnan(before) ? after : before;
  const double reconverge = std::isnan(target) ? kNaN : time_to_reach(fr, at, after_last, target, use);

  // Leak: 100 ms output levels after the event relative to the residual before it.
  double peak = -200.0;
  size_t loud = 0;
  const size_t leak_last = std::isnan(reconverge) ? after_last : at + static_cast<size_t>(reconverge * 100) + 50;
  for (size_t f = at; f + 10 <= std::min(leak_last, after_last); f += 10) {
    double o = 0;
    for (size_t k = f; k < f + 10; ++k) o += fr.out[k];
    const double level = to_db(o / 10);
    peak = std::max(peak, level);
    if (!std::isnan(residual) && level > residual + kAudibleMarginDb) ++loud;
  }
  return {{"erle_before_db", before},
          {"erle_after_db", after},
          {"reconverge_s", reconverge},
          {"residual_before_dbfs", residual},
          {"leak_peak_dbfs", peak},
          {"leak_peak_above_residual_db", std::isnan(residual) ? kNaN : peak - residual},
          {"leak_loud_s", loud * 0.1}};
}

// Near-end attenuation where the near end dominates the echo by 6 dB, 100 Hz - 8 kHz.
Values double_talk_metrics(const Clip& clip, const Processed& processed, const Frames& fr) {
  const double start = clip.far_end_only.empty() ? 0.0 : clip.far_end_only[0].second;
  const size_t fft_size = 1024;
  const std::vector<double> window = hann(fft_size);
  const double bin_hz = static_cast<double>(clip.sample_rate) / fft_size;
  const size_t k_low = static_cast<size_t>(std::ceil(100.0 / bin_hz));
  const size_t k_high = static_cast<size_t>(8000.0 / bin_hz);
  const size_t frame = clip.sample_rate / 100;

  double near_sum = 0, out_sum = 0, lsd_sum = 0, near_e = 0, out_e = 0;
  size_t lsd_bins = 0;
  std::vector<double> per_frame;
  for (size_t f = fr.frame_at(start); f < fr.count; ++f) {
    if (!fr.near_active[f]) continue;
    near_e += fr.near[f];
    out_e += fr.out[f];
    const size_t at = f * frame;
    if (at + fft_size > clip.mic.size()) break;
    const auto n = power_spectrum(clip.near_end.data() + at, fft_size, fft_size, window);
    const auto e = power_spectrum(clip.echo.data() + at, fft_size, fft_size, window);
    const auto o = power_spectrum(processed.out.data() + at, fft_size, fft_size, window);
    double fn = 0, fo = 0;
    size_t bins = 0;
    for (size_t k = k_low; k <= k_high; ++k) {
      if (n[k] <= 4.0 * e[k] || n[k] <= 0 || o[k] <= 0) continue;
      fn += n[k];
      fo += o[k];
      const double d = 10.0 * std::log10(o[k] / n[k]);
      lsd_sum += d * d;
      ++lsd_bins;
      ++bins;
    }
    near_sum += fn;
    out_sum += fo;
    if (bins >= 10) per_frame.push_back(ratio_db(fn, fo));
  }

  const size_t first = fr.frame_at(start) * frame;
  const std::vector<float> near(clip.near_end.begin() + first, clip.near_end.end());
  const std::vector<float> out(processed.out.begin() + first, processed.out.end());
  const std::vector<float> mic(clip.mic.begin() + first, clip.mic.end());
  return {{"near_level_change_db", ratio_db(out_e, near_e)},
          {"near_attenuation_db", ratio_db(near_sum, out_sum)},
          {"near_attenuation_p50_db", percentile(per_frame, 0.5)},
          {"near_attenuation_p90_db", percentile(per_frame, 0.9)},
          {"lsd_db", lsd_bins ? std::sqrt(lsd_sum / lsd_bins) : kNaN},
          {"stoi_out", stoi(near, out, clip.sample_rate)},
          {"stoi_mic", stoi(near, mic, clip.sample_rate)}};
}

Values near_only_metrics(const Clip& clip, const Processed& processed, const Frames& fr) {
  double mic = 0, out = 0;
  for (size_t f = 0; f < fr.count; ++f)
    if (fr.near_active[f]) {
      mic += fr.mic[f];
      out += fr.out[f];
    }
  return {{"near_gain_db", ratio_db(out, mic)},
          {"stoi_out_vs_mic", stoi(clip.mic, processed.out, clip.sample_rate)}};
}

Values talk_metrics(const Frames& fr) {
  double mic = 0, out = 0;
  size_t n = 0;
  for (size_t f = 0; f < fr.count; ++f)
    if (fr.near_active[f] && fr.time(f) >= 1.0) {
      mic += fr.mic[f];
      out += fr.out[f];
      ++n;
    }
  return {{"seconds", n * fr.seconds_per_frame}, {"talk_level_change_db", ratio_db(out, mic)}};
}

// Noise suppression over frames [first, last): level changes of the output against AEC3's output
// before suppression, `aec` (per-frame powers like fr.out). Quiet frames: no reference and within
// 3 dB of the 10th percentile of AEC3's output there (steady noise in pauses). Noise frames: no
// reference and no near end as annotated (typing, knocks and the like included). Speech frames:
// near end annotated and 10 dB above that percentile.
Values ns_metrics(const Clip& clip, const Processed& processed, const Frames& fr,
                  const std::vector<double>& aec, size_t first, size_t last) {
  last = std::min(last, fr.count);
  std::vector<double> quiet_levels;
  for (size_t f = first; f < last; ++f)
    if (!fr.far_active[f]) quiet_levels.push_back(to_db(aec[f]));
  const double floor = percentile(quiet_levels, 0.1);

  struct Sum {
    double out = 0, aec = 0;
    size_t n = 0;
    void add(double o, double a) {
      out += o;
      aec += a;
      ++n;
    }
    double change() const { return n ? ratio_db(out, aec) : kNaN; }
  } quiet, noise, speech, far;
  for (size_t f = first; f < last; ++f) {
    const double level = to_db(aec[f]);
    if (!fr.far_active[f] && level < floor + 3.0) quiet.add(fr.out[f], aec[f]);
    if (!fr.far_active[f] && !fr.near_active[f]) noise.add(fr.out[f], aec[f]);
    if (fr.near_active[f] && level > floor + 10.0) speech.add(fr.out[f], aec[f]);
    if (fr.far_only[f]) far.add(fr.out[f], aec[f]);
  }
  // 100 ms windows of noise frames: the loud end shows what transients keep.
  std::vector<double> out_windows, aec_windows;
  for (size_t f = first; f + 10 <= last; f += 10) {
    double o = 0, a = 0;
    bool all = true;
    for (size_t k = f; k < f + 10; ++k) {
      all = all && !fr.far_active[k] && !fr.near_active[k];
      o += fr.out[k];
      a += aec[k];
    }
    if (!all) continue;
    out_windows.push_back(to_db(o / 10));
    aec_windows.push_back(to_db(a / 10));
  }
  double stoi_vs_aec = kNaN;
  if (speech.n >= 100) {
    const size_t frame = clip.sample_rate / 100;
    const auto a = processed.aec_out.begin(), o = processed.out.begin();
    stoi_vs_aec = stoi(std::vector<float>(a + first * frame, a + last * frame),
                       std::vector<float>(o + first * frame, o + last * frame), clip.sample_rate);
  }
  return {{"seconds", (last - first) * fr.seconds_per_frame},
          {"aec_floor_dbfs", floor},
          {"quiet_seconds", quiet.n * fr.seconds_per_frame},
          {"quiet_change_db", quiet.change()},
          {"noise_seconds", noise.n * fr.seconds_per_frame},
          {"noise_aec_dbfs", noise.n ? to_db(noise.aec / noise.n) : kNaN},
          {"noise_out_dbfs", noise.n ? to_db(noise.out / noise.n) : kNaN},
          {"noise_change_db", noise.change()},
          {"noise_p95_change_db", percentile(out_windows, 0.95) - percentile(aec_windows, 0.95)},
          {"speech_seconds", speech.n * fr.seconds_per_frame},
          {"speech_change_db", speech.change()},
          {"far_seconds", far.n * fr.seconds_per_frame},
          {"far_change_db", far.change()},
          {"stoi_vs_aec", stoi_vs_aec}};
}

void write_timeseries(const std::filesystem::path& path, const Clip& clip, const Frames& fr,
                      const Processed& processed) {
  FILE* f = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
  if (!f) return;
  std::fprintf(f,
               "t,mic_dbfs,out_dbfs,ref_dbfs,mic_low_dbfs,out_low_dbfs,linear_dbfs,far_active,"
               "near_active,aec3_erle_db,aec3_erl_db,aec3_delay_ms,gcc_delay_ms\n");
  // GCC-PHAT echo delay over 1 s windows of mic and the delayed reference, every 0.5 s.
  const size_t rate = clip.sample_rate;
  std::vector<float> ref_mix(clip.mic.size(), 0.0f);
  for (size_t n = clip.live_ref_delay; n < clip.mic.size(); ++n)
    ref_mix[n] = 0.5f * (clip.ref[0][n - clip.live_ref_delay] + clip.ref[1][n - clip.live_ref_delay]);
  double gcc_ms = kNaN;
  for (size_t w = 0; w + 10 <= fr.count; w += 10) {
    const size_t at = w * (rate / 100);
    if (w % 50 == 0 && at + rate <= clip.mic.size()) {
      bool active = true;
      for (size_t k = w; k < w + 100 && k < fr.count; ++k) active = active && fr.far_active[k];
      double confidence = 0;
      const int lag = active ? gcc_phat_delay(clip.mic.data() + at, ref_mix.data() + at, rate,
                                              static_cast<int>(rate / 50),
                                              static_cast<int>(rate / 8), confidence)
                             : 0;
      gcc_ms = active && confidence > 6.0 ? lag * 1000.0 / rate : kNaN;
    }
    double s[6] = {};
    for (size_t k = w; k < w + 10; ++k) {
      s[0] += fr.mic[k];
      s[1] += fr.out[k];
      s[2] += fr.ref[k];
      s[3] += fr.mic_low[k];
      s[4] += fr.out_low[k];
      s[5] += fr.linear[k];
    }
    // Live recordings have no AEC3 metrics per frame.
    const Processed::Frame none = {static_cast<float>(kNaN), static_cast<float>(kNaN), -1};
    const auto& st = processed.frames.empty()
                         ? none
                         : processed.frames[std::min(w + 9, processed.frames.size() - 1)];
    std::fprintf(f, "%.1f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d,%.2f,%.2f,%d,%.2f\n", fr.time(w),
                 to_db(s[0] / 10), to_db(s[1] / 10), to_db(s[2] / 10), to_db(s[3] / 10),
                 to_db(s[4] / 10), to_db(s[5] / 10), fr.far_active[w + 9], fr.near_active[w + 9],
                 st.erle_db, st.erl_db, st.delay_ms, gcc_ms);
  }
  std::fclose(f);
}

}  // namespace

Processed process_clip(const Clip& clip, const vmec::AecSettings& base) {
  vmec::AecSettings settings = base;
  settings.sample_rate = clip.sample_rate;
  settings.block_samples = kBlock;
  settings.export_linear = true;
  settings.stats_interval_frames = 1;

  Processed result;
  result.engine_delay_samples = vmec::measure_engine_delay(settings);
  vmec::AecProcessor processor(settings);
  Recorder recorder(processor, result);
  recorder.record_aec_out = processor.has_ns();
  processor.set_frame_tap(&recorder);
  result.latency_samples = processor.latency_samples();

  std::vector<size_t> pauses;
  for (const Event& e : clip.events)
    if (e.type == "pause")
      pauses.push_back(static_cast<size_t>(std::llround(e.time * clip.sample_rate)) / kBlock * kBlock);

  const size_t n = clip.mic.size();
  const size_t delay = clip.live_ref_delay;
  const size_t shift = result.latency_samples + result.engine_delay_samples;
  const size_t total = (n + shift + kBlock - 1) / kBlock * kBlock;
  std::vector<float> raw(total);
  std::vector<float> mic(kBlock), ref_l(kBlock), ref_r(kBlock), out_r(kBlock);
  std::vector<double> block_us;
  block_us.reserve(total / kBlock);
  const auto started = std::chrono::steady_clock::now();
  for (size_t at = 0; at < total; at += kBlock) {
    if (settings.reset_after_pause && std::find(pauses.begin(), pauses.end(), at) != pauses.end())
      processor.request_reset();
    for (size_t i = 0; i < kBlock; ++i) {
      const size_t k = at + i;
      mic[i] = k < n ? clip.mic[k] : 0.0f;
      const bool has_ref = k >= delay && k - delay < n;
      ref_l[i] = has_ref ? clip.ref[0][k - delay] : 0.0f;
      ref_r[i] = has_ref ? clip.ref[1][k - delay] : 0.0f;
    }
    const float* const mic_planes[] = {mic.data(), mic.data()};
    const float* const ref_planes[] = {ref_l.data(), ref_r.data()};
    float* const out_planes[] = {raw.data() + at, out_r.data()};
    const auto block_started = std::chrono::steady_clock::now();
    processor.process(mic_planes, ref_planes, out_planes);
    block_us.push_back(std::chrono::duration<double, std::micro>(
                           std::chrono::steady_clock::now() - block_started)
                           .count());
    processor.service();
  }
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

  result.out.assign(raw.begin() + shift, raw.begin() + shift + n);
  // The tap sees frames before the FIFO: only the engine delay to remove.
  if (recorder.record_aec_out) {
    std::vector<float>& a = recorder.aec_out;
    a.resize(std::max(a.size(), n + result.engine_delay_samples), 0.0f);
    result.aec_out.assign(a.begin() + result.engine_delay_samples,
                          a.begin() + result.engine_delay_samples + n);
  }
  double sum = 0.0;
  for (double us : block_us) sum += us;
  result.block_us_mean = block_us.empty() ? 0.0 : sum / block_us.size();
  result.block_us_max = block_us.empty() ? 0.0 : *std::max_element(block_us.begin(), block_us.end());
  result.block_us_p999 = percentile(block_us, 0.999);
  // The linear output comes from inside AEC3, before the synthesis filter bank; it is left as
  // produced, frame-aligned with the input.
  result.linear.resize(n * kLowRate / clip.sample_rate);
  const vmec::AecStats stats = processor.stats();
  result.resets = stats.resets;
  result.apm_errors = stats.apm_errors;
  result.seconds_per_audio_second = elapsed / (static_cast<double>(n) / clip.sample_rate);
  return result;
}

double ClipMetrics::get(const std::string& section, const std::string& key) const {
  for (const auto& [name, values] : sections)
    if (name == section)
      for (const auto& [k, v] : values)
        if (k == key) return v;
  return kNaN;
}

ClipMetrics analyze(const Clip& clip, const Processed& processed, double convergence_seconds,
                    double noise_floor, const std::filesystem::path& timeseries_csv) {
  const Frames fr = make_frames(clip, processed, convergence_seconds);
  ClipMetrics m;
  Values far = far_metrics(fr, processed, noise_floor);
  if (!far.empty()) {
    double steady = kNaN;
    for (const auto& [k, v] : far)
      if (k == "erle_1s_median_db") steady = v;
    m.sections.emplace_back("far", std::move(far));
    Values init = init_metrics(fr, steady);
    if (!init.empty()) m.sections.emplace_back("init", std::move(init));
  }
  if (clip.has_ground_truth()) {
    m.sections.emplace_back("dt", double_talk_metrics(clip, processed, fr));
  } else if (clip.kind == "near-end") {
    m.sections.emplace_back("near", near_only_metrics(clip, processed, fr));
  } else if (clip.kind == "double-talk") {
    m.sections.emplace_back("talk", talk_metrics(fr));
  }
  if (!processed.aec_out.empty()) {
    const size_t frame = clip.sample_rate / 100;
    const std::vector<double> aec = frame_powers(
        highpass(processed.aec_out, kAnalysisHighpassHz, clip.sample_rate), frame, fr.count);
    m.sections.emplace_back("ns", ns_metrics(clip, processed, fr, aec, 0, fr.count));
    for (const Segment& s : clip.segments)
      m.sections.emplace_back("ns " + s.name, ns_metrics(clip, processed, fr, aec,
                                                         fr.frame_at(s.start), fr.frame_at(s.end)));
  }
  for (size_t i = 0; i < clip.events.size(); ++i)
    m.events.push_back({clip.events[i], event_metrics(fr, clip, i, convergence_seconds)});
  if (!timeseries_csv.empty()) write_timeseries(timeseries_csv, clip, fr, processed);
  return m;
}

Processed aec_only(const Processed& processed) {
  Processed p = processed;
  p.out = std::move(p.aec_out);
  p.aec_out.clear();
  return p;
}

double noise_floor_dbfs(const Clip& clip) {
  const size_t window = clip.sample_rate / 10;
  const std::vector<float> mic = highpass(clip.mic, kAnalysisHighpassHz, clip.sample_rate);
  std::vector<double> levels;
  for (size_t at = 0; at + window <= mic.size(); at += window)
    levels.push_back(to_db(energy(mic.data() + at, window) / window));
  return percentile(levels, 0.1);
}

}  // namespace harness
