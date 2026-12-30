"""Stream a local PipeWire test source and report lost frames, frame age, and GPU time.

Needs a running PipeWire session, but no screen selection. Host options go after "--":
python3 benchmarks/capture.py build-release --source-fps 60 --fps 60 -- --codec vaapi --adaptive 8000
"""
import argparse
import os
import pathlib
import re
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / 'tests'))
from support import read_line  # noqa: E402


def gpu_milliseconds(pid):
    """Time each GPU engine worked for a process, from the kernel's DRM accounting."""
    engines, clients = {}, set()
    try:
        for entry in pathlib.Path(f'/proc/{pid}/fdinfo').iterdir():
            text = entry.read_text()
            client = re.search(r'^drm-client-id:\s*(\d+)', text, re.MULTILINE)
            if not client or client[1] in clients:
                continue
            clients.add(client[1])
            for name, value in re.findall(r'^drm-engine-([a-z-]+):\s*(\d+) ns', text, re.MULTILINE):
                engines[name] = engines.get(name, 0) + int(value) / 1e6
    except (FileNotFoundError, ProcessLookupError, PermissionError):
        return {}
    return engines


def run(build, source_fps, fps, seconds, extra, source_build):
    processes = []

    def start(*command, **options):
        processes.append(subprocess.Popen([str(part) for part in command], stdout=subprocess.PIPE,
                                          stderr=subprocess.STDOUT, text=True, **options))
        return processes[-1]

    try:
        source = start(source_build / 'pipewire-source', source_fps, seconds + 4)
        node = read_line(source.stdout, 5)
        assert node.startswith('Node: '), node
        client = start(build / 'cloudy-client', '--h264', '127.0.0.1', 0, seconds + 3, os.devnull)
        port = read_line(client.stdout, 5)
        assert port.startswith('Listening: '), port
        host = start(build / 'cloudy-host', '--h264', '127.0.0.1', port.split()[-1], seconds, fps,
                     '--size', '1920x1080', *extra,
                     env=dict(os.environ, CLOUDY_TEST_PIPEWIRE_NODE=node.split()[-1]))
        time.sleep(1)
        before, started = gpu_milliseconds(host.pid), time.monotonic()
        time.sleep(seconds - 2)
        after, measured = gpu_milliseconds(host.pid), time.monotonic() - started
        sent = host.communicate(timeout=seconds + 5)[0]
        assert host.returncode == 0, sent
        received, drawn = client.communicate(timeout=10)[0], source.communicate(timeout=10)[0]
    finally:
        for process in processes:
            if process.poll() is None:
                process.kill()
                process.wait()

    def last(label, text):
        return int(re.findall(rf'\b{label}: (\d+)', text)[-1])

    print(f'Source {source_fps} FPS, stream {fps} FPS, {seconds} s, host options: '
          f'{" ".join(extra) or "none"}')
    print(f'Source frames: {last("Drawn", drawn)}  Lost for lack of a buffer: '
          f'{last("No free buffer", drawn)}')
    print(f'Streamed: {last("Captured", sent) / seconds:.1f} FPS  '
          f'Decoded: {last("Validated", received)}/{last("Captured", sent) + last("Repeated", sent)}  '
          f'Corrupt: {last("Corrupt", received)}')
    print(f'Frame age when encoding starts: mean {last("Capture age mean us", sent) / 1000:.1f} ms, '
          f'max {last("max us", sent) / 1000:.1f} ms  Encode mean: {last("Encode mean us", sent) / 1000:.1f} ms')
    if after:
        print('GPU engine load: ' + ', '.join(
            f'{name} {(value - before.get(name, 0)) / measured / 10:.1f}%'
            for name, value in sorted(after.items()) if value > before.get(name, 0)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('build', type=pathlib.Path)
    parser.add_argument('--source-fps', type=int, default=60)
    parser.add_argument('--fps', type=int, default=60)
    parser.add_argument('--seconds', type=int, default=10)
    parser.add_argument('--source-build', type=pathlib.Path, help='build with pipewire-source')
    parser.add_argument('host_options', nargs='*', help='after --')
    args = parser.parse_args()
    run(args.build.resolve(), args.source_fps, args.fps, args.seconds, args.host_options,
        (args.source_build or args.build).resolve())
