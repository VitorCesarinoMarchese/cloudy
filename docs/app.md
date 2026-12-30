# The Cloudy app

The app in [`app/`](../app/) shares a screen or shows a friend's, without a terminal. It is
written in Rust with [egui](https://github.com/emilk/egui). It runs `cloudy-host`
to capture and send, and `cloudy-client` to receive and decode, and draws the video itself.

![One copy of the app sharing, and another showing the video](images/app.png)

## Use it

New to Cloudy? The [tutorial](tutorial.md) shows each step with pictures.

Get [the Linux download](download.md), or [build it](#build-it).

Both people need [Tailscale](https://tailscale.com/download), signed in.

**To share:**

1. The first time with a friend, share your PC with them from the
   [Tailscale machines page](https://login.tailscale.com/admin/machines). They accept once.
2. Click **Share my screen** and choose a screen.
3. Click **Copy code** and send it to your friend privately.

**To watch:** click **Watch a friend**, paste the code, and click **Add & watch**. The friend is
saved, so next time click **Watch** next to their name. **Edit** renames or removes them. **Your
name** is what they see while you watch. The video plays
in the same window, which takes the video's shape and keeps it when you resize it. Move the
mouse over it, or press Tab, for the **Full screen** and **Stop** buttons. F or a double click also switches full screen, and Escape leaves it.

The code stays the same between runs. If the
sharer stops and starts again, the video continues by itself. **Make a new code** replaces
the code, and the old one stops working for everyone.

Up to eight friends can watch at once. The sharer sees a list of them, with each person's and
PC's name as Tailscale knows them. If a viewer chose a name, it replaces the person's, but the PC's
name stays, because anyone can choose any name. **Rename** gives one a nickname, which only the sharer sees. It
belongs to that PC, also in the list of friends to watch, and is kept in `nicknames.json` in the app's
settings folder. Saved friends are in `friends.json`, and each one's key is in its own file that only
you can read. About three
seconds after someone leaves, the list says so.

Everyone gets the same video, so one slow connection lowers the quality for all. Each viewer
also needs their own share of the sharer's upload, up to 8 Mbps. There is no sound.

## Build it

It needs a stable Rust toolchain, 1.95 or newer. Build Cloudy first, as in the
[README](../README.md#build-and-test), then:

```sh
cargo build --release --manifest-path app/Cargo.toml
CLOUDY_BIN=$PWD/build-release ./app/target/release/cloudy
```

Set `CLOUDY_LOG=1` to also print the programs' status lines. `CLOUDY_BIN` is the folder that holds `cloudy-host`, `cloudy-client`, and `cloudy-keygen`. Without
it, the app looks in its own folder.

## How it works

- **The code** is `CLOUDY-` and then Base64 of a version, the host's Tailscale IPv4 address, its
  port, the 32-byte [session key](sessions.md), and a checksum. Anyone who has it and can
  reach the PC on Tailscale can watch, so treat it like a password.
- **Keys** are files that only the user can read, in `~/.config/cloudy`, or
  `%LOCALAPPDATA%\cloudy` on Windows. The app moves a `larp` folder from before the rename there,
  and codes that start with `LARP-` still work.
- **The viewer connects to the host**, because a PC shared through Tailscale can answer
  connections but not start them. See
  [the session guide](sessions.md#let-the-viewer-connect-to-you).
- **The video** comes from `cloudy-client --pipe-h264`, which decodes in software and writes each
  picture to its standard output. The app draws it with OpenGL. If the app is busy, a newer
  picture replaces the one that is waiting, so delay cannot build up.
- **The encoder** is the first of NVENC, VAAPI, and software that can encode a test picture.
- **Nothing keeps running** after the app ends. `--stop-on-eof` makes `cloudy-host` and
  `cloudy-client` exit when their standard input closes, which happens even if the app crashes.

## Look

The clouds are drawn in code ([`sky.rs`](../app/src/sky.rs)): piles of lit balls, turned into
dots by an ordered dither. They drift slowly while the window has focus and rest otherwise.
In a debug build, the app used 1 to 4% of one CPU core with the clouds moving. The font is
[Departure Mono](https://departuremono.com) by Helena Zhang, under the
[SIL Open Font License](../app/assets/DepartureMono-LICENSE.txt).

## Speed

Measured at 1080p60 on one laptop, with an off-screen Wayland display and a moving test picture:

| | CPU, share of one core | Pictures drawn |
|---|---|---|
| `cloudy-client --view-h264` | 10% | about 60 per second |
| The app and its `cloudy-client` | 11% + 12% | 718 of 720 |

Handing a picture from `cloudy-client` to the app and drawing it took 9.9 ms on average and at
most 18.8 ms. It starts near 2.5 ms and grows as the clocks of the stream and the display
drift apart. When ten pictures in a row have waited more than 8 ms, the app leaves out one redraw
to catch up. `cloudy-client --view-h264` has no such step, so it remains the faster viewer.

## What has been tested

On one Linux laptop, two copies of the app were driven with real mouse clicks on an off-screen
X11 display, with a moving test picture in place of a screen. Sharing, copying and pasting the
code, watching, resizing the video, stopping on either side, resuming, making a new code, and killing the app
all behaved as described above. Resizing and full screen were also tested with the keyboard in a
nested Hyprland session. So did a damaged code, which is refused with a message.

The list was tested on that laptop too, with two viewers over its own Tailscale address, and
nicknames, chosen names and saved friends with a real mouse and keyboard. `cloudy-host` also served a second PC over Tailscale at the
same time, with synthetic video. The list has not been tried yet with a friend from another
Tailscale account.

Two PCs were also tested: one shared its real screen, with a game running, and the other watched
over Tailscale on Wi-Fi.

Not tested yet:

- a PC shared from another Tailscale account
- displays with a scale other than 1
- Windows. CI builds the app and runs its unit tests there, but the programs that it runs are
  [still being ported](../README.md#milestone-status).
