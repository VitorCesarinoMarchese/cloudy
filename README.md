# Cloudy

[![CI](https://github.com/VitorCesarinoMarchese/cloudy/actions/workflows/ci.yml/badge.svg)](https://github.com/VitorCesarinoMarchese/cloudy/actions/workflows/ci.yml)

Cloudy shares your screen with friends, with little delay. Click **Share my screen**, send a friend the code,
and they paste it to watch. The video is encrypted and goes straight from your PC to theirs, with no
account and never through a relay.

![The app while sharing, and a game on another PC shown in the app](docs/images/app.png)

**[Download for Linux](https://github.com/VitorCesarinoMarchese/cloudy/releases/latest)** ·
**[How to use it](docs/tutorial.md)**

**Windows is in beta.** It is on the [releases page](https://github.com/VitorCesarinoMarchese/cloudy/releases)
as a pre-release. Microsoft Defender may block it, because it is new and unsigned. If it says the file has a
virus, [don't get around it](docs/windows.md#installer).

## Quick start

1. You and your friend both download `Cloudy-x86_64.AppImage`, allow it to run as a program in its **Properties**,
   and double-click it.
2. You click **Share my screen**, then **Copy code**, and send it to them.
3. They click **Watch a friend**, paste the code, and click **Add & watch**.
4. The first time, they read you a number. If yours is the same, click **Let them in**.

If you already use [Tailscale](https://tailscale.com), you can choose it in **Settings** instead.

The [tutorial](docs/tutorial.md) shows each step with pictures, and what to do when something
goes wrong.

## What it does

- Streams a Linux screen as H.264 at up to 1080p and 60 FPS, encoded on NVIDIA, Intel or AMD
  graphics, or on the CPU.
- Lets up to eight friends watch at once, and lists who is watching.
- Remembers friends, so they paste your code only once.
- Sends video only over a direct connection. Where none is possible, it says so and sends nothing.
- Lowers the bitrate when the connection is slow, and recovers by itself from lost packets and
  restarts.

It has been tested between two Linux PCs, one of them sharing a game over Wi-Fi. It has not been
tried yet on a friend's own PC, or on AMD graphics. The
[app guide](docs/app.md#what-has-been-tested) lists what has and hasn't been tested.

## How it works

```text
screen → PipeWire → H.264 encoder → encrypted UDP, always direct → decoder → window
                          ↑                      |
                          └── loss, delay, keyframe requests
```

The streaming programs are written in C++23, the app in Rust with
[egui](https://github.com/emilk/egui), and the connection in Go with
[Tailcat](https://github.com/tailscale/tailcat). To read more:

- [App](docs/app.md): the code, keys, and speed
- [Connecting without an account](docs/link.md), and why no relay carries video
- [Design decisions](docs/design.md) and the [network protocol](docs/protocol.md)
- [Session security](docs/sessions.md): keys, encryption, and their limits
- [Adaptive bitrate](docs/adaptive.md) and [packet pacing](docs/bandwidth.md)
- [NVIDIA](docs/nvidia.md) and [Intel and AMD](docs/vaapi.md) encoding
- [Study notes](docs/obsidian/README.md): the whole system in reading order
- [All documentation](docs/)

## Milestone status

- [x] Milestone 1: synthetic frame transport over UDP
- [x] Milestone 2: packet loss and stale-frame handling
- [x] Milestone 3: Linux PipeWire screen capture
- [x] Milestone 4: H.264 software encoding and decoding
- [x] Milestone 5: NVENC and NVDEC acceleration, with a [known NVIDIA driver leak](docs/nvidia-leak-investigation.md)
- [x] Milestone 6: low-latency Linux rendering
- [x] Milestone 7: network telemetry and adaptive bitrate
- [ ] Milestone 8: Windows capture abstraction
- [ ] Milestone 9: Windows hardware encoding and decoding
- [ ] Milestone 10: Windows rendering and Winsock transport
- [ ] Milestone 11: Linux and Windows interoperability
- [x] Milestone 12: Tailscale session security and network recovery

A milestone is ticked only after it was tested on real hardware.

- **Windows (8 to 11)** is in beta. A Windows 11 PC has shared its screen with a Linux laptop, but most of the
  [checklist](docs/windows.md#checklist-for-a-real-pc) is still open.
- **NVIDIA (5)** works, but NVIDIA's driver leaks a few hundred bytes when an encoder opens.
  Small programs without Cloudy's code leak the same amounts, so the milestone was closed with
  the leak documented.

## Build and test

Use a C++23 compiler and CMake 3.25 or newer. Python 3 enables the subprocess integration tests and RSS benchmarks. All builds require libsodium 1.0.18 or newer and the FFmpeg `libavcodec`, `libavutil`, and `libswscale` development libraries. Software encoding requires FFmpeg with `libx264`. Sound requires the Opus and PipeWire development libraries; `-DCLOUDY_SOUND=OFF` omits it. Capture-enabled builds also require the PipeWire and GIO Unix development libraries. On Linux, VAAPI encoding requires libva and libdrm; `-DCLOUDY_VAAPI=OFF` omits it. Encoding the screen on an NVIDIA GPU without copying it through the CPU requires EGL, OpenGL ES, and libdrm; `-DCLOUDY_NVIDIA_IMPORT=OFF` omits it. Use `-DCLOUDY_CAPTURE=OFF` to build the transport, software codec, and receiver without desktop capture.

Live preview builds require SDL3 3.2 or newer. Use `-DCLOUDY_RENDER=OFF` to omit
SDL3 and the window. Live windows use Wayland or X11; snapshot modes remain
usable without a display.

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j2
ctest --test-dir build-release --output-on-failure
```

Run the same tests with AddressSanitizer, LeakSanitizer, and UndefinedBehaviorSanitizer:

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug -DCLOUDY_SANITIZE=ON
cmake --build build-sanitize -j2
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-sanitize --output-on-failure
```

To build the app too, see [the app guide](docs/app.md#build-it). To run the streaming programs by
hand and measure them, see [the development guide](docs/development.md).

Cloudy was first called L.A.R.P. That name remains in old measurement logs and in the network
format, so that both versions can still connect.

## License

[MIT](LICENSE). The libraries that Cloudy links to have their own licenses; FFmpeg
builds with `libx264` are covered by the GPL.
