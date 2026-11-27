#pragma once

#include <vector>

namespace harness {

// Short-time objective intelligibility (Taal et al., IEEE TASLP 2011) of `processed` against
// `clean`, both at `sample_rate` and time-aligned: 10 kHz, 256-sample Hann frames with 50%
// overlap, frames more than 40 dB below the loudest clean frame removed, 15 one-third octave bands
// from 150 Hz, 384 ms segments, clipping at -15 dB SDR. Returns about 0..1; NaN when the clean
// signal is too short or silent.
double stoi(const std::vector<float>& clean, const std::vector<float>& processed, int sample_rate);

}  // namespace harness
