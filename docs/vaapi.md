# VAAPI hardware encoding and decoding

`--codec vaapi` encodes or decodes H.264 on Intel and AMD GPUs through VAAPI. With
screen capture, the picture never passes through the CPU: the compositor renders into a
GPU buffer, and the GPU converts, scales, and encodes it.

```sh
./build-release/cloudy-client --view-h264 127.0.0.1 5000 60 --codec vaapi
./build-release/cloudy-host --h264 127.0.0.1 5000 30 30 --codec vaapi --adaptive 8000
```

It needs libva, a driver with H.264 encoding, and FFmpeg with `h264_vaapi`.
`vainfo` should list `VAEntrypointEncSlice` or `VAEntrypointEncSliceLP` for H.264.
Decoding also needs `VAEntrypointVLD`. Build with `-DCLOUDY_VAAPI=OFF` to leave the
encoder out. Sender and receiver choose their codecs separately.

## How it works

1. Capture offers PipeWire two formats: linear DMA-BUFs first, then shared
   memory. The `Preview` line says which one the compositor chose.
2. `VaapiConverter` imports the DMA-BUF and converts it to NV12 with the GPU's
   video processor, cropping and scaling in the same pass. Pictures in shared
   memory are uploaded first and then take the same path.
3. The encoder returns one packet per picture, as every backend must. The
   compositor gets its buffer back before the packets are sent.

The converted picture is kept, so repeating it on a still screen does not hold
on to a capture buffer. The converter owns four NV12 surfaces and at most one
upload surface.

FFmpeg fixes the VAAPI bitrate when the encoder opens. The encoder therefore
reopens on every reduction, and on increases once they add up to 25%, each time
with a keyframe. It uses variable bitrate, because constant bitrate pads a still
picture up to the full rate.

## Low-power encoding

Intel GPUs have two H.264 encoders. The normal one also runs programs on the 3D
engine, which the desktop and games need. The low-power one runs entirely on the
video engines, so Cloudy now tries it first and uses the normal one if the GPU has no
other. GPU time per 1920×1080 frame on an i5-1235U, scrolling text at 30 FPS:

| Encoder | 3D engine | Video engine | Color conversion | PSNR at 8,000 kbps | PSNR at 2,000 kbps |
| --- | ---: | ---: | ---: | ---: | ---: |
| Normal | 1.6 ms | 2.2 ms | 1.0 ms | 38.6 dB | 12.4 dB |
| Low power | 0 ms | 2.6 ms | 1.0 ms | 39.8 dB | 32.2 dB |

The normal encoder also blurred the picture for good when the rate control had less
than 133 ms of buffer, as it did above 30 FPS: 20 dB at 60 FPS. The buffer now never
gets that short, and `vaapi-import` checks the sharpness at 60 FPS and at 2,000 kbps.

At fixed quality the low-power encoder can spend more on a smooth, still picture:
5.4 KB per repeat instead of 2.1 KB in one test. With `--adaptive` it sends 88 bytes.

## Decoding

The receiver decodes on the CPU unless it gets `--codec vaapi`. The GPU then decodes
the picture, and Cloudy copies it back to memory for the window to upload.

1920×1080 on an i5-1235U, offscreen window, synthetic noise requested at 60 FPS. The
sender could not generate it that fast, so "shown" is out of what arrived in 7 seconds.
CPU time is the receiver's whole process:

| Stream | Decoder | Shown | Lost | Decode | CPU time |
| --- | --- | ---: | ---: | ---: | ---: |
| VAAPI, 8,000 kbps | CPU | 225 | 0 | 5.3 ms | 1.40 s |
| VAAPI, 8,000 kbps | VAAPI | 233 | 0 | 3.0 ms | 0.74 s |
| Software, 8,000 kbps | CPU | 337 | 0 | 1.2 ms | 0.66 s |
| Software, 8,000 kbps | VAAPI | 333 | 1 | 3.3 ms | 1.06 s |
| Software, fixed quality | CPU | 249 | 0 | 12.3 ms | 3.42 s |
| Software, fixed quality | VAAPI | 256 | 0 | 5.0 ms | 1.27 s |

So use it for streams from a GPU encoder or with a high bitrate. A small software
stream is cheaper on the CPU, which is why the CPU stays the default. These are single
runs; repeat them with `cloudy-client --view-h264` and `cloudy-host --h264-synthetic`.

## Entropy coding

With `--adaptive`, the encoder uses CABAC, which fits more detail into the bitrate. At
fixed quality nothing limits the bitrate, and CABAC took a CPU decoder 114 ms per frame
of 1920×1080 noise: it showed 33 of 150 frames at 30 FPS. Fixed quality now uses CAVLC.
It showed 142 of 150 at 10 ms per frame, for 13% more data at the same PSNR on
scrolling text. At 60 FPS that noise is still too much for the CPU (68 of 300 shown);
decode it with VAAPI or limit it with `--adaptive`.

## Measurements

The i5-1235U laptop streamed its own 1920×1080 monitor to itself at 60 FPS for 40
seconds, with a moving test pattern on screen, fixed quality, and VAAPI on both sides:

| | |
| --- | ---: |
| Captured / presented | 2,391 / 2,391 |
| Lost or corrupt | 0 |
| Frame age when encoding began | 4.9 ms mean, 10.8 ms max |
| Encode | 5.6 ms |
| Decode | 8.9 ms |
| Sender CPU | 13.1% of one core |
| Receiver CPU | 69.1% of one core |

Frames came from GPU memory. Decoding was slower than the 3.0 ms above; one GPU was
also encoding, compositing, and showing the pattern, but the cause was not isolated.
See the [log](../benchmarks/results/vaapi-live-60fps-laptop.log).

An earlier run predates low-power encoding. On the same Intel i5-1235U laptop, a live 1920×1080 monitor at 30 FPS and 8,000 kbps for
20 seconds used 3.7% of one core on the sender. All 590 captured frames were
presented, with no loss or corruption. Average video bitrate was 4.3 Mbps, and
encoding took 5.8 ms, nearly all of it waiting for the GPU. See the
[log](../benchmarks/results/vaapi-live-capture-laptop.log).

With `--adaptive` the stream uses CABAC, which costs the CPU decoder more:
2.9 ms per frame in that run.

## Tests

```sh
cmake -S . -B build-release -DCLOUDY_TEST_VAAPI=ON
cmake --build build-release -j2
ctest --test-dir build-release -L vaapi --output-on-failure
```

`vaapi`, `vaapi-decode`, and `vaapi-roundtrip` run the full codec test with the GPU as
encoder, decoder, and both. `vaapi-loss` and `vaapi-client` stream through it.
`vaapi-import` encodes real GPU buffers and checks colors, cropping, scaling, and
repetition. All pass on the laptop above in Release
and with AddressSanitizer, LeakSanitizer, and UndefinedBehaviorSanitizer. CI has no
GPU and only compiles this code.

Not tested: AMD GPUs, compositors other than Hyprland, live capture above 60 FPS,
and a machine whose monitor and encoder belong to different GPUs.
