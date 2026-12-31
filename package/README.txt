vm-echo-cancel
==============

Echo cancellation for the whole system, as a VoiceMeeter add-on. Whatever
your speakers play (call voices, music, games) is removed from your
microphone before it reaches Teams, Meet, Discord or any other app, so you
can take calls on speakers with a regular microphone.

vm_aec runs in the notification area. It processes one VoiceMeeter hardware
input (your microphone) with WebRTC's echo canceller, using a VoiceMeeter
output bus (the one that feeds your speakers) as the echo reference, then
removes background noise with RNNoise.


Contents
--------

  1. Requirements
  2. Install
  3. VoiceMeeter routing
  4. Rules for the audio chain
  5. The tray icon
  6. Settings
  7. When someone hears themselves
  8. Troubleshooting
  9. vm_aec_console
  10. Uninstall


1. Requirements
---------------

- Windows 10 or 11, 64-bit.
- VoiceMeeter Banana, or VoiceMeeter Potato (VoiceMeeter 8), running at
  48 kHz. Banana is tested; Potato's channel layout comes from the
  VoiceMeeter SDK and has not been checked on a running Potato. Basic
  VoiceMeeter is not supported.
- Nothing else: the Visual C++ runtime ships in the zip, and no installer or
  administrator rights are needed.


2. Install
----------

1. Download vm-echo-cancel-<version>-win64.zip from the Releases page:
   https://github.com/EdyJ/vm-echo-cancel/releases
2. Unzip it to a folder where it can stay, for example a folder in your user
   profile. vm_aec runs from there.
3. Run vm_aec.exe. The exes are not signed, so Windows SmartScreen may warn
   the first time: choose "More info", then "Run anyway".
4. The vm_aec icon appears in the notification area (it may be hidden in the
   overflow behind the ^ arrow). Click it for the menu.
5. In the menu, tick "Start at login" to start vm_aec with Windows. It may
   start before VoiceMeeter; it waits for it.

Moving or upgrading: quit vm_aec from its menu, put the new copy in place,
run its vm_aec.exe, then turn "Start at login" off and on again. The login
entry holds the path of the vm_aec.exe that set it, so it keeps starting the
old copy until it is set again from the new one.

Only one vm_aec runs at a time. Starting vm_aec.exe again opens the running
one's menu.

On its first run vm_aec writes its settings file with the defaults (the same
as vm_aec.default.ini in the zip). Files it uses:

  %APPDATA%\vm-echo-cancel\vm_aec.ini            settings
  %LOCALAPPDATA%\vm-echo-cancel\state.ini        learned echo delays
  %LOCALAPPDATA%\vm-echo-cancel\logs\vm_aec.log  event log
  %LOCALAPPDATA%\vm-echo-cancel\replays\         saved replays


3. VoiceMeeter routing
----------------------

vm_aec subtracts from the microphone whatever goes out on the reference bus,
A1 by default. For that to work:

- Microphone: on a hardware input, input 1 by default. Route it to a B bus
  only (B1 or B2), never to A1. Your call app takes that B bus as its
  microphone: on Banana, B2 is the Windows recording device
  "Voicemeeter Out B2".
- Speakers: on A1. Everything you hear from the speakers must go out
  through A1: route the virtual inputs that carry Windows playback (the
  VAIO and AUX inputs) to A1.
- Headphones on another bus (A2, for example) need no echo cancellation and
  stay out of the reference.

If your speakers are on another bus, or your microphone on another input,
set [routing] in the settings (see 6).


4. Rules for the audio chain
----------------------------

Echo cancellation predicts the echo from what the speakers play. Anything
that changes the sound in a non-linear way between those two points breaks
the prediction.

- Echo cancellation goes first in the microphone chain. Switch off the
  microphone driver's automatic gain and noise suppression, and do not feed
  the input from a denoiser such as NVIDIA Broadcast. Apply that kind of
  processing after vm_aec, if at all; vm_aec has its own noise suppression.
- Never route the processed microphone to the reference bus (A1). vm_aec
  would cancel your own voice.
- No dynamics processing after the reference bus: no compressor, limiter,
  loudness or "enhancement" effects on A1 or in the speakers' driver. Plain
  equalisation is fine, here and on the microphone.


5. The tray icon
----------------

  green disc        echo cancellation on
  grey disc, bar    bypass: the microphone goes out unprocessed
  red triangle      watchdog: processing took too long, the microphone goes
                    out unprocessed
  grey ring         not connected: VoiceMeeter is not running or sends no
                    audio, or vm_aec does not support it (see the tooltip)

The tooltip shows the mode, the stream delay against the measured echo
delay, the echo reduction (ERLE), noise suppression on or off, and the latest
replay save.

Menu:

  Bypass                 microphone unprocessed, until unticked
  Noise suppression      on or off; it is on at every start
  Re-arm watchdog        shown while the watchdog is latched
  Save replay            see 7
  Open log folder
  Open settings          applied at the next start of vm_aec
  Start at login
  Restart                applies changed settings; the microphone goes out
                         unprocessed until vm_aec is running again
  Quit

vm_aec notifies only when echo cancellation is off without you asking for
it: vm_aec does not start on this VoiceMeeter (see 8), the watchdog latched,
or no audio from VoiceMeeter for 30 seconds after it had been running.


6. Settings
-----------

"Open settings" in the menu opens vm_aec.ini in your editor. Changes apply
the next time vm_aec starts: choose Restart in the menu. If the file has an
error, Restart shows it and vm_aec keeps running with the settings it has.
Each setting is explained in the file:

  [routing] strip        hardware input processed: 1-3 on Banana, 1-5 on
                         Potato
  [routing] reference    echo reference bus: A1-A3, B1, B2 on Banana;
                         A1-A5, B1-B3 on Potato
  [aec] stream_delay     auto, or a fixed value in ms (below)
  [aec] nearend_threshold
                         how easily echo suppression relaxes while you
                         talk, 0-1 (below)
  [ns] engine            rnnoise, webrtc or off
  [ns] level             strength of the webrtc engine
  [replay] seconds       length of the replay kept in memory
  [replay] folder, [log] folder, max_size_kb, files

The stream delay is how late the echo reaches the microphone, as told to
the echo canceller. It depends on the devices and drifts while VoiceMeeter
runs.

- auto (recommended) learns it for each pair of microphone and speaker
  devices and keeps it in state.ini: a first guess within minutes of audio
  on the speakers, a settled value after about an hour, then small
  corrections when the echo delay moves. To make vm_aec learn a pair again,
  quit it and delete that pair's [pair] section from state.ini.
- A fixed value never changes. The log warns while the measured echo delay
  comes within 1 ms of it; echo arriving earlier than the stream delay is not
  cancelled. Lower the value if that happens.

The near-end threshold decides when vm_aec takes the sound in the microphone
as your voice and relaxes the echo suppression. If the others hear bits of
themselves, lower it from 0.25 to 0.1, then to 0.05 or 0.02. The lower it is,
the more your voice is cut while both sides talk.


7. When someone hears themselves
--------------------------------

Choose "Save replay" in the menu right away. vm_aec keeps the last 60
seconds of microphone, speaker reference and processed output in memory, and
saves them to %LOCALAPPDATA%\vm-echo-cancel\replays as WAV files with a
.json description. The tooltip shows when the save finished.

The files hold the last minute of the call as you and your speakers heard
it, both sides of the conversation. Share them with care.

A replay can be measured with aec_harness, which comes with the source
build; the event log gives the command for each save. Replays need
VoiceMeeter at 48 kHz with its default buffer of 192 samples; with other
settings "Save replay" reports that it is unavailable.


8. Troubleshooting
------------------

"Open log folder" in the menu opens the folder of vm_aec.log. Each line has
the time, a kind and the text:

  start      vm_aec started, with its version and settings
  config     VoiceMeeter's version, the channels used, the devices
  connect    connected, registered, VoiceMeeter closed or back
  error      something failed; the text says what
  devices    the device pair and its learned stream delay
  delay      measured echo delay and stream delay changes
  warning    echo delay too close to the stream delay
  watchdog   trips and re-arms
  pause      VoiceMeeter's audio stopped for a moment
  resync     VoiceMeeter realigned the microphone input
  summary    once an hour: time per mode, echo reduction, echo delay range

Common cases:

- Grey ring, "not connected to VoiceMeeter": VoiceMeeter is not running, or
  it runs without audio. vm_aec keeps trying; the connect lines show what it
  sees.
- Grey ring, "not started": vm_aec refuses this VoiceMeeter. The tooltip and
  the error line say why: basic VoiceMeeter, or a strip or bus in the
  settings that this VoiceMeeter does not have.
- Error "the inserts are held by ...": another program uses VoiceMeeter's
  audio processing slot (another copy of vm_aec, vm_probe, or other
  VoiceMeeter add-on software). Quit it; vm_aec retries every 10 seconds.
- Your own voice is cut or garbled: the microphone reaches the reference bus.
  Route the microphone input to B buses only (see 3).
- Echo comes through: check that everything audible goes out through A1 and
  that nothing breaks the rules in 4. Look for warning lines. Save a replay
  while it happens (see 7).
- Red triangle: processing took too long three times within a second, often
  under heavy CPU load. It re-arms itself after 60 seconds; after three trips
  within an hour it stays off until "Re-arm watchdog".
- A message box when vm_aec starts names the problem: VoiceMeeter is not
  installed, or a line in the settings file is wrong.


9. vm_aec_console
-----------------

vm_aec_console.exe is the same as vm_aec, run from a console window, for
diagnostics: it shows a live status line and every event, and can record
microphone, reference and output to WAV files. Run it with an unknown option,
such as --help, to list its options. vm_aec and vm_aec_console cannot run at
the same time.


10. Uninstall
-------------

1. In the menu, untick "Start at login", then choose Quit.
2. Delete the vm_aec folder.
3. To remove settings, learned delays, logs and replays as well, delete
   %APPDATA%\vm-echo-cancel and %LOCALAPPDATA%\vm-echo-cancel.

vm-echo-cancel is released under the MIT License, in LICENSE.txt. The
licenses of the third-party software in vm_aec are in
THIRD-PARTY-NOTICES.txt.
