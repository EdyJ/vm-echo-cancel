# vm-echo-cancel

Echo cancellation for the whole system, as a VoiceMeeter add-on. Whatever your speakers play (call voices, music, games) is removed from your microphone before it reaches Teams, Meet, Discord or any other app, so you can take calls on speakers with a regular microphone.

**[Download the latest release](https://github.com/EdyJ/vm-echo-cancel/releases/latest)**

## Why

Browsers and call apps cancel only the sound they play themselves: music, games and other apps still reach the other side. Tools that take the speaker signal from Windows' loopback get nothing when VoiceMeeter drives the speakers. vm-echo-cancel runs inside VoiceMeeter, so its reference is exactly what goes out to your speakers.

## Features

- WebRTC's echo canceller (AEC3) on a VoiceMeeter hardware input, with the speaker bus (A1) as the echo reference.
- Learns the echo delay of each pair of microphone and speakers by itself.
- Noise suppression after echo cancellation (RNNoise), switched on and off from the tray.
- Runs from the notification area, optionally at login, and notifies you only when echo cancellation is off without you asking for it.
- No installer, no administrator rights, nothing else to install.

## Requirements

- Windows 10 or 11, 64-bit.
- VoiceMeeter Banana or Potato at 48 kHz. Banana is tested; Potato's channel layout comes from the VoiceMeeter SDK and has not been checked on a running Potato. Basic VoiceMeeter is not supported.

## Quick start

1. Download `vm-echo-cancel-<version>-win64.zip` from [Releases](https://github.com/EdyJ/vm-echo-cancel/releases) and unzip it to a folder where it can stay.
2. Run `vm_aec.exe`. The executables are not signed, so Windows SmartScreen may warn the first time: choose "More info", then "Run anyway".
3. In VoiceMeeter:
   - your microphone on hardware input 1, routed to a B bus only, never to A1. Your call app takes that B bus as its microphone: on Banana, B2 is the recording device "Voicemeeter Out B2";
   - your speakers on A1, with everything you hear from them routed to A1.
4. Click the vm_aec icon in the notification area and tick "Start at login".

A green disc in the notification area means echo cancellation is on.

Echo cancellation must come first in the microphone chain: switch off the microphone driver's automatic gain and noise suppression, don't feed the input from a denoiser such as NVIDIA Broadcast, and keep compressors and "enhancement" effects off the speakers.

The [user guide](package/README.txt), also in the zip as `README.txt`, covers other routings, the tray icon and menu, settings, troubleshooting and uninstalling.

## Limits

- The microphone reaches your call about 37 ms later, with the default noise suppression.
- RNNoise removes steady noise, and typing while you are silent, but keyboard typing while you talk stays audible. A denoiser such as NVIDIA Broadcast can still run after vm_aec.

## Building from source

See [DEVELOPMENT.md](DEVELOPMENT.md): building and testing, the diagnostic tools, how it works inside, and releases.

## License

vm-echo-cancel is released under the [MIT License](LICENSE). It includes webrtc-audio-processing, Abseil, RNNoise and the VoiceMeeter Remote API header; their licenses are in `THIRD-PARTY-NOTICES.txt` in the release zip.

vm-echo-cancel is not affiliated with VB-Audio, the maker of VoiceMeeter.
