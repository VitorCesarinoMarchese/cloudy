"""Measure how long each frame takes from the start of encoding to its last packet.

Linux only: sender and benchmark must share one monotonic clock. A relay between a real
sender and receiver reads the timestamps, so this excludes capture, decoding, and display.
python3 benchmarks/latency.py build-release --frames 450 -- --adaptive 8000
"""
import argparse
import os
import pathlib
import re
import select
import socket
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / 'tests'))
from support import read_line  # noqa: E402

MEDIA = struct.Struct('!IHQIIQI')


def percentile(values, fraction):
    return sorted(values)[min(len(values) - 1, int(len(values) * fraction))]


def run(build, size, frames, fps, extra, warmup):
    client = subprocess.Popen([str(build / 'cloudy-client'), '--h264', '127.0.0.1', '0',
                               str(frames // fps + 4), os.devnull],
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    host = None
    encoded, spread, seen = {}, {}, {}
    try:
        line = read_line(client.stdout, 5)
        assert line.startswith('Listening: '), line
        receiver = ('127.0.0.1', int(line.split()[-1]))
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as front, \
                socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as back:
            front.bind(('127.0.0.1', 0))
            front.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
            back.connect(receiver)
            host = subprocess.Popen(
                [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1',
                 str(front.getsockname()[1]), str(frames), str(fps), '--size', size, *extra],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            sender = None
            while host.poll() is None:
                for ready in select.select([front, back], [], [], 0.1)[0]:
                    if ready is back:
                        front.sendto(back.recv(2048), sender)
                        continue
                    data, sender = front.recvfrom(2048)
                    now = time.monotonic_ns() // 1000
                    back.send(data)
                    if len(data) < MEDIA.size or data[:4] != b'Cloudy':
                        continue
                    _, _, frame, _, count, stamp, _ = MEDIA.unpack_from(data)
                    first, received = seen.setdefault(frame, [now, 0])
                    seen[frame][1] = received + 1
                    if received + 1 == count:
                        encoded[frame], spread[frame] = first - stamp, now - first
        sent, received = host.stdout.read(), client.communicate(timeout=15)[0]
        assert host.returncode == 0 and client.returncode == 0, 'sender or receiver failed'
    finally:
        for process in (host, client):
            if process and process.poll() is None:
                process.kill()
                process.wait()
    frames_used = [frame for frame in encoded if frame > warmup * fps]
    print(f'{size} at {fps} FPS, {frames} frames after {warmup} s warmup, '
          f'host options: {" ".join(extra) or "none"}')
    for label, values in (('Until first packet', [encoded[f] for f in frames_used]),
                          ('First to last packet', [spread[f] for f in frames_used]),
                          ('Total', [encoded[f] + spread[f] for f in frames_used])):
        print(f'{label + ":":22} p50 {percentile(values, 0.5) / 1000:6.2f} ms   '
              f'p95 {percentile(values, 0.95) / 1000:6.2f} ms   max {max(values) / 1000:6.2f} ms')
    last = {label: re.findall(rf'\b{label}: (\d+)', received)[-1]
            for label in ('Validated', 'Corrupt', 'Decode mean us')}
    print(f'Decoded: {last["Validated"]}/{frames}  Corrupt: {last["Corrupt"]}  '
          f'Decode mean: {last["Decode mean us"]} us  '
          f'Encode mean: {re.findall(r"Encode mean us: ([0-9]+)", sent)[-1]} us')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('build', type=pathlib.Path)
    parser.add_argument('--size', default='1920x1080')
    parser.add_argument('--frames', type=int, default=450)
    parser.add_argument('--fps', type=int, default=30)
    parser.add_argument('--warmup', type=int, default=8, help='seconds to leave out of the result')
    parser.add_argument('host_options', nargs='*', help='after --')
    args = parser.parse_args()
    run(args.build.resolve(), args.size, args.frames, args.fps, args.host_options, args.warmup)
