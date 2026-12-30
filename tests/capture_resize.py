"""Change the screen's resolution during a stream, and close the screen during another.

Needs a running PipeWire session, but no screen selection.
"""
import os
import pathlib
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

from support import read_line

build = pathlib.Path(sys.argv[1]).resolve()
codec = sys.argv[2] if len(sys.argv) > 2 else 'software'
SECONDS = 3


def stream(source_seconds, *resize):
    processes = []

    def start(*command, **options):
        processes.append(subprocess.Popen([str(part) for part in command], stdout=subprocess.PIPE,
                                          stderr=subprocess.STDOUT, text=True, **options))
        return processes[-1]

    try:
        source = start(build / 'pipewire-source', 60, source_seconds, *resize)
        node = read_line(source.stdout, 5)
        assert node.startswith('Node: '), node
        client = start(build / 'cloudy-client', '--h264', '127.0.0.1', 0, SECONDS + 2, os.devnull)
        port = read_line(client.stdout, 5)
        assert port.startswith('Listening: '), port
        host = start(build / 'cloudy-host', '--h264', '127.0.0.1', port.split()[-1], SECONDS, 30,
                     '--adaptive', 8000, '--codec', codec,
                     env=dict(os.environ, CLOUDY_TEST_PIPEWIRE_NODE=node.split()[-1]))
        sent = host.communicate(timeout=SECONDS + 10)[0]
        received = client.communicate(timeout=10)[0]
        return host.returncode, sent, client.returncode, received
    finally:
        for process in processes:
            if process.poll() is None:
                process.kill()
            process.wait()


def last(label, text):
    return int(re.findall(rf'\b{label}: (\d+)', text)[-1])


# Smaller, larger than Cloudy streams, another shape, and changes faster than frames settle.
CHANGES = [(1280, 720, 400), (2560, 1440, 400), (1080, 1920, 400), (1279, 719, 60)]


def check(change):
    width, height, every_ms = change
    code, sent, client_code, received = stream(SECONDS + 4, width, height, every_ms)
    context = (width, height, every_ms, sent, received)
    assert code == 0 and client_code == 0, context
    assert sent.count('Encoder: ') >= 4 or (width, height) == (2560, 1440), context
    assert last('Malformed', sent) == 0 and last('Corrupt', received) == 0, context
    frames = last('Captured', sent)
    assert frames >= SECONDS * (20 if every_ms >= 400 else 8), context
    assert last('Validated', received) >= frames * 0.9, context
    print(f'{width}x{height} every {every_ms} ms: captured {frames}, '
          f'decoded {last("Validated", received)}, encoders {sent.count("Encoder: ")}')


with ThreadPoolExecutor(2) as pool:
    list(pool.map(check, CHANGES))
code, sent, client_code, received = stream(2)
assert code == 1 and client_code == 0 and last('Corrupt', received) == 0, (code, sent, received)
assert 'screen capture stopped: ' in sent, sent
print('Closed screen:', sent.strip().splitlines()[-1])
