"""Click through two copies of the installed app on a Windows desktop.

One shares the screen and a sound, and the other watches it on the same PC. They find each other as
two friends do, so this needs the internet. Takes the folder of the app, and one for screenshots
and logs.
"""
import array
import ctypes
import math
import os
import pathlib
import subprocess
import sys
import time
import wave
from ctypes import wintypes

folder, output = (pathlib.Path(path).resolve() for path in sys.argv[1:3])
output.mkdir(parents=True, exist_ok=True)
user = ctypes.WinDLL('user32', use_last_error=True)
user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
WM_CLOSE, LEFT_DOWN, LEFT_UP = 0x10, 2, 4


def size(handle):
    area = wintypes.RECT()
    user.GetClientRect(handle, ctypes.byref(area))
    return area.right, area.bottom


def window(process):
    """The window of a process, once it shows one. The app also has an empty helper window."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(handle, _):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(wintypes.HWND(handle), ctypes.byref(owner))
        if (owner.value == process.pid and user.IsWindowVisible(wintypes.HWND(handle))
                and all(size(wintypes.HWND(handle)))):
            found.append(wintypes.HWND(handle))
        return True

    for _ in range(300):
        assert process.poll() is None, f'the app ended with {process.returncode}'
        user.EnumWindows(visit, 0)
        if found:
            return found[0]
        time.sleep(0.1)
    raise AssertionError('the app shows no window')


def click(handle, x, y):
    point = wintypes.POINT(x, y)
    user.SetForegroundWindow(handle)
    user.ClientToScreen(handle, ctypes.byref(point))
    user.SetCursorPos(point.x, point.y)
    time.sleep(0.2)
    user.mouse_event(LEFT_DOWN, 0, 0, 0, 0)
    time.sleep(0.1)
    user.mouse_event(LEFT_UP, 0, 0, 0, 0)
    time.sleep(0.7)


def shot(name):
    script = ('Add-Type -AssemblyName System.Windows.Forms, System.Drawing;'
              '$area = [Windows.Forms.SystemInformation]::VirtualScreen;'
              '$picture = New-Object Drawing.Bitmap $area.Width, $area.Height;'
              '$graphics = [Drawing.Graphics]::FromImage($picture);'
              '$graphics.CopyFromScreen($area.Location, [Drawing.Point]::Empty, $area.Size);'
              f'$picture.Save("{output / name}.png")')
    subprocess.run(['powershell', '-NoProfile', '-Command', script], check=True, timeout=30)


def log(name):
    return (output / f'{name}.log').read_text(errors='replace')


def wait(name, text, seconds):
    until = time.monotonic() + seconds
    while text not in log(name):
        assert time.monotonic() < until, f'{name} never reported "{text}":\n{log(name)}'
        time.sleep(0.2)


def running():
    listing = subprocess.run(['tasklist', '/FO', 'CSV', '/NH'], capture_output=True, text=True, check=True)
    return [line.split(',')[0] for line in listing.stdout.splitlines() if line.startswith('"cloudy')]


processes = {}
try:
    for name in ('share', 'watch'):
        settings = output / f'settings-{name}'
        settings.mkdir(exist_ok=True)
        environment = {**os.environ, 'LOCALAPPDATA': str(settings), 'CLOUDY_LOG': '1'}
        with open(output / f'{name}.log', 'wb') as errors:
            processes[name] = subprocess.Popen([folder / 'cloudy.exe'], env=environment, stderr=errors)
    share, watch = window(processes['share']), window(processes['watch'])
    for x, handle in ((0, share), (500, watch)):
        # Above the terminal of the runner. Keep the size and focus.
        user.SetWindowPos(handle, wintypes.HWND(-1), x, 0, 0, 0, 0x11)
    time.sleep(2)
    shot('1-start')
    assert size(share) == (460, 620), size(share)

    with wave.open(str(output / 'tone.wav'), 'wb') as file:
        file.setparams((1, 2, 48000, 0, 'NONE', ''))
        file.writeframes(array.array('h', (int(6000 * math.sin(2 * math.pi * 440 * i / 48000))
                                           for i in range(48000))).tobytes())
    # From a program of its own: Cloudy leaves out the sound of the programs that started it.
    player = ('import sys, time, winsound;'
              'winsound.PlaySound(sys.argv[1],'
              ' winsound.SND_FILENAME | winsound.SND_ASYNC | winsound.SND_LOOP);'
              'time.sleep(300)')
    processes['tone'] = subprocess.Popen([sys.executable, '-c', player, str(output / 'tone.wav')])
    click(share, 230, 378)  # Share my screen
    wait('share', 'Online.', 60)
    time.sleep(1)
    click(share, 200, 406)  # Copy code
    click(watch, 230, 452)  # Watch a friend
    shot('2-code')
    click(watch, 368, 334)  # Paste
    click(watch, 330, 481)  # Watch
    wait('share', 'Asks: ', 60)
    time.sleep(1)
    shot('3-asks')
    click(share, 60, 264)  # Let them in
    wait('share', 'Viewer joined: ', 40)
    for i in range(24):  # The screen has to change for pictures to be sent.
        user.SetCursorPos(200 + i * 10, 300)
        time.sleep(0.25)
    shot('4-video')
    wait('watch', ' Corrupt: 0 ', 5)
    reports = [line for line in log('watch').splitlines() if 'Validated: ' in line]
    shown = int(reports[-1].split('Validated: ')[1].split()[0])
    width, height = size(watch)
    print(f'{shown} pictures reached the viewer, in a window of {width}x{height}')
    assert shown >= 20, reports[-1]
    assert 'Sound: on' in log('share'), log('share')
    heard = int(reports[-1].split('Sound blocks: ')[1].split()[0])
    print(f'{heard} blocks of sound were played')
    assert heard >= 200, reports[-1]
    screen = user.GetSystemMetrics(0) / user.GetSystemMetrics(1)
    assert abs(width / height - screen) < 0.02, 'the window has not taken the shape of the video'

    user.PostMessageW(watch, WM_CLOSE, 0, 0)
    assert processes['watch'].wait(10) == 0
    user.PostMessageW(share, WM_CLOSE, 0, 0)
    assert processes['share'].wait(10) == 0
    time.sleep(1)
    assert not running(), running()
except BaseException:
    shot('failure')
    for name in ('share', 'watch'):
        print(f'---- {name}\n{log(name)[-3000:]}')
    raise
finally:
    for process in processes.values():
        if process.poll() is None:
            process.kill()
