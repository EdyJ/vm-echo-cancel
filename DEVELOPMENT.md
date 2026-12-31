# vm-echo-cancel: development

Building, testing and releasing vm-echo-cancel, and how it works inside. The user guide is [`package/README.txt`](package/README.txt); the design and its history are in [`docs/DESIGN.md`](docs/DESIGN.md).

vm-echo-cancel is system-wide acoustic echo cancellation as a VoiceMeeter add-on: the mic strip runs through WebRTC AEC3 with a VoiceMeeter output bus as the echo reference.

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

This creates `.venv`, installs the pinned tools, then runs `cmake --workflow --preset smoke`: configure (`build/`), build Release, run the tests. `.\build.cmd package` runs the `package` workflow instead, which also makes the release zip (see [Release package](#release-package)).

The tests:

- `smoke_aec3`: AEC3 on synthetic 10 ms frames at 48 kHz. It requires at least 10 dB of echo reduction and near-end passthrough within 1 dB.
- `aec3_factory_parity`: AEC3 built by `Aec3Factory` with the default configuration gives the same output as APM's built-in AEC3, sample for sample, with identical and with decorrelated stereo references.
- `aec_processor`: `AecProcessor`'s latency for several block sizes, bit-exact output against APM run on 10 ms frames (default and recommended settings), the standby-engine reset, the swap to another filter length, noise suppression switched off and on again (sample for sample against a processor without it, delayed by its delay, and one with it always on), and no heap allocation inside `process()`, counted in `operator new` and in the CRT's `malloc`, `calloc` and `realloc`.
- `noise_suppressor`: WebRTC NS at each level and RNNoise on a synthetic voice in white noise: the declared delay, at least 6 dB less noise, the voice within 3 dB.
- `spsc_ring`: the lock-free single-producer/single-consumer ring across two threads.
- `wav_writer`: float32 WAV header and samples, before and after close.
- `wav_reader`: reads back a `WavWriter` file, whole and in pieces, and rejects non-float files.
- `harness_core`: the harness's FFT, resampler, GCC-PHAT, STOI, JSON reader, synthetic clips, a recording cut to an interval, and the alignment of a `vm_aec` recording's output.
- `probe_capture`: the probe's callback and capture writer on synthetic VoiceMeeter buffers: pass-through, cycle pairing, drops, the JSON sidecar, and a block hook's output recorded as a third file. It does not need VoiceMeeter.
- `live_callback`: `vm_aec`'s callback path on synthetic Banana buffers: strip 1 carries `AecProcessor`'s output for the previous cycle's A1 sample for sample, also across a change of stream delay and filter length and with RNNoise switched off and on, other channels pass through, bypass and the watchdog write the mic delayed by the processed path's latency, reference anomalies are counted, a new block size gets a new pipeline, and the callback allocates nothing.
- `delay_tracker`: the echo delay tracker on a synthetic echo with a known delay and jump, and on M2's `music-long` take when `captures/` holds it.
- `auto_delay`: the auto stream delay on synthetic echo delays: unchanged on the reference machine's band, down and up steps with the filter length keeping the window's far end, the first run with the echo at 120 ms (also split over several runs), and with the tracker on a synthetic echo.
- `auto_delay_replay`: the auto stream delay replayed with the tracker over M3's hour and M4's call: unchanged at 44 ms / 21 blocks with no margin warning, and settling at 44 ms / 21 blocks from an empty state on the call. About 45 s; skipped when `captures/` does not hold the recordings.
- `config`: `vm_aec.ini` and `state.ini`: defaults, overrides and errors, Banana's and Potato's channel layouts, the refusal of basic VoiceMeeter, unknown types and a strip or bus the type lacks, and the learned state per device pair.
- `resync_detector`: VoiceMeeter's mic resyncs, runs of 2–5 exact-zero blocks between blocks of signal, against single zero blocks, mutes, gated sources and zeros in one channel.
- `worker`: `vm_aec`'s worker behind the callback path: a resync found at its position, and the seconds with an active reference counted.
- `connection`: staying connected to a fake VoiceMeeter Remote API: started before VoiceMeeter, closed and reopened, running without callbacks (registering again, backing off), inserts held by another client, a failing login, registration refused before registering.
- `watchdog_policy`: the watchdog re-armed 60 s after a trip, latched by the third trip within an hour until re-armed by hand.
- `event_log`: the event log's line format, size cap and rotation.
- `replay`: the replay buffer behind `vm_aec`'s callback path on synthetic Banana buffers: no allocation in the callback, a 10 s save with a resync, a bypass stretch and a reordered cycle in it, loaded sample for sample through the harness's recording set, and `aec_harness --live` run on it; a buffer lapped while reading is reported incomplete.
- `tray_status`: the tray's tooltip per mode, noise suppression on or off in AEC mode, the longest one within Windows' 127 characters, and its notifications: once per watchdog latch and once per 30 s without callbacks, none before the first callbacks; a refused registration's reason in the tooltip, notified once per reason.
- `tray_app`: the tray icon per mode at 16–32 pixels, and the autostart value: written quoted, recognised in any case, with or without quotes and arguments, and not for another executable.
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

`vm_aec` registers the same callback as `vm_probe` and runs `AecProcessor` with `recommended_aec_settings()` and the configured noise suppression (default RNNoise) on the configured strip (default strip 1), with the configured bus (default A1) from the previous cycle as the reference. The processed mono goes to both strip channels; every other channel passes through. Only one client can hold the inserts, so `vm_probe` and `vm_aec` cannot run at the same time. Audio may glitch briefly while the callback registers and unregisters.

It comes in two front ends that run the same thing. Only one of them runs at a time per session: a second launch of either refuses to start, and a second `vm_aec` opens the running tray's menu instead.

- `build\src\live\Release\vm_aec.exe`, for daily use, runs from the notification area with the settings file and no options. The icon shows the mode: a green disc for AEC, a grey disc with a bar for bypass, a red triangle for the watchdog, a grey ring while VoiceMeeter sends no callbacks. The tooltip shows the mode, the stream delay against the echo delay, ERLE, noise suppression on or off (in AEC mode) and the latest replay save. The menu (right or left click) toggles bypass and noise suppression, re-arms a latched watchdog, saves the replay buffer, opens the log folder and the settings file (read at the next start), turns starting at login on and off, restarts (unless the settings file has an error, which it shows instead), and quits. Notifications come only when echo cancellation is off without being asked to: registration refused, the watchdog latched, or no callbacks for 30 s after they had arrived. Start at login is the value `vm-echo-cancel` under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, holding the path of the `vm_aec.exe` that set it; quit it before rebuilding, since it holds the executable.
- `vm_aec_console` runs from the console, for diagnostics and recordings:

```
build\src\live\Release\vm_aec_console.exe [--config FILE] [--state FILE] [--stream-delay auto|N] [--strip N]
                                          [--reference BUS] [--no-calibrate] [--bypass] [--record LABEL]
                                          [--out DIR] [--seconds N] [--console-log FILE]
                                          [--strip-channels L,R] [--ref-channels L,R]
                                          [--priority normal|above|high]
```

- Settings come from `%APPDATA%\vm-echo-cancel\vm_aec.ini` (or `--config`), written when missing with the commented defaults of `src/live/vm_aec.default.ini`, which is built into the executables: `[routing] strip` (hardware input 1–3 on Banana, 1–5 on Potato), `[routing] reference` (A1–A3, B1 or B2 on Banana; A1–A5 or B1–B3 on Potato), `[aec] stream_delay` (`auto` or a fixed value in ms) and `nearend_threshold` (AEC3's `suppressor.dominant_nearend_detection.enr_threshold`, 0–1), `[ns] engine` (`rnnoise`, `webrtc` or `off`) and `level` (WebRTC's: `low`, `moderate`, `high` or `very_high`), `[replay] seconds`, `folder` and `[log] folder`, `max_size_kb`, `files`. `--strip`, `--reference` and `--stream-delay` override them; `--strip-channels` and `--ref-channels` override the insert channels.
- The insert channels follow the layout of the VoiceMeeter type that `VBVMR_GetVoicemeeterType` reports before each registration: hardware strip n at 2(n−1) in the input insert; buses A1, A2, … then B1, B2, …, 8 channels each, in the output insert. Banana's (A1 at 0, B1 at 24, B2 at 32) is verified; Potato's (VoiceMeeter 8 in the SDK header: A1 at 0, B1 at 40) comes from the SDK header, and the log says so. Basic VoiceMeeter, unknown types, and a strip or bus the type lacks (unless its channels are given) are refused: no registration, one error in the event log, the reason in the tray's tooltip and one notification. It checks again every 10 s and registers once VoiceMeeter runs a type it supports.
- It runs unattended. VoiceMeeter may start after `vm_aec`: it waits and registers once VoiceMeeter answers. Closing and reopening VoiceMeeter or restarting its engine keeps the registration, since the callbacks resume by themselves. If VoiceMeeter runs without callbacks for 30 s, it logs in and registers again (then after 60 s, 120 s and so on up to 10 min while that does not help). Inserts held by another client are retried every 10 s.
- Events go to the event log, `%LOCALAPPDATA%\vm-echo-cancel\logs\vm_aec.log` by default, and to the console: start (with the version) and stop with the settings, the channel map, connection changes, pauses, mic resyncs, delay changes and margin warnings, watchdog trips and re-arms, reference anomalies, drops, keys pressed, errors, and once an hour a summary line (time per mode, IN call times, the median ERLE while the reference was active, the echo delay range, the stream delay, and counters since the previous summary). At 1 MB it moves to `vm_aec.1.log`, keeping 5 files. The status line stays on the console; `--console-log` also writes the other console lines to a file.
- The stream delay is the echo delay reported to AEC3, which applies it in whole 4 ms blocks, rounding down. The adaptive filter covers a window from it: 21 blocks (84 ms) by default, so 44–128 ms on the reference machine.
- The echo delay is measured continuously on a worker thread (GCC-PHAT on 1 s windows, 10–200 ms). After 10 usable windows the log reports the calibrated value and a suggested stream delay: the largest multiple of 4 ms at least one 4 ms block below the lowest delay seen so far. The tracker's jumps are shown on the console with their time and size; the mic resyncs behind them (VoiceMeeter inserting 2–5 blocks of zeros into the mic) go to the event log as they happen. While the measured echo delay is less than 1 ms above the stream delay, the status line and the log warn: echo arriving before the stream delay is outside AEC3's filter.
- `auto` (the default) learns the stream delay per pair of mic and speaker devices, as VoiceMeeter names the strip's and the bus's devices, and keeps it in `%LOCALAPPDATA%\vm-echo-cancel\state.ini` (or `--state`, UTF-8). A strip or bus without a device runs at 44 ms / 21 blocks and learns nothing:
  - First run of a device pair: from 44 ms / 21 blocks, after 10 usable windows the delay goes 12 ms below the lowest echo delay so far, with 24 blocks. After an hour of audio and 100 usable windows, possibly over several runs, it goes one block below the lowest echo delay, with 21 blocks or as many as reach 128 ms; that window end is kept from then on. A learned window end below 128 ms is moved to 128 ms when loaded.
  - Down one block when the echo delay comes within 1 ms of the stream delay; up one block when the lowest echo delay over the last hour of audio sits three blocks or more above it and the hour holds an upward jump. The filter length follows so that the window's far end stays put; a new length swaps in a rebuilt AEC3 engine, which re-adapts from scratch.
  - Each change is logged with its reason. A fixed value never changes; `a` adopts the suggestion for the run. Either way the filter length reaches the same 128 ms window end, up to 40 blocks: 21 blocks at 44 ms.
- Keys: `b` bypass on/off, `n` noise suppression on/off, `a` adopt the suggested delay (fixed delay only), `r` reset AEC3, `m` marker, `w` re-arm the watchdog, `s` save the replay buffer, `q` quit.
- The replay buffer keeps the last 60 s (`[replay] seconds`) of mic, reference and output in memory, about 74 MB, filled by the callback without locks. `s` saves it, on a thread of its own, to `%LOCALAPPDATA%\vm-echo-cancel\replays` (`[replay] folder`) as `<yyyymmdd-hhmmss>_replay_{mic,ref,out}.wav` with the same sidecar as `--record` plus a `replay` section (stream delay, AEC3's statistics, echo delay, resyncs and anomalies in the window), and `<yyyymmdd-hhmmss>_replay_set.json`. Use it when someone on a call hears themselves; the event log gives the command that measures it: `aec_harness --captures <folder> --manifest <folder>\<base>_set.json --live`. It supports 48 kHz with 192-sample blocks only; while VoiceMeeter runs another format, the event log says so once and `s` reports it.
- Noise suppression runs after AEC3, at 48 kHz only. Switched off from the tray or with `n`, it keeps running and AEC3's output is delayed by the suppressor's delay instead; it starts on at every start. RNNoise adds 960 samples (20 ms), WebRTC NS 333.
- Bypass keeps AEC3 adapting and outputs the raw mic delayed by the processed path's latency: `AecProcessor`'s FIFO plus APM's own delay, measured at start-up, plus the noise suppressor's (814 samples at 48 kHz / 192, 1774 with RNNoise). Switching therefore never shifts the output in time.
- The watchdog stops calling `AecProcessor` after 3 over-budget calls within 1 s and outputs the delayed mic. It re-arms itself after 60 s; the third trip within an hour latches it until re-armed with `w`.
- The callback never allocates, locks or waits, and flushes denormals to zero while processing (AEC3 slows down several-fold on a silent reference otherwise).
- A status line at the bottom of the console, overwritten once a second below the events (none when the output is redirected), shows the mode (AEC, BYPASS, WATCHDOG, WATCHDOG! when latched, NO CALLS), noise suppression on or off, the stream delay and filter length against the tracked echo delay, AEC3's ERL/ERLE, IN and OUT call times (min/mean/max/p99.9, calls over 50% and 100% of the block), reference anomalies (an IN without an OUT before it, an OUT without an IN after it), drops and pauses. A summary over the whole run is printed at exit.
- `--record LABEL` writes `<DIR>\<yyyymmdd-hhmmss>_LABEL_{mic,ref,out}.wav` (default `captures\m3`) and a sidecar like `vm_probe`'s, plus a `processing` section: the output delay, every mode and delay change and every marker, with sample positions. Recording starts once VoiceMeeter is connected. The console log goes next to them. The free disk space is logged first.
- If VoiceMeeter announces another sample rate or block size, a worker builds a new pipeline and the callback swaps it in; blocks with no matching pipeline pass through.

## AEC processing unit

`src/aec` holds what the live add-on runs on the audio thread: `AecProcessor` takes VoiceMeeter's stereo mic and reference blocks, regroups them into AEC3's 10 ms frames and returns the processed mic, 384 samples later for 192-sample blocks. APM adds about 430 samples of its own. `AecSettings::ns` adds noise suppression on AEC3's output, at 48 kHz only: WebRTC NS (a second APM with only its noise suppressor, levels `low` to `very_high`, 333 samples more) or RNNoise (960 samples more). Switched off, AEC3's output goes through a delay line of the same length instead, so switching never shifts the output. `process()` never allocates, locks or waits. A reset swaps in a standby engine that `service()` builds and destroys on a worker thread, and AEC3's statistics are published through a seqlock. `recommended_aec_settings()` holds the configuration tuned in M2; `Aec3Factory` is what lets APM use an `EchoCanceller3Config` other than the default, and is the only code compiled against AEC3's internal headers.

## AEC harness

`aec_harness` runs the recordings in `captures/` through `AecProcessor` exactly as the live input insert would: 192-sample blocks, the reference delayed by the sidecar's `live_ref_delay_samples`, and a reset at each pause when the settings ask for it. `src/harness/recording_set.json` names the recordings, annotates their far-end-only intervals and events, and defines synthetic clips: double-talk mixes with a known near end, delay jumps and gaps.

```
build\src\harness\Release\aec_harness.exe [--captures DIR] [--manifest FILE] [--out DIR] [--clips A,B,...]
                                          [--preset recommended|default] [--set KEY=VALUE]... [--live]
                                          [--no-audio] [--list] [--keys]
```

- `--live` measures the output `vm_aec` recorded instead of running `AecProcessor`, aligned with the mic by the sidecar's output delay; intervals where it was not AEC3's output (bypass, watchdog, pass-through) are skipped. `src/harness/live_set.json` names M3's live recordings in `captures\m3`: `--captures captures\m3 --manifest src\harness\live_set.json --live`. A `vm_aec` replay comes with a set of its own. Output goes to `build\m3\live`.
- The mic noise floor comes from the set's `nearend` recording; a set without one takes each clip's own.
- `--set` changes one setting after the preset: an `AecSettings` field (`ref_channels`, `high_pass`, `reset_after_pause`, `stream_delay_ms`), `multichannel=default|none`, `ns.engine=off|webrtc|rnnoise`, `ns.level=low|moderate|high|very_high`, or an `EchoCanceller3Config` field path such as `filter.refined.length_blocks`. `--keys` lists them all with their values.
- A recording in the manifest may be cut to `start`/`end` seconds, and may name `segments` (`name`, `start`, `end`) measured on their own.
- Output goes to `build\m2\<preset>` unless `--out` says otherwise. Per clip: `in.wav` (mic), `out.wav` (processed, aligned with `in.wav`), `ab.wav` (stereo, left `in`, right `out`), `linear.wav` (AEC3's linear filter output, 0–8 kHz at 16 kHz), `near.wav` (the clean near end of synthetic double-talk), `aec.wav` (with noise suppression: AEC3's output before it, aligned with `out.wav`), `metrics.json` and `timeseries.csv` (100 ms steps). Per run: `summary.md`, `metrics.json` and `settings.txt`.
- Metrics are measured above 100 Hz. Far-end only: echo reduction overall and in 1 s windows, for the linear filter alone and the final output in 0–8 kHz, the residual relative to the mic noise floor, and the share of 100 ms windows more than 6 dB above it. Synthetic double-talk: near-end attenuation where the near end dominates the echo by 6 dB, log-spectral distance and STOI against the clean near end. Events: echo reduction before and after, re-convergence time and leaked echo. Processing time per `process()` call.
- With noise suppression, every metric is also taken on AEC3's output before it (`aec <section>` in `metrics.json`), and the output is compared with it per clip and segment: the level change in steady pauses, in noise without near end (also its loudest 100 ms windows), in near-end speech and in far-end-only frames, and STOI against AEC3's output.

## Release package

`.\build.cmd package`, or `.venv\Scripts\cpack.exe --preset release` after a build, writes `build\package\vm-echo-cancel-<version>-win64.zip` (`cmake/package.cmake`). It holds, in a folder of the same name:

- `vm_aec.exe` and `vm_aec_console.exe`;
- `vcruntime140.dll`, `vcruntime140_1.dll` and `msvcp140.dll` from the compiler's VC++ redistributable, so that no VC++ Redistributable needs installing;
- `vm_aec.default.ini`, `README.txt` (the user guide, `package/README.txt`), `LICENSE.txt` and `THIRD-PARTY-NOTICES.txt`, assembled from the dependencies' license files.

Packaging fails if an executable or a shipped DLL imports a DLL that is neither shipped nor part of Windows (`dumpbin /dependents`; `cmake/package_install.cmake`). `VoicemeeterRemote64.dll` is not imported: `vm_aec` loads it at run time from VoiceMeeter's installation folder.

The version comes from the environment variable `VMEC_VERSION`, else `git describe` of the nearest `v*` tag, else `0.0.0-dev`, taken at configure time. It names the zip and goes into the executables' version resource and the event log's start line.

## CI and releases

`.github/workflows/ci.yml` runs on `windows-2022` (VS 2022 and the Windows SDK 10.0.26100; `windows-latest` has only VS 2026):

- Pull requests to main, except those touching only Markdown or `docs/`: `build.cmd`. Tests that need VoiceMeeter or `captures/` skip.
- Tags `v*`: the same, then the release zip, attached to a GitHub Release with notes generated from the merged pull requests. A tag with a hyphen (`v1.0.0-rc1`) makes a prerelease.
- Pushes to main: only refresh the webrtc-audio-processing cache (`build/apm/out` and `build/apm/src`), since caches are shared across refs only from the default branch.

To release, push a tag on main: `git tag v1.0.0` and `git push origin v1.0.0`.

## Dependencies

- [webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing) 2.1: fetched as a SHA256-pinned release tarball and built with Meson as a static `/MD` release library; see `cmake/webrtc_apm.cmake` and `cmake/patches/`. A build directory whose `apm/out` was installed from the same inputs (tarball, patch, tools, toolset, SDK and path, in `apm/out/build-key.txt`) uses it without running the external build again.
- [RNNoise](https://github.com/xiph/rnnoise) 0.2 (BSD-3-Clause): fetched as a SHA256-pinned release tarball, which includes the default model, and built by CMake with its SSE2 code; see `cmake/rnnoise.cmake`. Its license is in `third_party/rnnoise/LICENSE`; the release package's notices include it.
- [Voicemeeter-SDK](https://github.com/vburel2018/Voicemeeter-SDK): `VoicemeeterRemote.h`, vendored in `third_party/voicemeeter/`.
