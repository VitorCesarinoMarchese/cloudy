# VAAPI hardware encoding

`--codec vaapi` encodes H.264 on Intel and AMD GPUs through VAAPI. With screen
capture, the picture never passes through the CPU: the compositor renders into a
GPU buffer, and the GPU converts, scales, and encodes it.

```sh
./build-release/larp-client --view-h264 127.0.0.1 5000 60
./build-release/larp-host --h264 127.0.0.1 5000 30 30 --codec vaapi --adaptive 8000
```

It needs libva, a driver with H.264 encoding, and FFmpeg with `h264_vaapi`.
`vainfo` should list `VAEntrypointEncSlice` or `VAEntrypointEncSliceLP` for H.264.
Build with `-DLARP_VAAPI=OFF` to leave it out. Decoding still uses the CPU.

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

## Measurements

On an Intel i5-1235U laptop, a live 1920×1080 monitor at 30 FPS and 8,000 kbps for
20 seconds used 3.7% of one core on the sender. All 590 captured frames were
presented, with no loss or corruption. Average video bitrate was 4.3 Mbps, and
encoding took 5.8 ms, nearly all of it waiting for the GPU. See the
[log](../benchmarks/results/vaapi-live-capture-laptop.log).

The stream uses CABAC, which costs the CPU decoder more: 2.9 ms per frame in that
run.

## Tests

```sh
cmake -S . -B build-release -DLARP_TEST_VAAPI=ON
cmake --build build-release -j2
ctest --test-dir build-release -L vaapi --output-on-failure
```

`vaapi` runs the full codec test. `vaapi-import` encodes real GPU buffers and checks
colors, cropping, scaling, and repetition. Both pass on the laptop above in Release
and with AddressSanitizer, LeakSanitizer, and UndefinedBehaviorSanitizer. CI has no
GPU and only compiles this code.

Not tested: AMD GPUs, compositors other than Hyprland, live capture above 30 FPS,
and a machine whose monitor and encoder belong to different GPUs.
