"""Stream a test screen through a simulated Wi-Fi link and report how the sender copes.

Needs a running PipeWire session, but no screen selection. Packets are lost at random and
delayed by a queue that sometimes stalls, whatever the bitrate:
python3 benchmarks/lossy_link.py build-release --loss 4 --stall-ms 150
"""
import argparse
import collections
import os
import pathlib
import random
import re
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / 'tests'))
from support import read_line  # noqa: E402


def relay(proxy, receiver, options, done):
    """Forward both ways, in order. Both lose packets; only the way to the receiver stalls."""
    chance = random.Random(options.seed)
    queue, sender, free_at, stall_at = collections.deque(), None, 0, time.monotonic() + 1
    proxy.settimeout(0.001)
    while not done.is_set():
        now = time.monotonic()
        if now >= stall_at:  # Every packet waits until the stall ends.
            free_at = now + chance.uniform(0.3, 1) * options.stall_ms / 1000
            stall_at = now + chance.uniform(0.5, 1.5)
        while queue and queue[0][0] <= now:
            proxy.sendto(queue.popleft()[1], receiver)
        try:
            data, source = proxy.recvfrom(2048)
        except (socket.timeout, ConnectionRefusedError):
            continue
        if source == receiver:
            if sender and chance.random() * 100 >= options.loss:
                proxy.sendto(data, sender)
            continue
        sender = source
        if chance.random() * 100 >= options.loss:
            free_at = max(free_at, now) + (len(data) + 28) * 8 / (options.kbps * 1000)
            queue.append((free_at + 0.02, data))


def run(options, extra):
    processes, done = [], threading.Event()

    def start(*command, **settings):
        processes.append(subprocess.Popen([str(part) for part in command], stdout=subprocess.PIPE,
                                          stderr=subprocess.STDOUT, text=True, **settings))
        return processes[-1]

    seconds = options.seconds
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as proxy:
        proxy.bind(('127.0.0.1', 0))
        thread = None
        try:
            source = start(options.source_build / 'pipewire-source', 30, seconds + 4)
            node = read_line(source.stdout, 5)
            assert node.startswith('Node: '), node
            client = start(options.build / 'cloudy-client', '--h264', '127.0.0.1', 0, seconds + 3,
                           os.devnull, 500)
            port = read_line(client.stdout, 5)
            assert port.startswith('Listening: '), port
            thread = threading.Thread(target=relay, args=(
                proxy, ('127.0.0.1', int(port.split()[-1])), options, done))
            thread.start()
            host = start(options.build / 'cloudy-host', '--h264', '127.0.0.1',
                         proxy.getsockname()[1], seconds, 30, '--adaptive', options.adaptive, *extra,
                         env=dict(os.environ, CLOUDY_TEST_PIPEWIRE_NODE=node.split()[-1]))
            sent = host.communicate(timeout=seconds + 10)[0]
            received = client.communicate(timeout=10)[0]
            assert host.returncode == 0 and client.returncode == 0, (sent, received)
        finally:
            done.set()
            if thread:
                thread.join()
            for process in processes:
                if process.poll() is None:
                    process.kill()
                process.wait()

    def last(label, text):
        return int(re.findall(rf'\b{label}: (\d+)', text)[-1])

    targets = [int(value) for value in re.findall(r'Target kbps: (\d+)', sent)]
    print(f'{options.kbps} kbps link, {options.loss}% loss, stalls up to {options.stall_ms} ms, '
          f'{seconds} s, starting at {options.adaptive} kbps')
    print(f'Target: lowest {min(targets)}, mean {sum(targets) // len(targets)}, '
          f'last {targets[-1]} kbps')
    print(f'Decoded: {last("Validated", received)}/{last("Captured", sent)}  '
          f'Corrupt: {last("Corrupt", received)}  Keyframes: {last("Keyframes", sent)}  '
          f'Resent: {"".join(re.findall(r"Resent: ([0-9]+)", sent)) or "never"}  '
          f'Encoders: {" ".join(re.findall(r"Encoder: (.*)", sent))}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('build', type=pathlib.Path)
    parser.add_argument('host_options', nargs='*', help='after --')
    parser.add_argument('--loss', type=float, default=4, help='percent')
    parser.add_argument('--stall-ms', type=int, default=150)
    parser.add_argument('--kbps', type=int, default=10000)
    parser.add_argument('--adaptive', type=int, default=4000)
    parser.add_argument('--seconds', type=int, default=20)
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--source-build', type=pathlib.Path, help='build with pipewire-source')
    arguments = parser.parse_args()
    arguments.source_build = arguments.source_build or arguments.build
    run(arguments, arguments.host_options)
