# Run the programs by hand

The [app](app.md) runs `cloudy-host` and `cloudy-client` for you. This page runs them from a
terminal, to test the transport, measure it, or stream without the app. Build them first, as in
the [README](../README.md#build-and-test).

## Run a transfer

Machine names and non-loopback IP addresses in documentation and saved logs are
placeholders. Replace `receiver-host` with your own SSH alias and example IPs
with the intended machine's address. The examples use reserved documentation
address ranges, including where they describe Tailscale tests.

Start the client in one terminal:

```sh
./build-release/cloudy-client 127.0.0.1 5000 12
```

Start the host in another terminal:

```sh
./build-release/cloudy-host 127.0.0.1 5000 600 16384 60
```

The host sends 600 frames of 16,384 bytes at 60 FPS. The client runs for 12 seconds. Its final line should include `Validated: 600` and `Corrupt: 0` on an unloaded localhost connection. The final FPS may be zero because the host has already stopped.

For two Linux machines, use Tailscale. Build on both machines, bind the client to its Tailscale IPv4 address, and give the host that address. Use the same frame count, byte count, and FPS as above, then compare the host's sent count with the client's final validated count. Network acceptance tests currently use only Tailscale. Local automated tests use loopback.

These commands use the original plaintext mode, which pins the first valid
source IP and UDP port and requires a new client for each host session.
For authenticated encryption and automatic restart recovery, use
[`--key-file` and `--peer`](sessions.md).

## Measure a transfer

```sh
python3 benchmarks/transfer.py build-release
python3 benchmarks/transfer.py build-release 127.0.0.1 30 65536 60
```

The script prints receiver statistics and samples each process's RSS every 100 ms after a one-second warmup. It keeps at most one hour of samples. See [measurement results](measurements.md) for the initial baseline and its limits.

See the [protocol reference](protocol.md) for command limits and statistic definitions, and [design decisions](design.md) for buffering and memory tradeoffs.

## Check loss and stale-frame recovery

To use a 50 ms expiry deadline, pass the optional fifth client argument:

```sh
./build-release/cloudy-client 192.0.2.10 5000 12 50
```

Run the controlled impairment check against an existing remote build:

```sh
python3 tests/tailscale_impairment.py receiver-host /path/to/remote/build 192.0.2.10
```

The check sends reordered and duplicate packets, omits a packet and a whole frame, waits for expiry, and then sends a late packet followed by a usable frame. It expects three validated frames, one expiry, one replacement, one skipped frame, 20% observed packet loss, and 50% frame loss. Additional network loss can fail this acceptance check. Unit tests verify exact deadlines without wall-clock sleeps.

Observed packet loss excludes entirely unseen frames because their packet counts are unknown. Read Frame loss and Skipped alongside it. See [milestone-two evidence](milestone-two.md) for the tests and memory measurements.

## PipeWire screen capture

The capture and raw-preview commands are described in [the capture guide](capture.md). Use `-DCLOUDY_CAPTURE=OFF` to omit desktop capture. Live capture and Tailscale preview delivery are verified; the guide records the tests, the leak fix, and memory measurements.

## H.264 streaming

The `--h264` host mode captures the screen and streams it at up to 1920×1080 and 60 FPS. The client shows it with `--view-h264` or saves a snapshot with `--h264`. See [full-resolution streaming](streaming.md) for the options, loss recovery, and measured cost, and [the software H.264 guide](software-h264.md) for the codec format and the original Tailscale results.

Add `--codec vaapi` to encode on an Intel or AMD GPU without copying the screen through the CPU. A live 1080p stream at 30 FPS then used 3.7% of one core on an i5-1235U laptop. The receiver accepts it too, to decode on the GPU. See [the VAAPI guide](vaapi.md).

## Adaptive software streaming

Add `--adaptive 2000` to an H.264 host command to start at 2,000 kbps. The
sender reports receiver loss, throughput, application RTT, and bitrate changes.
The existing H.264 clients reply automatically. Adaptive mode works with the
software and VAAPI encoders. See [usage and local verification](adaptive.md), and
[bandwidth changes and packet pacing](bandwidth.md).
