# vm-echo-cancel: design

What vm-echo-cancel is for, how it is built and why. Building, testing and releasing are in [DEVELOPMENT.md](../DEVELOPMENT.md).

## Goal
Calls on speakers (web Teams, Meet and Discord) with a regular mic. Nothing played through the speakers may be transmitted: music, call voices, game audio, anything.

**Rule:** mic out = mic in − everything rendered to the speaker bus.

## Why the current setup fails
- The browser's AEC (WebRTC) uses only the browser's own playback as reference. Desktop apps (WinAmp, games) are never cancelled. On the reference machine, Meet's AEC did not remove the far end's voice either (M4, `vm_aec` bypassed).
- NVIDIA Broadcast denoise runs before the browser's AEC. Its non-linear, time-varying processing breaks the echo-path model.
- VoiceMeeter drives A1 through kernel streaming, bypassing the Windows audio engine. Loopback-based AEC tools therefore get no reference.
- No ready-made Windows tool integrates with VoiceMeeter:
  - Evaluated: [aec-client](https://github.com/samudinzul/aec-client), [clean-mic](https://github.com/ebt55/clean-mic).
  - `IAcousticEchoCancellationControl` requires Windows 11 and driver support.
  - The X4's CrystalVoice hardware AEC was rejected because it ties the solution to that device.

## Architecture
```
Strip 1 (mic) ──► input insert: AEC3(mic, ref) ──► strip 1 ──► B2 ──► call app
Bus A1 ─────────► output insert: copy A1 L/R to reference ring, pass-through
```
- VoiceMeeter Remote API audio callback (`VBVMR_AudioCallbackRegister`, IN | OUT). Mic and reference share VoiceMeeter's clock, so no resampling or virtual cable is needed between them.
- The acoustic echo path crosses the speaker and mic device clocks. The echo delay drifts down (about 33 ppm measured) and jumps up by 8, 12, 16 or 20 ms when VoiceMeeter resynchronises the mic input by inserting 384, 576, 768 or 960 zero samples (9 times in M3's hour, 18 times in M4's 113-minute call). The resulting sawtooth band shifts between sessions: 50–71 ms in M1, 48.6–70.5 ms over M3's one-hour run, 50.6–69.1 ms over M4's call and 43.9–67.7 ms over M5a's validation day, as AEC3 sees it (one block less than mic vs same-cycle A1). AEC3 re-adapts after each jump. Shifting its filters by the inserted blocks ([#13](https://github.com/EdyJ/vm-echo-cancel/issues/13)) cut the 0.1–0.4 s leak right after synthetic jumps, but did not improve echo reduction after real resyncs: on sparse call speech the linear filter contributes only 1–8 dB, and the suppressor does the rest. Not adopted.
- The reference is the previous block's A1 output, which still precedes the acoustic echo.
- VoiceMeeter runs 192-sample blocks at 48 kHz. Patch Insert is not needed for the callback's input insert.
- Banana 2.1.3.0 delivers 34 input-insert and 64 output-insert channels. The positions checked so far follow Banana's documented map (strip 1 = 0–1, AUX = 14–15, A1 = 0–1).
- Restarting VoiceMeeter or its audio engine sends no callback event: callbacks pause, then resume without registering again. A restart shifts the echo delay by a few ms. Without a reset the audible leak lasts about 0.1 s; a reset made no difference on real restarts and was worse on synthetic gaps. The add-on logs the pause and keeps the AEC state (`reset_after_pause` off; the reset hook remains). Both kinds of restart write 160 ms of zeros into the mic. Live, the leak lasted about 0.4 s after an audio-engine restart (245 ms without callbacks) and 0.4–0.6 s after closing and reopening VoiceMeeter (18.5 s without callbacks). Plugging in or unplugging a monitor with audio does not interrupt VoiceMeeter's engine.
- VoiceMeeter occasionally runs two input inserts before their output inserts (IN, IN, OUT, OUT): once in an hour of M3, and once in M1's probe recordings. The mic also carries one block of exact zeros at that moment, in both cases. The add-on then processes one block against a silent reference and counts it as a reference anomaly.
- Engine: WebRTC AEC3 ([webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing)) at 48 kHz with a stereo reference, configured through our own `EchoCanceller3` factory (2.1 installs none). The FIFO to 10 ms frames adds 384 samples for 192-sample blocks and APM about 430 more: about 17 ms in total. On loud music the output carries AEC3's comfort noise. Its level comes from a background estimate taken from the raw mic, which the music still in the mic raises. It was inaudible at the far end in M4.
- Noise suppression follows AEC3 in the same 10 ms frame loop, at 48 kHz only.
  - Engines: RNNoise 0.2 by default (960 samples of delay), WebRTC NS as an option (a second APM with only its noise suppressor, 333 samples).
  - Switched off, AEC3's output goes through a delay line of the same length, so switching never shifts the output.
  - With RNNoise the output is about 37 ms late in total.
- AEC3's own delay estimator does not lock reliably on the reference machine (never on music). The add-on reports the echo delay to AEC3 instead (`set_stream_delay_ms` with `use_external_delay_estimator`).
  - AEC3 applies the reported delay in whole 4 ms blocks, rounding down. The value sits one block below the shortest echo delay of the setup, and the adaptive filter reaches past the longest one plus the room's echo tail, to 128 ms at least: 44 ms and 21 blocks in M3/M4, 36 ms and 23 blocks on M5a's validation day.
  - It depends on the setup and moves between sessions. By default (`auto`) the add-on learns it per mic and speaker device pair, from the echo delay it measures on a worker thread (GCC-PHAT):
    - a fast guess within minutes;
    - one block below the lowest echo delay after an hour of audio;
    - then one block down when the echo delay comes within 1 ms of it, or one block up when the lowest echo delay over an hour sits three blocks above it.
  - A fixed value disables this; it warns while the echo delay is less than 1 ms above it. On the validation day a fixed 44 ms would have had no margin.
- The callback runs on VoiceMeeter's time-critical thread: no locks, allocations, I/O or waits. Non-real-time work goes through lock-free rings. AEC3's stereo-content detection is off, because switching between mono and stereo processing reallocates inside `ProcessStream`. APM statistics are read on the audio thread and published lock-free. Denormals are flushed to zero while processing: AEC3 slowed down several-fold on a silent reference otherwise. Live, a 192-sample block takes 60–100 µs on average and under 1.1 ms at worst (M3's hour, M5a's validation day). With RNNoise: 128 µs on average, p99.9 1.0 ms, at most 1.4 ms (M6's live check).
- Two front ends run the same runtime (`live::Runtime`):
  - `vm_aec.exe` from the notification area, for daily use and what starts at login;
  - `vm_aec_console.exe` from the console, for diagnostics and recordings.
  - One runs per session (mutex `Local\vm-echo-cancel`); a second `vm_aec` opens the running tray's menu.
- The tray notifies only when echo cancellation is off unasked: the watchdog latched, or no callbacks for 30 s after they had arrived. Bypass, a watchdog trip that re-arms itself and the delay-margin warning show in the icon and tooltip only.
- The processed strip and the reference bus are configurable; defaults are hardware input 1 and A1. The insert channels follow the layout of the type `VBVMR_GetVoicemeeterType` reports: Banana (verified) and Potato (from the SDK header, which names Potato's layout "Voicemeeter 8"). Basic VoiceMeeter and unknown types are refused: no registration, one tray notification, and the reason in the tooltip.

## Constraints
- AEC goes first in the mic chain. Non-linear processing (denoise, AGC, compressor) goes after it.
- The mic strip must never be routed to the reference bus, or the user's own voice would be cancelled.
- No dynamics processing after A1 (speaker-device DSP) or before AEC (mic AGC). Linear EQ is fine.

## Decisions
- C++17, VS 2022, CMake.
- VoiceMeeter Banana upgraded to 2.1.3.0 for M1.
- Noise suppression is built in (M6): RNNoise after AEC3, on by default, switchable from the tray. NVIDIA Broadcast is clearly better when typing while talking; it stays available manually after AEC through B1. DeepFilterNet was evaluated offline ([#24](https://github.com/EdyJ/vm-echo-cancel/issues/24)) and not integrated: clearly better than RNNoise on typing while talking, but it mutes some words (DF3) or adds hiss after them (low-latency DF3), and its runtime, CPU and latency cost outweighs the gain. The call platform's own noise removal runs on top of RNNoise.
- Start at login is a per-user `Run` entry (HKCU, value `vm-echo-cancel`), toggled from the tray menu; no installer, no admin rights.
- Releases: CI on GitHub Actions `windows-2022` (VS 2022; `windows-latest` has only VS 2026) for pull requests to main and `v*` tags. A tag publishes `vm-echo-cancel-<version>-win64.zip` as a GitHub Release, with the VC++ runtime DLLs app-local, so it runs with no build tools and no VC++ Redistributable. The version comes from the tag.
- Scope: converge on a working daily-use AEC tool. Hardening or polish that daily use doesn't need (for example, event-log resilience) is out of scope for the remaining milestones; record it as a note instead of building it.

## Reference machine
- Speakers: Sound Blaster X4 (USB Audio 2.0 class driver) on A1.
- Mics: Logi C270 webcam, X4 mic input, EPOS GTW 270 headset.
- VoiceMeeter Banana 2.1.3.0 (`VoicemeeterRemote64.dll` 1.1.3.0) at 48 kHz:
  - Logi C270 on hardware input 1 (strip 1) → B2 only
  - Desktop (VAIO) and Comms/Music (AUX) → A1 in speaker mode, A2 (headset) in headphone mode. The AEC reference is A1 only: whatever reaches the speakers.
  - B2 = Mic Out, the default communications capture device
- Browser: Vivaldi.

## History
The milestones, in the order they were done. Each issue holds its findings.
- [#1](https://github.com/EdyJ/vm-echo-cancel/issues/1) M0: Build setup and AEC3 library
- [#2](https://github.com/EdyJ/vm-echo-cancel/issues/2) M1: Probe and pass-through callbacks
- [#3](https://github.com/EdyJ/vm-echo-cancel/issues/3) M2: Offline AEC harness and tuning
- [#4](https://github.com/EdyJ/vm-echo-cancel/issues/4) M3: Live AEC in the VoiceMeeter callback
- [#5](https://github.com/EdyJ/vm-echo-cancel/issues/5) M4: Validation on real calls
- [#13](https://github.com/EdyJ/vm-echo-cancel/issues/13) M4b: Keep AEC3 aligned across VoiceMeeter mic resyncs (not adopted)
- [#6](https://github.com/EdyJ/vm-echo-cancel/issues/6) M5a: Unattended runtime
- [#14](https://github.com/EdyJ/vm-echo-cancel/issues/14) M5b: Tray app and autostart
- [#7](https://github.com/EdyJ/vm-echo-cancel/issues/7) M6: Built-in noise suppression
- [#15](https://github.com/EdyJ/vm-echo-cancel/issues/15) M5c: Release package and CI
- [#24](https://github.com/EdyJ/vm-echo-cancel/issues/24) M6b: Evaluate DeepFilterNet (not integrated)
