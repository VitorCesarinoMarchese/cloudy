# Windows

[The app](app.md), screen capture, sound, the receiver, software H.264, adaptive bitrate, and
encrypted sessions work on Windows 10 or newer, with or without Tailscale.
`--codec nvidia` encodes on a GTX 1660 Ti, and the app uses it by itself. Decoding with it is untested. There is
no GPU codec for Intel and AMD on Windows.

## Installer

`Cloudy-Setup.exe` installs [the app](app.md) for the current user, without asking for an
administrator. It adds Cloudy to the Start menu and to the list of installed apps, where it can
be removed. The codes stay in `%LOCALAPPDATA%\cloudy`.

The installer has no paid signature, so Windows warns that it is from an unknown publisher:
click **More info**, then **Run anyway**. The first time you share, Windows asks whether
`cloudy-link` or `cloudy-host` may use the network. Allow it, or your friend may not reach you.

If Microsoft Defender instead says that the file has a virus, do not get around it. Defender once
blocked a build of the installer as `Trojan:Win32/Wacatac`, with the ending `!ml` for a guess by machine
learning. CI now scans each installer with Defender and its online service (`packaging/windows/scan.ps1`).
That is not enough: on 2026-12-31 a scan found nothing in an installer that Defender then blocked, as
`Wacatac.C!ml`, when two people opened it on their PCs. Such a file has to be reported to Microsoft.

CI builds it with [`build.sh`](../packaging/windows/build.sh) for each pull request, as the
artifact `cloudy-windows`. Releases have it since v0.3.0-beta.1.
Like [the Linux download](download.md#how-it-works), it carries its own small FFmpeg and is under the GPL.

## Build

Install [MSYS2](https://www.msys2.org), open its CLANG64 shell, and run:

```sh
pacman -S --needed mingw-w64-clang-x86_64-{clang,cmake,ninja,pkgconf,ffmpeg,libsodium,opus,sdl3,python}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The commands and options are the same as on Linux. Run the programs from the CLANG64
shell, which has the needed DLLs on its path.

## Differences from Linux

- Capture uses DXGI Desktop Duplication. It takes the primary monitor without asking,
  while Linux shows a picker. Rotated monitors are refused. Windows delivers the mouse
  pointer apart from the picture, so the program draws it in.
- [Sound](sound.md) comes from Windows, which can record single programs since Windows 10
  version 2004. Cloudy records each program except voice apps and itself, and mixes them. Windows
  records a program together with all those it started. So a program that started a voice app is
  left out while that runs, as is the desktop with its notification sounds.
- Key files get an access list that names only the current user. `cloudy-host` and
  `cloudy-client` refuse a key file that another ordinary account can read, as they
  refuse a mode other than 0600 on Linux.
- Winsock does not report the full size of a datagram that was cut off, so the
  receiver knows only that it was too large.
- Windows reports a closed port on the other side as a receive error. The socket
  turns that off, because UDP senders must survive a receiver restart.
- Sleeps are about 1 ms at best, so packets are paced in bursts at least that far
  apart.

## What has been tested

CI runs every test on GitHub's Windows Server 2025 machines, in Release and with
AddressSanitizer and UndefinedBehaviorSanitizer. LeakSanitizer does not support
Windows. Instead, `windows-resources` repeats the life cycle of sockets, key files,
and codecs, and fails if handles or live heap allocations keep growing.

The `dxgi-capture` test shows a small window in three known colors and finds each one
in frames captured from the runner's desktop. That desktop is virtual and has no GPU.

CI also installs `Cloudy-Setup.exe`, opens two copies of the app, and shares and watches with real
mouse clicks and without Tailscale (`tests/windows_app.py`). Mesa draws the window without a GPU, and
the sound goes to a virtual sound card. It checks that the video and the sound arrive, that
nothing keeps running afterwards, and that the uninstaller removes every file.

The `windows-sound` test plays tones from four programs named like two games, Discord, and
Cloudy's own viewer. Both games must be recorded at their full volume, and the other two not at all.

CI also streams between a native Windows build and a Linux build in WSL 2 on the same
machine, in both directions (`tests/interop.py`). WSL 2 runs a real Linux kernel with
its own network address. Synthetic bytes and adaptive 1280x720 H.264 pass, each in
plaintext and encrypted.

On a real PC (Windows 11, GTX 1660 Ti, 1920x1080 monitor), the installed app shared the screen and the music
of a browser with a Linux laptop on 2026-12-31. The picture was smooth to the eye. The speed was not measured.
The same PC also encoded five synthetic 1920x1080 frames with NVENC.

Not tested:

- the speed, delay and processor use of capture on a real PC, and changes of resolution
- the real Discord app and real games
- watching on a real Windows display
- decoding with `--codec nvidia`, and its five hardware tests
- compilers other than MSYS2's Clang

For these reasons milestones 8 through 11 stay unchecked.

## Checklist for a real PC

This needs a Windows PC with a monitor, and a Linux PC on the same network. Run it from
the CLANG64 shell after the build above. `WINDOWS` and `LINUX` stand for their IPv4
addresses. Windows asks once whether to let `cloudy-client` through the firewall; allow it
on private networks. These streams are not encrypted, so use a network you trust.

1. **Tests.** `ctest --test-dir build --output-on-failure`. `dxgi-capture` must pass, not
   be skipped.
2. **NVIDIA GPU, milestone 9.** All five tests must pass:

   ```sh
   cmake -S . -B build -DCLOUDY_TEST_NVIDIA=ON
   cmake --build build
   ctest --test-dir build -L nvidia --output-on-failure
   ```

3. **Capture, milestone 8.** Move windows during the stream and change the resolution
   once. The picture must follow, and the client must report `Corrupt: 0`.

   ```sh
   ./build/cloudy-client --view-h264 127.0.0.1 5000 40 &
   ./build/cloudy-host --h264 127.0.0.1 5000 30 60 --adaptive 8000
   ```

4. **Windows to Linux, milestones 10 and 11.** Start the client on Linux first:

   ```sh
   ./build-release/cloudy-client --view-h264 0.0.0.0 5000 40 # Linux
   ./build/cloudy-host --h264 LINUX 5000 30 60 --adaptive 8000 # Windows
   ```

5. **Linux to Windows.** Start the client on Windows first:

   ```sh
   ./build/cloudy-client --view-h264 0.0.0.0 5000 40 # Windows
   ./build-release/cloudy-host --h264 WINDOWS 5000 30 60 --adaptive 8000 # Linux
   ```

6. **NVIDIA streams.** Repeat steps 3 to 5 with `--codec nvidia` instead of
   `--adaptive 8000` on the Windows host, and at the end of the Windows client command.

Keep the last line that each program prints. Do not publish pictures of the screen.
