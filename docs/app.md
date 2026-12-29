# The LARP app

The app in [`app/`](../app/) shares a screen or shows a friend's, without a terminal. It is
written in Rust with [egui](https://github.com/emilk/egui). It captures and shows no video
itself: it runs `larp-host` and `larp-client` and follows what they print.

![The app before sharing, and while a friend watches](images/app.png)

## Use it

Both people need [Tailscale](https://tailscale.com/download), signed in.

**To share:**

1. The first time with a friend, share your PC with them from the
   [Tailscale machines page](https://login.tailscale.com/admin/machines). They accept once.
2. Click **Share my screen** and choose a screen.
3. Click **Copy code** and send it to your friend privately.

**To watch:** click **Watch a friend**, paste the code, and click **Watch**. The video opens
in its own window. Press Escape or close it to stop.

The code stays the same between runs, and the viewer's app remembers the last one. If the
sharer stops and starts again, the video continues by itself. **Make a new code** replaces
the code, and the old one stops working for everyone.

One friend can watch at a time. There is no sound.

## Build it

It needs a stable Rust toolchain, 1.95 or newer. Build LARP first, as in the
[README](../README.md#build-and-test), then:

```sh
cargo build --release --manifest-path app/Cargo.toml
LARP_BIN=$PWD/build-release ./app/target/release/larp
```

`LARP_BIN` is the folder that holds `larp-host`, `larp-client`, and `larp-keygen`. Without
it, the app looks in its own folder.

## How it works

- **The code** is `LARP-` and then Base64 of a version, the host's Tailscale IPv4 address, its
  port, the 32-byte [session key](sessions.md), and a checksum. Anyone who has it and can
  reach the PC on Tailscale can watch, so treat it like a password.
- **Keys** are files that only the user can read, in `~/.config/larp`, or
  `%LOCALAPPDATA%\larp` on Windows.
- **The viewer connects to the host**, because a PC shared through Tailscale can answer
  connections but not start them. See
  [the session guide](sessions.md#let-the-viewer-connect-to-you).
- **The encoder** is the first of NVENC, VAAPI, and software that can encode a test picture.
- **Nothing keeps running** after the app ends. `--stop-on-eof` makes `larp-host` and
  `larp-client` exit when their standard input closes, which happens even if the app crashes.

## Look

The clouds are drawn in code ([`sky.rs`](../app/src/sky.rs)): piles of lit balls, turned into
dots by an ordered dither. They drift slowly while the window has focus and rest otherwise.
In a debug build, the app used 1 to 4% of one CPU core with the clouds moving. The font is
[Departure Mono](https://departuremono.com) by Helena Zhang, under the
[SIL Open Font License](../app/assets/DepartureMono-LICENSE.txt).

## What has been tested

On one Linux laptop, two copies of the app were driven with real mouse clicks on an off-screen
X11 display, with a moving test picture in place of a screen. Sharing, copying and pasting the
code, watching, stopping on either side, resuming, making a new code, and killing the app
all behaved as described above. So did a damaged code, which is refused with a message.

Not tested yet:

- two PCs, and a PC shared from another Tailscale account
- choosing a real screen from the app
- Windows. CI builds the app and runs its unit tests there, but the programs that it runs are
  [still being ported](../README.md#milestone-status).
