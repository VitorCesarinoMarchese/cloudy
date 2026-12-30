"""A low-FPS adaptive frame must not be paced beyond the receiver expiry time."""
import pathlib
import subprocess
import sys
import tempfile

from support import read_line

build = pathlib.Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temporary:
    client = subprocess.Popen(
        [str(build / 'cloudy-client'), '--h264', '127.0.0.1', '0', '3',
         str(pathlib.Path(temporary) / 'frame.ppm')],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        line = read_line(client.stdout, 3)
        assert line.startswith('Listening: '), line
        host = subprocess.run(
            [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1', line.split()[-1],
             '2', '1', '--adaptive', '2000'], capture_output=True, text=True, timeout=4)
        assert host.returncode == 0, (host.stdout, host.stderr)
        output, error = client.communicate(timeout=5)
        assert client.returncode == 0, (output, error)
        assert 'Validated: 2 ' in output and 'Corrupt: 0 ' in output, output
        assert 'Expired: 0 ' in output, output
    finally:
        if client.poll() is None:
            client.kill()
            client.communicate(timeout=3)
