# The Linux download

`Cloudy-x86_64.AppImage` is the whole [app](app.md) in one file of about 16 MB. There is nothing
to install or build.

## Use it

1. Download it from the
   [releases page](https://github.com/VitorCesarinoMarchese/cloudy/releases).
2. Right-click the file, open **Properties**, and allow it to run as a program. The name of this
   setting depends on the desktop: "Executable as Program" in GNOME, "Is executable" in KDE.
3. Double-click it, then follow [the tutorial](tutorial.md#share-your-screen).

To remove it, delete the file. The codes are kept in `~/.config/cloudy`.

It needs a 64-bit Intel or AMD PC with glibc 2.36 or newer, which means Ubuntu 24.04, Debian 12,
or anything more recent. Sharing also needs PipeWire and a desktop portal, which current GNOME, KDE and
Hyprland setups have. NVIDIA encoding needs driver 470 or newer. The download can't update itself.

## Build it

[`build.sh`](../packaging/linux/build.sh) makes the file in a Debian 12 container:

```sh
docker run --rm -v "$PWD:/cloudy" -w /cloudy debian:bookworm-slim sh -c '
  packaging/linux/install-dependencies.sh &&
  curl -sSfL https://sh.rustup.rs | sh -s -- -y --profile minimal &&
  PATH="$HOME/.cargo/bin:$PATH" packaging/linux/build.sh build-package'
```

The file is then in `build-package/output`, with the source code of x264 and FFmpeg, which has to
be offered next to it. CI does the same for each pull request. Pushing a tag such as `v0.1.0` also
creates a draft release, which stays private until someone publishes it.

## How it works

- **Debian 12** is old on purpose. A program needs at least the glibc it was built with.
- **FFmpeg** is built with only Cloudy's three H.264 encoders and its decoder, and is part of the programs,
  like x264, libsodium and Opus. No other FFmpeg on the PC is used or needed.
- **Graphics and desktop libraries** (EGL, OpenGL ES, libdrm, libva, PipeWire, GLib) come from the PC,
  because they have to match its drivers and services. If the PC has no libva or PipeWire, the file's own
  copy is used so that Cloudy still starts.
- **Downloads are pinned.** The script checks the SHA-256 of FFmpeg, NVIDIA's headers and the
  AppImage tools. FFmpeg's was taken from a file whose signature was verified.
- **`cloudy-link`** is built with a pinned Go, and its modules are checked against `link/go.sum`.
- **The license** of the whole file is the GPL, version 2 or later, because of x264. Cloudy's own code stays under
  the MIT license. All license texts are in the file, in `usr/share/licenses`.

## What has been tested

- Cloudy's test suite, on the programs in the file.
- On an Arch Linux laptop with Intel graphics: the file itself, sharing to a second copy
  of itself on an off-screen X11 display with real mouse clicks. Nothing kept running after both closed.
  VAAPI encoding and decoding, and PipeWire capture of a test picture.
- On an Arch Linux PC with a GTX 1660 Ti: NVENC and software encoding of a test picture.
- On clean Ubuntu 24.04 and Debian 13 containers: the programs start and encode in software. Containers have no
  desktop, so the window was not tested there.

Not tested: opening the file on a desktop other than Hyprland and X11, choosing a real screen
from this build, and AMD graphics.
