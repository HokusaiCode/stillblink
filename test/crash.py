#!/usr/bin/env python3
"""Spends the cherries and saves screens: crash.py BINARY OUTPREFIX WIDTH HEIGHT (use a spare HOME)"""
import os
import sys

import play

b, out, w, h = os.path.abspath(sys.argv[1]), sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
g = play.Game([b, '-difficult', '10', '-seed', '5', '-no-intro'], w, h)
g.pump(.8); g.png(f'{out}-0.png')
seen = lambda: play.drained(g)
for n in range(60):
    g.key('f'); g.pump(.12)
    if n == 3: g.pump(.35); g.png(f'{out}-1.png')
    if seen(): break
g.pump(1.0); g.png(f'{out}-2.png'); g.pump(3); g.png(f'{out}-3.png')
colours = {c for r in g.s for ch, fg, bg in r for c in ((bg,) if ch == ' ' else (fg, bg))}
print(f'{w}x{h}: pieces={n + 1} colours after the crash={sorted(colours)}', end=' ')
g.key('\r'); g.pump(.8); g.png(f'{out}-4.png'); g.key(b'\x03'); print('exit', g.end())
