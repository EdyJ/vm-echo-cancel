#pragma once

#include "aec_processor.h"

#include <string>
#include <vector>

namespace harness {

// Applies `key=value` to the settings. Keys are the AecSettings fields (enabled, ref_channels,
// high_pass, reset_after_pause), `multichannel=default|none`, `ns.engine=off|webrtc|rnnoise`,
// `ns.level=low|moderate|high|very_high`, or an EchoCanceller3Config field path
// such as `suppressor.normal_tuning.mask_lf.enr_suppress`, which sets it in both the main and the
// multichannel config.
bool apply_setting(vmec::AecSettings& settings, const std::string& assignment, std::string& error);

// Starts from a named preset; see preset_names().
bool apply_preset(vmec::AecSettings& settings, const std::string& name, std::string& error);
std::vector<std::string> preset_names();

// Every key apply_setting() accepts, with its current value.
std::vector<std::string> describe_keys(const vmec::AecSettings& settings);

// `key=value` lines for every setting that differs from AecSettings{}.
std::vector<std::string> describe_changes(const vmec::AecSettings& settings);

}  // namespace harness
