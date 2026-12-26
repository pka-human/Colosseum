"""Exercise the actual native transport; no terminal emulator or third-party Python modules."""
import codecs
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
import unicodedata
import zlib


class ScreenTracker:
    """Minimal zero-dependency ANSI screen buffer for asserting OpenTUI cell-diff output."""

    def __init__(self, rows, cols):
        self.rows = rows
        self.cols = cols
        self.grid = [[' '] * cols for _ in range(rows)]
        self.r = 0
        self.c = 0
        self._dec = codecs.getincrementaldecoder('utf-8')('replace')
        self._esc = ''

    def _clear(self):
        for r in range(self.rows):
            self.grid[r] = [' '] * self.cols

    @staticmethod
    def _parse_params(raw):
        clean = raw.lstrip('?><=')
        if not clean:
            return []
        out = []
        for part in clean.split(';'):
            try:
                out.append(int(part) if part else 0)
            except ValueError:
                out.append(0)
        return out

    def feed(self, data):
        s = self._esc + self._dec.decode(data, False)
        self._esc = ''
        n = len(s)
        i = 0
        while i < n:
            ch = s[i]
            if ch == '\x1b':
                if i + 1 >= n:
                    self._esc = s[i:]
                    break
                nxt = s[i + 1]
                if nxt == '[':
                    j = i + 2
                    while j < n and not (0x40 <= ord(s[j]) <= 0x7e):
                        j += 1
                    if j >= n:
                        self._esc = s[i:]
                        break
                    raw = s[i + 2:j]
                    cmd = s[j]
                    nums = self._parse_params(raw)
                    if cmd in ('H', 'f'):
                        row = (nums[0] if nums and nums[0] > 0 else 1) - 1
                        col = (nums[1] if len(nums) > 1 and nums[1] > 0 else 1) - 1
                        self.r = max(0, min(self.rows - 1, row))
                        self.c = max(0, min(self.cols - 1, col))
                    elif cmd == 'A':
                        self.r = max(0, self.r - (nums[0] if nums and nums[0] > 0 else 1))
                    elif cmd == 'B':
                        self.r = min(self.rows - 1, self.r + (nums[0] if nums and nums[0] > 0 else 1))
                    elif cmd == 'C':
                        self.c = min(self.cols - 1, self.c + (nums[0] if nums and nums[0] > 0 else 1))
                    elif cmd == 'D':
                        self.c = max(0, self.c - (nums[0] if nums and nums[0] > 0 else 1))
                    elif cmd == 'G':
                        col = (nums[0] if nums and nums[0] > 0 else 1) - 1
                        self.c = max(0, min(self.cols - 1, col))
                    elif cmd == 'd':
                        row = (nums[0] if nums and nums[0] > 0 else 1) - 1
                        self.r = max(0, min(self.rows - 1, row))
                    elif cmd == 'J':
                        mode = nums[0] if nums else 0
                        if mode in (2, 3):
                            self._clear()
                        elif mode == 0:
                            for cc in range(self.c, self.cols):
                                self.grid[self.r][cc] = ' '
                            for rr in range(self.r + 1, self.rows):
                                self.grid[rr] = [' '] * self.cols
                        elif mode == 1:
                            for rr in range(0, self.r):
                                self.grid[rr] = [' '] * self.cols
                            for cc in range(0, min(self.c + 1, self.cols)):
                                self.grid[self.r][cc] = ' '
                    elif cmd == 'K':
                        mode = nums[0] if nums else 0
                        if mode == 2:
                            self.grid[self.r] = [' '] * self.cols
                        elif mode == 0:
                            for cc in range(self.c, self.cols):
                                self.grid[self.r][cc] = ' '
                        elif mode == 1:
                            for cc in range(0, min(self.c + 1, self.cols)):
                                self.grid[self.r][cc] = ' '
                    elif cmd == 'X':
                        cnt = nums[0] if nums and nums[0] > 0 else 1
                        for cc in range(self.c, min(self.cols, self.c + cnt)):
                            self.grid[self.r][cc] = ' '
                    elif raw.startswith('?') and cmd in ('h', 'l') and any(p in (47, 1049) for p in nums):
                        self._clear()
                        self.r = 0
                        self.c = 0
                    i = j + 1
                elif nxt == ']':
                    bel = s.find('\x07', i + 2)
                    st = s.find('\x1b\\', i + 2)
                    if bel == -1 and st == -1:
                        self._esc = s[i:]
                        break
                    if bel != -1 and (st == -1 or bel < st):
                        i = bel + 1
                    else:
                        i = st + 2
                elif nxt in ('_', 'P', '^'):
                    st = s.find('\x1b\\', i + 2)
                    if st == -1:
                        self._esc = s[i:]
                        break
                    i = st + 2
                elif nxt in ('(', ')', '*', '+'):
                    if i + 2 >= n:
                        self._esc = s[i:]
                        break
                    i += 3
                else:
                    i += 2
            elif ch == '\r':
                self.c = 0
                i += 1
            elif ch == '\n':
                self.r = min(self.rows - 1, self.r + 1)
                i += 1
            elif ch == '\b':
                self.c = max(0, self.c - 1)
                i += 1
            elif ord(ch) < 0x20 or ord(ch) == 0x7f:
                i += 1
            else:
                if not unicodedata.combining(ch):
                    w = 2 if unicodedata.east_asian_width(ch) in ('W', 'F') else 1
                    if 0 <= self.r < self.rows and 0 <= self.c < self.cols:
                        self.grid[self.r][self.c] = ch
                        if w == 2 and self.c + 1 < self.cols:
                            self.grid[self.r][self.c + 1] = ''
                        self.c = min(self.cols, self.c + w)
                i += 1

    def text(self):
        return '\n'.join(''.join(row) for row in self.grid)

    def summary(self):
        lines = []
        for idx, row in enumerate(self.grid):
            line = ''.join(row).rstrip()
            if line:
                lines.append(f'{idx + 1}: {line}')
        return '\n'.join(lines)


def wait_exit(proc, master, timeout=4):
    """Drain PTY output while waiting for exit so macOS's small 1 KiB PTY buffer never deadlocks."""
    stop = time.monotonic() + timeout
    while proc.poll() is None and time.monotonic() < stop:
        if select.select([master], [], [], 0.05)[0]:
            try:
                if not os.read(master, 65536):
                    break
            except OSError:
                break
    return proc.wait(timeout=max(0.5, stop - time.monotonic()))


def exercise(exe, root, env):
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)

    def size(cols, rows):
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))

    size(112, 32)
    # --no-auto-title: the exercise connects a provider with an unreachable URL; a background
    # title request would keep shutting down waiting for its network timeout on exit.
    proc = subprocess.Popen([exe, '--root', root, '--no-motion', '--no-auto-title'], stdin=slave,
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
        if b'\x1b[?2026l' not in pending:
            while select.select([master], [], [], .05)[0]:
                chunk = os.read(master, 65536)
                received.extend(chunk)
                pending.extend(chunk)
                if b'\x1b[?2026l' in pending:
                    break
        while select.select([master], [], [], .04)[0]:
            received.extend(os.read(master, 65536))
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

    try:
        until('Welcome aboard, Captain!')
        until('/help')
        assert b'/providers' in received
        assert b'/connect' in received
        assert b'/model' in received
        assert b'/effort' in received
        assert b'/demo' not in received, '/demo should be removed'
        assert b'/gladius' not in received, '/gladius should be hidden when not installed'
        assert b'\x1b[?1003h' in received, 'terminal did not enable pointer motion'
        assert b'Conversation' not in received and b'Todo  0/0' not in received
        # Dragging across non-selectable welcome screen / header chrome must NOT copy anything.
        off_chrome = len(received)
        os.write(master, b'\x1b[<0;2;1M\x1b[<32;20;1M\x1b[<0;20;1m')
        os.write(master, b'\x1b[<0;10;12M\x1b[<32;30;12M\x1b[<0;30;12m')
        time.sleep(0.08)
        while select.select([master], [], [], 0.02)[0]:
            received.extend(os.read(master, 65536))
        assert b'\x1b]52;' not in received[off_chrome:], 'non-selectable UI chrome was copied'

        # 1. Test /connect modal (Name -> Base URL -> API Key -> Save opens /model)
        os.write(master, b'/connect\r')
        until('Add provider')
        os.write(master, b'TestProv\t')
        os.write(master, b'https://example.invalid/v1\t')
        os.write(master, b'sk-local-test\r')
        until('Models')
        os.write(master, b'test-model:v1\r')
        until('Model set to test-model:v1')
        escape()  # dismiss notice
        cfg_text = pathlib.Path(env['XDG_CONFIG_HOME'], 'colosseum/config.ini').read_text()
        assert 'https://example.invalid/v1' in cfg_text
        assert 'test-model:v1' in cfg_text

        # 2. Test /providers modal: add a second provider and switch between them
        os.write(master, b'/providers\r')
        until('Providers')
        until('TestProv')
        os.write(master, b'a')  # add new provider
        until('Add provider')
        os.write(master, b'SecondProv\thttp://localhost:11434/v1\r')
        until('Models')
        os.write(master, b'llama3\r')
        until('Model set to llama3')
        escape()
        os.write(master, b'/providers\r')
        until('SecondProv')
        # Clicking outside the modal box (top-left corner) closes it cleanly
        click(2, 2)
        until('\x1b[?2026l')

        # 3. Test /effort modal and persistence
        os.write(master, b'/effort\r')
        until('Reasoning effort')
        os.write(master, b'\x1b[B\x1b[B\r')  # low -> high
        until('Reasoning effort: high')
        escape()
        assert 'effort=high' in pathlib.Path(env['XDG_CONFIG_HOME'], 'colosseum/config.ini').read_text()

        # 4. Test /model direct switch & /status notice
        os.write(master, b'/model custom-flash\r')
        until('Model set to custom-flash')
        escape()
        os.write(master, b'/status\r')
        until('Session status')
        until('custom-flash')
        escape()

        # 5. Test /diff on workspace: compact file list first, then the per-file patch view.
        # (Differential rendering can split long paths, so match the short +N stats instead.)
        os.write(master, b'/diff\r')
        until('Workspace changes')
        until('Click/Enter file')  # file list finished loading
        os.write(master, b'\r')  # open the first (only) changed file
        until('Diff · ')
        until('1 + │')
        until('first')
        until('3 + │')
        until('third')
        assert b'PRIVATE_SENTINEL' not in received
        escape()  # back to the file list
        escape()  # close the diff modal

        # Remove saved config so subsequent offline tests stay local
        pathlib.Path(env['XDG_CONFIG_HOME'], 'colosseum/config.ini').unlink()
        os.write(master, b'/providers\r')
        until('SecondProv')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'dy')  # delete SecondProv
        until('TestProv')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'dy')  # delete TestProv
        until('Add new provider')
        until('\x1b[?2026l')
        escape()

        # 6. Test @file mention autocomplete & large paste collapsing
        os.write(master, b'/new\r')
        size(95, 28)
        proc.send_signal(signal.SIGWINCH)
        until('Welcome aboard, Captain!')
        os.write(master, b'@exam')
        until('Workspace files')
        until('example.txt')
        os.write(master, b'\t')
        until('ple.txt')
        os.write(master, b'\x15')  # Ctrl+U clear
        os.write(master, b'\x1b[200~line1\nline2\nline3\nline4\nline5\x1b[201~')
        until('[Pasted ~5 lines]')
        os.write(master, b'\x15')

        # 7. Protocol turn, activity expand/collapse, smart content-only drag-to-copy
        os.write(master, b'\x1b[200~&status Checking saved text\n&plan Manual plan\n&say Pasted message\x1b[201~\r')
        until('Pasted message')
        until('Checking saved text...')
        os.write(master, b'/rea\t')
        os.write(master, b'example.txt:2-2\r')
        until('tool,')
        os.write(master, b'\x1b[<35;4;6M')
        until('48;2;44;44;44m')
        click(4, 6)
        until('&read example.txt:2-2')
        until('second')
        click(4, 6)
        until('▸')
        # Drag on selectable &say content copies "Pasted" cleanly
        os.write(master, b'\x1b[<0;11;3M\x1b[<32;6;3M\x1b[<0;6;3m')
        until('\x1b]52;c;UGFzdGVk\x07')
        # Test /copy and /rename and /export
        os.write(master, b'/copy\r')
        until('Copied last assistant reply')
        escape()
        os.write(master, b'/rename My Arena\r')
        until('Renamed session to: My Arena')
        escape()
        os.write(master, b'/export\r')
        until('Exported transcript')
        assert (root / '.colosseum/sketchpad/session-002.md').exists()
        escape()

        os.write(master, b'/read example.txt:3-3\r')
        until('s,')
        click(4, 6)
        until('&read example.txt:2-2')
        until('&read example.txt:3-3')
        until('third')
        os.write(master, b'\x1b[200~&ask Pick a framework\nFastAPI | async\nFlask | sync\x1b[201~\r')
        until('Pick a framework')
        os.write(master, b'\x1b[B\r')
        until('↳')
        until('Flask')
        os.write(master, b'\x1b[200~&ask Pick checks [multi]\nLint | Style\nTests | Coverage\n&ask Destination?\nHere\nElsewhere\x1b[201~\r')
        until('Question 1 of 2')
        until('Space mark')
        os.write(master, b'12\r')
        until('Lint, Tests')
        until('Destination?')
        os.write(master, b'3/exit\r')
        until('/exit')
        offset = len(received)
        os.write(master, b'\x1b[200~&say ### Markdown fixture\n\n```python\ndef answer():\n    return 42\n```\x1b[201~\r')
        until('Markdown fixture')
        until('42')
        assert b'38;2;160;160;160' in received[offset:], 'missing Vesper keyword color'
        assert b'```python' not in received[offset:]
        os.write(master, b'unsent draft\x1b[A\x1b[B')
        until('unsent draft')
        os.write(master, b'\x15')
        os.write(master, b'/resume 1\r')
        until('Welcome aboard, Captain!')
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
        os.write(master, b'/theme\r')
        until('Color theme')
        until('Background')
        until('Accent')
        until('#101010')
        until('#FFC799')
        os.write(master, b'\x1b[B\r')
        until('48;2;13;17;23m')
        os.write(master, b'/theme\r')
        until('Color theme')
        os.write(master, b'\x1b[B')
        until('48;2;253;246;227m')
        escape()
        assert pathlib.Path(env['XDG_CONFIG_HOME'], 'colosseum/theme').read_text() == 'GitHub Dark'
        os.write(master, b'exit\r')
        until('\x1b[?1049l')
        assert proc.wait(timeout=10) == 0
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
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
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
            # Queue a follow-up message while the active turn is still running!
            os.write(master, b'Queued follow-up\r')
            collect(2, b'Queued: Queued follow-up')
        glyphs = {ch for ch in '⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏' if ch.encode() in frames}
        assert (glyphs == {'⠋'} if reduced else len(glyphs) >= 4), glyphs
        # Once the turn finishes, the queued message auto-dispatches and opens Connect when offline!
        dispatched = collect(4, b'Add provider')
        # Close Add provider modal, verify the finished tool summary is visible, clear restored draft, then /undo.
        os.write(master, b'\x1b')
        after = dispatched + collect(0.3)
        if b'1 tool' not in after:
            after += collect(2, b'1 tool')
        assert b'1 tool' in after
        os.write(master, b'\x15')
        collect(0.15)
        os.write(master, b'/undo\r')
        collect(4, b'Undid 1 turn')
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
        drag(rows - 1 if cols >= 100 else rows - 4, top)
        wait(b'Upper edge')
        drag(top, rows - 1 if cols >= 100 else rows - 4)
        wait(b'Lower edge')
        os.write(master, b'/exit\r')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def animated_modals(exe, root, env):
    """Exercise all modals with 60fps animations enabled (no --no-motion)."""
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 26, 96, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--memory'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('Welcome aboard, Captain!')
        for cmd, marker in (
            ('/providers\r', 'Providers'),
            ('/connect\r', 'Add provider'),
            ('/model\r', 'Models'),
            ('/models\r', 'Models'),
            ('/effort\r', 'Reasoning effort'),
            ('/theme\r', 'Color theme'),
            ('/sessions\r', 'Workspace sessions'),
            ('/plan\r', 'Plan'),
            ('/todo\r', 'Todo'),
            ('/diff\r', 'Workspace changes'),
            ('/help\r', 'Help · Controls'),
        ):
            os.write(master, cmd.encode())
            until(marker)
            end_anim = time.monotonic() + 0.28
            while time.monotonic() < end_anim:
                if select.select([master], [], [], 0.02)[0]:
                    pending.extend(os.read(master, 65536))
            pending.clear()
            os.write(master, b'\x1b')
            until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'/clear\r')
        until('2')  # /clear alias for /new increments session number
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=4) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def _make_png(width, height):
    """Build a tiny valid RGB PNG (gradient checkerboard) with stdlib only."""
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xffffffff
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', crc)
    ihdr = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw.extend((40 + (x * 6) % 200, 120 + (y * 5) % 120, 220))
    return (b'\x89PNG\r\n\x1a\n' +
            chunk(b'IHDR', ihdr) +
            chunk(b'IDAT', zlib.compress(bytes(raw))) +
            chunk(b'IEND', b''))


def expand_write(exe, root, env):
    """Verify &write inside an expanded status shows line numbers when clicked."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'expand-write')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    subprocess.run([exe, '--root', root, '--replay', '-'], input=b'&say Start', env=env,
                   capture_output=True, check=True)
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
    raw_turn = (
        '&status Writing demo\n&write demo.c\n'
        'int MAGIC_WRITE_BODY = 777;\n\nreturn 0;\n&end\n'
    )
    with sqlite3.connect(dbfile) as db:
        cur = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                         (raw_turn.encode(),))
        tid = cur.lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'status','Writing demo')", (tid,))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out','write demo.c: created, 3 lines')",
                   (tid,))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,1000,250000,250000)",
                   (tid,))
        db.commit()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 96, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('Writing demo...')
        os.write(master, b'/activity\r')
        until('&write demo.c')
        until('click to expand')
        assert b'MAGIC_WRITE_BODY' not in pending
        # Click the &write demo.c header row (row 6=status, row 7=&write)
        os.write(master, b'\x1b[<0;12;7M\x1b[<0;12;7m')
        until('1 │')
        until('MAGIC_WRITE_BODY')
        until('2 │')
        until('3 │')
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def expand_look_image(exe, root, env):
    """Verify &look expands to a native OpenTUI terminal image preview and evicts on collapse/modal."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'expand-look')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    img_path = pathlib.Path(root) / 'demo_shot.png'
    img_path.write_bytes(_make_png(32, 24))
    subprocess.run([exe, '--root', root, '--replay', '-'], input=b'&say Start', env=env,
                   capture_output=True, check=True)
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
    raw_turn = '&status Reviewing shot\n&look demo_shot.png\n&end\n'
    with sqlite3.connect(dbfile) as db:
        cur = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                         (raw_turn.encode(),))
        tid = cur.lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'status','Reviewing shot')", (tid,))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out','look demo_shot.png: attached')",
                   (tid,))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,1000,150000,150000)",
                   (tid,))
        db.commit()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 30, 100, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('Reviewing shot...')
        os.write(master, b'/activity\r')
        until('&look demo_shot.png')
        until('1 image · click to preview')
        # Click &look header (row 7) to decode & render thumbnail
        pending.clear()
        os.write(master, b'\x1b[<0;12;7M\x1b[<0;12;7m')
        until('click to hide')
        # Confirm OpenTUI actually rendered image cells (half-blocks or Kitty/Sixel graphics)
        rendered = bytes(pending)
        until('demo_shot.png  (click &look header to hide)')
        rendered += bytes(pending)
        assert (b'\xe2\x96\x80' in rendered or b'\xe2\x96\x84' in rendered or
                b'\x1b_G' in rendered or b'\x1bPq' in rendered), (
            f'expected rendered image graphics/half-blocks in PTY stream, got tail={rendered[-300:]!r}'
        )
        # Open a modal while image is expanded (must evict image cleanly without error), then close
        os.write(master, b'/theme\r')
        until('Color theme')
        os.write(master, b'\x1b')
        until('click to hide')
        # Click &look header again to collapse and evict image from cache
        # (OpenTUI diffs cells, so only the changed suffix 'preview)' is redrawn!)
        os.write(master, b'\x1b[<0;12;7M\x1b[<0;12;7m')
        until('preview)')
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)
        img_path.unlink(missing_ok=True)


def scroll_lock_and_bottom(exe, root, env):
    """Verify reading earlier messages preserves scroll during turn completion + ↓ Bottom & ↓/End."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'scroll-lock')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    lines = ['QWERTYU_TOP_01'] + [f'Middle row {i:02d}' for i in range(2, 25)] + ['ZXCVBNM_BOTTOM_25']
    script = '&say\n' + '\n\n'.join(lines) + '\n&end\n'
    subprocess.run([exe, '--root', root, '--replay', '-'], input=script.encode(), env=env,
                   capture_output=True, check=True)
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 96, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text, timeout=4.0):
        marker = text.encode()
        stop = time.monotonic() + timeout
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    def drain_for(sec):
        buf = bytearray()
        stop = time.monotonic() + sec
        while time.monotonic() < stop:
            if select.select([master], [], [], 0.03)[0]:
                chunk = os.read(master, 65536)
                buf.extend(chunk)
                pending.extend(chunk)
        return bytes(buf)

    try:
        until('ZXCVBNM_BOTTOM_25')
        # PageUp twice -> scrolled up, ↓ Bottom pill appears
        os.write(master, b'\x1b[5~\x1b[5~')
        until('↓ Bottom')
        # Press Down arrow -> jumps cleanly back to bottom
        os.write(master, b'\x1b[B')
        until('ZXCVBNM_BOTTOM_25')
        # PageUp again -> click the floating ↓ Bottom button (bottom-right of chat area: col ~54, row 20)
        os.write(master, b'\x1b[5~\x1b[5~')
        until('↓ Bottom')
        os.write(master, b'\x1b[<0;55;20M\x1b[<0;55;20m')
        until('ZXCVBNM_BOTTOM_25')
        # Start a local turn paused behind SQLite lock, scroll UP while it runs, then let it finish!
        dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            db.execute('BEGIN IMMEDIATE')
            os.write(master, b'\x1b[200~&status Sleeping\n&say AFTER_SCROLL_DONE\n&end\x1b[201~\r')
            until('Running…')
            os.write(master, b'\x1b[5~\x1b[5~\x1b[5~')
            until('QWERTYU_TOP_01')
            until('↓ New output')
        # Turn now finishes while user is scrolled up — must NOT yank scroll to bottom!
        pending.clear()
        stop = time.monotonic() + 3.0
        while b'/ commands' not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'expected idle footer after turn finished, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        assert b'AFTER_SCROLL_DONE' not in pending, 'scroll was yanked back to bottom when turn finished!'
        assert b'Bo' in pending and b'tom' in pending, 'expected ↓ Bottom pill after turn finished'
        # Press End -> jumps straight to bottom and reveals AFTER_SCROLL_DONE!
        pending.clear()
        os.write(master, b'\x1b[F')
        until('AFTER_SCROLL_DONE')
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def thoughts_and_pasted_yellow(exe, root, env):
    """Verify /thinking toggle, full un-truncated Thinking + fold toggle, and yellow [Pasted ~N lines] chip."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'thoughts-paste')
    cfg = pathlib.Path(env['XDG_CONFIG_HOME'], 'thoughts-paste-cfg')
    env = {**env, 'XDG_STATE_HOME': str(state), 'XDG_CONFIG_HOME': str(cfg)}
    subprocess.run([exe, '--root', root, '--replay', '-'], input=b'&say Hello', env=env,
                   capture_output=True, check=True)
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
    long_ru = ('Проверяю архитектуру игры и вёрстку кнопок. ' * 16).strip() + ' ФИНАЛ_МЫСЛЕЙ_ОК'
    with sqlite3.connect(dbfile) as db:
        cur = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                         (b'&say Done\n&end\n',))
        tid = cur.lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'reasoning',?)", (tid, long_ru))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'say','Final answer')", (tid,))
        db.commit()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 34, 108, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('thoughts:hidden')
        until('Final answer')
        assert 'Проверяю архитектуру'.encode() not in pending
        # Toggle via /thinking -> full thought text renders WITHOUT truncation!
        os.write(master, b'/thinking\r')
        until('thoughts:on')
        until('click to fold')
        until('Проверяю архитектуру')
        until('ФИНАЛ_МЫСЛЕЙ_ОК')
        assert b'\xef\xbf\xbd' not in pending  # no broken UTF-8 replacement char
        # Close notice cleanly (wait for end-of-frame so \x1b never races an in-flight frame!)
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')
        os.write(master, b'/thinking\r')
        until('Thoughts display hidden')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')
        # Bracketed paste of 5 lines -> yellow [Pasted ~5 lines] chip
        pending.clear()
        os.write(master, b'\x1b[200~one\ntwo\nthree\nfour\nfive\x1b[201~')
        stop = time.monotonic() + 4
        while b'[Pasted ~5 lines]' not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing [Pasted ~5 lines], tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        # Confirm yellow RGB ANSI foreground (0xF5C542 -> 245;197;66) was emitted for the chip!
        assert b'38;2;245;197;66' in pending, f'missing yellow ANSI color in {pending[-300:]!r}'
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def expand_read(exe, root, env):
    """Verify &read inside an expanded status folds/unfolds cleanly (long starts folded, short expanded)."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'expand-read')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    long_file = pathlib.Path(root) / 'long_read.txt'
    long_file.write_text('\n'.join(f'LINE_{i:02d}' for i in range(1, 21)) + '\n')
    short_file = pathlib.Path(root) / 'short_read.txt'
    short_file.write_text('SHORT_ONE\nSHORT_TWO\n')
    subprocess.run([exe, '--root', root, '--replay', '-'], input=b'&say Ready', env=env,
                   capture_output=True, check=True)
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
    long_body = 'read long_read.txt lines=1-20/20\n' + '\n'.join(f'{i}\tLINE_{i:02d}' for i in range(1, 21))
    short_body = 'read short_read.txt lines=1-2/2\n1\tSHORT_ONE\n2\tSHORT_TWO'
    with sqlite3.connect(dbfile) as db:
        t1 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                        (b'&status Reading long\n&read long_read.txt\n&end\n',)).lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'status','Reading long')", (t1,))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out',?)", (t1, long_body))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,1000,120000,120000)", (t1,))
        t2 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                        (b'&status Reading short\n&read short_read.txt\n&end\n',)).lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'status','Reading short')", (t2,))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out',?)", (t2, short_body))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,2000,100000,100000)", (t2,))
        db.commit()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 36, 108, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    import re
    seen = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                chunk = os.read(master, 65536)
                pending.extend(chunk)
                seen.extend(chunk)
        idx = pending.index(marker)
        prefix = bytes(seen[-len(pending) + idx - 512 : -len(pending) + idx] if len(pending) <= len(seen) else pending[:idx])
        del pending[:idx + len(marker)]
        pos = re.findall(rb'\x1b\[(\d+);\d+H', prefix)
        return int(pos[-1]) if pos else None

    try:
        long_row = until('Reading long...')
        short_row = until('Reading short...')
        assert long_row is not None and short_row is not None
        # 1. Expand latest status ("Reading short..."), which has a 2-line &read -> starts expanded!
        os.write(master, b'/activity\r')
        short_cmd_row = until('&read short_read.txt')
        until('click to fold')
        until('SHORT_TWO')
        assert short_cmd_row is not None
        # Click &read short_read.txt header to fold it, then click again to expand it!
        pending.clear()
        os.write(master, f'\x1b[<0;12;{short_cmd_row}M\x1b[<0;12;{short_cmd_row}m'.encode())
        until('expand)')
        pending.clear()
        os.write(master, f'\x1b[<0;12;{short_cmd_row}M\x1b[<0;12;{short_cmd_row}m'.encode())
        until('fold)')
        until('SHORT_TWO')
        # Collapse Reading short via /activity, then click Reading long header to check folded 20-line &read!
        pending.clear()
        os.write(master, b'/activity\r')
        until('▸')
        pending.clear()
        os.write(master, f'\x1b[<0;10;{long_row}M\x1b[<0;10;{long_row}m'.encode())
        long_cmd_row = until('&read long_read.txt')
        until('click to expand')
        assert long_cmd_row is not None
        assert b'LINE_20' not in pending
        # Click &read long_read.txt header to expand all 20 lines!
        pending.clear()
        os.write(master, f'\x1b[<0;12;{long_cmd_row}M\x1b[<0;12;{long_cmd_row}m'.encode())
        until('fold)')
        until('LINE_01')
        until('LINE_20')
        # Click &read long_read.txt header again to fold back!
        pending.clear()
        os.write(master, f'\x1b[<0;12;{long_cmd_row}M\x1b[<0;12;{long_cmd_row}m'.encode())
        until('expand)')
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)
        long_file.unlink(missing_ok=True)
        short_file.unlink(missing_ok=True)


def editing_and_ctrl_keys(exe, root, env):
    """Verify Ctrl+Backspace (Kitty + 0x08), Ctrl+Delete, Ctrl+C clear (no exit), and plain Ctrl+V."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'ctrl-keys')
    bin_dir = pathlib.Path(env['XDG_STATE_HOME'], 'mock-bin')
    bin_dir.mkdir(parents=True, exist_ok=True)
    mock_paste = bin_dir / 'wl-paste'
    mock_paste.write_text('#!/bin/sh\nprintf "%s" "PASTED_VIA_CTRL_V"\n')
    mock_paste.chmod(0o755)
    env = {
        **env,
        'XDG_STATE_HOME': str(state),
        'PATH': f'{bin_dir}:{env.get("PATH", "")}',
    }
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 96, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion', '--memory'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('Welcome aboard, Captain!')
        # 1. Type words and delete backward with Kitty Ctrl+Backspace (\x1b[127;5u) and legacy 0x08
        os.write(master, b'&say alpha beta gamma')
        until('alpha beta gamma')
        os.write(master, b'\x1b[127;5u')
        os.write(master, b'\x08')  # legacy Ctrl+Backspace (0x08) -> deletes 'beta '
        os.write(master, b'END')
        until('END')
        # Send local &say message so exact resulting text appears cleanly in chat offline!
        os.write(master, b'\r')
        until('alpha END')
        until('\x1b[?2026l')

        # 2. Ctrl+Delete (\x1b[3;5~) deletes word forward
        os.write(master, b'first second')
        until('first second')
        os.write(master, b'\x01')  # Ctrl+A -> start of line
        os.write(master, b'\x1b[3;5~')  # Ctrl+Delete -> deletes 'first '
        os.write(master, b'&say ONLY_\r')
        until('ONLY_second')
        until('\x1b[?2026l')

        # 2b. Plain message while disconnected opens Connect modal and restores draft on Esc
        pending.clear()
        os.write(master, b'offline draft\r')
        until('Add provider')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')
        assert b'Message, @file' not in pending, 'draft was unexpectedly cleared on Esc'
        pending.clear()
        os.write(master, b'\x15')
        until('Message, @file, or /command')

        # 3. Ctrl+C clears typed message and NEVER exits!
        os.write(master, b'DO_NOT_SEND_THIS')
        until('DO_NOT_SEND_THIS')
        pending.clear()
        os.write(master, b'\x03')
        until('Message, @file, or /command')
        assert proc.poll() is None, 'Ctrl+C must NOT quit Colosseum!'
        # Pressing Ctrl+C again on empty input still must NOT quit!
        pending.clear()
        os.write(master, b'\x03')
        until('Use Ctrl+Q or /quit to exit')
        assert proc.poll() is None, 'Ctrl+C on empty input must NOT quit Colosseum!'

        # 4. Russian layout Ctrl+C (\x1b[1089;5u) also clears input!
        os.write(master, b'rus_draft')
        until('rus_draft')
        pending.clear()
        os.write(master, b'\x1b[1089;5u')
        until('Message, @file, or /command')

        # 5. Plain Ctrl+V (\x16, no Shift!) pastes from clipboard!
        pending.clear()
        os.write(master, b'\x16')
        until('PASTED_VIA_CTRL_V')
        # Clear and verify Russian layout Ctrl+V (\x1b[1084;5u) pastes too!
        pending.clear()
        os.write(master, b'\x03')
        until('Message, @file, or /command')
        pending.clear()
        os.write(master, b'\x1b[1084;5u')
        until('PASTED_VIA_CTRL_V')

        # Clean exit via Ctrl+Q
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def keyboard_only_workflow(exe, root, env):
    """Verify full keyboard-only navigation (0 mouse events): /connect, /providers, /model, scroll, /help."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'kbd-only')
    cfg = pathlib.Path(env['XDG_CONFIG_HOME'], 'kbd-only-cfg')
    env = {**env, 'XDG_STATE_HOME': str(state), 'XDG_CONFIG_HOME': str(cfg)}
    lines = ['KBD_TOP_01'] + [f'Row {i:02d}' for i in range(2, 24)] + ['KBD_BOT_24']
    script = '&say\n' + '\n\n'.join(lines) + '\n&end\n'
    subprocess.run([exe, '--root', root, '--replay', '-'], input=script.encode(), env=env,
                   capture_output=True, check=True)
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 96, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 4
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-350:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    try:
        until('KBD_BOT_24')
        # 1. Scroll to top via Home, down via Alt+Down, back to bottom via End
        os.write(master, b'\x1b[H')
        until('KBD_TOP_01')
        os.write(master, b'\x1b[1;3B')  # Alt+Down
        until('Row 05')
        os.write(master, b'\x1b[F')  # End -> back to bottom
        until('KBD_BOT_24')

        # 2. Open /help modal, scroll, and close with Esc
        os.write(master, b'/help\r')
        until('Help · Controls')
        until('Esc close')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

        # 3. Full keyboard /connect -> Alt+2 (Anthropic) -> Alt+3 (Google) -> Shift+Tab -> Ctrl+C -> localhost -> /model
        os.write(master, b'/connect\r')
        until('Add provider')
        os.write(master, b'\x1b2')  # Alt+2 preset -> Anthropic
        until('api.anthropic.com')
        os.write(master, b'\x1b3')  # Alt+3 preset -> Google
        until('googleapis.com/v1beta')
        os.write(master, b'\x1b[Z')  # Shift+Tab -> previous field (URL)
        os.write(master, b'\x03')    # Ctrl+C clears URL field
        os.write(master, b'http://127.0.0.1:1/v1\r')  # Save -> opens /model without hitting external network
        until('Models · Google')
        os.write(master, b'gemini-2.5-pro\r')
        until('Model set to gemini-2.5-pro')
        until('Esc or click to close')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\r')  # dismiss notice via Enter
        until('\x1b[?2026l')

        # 4. /providers -> 'd' delete -> 'n' cancel -> 'd' delete -> Enter confirm -> Esc close
        os.write(master, b'/providers\r')
        until('Google')
        os.write(master, b'd')
        until('Delete provider')
        os.write(master, b'n')
        until('Add new provider')
        os.write(master, b'd')
        until('Delete provider')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\r')  # confirm delete via Enter!
        until('Add new provider')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def subagent_ui_and_compact_expand(exe, root, env):
    """Verify subagent cards, sidebar, /subagents inspector modal, and expandable LLM summary."""
    import re
    state = pathlib.Path(env['XDG_STATE_HOME'], 'subagent-ui')
    env = {**env, 'XDG_STATE_HOME': str(state)}
    subprocess.run([exe, '--root', root, '--replay', '-', '--memory' if False else '--verbose'],
                   input=b'&todo\n[~] Check subagent UI\n&say Ready\n&end\n',
                   capture_output=True, env=env, check=True)
    dbfile, = (state / 'colosseum' / 'sessions').glob('*.sqlite3')
    with sqlite3.connect(dbfile) as db:
        t1 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                        (b'&sub critic role=review\nCheck layout spacing\n&say Launched critic.\n&end\n',)).lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out','sub critic: started (role=review, round=1)')", (t1,))
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'say','Launched critic.')", (t1,))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,1000,50000,50000)", (t1,))

        wait_out = (
            "wait: 1 event\n"
            "§from critic status=done round=1 verdict=revise better=0 same=0 worse=0 "
            "files=create:.colosseum/tmp/check.py turns=4 tokens=12345 report=.colosseum/reports/critic-1.md\n"
            "## Findings\n- Fix hero spacing"
        )
        t2 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                        (b'&wait\n&end\n',)).lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out',?)", (t2, wait_out))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,2000,150000,150000)", (t2,))

        ho_note = (
            "Compacted to epoch 2 (LLM summary) · ~9000 → ~2100 tokens\n"
            "## State\nCOMPACT_DETAIL_MARKER"
        )
        t3 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'system','compact','complete')").lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'compact',?)", (t3, ho_note))
        db.execute("INSERT INTO timing(turn,started,elapsed,cycle) VALUES(?,3000,0,0)", (t3,))
        db.commit()

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 36, 120, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()
    seen = bytearray()

    def until(text):
        marker = text.encode()
        stop = time.monotonic() + 5
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-400:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                chunk = os.read(master, 65536)
                pending.extend(chunk)
                seen.extend(chunk)
        idx = pending.index(marker)
        prefix = bytes(seen[-len(pending) + idx - 512 : -len(pending) + idx] if len(pending) <= len(seen) else pending[:idx])
        del pending[:idx + len(marker)]
        pos = re.findall(rb'\x1b\[(\d+);\d+H', prefix)
        return int(pos[-1]) if pos else None

    try:
        # Historical DB-only subagent is reported as freed (not fake live idle), so header/sidebar
        # stay clean while wait activity row and folded compact summary render cleanly.
        wait_row = until('Subagent critic finished (revise')
        compact_row = until('Compacted to epoch 2 (LLM summary)')
        until('inspect summary)')
        until('\x1b[?2026l')
        assert wait_row is not None and compact_row is not None
        assert b'agents:' not in seen
        assert b'Subagents  1' not in seen
        assert b'COMPACT_DETAIL_MARKER' not in seen
        assert b'Waited for subagent' not in seen

        # 1. Click compact row to expand the LLM summary details, then click again to fold.
        pending.clear()
        os.write(master, f'\x1b[<0;14;{compact_row}M\x1b[<0;14;{compact_row}m'.encode())
        until('COMPACT_DETAIL_MARKER')
        pending.clear()
        os.write(master, f'\x1b[<0;14;{compact_row}M\x1b[<0;14;{compact_row}m'.encode())
        until('inspect')

        # 2. Click wait activity row to view structured critic Markdown report card.
        pending.clear()
        os.write(master, f'\x1b[<0;14;{wait_row}M\x1b[<0;14;{wait_row}m'.encode())
        until('round 1')
        until('Fix hero spacing')

        # 3. Open /subagents inspector modal -> Enter to open read-only chat viewer -> guard input -> Esc back.
        pending.clear()
        os.write(master, b'/subagents\r')
        until('Subagents (1)')
        until('review#1')
        pending.clear()
        before = len(seen)
        os.write(master, b'\r')
        until('Read-only view: subagent critic')
        until('\x1b[?2026l')
        frame = bytes(seen[before:])
        assert b'critic [review R1]' in frame
        assert b'(read-only)' in frame
        assert b'Check layout spacing' in frame
        assert b'Fix hero spacing' in frame
        pending.clear()
        os.write(master, b'DO_NOT_ECHO\r')
        drain_end = time.monotonic() + 0.15
        while time.monotonic() < drain_end:
            if select.select([master], [], [], 0.03)[0]:
                pending.extend(os.read(master, 65536))
        assert b'DO_NOT_ECHO' not in pending
        pending.clear()
        os.write(master, b'\x1b')
        until('Compacted to epoch 2 (LLM summary)')
        until('\x1b[?2026l')

        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)

    # 4. When all subagents are freed via &subfree, header/sidebar stay clean while /subagents keeps archive.
    with sqlite3.connect(dbfile) as db:
        t4 = db.execute("INSERT INTO turns(sid,role,raw,finish) VALUES(1,'assistant',?,'complete')",
                        (b'&subfree critic\n&end\n',)).lastrowid
        db.execute("INSERT INTO events(turn,kind,body) VALUES(?,'out','subfree: freed critic')", (t4,))
        db.commit()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 36, 120, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending.clear()
    seen.clear()
    try:
        until('Freed subagent')
        assert b'agents:' not in seen
        assert b'Subagents  1' not in seen
        pending.clear()
        os.write(master, b'/subagents\r')
        until('Subagents (1)')
        until('freed')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')
        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def gladius_ui_workflow(exe, root, env):
    """Verify /connect 6:Gladius preset, ZeBench /model picker, and /gladius dashboard against a mock API."""
    import http.server
    import json
    import threading

    class MockGladiusHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def _send_json(self, payload, status=200):
            body = json.dumps(payload).encode()
            self.send_response(status)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            if self.path.startswith('/v1/health'):
                self._send_json({
                    'status': 'ok',
                    'nativeApi': True,
                    'activeSessions': 0,
                    'activeTurns': 0,
                    'pooledAccounts': ['acct-1'],
                })
            elif self.path.startswith('/v1/models'):
                self._send_json({
                    'defaultModel': 'gemini-3.8-flash-high',
                    'prepared': [{
                        'id': 'prepared:aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee:a',
                        'sessionId': 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
                        'channel': 'a',
                        'provider': 'Anthropic',
                        'modelName': 'claude-opus-4-6-thinking',
                        'zebenchScore': 10.0,
                        'benchmarkKept': True,
                        'accountId': 'acct-1',
                        'used': False,
                        'sibling': {
                            'channel': 'b',
                            'provider': 'OpenAI',
                            'modelName': 'gpt-5.4',
                            'zebenchScore': 8.2,
                        },
                    }],
                    'modes': [
                        {'id': 'frontier', 'name': 'Frontier (auto)', 'kind': 'frontier'},
                        {'id': 'battle:a', 'name': 'Battle A (single-channel)', 'kind': 'battle', 'channel': 'a'},
                    ],
                    'direct': [
                        {
                            'id': 'gemini-3.8-flash-high',
                            'name': 'gemini-3.8-flash-high',
                            'inputModalities': ['text', 'image'],
                            'free': True,
                        },
                    ],
                    'stale': False,
                })
            elif self.path.startswith('/v1/prepared'):
                self._send_json({'entries': [{
                    'id': 'prepared:aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee:a',
                    'sessionId': 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
                    'channel': 'a', 'provider': 'Anthropic',
                    'modelName': 'claude-opus-4-6-thinking',
                    'zebenchScore': 10.0, 'accountId': 'acct-1', 'used': False,
                }], 'total': 1})
            elif self.path.startswith('/v1/accounts'):
                self._send_json({
                    'accounts': [{
                        'id': 'acct-1',
                        'label': 'Primary',
                        'identity': 'dev@example.com',
                        'enabled': True,
                        'pooled': True,
                        'status': 'active',
                        'authStatus': 'authenticated',
                        'quota': {'remainingPercent': 85.0},
                        'limits': [],
                    }],
                })
            else:
                self._send_json({'ok': True})

    httpd = http.server.ThreadingHTTPServer(('127.0.0.1', 0), MockGladiusHandler)
    port = httpd.server_address[1]
    t = threading.Thread(target=httpd.serve_forever, daemon=True)
    t.start()

    cfg_dir = pathlib.Path(env['XDG_CONFIG_HOME'], 'gladius-ui-cfg')
    cfg_dir.mkdir(exist_ok=True)
    fake_gladius = cfg_dir / 'gladius'
    fake_gladius.write_text('#!/bin/sh\nexit 0\n')
    fake_gladius.chmod(0o755)
    test_env = {**env, 'XDG_CONFIG_HOME': str(cfg_dir), 'GLADIUS_BIN': str(fake_gladius)}
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 34, 112, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--memory', '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=test_env)
    pending = bytearray()

    def until(text, timeout=5.0):
        marker = text.encode()
        stop = time.monotonic() + timeout
        while marker not in pending:
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(f'missing {text!r}, exit={proc.poll()}, tail={pending[-450:]!r}')
            if select.select([master], [], [], 0.05)[0]:
                pending.extend(os.read(master, 65536))
        del pending[:pending.index(marker) + len(marker)]

    def escape():
        while select.select([master], [], [], 0.04)[0]:
            os.read(master, 65536)
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

    try:
        until('Welcome aboard, Captain!')

        # 1. /connect displays 4:Gladius preset when Gladius binary is present
        os.write(master, b'/connect\r')
        until('4:Gladius')
        until('Cancel')
        escape()

        # 2. /gladius connect <mock-url> opens /model with Role bar + ZeBench prepared + modes + direct!
        pending.clear()
        os.write(master, f'/gladius connect http://127.0.0.1:{port} test-tok\r'.encode())
        until('Models · Gladius [main]')
        until('1:Main')
        until('2:Explore')
        until('5:Title')
        until('[PREP A]')
        until('ZB 10.00')
        until('[FRONTIER]')
        until('[BATTLE A]')
        until('[DIRECT]')
        until('acct: acct-1')
        until('sibling: b: OpenAI/gpt-5.4')
        # Switch role tab to 2:Explore via Alt+2 -> hides one-shot prepared chats!
        pending.clear()
        os.write(master, b'\x1b2')
        until('one-shot prepared chats are Main-only')
        escape()

        # 2b. Per-role /model commands + rejection of one-shot prepared chat on reusable subagent role!
        pending.clear()
        os.write(master, b'/model explore gemini-3.8-flash-high\r')
        until('explore model set')
        until('8-flash-high')
        pending.clear()
        os.write(master, b'/model work prepared:aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee:a\r')
        until('single-session only')

        # 3. /gladius opens Dashboard showing status, accounts & prepared pool!
        pending.clear()
        os.write(master, b'/gladius\r')
        until('Gladius · Arena.ai Native API')
        until('Running (external server)')
        until('1 unused prepared chat ready')
        until('acct-1')
        until('quota 85%')
        # Press 'b' to switch to single-channel battle:a
        pending.clear()
        os.write(master, b'b')
        until('battle:a')
        escape()

        # 4. /status confirms Gladius Native API + forced &thoughts + Roles + max auto-title!
        pending.clear()
        os.write(master, b'/status\r')
        until('Gladius Native API')
        until('explore=gemini-3.8-flash-high')
        until('&thoughts=on (forced)')
        until('via max, post-turn')

        # 5. /effort is not configurable on Gladius (refuses modal & informs user)
        escape()
        pending.clear()
        os.write(master, b'/effort high\r')
        until('not configurable on Gladius')

        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
    finally:
        httpd.shutdown()
        httpd.server_close()
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


def studio_and_providers_ui(exe, root, env):
    """Verify /connect User-Agent field, /providers routing/settings, /studio tile hub & fullscreen editor."""
    state = pathlib.Path(env['XDG_STATE_HOME'], 'studio-ui')
    cfg = pathlib.Path(env['XDG_CONFIG_HOME'], 'studio-ui-cfg')
    env = {**env, 'XDG_STATE_HOME': str(state), 'XDG_CONFIG_HOME': str(cfg)}
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 34, 118, 0, 0))
    proc = subprocess.Popen([exe, '--root', root, '--no-motion'], stdin=slave,
                            stdout=slave, stderr=slave, env=env)
    pending = bytearray()
    screen = ScreenTracker(34, 118)

    def until(text):
        marker = text.encode()
        is_esc = text.startswith('\x1b')
        stop = time.monotonic() + 5
        while True:
            if is_esc:
                if marker in pending:
                    del pending[:pending.index(marker) + len(marker)]
                    return
            else:
                if text in screen.text() or marker in pending:
                    last_start = pending.rfind(b'\x1b[?2026h')
                    if last_start > 0:
                        del pending[:last_start]
                    return
            if proc.poll() is not None or time.monotonic() > stop:
                raise AssertionError(
                    f'missing {text!r}, exit={proc.poll()}, '
                    f'screen={screen.summary()[:500]!r}, tail={pending[-350:]!r}'
                )
            if select.select([master], [], [], 0.05)[0]:
                chunk = os.read(master, 65536)
                pending.extend(chunk)
                screen.feed(chunk)

    def escape():
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')
        pending.clear()

    try:
        until('Welcome aboard, Captain!')
        until('\x1b[?2026l')
        pending.clear()

        # 1. /connect has 4th field User-Agent
        os.write(master, b'/connect\r')
        until('Add provider')
        until('Custom User-Agent')
        escape()

        # 2. /providers shows Per-task models + Global settings; pressing 2 opens [explore] models
        os.write(master, b'/providers\r')
        until('Per-task models')
        until('Global settings')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'2')
        until('[explore]')
        escape()

        # 3. /studio tile hub: switch tabs 1..4, open Skills, open fullscreen editor (N), close & exit
        os.write(master, b'/studio\r')
        until('Studio · Addons & MCP')
        until('1:Packs')
        until('2:Personas')
        until('3:Skills')
        until('4:MCP')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'2')
        until('agent-coding')
        until('\x1b[?2026l')
        pending.clear()
        # Switch to 'custom' mode so built-in packs are unlocked for toggling
        os.write(master, b'l')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'l')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b' ')
        until("Activated mode/persona 'custom'.")
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'1')
        until('built-in')
        until('\x1b[?2026l')
        pending.clear()
        # Toggle packs repeatedly to catch use-after-free on StudioCard.name.
        # ScreenTracker reconstructs the grid across OpenTUI's cell-diff updates.
        os.write(master, b' ')
        until("Pack 'core' disabled.")
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'l')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b' ')
        until("Pack 'fs' disabled.")
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'h')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b' ')
        until("Pack 'core' enabled.")
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'l')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b' ')
        until("Pack 'fs' enabled.")
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'4')
        until('Nothing here yet')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'3')
        until('colosseum-authoring')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'e')
        until('Built-in skills are read-only')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\r')
        until('Read-only')
        until('\x1b[?2026l')
        pending.clear()
        os.write(master, b'\x02')
        until('AI editor and editing are disabled')
        escape()
        os.write(master, b'n')
        until('my-skill.md')
        until('Valid')
        escape()
        os.write(master, b'\x1b')
        until('\x1b[?2026l')

        os.write(master, b'\x11')
        assert wait_exit(proc, master, timeout=3) == 0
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
        env = {**os.environ, 'TERM': 'xterm-256color', 'XDG_STATE_HOME': tmp,
               'XDG_CONFIG_HOME': tmp, 'XDG_CACHE_HOME': tmp,
               'COLOSSEUM_NO_MODELS_DEV': '1', 'COLOSSEUM_NO_HOST_CLIPBOARD': '1',
               'COLOSSEUM_NO_UPDATE_CHECK': '1'}
        for k in ('COLOSSEUM_REDUCED_MOTION', 'COLOSSEUM_BASE_URL', 'OPENAI_BASE_URL',
                  'COLOSSEUM_API_KEY', 'OPENAI_API_KEY', 'ANTHROPIC_API_KEY', 'ANTHROPIC_BASE_URL',
                  'GEMINI_API_KEY', 'GOOGLE_API_KEY', 'GEMINI_BASE_URL', 'GOOGLE_BASE_URL',
                  'COLOSSEUM_GLADIUS_BIN', 'GLADIUS_BIN', 'COLOSSEUM_MODEL', 'COLOSSEUM_EFFORT',
                  'WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'DISPLAY'):
            env.pop(k, None)
        steps = [
            ('exercise', lambda: exercise(exe, root, env)),
            ('spinner(False)', lambda: spinner(exe, root, env, False)),
            ('spinner(True)', lambda: spinner(exe, root, env, True)),
            ('expand_write', lambda: expand_write(exe, root, env)),
            ('expand_read', lambda: expand_read(exe, root, env)),
            ('expand_look_image', lambda: expand_look_image(exe, root, env)),
            ('subagent_ui_and_compact_expand', lambda: subagent_ui_and_compact_expand(exe, root, env)),
            ('gladius_ui_workflow', lambda: gladius_ui_workflow(exe, root, env)),
            ('scroll_lock_and_bottom', lambda: scroll_lock_and_bottom(exe, root, env)),
            ('thoughts_and_pasted_yellow', lambda: thoughts_and_pasted_yellow(exe, root, env)),
            ('editing_and_ctrl_keys', lambda: editing_and_ctrl_keys(exe, root, env)),
            ('keyboard_only_workflow', lambda: keyboard_only_workflow(exe, root, env)),
            ('animated_modals', lambda: animated_modals(exe, root, env)),
            ('studio_and_providers_ui', lambda: studio_and_providers_ui(exe, root, env)),
            ('drag_scrollbar(200x52)', lambda: drag_scrollbar(exe, root, env, 200, 52, 165, 3)),
            ('drag_scrollbar(58x24)', lambda: drag_scrollbar(exe, root, env, 58, 24, 57, 6)),
        ]
        for name, fn in steps[:1]:
            print(f'[terminal] {name}', flush=True)
            fn()
        result = subprocess.run([exe, '--root', root, '--replay', '-', '--finish', 'unknown'],
                                input=b'&read example.txt\n&end\n', capture_output=True, env=env, check=True)
        assert result.stdout == b'- 1 read\n'
        verbose = subprocess.run([exe, '--root', root, '--replay', '-', '--verbose', '--memory'],
                                 input=b'&read example.txt', capture_output=True, env=env, check=True)
        assert '§out read example.txt lines=1-3/3' in verbose.stdout.decode()
        dbfile, = pathlib.Path(tmp, 'colosseum', 'sessions').glob('*.sqlite3')
        with sqlite3.connect(dbfile) as db:
            assert db.execute('select count(*) from sessions').fetchone() == (1,)
            assert db.execute('select count(*) from turns').fetchone() == (1,)
            assert db.execute('select sid from turns order by id desc limit 1').fetchone() == (1,)
            assert db.execute("select count(*) from events where kind='plan' and body='Manual plan'").fetchone() == (0,)
        assert sorted(p.name for p in root.iterdir()) == ['.colosseum', '.env', '.git', 'README.md', 'example.txt']
        for name, fn in steps[1:]:
            print(f'[terminal] {name}', flush=True)
            fn()


if __name__ == '__main__':
    main()
