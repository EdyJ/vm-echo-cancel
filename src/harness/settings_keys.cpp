#include "settings_keys.h"

#include <cstdlib>
#include <sstream>
#include <variant>

namespace harness {
namespace {

using FieldPtr = std::variant<size_t*, float*, int*, bool*>;

struct Field {
  const char* key;
  FieldPtr ptr;
};

std::vector<Field> aec3_fields(webrtc::EchoCanceller3Config& c) {
#define F(path) Field{#path, &c.path}
  return {
      F(buffering.excess_render_detection_interval_blocks),
      F(buffering.max_allowed_excess_render_blocks),
      F(delay.default_delay),
      F(delay.down_sampling_factor),
      F(delay.num_filters),
      F(delay.delay_headroom_samples),
      F(delay.hysteresis_limit_blocks),
      F(delay.fixed_capture_delay_samples),
      F(delay.delay_estimate_smoothing),
      F(delay.delay_estimate_smoothing_delay_found),
      F(delay.delay_candidate_detection_threshold),
      F(delay.delay_selection_thresholds.initial),
      F(delay.delay_selection_thresholds.converged),
      F(delay.use_external_delay_estimator),
      F(delay.detect_pre_echo),
      F(filter.refined.length_blocks),
      F(filter.refined.leakage_converged),
      F(filter.refined.leakage_diverged),
      F(filter.refined.error_floor),
      F(filter.refined.error_ceil),
      F(filter.refined.noise_gate),
      F(filter.coarse.length_blocks),
      F(filter.coarse.rate),
      F(filter.coarse.noise_gate),
      F(filter.refined_initial.length_blocks),
      F(filter.refined_initial.leakage_converged),
      F(filter.refined_initial.leakage_diverged),
      F(filter.refined_initial.error_floor),
      F(filter.refined_initial.error_ceil),
      F(filter.refined_initial.noise_gate),
      F(filter.coarse_initial.length_blocks),
      F(filter.coarse_initial.rate),
      F(filter.coarse_initial.noise_gate),
      F(filter.config_change_duration_blocks),
      F(filter.initial_state_seconds),
      F(filter.coarse_reset_hangover_blocks),
      F(filter.conservative_initial_phase),
      F(filter.enable_coarse_filter_output_usage),
      F(filter.use_linear_filter),
      F(filter.high_pass_filter_echo_reference),
      F(erle.min),
      F(erle.max_l),
      F(erle.max_h),
      F(erle.onset_detection),
      F(erle.num_sections),
      F(erle.clamp_quality_estimate_to_zero),
      F(erle.clamp_quality_estimate_to_one),
      F(ep_strength.default_gain),
      F(ep_strength.default_len),
      F(ep_strength.nearend_len),
      F(ep_strength.echo_can_saturate),
      F(ep_strength.bounded_erl),
      F(ep_strength.erle_onset_compensation_in_dominant_nearend),
      F(ep_strength.use_conservative_tail_frequency_response),
      F(echo_audibility.low_render_limit),
      F(echo_audibility.normal_render_limit),
      F(echo_audibility.floor_power),
      F(echo_audibility.audibility_threshold_lf),
      F(echo_audibility.audibility_threshold_mf),
      F(echo_audibility.audibility_threshold_hf),
      F(echo_audibility.use_stationarity_properties),
      F(echo_audibility.use_stationarity_properties_at_init),
      F(render_levels.active_render_limit),
      F(render_levels.poor_excitation_render_limit),
      F(render_levels.poor_excitation_render_limit_ds8),
      F(render_levels.render_power_gain_db),
      F(echo_removal_control.has_clock_drift),
      F(echo_removal_control.linear_and_stable_echo_path),
      F(echo_model.noise_floor_hold),
      F(echo_model.min_noise_floor_power),
      F(echo_model.stationary_gate_slope),
      F(echo_model.noise_gate_power),
      F(echo_model.noise_gate_slope),
      F(echo_model.render_pre_window_size),
      F(echo_model.render_post_window_size),
      F(echo_model.model_reverb_in_nonlinear_mode),
      F(comfort_noise.noise_floor_dbfs),
      F(suppressor.nearend_average_blocks),
      F(suppressor.normal_tuning.mask_lf.enr_transparent),
      F(suppressor.normal_tuning.mask_lf.enr_suppress),
      F(suppressor.normal_tuning.mask_lf.emr_transparent),
      F(suppressor.normal_tuning.mask_hf.enr_transparent),
      F(suppressor.normal_tuning.mask_hf.enr_suppress),
      F(suppressor.normal_tuning.mask_hf.emr_transparent),
      F(suppressor.normal_tuning.max_inc_factor),
      F(suppressor.normal_tuning.max_dec_factor_lf),
      F(suppressor.nearend_tuning.mask_lf.enr_transparent),
      F(suppressor.nearend_tuning.mask_lf.enr_suppress),
      F(suppressor.nearend_tuning.mask_lf.emr_transparent),
      F(suppressor.nearend_tuning.mask_hf.enr_transparent),
      F(suppressor.nearend_tuning.mask_hf.enr_suppress),
      F(suppressor.nearend_tuning.mask_hf.emr_transparent),
      F(suppressor.nearend_tuning.max_inc_factor),
      F(suppressor.nearend_tuning.max_dec_factor_lf),
      F(suppressor.lf_smoothing_during_initial_phase),
      F(suppressor.last_permanent_lf_smoothing_band),
      F(suppressor.last_lf_smoothing_band),
      F(suppressor.last_lf_band),
      F(suppressor.first_hf_band),
      F(suppressor.dominant_nearend_detection.enr_threshold),
      F(suppressor.dominant_nearend_detection.enr_exit_threshold),
      F(suppressor.dominant_nearend_detection.snr_threshold),
      F(suppressor.dominant_nearend_detection.hold_duration),
      F(suppressor.dominant_nearend_detection.trigger_threshold),
      F(suppressor.dominant_nearend_detection.use_during_initial_phase),
      F(suppressor.dominant_nearend_detection.use_unbounded_echo_spectrum),
      F(suppressor.use_subband_nearend_detection),
      F(suppressor.high_bands_suppression.enr_threshold),
      F(suppressor.high_bands_suppression.max_gain_during_echo),
      F(suppressor.high_bands_suppression.anti_howling_activation_threshold),
      F(suppressor.high_bands_suppression.anti_howling_gain),
      F(suppressor.floor_first_increase),
      F(suppressor.conservative_hf_suppression),
  };
#undef F
}

std::vector<Field> settings_fields(vmec::AecSettings& s) {
  return {{"enabled", &s.enabled},
          {"ref_channels", &s.ref_channels},
          {"high_pass", &s.high_pass},
          {"reset_after_pause", &s.reset_after_pause},
          {"stream_delay_ms", &s.stream_delay_ms}};
}

std::string format(const FieldPtr& ptr) {
  std::ostringstream out;
  std::visit(
      [&](auto* p) {
        if constexpr (std::is_same_v<decltype(p), bool*>)
          out << (*p ? "true" : "false");
        else
          out << *p;
      },
      ptr);
  return out.str();
}

bool parse_into(const FieldPtr& ptr, const std::string& text) {
  char* end = nullptr;
  return std::visit(
      [&](auto* p) -> bool {
        using T = std::remove_pointer_t<decltype(p)>;
        if constexpr (std::is_same_v<T, bool>) {
          if (text == "true" || text == "1" || text == "on") *p = true;
          else if (text == "false" || text == "0" || text == "off") *p = false;
          else return false;
          return true;
        } else if constexpr (std::is_same_v<T, float>) {
          *p = std::strtof(text.c_str(), &end);
        } else if constexpr (std::is_same_v<T, int>) {
          *p = static_cast<int>(std::strtol(text.c_str(), &end, 10));
        } else {
          *p = static_cast<size_t>(std::strtoull(text.c_str(), &end, 10));
        }
        return end != text.c_str() && *end == '\0';
      },
      ptr);
}

bool set_field(std::vector<Field> fields, const std::string& key, const std::string& value,
               bool& found, std::string& error) {
  for (const Field& f : fields) {
    if (key != f.key) continue;
    found = true;
    if (!parse_into(f.ptr, value)) {
      error = "bad value for " + key + ": " + value;
      return false;
    }
    return true;
  }
  return true;
}

}  // namespace

bool apply_setting(vmec::AecSettings& settings, const std::string& assignment, std::string& error) {
  const size_t eq = assignment.find('=');
  if (eq == std::string::npos) {
    error = "expected key=value: " + assignment;
    return false;
  }
  const std::string key = assignment.substr(0, eq);
  const std::string value = assignment.substr(eq + 1);

  if (key == "multichannel") {
    if (value == "default") {
      settings.aec3_multichannel = vmec::Aec3Factory::default_multichannel_config();
    } else if (value == "none") {
      settings.aec3_multichannel.reset();
    } else {
      error = "multichannel must be default or none";
      return false;
    }
    return true;
  }
  if (key == "ns.engine") {
    if (vmec::parse_ns_engine(value, settings.ns.engine)) return true;
    error = "ns.engine must be off, webrtc or rnnoise";
    return false;
  }
  if (key == "ns.level") {
    if (vmec::parse_ns_level(value, settings.ns.level)) return true;
    error = "ns.level must be low, moderate, high or very_high";
    return false;
  }

  bool found = false;
  if (!set_field(settings_fields(settings), key, value, found, error)) return false;
  if (!set_field(aec3_fields(settings.aec3), key, value, found, error)) return false;
  if (settings.aec3_multichannel &&
      !set_field(aec3_fields(*settings.aec3_multichannel), key, value, found, error))
    return false;
  if (!found) {
    error = "unknown setting " + key + " (see --keys)";
    return false;
  }
  if (settings.ref_channels != 1 && settings.ref_channels != 2) {
    error = "ref_channels must be 1 or 2";
    return false;
  }
  return true;
}

std::vector<std::string> preset_names() { return {"recommended", "default"}; }

bool apply_preset(vmec::AecSettings& settings, const std::string& name, std::string& error) {
  if (name == "recommended") {
    settings = vmec::recommended_aec_settings();
    return true;
  }
  settings = vmec::AecSettings();
  if (name == "default") return true;
  error = "unknown preset " + name;
  return false;
}

std::vector<std::string> describe_keys(const vmec::AecSettings& settings) {
  vmec::AecSettings copy = settings;
  std::vector<std::string> lines;
  for (const Field& f : settings_fields(copy)) lines.push_back(std::string(f.key) + "=" + format(f.ptr));
  lines.push_back(std::string("multichannel=") + (copy.aec3_multichannel ? "default" : "none"));
  lines.push_back(std::string("ns.engine=") + vmec::ns_engine_name(copy.ns.engine));
  lines.push_back(std::string("ns.level=") + vmec::ns_level_name(copy.ns.level));
  for (const Field& f : aec3_fields(copy.aec3)) lines.push_back(std::string(f.key) + "=" + format(f.ptr));
  return lines;
}

std::vector<std::string> describe_changes(const vmec::AecSettings& settings) {
  vmec::AecSettings copy = settings;
  vmec::AecSettings base;
  std::vector<std::string> lines;
  const std::vector<Field> now = settings_fields(copy), was = settings_fields(base);
  for (size_t i = 0; i < now.size(); ++i)
    if (format(now[i].ptr) != format(was[i].ptr))
      lines.push_back(std::string(now[i].key) + "=" + format(now[i].ptr));
  if (!copy.aec3_multichannel) lines.push_back("multichannel=none");
  if (copy.ns.engine != base.ns.engine)
    lines.push_back(std::string("ns.engine=") + vmec::ns_engine_name(copy.ns.engine));
  if (copy.ns.level != base.ns.level)
    lines.push_back(std::string("ns.level=") + vmec::ns_level_name(copy.ns.level));

  const std::vector<Field> a = aec3_fields(copy.aec3), a0 = aec3_fields(base.aec3);
  for (size_t i = 0; i < a.size(); ++i)
    if (format(a[i].ptr) != format(a0[i].ptr))
      lines.push_back(std::string(a[i].key) + "=" + format(a[i].ptr));
  if (copy.aec3_multichannel) {
    const std::vector<Field> m = aec3_fields(*copy.aec3_multichannel);
    const std::vector<Field> m0 = aec3_fields(*base.aec3_multichannel);
    // Changes made through apply_setting() land in both configs; list the ones that differ.
    for (size_t i = 0; i < m.size(); ++i)
      if (format(m[i].ptr) != format(m0[i].ptr) && format(m[i].ptr) != format(a[i].ptr))
        lines.push_back(std::string("multichannel: ") + m[i].key + "=" + format(m[i].ptr));
  }
  return lines;
}

}  // namespace harness
