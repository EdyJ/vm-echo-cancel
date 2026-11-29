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
- `harness_core`: the harness's FFT, resampler, GCC-PHAT, STOI, JSON reader, synthetic clips, and the alignment of a `vm_aec` recording's output.
- `probe_capture`: the probe's callback and capture writer on synthetic VoiceMeeter buffers: pass-through, cycle pairing, drops, the JSON sidecar, and a block hook's output recorded as a third file. It does not need VoiceMeeter.
- `live_callback`: `vm_aec`'s callback path on synthetic Banana buffers: strip 1 carries `AecProcessor`'s output for the previous cycle's A1 sample for sample, other channels pass through, bypass and the watchdog write the mic delayed by the processed path's latency, reference anomalies are counted, a new block size gets a new pipeline, and the callback allocates nothing.
- `delay_tracker`: the echo delay tracker on a synthetic echo with a known delay and jump, and on M2's `music-long` take when `captures/` holds it.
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

## Live echo cancellation

`vm_aec` registers the same callback as `vm_probe` and runs `AecProcessor` with `recommended_aec_settings()` on strip 1, with A1 from the previous cycle as the reference. The processed mono goes to both strip 1 channels; every other channel passes through. Only one client can hold the inserts, so `vm_probe` and `vm_aec` cannot run at the same time. Audio may glitch briefly while the callback registers and unregisters.

```
build\src\live\Release\vm_aec.exe [--delay-ms N] [--no-calibrate] [--bypass] [--record LABEL] [--out DIR]
                                  [--seconds N] [--log FILE] [--strip-channels L,R] [--ref-channels L,R]
                                  [--priority normal|above|high]
```

- `--delay-ms` is the echo delay reported to AEC3 (default 44, the reference machine's, from `recommended_aec_settings()`). AEC3 applies it in whole 4 ms blocks, rounding down.
- The echo delay is measured continuously on a worker thread (GCC-PHAT on 1 s windows, 10–200 ms). After 10 usable windows the log reports the calibrated value next to the configured one and a suggested stream delay: the largest multiple of 4 ms at least one 4 ms block below the lowest delay seen so far. It is applied only when you press `a`. Jumps, such as VoiceMeeter inserting zeros into the mic, are logged with their time and size. While the measured echo delay is less than 1 ms above the stream delay, the status line and the log warn: echo arriving before the stream delay is outside AEC3's filter.
- Keys: `b` bypass on/off, `a` adopt the suggested delay, `r` reset AEC3, `m` marker, `w` re-arm the watchdog, `q` quit.
- Bypass keeps AEC3 adapting and outputs the raw mic delayed by the processed path's latency: `AecProcessor`'s FIFO plus APM's own delay, measured at start-up (814 samples at 48 kHz / 192). Switching therefore never shifts the output in time.
- The watchdog stops calling `AecProcessor` after 3 over-budget calls within 1 s and outputs the delayed mic until re-armed with `w`.
- The callback never allocates, locks or waits, and flushes denormals to zero while processing (AEC3 slows down several-fold on a silent reference otherwise).
- A status line once a second shows the mode, the stream delay against the tracked echo delay, AEC3's ERL/ERLE, IN and OUT call times (min/mean/max/p99.9, calls over 50% and 100% of the block), reference anomalies (an IN without an OUT before it, an OUT without an IN after it), drops and pauses. A summary over the whole run is printed at exit.
- `--record LABEL` writes `<DIR>\<yyyymmdd-hhmmss>_LABEL_{mic,ref,out}.wav` (default `captures\m3`) and a sidecar like `vm_probe`'s, plus a `processing` section: the output delay, every mode and delay change and every marker, with sample positions. The console log goes next to them. The free disk space is logged first.
- If VoiceMeeter announces another sample rate or block size, a worker builds a new pipeline and the callback swaps it in; blocks with no matching pipeline pass through.

## AEC processing unit

`src/aec` holds what the live add-on runs on the audio thread: `AecProcessor` takes VoiceMeeter's stereo mic and reference blocks, regroups them into AEC3's 10 ms frames and returns the processed mic, 384 samples later for 192-sample blocks. APM adds about 430 samples of its own. `process()` never allocates, locks or waits. A reset swaps in a standby engine that `service()` builds and destroys on a worker thread, and AEC3's statistics are published through a seqlock. `recommended_aec_settings()` holds the configuration tuned in M2; `Aec3Factory` is what lets APM use an `EchoCanceller3Config` other than the default, and is the only code compiled against AEC3's internal headers.

## AEC harness

`aec_harness` runs the recordings in `captures/` through `AecProcessor` exactly as the live input insert would: 192-sample blocks, the reference delayed by the sidecar's `live_ref_delay_samples`, and a reset at each pause when the settings ask for it. `src/harness/recording_set.json` names the recordings, annotates their far-end-only intervals and events, and defines synthetic clips: double-talk mixes with a known near end, delay jumps and gaps.

```
build\src\harness\Release\aec_harness.exe [--captures DIR] [--manifest FILE] [--out DIR] [--clips A,B,...]
                                          [--preset recommended|default] [--set KEY=VALUE]... [--live]
                                          [--no-audio] [--list] [--keys]
```

- `--live` measures the output `vm_aec` recorded instead of running `AecProcessor`, aligned with the mic by the sidecar's output delay; intervals where it was not AEC3's output (bypass, watchdog, pass-through) are skipped. `src/harness/live_set.json` names M3's live recordings in `captures\m3`: `--captures captures\m3 --manifest src\harness\live_set.json --live`. Output goes to `build\m3\live`.
- `--set` changes one setting after the preset: an `AecSettings` field (`ref_channels`, `high_pass`, `reset_after_pause`, `stream_delay_ms`), `multichannel=default|none`, or an `EchoCanceller3Config` field path such as `filter.refined.length_blocks`. `--keys` lists them all with their values.
- Output goes to `build\m2\<preset>` unless `--out` says otherwise. Per clip: `in.wav` (mic), `out.wav` (processed, aligned with `in.wav`), `ab.wav` (stereo, left `in`, right `out`), `linear.wav` (AEC3's linear filter output, 0–8 kHz at 16 kHz), `near.wav` (the clean near end of synthetic double-talk), `metrics.json` and `timeseries.csv` (100 ms steps). Per run: `summary.md`, `metrics.json` and `settings.txt`.
- Metrics are measured above 100 Hz. Far-end only: echo reduction overall and in 1 s windows, for the linear filter alone and the final output in 0–8 kHz, the residual relative to the mic noise floor, and the share of 100 ms windows more than 6 dB above it. Synthetic double-talk: near-end attenuation where the near end dominates the echo by 6 dB, log-spectral distance and STOI against the clean near end. Events: echo reduction before and after, re-convergence time and leaked echo.

## Dependencies

- [webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing) 2.1: fetched as a SHA256-pinned release tarball and built with Meson as a static `/MD` release library; see `cmake/webrtc_apm.cmake` and `cmake/patches/`.
- [Voicemeeter-SDK](https://github.com/vburel2018/Voicemeeter-SDK): `VoicemeeterRemote.h`, vendored in `third_party/voicemeeter/`.
