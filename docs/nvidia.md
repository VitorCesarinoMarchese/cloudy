# NVIDIA H.264 backends

Milestone 5 implements NVENC encoding and NVDEC decoding. Functional tests and Tailscale transfers pass, including a captured desktop preview. The NVIDIA driver leaks small, fixed amounts of memory per process and per encoder session, also outside Cloudy On 2026-12-28 the milestone was closed with that leak as a documented exception to the project's no-leaks requirement. Nothing is suppressed: the hardware tests still fail under LeakSanitizer. Earlier sections below were written while the milestone was open.

## Build and select a codec

The normal build still needs only the FFmpeg development libraries. NVIDIA operation additionally requires a compatible GPU, driver, and an FFmpeg build with NVENC and CUDA hardware decoding. Cloudy does not require CUDA SDK headers or link directly to CUDA. FFmpeg loads the driver libraries at runtime.

Software remains the default. Append `--codec nvidia` to an H.264 host or client command to request hardware explicitly. Initialization errors stop the requested operation rather than silently selecting software. Use `--codec software` for the software fallback.

On the Intel receiver, `receiver-host`:

```sh
./build-release/cloudy-client --h264 192.0.2.10 5000 60 /tmp/nvenc-preview.ppm --codec software
```

On the NVIDIA development machine:

```sh
./build-release/cloudy-host --h264 192.0.2.10 5000 30 10 --codec nvidia
```

Confirm that the receiver prints `Listening` before starting capture. Select a monitor in the desktop portal. The host prints `Encoder: h264_nvenc` after initialization. To avoid the chooser, use `--h264-synthetic` with a frame count in place of capture duration.

To test NVDEC, reverse the direction. Start this client on the development machine:

```sh
./build-release/cloudy-client --h264 192.0.2.20 5000 20 /tmp/nvdec-preview.ppm --codec nvidia
```

Then run this host on `receiver-host`:

```sh
./build-release/cloudy-host --h264-synthetic 192.0.2.20 5000 300 30 --codec software
```

The client prints `Decoder: h264+nvdec`. Its decoder requires CUDA output frames before downloading them to RGB. Restart the receiver between host sessions. The optional frame timeout still precedes the final `--codec` option. Raw and byte-pattern modes do not accept codec selection.

## Ownership and latency decisions

`CodecBackend` selects software or NVIDIA inside the existing H.264 classes. FFmpeg objects remain private. Packetization, reassembly, timestamps, and the media envelope are unchanged. Both encoders emit independent Annex B access units with SPS, PPS, and one IDR picture.

NVENC uses `h264_nvenc`, preset `p1`, tuning `ull`, baseline profile, constant QP 23, GOP 1, no B-frames, no lookahead, two surfaces, and zero output delay. Encoding must produce one packet immediately, within the existing 256 KiB limit. FFmpeg exposes these controls through its [NVIDIA integration](https://docs.nvidia.com/video-technologies/video-codec-sdk/13.1/ffmpeg-with-nvidia-gpu/index.html).

NVDEC uses the native FFmpeg H.264 parser and CUDA hardware acceleration. A per-instance format callback accepts only CUDA output with NV12 software storage. It checks coded dimensions before initializing an eight-surface frame pool. Streams requiring a larger pool or another pixel format are rejected. Device and pool references belong to the RAII codec context. The callback follows FFmpeg's [hardware decoding API](https://github.com/FFmpeg/FFmpeg/blob/master/doc/examples/hw_decode.c).

NVDEC downloads into one reusable NV12 frame for RGB conversion and snapshot output. Transfer costs are included in the processing measurements. Hardware-supported minimum dimensions remain driver-dependent; 320 by 180 and 318 by 178 are tested.

The client resets decoder state after a rejected compressed frame. `avcodec_flush_buffers` alone did not recover reliably after an unsupported H.264 pixel format. The reset replaces the codec context while retaining its CUDA device reference, then accepts the next independent frame. There is no retry queue or software substitution.

## Encoding the screen without the CPU

`cloudy-host --h264 ... --codec nvidia` keeps a captured picture in GPU memory. Before, the
compositor copied each one to normal memory, and Cloudy converted it there and uploaded it.

1. `nvidia_import_modifiers` lists the buffer layouts that this GPU can import. PipeWire
   offers them to the compositor, which picks one.
2. `NvidiaConverter` imports the DMA-BUF through EGL. OpenGL ES draws it into a texture, which
   also crops and scales it.
3. CUDA copies that texture into a frame from FFmpeg's pool, and NVENC converts its colors.

CUDA cannot import such a buffer itself, so OpenGL is in between. `libcuda` is opened at run
time, so building needs no NVIDIA toolkit. The host prints `from GPU memory` when this is in use.
If EGL cannot do it, or another GPU draws the desktop, capture uses shared memory as before.
Linear buffers are never requested, because those may belong to another GPU.

Encoding one still 1920x1080 picture 600 times at 60 FPS and 8,000 kbps, on a GTX 1660 Ti with
driver 620.85.02 and a Ryzen 5 2600, two runs each:

| Picture in | Mean time per frame | Longest | CPU, share of one core |
| --- | ---: | ---: | ---: |
| Shared memory | 6.4 and 6.2 ms | 10.3 and 9.9 ms | 64% |
| GPU buffer | 3.0 and 2.9 ms | 6.6 and 6.9 ms | 8% |

This leaves out the compositor's own copy, which also becomes cheaper.

The `nvidia-import` test encodes a buffer in each layout and checks colors, cropping, scaling,
and repeated imports. It also passes with the address and undefined behavior sanitizers, without
leak detection because of the [driver leak](nvidia-leak-investigation.md).

## Adaptive bitrate

With `--adaptive KBPS`, NVENC uses variable bitrate with a limit instead of constant QP 23.
FFmpeg restarts the encoder to change the limit, so each change costs a keyframe.

Fixed quality lets one frame grow very large when the whole picture changes, such as on a
workspace switch. A simulated switch at 1920×1080 on the GTX 1660 Ti gave:

| Setting | Biggest frame | Quality at the switch | 10 frames later | 60 frames later |
| --- | ---: | ---: | ---: | ---: |
| Fixed quality | 365 KB | 24.8 dB | 24.8 dB | 24.8 dB |
| `--adaptive 8000` | 114 KB | 19.9 dB | 23.8 dB | 25.0 dB |
| `--adaptive 4000` | 85 KB | 19.7 dB | 22.7 dB | 24.8 dB |

The smaller frame arrives sooner, and the picture is softer for a moment. Quality is PSNR
against the original. See the
[two-machine run](streaming.md#what-is-tested) for a real screen in this mode.

Encoders share one CUDA device, kept until the program ends. Opening and closing an encoder
then takes about 35 ms instead of 200 ms, which matters when the stream changes size.
The host closes the old encoder first, because driver 620.85.02 crashed when a new one
opened before that. Process memory grew by 36 KiB between the 100th and the 600th opening.
`nvidia-bitrate` and `nvidia-capture-resize` test these paths.

## Verification

Enable hardware tests explicitly on an NVIDIA machine:

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DCLOUDY_TEST_NVIDIA=ON
cmake --build build-release -j2
ctest --test-dir build-release --output-on-failure
```

All 19 Release tests pass on the GTX 1660 Ti. All 12 capture-disabled tests pass on the Intel machine. Explicit NVIDIA requests there exit with a missing `libcuda.so.1` error; software remains usable.

The codec-selection test first failed because the backend API did not exist. The subprocess test then failed because the old CLI rejected `--codec`. The unsupported-profile regression first terminated the client, then exposed a poisoned decoder state. It now rejects the frame and verifies recovery on the next valid image.

Tests cover NVENC to software, software to NVDEC, and NVENC to NVDEC. They include 1,000 encode cycles, skipped frames, late joining, color values, odd dimensions, malformed envelopes, unsupported pixel formats, packet reordering, loss, and corruption. The standalone `ffmpeg` executable also decodes a generated NVENC access unit when available.

Verified Tailscale transfers:

| Transfer | Sent | Decoded | Corrupt | Mean encode, us | Mean decode, us |
| --- | ---: | ---: | ---: | ---: | ---: |
| NVENC synthetic to software on `receiver-host` | 300 | 300 | 0 | 1,203 | 4,694 |
| Software on `receiver-host` to NVDEC | 300 | 300 | 0 | 2,764 | 1,411 |
| NVENC screen capture to software on `receiver-host` | 298 | 298 | 0 | 820 | 2,389 |

The capture run lasted 30 seconds at a requested 10 FPS. It sent 3,576 packets with no missing or stale packets, malformed captures, or capture timeouts. The decoded desktop snapshot was retrieved and visually inspected. Screen images remain outside the repository. An earlier capture attempt had no listening receiver because SSH authentication blocked startup; it is not counted as transfer evidence.

## Sustained memory measurements

```sh
python3 benchmarks/rss.py ./build-release/cloudy-codec-bench 15000 software software
python3 benchmarks/rss.py --gpu ./build-release/cloudy-codec-bench 15000 nvidia nvidia
```

`--gpu` samples per-process GPU memory through `nvidia-smi` once per second. RSS is sampled every 200 ms after two seconds. Both samplers retain aggregates rather than a growing sample list.

| 15,000-frame run | RSS minimum, KiB | RSS maximum, KiB | GPU memory, MiB | Mean encode, us | Mean decode, us |
| --- | ---: | ---: | ---: | ---: | ---: |
| Software | 28,196 | 28,408 | Not used | 843 | 829 |
| NVIDIA | 371,348 | 371,348 | 159 | 694 | 1,090 |

Hardware memory stayed flat after warmup, and the benchmark process disappeared from GPU memory accounting after exit. This does not establish leak-free encoder lifecycle behavior. The separate leak probes below fail.

These encoder settings are not matched for visual quality or bitrate. NVENC emitted 925,798,931 bytes, including envelopes, compared with 414,368,376 bytes from libx264 for the same inputs. Hardware is not faster across the complete CPU-preview round trip in this measurement. The small resolution, different compression settings, upload, and download limit the comparison. No performance tuning was applied to hide those costs.

## Driver leak blocks acceptance

The [follow-up investigation](nvidia-leak-investigation.md) isolates the CUDA
baseline to an application-profile name collision and the additional growth
to encoder-library load/unload cycles. It includes reproducible comparisons.

The installed NVIDIA driver is 615.71.09. Unmodified ASan settings prevent CUDA initialization with `CUDA_ERROR_OUT_OF_MEMORY`, despite available VRAM. Disabling protection of ASan's address-space gap allows initialization. This CUDA compatibility setting is described in the [sanitizer maintainers' issue](https://github.com/google/sanitizers/issues/629).

All 14 software tests pass with normal ASan, LeakSanitizer, and UBSan settings:

```sh
cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug -DCLOUDY_SANITIZE=ON -DCLOUDY_TEST_NVIDIA=ON
cmake --build build-sanitize -j2
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-sanitize -LE nvidia --output-on-failure
```

This hardware run still fails all five tests on LeakSanitizer reports. No address or undefined-behavior error was reported in the run:

```sh
ASAN_OPTIONS=detect_leaks=1:protect_shadow_gap=0 ctest --test-dir build-sanitize -L nvidia --output-on-failure
```

Two diagnostic executables isolate dependency allocations:

```sh
ASAN_OPTIONS=detect_leaks=1:protect_shadow_gap=0 ./build-sanitize/cloudy-cuda-init
ASAN_OPTIONS=detect_leaks=1:protect_shadow_gap=0 ./build-sanitize/cloudy-nvenc-sessions 1
ASAN_OPTIONS=detect_leaks=1:protect_shadow_gap=0 ./build-sanitize/cloudy-nvenc-sessions 10
```

`cloudy-cuda-init` links no FFmpeg or Cloudy codec code. It loads `libcuda.so.1`, calls `cuInit`, and closes the library through RAII. LeakSanitizer reports 183 bytes in four driver allocations.

`cloudy-nvenc-sessions` opens and frees FFmpeg NVENC contexts without allocating application frames, sending packets, or using Cloudy's codec implementation. One empty session reports 279 bytes in six allocations. Ten report 1,143 bytes in 24 allocations. The difference is 96 bytes per empty encoder lifecycle, beyond the CUDA initialization baseline. Stacks include the driver's condition-variable path. NVIDIA's forum records [similar encoder-session leaks](https://forums.developer.nvidia.com/t/memory-leak-in-nvencopenencodesessionex/254738), but the local probes are the evidence for this installed driver.

An independent FFmpeg CLI NVDEC run, with the ASan runtime preloaded, also reports 231 bytes in five allocations. Reproduction commands are in [the measurement log](../benchmarks/results/milestone-five-nvidia.log).

No leak suppression, disabled leak detection, or driver-unload workaround was added. Sustained streaming has stable measured memory, but repeated encoder-library load/unload cycles still violate the no-leaks requirement. Completing milestone 5 requires a driver and library combination that passes these probes and the hardware sanitizer suite. The system driver has not been changed. Milestone 6 now proceeds independently with the software codec; see [live rendering](rendering.md).
