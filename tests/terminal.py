"""Exercise the actual native transport; no terminal emulator or third-party Python modules."""
import fcntl
import os
import pathlib
import pty
import select
import signal
import sqlite3
import struct
import subprocess
import sys
import tempfile
import termios
import time


def exercise(exe, root, env):
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)

    def size(cols, rows):
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))

    size(110, 32)
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.1)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('Session details')
        os.write(master, b'/')
        until('Commands')
        os.write(master, b'\r')  # first palette command: /demo
        until('Trace complete')
        size(45, 18)
        proc.send_signal(signal.SIGWINCH)
        os.write(master, b'/plan\r')
        until('Checklist')
        os.write(master, b'/new\r')
        until('Play the first trace')
        os.write(master, b'\x1b[200~&plan Manual plan\n&say Pasted message\x1b[201~\r')
        until('Pasted message')
        os.write(master, b'/read example.txt:2-2\r')
        until('second')
        os.write(master, b'/resume 1\r')
        until('The directory list')
        os.write(master, b'\x11')
        until('\x1b[?1049l')
        assert proc.wait(timeout=2) == 0
        assert termios.tcgetattr(slave) == initial, 'terminal flags not restored'
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def main():
    exe = sys.argv[1]
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp, 'arena')
        root.mkdir()
        (root / 'example.txt').write_text('first\nsecond\nthird\n')
        env = {**os.environ, 'TERM': 'xterm-256color', 'XDG_STATE_HOME': tmp}
        exercise(exe, root, env)
        result = subprocess.run([exe, '--root', root, '--replay', '-', '--finish', 'unknown'],
                                input=b'&read example.txt\n&end\n', capture_output=True, env=env, check=True)
        assert '§out read example.txt lines=1-3/3' in result.stdout.decode()
        dbfile, = pathlib.Path(tmp, 'colosseum').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            assert db.execute('select count(*) from sessions').fetchone() == (2,)
            assert db.execute('select sid from turns order by id desc limit 1').fetchone() == (1,)
            assert db.execute("select count(*) from events where kind='plan' and body='Manual plan'").fetchone() == (1,)
        assert sorted(p.name for p in root.iterdir()) == ['example.txt']


if __name__ == '__main__':
    main()
