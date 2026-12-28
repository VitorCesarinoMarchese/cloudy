"""Helpers shared by the subprocess tests on Linux and Windows."""
import ctypes
import os
import socket
import threading

if os.name == 'nt':
    # Socket timeouts otherwise round up to the default 15.6 ms timer tick.
    ctypes.WinDLL('winmm').timeBeginPeriod(1)


def read_line(stream, timeout):
    """Read one line with a deadline. Windows cannot select() on a pipe."""
    result = []
    reader = threading.Thread(target=lambda: result.append(stream.readline()), daemon=True)
    reader.start()
    reader.join(timeout)
    assert result, 'timed out waiting for process output'
    return result[0]


def receive(channel, size):
    """recvfrom that reports a Windows ICMP reset as a quiet interval, as Linux does."""
    try:
        return channel.recvfrom(size)
    except ConnectionResetError:
        raise socket.timeout from None
