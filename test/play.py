#!/usr/bin/env python3
"""Drives stillblink through a pseudo-terminal with a small console emulator.

    play.py bot   BINARY LEVEL [SPEED]    plays 120 pieces, checks score and score board (use a spare HOME)
    play.py fuzz  BINARY LEVEL SECONDS    random keys and window sizes, looks for crashes
    play.py quit  BINARY                  checks that the terminal is always given back
"""
import codecs
import fcntl
import os
import pty
import random
import re
import select
import signal
import struct
import sys
import termios
import time

SHAPES = [(4, [(0, 1), (1, 1), (2, 1), (3, 1)]), (2, [(0, 0), (1, 0), (0, 1), (1, 1)]), (3, [(1, 0), (0, 1), (1, 1), (2, 1)]),
          (3, [(0, 0), (0, 1), (1, 1), (2, 1)]), (3, [(2, 0), (0, 1), (1, 1), (2, 1)]), (3, [(1, 0), (2, 0), (0, 1), (1, 1)]),
          (3, [(0, 0), (1, 0), (1, 1), (2, 1)])]
BW, BH = 12, 18
TOKEN = re.compile(r'\x1b\]P[0-9A-F]{7}|\x1b\]R|\x1b\[\??([0-9;]*)([A-Za-z])|[^\x1b]')


class Game:
    def __init__(self, args, w=80, h=25, term='linux'):
        self.w, self.h, self.x, self.y, self.fg, self.bg, self.raw, self.rest = w, h, 0, 0, 7, 0, '', ''
        self.utf8 = codecs.getincrementaldecoder('utf-8')('replace')
        self.clear()
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.environ['TERM'] = term
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack('HHHH', h, w, 0, 0))
            time.sleep(.05)
            os.execv(args[0], args)
        self.size(w, h)

    def size(self, w, h):
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack('HHHH', h, w, 0, 0))
        self.w, self.h = w, h
        self.clear()

    def clear(self):
        self.s = [[(' ', 7, 0)] * self.w for _ in range(self.h)]

    def pump(self, secs):   # reads for that long
        end = time.time() + secs
        while (left := end - time.time()) > 0:
            if not select.select([self.fd], [], [], left)[0]:
                break
            try:
                d = os.read(self.fd, 65536)
            except OSError:
                return False
            if not d:
                return False
            self.feed(d)
        return True

    def feed(self, d):
        t = self.rest + self.utf8.decode(d)
        self.raw = (self.raw + t)[-4000:]
        cut = t.rfind('\x1b')
        self.rest = ''
        if cut >= 0 and not TOKEN.match(t, cut):
            t, self.rest = t[:cut], t[cut:]
        for m in TOKEN.finditer(t):
            k = m.group(2)
            if k == 'H':
                p = (m.group(1) or '1;1').split(';'); self.y, self.x = int(p[0]) - 1, int(p[1]) - 1
            elif k == 'J':
                self.clear()
            elif k == 'm':
                for v in map(int, (m.group(1) or '0').split(';')):
                    if v == 0: self.fg, self.bg = 7, 0
                    elif v == 1: self.fg |= 8
                    elif 30 <= v < 38: self.fg = self.fg & 8 | v - 30
                    elif 40 <= v < 48: self.bg = v - 40
            elif k is None and len(m.group()) == 1 and m.group() >= ' ':
                if self.y < self.h and self.x < self.w:
                    self.s[self.y][self.x] = (m.group(), self.fg, self.bg)
                self.x += 1

    def key(self, k):
        os.write(self.fd, k if isinstance(k, bytes) else k.encode())

    def text(self):
        return '\n'.join(''.join(c[0] for c in r) for r in self.s)

    def end(self, secs=3):
        t = time.time()
        while time.time() - t < secs:
            self.pump(.05)
            p, st = os.waitpid(self.pid, os.WNOHANG)
            if p:
                return st
        os.kill(self.pid, 9); os.waitpid(self.pid, 0)
        return 'hung'

    def png(self, path, palette='PAL[16][3]'):
        import gzip
        import numpy as np
        from PIL import Image
        src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'stillblink.c')).read()
        body = src[src.index(palette):]; body = body[body.index('{'):body.index('};')]
        pal = np.array(re.findall(r'\d+', re.sub(r'/\*.*?\*/', '', body)), np.uint8).reshape(16, 3)
        raw = gzip.open('/usr/share/kbd/consolefonts/default8x16.psfu.gz').read()
        base = 4 if raw[:2] == b'\x36\x04' else int.from_bytes(raw[8:12], 'little')
        font = np.unpackbits(np.frombuffer(raw[base:base + 4096], np.uint8)).reshape(256, 16, 8).astype(bool)
        img = np.zeros((self.h * 16, self.w * 8, 3), np.uint8)
        for y, r in enumerate(self.s):
            for x, (ch, fg, bg) in enumerate(r):
                img[y * 16:y * 16 + 16, x * 8:x * 8 + 8] = np.where(font[ch.encode('cp437')[0]][..., None], pal[fg], pal[bg])
        Image.fromarray(img).save(path)


def gone(g):
    return not any(word in g.text() for word in ('SCORE', 'HOLD', 'NEXT', 'difficult'))   # dust may cover one


def drained(g):
    """True once the picture has lost most of its colour."""
    return not any(8 < fg < 15 and fg != 9 for r in g.s for ch, fg, _ in r if ch != ' ')


def turn(n, c):
    return [(n - 1 - y, x) for x, y in c]


POINTS = [0, 1, 4, 20, 85, 380, 1700, 7500, 33000, 146000, 250000]


def bot(binary, level, speed=1):
    out = None
    g = Game([binary, '-difficult', str(level), '-seed', os.environ.get('SEED', '7')])
    bx, by = (80 - 24) // 2, (25 - 18) // 2
    if out:                                             # the way in
        for i, wait in enumerate((1.6, .9, .6, .7, 1.0)):
            g.pump(wait); g.png(f'{out}/s{i}.png')
        g.pump(1.2)
    else:
        g.pump(.8); g.key('x'); g.pump(.4)
    kind_at = lambda: next(k for k, (n, c) in enumerate(SHAPES) if sorted(c) == sorted(
        (x, y) for y in range(2) for x in range(n) if g.s[by + 2 + y][bx + 24 + 7 + (12 - 2 * n) // 2 + 2 * x][2]))
    top = next(y for y in range(4, BH) if any(g.s[by + y][bx + x][2] >= 6 for x in range(24)))
    f = [[g.s[by + y][bx + 2 * x][2] >= 6 and y >= top for x in range(BW)] for y in range(BH)]
    # the piece in play: what is on the field above the pile
    cells = sorted({(x, y) for y in range(top) for x in range(BW) if g.s[by + y][bx + 2 * x][2]})
    y0 = min(y for _, y in cells)
    cur = next(k for k, (n, c) in enumerate(SHAPES) if sorted(((BW - n) // 2 + x, y0 + y - min(b for _, b in c)) for x, y in c) == cells)
    err = [any(row) for row in f]
    pieces = lines = points = earned = 0; paid = 1
    g.key('+' * (speed - 1))
    while pieces < 120:
        nxt = kind_at()
        n, c = SHAPES[cur]
        best = None
        for r in range(4):
            start = (BW - n) // 2                       # the way there has to be free, not only the way down
            free = lambda at: all(0 <= at + x < BW and y - (cur == 0) + 1 < BH and not any(f[max(0, y - (cur == 0) + d)][at + x] for d in (0, 1)) for x, y in c)
            if not free(start): break
            for px in range(-3, BW):
                if any(not 0 <= px + x < BW for x, _ in c): continue
                if not all(free(i) for i in range(min(px, start), max(px, start) + 1)): continue
                ok = lambda py: all(py + y < BH and (py + y < 0 or not f[py + y][px + x]) for x, y in c)
                py = -1 if cur == 0 else 0
                if not ok(py): continue
                while ok(py + 1): py += 1
                t = [row[:] for row in f]
                for x, y in c:
                    if py + y >= 0: t[py + y][px + x] = True
                gone_rows = [y for y in range(BH) if all(t[y])]; t = [row for row in t if not all(row)]; full = BH - len(t); t = [[False] * BW] * full + t
                hs = [next((BH - y for y in range(BH) if t[y][x]), 0) for x in range(BW)]
                holes = sum(1 for x in range(BW) for y in range(BH - hs[x], BH) if not t[y][x])
                score = 6 * full - 7 * holes - .5 * sum(hs) - .35 * sum(abs(a - b) for a, b in zip(hs, hs[1:])) - .3 * max(hs)
                if best is None or score > best[0]: best = (score, r, px, t, gone_rows)
            c = turn(n, c)
        if best is None:
            print('bot: no room after', pieces); break
        _, r, px, f, gone_rows = best
        full = len(gone_rows); bad = sum(err[y] for y in gone_rows)
        err = [False] * full + [e for y, e in enumerate(err) if y not in gone_rows]
        g.key('e' * r); dx = px - (BW - n) // 2
        g.key((b'\x1b[D' if dx < 0 else b'\x1b[C') * abs(dx)); g.key('f'); pieces += 1; lines += full; points += 2 * ((full - bad) * POINTS[paid] + bad * POINTS[paid] * level * 100)     # it always drops
        if speed > paid:
            earned += full; paid = speed if earned >= 10 else paid
        if out and full >= 1 and not os.path.exists(f'{out}/clear.png'):
            g.pump(.25); g.png(f'{out}/sweep.png'); g.pump(.35); g.png(f'{out}/clear.png')
        g.pump(.65 if full else .09)
        cur = nxt
        if gone(g):
            break
    shown = lambda: int(''.join(c[0] for c in g.s[by + 9][bx - 18:bx - 8]).strip() or 0)
    g.pump(2.5); got = shown(); g.key('p'); g.pump(.3); listed = not got or f'{got} ' in g.text() and 'now' in g.text()
    if out: g.png(f'{out}/board.png')
    g.key('z'); g.pump(.2); g.key(b'\x03'); st = g.end()
    path = os.path.expanduser('~/.local/state/stillblink/scores')
    kept = open(path).read().split() if os.path.exists(path) else ['0']      # nothing scored, nothing kept
    good = got == points and listed and kept[0] == str(got) and st == 0
    print(f'bot level {level}: ok={good} pieces={pieces} speed={speed} lines={lines} expected={points} score={got} saved={kept} exit={st}')
    return good


def fuzz(binary, level, secs):
    rnd = random.Random(level)
    start = lambda: Game([binary, '-difficult', str(level), '-seed', str(level)] + (['-no-intro'] if level % 2 else []))
    g, left = start(), 0
    keys = [b'a', b'd', b's', b'w', b'q', b'e', b'f', b'h', b'p', b'-', b'+', b'+', b'r', b' ', b'\x1b[A', b'\x1b[B', b'\x1bOC', b'\x1b[D', b'\x1b[1;5C', b'\x1b[[A', b'\x00\xff', b'\x1b', b'z', b'\r']
    end, n = time.time() + secs, 0
    while time.time() < end:
        k = rnd.choice(keys)
        if k == b'\x1b' and (g.w < 62 or g.h < 22): continue    # Esc leaves at once when the window is too small
        g.key(k); n += 1
        if k == b'\x1b': g.pump(.06); g.key('z')            # stay
        if rnd.random() < .004: g.size(rnd.randint(20, 300), rnd.randint(10, 90))
        if not g.pump(.004):                             # Esc after a crash leaves; anything but a clean exit is a fault
            st = g.end()
            if st: print(f'fuzz level {level}: {n} keys exit={st}', g.raw[-1500:]); return False
            g, left = start(), left + 1
    g.size(80, 25); g.pump(.6); g.key(b'\x03')
    st = g.end(8)
    print(f'fuzz level {level}: {n} keys exit={st} left after a crash={left}', g.raw[-1500:] if st else '')
    return st == 0


def quits(binary):
    good = True
    for term in ('linux', 'xterm-256color'):
        for how in ('ctrl-c', signal.SIGTERM, signal.SIGHUP, signal.SIGSEGV):
            g = Game([binary], term=term); before = termios.tcgetattr(g.fd)
            g.pump(.7); raw = termios.tcgetattr(g.fd)[3]
            if how == 'ctrl-c': g.key(b'\x03')
            else: os.kill(g.pid, how)
            g.pump(.3)
            try: after = termios.tcgetattr(g.fd)
            except termios.error: after = before
            st = g.end()
            back = ('\x1b]R' in g.raw if term == 'linux' else '\x1b[?1049l' in g.raw) and '\x1b[?25h' in g.raw
            ok = back and after[3] == before[3] and raw != before[3] and st != 'hung'
            good &= ok
            print(f'quit {term} {how}: restored={ok} status={st}')
    return good


if __name__ == '__main__':
    a = sys.argv
    b = os.path.abspath(a[2])
    ok = {'bot': lambda: bot(b, int(a[3]), int(a[4]) if len(a) > 4 else 1), 'fuzz': lambda: fuzz(b, int(a[3]), float(a[4])), 'quit': lambda: quits(b)}[a[1]]()
    sys.exit(not ok)
