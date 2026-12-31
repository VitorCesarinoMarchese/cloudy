"""Stream between a native Windows build and a Linux build inside WSL 2, both ways.

Run on Windows: python tests/interop.py WINDOWS_BUILD LINUX_BUILD --distribution NAME
LINUX_BUILD is a path inside the distribution. WSL 2 runs a real Linux kernel with
its own network address, so packets cross a virtual network between the systems.
"""
import argparse
import pathlib
import re
import subprocess
import tempfile

from support import read_line


def last(label, text):
    values = re.findall(rf'\b{label}: (\d+)', text)
    assert values, f'missing {label}: {text}'
    return int(values[-1])


class Side:
    """One system's build: how to start a program, and its address and key path."""

    def __init__(self, name, prefix, address, key):
        self.name, self.prefix, self.address, self.key = name, prefix, address, key

    def start(self, program, *arguments):
        return subprocess.Popen([*self.prefix(program), *map(str, arguments)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def stream(sender, receiver, secure):
    """Send bytes, or H.264 with feedback and keyframes, and check what arrives."""
    frames = 90
    name = f'{sender.name} to {receiver.name}, {"encrypted" if secure else "plaintext"}'
    client_keys = ['--key-file', receiver.key, '--peer', sender.address] if secure else []
    host_keys = ['--key-file', sender.key, '--bind', sender.address] if secure else []
    for video in (False, True):
        mode = ['--h264', receiver.address, 0, 8, receiver.key + '.ppm'] if video else \
            [receiver.address, 0, 8]
        client = receiver.start('cloudy-client', *mode, *client_keys)
        host = None
        try:
            line = read_line(client.stdout, 20)
            assert line.startswith('Listening: '), line
            port = line.split()[-1]
            arguments = ['--h264-synthetic', receiver.address, port, frames, 30, '--size',
                         '1280x720', '--adaptive', 4000] if video else \
                [receiver.address, port, frames, 16384, 30]
            host = sender.start('cloudy-host', *arguments, *host_keys)
            sent, _ = host.communicate(timeout=20)
            received, _ = client.communicate(timeout=20)
            assert host.returncode == 0 and client.returncode == 0, sent + received
            valid, corrupt = last('Validated', received), last('Corrupt', received)
            detail = f'{valid}/{frames} frames'
            # A virtual network on a shared machine may drop a little.
            assert corrupt == 0 and valid >= frames * 9 // 10, sent + received
            if video:
                reports = last('Feedback', sent)
                assert reports >= 5, sent
                detail += f', {reports} feedback reports'
            print(f'PASS: {name}, {"H.264 1280x720" if video else "synthetic bytes"}: {detail}',
                  flush=True)
        finally:
            for process in (host, client):
                if process and process.poll() is None:
                    process.kill()
                    process.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('windows_build', type=pathlib.Path)
    parser.add_argument('linux_build')
    parser.add_argument('--distribution', required=True)
    args = parser.parse_args()
    wsl = ['wsl', '-d', args.distribution, '-u', 'root', '--']

    def linux(*command, **options):
        return subprocess.run([*wsl, *command], capture_output=True, check=True, text=True,
                              **options).stdout

    kernel = linux('uname', '-sr').strip()
    # The default route names Windows; its source address is the Linux side.
    route = linux('ip', '-4', 'route', 'get', '192.0.2.1')
    windows_address = re.search(r'via ([\d.]+)', route)[1]
    linux_address = re.search(r'src ([\d.]+)', route)[1]
    print(f'Linux side: {kernel}', flush=True)
    with tempfile.TemporaryDirectory() as directory:
        key = pathlib.Path(directory) / 'session.key'
        build = args.windows_build.resolve()
        subprocess.run([str(build / 'cloudy-keygen'), str(key)], check=True)
        linux_directory = linux('mktemp', '-d').strip()
        try:
            linux_key = f'{linux_directory}/session.key'
            subprocess.run([*wsl, 'sh', '-c', f'umask 077; cat > {linux_key}'],
                           input=key.read_bytes(), check=True)
            windows = Side('Windows', lambda program: [str(build / program)], windows_address,
                           str(key))
            other = Side('Linux', lambda program: [*wsl, f'{args.linux_build}/{program}'],
                         linux_address, linux_key)
            for secure in (False, True):
                stream(windows, other, secure)
                stream(other, windows, secure)
        finally:
            linux('rm', '-r', linux_directory)


if __name__ == '__main__':
    main()
