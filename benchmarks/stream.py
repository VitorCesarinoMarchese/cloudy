"""Measure sender and receiver CPU time, peak memory, and bitrate of one H.264 stream.

Linux only. Host options after "--" are passed on, for example:
python3 benchmarks/stream.py build-release --size 1920x1080 -- --adaptive 8000
"""
import argparse
import os
import pathlib
import re
import signal
import socket
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / 'tests'))
from support import read_line  # noqa: E402


def finish(process):
    """Drain a process and return its output, CPU seconds, and peak RSS in KiB."""
    output = process.stdout.read()
    _, status, usage = os.wait4(process.pid, 0)
    process.returncode = os.waitstatus_to_exitcode(status)
    return output, usage.ru_utime + usage.ru_stime, usage.ru_maxrss


def last(label, text):
    return int(re.findall(rf'\b{label}: (\d+)', text)[-1])


def run(build, size, frames, fps, extra, view):
    seconds = frames // fps + 3
    mode = (['--view-h264', '127.0.0.1', '0', str(seconds)] if view else
            ['--h264', '127.0.0.1', '0', str(seconds), os.devnull])
    client = subprocess.Popen([str(build / 'cloudy-client'), *mode], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, text=True)
    host = None
    try:
        line = read_line(client.stdout, 5)
        assert line.startswith('Listening: '), line
        started = time.monotonic()
        host = subprocess.Popen(
            [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1', line.split()[-1],
             str(frames), str(fps), '--size', size, *extra],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        sent, host_cpu, host_rss = finish(host)
        duration = time.monotonic() - started  # Longer than planned if the sender cannot keep up.
        received, client_cpu, client_rss = finish(client)
        assert host.returncode == 0 and client.returncode == 0, 'sender or receiver failed'
    finally:
        for process in (host, client):
            if process and process.returncode is None:
                os.kill(process.pid, signal.SIGKILL)
                process.wait()
    print(f'{size} at {fps} FPS, {frames} frames, host options: {" ".join(extra) or "none"}')
    print(f'Bitrate: {last("Bytes", sent) * 8 / duration / 1e6:.2f} Mbps  Sent at: {frames / duration:.1f} FPS  '
          f'Encode mean: {last("Encode mean us", sent)} us  '
          f'Decode mean: {last("Decode mean us", received)} us')
    print(f'Decoded: {last("Validated", received)}/{frames}  Corrupt: {last("Corrupt", received)}  '
          f'Keyframes: {last("Keyframes", sent)}')
    # Percent of one CPU core while streaming.
    print(f'Sender: {host_cpu / duration * 100:.1f}% CPU, {host_rss / 1024:.0f} MiB peak  '
          f'Receiver: {client_cpu / duration * 100:.1f}% CPU, {client_rss / 1024:.0f} MiB peak')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('build', type=pathlib.Path)
    parser.add_argument('--size', default='1920x1080')
    parser.add_argument('--frames', type=int, default=300)
    parser.add_argument('--fps', type=int, default=30)
    parser.add_argument('--view', action='store_true', help='open the live preview window')
    parser.add_argument('host_options', nargs='*', help='after --')
    args = parser.parse_args()
    run(args.build.resolve(), args.size, args.frames, args.fps, args.host_options, args.view)
