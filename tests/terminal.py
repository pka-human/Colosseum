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
    received = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.1)[0]:
                chunk = os.read(master, 65536)
                received.extend(chunk)
                pending.extend(chunk)
        del pending[:pending.index(marker) + len(marker)]

    def click(column, row):
        os.write(master, f'\x1b[<0;{column};{row}M\x1b[<0;{column};{row}m'.encode())

    try:
        until('Workspace ready.')
        os.write(master, b'/')
        until('Commands')
        os.write(master, b'\r')  # first palette command: /demo
        until('The directory listing is ready.')
        for hidden in ('example.txt', '&plan', '&thoughts', '§out', '&read .'):
            assert hidden.encode() not in received, f'{hidden} leaked into chat'
        click(4, 7)  # the demo's read summary, between the two replies
        until('&read .')
        until('example.txt')
        click(18, 3)
        until('+second')
        assert b'PRIVATE_SENTINEL' not in received
        size(45, 18)
        proc.send_signal(signal.SIGWINCH)
        os.write(master, b'/todo\r')
        until('2/2')
        os.write(master, b'/new\r')
        until('Play a local trace')
        os.write(master, b'\x1b[200~&plan Manual plan\n&say Pasted message\x1b[201~\r')
        until('Pasted message')
        os.write(master, b'/read example.txt:2-2\r')
        until('1 read')
        os.write(master, b'/activity\r')
        until('&read example.txt:2-2')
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


def spinner(exe, root, env, reduced):
    """Hold the turn's actual write transaction long enough to observe the status frames."""
    state = pathlib.Path(env['XDG_STATE_HOME'], f'spinner-{reduced}')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    subprocess.run([exe, '--root', root, '--replay', '-'], input=b'&say Ready', env=env,
                   capture_output=True, check=True)
    dbfile, = (state / 'colosseum').glob('*.sqlite3')
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 18, 45, 0, 0))
    args = [exe, '--root', root] + (['--no-motion'] if reduced else [])
    proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave, env=env)

    def collect(seconds, marker=None):
        data = bytearray()
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if select.select([master], [], [], max(0, deadline - time.monotonic()))[0]:
                data.extend(os.read(master, 65536))
                if marker and marker in data:
                    return data
        assert not marker, f'missing {marker!r}'
        return data

    try:
        collect(4, b'Ready')
        with sqlite3.connect(dbfile) as db:
            db.execute('BEGIN IMMEDIATE')
            os.write(master, b'\x1b[200~&status Inspecting fixture\n&read example.txt\x1b[201~\r')
            frames = collect(2, b'Inspecting fixture...') + collect(.65)
        glyphs = {ch for ch in '⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏' if ch.encode() in frames}
        assert (glyphs == {'⠋'} if reduced else len(glyphs) >= 4), glyphs
        collect(4, b'1 read')
        os.write(master, b'\x11')
        assert proc.wait(timeout=3) == 0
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
        (root / '.env').write_text('PRIVATE_SENTINEL\n')
        subprocess.run(['git', 'init', '-q', root], check=True)
        subprocess.run(['git', '-C', root, 'add', '-f', 'example.txt', '.env'], check=True)
        env = {**os.environ, 'TERM': 'xterm-256color', 'XDG_STATE_HOME': tmp}
        env.pop('COLOSSEUM_REDUCED_MOTION', None)
        exercise(exe, root, env)
        result = subprocess.run([exe, '--root', root, '--replay', '-', '--finish', 'unknown'],
                                input=b'&read example.txt\n&end\n', capture_output=True, env=env, check=True)
        assert result.stdout == b'- 1 read\n'
        verbose = subprocess.run([exe, '--root', root, '--replay', '-', '--verbose', '--memory'],
                                 input=b'&read example.txt', capture_output=True, env=env, check=True)
        assert '§out read example.txt lines=1-3/3' in verbose.stdout.decode()
        dbfile, = pathlib.Path(tmp, 'colosseum').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            assert db.execute('select count(*) from sessions').fetchone() == (2,)
            assert db.execute('select sid from turns order by id desc limit 1').fetchone() == (1,)
            assert db.execute("select count(*) from events where kind='plan' and body='Manual plan'").fetchone() == (1,)
        assert sorted(p.name for p in root.iterdir()) == ['.env', '.git', 'example.txt']
        for reduced in (False, True):
            spinner(exe, root, env, reduced)


if __name__ == '__main__':
    main()
