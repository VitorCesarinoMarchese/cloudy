"""Share sound between a private pair of null speakers. Nothing is heard, and the user's own
sound server is not touched. One app plays beeps, and one that looks like Discord a steady tone.

Needs pipewire and wireplumber, but no running session.
"""
import array
import contextlib
import heapq
import math
import os
import pathlib
import random
import re
import select
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import wave
from concurrent.futures import ThreadPoolExecutor

from support import read_line

build = pathlib.Path(sys.argv[1]).resolve()
SECONDS = int(sys.argv[2]) if len(sys.argv) > 2 else 8
RATE, GAME, CALL = 48000, 440, 1000
missing = [tool for tool in ('pipewire', 'wireplumber', 'pw-cat', 'pw-link', 'pw-cli')
           if not shutil.which(tool)]
if missing:
    print('skipped, not installed:', ', '.join(missing))
    sys.exit(77)

SPEAKERS = '''context.objects = [%s]''' % ''.join('''
    { factory = adapter args = { factory.name = support.null-audio-sink node.name = %s
      media.class = Audio/Sink audio.position = [ FL FR ] priority.session = %d
      monitor.channel-volumes = true } }''' % pair for pair in (('speakers', 2000), ('friend', 1000)))
NO_DEVICES = 'wireplumber.profiles = { main = { %s } }' % ' '.join(
    f'{monitor} = disabled' for monitor in
    ('monitor.alsa', 'monitor.alsa-midi', 'monitor.bluez', 'monitor.bluez-midi', 'monitor.v4l2',
     'monitor.libcamera'))
# The same for wireplumber 0.4, which otherwise quits in a container, without systemd and D-Bus.
OLD_NO_DEVICES = '''alsa_monitor.enabled = false
v4l2_monitor.enabled = false
libcamera_monitor.enabled = false
default_access.properties["enable-flatpak-portal"] = false
'''


def tone(path, frequency, seconds, beeps):
    samples = array.array('h')
    for i in range(int(RATE * seconds)):
        on = not beeps or i % RATE < RATE * 3 // 10
        value = int(8000 * math.sin(2 * math.pi * frequency * i / RATE)) if on else 0
        samples.extend((value, value))
    with wave.open(str(path), 'wb') as file:
        file.setparams((2, 2, RATE, 0, 'NONE', ''))
        file.writeframes(samples.tobytes())


def strength(samples, frequency):
    """Amplitude of one frequency, from 0 to 1."""
    turn = 2 * math.pi * frequency / RATE
    real = sum(value * math.cos(turn * i) for i, value in enumerate(samples))
    imaginary = sum(value * math.sin(turn * i) for i, value in enumerate(samples))
    return 2 * math.hypot(real, imaginary) / len(samples) / 32768


def beeps(samples):
    """Where each beep starts, after a pause."""
    starts, quiet = [], 0
    for i, value in enumerate(samples):
        if abs(value) < 1500:
            quiet += 1
        else:
            if quiet > RATE // 5:
                starts.append(i)
            quiet = 0
    return starts


def carry(target, stop):
    """A bad network in front of target: loses 5% of the packets and delays each by 0 to 30 ms, in
    order, as a busy router does."""
    chance = random.Random(7)
    front, back = (socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2))
    front.bind(('127.0.0.1', 0))
    waiting, sender, latest = [], None, {True: 0.0, False: 0.0}

    def work():
        nonlocal sender
        while not stop.is_set():
            wait = max(0, min(0.02, waiting[0][0] - time.monotonic())) if waiting else 0.02
            for channel in select.select([front, back], [], [], wait)[0]:
                data, address = channel.recvfrom(2000)
                if channel is front:
                    sender = address
                if chance.random() >= 0.05:
                    forward = channel is front
                    latest[forward] = max(latest[forward] + 1e-6,
                                          time.monotonic() + chance.random() * 0.03)
                    heapq.heappush(waiting, (latest[forward], forward, data))
            while waiting and waiting[0][0] <= time.monotonic():
                _, forward, data = heapq.heappop(waiting)
                if forward:
                    back.sendto(data, target)
                else:
                    front.sendto(data, sender)
        front.close()
        back.close()
    threading.Thread(target=work, daemon=True).start()
    return front.getsockname()[1]


def share(bad_network):
    with tempfile.TemporaryDirectory(prefix='cloudy-') as temporary, contextlib.ExitStack() as stack:
        home = pathlib.Path(temporary)
        for path, text in (('pipewire/pipewire.conf.d/speakers.conf', SPEAKERS),
                           ('wireplumber/wireplumber.conf.d/devices.conf', NO_DEVICES),
                           ('wireplumber/main.lua.d/51-devices.lua', OLD_NO_DEVICES),
                           ('wireplumber/bluetooth.lua.d/51-devices.lua',
                            'bluez_monitor.enabled = false\n')):
            (home / path).parent.mkdir(parents=True)
            (home / path).write_text(text)
        environment = {key: value for key, value in os.environ.items()
                       if not key.startswith(('PIPEWIRE_', 'DBUS_', 'WAYLAND_', 'DISPLAY'))}
        for variable in ('XDG_RUNTIME_DIR', 'XDG_CONFIG_HOME', 'XDG_STATE_HOME', 'HOME'):
            environment[variable] = temporary

        def start(*command, log=None, **extra):
            process = subprocess.Popen(
                [str(part) for part in command], text=True, stderr=subprocess.STDOUT,
                stdout=open(home / log, 'w') if log else subprocess.PIPE, env={**environment, **extra})

            def stop():
                process.terminate()
                try:
                    process.wait(5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            stack.callback(stop)
            return process

        def run(*command):
            return subprocess.run(command, env=environment, capture_output=True, text=True, timeout=10)

        def wait_for(what, check):
            deadline = time.monotonic() + 10
            while not check():
                logs = ''.join(log.read_text() for log in home.glob('*.log'))
                assert time.monotonic() < deadline, (f'no {what}', logs)
                time.sleep(0.05)

        start('pipewire', log='pipewire.log')
        wait_for('PipeWire', lambda: (home / 'pipewire-0').exists())
        start('wireplumber', log='wireplumber.log')
        wait_for('speakers', lambda: 'friend:monitor_FR' in run('pw-link', '-o').stdout)

        # Both speakers in one file, so that their times compare exactly.
        start('pw-cat', '--record', '--rate', RATE, '--format', 's16', '--channels', 2, '-P',
              '{ node.name = recorder node.autoconnect = false }', home / 'both.wav', log='record.log')
        wait_for('recorder', lambda: 'recorder:input_FR' in run('pw-link', '-i').stdout)
        for speaker, side in (('speakers', 'FL'), ('friend', 'FR')):
            linked = run('pw-link', f'{speaker}:monitor_FL', f'recorder:input_{side}')
            assert linked.returncode == 0, linked.stderr

        source = start(build / 'pipewire-source', 30, SECONDS + 10)
        node = read_line(source.stdout, 5)
        client = start(build / 'cloudy-client', '--h264', '127.0.0.1', 0, SECONDS + 3, os.devnull,
                       '--sound', PIPEWIRE_NODE='friend')
        port = read_line(client.stdout, 5).split()[-1]
        if bad_network:
            stop = threading.Event()
            stack.callback(stop.set)
            port = carry(('127.0.0.1', int(port)), stop)
        host = start(build / 'cloudy-host', '--h264', '127.0.0.1', port, SECONDS, 30, '--adaptive', 4000,
                     '--sound', CLOUDY_TEST_PIPEWIRE_NODE=node.split()[-1])
        # The call was there before Cloudy, and the game starts later.
        tone(home / 'call.wav', CALL, SECONDS + 5, False)
        tone(home / 'game.wav', GAME, SECONDS - 3, True)
        start('pw-cat', '--playback', '-P',
              '{ node.name = call application.name = "WEBRTC VoiceEngine" application.process.binary = Discord }',
              home / 'call.wav', log='call.log')
        time.sleep(1.5)
        start('pw-cat', '--playback', '-P', '{ node.name = game application.name = Game }',
              home / 'game.wav', log='game.log')
        sent = host.communicate(timeout=SECONDS + 10)[0]
        received = client.communicate(timeout=10)[0]
        stack.close()
        assert host.returncode == 0 and client.returncode == 0, (sent, received)
        assert 'Sound: on' in sent, sent
        with wave.open(str(home / 'both.wav'), 'rb') as file:
            both = array.array('h', file.readframes(file.getnframes()))

    here, there = both[::2], both[1::2]
    # The first beeps still have the start of the stream in them. The game's beeps are at the
    # friend's as loud as here, and the call is only here.
    starts = beeps(there)
    assert len(starts) >= SECONDS - 5, (len(starts), sent, received)
    # The call hides the beeps here, so find them by their own frequency.
    window = RATE // 200


    def begins(near):
        for start_at in range(near - RATE // 2, near, window // 5):
            if strength(here[start_at:start_at + window * 2], GAME) > 0.12:
                return start_at + window
        raise AssertionError('no beep here')


    def beep(samples, start_at, frequency):
        return strength(samples[start_at + RATE // 50:start_at + RATE // 5], frequency)


    beginnings = [(begins(start_at), start_at) for start_at in starts[1:]]
    # The middle one of the beeps, because a busy computer can interrupt the null speakers in one.
    levels = {name: statistics.median(beep(samples, pair[side], frequency) for pair in beginnings)
              for name, samples, side, frequency in (('game here', here, 0, GAME), ('game there', there, 1, GAME),
                                                     ('call here', here, 0, CALL))}
    levels['call there'] = max(beep(there, start_at, CALL) for start_at in starts[1:])  # Never heard.
    delays = [(there_at - here_at) * 1000 / RATE for here_at, there_at in beginnings]
    stats = re.findall(r'(Sound [\w ]+): ([\d.]+)', received)[-6:]
    print('Bad network:' if bad_network else 'Good network:',
          ', '.join(f'{name} {value:.3f}' for name, value in levels.items()),
          '\n  Delay in ms:', ' '.join(f'{delay:.0f}' for delay in delays),
          '\n  ' + ', '.join(f'{name}: {value}' for name, value in stats), flush=True)
    assert levels['game there'] > 0.2 and abs(levels['game there'] - levels['game here']) < 0.04, levels
    assert levels['call here'] > 0.2 and levels['call there'] < 0.002, levels
    assert max(delays) < 250, delays
    numbers = {name: float(value) for name, value in stats}
    assert numbers['Sound blocks'] > SECONDS * 50, stats
    if bad_network:
        assert numbers['Sound repaired'] > 3 * numbers['Sound lost'], stats
    else:
        assert numbers['Sound lost'] == 0, stats


with ThreadPoolExecutor(2) as pool:
    list(pool.map(share, (False, True)))
