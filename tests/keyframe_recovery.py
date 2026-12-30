"""Lose a packet once, another every time, and a requested keyframe."""
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time

from support import read_line, receive

HEADER = struct.Struct('!IHQIIQI')
KEY_REQUEST = struct.Struct('!IHHQ')
KIND = struct.Struct('!IHH')  # 3 requests a keyframe, 4 lost packets.
FRAMES = 60
build = pathlib.Path(sys.argv[1]).resolve()


def final(label, output):
    return int(re.findall(rf'\b{label}: (\d+)', output)[-1])


with tempfile.TemporaryDirectory() as temporary, \
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as proxy:
    client = subprocess.Popen(
        [str(build / 'cloudy-client'), '--h264', '127.0.0.1', '0', '4',
         str(pathlib.Path(temporary) / 'first.ppm')],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    host = None
    try:
        line = read_line(client.stdout, 5)
        assert line.startswith('Listening: '), line
        receiver = ('127.0.0.1', int(line.split()[-1]))
        proxy.bind(('127.0.0.1', 0))
        proxy.settimeout(0.2)
        host = subprocess.Popen(
            [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1',
             str(proxy.getsockname()[1]), str(FRAMES), '30', '--size', '640x360'],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        sender = None
        formats = {}  # Frame ID -> 1 (independent) or 2 (dependent).
        requests, lost_key, repaired, resends = 0, None, False, 0
        deadline = time.monotonic() + 10
        while client.poll() is None:
            assert time.monotonic() < deadline, 'session did not finish'
            try:
                data, source = receive(proxy, 2048)
            except socket.timeout:
                continue
            if source == receiver:
                magic, version, kind = KIND.unpack(data[:KIND.size])
                assert (magic, version) == (0x4c414642, 1), data
                if kind == 4:
                    resends += 1
                else:
                    assert kind == 3 and len(data) == KEY_REQUEST.size, data
                    requests += 1
                proxy.sendto(data, sender)
                continue
            sender = source
            magic, _, frame, index, _, _, _ = HEADER.unpack(data[:HEADER.size])
            assert magic == 0x4c415250
            if index == 0:
                formats[frame] = struct.unpack('!H', data[HEADER.size + 6:HEADER.size + 8])[0]
                # The first keyframe sent in answer to a request disappears too.
                if formats[frame] == 1 and frame > 1 and lost_key is None:
                    lost_key = frame
            if frame == 5 and index == 0 and not repaired:
                repaired = True  # Only the first copy disappears.
                continue
            if (frame == 10 and index == 0) or frame == lost_key:
                continue
            proxy.sendto(data, receiver)
        client_output, _ = client.communicate(timeout=2)
        host_output, _ = host.communicate(timeout=2)
        print(host_output + client_output, end='')
        assert host.returncode == 0 and client.returncode == 0, (host.returncode, client.returncode)
        keys = sorted(frame for frame, kind in formats.items() if kind == 1)
        assert keys[0] == 1 and formats[2] == 2 and len(formats) == FRAMES, formats
        # One keyframe to start, one lost, one that recovers the picture; no storm.
        assert len(keys) == 3 and keys[1] == lost_key > 10, keys
        assert final('Keyframes', host_output) == 3, host_output
        assert resends >= 2 and final('Recovered', client_output) == 1, (resends, client_output)
        assert requests >= 2 and final('Keyframe requests', client_output) == requests, requests
        assert final('Corrupt', client_output) == 0, client_output
        # Every frame outside the gap decodes; everything inside it is held back.
        assert final('Validated', client_output) == 9 + FRAMES - keys[2] + 1, (keys, client_output)
        assert keys[2] - 10 <= 22, f'recovery took too long: {keys}'
        print(f'PASS: repaired frame 5; recovered at frame {keys[2]} after losing frame 10 and keyframe {lost_key}')
    finally:
        for process in (host, client):
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=3)


# A damaged first keyframe is noticed without waiting for a second frame, which a
# still screen might not produce for a while.
with tempfile.TemporaryDirectory() as temporary, \
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as proxy:
    client = subprocess.Popen(
        [str(build / 'cloudy-client'), '--h264', '127.0.0.1', '0', '3',
         str(pathlib.Path(temporary) / 'first.ppm')],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    host = None
    try:
        receiver = ('127.0.0.1', int(read_line(client.stdout, 5).split()[-1]))
        proxy.bind(('127.0.0.1', 0))
        proxy.settimeout(0.2)
        host = subprocess.Popen(
            [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1',
             str(proxy.getsockname()[1]), '2', '1', '--size', '640x360'],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        sender, seen, early_requests = None, set(), 0
        deadline = time.monotonic() + 10
        while client.poll() is None:
            assert time.monotonic() < deadline, 'session did not finish'
            try:
                data, source = receive(proxy, 2048)
            except socket.timeout:
                continue
            if source == receiver:
                early_requests += 2 not in seen
                proxy.sendto(data, sender)
                continue
            sender = source
            _, _, frame, index, count, _, _ = HEADER.unpack(data[:HEADER.size])
            seen.add(frame)
            if frame == 1:
                assert count > 1, 'the first frame must be fragmented'
                if index == 0:
                    continue
            proxy.sendto(data, receiver)
        client_output, _ = client.communicate(timeout=2)
        host_output, _ = host.communicate(timeout=2)
        assert host.returncode == 0 and client.returncode == 0, (host_output, client_output)
        assert early_requests >= 1, client_output
        assert final('Keyframes', host_output) == 2, host_output
        assert final('Validated', client_output) == 1, client_output
        print('PASS: requested a replacement for the damaged first keyframe')
    finally:
        for process in (host, client):
            if process and process.poll() is None:
                process.terminate()
                process.wait(timeout=3)
