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
    proc = subprocess.Popen([exe, '--root', root, '--no-motion', '--model', 'local-fixture'], stdin=slave,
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

    def escape():
        # The renderer only repaints damaged cells; the chat behind a dialog can
        # be unchanged. Wait for a new frame, not a repeated copy of its text.
        while select.select([master], [], [], .03)[0]:
            received.extend(os.read(master, 65536))
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

    try:
        until('Workspace ready.')
        assert b'Model: local-fixture' in received
        assert b'\x1b[?1003h' in received, 'terminal did not enable pointer motion'
        assert b'Conversation' not in received and b'Todo  0/0' not in received
        os.write(master, b'/')
        until('Commands')
        os.write(master, b'\r')  # first palette command: /demo
        until('Inspecting the workspace...')
        for hidden in ('example.txt', '&plan', '&thoughts', '§out', '&read .'):
            assert hidden.encode() not in received, f'{hidden} leaked into chat'
        until('Which framework should receive the webhook?')
        until('How should requests be authenticated?')
        until('Building and testing the receiver...')
        until('Verifying the live endpoint...')
        until('Webhook receiver ready')
        for marker in ('Activity  /', 'Esc close', 'Staged changes', 'Fixture project brief', '§out'):
            assert marker.encode() not in received[received.index(b'Inspecting the workspace'):], marker
        os.write(master, b'/activity\r')
        until('uvicorn')
        os.write(master, b'\x1b[6~')
        until('&bgkill apisrv')
        os.write(master, b'/activity\r')  # folding leaves the composer active
        os.write(master, b'/diff\r')
        until('+@app.post')
        assert b'PRIVATE_SENTINEL' not in received
        size(45, 18)
        proc.send_signal(signal.SIGWINCH)
        escape()
        os.write(master, b'/todo\r')
        until('Todo   4/4')
        escape()
        escape()  # return to the empty real session
        os.write(master, b'/diff\r')
        until('+first')
        until('+third')
        escape()
        os.write(master, b'/new\r')
        size(95, 28)
        proc.send_signal(signal.SIGWINCH)
        until('Workspace ready.')
        os.write(master, b'\x1b[200~&status Checking saved text\n&plan Manual plan\n&say Pasted message\x1b[201~\r')
        until('Pasted message')
        until('Checking saved text...')
        os.write(master, b'/r\t')  # complete the selected /read, including the space
        os.write(master, b'example.txt:2-2\r')
        until('1 tool,')
        os.write(master, b'\x1b[<35;4;6M')  # hover without pressing a button
        until('48;2;45;45;45m')
        click(4, 6)
        until('&read example.txt:2-2')
        until('second')
        click(4, 6)
        until('▸')
        os.write(master, b'\x1b[<0;11;3M\x1b[<32;6;3M\x1b[<0;6;3m')
        until('\x1b]52;c;UGFzdGVk\x07')  # reverse-drag just "Pasted"
        os.write(master, b'/read example.txt:3-3\r')
        until('s,')  # the renderer repaints only the changed digit and plural suffix
        click(4, 6)
        until('&read example.txt:2-2')
        until('&read example.txt:3-3')
        until('third')
        os.write(master,b'\x1b[200~&ask Pick a framework\nFastAPI | async\nFlask | sync\x1b[201~\r')
        until('Pick a framework')
        os.write(master,b'\x1b[B\r')
        until('↳')
        until('Flask')
        os.write(master, b'\x1b[200~&ask Pick checks [multi]\nLint | Style\nTests | Coverage\n&ask Destination?\nHere\nElsewhere\x1b[201~\r')
        until('Question 1 of 2')
        until('Space mark')
        os.write(master, b'12\r')
        until('Lint, Tests')
        until('Destination?')
        os.write(master, b'3/exit\r')  # slash in a custom answer is literal
        until('/exit')
        offset = len(received)
        os.write(master,b'\x1b[200~&say ### Markdown fixture\n\n```python\ndef answer():\n    return 42\n```\x1b[201~\r')
        until('Markdown fixture')
        until('42')
        assert b'38;2;246;148;255' in received[offset:], 'missing OpenCode Aura keyword color'
        assert b'```python' not in received[offset:]
        os.write(master,b'unsent draft\x1b[A\x1b[B')
        until('unsent draft')
        os.write(master,b'\x15')
        # Two soft-wrapped rows, an intentional empty line and the last text line.
        os.write(master, b'X' * 80 + b'\x1b[13;2u\nZZZ999')  # CSI-u Shift+Enter, then legacy Ctrl+J
        until('ZZZ999')
        dbfile, = pathlib.Path(env['XDG_STATE_HOME'], 'colosseum').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            assert not db.execute("SELECT 1 FROM events WHERE kind='user' AND body LIKE 'XXX%'").fetchone()
        start = len(received)
        os.write(master, b'\r')
        until('Message or /command')
        until('\x1b[?2026l')
        assert received[start:].count('▌'.encode()) == 4, 'each wrapped, blank and explicit row needs a rail'
        with sqlite3.connect(dbfile) as db:
            assert db.execute("SELECT body FROM events WHERE kind='user' AND body LIKE 'XXX%'").fetchall() == [('X' * 80 + '\n\nZZZ999',)]
        os.write(master, b'/resume 1\r')
        until('Workspace ready.')
        os.write(master, b'/sessions\r')
        until('Workspace sessions')
        os.write(master, b'\x1b[3~')
        until('Delete session #001?')
        escape()
        os.write(master, b'\x1b[A\x1b[3~')
        until('Delete session #002?')
        os.write(master, b'y')
        until('#001')
        escape()
        # /t matches /todo and /theme. Complete the second choice, then edit the
        # inserted command before executing it. Tab must not have opened a dialog.
        os.write(master, b'/t\x1b[B\t\x7fe\r')
        until('Color theme')
        until('Background')
        until('Accent')
        until('#0F0F0F')
        until('#A277FF')
        os.write(master, b'\x1b[B\r')
        until('48;2;30;30;46m')
        os.write(master, b'/theme\r')
        until('Color theme')
        os.write(master, b'\x1b[B')
        until('48;2;40;42;54m')
        escape()
        assert pathlib.Path(env['XDG_CONFIG_HOME'], 'colosseum/theme').read_text() == 'Catppuccin'
        os.write(master, b'exit\r')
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
        collect(4, b'1 tool')
        os.write(master, b'\x11')
        closing = collect(3, b'\x1b[?1049l')
        assert ('◒'.encode() in closing) == (not reduced)
        assert proc.wait(timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def drag_scrollbar(exe, root, env, cols, rows, rail, top):
    env = {**env, 'XDG_STATE_HOME': str(root.parent / f'scroll-{cols}')}
    paragraphs = ['Scrollbar fixture', 'Upper edge'] + [f'Paragraph {i}' for i in range(100)] + ['Lower edge']
    subprocess.run([exe, '--root', root, '--replay', '-'], input=('&say ' + '\n\n'.join(paragraphs)).encode(),
                   capture_output=True, env=env, check=True)
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave, stdout=slave, stderr=slave, env=env)

    def wait(marker):
        data = bytearray()
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if select.select([master], [], [], .1)[0]:
                data.extend(os.read(master, 65536))
                assert b'\x1b]52;' not in data, 'scrollbar drag copied text'
                if marker in data:
                    return
        raise AssertionError(f'Could not reach {marker!r} on column {rail}')

    def drag(start, end):
        os.write(master, f'\x1b[<0;{rail};{start}M\x1b[<32;{rail};{end}M\x1b[<0;{rail};{end}m'.encode())

    try:
        wait(b'Lower edge')
        drag(rows - 4, top)
        wait(b'Upper edge')
        drag(top, rows - 4)
        wait(b'Lower edge')
        os.write(master, b'/exit\r')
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
        (root / 'README.md').write_text('# Fixture project brief\n')
        (root / '.env').write_text('PRIVATE_SENTINEL\n')
        subprocess.run(['git', 'init', '-q', root], check=True)
        subprocess.run(['git', '-C', root, 'add', '-f', 'example.txt', '.env'], check=True)
        env = {**os.environ, 'TERM': 'xterm-256color', 'XDG_STATE_HOME': tmp, 'XDG_CONFIG_HOME': tmp}
        env.pop('COLOSSEUM_REDUCED_MOTION', None)
        env.pop('WAYLAND_DISPLAY', None)
        env.pop('WAYLAND_SOCKET', None)
        env.pop('DISPLAY', None)  # exercise the terminal clipboard fallback
        exercise(exe, root, env)
        result = subprocess.run([exe, '--root', root, '--replay', '-', '--finish', 'unknown'],
                                input=b'&read example.txt\n&end\n', capture_output=True, env=env, check=True)
        assert result.stdout == b'- 1 read\n'
        verbose = subprocess.run([exe, '--root', root, '--replay', '-', '--verbose', '--memory'],
                                 input=b'&read example.txt', capture_output=True, env=env, check=True)
        assert '§out read example.txt lines=1-3/3' in verbose.stdout.decode()
        dbfile, = pathlib.Path(tmp, 'colosseum').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            assert db.execute('select count(*) from sessions').fetchone() == (1,)
            assert db.execute('select count(*) from turns').fetchone() == (1,), 'sample leaked into journal'
            assert db.execute('select sid from turns order by id desc limit 1').fetchone() == (1,)
            assert db.execute("select count(*) from events where kind='plan' and body='Manual plan'").fetchone() == (0,)
        assert sorted(p.name for p in root.iterdir()) == ['.env', '.git', 'README.md', 'example.txt']
        for reduced in (False, True):
            spinner(exe, root, env, reduced)
        drag_scrollbar(exe, root, env, 200, 52, 165, 3)  # flush with the sidebar
        drag_scrollbar(exe, root, env, 58, 24, 57, 6)  # compact sidebar above chat


if __name__ == '__main__':
    main()
