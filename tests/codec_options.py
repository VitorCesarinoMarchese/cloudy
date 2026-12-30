import pathlib
import subprocess
import sys

build = pathlib.Path(sys.argv[1]).resolve()
commands = [
    ['cloudy-host', '--h264-synthetic', '127.0.0.1', '5000', '1', '10'],
    ['cloudy-client', '--h264', '127.0.0.1', '0', '1', '/tmp/unused-cloudy-codec-options.ppm'],
]
for command in commands:
    result = subprocess.run([str(build / command[0]), *command[1:], '--codec', 'invalid'],
                            capture_output=True, text=True, timeout=3)
    assert result.returncode != 0 and 'codec must be software, nvidia, or vaapi' in result.stderr, result
    assert 'Listening:' not in result.stdout and 'Encoder:' not in result.stdout, result

result = subprocess.run([str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1', '5000',
                         '1', '0', '--codec', 'nvidia'], capture_output=True, text=True, timeout=3)
assert result.returncode != 0 and 'Encoder:' not in result.stdout, result
assert 'cuda' not in result.stderr.lower() and 'nvenc' not in result.stderr.lower(), result

# Its parent disappears while the receiver runs.
receiver = subprocess.Popen([str(build / 'cloudy-client'), '127.0.0.1', '0', '60', '--stop-on-eof'],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
assert receiver.stdout.readline().startswith('Listening: ') and receiver.poll() is None
receiver.stdin.close()
assert receiver.wait(timeout=5) == 0
receiver.stdout.close()
# Its parent stays, and must not keep it from ending by itself.
receiver = subprocess.Popen([str(build / 'cloudy-client'), '127.0.0.1', '0', '1', '--stop-on-eof'],
                            stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
assert receiver.wait(timeout=5) == 0
receiver.stdin.close()

for options in [
    ['--adaptive', '0'], ['--adaptive', '8001'], ['--adaptive'],
    ['--adaptive', '1000', '--adaptive', '2000'],
    ['--intra', '--intra'], ['--size'], ['--size', '640'], ['--size', '640x'],
    ['--size', '0x360'], ['--size', '1922x1080'],
    ['--size', '640x360x2'], ['--size', '640x360', '--size', '640x360'],
]:
    result = subprocess.run(
        [str(build / 'cloudy-host'), '--h264-synthetic', '127.0.0.1', '5000', '1', '10', *options],
        capture_output=True, text=True, timeout=3)
    assert result.returncode != 0 and result.stderr, result
    assert 'Encoder:' not in result.stdout, result
    assert 'cuda' not in result.stderr.lower() and 'nvenc' not in result.stderr.lower(), result
