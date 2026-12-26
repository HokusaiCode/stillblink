#!/usr/bin/env python3
"""Records a GIF of real play: demo.py BINARY OUT.gif [SECONDS] (use a spare HOME)

A small player reads the screen, places pieces and drops them."""
import os
import re
import sys
import time

import numpy as np
from PIL import Image

import play

W, H, K, BW, BH = 170, 50, 2, play.BW, play.BH
bx, by = (W - 2 * BW * K) // 2, (H - BH * K) // 2
binary, out, seconds = os.path.abspath(sys.argv[1]), sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 20
g = play.Game([binary, '-difficult', '3', '-speed', '2', '-seed', os.environ.get('SEED', '7')], W, H)
shots, t0 = [], time.time()


def wait(secs):
    end = time.time() + secs
    while time.time() < end:
        g.pump(1 / 15)
        shots.append([r[:] for r in g.s])


def grid():
    return [[g.s[by + K * y][bx + 2 * K * x][2] >= 2 for x in range(BW)] for y in range(BH)]


wait(5.4)
f = grid()
for y in range(4):
    f[y] = [False] * BW
while time.time() - t0 < seconds:
    cells = sorted((x, y) for y, r in enumerate(grid()) for x, v in enumerate(r) if v and not f[y][x])
    if len(cells) != 4:
        wait(.07); continue
    y0 = min(y for _, y in cells)
    kind = next((k for k, (n, c) in enumerate(play.SHAPES) if sorted(((BW - n) // 2 + x, y0 + y - min(b for _, b in c)) for x, y in c) == cells), None)
    if kind is None:
        wait(.07); continue
    n, c = play.SHAPES[kind]
    best = None
    for r in range(4):
        for px in range(-3, BW):
            if any(not 0 <= px + x < BW for x, _ in c): continue
            ok = lambda py: all(py + y < BH and (py + y < 0 or not f[py + y][px + x]) for x, y in c)
            py = 0
            if not ok(py): continue
            while ok(py + 1): py += 1
            t = [row[:] for row in f]
            for x, y in c: t[py + y][px + x] = True
            t = [row for row in t if not all(row)]; full = BH - len(t); t = [[False] * BW for _ in range(full)] + t
            hs = [next((BH - y for y in range(BH) if t[y][x]), 0) for x in range(BW)]
            holes = sum(1 for x in range(BW) for y in range(BH - hs[x], BH) if not t[y][x])
            score = 9 * full - 7 * holes - .5 * sum(hs) - .35 * sum(abs(a - b) for a, b in zip(hs, hs[1:])) - .3 * max(hs)
            if best is None or score > best[0]: best = (score, r, px, t, full)
        c = play.turn(n, c)
    _, r, px, f, full = best
    for _ in range(r): g.key('e'); wait(.07)
    dx = px - (BW - n) // 2
    for _ in range(abs(dx)): g.key('a' if dx < 0 else 'd'); wait(.04)
    g.key('f'); wait(1.3 if full else .15)
g.key(b'\x03'); g.end()

src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'stillblink.c')).read()
body = src[src.index('PAL[16][3]'):]; body = body[body.index('{'):body.index('};')]
pal = [int(v) for v in re.findall(r'\d+', re.sub(r'/\*.*?\*/', '', body))]
import gzip
raw = gzip.open('/usr/share/kbd/consolefonts/default8x16.psfu.gz').read()
base = 4 if raw[:2] == b'\x36\x04' else int.from_bytes(raw[8:12], 'little')
font = np.unpackbits(np.frombuffer(raw[base:base + 4096], np.uint8)).reshape(256, 16, 8).astype(bool)
frames, last = [], None
for s in shots[::2]:
    ch = np.frombuffer(''.join(c[0] for r in s for c in r).encode('cp437'), np.uint8).reshape(H, W)
    fg = np.array([[c[1] for c in r] for r in s], np.uint8); bg = np.array([[c[2] for c in r] for r in s], np.uint8)
    px = np.where(font[ch], fg[..., None, None], bg[..., None, None]).transpose(0, 2, 1, 3).reshape(H * 16, W * 8).astype(np.uint8)
    im = Image.fromarray(px if last is None else np.where(px == last, 16, px).astype(np.uint8))      # 16: unchanged
    im.putpalette(pal + [0] * (768 - len(pal))); frames.append(im); last = px
frames[0].save(out, save_all=True, append_images=frames[1:], duration=130, loop=0, transparency=16, disposal=1, optimize=False)
print(len(frames), 'frames', os.path.getsize(out) // 1024, 'KB')
