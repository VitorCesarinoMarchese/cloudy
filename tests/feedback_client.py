"""Check receiver feedback wire fields, endpoint pinning, and response rate limiting."""
import pathlib
import socket
import struct
import subprocess
import sys
import tempfile
import time

from support import read_line

build = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temporary:
    client = subprocess.Popen(
        [str(build / 'cloudy-client'), '--h264', '127.0.0.1', '0', '2',
         str(pathlib.Path(temporary) / 'unused.ppm')],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        line = read_line(client.stdout, 3)
        assert line.startswith('Listening:'), line
        destination = ('127.0.0.1', int(line.split()[-1]))
        probe = struct.pack('!IHHQQQ', 0x4c414642, 1, 1, 12345, 1, 9000)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender, \
                socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as foreign:
            requests = []

            def feedback(channel):
                # The undecodable frame below also makes the receiver ask for a keyframe.
                deadline = time.monotonic() + 0.15
                while (remaining := deadline - time.monotonic()) > 0:
                    channel.settimeout(remaining)
                    try:
                        packet = channel.recv(1200)
                    except socket.timeout:
                        break
                    if len(packet) != 16:
                        return packet
                    assert channel is sender, 'keyframe request sent to a foreign endpoint'
                    assert packet == struct.pack('!IHHQ', 0x4c414642, 1, 3, 1), packet
                    requests.append(packet)
                return None

            def quiet(channel):
                packet = feedback(channel)
                assert packet is None, f'unexpected feedback: {packet}'

            sender.sendto(probe, destination)
            quiet(sender)  # A probe must not pin a peer or elicit a pre-session response.
            packet = struct.pack('!IHQIIQI', 0x4c415250, 1, 1, 0, 1, 0, 1) + b'x'
            sender.sendto(packet, destination)
            sender.sendto(probe, destination)
            data = feedback(sender)
            fields = struct.unpack('!IHHQQQQ7Q', data)
            assert fields[:6] == (0x4c414642, 1, 2, 12345, 1, 9000), fields
            assert fields[6] > 0, fields
            assert fields[7:] == (1, 0, 1, 0, 0, 1, 35), fields
            sender.sendto(probe, destination)
            quiet(sender)  # Back-to-back probes cannot amplify replies.
            foreign.sendto(probe, destination)
            quiet(foreign)
            sender.sendto(probe[:-1], destination)
            quiet(sender)
            sender.sendto(probe, destination)
            assert len(feedback(sender)) == 96
            assert requests, 'no keyframe request after an undecodable frame'
        out, err = client.communicate(timeout=4)
        assert client.returncode == 0, (out, err)
        assert 'Packets: 1 ' in out and 'Corrupt: 1 ' in out, out
    finally:
        if client.poll() is None:
            client.kill()
            client.communicate(timeout=3)
