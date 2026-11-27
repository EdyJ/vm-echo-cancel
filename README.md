# vm-echo-cancel

System-wide acoustic echo cancellation as a VoiceMeeter add-on: the mic strip runs through WebRTC AEC3 with a VoiceMeeter output bus as the echo reference. The plan and milestones live in the issue tracker.

## Prerequisites

- Visual Studio 2022 with the MSVC v143 x64 toolset and the Windows 11 SDK 10.0.26100.0
- Python 3.10 or later, as `python` on PATH
- git on PATH
- Network access for the first build (pip packages, webrtc-audio-processing, abseil)
- A checkout path of at most 100 characters: the dependency build's object paths add about 145, and MSVC fails past 260

CMake, Meson and Ninja are installed into `.venv` at the versions pinned in `requirements.txt`.

## Build and test

From the repository root, in cmd or PowerShell:

```
.\build.cmd
```

This creates `.venv`, installs the pinned tools, then runs `cmake --workflow --preset smoke`: configure (`build/`), build Release, run the tests.

The tests:

- `smoke_aec3`: AEC3 on synthetic 10 ms frames at 48 kHz. It requires at least 10 dB of echo reduction and near-end passthrough within 1 dB.
- `aec3_factory_parity`: AEC3 built by `Aec3Factory` with the default configuration gives the same output as APM's built-in AEC3, sample for sample, with identical and with decorrelated stereo references.
- `aec_processor`: `AecProcessor`'s latency for several block sizes, bit-exact output against APM run on 10 ms frames (default and recommended settings), the standby-engine reset, and no heap allocation inside `process()`.
- `spsc_ring`: the lock-free single-producer/single-consumer ring across two threads.
- `wav_writer`: float32 WAV header and samples, before and after close.
- `wav_reader`: reads back a `WavWriter` file and rejects non-float files.
- `harness_core`: the harness's FFT, resampler, GCC-PHAT, STOI, JSON reader and synthetic clips.
- `probe_capture`: the probe's callback and capture writer on synthetic VoiceMeeter buffers: pass-through, cycle pairing, drops and the JSON sidecar. It does not need VoiceMeeter.
- `vmremote_load`: finds `VoicemeeterRemote64.dll` through VoiceMeeter's uninstall registry key and resolves its required entry points without logging in. It is skipped when VoiceMeeter is not installed.

After the first run, `build/vm_echo_cancel.sln` opens in Visual Studio. The workflow steps can also run separately:

```
.venv\Scripts\cmake.exe --preset vs2022
.venv\Scripts\cmake.exe --build --preset release
.venv\Scripts\ctest.exe --preset release
```

## VoiceMeeter probe

`vm_probe` registers a VoiceMeeter input + output insert callback that passes all audio through unchanged and logs the callback's behaviour once a second. VoiceMeeter must be running. Audio may glitch briefly while the callback registers and unregisters.

```
build\src\probe\Release\vm_probe.exe [--record LABEL] [--seconds N] [--out DIR] [--insert-test]
                                     [--in-channels L,R] [--out-channels L,R]
```

- `--record LABEL` writes strip 1 (mic) and A1 (reference) to `captures\<yyyymmdd-hhmmss>_LABEL_mic.wav` and `_ref.wav`, 32-bit float stereo, plus a `.json` sidecar with versions, block size, cycle statistics, drops, zero-fills and discontinuities. `captures/` is ignored by git.
- Blocks are placed by engine cycle: `mic[n]` and `ref[n]` come from the same cycle (an IN block and the OUT block after it). Missing blocks become zeros in place. The live input insert sees A1 one block late; the sidecar's `live_ref_delay_samples` gives the delay to apply to `ref` when replaying.
- `--insert-test` silences strip 1 in the input insert for 3 s out of every 6 s and logs strip 1 and B2 levels.
- `--in-channels` / `--out-channels` record other insert channels, e.g. `14,15` for Banana's AUX input.

Stop it with Ctrl+C or by closing its window; both unregister the callback and finalize the files.

## AEC processing unit

`src/aec` holds what the live add-on runs on the audio thread: `AecProcessor` takes VoiceMeeter's stereo mic and reference blocks, regroups them into AEC3's 10 ms frames and returns the processed mic, 384 samples later for 192-sample blocks. APM adds about 430 samples of its own. `process()` never allocates, locks or waits. A reset swaps in a standby engine that `service()` builds and destroys on a worker thread, and AEC3's statistics are published through a seqlock. `recommended_aec_settings()` holds the configuration tuned in M2; `Aec3Factory` is what lets APM use an `EchoCanceller3Config` other than the default, and is the only code compiled against AEC3's internal headers.

## AEC harness

`aec_harness` runs the recordings in `captures/` through `AecProcessor` exactly as the live input insert would: 192-sample blocks, the reference delayed by the sidecar's `live_ref_delay_samples`, and a reset at each pause when the settings ask for it. `src/harness/recording_set.json` names the recordings, annotates their far-end-only intervals and events, and defines synthetic clips: double-talk mixes with a known near end, delay jumps and gaps.

```
build\src\harness\Release\aec_harness.exe [--captures DIR] [--manifest FILE] [--out DIR] [--clips A,B,...]
                                          [--preset recommended|default] [--set KEY=VALUE]... [--no-audio]
                                          [--list] [--keys]
```

- `--set` changes one setting after the preset: an `AecSettings` field (`ref_channels`, `high_pass`, `reset_after_pause`, `stream_delay_ms`), `multichannel=default|none`, or an `EchoCanceller3Config` field path such as `filter.refined.length_blocks`. `--keys` lists them all with their values.
- Output goes to `build\m2\<preset>` unless `--out` says otherwise. Per clip: `in.wav` (mic), `out.wav` (processed, aligned with `in.wav`), `ab.wav` (stereo, left `in`, right `out`), `linear.wav` (AEC3's linear filter output, 0–8 kHz at 16 kHz), `near.wav` (the clean near end of synthetic double-talk), `metrics.json` and `timeseries.csv` (100 ms steps). Per run: `summary.md`, `metrics.json` and `settings.txt`.
- Metrics are measured above 100 Hz. Far-end only: echo reduction overall and in 1 s windows, for the linear filter alone and the final output in 0–8 kHz, the residual relative to the mic noise floor, and the share of 100 ms windows more than 6 dB above it. Synthetic double-talk: near-end attenuation where the near end dominates the echo by 6 dB, log-spectral distance and STOI against the clean near end. Events: echo reduction before and after, re-convergence time and leaked echo.

## Dependencies

- [webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing) 2.1: fetched as a SHA256-pinned release tarball and built with Meson as a static `/MD` release library; see `cmake/webrtc_apm.cmake` and `cmake/patches/`.
- [Voicemeeter-SDK](https://github.com/vburel2018/Voicemeeter-SDK): `VoicemeeterRemote.h`, vendored in `third_party/voicemeeter/`.
