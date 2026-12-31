# The Cloudy app

The app in [`app/`](../app/) shares a screen or shows a friend's, without a terminal. It is
written in Rust with [egui](https://github.com/emilk/egui). It runs `cloudy-host`
to capture and send, and `cloudy-client` to receive and decode, and draws the video itself.

![The app while sharing, and a game on another PC shown in the app](images/app.png)

## Use it

New to Cloudy? The [tutorial](tutorial.md) shows each step with pictures.

Get [the Linux download](download.md), or [build it](#build-it).

Nothing else is needed. **Settings**, on the first page, switches to
[Tailscale](https://tailscale.com/download) instead, which then both people need.

**To share:**

1. Click **Share my screen** and choose a screen.
2. Click **Copy code** and send it to your friend.
3. The first time, they see a 6-digit number and read it to you. If yours is the same, click **Let them in**.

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
also needs their own share of the sharer's upload, up to 8 Mbps.

**Sound:** friends hear the games, music and browser on your PC, but not Discord and other call apps,
or they would hear themselves. **Share sound too**, on the first page, turns it off. While you watch,
move the mouse over the video for the volume and **Mute**, or press M. Discord in a browser can't be told
apart from the rest of that browser, so use its app. See [Sound](sound.md).

## Two ways to connect

| | Cloudy alone | Tailscale |
|---|---|---|
| Needs | nothing | an account and the program, for both |
| Who can watch | friends you let in, each once | anyone with the code who can reach the PC on Tailscale |
| Take it back from one friend | **Edit**, **Remove**, or in **Settings** | stop sharing the PC with them on Tailscale |

New users start with Cloudy alone. Those who shared before with Tailscale stay with it until they
change it. The setting is only about how friends reach this PC: a friend's code says how to reach theirs. Each way has its own code.

**Video never goes through a relay, either way.** Without a direct path, nothing is sent, and the
app says so. [`cloudy-link`](link.md) does this inside the connection. With Tailscale, which has
no such setting, the app asks it every second which friends are reached directly, and
`cloudy-host` sends only to those. If a direct path is lost during a stream, up to about a second of
encrypted video could pass a relay before that. Running `cloudy-host` by hand has this check only with
[`--ask-parent`](sessions.md#let-the-viewer-connect-to-you).

## Build it

It needs a stable Rust toolchain, 1.95 or newer. Build Cloudy first, as in the
[README](../README.md#build-and-test), then:

```sh
cargo build --release --manifest-path app/Cargo.toml
link/build.sh build-link && cp build-link/cloudy-link build-release/  # Needs Go.
CLOUDY_BIN=$PWD/build-release ./app/target/release/cloudy
```

Set `CLOUDY_LOG=1` to also print the programs' status lines. `CLOUDY_BIN` is the folder that holds `cloudy-host`, `cloudy-client`, `cloudy-keygen`, and `cloudy-link`. Without
it, the app looks in its own folder.

## How it works

- **The code** is `CLOUDY-` and then Base64 of a version, the content, and a checksum. The content is a
  [Tailcat address](link.md#who-can-watch), or for Tailscale the PC's IPv4 address, port, and 32-byte
  [session key](sessions.md). Anyone who has a Tailscale code and can
  reach the PC there can watch, so treat it like a password.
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

Connecting without Tailscale, the settings page, and the relay rule were tested on that laptop
with two copies of the app. For Tailscale, a stand-in for its program reported a relay: no video was sent, and it started,
stopped and returned as the reported path changed. A real Tailscale relay was not tried. See also
[what was tested of `cloudy-link`](link.md#what-has-been-tested).

Two PCs were also tested: one shared its real screen, with a game running, and the other watched
over Tailscale on Wi-Fi.

Not tested yet:

- a PC shared from another Tailscale account
- displays with a scale other than 1
- Windows. CI builds the app and runs its unit tests there, but the programs that it runs are
  [still being ported](../README.md#milestone-status).
