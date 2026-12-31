# Full-resolution streaming

H.264 streams started as 320×180 previews in which every frame stood alone. They
now go up to 1920×1080 at 60 FPS, and each frame normally describes only what
changed since the one before it.

```sh
./build-release/cloudy-client --view-h264 127.0.0.1 5000 60
./build-release/cloudy-host --h264 127.0.0.1 5000 30 30 --adaptive 8000
```

| Host option | Meaning |
| --- | --- |
| `--size WxH` | Largest picture to send, from 2x2 through 1920x1080. Capture keeps the screen's aspect ratio and never upscales; its default is 1920x1080. `--h264-synthetic` uses exactly this size, rounded down to even numbers, and defaults to 320x180 |
| `--intra` | Make every frame independent, as before. It costs much more bandwidth but needs no recovery |
| `--codec vaapi` | Encode on an Intel or AMD GPU, at a fraction of the CPU time; see [VAAPI](vaapi.md) |
| `--sound` | Also send [sound](sound.md). The receiver plays it with its own `--sound` |
| `--adaptive KBPS` | Follow receiver feedback, starting at this bitrate; see [adaptive streaming](adaptive.md) |

Raw `--capture` previews remain limited to 320×180.

## Dependent frames and recovery

The first frame is a keyframe. Later frames depend on the previous one, and no
keyframe is sent on a schedule. After a loss the receiver first asks for the missing
packets again:

- A packet counts as missing 3 ms after a later one arrives, or 40 ms after the last
  one when nothing follows. The receiver asks again after 1.5 times the measured delay,
  between 20 and 200 ms.
- Later frames wait meanwhile, up to 250 ms or the given `FRAME_TIMEOUT_MS`. Without a
  loss nothing waits.
- The sender keeps its last 32 frames, at most 8 MiB. It resends at most one packet for
  every two it sends, so requests cannot flood a full link.
- Resent packets still count as lost in the feedback, so the bitrate reacts to a full
  link. The receiver shows them as `Recovered` and the sender as `Resent`.

If that fails, it cannot decode anything until the next keyframe, so it asks for one:

1. The receiver sees a dropped frame, a gap in frame IDs, or a frame that fails
   its checksum or decoding. It stops passing dependent frames to the decoder
   and keeps showing the last good picture. These frames count as `Waiting`,
   not `Corrupt`.
2. It sends a keyframe request, repeated every 100 ms until a keyframe decodes.
3. The sender makes its next frame a keyframe. It ignores requests that an
   earlier keyframe may still satisfy, for up to 250 ms, so repeated requests
   do not cause a burst of keyframes. If that keyframe is lost as well, the
   next request produces another.

A still screen produces no captured frames. The capture host therefore repeats
the last picture every 500 ms, which costs a few hundred bytes. A lost final
frame is noticed that way, and a receiver that joins late gets its keyframe.

One lost packet delays the picture by about a round trip. If it stays lost, the picture
freezes until the keyframe arrives. With `--intra` a loss costs only that one frame, and
nothing is resent. This is a deliberate trade for the lower bitrate.

`Keyframe requests` in the receiver report counts requests sent. The request
format is in [the protocol reference](protocol.md#keyframe-requests). Without a
session key, requests are checked only against the connected address, like
feedback.

## Pacing

Packets are spread over the time left in the frame period after reserving as
long for the next encode as this one took, to a maximum of 25 ms. Adaptive
streams finish sooner when the frame is small: they send at 1.5 times the target
bitrate. A keyframe too large for one period may take up to 60 ms. Previously a
fixed 75% of the period was added on top of encoding, which held a 1080p stream
to about 19 FPS on the laptop below.

That spreading protects small network queues but delays every frame, even on a
link with plenty of room. The sender therefore shortens it while nothing is lost.
After two seconds the speed doubles, then again every second up to 16 times. No
frame leaves faster than 300 Mbit/s. A keyframe request or reported loss restores
the careful speed. The next attempt waits 10 seconds, and that wait doubles after
each further failure up to 320 seconds. So on a link that cannot take the
speed, an attempt costs a few lost frames, and attempts become rare. `--intra`
without `--adaptive` gets no replies and always stays careful.

## Latency

`benchmarks/latency.py` relays a real stream and times each frame from the start
of encoding to its last packet:

```sh
python3 benchmarks/latency.py build-release -- --adaptive 8000
```

Medians on the laptop below, 1920×1080 at 30 FPS after an 8-second warmup:

| | Before | After |
| --- | ---: | ---: |
| Convert and encode, software | 8.5 ms | 5.2 ms |
| First to last packet, software | 7.7 ms | 0.2 ms |
| Total, software | 16.2 ms | 5.4 ms |
| Total, `--codec vaapi` | 17.6 ms | 10.3 ms |

Software encoding now splits a picture into up to four slices, one per thread,
for pictures of at least 640×360. This shortens the frame but costs more in
total: the sender rose from about 70% to 85% of one core.

The [log](../benchmarks/results/latency-1080p-laptop.log) has the percentiles.
This is not glass-to-glass latency. It leaves out capture, the network, decoding
(about 1.6 ms) and display.

## Memory

An encoded frame is at most 2 MiB. The sender owns one buffer of that size and
the receiver one, besides its 4 MiB reassembly buffer. Capture lends the
compositor's buffer to the encoder instead of copying it, and the receiver hands
decoded planes straight to the window. There are still no frame queues.

## Measurements

`benchmarks/stream.py` runs a sender and receiver over loopback and reports CPU
time, peak memory, and bitrate. CPU is a percentage of one core.

```sh
python3 benchmarks/stream.py build-release -- --adaptive 8000
```

Intel i5-1235U laptop, 1920×1080 at 30 FPS, 240 frames, Release:

| Host options | Bitrate | Decoded | Sender CPU | Receiver CPU | Sender / receiver peak memory |
| --- | ---: | ---: | ---: | ---: | ---: |
| `--adaptive 8000` | 7.45 Mbps | 240 | 72.0% | 5.8% | 59 / 43 MiB |
| none (fixed quality) | 161.86 Mbps | 240 | 106.5% | 49.7% | 60 / 45 MiB |
| `--intra` | 254.75 Mbps | 239 | 120.4% | 76.3% | 56 / 41 MiB |

The receiver here decodes without a window. Showing the video raises it to about
10% and 102 MiB.

The test picture changes every pixel in every frame, which is far harder than a
desktop, and the sender's figure includes drawing it. Use the table to compare
settings, not to predict the cost of sharing a screen. The
[log](../benchmarks/results/stream-1080p-laptop.log) has the full output.

## What is tested

- `keyframe-recovery` puts a proxy between a real sender and receiver. It drops
  one packet of a dependent frame and then the whole keyframe sent in reply,
  and checks that the picture recovers, that nothing corrupt is accepted, and
  that only the needed keyframes were sent.
  It also damages the very first keyframe of a slow stream and checks that the
  request goes out before a second frame arrives.
- `h264` encodes and decodes 1920×1080 dependent frames and compares pixels.
- `render` reads back the pixels that the window draws from decoded planes.

The same codec test passes with NVENC and NVDEC on a GTX 1660 Ti with driver
620.85.02, including 1920×1080 dependent frames.

A real 1920×1080 screen streamed between two Linux PCs for 60 seconds at up to 30 FPS,
encrypted over Tailscale, with the software codec and `--adaptive 4000`. The bitrate rose
to 8,000 kbps. The receiver showed 1,353 of 1,354 frames, and 42 lost packets were
recovered by resending. See the [log](../benchmarks/results/two-machine-1080p-live.log).
The link was good in that run; heavy loss was only tested in simulation.

A later 60 FPS run used NVENC at fixed quality, over the same kind of link. The receiver showed
2,372 of 2,653 frames. 1,117 lost packets were recovered, but 138 frames were lost. The
stream averaged 16 Mbps with peaks of 48, and it paused briefly on fast workspace switches.
Video playback looked smooth.

The same setup with `--adaptive 4000` ran for 60 seconds, including fast workspace switches.
The receiver showed 2,005 frames and lost 1; 26 lost packets were recovered. The target
rose to 8,000 kbps and the stream averaged about 3 Mbps. It ran at about 60 FPS while the
screen was changing, and at 2 to 5 FPS once it was still. The link lost only 0.03% of
packets in this run, so part of the improvement may come from the link.
