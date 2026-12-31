#include "aec_processor.h"

#include "api/array_view.h"
#include "api/audio/audio_processing.h"
#include "api/scoped_refptr.h"

#include <algorithm>
#include <numeric>

namespace vmec {

struct AecProcessor::Engine {
  rtc::scoped_refptr<webrtc::AudioProcessing> apm;
  webrtc::StreamConfig mic_config;
  webrtc::StreamConfig ref_config;
  int filter_blocks = 0;
  int stream_delay_ms = -1;
};

AecProcessor::Engine* AecProcessor::make_engine(const AecSettings& settings, int filter_blocks) {
  // Switching between mono and stereo processing rebuilds AEC3's block processor inside
  // ProcessStream; without detection, a stereo reference is processed as stereo throughout.
  AecSettings s = settings;
  if (filter_blocks != configured_filter_blocks(s)) set_filter_blocks(s, filter_blocks);
  webrtc::EchoCanceller3Config aec3 = s.aec3;
  aec3.filter.export_linear_aec_output = settings.export_linear;
  aec3.multi_channel.detect_stereo_content = false;
  std::optional<webrtc::EchoCanceller3Config> multichannel = s.aec3_multichannel;
  if (multichannel) {
    multichannel->filter.export_linear_aec_output = settings.export_linear;
    multichannel->multi_channel.detect_stereo_content = false;
  }

  auto engine = std::make_unique<Engine>();
  engine->apm = webrtc::AudioProcessingBuilder()
                    .SetEchoControlFactory(std::make_unique<Aec3Factory>(aec3, multichannel))
                    .Create();
  webrtc::AudioProcessing::Config config;
  config.echo_canceller.enabled = true;
  config.echo_canceller.mobile_mode = false;
  config.echo_canceller.export_linear_aec_output = settings.export_linear;
  config.echo_canceller.enforce_high_pass_filtering = settings.high_pass;
  config.high_pass_filter.enabled = settings.high_pass;
  config.pipeline.multi_channel_render = settings.ref_channels > 1;
  engine->apm->ApplyConfig(config);

  engine->mic_config = webrtc::StreamConfig(settings.sample_rate, 1);
  engine->ref_config = webrtc::StreamConfig(settings.sample_rate, settings.ref_channels);
  // Initializing with the stream formats up front keeps the first process calls from doing it.
  const webrtc::ProcessingConfig formats = {
      {engine->mic_config, engine->mic_config, engine->ref_config, engine->ref_config}};
  engine->apm->Initialize(formats);
  engine->filter_blocks = filter_blocks;
  return engine.release();
}

int configured_filter_blocks(const AecSettings& settings) {
  const webrtc::EchoCanceller3Config& config =
      settings.ref_channels > 1 && settings.aec3_multichannel ? *settings.aec3_multichannel
                                                              : settings.aec3;
  return static_cast<int>(config.filter.refined.length_blocks);
}

void set_filter_blocks(AecSettings& settings, int blocks) {
  const size_t n = static_cast<size_t>(blocks);
  for (webrtc::EchoCanceller3Config* c :
       {&settings.aec3, settings.aec3_multichannel ? &*settings.aec3_multichannel : nullptr}) {
    if (c == nullptr) continue;
    c->filter.refined.length_blocks = n;
    c->filter.coarse.length_blocks = n;
    c->filter.refined_initial.length_blocks = n;
    c->filter.coarse_initial.length_blocks = n;
  }
}

void set_nearend_threshold(AecSettings& settings, float threshold) {
  settings.aec3.suppressor.dominant_nearend_detection.enr_threshold = threshold;
  if (settings.aec3_multichannel)
    settings.aec3_multichannel->suppressor.dominant_nearend_detection.enr_threshold = threshold;
}

AecSettings recommended_aec_settings() {
  AecSettings s;
  s.reset_after_pause = false;
  s.stream_delay_ms = 44;
  for (webrtc::EchoCanceller3Config* c : {&s.aec3, &*s.aec3_multichannel}) {
    c->delay.use_external_delay_estimator = true;
    c->filter.refined.length_blocks = 21;
    c->filter.coarse.length_blocks = 21;
    c->filter.refined_initial.length_blocks = 21;
    c->filter.coarse_initial.length_blocks = 21;
    c->suppressor.nearend_tuning.mask_lf.enr_transparent = 2.0f;
    c->suppressor.nearend_tuning.mask_lf.enr_suppress = 4.0f;
    c->suppressor.nearend_tuning.mask_hf.enr_transparent = 0.5f;
    c->suppressor.nearend_tuning.mask_hf.enr_suppress = 1.5f;
  }
  return s;
}

int measure_engine_delay(const AecSettings& settings) {
  // The suppressor would remove the noise; its delay is known.
  AecSettings without_ns = settings;
  without_ns.ns = NsSettings();
  const std::unique_ptr<NoiseSuppressor> ns = NoiseSuppressor::create(settings.ns, settings.sample_rate);
  const int ns_delay = ns ? ns->delay_samples() : 0;
  AecProcessor processor(without_ns);
  const size_t block = static_cast<size_t>(settings.block_samples);
  const size_t n = static_cast<size_t>(settings.sample_rate) * 2 / block * block;
  const size_t max_lag = 2 * processor.frame_samples();
  std::vector<float> noise(n);
  uint32_t state = 1;
  for (auto& x : noise) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    x = static_cast<float>((state / 4294967296.0 - 0.5) * 0.1);
  }
  const size_t total = (n + processor.latency_samples() + max_lag + block) / block * block;
  std::vector<float> out(total), zeros(block), scratch(block), in(block);
  for (size_t at = 0; at < total; at += block) {
    for (size_t i = 0; i < block; ++i) in[i] = at + i < n ? noise[at + i] : 0.0f;
    const float* const mic[] = {in.data(), in.data()};
    const float* const ref[] = {zeros.data(), zeros.data()};
    float* const dest[] = {out.data() + at, scratch.data()};
    processor.process(mic, ref, dest);
  }
  // Correlate over the second half, after the start-up.
  int best = 0;
  double best_value = -1e300;
  for (size_t lag = 0; lag <= max_lag; ++lag) {
    double c = 0.0;
    for (size_t t = n / 2; t < n; ++t) c += double(noise[t]) * out[t + processor.latency_samples() + lag];
    if (c > best_value) {
      best_value = c;
      best = static_cast<int>(lag);
    }
  }
  return best + ns_delay;
}

AecProcessor::AecProcessor(const AecSettings& settings)
    : settings_(settings),
      frame_samples_(settings.sample_rate / 100),
      latency_samples_(frame_samples_ - std::gcd(frame_samples_, settings.block_samples)),
      stream_delay_ms_(settings.stream_delay_ms),
      filter_blocks_(configured_filter_blocks(settings)),
      ns_(NoiseSuppressor::create(settings.ns, settings.sample_rate)) {
  active_ = make_engine(settings_, filter_blocks_);
  active_->stream_delay_ms = settings.stream_delay_ms;
  standby_.store(make_engine(settings_, filter_blocks_), std::memory_order_release);
  current_.filter_blocks = active_->filter_blocks;

  in_mic_.assign(frame_samples_, 0.0f);
  for (auto& channel : in_ref_) channel.assign(frame_samples_, 0.0f);
  frame_out_.assign(frame_samples_, 0.0f);
  if (ns_) {
    ns_dry_line_.assign(ns_->delay_samples() + frame_samples_, 0.0f);
    ns_dry_.assign(frame_samples_, 0.0f);
  }

  // Peak occupancy: the latency plus the frames completed within one block.
  const int frames_per_block = settings.block_samples / frame_samples_ + 1;
  out_ring_.assign(latency_samples_ + (frames_per_block + 1) * frame_samples_, 0.0f);
  out_write_ = latency_samples_;
}

AecProcessor::~AecProcessor() {
  delete active_;
  delete standby_.load(std::memory_order_acquire);
  delete retired_.load(std::memory_order_acquire);
}

void AecProcessor::process(const float* const* mic, const float* const* ref, float* const* out) {
  const int block = settings_.block_samples;
  for (int done = 0; done < block;) {
    const int n = std::min(block - done, frame_samples_ - in_fill_);
    for (int i = 0; i < n; ++i) {
      in_mic_[in_fill_ + i] = 0.5f * (mic[0][done + i] + mic[1][done + i]);
      in_ref_[0][in_fill_ + i] = ref[0][done + i];
      in_ref_[1][in_fill_ + i] = ref[1][done + i];
    }
    in_fill_ += n;
    done += n;
    if (in_fill_ == frame_samples_) {
      process_frame();
      in_fill_ = 0;
    }
  }

  const size_t size = out_ring_.size();
  for (int i = 0; i < block; ++i) {
    out[0][i] = out_ring_[out_read_];
    out_read_ = out_read_ + 1 == size ? 0 : out_read_ + 1;
  }
  for (int i = 0; i < block; ++i) out[1][i] = out[0][i];
}

void AecProcessor::process_frame() {
  // The delay first: reconfigure() publishes it after the filter length.
  const int delay_ms = stream_delay_ms_.load(std::memory_order_acquire);
  const int filter_blocks = filter_blocks_.load(std::memory_order_relaxed);
  apply_pending_swap(filter_blocks);
  if (active_->filter_blocks == filter_blocks) active_->stream_delay_ms = delay_ms;
  bool linear = false;
  if (settings_.enabled) {
    linear = run_engine(*active_);
  } else {
    std::copy(in_mic_.begin(), in_mic_.end(), frame_out_.begin());
  }

  if (ns_) {
    // The newest frame goes in at the end; the oldest leaves from the front.
    const size_t frame = static_cast<size_t>(frame_samples_);
    std::copy(frame_out_.begin(), frame_out_.end(), ns_dry_line_.end() - frame);
    std::copy(ns_dry_line_.begin(), ns_dry_line_.begin() + frame, ns_dry_.begin());
    std::copy(ns_dry_line_.begin() + frame, ns_dry_line_.end(), ns_dry_line_.begin());
    ns_->process(frame_out_.data());
    if (!ns_enabled_.load(std::memory_order_relaxed))
      std::copy(ns_dry_.begin(), ns_dry_.end(), frame_out_.begin());
  }

  ++current_.frames;
  if (settings_.enabled) update_stats();
  if (current_.frames % settings_.stats_interval_frames == 0) stats_.store(current_);

  if (tap_) tap_->on_frame({current_.frames - 1, in_mic_.data(), frame_out_.data(),
                            ns_ ? ns_dry_.data() : frame_out_.data(),
                            linear ? linear_.data() : nullptr});

  const size_t size = out_ring_.size();
  for (int i = 0; i < frame_samples_; ++i) {
    out_ring_[out_write_] = frame_out_[i];
    out_write_ = out_write_ + 1 == size ? 0 : out_write_ + 1;
  }
}

bool AecProcessor::run_engine(Engine& engine) {
  if (settings_.ref_channels == 1) {
    for (int i = 0; i < frame_samples_; ++i)
      in_ref_[0][i] = 0.5f * (in_ref_[0][i] + in_ref_[1][i]);
  }
  const float* const ref[] = {in_ref_[0].data(), in_ref_[1].data()};
  const float* const mic[] = {in_mic_.data()};
  float* const dest[] = {frame_out_.data()};
  if (engine.apm->AnalyzeReverseStream(ref, engine.ref_config) != 0) ++current_.apm_errors;
  if (engine.stream_delay_ms >= 0) engine.apm->set_stream_delay_ms(engine.stream_delay_ms);
  if (engine.apm->ProcessStream(mic, engine.mic_config, engine.mic_config, dest) != 0) {
    ++current_.apm_errors;
    std::copy(in_mic_.begin(), in_mic_.end(), frame_out_.begin());
  }
  return settings_.export_linear &&
         engine.apm->GetLinearAecOutput(
             rtc::ArrayView<std::array<float, kLinearSamples>>(&linear_, 1));
}

void AecProcessor::apply_pending_swap(int filter_blocks) {
  const uint64_t requests = reset_requests_.load(std::memory_order_acquire);
  const bool reset = requests != reset_requests_seen_;
  const bool reconfigure = active_->filter_blocks != filter_blocks;
  if (!reset && !reconfigure) return;
  // The retired slot must be free before an engine can go into it.
  if (retired_.load(std::memory_order_acquire) != nullptr) return;
  Engine* fresh = standby_.exchange(nullptr, std::memory_order_acq_rel);
  if (fresh == nullptr) return;
  if (fresh->filter_blocks != filter_blocks) {
    // Built for an older request: service() builds another.
    retired_.store(fresh, std::memory_order_release);
    return;
  }
  retired_.store(active_, std::memory_order_release);
  active_ = fresh;
  reset_requests_seen_ = requests;
  if (reset) ++current_.resets;
  if (reconfigure) ++current_.reconfigurations;
  current_.filter_blocks = active_->filter_blocks;
  current_.erl_db = current_.erle_db = current_.divergent_filter_fraction =
      std::numeric_limits<double>::quiet_NaN();
  current_.delay_ms = -1;
  stats_.store(current_);
}

void AecProcessor::update_stats() {
  // APM queues one stats entry per frame and drops new ones while the queue is full, so reading
  // every frame keeps them current.
  const webrtc::AudioProcessingStats s = active_->apm->GetStatistics();
  if (s.echo_return_loss) current_.erl_db = *s.echo_return_loss;
  if (s.echo_return_loss_enhancement) current_.erle_db = *s.echo_return_loss_enhancement;
  if (s.divergent_filter_fraction) current_.divergent_filter_fraction = *s.divergent_filter_fraction;
  if (s.delay_ms) current_.delay_ms = *s.delay_ms;
}

void AecProcessor::request_reset() { reset_requests_.fetch_add(1, std::memory_order_acq_rel); }

bool AecProcessor::service() {
  bool worked = false;
  if (Engine* retired = retired_.exchange(nullptr, std::memory_order_acq_rel)) {
    delete retired;
    worked = true;
  }
  // Only this thread fills the standby slot; the audio thread only empties it.
  const int filter_blocks = filter_blocks_.load(std::memory_order_relaxed);
  Engine* standby = standby_.load(std::memory_order_acquire);
  if (standby != nullptr && standby->filter_blocks != filter_blocks) {
    delete standby_.exchange(nullptr, std::memory_order_acq_rel);
    standby = nullptr;
  }
  if (standby == nullptr) {
    standby_.store(make_engine(settings_, filter_blocks), std::memory_order_release);
    worked = true;
  }
  return worked;
}

}  // namespace vmec
