# Sound

Cloudy sends what the apps on the sharer's PC play, except voice chat. Friends on the same
call would otherwise hear their own voices back.

```sh
./build-release/cloudy-client --view-h264 127.0.0.1 5000 60 --sound
./build-release/cloudy-host --h264 127.0.0.1 5000 30 60 --adaptive 8000 --sound
```

If sound cannot start, both print `Sound: unavailable` with the reason and continue with the
video. `--h264-synthetic` with `--sound` sends a steady tone instead.

## What is shared

On Linux, the host links itself to every app that plays through PipeWire, next to the link to the
speakers. [On Windows](windows.md#differences-from-linux), it records each program by itself. What the sharer hears does not change. It leaves out:

- **Call apps**, by the names in [`voice_apps.hpp`](../capture/voice_apps.hpp): Discord and its
  variants, TeamSpeak, Mumble, Zoom, Skype, Teams, Signal, Element, WhatsApp, and any app whose stream is named
  `WEBRTC VoiceEngine`. All of their sound is left out, also notifications.
- **Cloudy's own playback**, so that two people who watch each other get no echo.
- **Loopbacks and effects** such as EasyEffects, which repeat what the apps already play.

A call in a browser is shared, because PipeWire sees only the browser. So is the voice chat inside
a game. The microphone is never recorded.

## How it travels

| Part | Choice |
|---|---|
| Compression | Opus, 128 kbps stereo, in 10 ms packets without the speech modes |
| Lost packets | Each packet repeats the one before it. For longer losses, Opus fills in |
| Encryption | The same [session](sessions.md) as the video, only to viewers who were let in |
| Data | About 0.35 Mbps for each viewer. Nothing after a second of silence |

Capture and encoding run on their own thread. The thread that sends the video also sends the
waiting sound, between the packets of a picture.

The viewer keeps a small reserve of sound, 30 ms at first. If sound comes too late, the reserve
grows by 10 ms, up to 200 ms. After 20 seconds in which it was never needed, it shrinks by 5 ms.
Sound cards do not run at exactly the same speed, so the viewer plays up to 0.3% faster or slower
to keep the reserve steady. Sound and picture are both shown as soon as possible and are not
synchronized to each other.

## Status lines

| Label | Meaning |
|---|---|
| Sound blocks | Packets played |
| Sound repaired | Lost blocks that the next packet still carried |
| Sound lost | Blocks that stayed lost |
| Sound gaps | Times that sound came too late |
| Sound skipped ms | Sound dropped to catch up after a stall |
| Sound reserve ms | The current reserve |

## What has been tested

`tests/sound_share.py` runs a private sound server with two silent pairs of speakers, an app that
beeps, and one that calls itself Discord. On one laptop, in one run each:

| | Good network | 5% loss, up to 30 ms of delay |
|---|---|---|
| Beeps at the friend's | as loud as at the sharer's | as loud |
| The call at the friend's | not there | not there |
| From the sharer's speakers to the friend's | 50 ms | 61 to 82 ms |
| Lost blocks repaired | none lost | 28 of 31 |

Both sides shared one sound server with a short period there. Two real PCs, each with its own
sound card, are likely slower, and that has not been measured.

On two real PCs over Wi-Fi, a browser's video was heard for half a minute without lost blocks and
with two short gaps. People who spoke in the real Discord app were not heard. Not tested: games.
Sound on Windows has only been tested on [CI machines](windows.md#what-has-been-tested).
