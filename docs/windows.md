# Windows

Screen capture, the synthetic host, the receiver with its preview window, software
H.264, adaptive bitrate, and encrypted sessions build for Windows 10 or newer. GPU
codecs do not exist there yet.

## Build

Install [MSYS2](https://www.msys2.org), open its CLANG64 shell, and run:

```sh
pacman -S --needed mingw-w64-clang-x86_64-{clang,cmake,ninja,pkgconf,ffmpeg,libsodium,sdl3,python}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The commands and options are the same as on Linux. Run the programs from the CLANG64
shell, which has the needed DLLs on its path.

## Differences from Linux

- Capture uses DXGI Desktop Duplication. It takes the primary monitor without asking,
  while Linux shows a picker. Rotated monitors are refused, and the mouse pointer is
  not drawn.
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

CI also streams between a native Windows build and a Linux build in WSL 2 on the same
machine, in both directions (`tests/interop.py`). WSL 2 runs a real Linux kernel with
its own network address. Synthetic bytes and adaptive 1280x720 H.264 pass, each in
plaintext and encrypted.

Not tested:

- capture of a physical monitor or with a GPU driver, and its speed
- the preview window on a real display; CI uses SDL's dummy display
- streaming between two physical machines, one Windows and one Linux
- desktop editions of Windows, and compilers other than MSYS2's Clang

For these reasons milestones 8 through 11 stay unchecked.
