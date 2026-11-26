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
- `spsc_ring`: the lock-free single-producer/single-consumer ring across two threads.
- `wav_writer`: float32 WAV header and samples, before and after close.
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

## Dependencies

- [webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing) 2.1: fetched as a SHA256-pinned release tarball and built with Meson as a static `/MD` release library; see `cmake/webrtc_apm.cmake` and `cmake/patches/`.
- [Voicemeeter-SDK](https://github.com/vburel2018/Voicemeeter-SDK): `VoicemeeterRemote.h`, vendored in `third_party/voicemeeter/`.
