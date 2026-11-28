"""Paste twice from a separate X11 client after the write operation has finished.

CTest runs this on a private Xvfb display, never the user's desktop clipboard.
"""
import fcntl
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time

try:
    import tkinter
except ImportError:
    sys.exit(77)


def wait_for(fd, marker):
    output = bytearray()
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        if select.select([fd], [], [], .05)[0]:
            output.extend(os.read(fd, 65536))
            if marker in output:
                return
    raise AssertionError(f'Missing {marker!r}: {output[-350:]!r}')


with tempfile.TemporaryDirectory() as root:
    env = {**os.environ, 'TERM': 'xterm-256color', 'XDG_CONFIG_HOME': root}
    env.pop('WAYLAND_DISPLAY', None)
    env.pop('WAYLAND_SOCKET', None)
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 28, 95, 0, 0))
    app = subprocess.Popen([sys.argv[1], '--root', root, '--memory', '--no-motion'],
                           stdin=slave, stdout=slave, stderr=slave, env=env)
    try:
        wait_for(master, b'Workspace ready.')
        os.write(master, b'Paste this selection\r')
        wait_for(master, b'Paste this selection')
        os.write(master, b'\x1b[<0;6;3M\x1b[<32;10;3M\x1b[<0;10;3m')
        wait_for(master, b'Copied to desktop clipboard')
        reader = tkinter.Tk()
        reader.withdraw()
        for _ in range(2):
            assert reader.clipboard_get() == 'Paste'
        reader.destroy()
        os.write(master, b'\x11')
        assert app.wait(timeout=3) == 0
    finally:
        if app.poll() is None:
            app.kill()
            app.wait()
        os.close(master)
        os.close(slave)
