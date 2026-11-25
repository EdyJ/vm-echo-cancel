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
- `vmremote_load`: finds `VoicemeeterRemote64.dll` through VoiceMeeter's uninstall registry key and resolves its entry points without logging in. It is skipped when VoiceMeeter is not installed.

After the first run, `build/vm_echo_cancel.sln` opens in Visual Studio. The workflow steps can also run separately:

```
.venv\Scripts\cmake.exe --preset vs2022
.venv\Scripts\cmake.exe --build --preset release
.venv\Scripts\ctest.exe --preset release
```

## Dependencies

- [webrtc-audio-processing](https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing) 2.1: fetched as a SHA256-pinned release tarball and built with Meson as a static `/MD` release library; see `cmake/webrtc_apm.cmake` and `cmake/patches/`.
- [Voicemeeter-SDK](https://github.com/vburel2018/Voicemeeter-SDK): `VoicemeeterRemote.h`, vendored in `third_party/voicemeeter/`.
