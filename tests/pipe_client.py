"""Pictures on standard output reach the parent whole, and apart from the status text."""
import pathlib
import struct
import subprocess
import sys

from support import read_line

build = pathlib.Path(sys.argv[1]).resolve()
client_command = [str(build / 'cloudy-client'), '--pipe-h264', '127.0.0.1', '0', '3']
client = subprocess.Popen(client_command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
try:
    line = read_line(client.stderr, 5).decode()
    assert line.startswith('Listening: '), line
    host = subprocess.run([str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1', line.split()[-1],
                           '10', '10'], capture_output=True, text=True, timeout=5)
    assert host.returncode == 0, (host.stdout, host.stderr)
    pictures, text = client.communicate(timeout=8)
    assert client.returncode == 0, text
    assert b'Validated: 10 ' in text and b'Superseded pictures: ' in text, text
    size = 320 * 180 * 3 // 2
    count, rest = divmod(len(pictures), 16 + size)
    assert 1 <= count <= 10 and rest == 0, len(pictures)
    for i in range(count):
        picture = pictures[i * (16 + size):][:16 + size]
        assert struct.unpack('>4s3I', picture[:16]) == (b'LVID', 320, 180, size)
    # The first frame is a uniform RGB value of 90: luma 93, and neutral chroma.
    first = pictures[16:16 + size]
    assert max(abs(value - 93) for value in first[:320 * 180]) <= 4
    assert max(abs(value - 128) for value in first[320 * 180:]) <= 4
finally:
    if client.poll() is None:
        client.kill()
        client.wait()

refused = subprocess.run([*client_command, '--codec', 'vaapi'], capture_output=True, text=True, timeout=5)
assert refused.returncode != 0 and 'needs --codec software' in refused.stderr, refused
